#include "rdp_session.h"
#include "rdp_nla.h"
#include <algorithm>
#include <chrono>

namespace lrdp::rdp {

RdpSession::RdpSession(RdpTransport transport, RdpSessionCallbacks callbacks, RdpSessionConfig config)
    : transport_(std::move(transport)), cbs_(std::move(callbacks)), cfg_(std::move(config)) {}

void RdpSession::log(const std::string& msg) {
    if (cbs_.onLog) cbs_.onLog(msg);
}

void RdpSession::stop() {
    stopped_.store(true);
    ready_.store(false);
    audioReady_.store(false);
    if (transport_.close) transport_.close();
}

bool RdpSession::writePacket(const std::vector<uint8_t>& pkt) {
    if (stopped_.load() || !transport_.writeAll) return false;
    std::lock_guard<std::mutex> lk(writeMutex_);
    return transport_.writeAll(pkt.data(), pkt.size());
}

bool RdpSession::sendMcs(uint16_t channelId, const std::vector<uint8_t>& payload) {
    return writePacket(buildMcsSendDataIndication(channelId, payload.data(), payload.size()));
}

bool RdpSession::sendStaticVc(uint16_t channelId, const std::vector<uint8_t>& payload) {
    auto pkts = buildStaticVcPackets(channelId, payload.data(), payload.size());
    std::lock_guard<std::mutex> lk(writeMutex_);
    if (stopped_.load() || !transport_.writeAll) return false;
    for (const auto& p : pkts) {
        if (!transport_.writeAll(p.data(), p.size())) return false;
    }
    return true;
}

bool RdpSession::sendGfxPdu(const std::vector<uint8_t>& gfxPdu) {
    auto segmented = segmentGfxUncompressed(gfxPdu.data(), gfxPdu.size());
    auto dvcMsgs = buildDvcDataMessages(kGfxChannelId, segmented.data(), segmented.size());
    for (const auto& m : dvcMsgs) {
        if (!sendStaticVc(clientData_.dvcChannel, m)) return false;
    }
    return true;
}

bool RdpSession::readPacket(std::vector<uint8_t>& out, bool& isFastPath) {
    uint8_t h[2];
    if (!transport_.readExact(h, 2)) return false;
    isFastPath = (h[0] != 3);
    size_t n = h[1], hdrLen = 2;
    if (!isFastPath) {
        if (h[1] != 0) return false;
        uint8_t t[2];
        if (!transport_.readExact(t, 2)) return false;
        n = readU16BE(t);
        hdrLen = 4;
    } else if (n & 0x80) {
        uint8_t t = 0;
        if (!transport_.readExact(&t, 1)) return false;
        n = ((n & 0x7F) << 8) | t;
        hdrLen = 3;
    }
    if (n < hdrLen || n > 65535) return false;
    size_t bodyLen = n - hdrLen;
    if (isFastPath) {
        out.resize(1 + bodyLen);
        out[0] = h[0];
        if (bodyLen > 0 && !transport_.readExact(out.data() + 1, bodyLen)) return false;
    } else {
        out.resize(bodyLen);
        if (bodyLen > 0 && !transport_.readExact(out.data(), bodyLen)) return false;
    }
    return true;
}

bool RdpSession::run() {
    std::vector<uint8_t> pkt;
    bool fast = false;

    // 1. X.224 Connection Request
    if (!readPacket(pkt, fast) || fast) {
        log("failed to read X.224 connection request");
        return false;
    }
    uint32_t requested = 0;
    if (!parseX224ConnectionRequest(pkt.data(), pkt.size(), requested)) {
        log("invalid X.224 connection request");
        return false;
    }

    bool allowNla = (!cfg_.username.empty() && !cfg_.password.empty() && !cfg_.serverCertDer.empty());
    uint32_t selected = selectSecurityProtocol(requested, allowNla);
    if (selected == 0) {
        writePacket(buildX224ConnectionConfirm(1, true));
        log("client did not offer TLS or NLA");
        return false;
    }
    if (!writePacket(buildX224ConnectionConfirm(selected, false))) return false;

    // 2. TLS Handshake
    if (!transport_.upgradeToTls || !transport_.upgradeToTls()) {
        log("TLS upgrade failed");
        return false;
    }
    log("TLS established (requested=0x" + std::to_string(requested) + ", selected=0x" + std::to_string(selected) + ")");

    // 2b. CredSSP / NLA Authentication when PROTOCOL_HYBRID or PROTOCOL_HYBRID_EX selected
    bool nlaAuthenticated = (selected != kProtocolSsl);
    if (nlaAuthenticated) {
        std::vector<uint8_t> pubKey;
        if (!nla::extractSubjectPublicKeyFromDerCert(cfg_.serverCertDer.data(), cfg_.serverCertDer.size(), pubKey)) {
            log("failed to extract SubjectPublicKey from server DER cert");
            return false;
        }
        std::string nlaUser, nlaDomain, nlaErr;
        if (!nla::authenticateCredSSP(transport_.readExact, transport_.writeAll,
                                      pubKey, cfg_.username, cfg_.password,
                                      nlaUser, nlaDomain, nlaErr)) {
            log("NLA/CredSSP authentication failed: " + nlaErr);
            return false;
        }
        if (selected == kProtocolHybridEx) {
            std::vector<uint8_t> authzOk = { 0, 0, 0, 0 }; // AUTHZ_SUCCESS
            if (!writePacket(authzOk)) return false;
        }
        logonUser_ = nlaUser;
        logonDomain_ = nlaDomain;
        log("NLA/CredSSP authenticated user=" + nlaUser);
    }

    // 3. MCS Connect-Initial -> Connect-Response
    if (!readPacket(pkt, fast) || fast) return false;
    std::string err;
    if (!parseMcsConnectInitial(pkt.data(), pkt.size(), clientData_, err)) {
        log("parseMcsConnectInitial failed: " + err);
        return false;
    }
    log("MCS Connect-Initial: " + std::to_string(clientData_.width) + "x" + std::to_string(clientData_.height) +
        " scale=" + std::to_string(clientData_.scalePercent) + "% clip=" + std::to_string(clientData_.clipboardChannel) +
        " audio=" + std::to_string(clientData_.audioChannel));
    if (!writePacket(buildMcsConnectResponse(clientData_, requested))) return false;

    // 4. MCS Channel Setup + Client Info + Activation + Session Loop
    bool attached = false;
    bool authenticated = false;
    while (!stopped_.load()) {
        if (!readPacket(pkt, fast)) break;
        if (fast) {
            if (!activated_) return false;
            std::vector<InputEvent> evs;
            if (parseFastPathInput(pkt.data(), pkt.size(), clientData_.width, clientData_.height, evs)) {
                if (cbs_.onInputEvent) {
                    for (const auto& ev : evs) cbs_.onInputEvent(ev);
                }
            }
            continue;
        }
        if (pkt.size() < 4 || pkt[0] != 2 || pkt[1] != 0xF0 || pkt[2] != 0x80) return false;
        switch (pkt[3]) {
        case 0x04: break; // Erect Domain
        case 0x28: // Attach User
            if (attached) return false;
            attached = true;
            if (!writePacket(buildMcsAttachUserConfirm())) return false;
            break;
        case 0x38: { // Channel Join
            if (!attached || pkt.size() != 8) return false;
            uint16_t ch = readU16BE(pkt.data() + 6);
            if (!writePacket(buildMcsChannelJoinConfirm(ch))) return false;
            break;
        }
        case 0x64: { // Send Data Request
            uint16_t ch = 0;
            const uint8_t* payload = nullptr;
            size_t payloadLen = 0;
            if (!parseMcsSendDataRequest(pkt.data(), pkt.size(), ch, payload, payloadLen)) return false;
            if (!authenticated) {
                if (ch != kIoChannel) return false;
                ClientInfo info;
                if (!parseClientInfoPdu(payload, payloadLen, info, err)) {
                    log("ClientInfo parse failed: " + err);
                    return false;
                }
                if (!nlaAuthenticated && cbs_.verifyCredentials && !cbs_.verifyCredentials(info.username, info.password)) {
                    log("TLS ClientInfo auth rejected for user=" + info.username);
                    return false;
                }
                if (!nlaAuthenticated) {
                    logonUser_ = info.username;
                    logonDomain_ = info.domain;
                }
                authenticated = true;
                if (!sendMcs(kIoChannel, buildLicenseValidClientPdu())) return false;
                if (!sendMcs(kIoChannel, buildDemandActivePdu(clientData_.width, clientData_.height))) return false;
            } else if (ch == kIoChannel) {
                if (!handleShareControl(payload, payloadLen)) return false;
            } else if (ch == clientData_.dvcChannel) {
                if (!handleStaticDvc(payload, payloadLen)) return false;
            } else if (clientData_.clipboardChannel != 0 && ch == clientData_.clipboardChannel) {
                if (!handleClipVc(payload, payloadLen)) return false;
            } else if (clientData_.audioChannel != 0 && ch == clientData_.audioChannel) {
                (void)handleAudioVc(payload, payloadLen); // MS-RDPEA ignores malformed audio PDUs
            }
            break;
        }
        case 0x20:
        case 0x21:
            return true;
        default:
            break;
        }
    }
    return true;
}

bool RdpSession::handleShareControl(const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        if (len - off < 6) return false;
        uint16_t n = readU16LE(data + off);
        if (n < 6 || off + n > len) return false;
        const uint8_t* msg = data + off;
        uint16_t pduType = readU16LE(msg + 2) & 0x0F;
        if (pduType == 3) { // Confirm Active
            ClientCapabilities caps;
            std::string err;
            if (!parseConfirmActivePdu(msg, n, caps, err)) return false;
            longCredentials_ = caps.longCredentials;
            activated_ = true;
            if (!sendMcs(kIoChannel, buildSynchronizePdu())) return false;
            if (!sendMcs(kIoChannel, buildControlCooperatePdu())) return false;
        } else if (pduType == 7) { // Share Data
            if (n < 18) return false;
            uint8_t pduType2 = msg[14];
            const uint8_t* body = msg + 18;
            size_t bodyLen = n - 18;
            if (pduType2 == 20 && bodyLen >= 2) {
                if (readU16LE(body) == 1) {
                    if (!sendMcs(kIoChannel, buildControlGrantedPdu())) return false;
                }
            } else if (pduType2 == 39) { // Font List
                if (!dvcCapsSent_) {
                    if (!sendMcs(kIoChannel, buildFontMapPdu())) return false;
                    if (!logonUser_.empty()) {
                        if (!sendMcs(kIoChannel, buildLogonInfoPdu(logonDomain_, logonUser_, 1, longCredentials_))) return false;
                    }
                    if (!sendMcs(kIoChannel, buildSystemPointerPdu(cfg_.hideClientCursor))) return false;
                    dvcCapsSent_ = true;
                    if (clientData_.audioChannel != 0) {
                        (void)sendStaticVc(clientData_.audioChannel, buildRdpsndServerFormatsPdu());
                    }
                    if (!sendStaticVc(clientData_.dvcChannel, buildDvcCapabilitiesRequest(kDvcMaxVersion))) return false;
                }
            } else if (pduType2 == 28 && ready_.load()) {
                std::vector<InputEvent> evs;
                if (parseSlowPathInput(body, bodyLen, clientData_.width, clientData_.height, evs)) {
                    if (cbs_.onInputEvent) {
                        for (const auto& ev : evs) cbs_.onInputEvent(ev);
                    }
                }
            } else if (pduType2 == 33 || pduType2 == 35) {
                if (cbs_.onRequestKeyframe) cbs_.onRequestKeyframe();
            } else if (pduType2 == 36) {
                return false;
            }
        }
        off += n;
    }
    return true;
}

static bool takeDvcInt(const uint8_t*& p, size_t& rem, uint8_t widthCode, uint32_t& out) {
    if (widthCode > 2) return false;
    size_t n = size_t(1) << widthCode;
    if (rem < n) return false;
    out = 0;
    for (size_t i = 0; i < n; ++i) out |= static_cast<uint32_t>(p[i]) << (8 * i);
    p += n; rem -= n;
    return true;
}

bool RdpSession::handleStaticDvc(const uint8_t* data, size_t len) {
    if (len < 8) return false;
    uint32_t total = readU32LE(data), flags = readU32LE(data + 4);
    const uint8_t* frag = data + 8; size_t fragLen = len - 8;
    if (total == 0 || total > (1U << 20)) return false;
    if (flags & 1) { vcTotal_ = total; vcBuf_.clear(); vcBuf_.reserve(total); }
    if (vcTotal_ != total || fragLen > total - vcBuf_.size()) return false;
    vcBuf_.insert(vcBuf_.end(), frag, frag + fragLen);
    if ((flags & 2) == 0) return true;
    if (vcBuf_.size() != total) return false;
    vcTotal_ = 0;
    return handleDvcMessage(vcBuf_.data(), vcBuf_.size());
}

bool RdpSession::handleDvcMessage(const uint8_t* data, size_t len) {
    if (len == 0) return false;
    uint8_t hdr = data[0], cmd = hdr >> 4;
    const uint8_t* p = data + 1; size_t rem = len - 1;

    if (cmd == 5) {
        if (rem < 3 || gfxCreated_) return false;
        gfxCreated_ = true; dispCreated_ = true;
        if (!sendStaticVc(clientData_.dvcChannel, buildDvcCreateRequest(kGfxChannelId, "Microsoft::Windows::RDS::Graphics"))) return false;
        if (!sendStaticVc(clientData_.dvcChannel, buildDvcCreateRequest(kDispChannelId, "Microsoft::Windows::RDS::DisplayControl"))) return false;
        return true;
    }

    uint32_t chId = 0;
    if (!takeDvcInt(p, rem, hdr & 0x03, chId)) return false;

    if (chId == kDispChannelId) {
        if (cmd == 1) {
            if (rem == 4 && static_cast<int32_t>(readU32LE(p)) >= 0) {
                dispOpen_ = true;
                auto caps = buildDisplayControlCaps();
                for (const auto& m : buildDvcDataMessages(kDispChannelId, caps.data(), caps.size()))
                    sendStaticVc(clientData_.dvcChannel, m);
            }
            return true;
        }
        if (cmd == 2 || cmd == 3) {
            if (cmd == 2) {
                uint32_t tot = 0;
                if (!takeDvcInt(p, rem, (hdr >> 2) & 0x03, tot) || tot > 1024) return false;
                dispDvcTotal_ = tot; dispDvcBuf_.clear();
            }
            if (dispDvcTotal_ == 0) return handleDispMessage(p, rem);
            dispDvcBuf_.insert(dispDvcBuf_.end(), p, p + rem);
            if (dispDvcBuf_.size() >= dispDvcTotal_) {
                dispDvcTotal_ = 0;
                return handleDispMessage(dispDvcBuf_.data(), dispDvcBuf_.size());
            }
        }
        return true;
    }

    if (chId != kGfxChannelId) return true;
    if (cmd == 1) {
        if (rem != 4 || static_cast<int32_t>(readU32LE(p)) < 0) return false;
        gfxOpen_ = true;
        return true;
    }
    if (cmd == 2) {
        uint32_t tot = 0;
        if (!takeDvcInt(p, rem, (hdr >> 2) & 0x03, tot) || tot == 0 || tot > (1U << 20)) return false;
        gfxDvcTotal_ = tot; gfxDvcBuf_.clear(); gfxDvcBuf_.reserve(tot);
        gfxDvcBuf_.insert(gfxDvcBuf_.end(), p, p + rem);
        if (gfxDvcBuf_.size() == gfxDvcTotal_) {
            gfxDvcTotal_ = 0;
            return handleGfxMessage(gfxDvcBuf_.data(), gfxDvcBuf_.size());
        }
        return true;
    }
    if (cmd == 3) {
        if (gfxDvcTotal_ == 0) return handleGfxMessage(p, rem);
        if (rem > gfxDvcTotal_ - gfxDvcBuf_.size()) return false;
        gfxDvcBuf_.insert(gfxDvcBuf_.end(), p, p + rem);
        if (gfxDvcBuf_.size() == gfxDvcTotal_) {
            gfxDvcTotal_ = 0;
            return handleGfxMessage(gfxDvcBuf_.data(), gfxDvcBuf_.size());
        }
        return true;
    }
    if (cmd == 4) return false;
    return true;
}

bool RdpSession::handleGfxMessage(const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        if (len - off < 8) return false;
        uint16_t cmdId = readU16LE(data + off);
        uint32_t pduLen = readU32LE(data + off + 4);
        if (pduLen < 8 || off + pduLen > len) return false;
        const uint8_t* body = data + off + 8;
        size_t bodyLen = pduLen - 8;

        if (cmdId == 0x0012) { // CAPS_ADVERTISE
            GfxCapNegotiated cap;
            std::string err;
            if (!parseGfxCapsAdvertise(body, bodyLen, cfg_.codecPreference, cap, err)) {
                log("GFX CapsAdvertise failed: " + err);
                return false;
            }
            negotiatedCodec_.store(cap.codec);
            hevcFrameAttributes_ = cap.hevcFrameAttributes;
            if (!sendGfxPdu(buildGfxCapsConfirm(cap.version, cap.flags))) return false;
            {
                std::lock_guard<std::mutex> lk(gfxMutex_);
                activeSurfaceW_ = clientData_.width & ~1;
                activeSurfaceH_ = clientData_.height & ~1;
                if (!sendGfxPdu(buildGfxResetAndSurface(1, activeSurfaceW_, activeSurfaceH_))) return false;
            }
            ready_.store(true);
            if (clientData_.clipboardChannel != 0) {
                (void)sendStaticVc(clientData_.clipboardChannel, buildClipCapsPdu());
                (void)sendStaticVc(clientData_.clipboardChannel, buildClipMonitorReadyPdu());
            }
            log(std::string("RDPGFX ready codec=") +
                (cap.codec == VideoCodec::HEVC_420 ? "HEVC420(H.265)" : "AVC420(H.264)") +
                " ver=0x" + std::to_string(cap.version));
            if (cbs_.onSessionReady) {
                cbs_.onSessionReady(clientData_.width, clientData_.height, clientData_.scalePercent, cap.codec);
            }
            if (cbs_.onRequestKeyframe) cbs_.onRequestKeyframe();
        } else if (cmdId == 0x000D && bodyLen >= 12) {
            ackedFrameId_.store(readU32LE(body + 4));
        }
        off += pduLen;
    }
    return true;
}

bool RdpSession::handleDispMessage(const uint8_t* data, size_t len) {
    DisplayLayoutRequest req;
    if (parseDisplayControlMonitorLayout(data, len, req)) {
        clientData_.width = static_cast<int>(req.width);
        clientData_.height = static_cast<int>(req.height);
        clientData_.scalePercent = req.scalePercent;
        log("MS-RDPEDISP resize: " + std::to_string(req.width) + "x" + std::to_string(req.height) +
            " scale=" + std::to_string(req.scalePercent) + "%");
        if (cbs_.onResizeRequest) {
            cbs_.onResizeRequest(static_cast<int>(req.width), static_cast<int>(req.height), req.scalePercent);
        }
    }
    return true;
}

bool RdpSession::handleClipVc(const uint8_t* data, size_t len) {
    if (len < 8) return false;
    uint32_t total = readU32LE(data), flags = readU32LE(data + 4);
    const uint8_t* frag = data + 8; size_t fragLen = len - 8;
    if (total == 0 || total > (16U << 20)) return false;
    if (flags & 1) { clipTotal_ = total; clipBuf_.clear(); clipBuf_.reserve(total); }
    if (clipTotal_ != total || fragLen > total - clipBuf_.size()) return false;
    clipBuf_.insert(clipBuf_.end(), frag, frag + fragLen);
    if ((flags & 2) == 0) return true;
    if (clipBuf_.size() != total) return false;
    clipTotal_ = 0;
    return handleClipMessage(clipBuf_.data(), clipBuf_.size());
}

bool RdpSession::handleClipMessage(const uint8_t* data, size_t len) {
    if (len < 8) return true;
    uint16_t msgType = readU16LE(data);
    uint16_t flags = readU16LE(data + 2);
    uint32_t bodyLen = readU32LE(data + 4);
    if (8 + bodyLen > len) return true;
    const uint8_t* body = data + 8;

    switch (msgType) {
    case 7: // CB_CLIP_CAPS
        if (bodyLen >= 16) {
            uint32_t genFlags = readU32LE(body + 12);
            std::lock_guard<std::mutex> lk(clipMutex_);
            clipLongNames_ = (genFlags & 2) != 0;
            clipPeerReady_ = true;
        }
        break;
    case 2: { // CB_FORMAT_LIST
        bool hasUnicode = false;
        size_t off = 0;
        if (clipLongNames_) {
            while (off + 6 <= bodyLen) {
                uint32_t fid = readU32LE(body + off);
                off += 4;
                if (fid == 13) hasUnicode = true;
                while (off + 2 <= bodyLen) {
                    uint16_t ch = readU16LE(body + off);
                    off += 2;
                    if (ch == 0) break;
                }
            }
        } else {
            while (off + 36 <= bodyLen) {
                uint32_t fid = readU32LE(body + off);
                if (fid == 13) hasUnicode = true;
                off += 36;
            }
        }
        (void)sendStaticVc(clientData_.clipboardChannel, buildClipFormatListResponsePdu(true));
        if (hasUnicode) {
            (void)sendStaticVc(clientData_.clipboardChannel, buildClipFormatDataRequestPdu(13));
        }
        break;
    }
    case 4: { // CB_FORMAT_DATA_REQUEST
        if (bodyLen >= 4 && readU32LE(body) == 13) {
            std::string text;
            {
                std::lock_guard<std::mutex> lk(clipMutex_);
                text = localClipboardUtf8_;
            }
            auto u16 = utf8ToUtf16LeBytes(text);
            appendU16LE(u16, 0);
            (void)sendStaticVc(clientData_.clipboardChannel, buildClipFormatDataResponsePdu(true, u16));
        } else {
            (void)sendStaticVc(clientData_.clipboardChannel, buildClipFormatDataResponsePdu(false, {}));
        }
        break;
    }
    case 5: // CB_FORMAT_DATA_RESPONSE
        if ((flags & 1) != 0 && bodyLen >= 2 && cbs_.onClipboardText) {
            std::string utf8 = utf16LeBytesToUtf8({body, bodyLen});
            if (!utf8.empty()) cbs_.onClipboardText(utf8);
        }
        break;
    default:
        break;
    }
    return true;
}

bool RdpSession::pushClipboardText(const std::string& utf8Text) {
    if (!ready_.load() || clientData_.clipboardChannel == 0) return false;
    bool longNames = true;
    {
        std::lock_guard<std::mutex> lk(clipMutex_);
        if (!clipPeerReady_) return false;
        localClipboardUtf8_ = utf8Text;
        longNames = clipLongNames_;
    }
    return sendStaticVc(clientData_.clipboardChannel, buildClipFormatListUnicodePdu(longNames));
}

bool RdpSession::handleAudioVc(const uint8_t* data, size_t len) {
    if (len < 8) return false;
    uint32_t total = readU32LE(data), flags = readU32LE(data + 4);
    const uint8_t* frag = data + 8; size_t fragLen = len - 8;
    if (total < 4 || total > 65539) return false;
    if (flags & 1) { audioTotal_ = total; audioBuf_.clear(); audioBuf_.reserve(total); }
    if (audioTotal_ != total || fragLen > total - audioBuf_.size()) return false;
    audioBuf_.insert(audioBuf_.end(), frag, frag + fragLen);
    if ((flags & 2) == 0) return true;
    if (audioBuf_.size() != total) return false;
    audioTotal_ = 0;
    return handleAudioMessage(audioBuf_.data(), audioBuf_.size());
}

bool RdpSession::handleAudioMessage(const uint8_t* data, size_t len) {
    if (len < 4) return false;
    uint8_t kind = data[0];
    uint16_t bodyLen = readU16LE(data + 2);
    if (4 + bodyLen > len) return false;
    const uint8_t* body = data + 4;

    if (kind == 7 && bodyLen >= 20) { // SNDC_FORMATS from client
        uint16_t count = readU16LE(body + 14);
        audioVersion_ = std::min<uint16_t>(readU16LE(body + 17), 8);
        const uint8_t* fp = body + 20;
        size_t frem = bodyLen - 20;
        int foundPcm = -1;
        for (uint16_t i = 0; i < count && frem >= 18; ++i) {
            uint16_t tag = readU16LE(fp);
            uint16_t ch = readU16LE(fp + 2);
            uint32_t rate = readU32LE(fp + 4);
            uint16_t bits = readU16LE(fp + 14);
            uint16_t extra = readU16LE(fp + 16);
            size_t entryLen = 18 + extra;
            if (entryLen > frem) break;
            if (tag == 1 && ch == 2 && rate == 48000 && bits == 16 && foundPcm < 0) foundPcm = i;
            fp += entryLen; frem -= entryLen;
        }
        if (foundPcm >= 0) {
            audioPcmFormatIdx_ = static_cast<uint16_t>(foundPcm);
            if (audioVersion_ < 6) {
                audioTrainStamp_ = 100;
                (void)sendStaticVc(clientData_.audioChannel, buildRdpsndTrainingPdu(audioTrainStamp_));
            }
        }
    } else if (kind == 12) { // SNDC_QUALITYMODE
        audioTrainStamp_ = 100;
        (void)sendStaticVc(clientData_.audioChannel, buildRdpsndTrainingPdu(audioTrainStamp_));
    } else if (kind == 6 && bodyLen >= 4) { // SNDC_TRAINING confirm
        if (readU16LE(body) == audioTrainStamp_) {
            audioReady_.store(true);
            log("RDPSND audio channel ready (48kHz stereo 16-bit PCM)");
        }
    }
    return true;
}

bool RdpSession::pushAudioPcm(const uint8_t* pcmData, size_t len) {
    if (!audioReady_.load() || !ready_.load() || clientData_.audioChannel == 0 || !pcmData || len == 0) return false;
    std::lock_guard<std::mutex> lk(audioMutex_);
    using namespace std::chrono;
    uint32_t ticks = static_cast<uint32_t>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
    auto pdu = buildRdpsndWave2Pdu(static_cast<uint16_t>(ticks), audioPcmFormatIdx_, audioNextBlock_++, ticks, {pcmData, len});
    return sendStaticVc(clientData_.audioChannel, pdu);
}

bool RdpSession::pushVideoFrame(const uint8_t* annexB, size_t len, int width, int height, bool isKeyFrame, VideoCodec codec) {
    if (!ready_.load() || stopped_.load() || !annexB || len == 0) return false;
    if (codec != negotiatedCodec_.load()) return true;

    bool needKeyframe = false;
    {
        std::lock_guard<std::mutex> lk(gfxMutex_);
        if (!gotFirstKeyframe_) {
            if (!isKeyFrame) return true;
            gotFirstKeyframe_ = true;
        }

        uint32_t sent = sentFrameId_.load();
        uint32_t acked = ackedFrameId_.load();
        uint32_t maxWin = std::max(2U, cfg_.maxInFlightFrames);
        if (!isKeyFrame && sent > acked && (sent - acked) >= maxWin) {
            needKeyframe = true;
        } else {
            int w = width & ~1, h = height & ~1;
            if (w != activeSurfaceW_ || h != activeSurfaceH_) {
                if (!isKeyFrame) {
                    needKeyframe = true;
                } else {
                    bool hadSurface = (activeSurfaceW_ > 0 && activeSurfaceH_ > 0);
                    if (!sendGfxPdu(buildGfxResetAndSurface(1, w, h, hadSurface))) return false;
                    activeSurfaceW_ = w;
                    activeSurfaceH_ = h;
                }
            }
            if (!needKeyframe) {
                uint32_t fid = nextFrameId_++;
                std::vector<uint8_t> framePdu = (codec == VideoCodec::HEVC_420)
                    ? buildGfxHevc420Frame(1, fid, w, h, annexB, len, isKeyFrame, hevcFrameAttributes_, cfg_.quant)
                    : buildGfxAvc420Frame(1, fid, w, h, annexB, len, cfg_.quant);
                if (!sendGfxPdu(framePdu)) return false;
                sentFrameId_.store(fid);
                return true;
            }
        }
    }
    if (needKeyframe && cbs_.onRequestKeyframe) cbs_.onRequestKeyframe();
    return true;
}

} // namespace lrdp::rdp
