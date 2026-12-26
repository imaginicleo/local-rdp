#include "pal_socket.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <csignal>
#include <cstring>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <cstdio>
#include <mutex>

namespace lrdp::pal {

namespace {
#ifdef _WIN32
using NativeSock = SOCKET;
constexpr NativeSock kInvalidSock = INVALID_SOCKET;
inline void closeNative(NativeSock s) { closesocket(s); }
inline void shutdownNative(NativeSock s) { shutdown(s, SD_BOTH); }
#else
using NativeSock = int;
constexpr NativeSock kInvalidSock = -1;
inline void closeNative(NativeSock s) { ::close(s); }
inline void shutdownNative(NativeSock s) { ::shutdown(s, SHUT_RDWR); }
#endif
} // namespace

void TcpSocket::ensureNetworkInit() {
    static std::once_flag once;
    std::call_once(once, []() {
#ifdef _WIN32
        WSADATA wsa{};
        WSAStartup(MAKEWORD(2, 2), &wsa);
#else
        signal(SIGPIPE, SIG_IGN);
#endif
    });
}

TcpSocket::TcpSocket() : handle_(static_cast<intptr_t>(kInvalidSock)) {
    ensureNetworkInit();
}

TcpSocket::TcpSocket(intptr_t nativeHandle) : handle_(nativeHandle) {
    ensureNetworkInit();
    if (isValid()) {
        configureLowLatency();
    }
}

TcpSocket::~TcpSocket() {
    close();
}

TcpSocket::TcpSocket(TcpSocket&& other) noexcept
    : handle_(other.handle_), peerAddr_(std::move(other.peerAddr_)) {
    other.handle_ = static_cast<intptr_t>(kInvalidSock);
}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = other.handle_;
        peerAddr_ = std::move(other.peerAddr_);
        other.handle_ = static_cast<intptr_t>(kInvalidSock);
    }
    return *this;
}

bool TcpSocket::isValid() const {
    return static_cast<NativeSock>(handle_) != kInvalidSock;
}

void TcpSocket::configureLowLatency() {
    auto s = static_cast<NativeSock>(handle_);
    int yes = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&yes), sizeof(yes));
#ifdef __APPLE__
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#endif
    int bufSize = 8 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
}

bool TcpSocket::connectTo(const std::string& host, uint16_t port, int /*timeoutMs*/) {
    close();
    ensureNetworkInit();

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char portStr[16];
    snprintf(portStr, sizeof(portStr), "%u", port);

    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), portStr, &hints, &res) != 0 || !res) {
        return false;
    }

    NativeSock s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == kInvalidSock) {
        freeaddrinfo(res);
        return false;
    }

    handle_ = static_cast<intptr_t>(s);
    configureLowLatency();

    if (::connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0) {
        freeaddrinfo(res);
        close();
        return false;
    }
    freeaddrinfo(res);
    peerAddr_ = host + ":" + portStr;
    return true;
}

void TcpSocket::close() {
    if (isValid()) {
        auto s = static_cast<NativeSock>(handle_);
        handle_ = static_cast<intptr_t>(kInvalidSock);
        shutdownNative(s);
        closeNative(s);
    }
}

bool TcpSocket::readExact(uint8_t* dst, size_t len) {
    if (!isValid()) return false;
    auto s = static_cast<NativeSock>(handle_);
    size_t got = 0;
    while (got < len) {
        auto n = ::recv(s, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (n > 0) {
            got += static_cast<size_t>(n);
        } else {
#ifndef _WIN32
            if (n < 0 && errno == EINTR) continue;
#endif
            return false;
        }
    }
    return true;
}

bool TcpSocket::writeAll(const uint8_t* src, size_t len) {
    if (!isValid()) return false;
    auto s = static_cast<NativeSock>(handle_);
    size_t sent = 0;
    while (sent < len) {
        auto n = ::send(s, reinterpret_cast<const char*>(src + sent), static_cast<int>(len - sent), 0);
        if (n > 0) {
            sent += static_cast<size_t>(n);
        } else {
#ifndef _WIN32
            if (n < 0 && errno == EINTR) continue;
#endif
            return false;
        }
    }
    return true;
}

TcpListener::TcpListener() : handle_(static_cast<intptr_t>(kInvalidSock)) {}

TcpListener::~TcpListener() {
    close();
}

bool TcpListener::isListening() const {
    return static_cast<NativeSock>(handle_) != kInvalidSock;
}

bool TcpListener::listenOn(uint16_t port, int backlog) {
    close();
    TcpSocket dummy; // triggers network init
    (void)dummy;

    NativeSock s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == kInvalidSock) return false;

    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&yes), sizeof(yes));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
        ::listen(s, backlog) != 0) {
        closeNative(s);
        return false;
    }

    handle_ = static_cast<intptr_t>(s);
    return true;
}

std::unique_ptr<TcpSocket> TcpListener::acceptClient() {
    if (!isListening()) return nullptr;
    auto s = static_cast<NativeSock>(handle_);
    sockaddr_in caddr{};
    socklen_t len = sizeof(caddr);
    NativeSock cfd = ::accept(s, reinterpret_cast<sockaddr*>(&caddr), &len);
    if (cfd == kInvalidSock) return nullptr;

    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &caddr.sin_addr, ip, sizeof(ip));
    auto sock = std::make_unique<TcpSocket>(static_cast<intptr_t>(cfd));
    sock->setPeerAddress(std::string(ip) + ":" + std::to_string(ntohs(caddr.sin_port)));
    return sock;
}

void TcpListener::close() {
    if (isListening()) {
        auto s = static_cast<NativeSock>(handle_);
        handle_ = static_cast<intptr_t>(kInvalidSock);
        shutdownNative(s);
        closeNative(s);
    }
}

} // namespace lrdp::pal
