#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include "local_rdp_proto.h"
#include "pal_socket.h"

namespace lrdp::base {

struct ViewerSessionCallbacks {
    std::function<void(const LrdpServerHello&)> onServerHello;
    std::function<void(const LrdpVideoFrameMeta&, const uint8_t*, size_t)> onVideoFrame;
    std::function<void(const LrdpAudioMeta&, const uint8_t*, size_t)> onAudioPcm;
    std::function<void(const LrdpPingPong&)> onPong;
    std::function<void(const std::string&)> onClipboardText;
    std::function<void()> onDisconnected;
};

class ViewerSession {
public:
    ViewerSession() = default;
    ~ViewerSession();

    bool connectTo(const std::string& host, uint16_t port, ViewerSessionCallbacks callbacks);
    void disconnect();
    bool isConnected() const { return connected_.load(); }

    bool sendClientHello(const LrdpClientHello& hello, uint32_t flags);
    bool sendRequestIDR();
    bool sendResizeRequest(uint32_t width, uint32_t height, uint32_t scaleFactor, uint32_t fps);
    bool sendMouseMove(float normX, float normY);
    bool sendMouseButton(float normX, float normY, uint8_t button, bool down, uint32_t clickCount = 0);
    bool sendMouseWheel(float normX, float normY, int32_t deltaX, int32_t deltaY);
    bool sendKeyEvent(uint16_t scanCode, uint16_t vkCode, uint32_t flags);
    bool sendUnicodeEvent(uint16_t utf16Unit, bool down);
    bool sendCursorMode(bool showServerCursor);
    bool sendClipboardText(const std::string& utf8);
    bool sendPing();

private:
    bool sendPacket(LrdpMsgType type, uint32_t flags, const void* payload, uint32_t payloadSize);
    void readLoop();

    pal::TcpSocket sock_;
    std::atomic<bool> connected_{false};
    std::atomic<bool> stopping_{false};
    std::atomic<uint32_t> seq_{0};
    std::mutex sendMutex_;
    std::thread readThread_;
    ViewerSessionCallbacks cbs_;
};

} // namespace lrdp::base
