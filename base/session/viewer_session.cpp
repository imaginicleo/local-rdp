#include "viewer_session.h"
#include "pal_time.h"
#include <cstring>
#include <vector>

namespace lrdp::base {

ViewerSession::~ViewerSession() {
    disconnect();
}

bool ViewerSession::connectTo(const std::string& host, uint16_t port, ViewerSessionCallbacks callbacks) {
    disconnect();
    cbs_ = std::move(callbacks);
    stopping_.store(false);
    seq_.store(0);

    if (!sock_.connectTo(host, port)) {
        return false;
    }
    connected_.store(true);
    readThread_ = std::thread(&ViewerSession::readLoop, this);
    return true;
}

void ViewerSession::disconnect() {
    stopping_.store(true);
    connected_.store(false);
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        sock_.close();
    }
    if (readThread_.joinable()) {
        if (readThread_.get_id() != std::this_thread::get_id()) {
            readThread_.join();
        } else {
            readThread_.detach();
        }
    }
}

bool ViewerSession::sendPacket(LrdpMsgType type, uint32_t flags, const void* payload, uint32_t payloadSize) {
    if (!connected_.load()) return false;
    LrdpHeader hdr{};
    hdr.magic = LRDP_MAGIC;
    hdr.version = LRDP_PROTO_VERSION;
    hdr.type = static_cast<uint16_t>(type);
    hdr.flags = flags;
    hdr.payloadSize = payloadSize;
    hdr.seq = ++seq_;

    std::lock_guard<std::mutex> lk(sendMutex_);
    if (!sock_.isValid()) return false;
    if (!sock_.writeAll(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr))) {
        connected_.store(false);
        return false;
    }
    if (payloadSize > 0 && payload) {
        if (!sock_.writeAll(reinterpret_cast<const uint8_t*>(payload), payloadSize)) {
            connected_.store(false);
            return false;
        }
    }
    return true;
}

void ViewerSession::readLoop() {
    std::vector<uint8_t> payload;
    while (!stopping_.load()) {
        LrdpHeader hdr{};
        if (!sock_.readExact(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) break;
        if (hdr.magic != LRDP_MAGIC || hdr.payloadSize > LRDP_MAX_PAYLOAD) break;
        payload.resize(hdr.payloadSize);
        if (hdr.payloadSize > 0 && !sock_.readExact(payload.data(), hdr.payloadSize)) break;

        switch (hdr.type) {
        case LRDP_MSG_SERVER_HELLO:
            if (payload.size() >= sizeof(LrdpServerHello) && cbs_.onServerHello) {
                LrdpServerHello h{};
                memcpy(&h, payload.data(), sizeof(h));
                cbs_.onServerHello(h);
            }
            break;
        case LRDP_MSG_VIDEO_FRAME:
            if (payload.size() > sizeof(LrdpVideoFrameMeta) && cbs_.onVideoFrame) {
                LrdpVideoFrameMeta m{};
                memcpy(&m, payload.data(), sizeof(m));
                cbs_.onVideoFrame(m, payload.data() + sizeof(m), payload.size() - sizeof(m));
            }
            break;
        case LRDP_MSG_AUDIO_PCM:
            if (payload.size() > sizeof(LrdpAudioMeta) && cbs_.onAudioPcm) {
                LrdpAudioMeta m{};
                memcpy(&m, payload.data(), sizeof(m));
                cbs_.onAudioPcm(m, payload.data() + sizeof(m), payload.size() - sizeof(m));
            }
            break;
        case LRDP_MSG_PONG:
            if (payload.size() >= sizeof(LrdpPingPong) && cbs_.onPong) {
                LrdpPingPong pp{};
                memcpy(&pp, payload.data(), sizeof(pp));
                cbs_.onPong(pp);
            }
            break;
        case LRDP_MSG_CLIPBOARD_TEXT:
            if (cbs_.onClipboardText) {
                cbs_.onClipboardText(std::string(reinterpret_cast<const char*>(payload.data()), payload.size()));
            }
            break;
        default:
            break;
        }
    }

    connected_.store(false);
    if (!stopping_.load() && cbs_.onDisconnected) {
        cbs_.onDisconnected();
    }
}

bool ViewerSession::sendClientHello(const LrdpClientHello& hello, uint32_t flags) {
    return sendPacket(LRDP_MSG_CLIENT_HELLO, flags, &hello, sizeof(hello));
}
bool ViewerSession::sendRequestIDR() {
    return sendPacket(LRDP_MSG_REQUEST_IDR, 0, nullptr, 0);
}
bool ViewerSession::sendResizeRequest(uint32_t w, uint32_t h, uint32_t scale, uint32_t fps) {
    LrdpResizeRequest req{ w, h, scale, fps };
    return sendPacket(LRDP_MSG_RESIZE_REQUEST, 0, &req, sizeof(req));
}
bool ViewerSession::sendMouseMove(float nx, float ny) {
    LrdpMouseMove ev{ nx, ny, 0 };
    return sendPacket(LRDP_MSG_MOUSE_MOVE, 0, &ev, sizeof(ev));
}
bool ViewerSession::sendMouseButton(float nx, float ny, uint8_t btn, bool down, uint32_t clicks) {
    LrdpMouseButtonEvent ev{ nx, ny, btn, static_cast<uint8_t>(down ? 1 : 0), 0, clicks };
    return sendPacket(LRDP_MSG_MOUSE_BUTTON, 0, &ev, sizeof(ev));
}
bool ViewerSession::sendMouseWheel(float nx, float ny, int32_t dx, int32_t dy) {
    LrdpMouseWheelEvent ev{ nx, ny, dx, dy };
    return sendPacket(LRDP_MSG_MOUSE_WHEEL, 0, &ev, sizeof(ev));
}
bool ViewerSession::sendKeyEvent(uint16_t scan, uint16_t vk, uint32_t flags) {
    LrdpKeyEvent ev{ scan, vk, flags };
    return sendPacket(LRDP_MSG_KEY_EVENT, 0, &ev, sizeof(ev));
}
bool ViewerSession::sendUnicodeEvent(uint16_t unit, bool down) {
    LrdpUnicodeEvent ev{ unit, static_cast<uint8_t>(down ? 1 : 0), 0 };
    return sendPacket(LRDP_MSG_UNICODE_EVENT, 0, &ev, sizeof(ev));
}
bool ViewerSession::sendCursorMode(bool showServerCursor) {
    LrdpCursorMode cm{};
    cm.showServerCursor = showServerCursor ? 1 : 0;
    return sendPacket(LRDP_MSG_CURSOR_MODE, 0, &cm, sizeof(cm));
}
bool ViewerSession::sendClipboardText(const std::string& utf8) {
    return sendPacket(LRDP_MSG_CLIPBOARD_TEXT, 0, utf8.data(), static_cast<uint32_t>(utf8.size()));
}
bool ViewerSession::sendPing() {
    LrdpPingPong pp{ pal::monotonicTimeUs(), 0 };
    return sendPacket(LRDP_MSG_PING, 0, &pp, sizeof(pp));
}

} // namespace lrdp::base
