#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include "local_rdp_proto.h"
#include "pal_socket.h"

namespace lrdp::base {

struct HostSessionCallbacks {
    std::function<void(const std::string& peer, const LrdpClientHello&, uint32_t flags)> onClientHello;
    std::function<void()> onClientDisconnected;
    std::function<void()> onRequestIDR;
    std::function<void(const LrdpResizeRequest&)> onResizeRequest;
    std::function<void(float normX, float normY)> onMouseMove;
    std::function<void(float normX, float normY, uint8_t button, bool down, uint32_t clickCount)> onMouseButton;
    std::function<void(float normX, float normY, int32_t deltaX, int32_t deltaY)> onMouseWheel;
    std::function<void(uint16_t scanCode, uint16_t vkCode, uint32_t flags)> onKeyEvent;
    std::function<void(uint16_t utf16Unit, bool down)> onUnicodeEvent;
    std::function<void(bool showServerCursor)> onCursorMode;
    std::function<void(const std::string& utf8)> onClipboardText;
};

class HostSession {
public:
    HostSession() = default;
    ~HostSession();

    bool start(uint16_t port, HostSessionCallbacks callbacks);
    void stop();

    bool isRunning() const { return running_.load(); }
    bool hasActiveClient() const { return hasClient_.load(); }
    bool isClientAudioEnabled() const { return clientAudioEnabled_.load(); }

    bool sendServerHello(const LrdpServerHello& hello);
    bool sendVideoFrame(const LrdpVideoFrameMeta& meta, const uint8_t* data, size_t len);
    bool sendAudioPcm(uint32_t sampleRate, uint16_t channels, uint16_t bitsPerSample,
                      const uint8_t* pcm, size_t bytes);
    bool sendClipboardText(const std::string& utf8);

private:
    void acceptLoop();
    void clientReadLoop(std::shared_ptr<pal::TcpSocket> sock, uint64_t gen);
    bool sendPacket(LrdpMsgType type, uint32_t flags, const void* p1, size_t n1,
                    const void* p2 = nullptr, size_t n2 = 0);

    pal::TcpListener listener_;
    HostSessionCallbacks cbs_;
    std::atomic<bool> running_{false};
    std::atomic<bool> hasClient_{false};
    std::atomic<bool> clientAudioEnabled_{true};
    std::atomic<uint32_t> seq_{0};
    std::atomic<uint32_t> frameIdx_{0};

    std::mutex clientMutex_;
    std::shared_ptr<pal::TcpSocket> activeClient_;
    uint64_t clientGen_ = 0;

    std::mutex sendMutex_;
    std::thread acceptThread_;
};

} // namespace lrdp::base
