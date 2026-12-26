#include "host_session.h"
#include "pal_log.h"
#include "pal_time.h"
#include <cstring>
#include <vector>

namespace lrdp::base {

HostSession::~HostSession() {
    stop();
}

bool HostSession::start(uint16_t port, HostSessionCallbacks callbacks) {
    stop();
    cbs_ = std::move(callbacks);
    if (!listener_.listenOn(port)) {
        pal::logError("[HostSession] listenOn failed");
        return false;
    }
    running_.store(true);
    pal::logInfo("[HostSession] listening on 0.0.0.0:" + std::to_string(port));
    acceptThread_ = std::thread(&HostSession::acceptLoop, this);
    return true;
}

void HostSession::stop() {
    running_.store(false);
    listener_.close();
    {
        std::lock_guard<std::mutex> lk(clientMutex_);
        if (activeClient_) {
            activeClient_->close();
            activeClient_.reset();
        }
        hasClient_.store(false);
    }
    if (acceptThread_.joinable()) {
        acceptThread_.join();
    }
}

void HostSession::acceptLoop() {
    while (running_.load()) {
        auto cli = listener_.acceptClient();
        if (!cli) {
            if (!running_.load()) break;
            continue;
        }

        std::shared_ptr<pal::TcpSocket> sharedCli(std::move(cli));
        pal::logInfo("[HostSession] viewer connected from " + sharedCli->peerAddress());

        std::shared_ptr<pal::TcpSocket> oldCli;
        uint64_t gen = 0;
        {
            std::lock_guard<std::mutex> lk(clientMutex_);
            oldCli = activeClient_;
            activeClient_ = sharedCli;
            gen = ++clientGen_;
            seq_.store(0);
            frameIdx_.store(0);
            hasClient_.store(true);
        }
        if (oldCli) oldCli->close();

        std::thread(&HostSession::clientReadLoop, this, sharedCli, gen).detach();
    }
}

void HostSession::clientReadLoop(std::shared_ptr<pal::TcpSocket> sock, uint64_t gen) {
    std::vector<uint8_t> payload;
    while (running_.load() && sock->isValid()) {
        LrdpHeader hdr{};
        if (!sock->readExact(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) break;
        if (hdr.magic != LRDP_MAGIC || hdr.payloadSize > LRDP_MAX_PAYLOAD) break;
        payload.resize(hdr.payloadSize);
        if (hdr.payloadSize > 0 && !sock->readExact(payload.data(), hdr.payloadSize)) break;

        switch (hdr.type) {
        case LRDP_MSG_CLIENT_HELLO:
            if (payload.size() >= sizeof(LrdpClientHello)) {
                LrdpClientHello h{};
                memcpy(&h, payload.data(), sizeof(h));
                clientAudioEnabled_.store((hdr.flags & LRDP_HELLO_FLAG_ENABLE_AUDIO) != 0);
                if (cbs_.onClientHello) cbs_.onClientHello(sock->peerAddress(), h, hdr.flags);
            }
            break;
        case LRDP_MSG_REQUEST_IDR:
            if (cbs_.onRequestIDR) cbs_.onRequestIDR();
            break;
        case LRDP_MSG_RESIZE_REQUEST:
            if (payload.size() >= sizeof(LrdpResizeRequest) && cbs_.onResizeRequest) {
                LrdpResizeRequest req{};
                memcpy(&req, payload.data(), sizeof(req));
                cbs_.onResizeRequest(req);
            }
            break;
        case LRDP_MSG_MOUSE_MOVE:
            if (payload.size() >= sizeof(LrdpMouseMove) && cbs_.onMouseMove) {
                LrdpMouseMove ev{};
                memcpy(&ev, payload.data(), sizeof(ev));
                cbs_.onMouseMove(ev.normX, ev.normY);
            }
            break;
        case LRDP_MSG_MOUSE_BUTTON:
            if (payload.size() >= sizeof(LrdpMouseButtonEvent) && cbs_.onMouseButton) {
                LrdpMouseButtonEvent ev{};
                memcpy(&ev, payload.data(), sizeof(ev));
                cbs_.onMouseButton(ev.normX, ev.normY, ev.button, ev.down != 0, ev.clickCount);
            }
            break;
        case LRDP_MSG_MOUSE_WHEEL:
            if (payload.size() >= sizeof(LrdpMouseWheelEvent) && cbs_.onMouseWheel) {
                LrdpMouseWheelEvent ev{};
                memcpy(&ev, payload.data(), sizeof(ev));
                cbs_.onMouseWheel(ev.normX, ev.normY, ev.deltaX, ev.deltaY);
            }
            break;
        case LRDP_MSG_KEY_EVENT:
            if (payload.size() >= sizeof(LrdpKeyEvent) && cbs_.onKeyEvent) {
                LrdpKeyEvent ev{};
                memcpy(&ev, payload.data(), sizeof(ev));
                cbs_.onKeyEvent(ev.scanCode, ev.vkCode, ev.flags);
            }
            break;
        case LRDP_MSG_UNICODE_EVENT:
            if (payload.size() >= sizeof(LrdpUnicodeEvent) && cbs_.onUnicodeEvent) {
                LrdpUnicodeEvent ev{};
                memcpy(&ev, payload.data(), sizeof(ev));
                cbs_.onUnicodeEvent(ev.utf16Unit, ev.down != 0);
            }
            break;
        case LRDP_MSG_CURSOR_MODE:
            if (payload.size() >= 1 && cbs_.onCursorMode) {
                cbs_.onCursorMode(payload[0] != 0);
            }
            break;
        case LRDP_MSG_CLIPBOARD_TEXT:
            if (cbs_.onClipboardText) {
                cbs_.onClipboardText(std::string(reinterpret_cast<const char*>(payload.data()), payload.size()));
            }
            break;
        case LRDP_MSG_PING:
            if (payload.size() >= sizeof(LrdpPingPong)) {
                LrdpPingPong pp{};
                memcpy(&pp, payload.data(), sizeof(pp));
                pp.serverTimeUs = pal::monotonicTimeUs();
                sendPacket(LRDP_MSG_PONG, 0, &pp, sizeof(pp));
            }
            break;
        default:
            break;
        }
    }

    bool wasActive = false;
    {
        std::lock_guard<std::mutex> lk(clientMutex_);
        if (clientGen_ == gen && activeClient_ == sock) {
            activeClient_.reset();
            hasClient_.store(false);
            wasActive = true;
        }
    }
    sock->close();
    if (wasActive) {
        pal::logInfo("[HostSession] viewer disconnected");
        if (cbs_.onClientDisconnected) cbs_.onClientDisconnected();
    }
}

bool HostSession::sendPacket(LrdpMsgType type, uint32_t flags, const void* p1, size_t n1,
                             const void* p2, size_t n2) {
    std::shared_ptr<pal::TcpSocket> cli;
    {
        std::lock_guard<std::mutex> lk(clientMutex_);
        cli = activeClient_;
    }
    if (!cli || !cli->isValid()) return false;

    LrdpHeader hdr{};
    hdr.magic = LRDP_MAGIC;
    hdr.version = LRDP_PROTO_VERSION;
    hdr.type = static_cast<uint16_t>(type);
    hdr.flags = flags;
    hdr.payloadSize = static_cast<uint32_t>(n1 + n2);
    hdr.seq = ++seq_;

    std::lock_guard<std::mutex> slk(sendMutex_);
    if (!cli->writeAll(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr))) {
        cli->close();
        return false;
    }
    if (n1 > 0 && p1 && !cli->writeAll(reinterpret_cast<const uint8_t*>(p1), n1)) {
        cli->close();
        return false;
    }
    if (n2 > 0 && p2 && !cli->writeAll(reinterpret_cast<const uint8_t*>(p2), n2)) {
        cli->close();
        return false;
    }
    return true;
}

bool HostSession::sendServerHello(const LrdpServerHello& hello) {
    return sendPacket(LRDP_MSG_SERVER_HELLO, 0, &hello, sizeof(hello));
}

bool HostSession::sendVideoFrame(const LrdpVideoFrameMeta& metaIn, const uint8_t* data, size_t len) {
    LrdpVideoFrameMeta meta = metaIn;
    meta.frameIndex = ++frameIdx_;
    return sendPacket(LRDP_MSG_VIDEO_FRAME, meta.flags, &meta, sizeof(meta), data, len);
}

bool HostSession::sendAudioPcm(uint32_t sampleRate, uint16_t channels, uint16_t bitsPerSample,
                               const uint8_t* pcm, size_t bytes) {
    if (!hasClient_.load() || !clientAudioEnabled_.load() || !pcm || bytes == 0) return false;
    LrdpAudioMeta meta{ pal::monotonicTimeUs(), sampleRate, channels, bitsPerSample };
    return sendPacket(LRDP_MSG_AUDIO_PCM, 0, &meta, sizeof(meta), pcm, bytes);
}

bool HostSession::sendClipboardText(const std::string& utf8) {
    return sendPacket(LRDP_MSG_CLIPBOARD_TEXT, 0, utf8.data(), utf8.size());
}

} // namespace lrdp::base
