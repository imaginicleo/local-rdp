#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace lrdp::pal {

/// Platform-neutral TCP stream socket (Winsock2 on Windows, POSIX on macOS/Linux).
class TcpSocket {
public:
    TcpSocket();
    explicit TcpSocket(intptr_t nativeHandle);
    ~TcpSocket();

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;

    bool connectTo(const std::string& host, uint16_t port, int timeoutMs = 5000);
    bool isValid() const;
    void close();

    bool readExact(uint8_t* dst, size_t len);
    bool writeAll(const uint8_t* src, size_t len);

    std::string peerAddress() const { return peerAddr_; }
    void setPeerAddress(std::string addr) { peerAddr_ = std::move(addr); }

private:
    static void ensureNetworkInit();
    void configureLowLatency();

    intptr_t handle_ = -1;
    std::string peerAddr_;
};

/// Platform-neutral TCP server listener.
class TcpListener {
public:
    TcpListener();
    ~TcpListener();

    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;

    bool listenOn(uint16_t port, int backlog = 8);
    std::unique_ptr<TcpSocket> acceptClient();
    void close();
    bool isListening() const;

private:
    intptr_t handle_ = -1;
};

} // namespace lrdp::pal
