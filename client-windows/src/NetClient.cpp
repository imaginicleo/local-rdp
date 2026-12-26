#include "NetClient.h"
#include <chrono>
#include <cstdio>
#include <cstring>

uint64_t monotonicTimeUs() {
    using namespace std::chrono;
    return static_cast<uint64_t>(duration_cast<microseconds>(steady_clock::now().time_since_epoch()).count());
}

NetClient::NetClient() {
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
}

NetClient::~NetClient() {
    disconnect();
    WSACleanup();
}

bool NetClient::connectTo(const std::string& host, uint16_t port, NetCallbacks callbacks) {
    disconnect();
    callbacks_ = std::move(callbacks);
    stopping_.store(false);

    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;

    char portStr[16];
    snprintf(portStr, sizeof(portStr), "%u", port);

    addrinfo* res = nullptr;
    if (getaddrinfo(host.c_str(), portStr, &hints, &res) != 0 || !res) {
        fprintf(stderr, "[NetClient] getaddrinfo(%s:%u) failed\n", host.c_str(), port);
        return false;
    }

    SOCKET s = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (s == INVALID_SOCKET) {
        freeaddrinfo(res);
        return false;
    }

    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
    int bufSize = 8 * 1024 * 1024;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));
    setsockopt(s, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&bufSize), sizeof(bufSize));

    if (connect(s, res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0) {
        fprintf(stderr, "[NetClient] connect(%s:%u) failed WSA=%d\n", host.c_str(), port, WSAGetLastError());
        closesocket(s);
        freeaddrinfo(res);
        return false;
    }
    freeaddrinfo(res);

    sock_ = s;
    connected_.store(true);
    readThread_ = std::thread(&NetClient::readLoop, this);
    return true;
}

void NetClient::disconnect() {
    stopping_.store(true);
    connected_.store(false);
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (sock_ != INVALID_SOCKET) {
            shutdown(sock_, SD_BOTH);
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }
    if (readThread_.joinable()) {
        if (readThread_.get_id() != std::this_thread::get_id()) {
            readThread_.join();
        } else {
            readThread_.detach();
        }
    }
}

bool NetClient::sendPacket(LrdpMsgType type, uint32_t flags, const void* payload, uint32_t payloadSize) {
    if (!connected_.load()) return false;

    LrdpHeader hdr{};
    hdr.magic = LRDP_MAGIC;
    hdr.version = LRDP_PROTO_VERSION;
    hdr.type = static_cast<uint16_t>(type);
    hdr.flags = flags;
    hdr.payloadSize = payloadSize;
    hdr.seq = ++seq_;

    std::lock_guard<std::mutex> lk(sendMutex_);
    if (sock_ == INVALID_SOCKET) return false;

    auto sendAll = [&](const uint8_t* ptr, size_t len) -> bool {
        size_t sent = 0;
        while (sent < len) {
            int n = send(sock_, reinterpret_cast<const char*>(ptr + sent), static_cast<int>(len - sent), 0);
            if (n <= 0) return false;
            sent += static_cast<size_t>(n);
        }
        return true;
    };

    if (!sendAll(reinterpret_cast<const uint8_t*>(&hdr), sizeof(hdr))) {
        connected_.store(false);
        return false;
    }
    if (payloadSize > 0 && payload != nullptr) {
        if (!sendAll(reinterpret_cast<const uint8_t*>(payload), payloadSize)) {
            connected_.store(false);
            return false;
        }
    }
    return true;
}

bool NetClient::recvExact(uint8_t* dst, size_t len) {
    size_t got = 0;
    while (got < len) {
        int n = recv(sock_, reinterpret_cast<char*>(dst + got), static_cast<int>(len - got), 0);
        if (n <= 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

void NetClient::readLoop() {
    std::vector<uint8_t> payload;
    while (!stopping_.load()) {
        LrdpHeader hdr{};
        if (!recvExact(reinterpret_cast<uint8_t*>(&hdr), sizeof(hdr))) {
            break;
        }
        if (hdr.magic != LRDP_MAGIC || hdr.payloadSize > LRDP_MAX_PAYLOAD) {
            fprintf(stderr, "[NetClient] invalid packet header magic=0x%08x size=%u\n", hdr.magic, hdr.payloadSize);
            break;
        }
        payload.resize(hdr.payloadSize);
        if (hdr.payloadSize > 0 && !recvExact(payload.data(), hdr.payloadSize)) {
            break;
        }

        switch (hdr.type) {
        case LRDP_MSG_SERVER_HELLO:
            if (payload.size() >= sizeof(LrdpServerHello) && callbacks_.onServerHello) {
                LrdpServerHello hello{};
                memcpy(&hello, payload.data(), sizeof(hello));
                callbacks_.onServerHello(hello);
            }
            break;
        case LRDP_MSG_VIDEO_FRAME:
            if (payload.size() > sizeof(LrdpVideoFrameMeta) && callbacks_.onVideoFrame) {
                LrdpVideoFrameMeta meta{};
                memcpy(&meta, payload.data(), sizeof(meta));
                callbacks_.onVideoFrame(meta, payload.data() + sizeof(meta), payload.size() - sizeof(meta));
            }
            break;
        case LRDP_MSG_AUDIO_PCM:
            if (payload.size() > sizeof(LrdpAudioMeta) && callbacks_.onAudioPcm) {
                LrdpAudioMeta meta{};
                memcpy(&meta, payload.data(), sizeof(meta));
                callbacks_.onAudioPcm(meta, payload.data() + sizeof(meta), payload.size() - sizeof(meta));
            }
            break;
        case LRDP_MSG_PONG:
            if (payload.size() >= sizeof(LrdpPingPong) && callbacks_.onPong) {
                LrdpPingPong pp{};
                memcpy(&pp, payload.data(), sizeof(pp));
                callbacks_.onPong(pp);
            }
            break;
        case LRDP_MSG_CLIPBOARD_TEXT:
            if (callbacks_.onClipboardText) {
                std::string text(reinterpret_cast<const char*>(payload.data()), payload.size());
                callbacks_.onClipboardText(text);
            }
            break;
        default:
            break;
        }
    }

    connected_.store(false);
    if (!stopping_.load() && callbacks_.onDisconnected) {
        callbacks_.onDisconnected();
    }
}

bool NetClient::sendClientHello(const LrdpClientHello& hello, uint32_t flags) {
    return sendPacket(LRDP_MSG_CLIENT_HELLO, flags, &hello, sizeof(hello));
}

bool NetClient::sendRequestIDR() {
    return sendPacket(LRDP_MSG_REQUEST_IDR, 0, nullptr, 0);
}

bool NetClient::sendResizeRequest(uint32_t width, uint32_t height, uint32_t scaleFactor, uint32_t fps) {
    LrdpResizeRequest req{};
    req.width = width;
    req.height = height;
    req.scaleFactor = scaleFactor;
    req.fps = fps;
    return sendPacket(LRDP_MSG_RESIZE_REQUEST, 0, &req, sizeof(req));
}

bool NetClient::sendMouseMove(float normX, float normY) {
    LrdpMouseMove ev{};
    ev.normX = normX;
    ev.normY = normY;
    ev.flags = 0;
    return sendPacket(LRDP_MSG_MOUSE_MOVE, 0, &ev, sizeof(ev));
}

bool NetClient::sendMouseButton(float normX, float normY, uint8_t button, bool down, uint32_t clickCount) {
    LrdpMouseButtonEvent ev{};
    ev.normX = normX;
    ev.normY = normY;
    ev.button = button;
    ev.down = down ? 1 : 0;
    ev.reserved = 0;
    ev.clickCount = clickCount;
    return sendPacket(LRDP_MSG_MOUSE_BUTTON, 0, &ev, sizeof(ev));
}

bool NetClient::sendMouseWheel(float normX, float normY, int32_t deltaX, int32_t deltaY) {
    LrdpMouseWheelEvent ev{};
    ev.normX = normX;
    ev.normY = normY;
    ev.deltaX = deltaX;
    ev.deltaY = deltaY;
    return sendPacket(LRDP_MSG_MOUSE_WHEEL, 0, &ev, sizeof(ev));
}

bool NetClient::sendKeyEvent(uint16_t scanCode, uint16_t vkCode, uint32_t flags) {
    LrdpKeyEvent ev{};
    ev.scanCode = scanCode;
    ev.vkCode = vkCode;
    ev.flags = flags;
    return sendPacket(LRDP_MSG_KEY_EVENT, 0, &ev, sizeof(ev));
}

bool NetClient::sendUnicodeEvent(uint16_t utf16Unit, bool down) {
    LrdpUnicodeEvent ev{};
    ev.utf16Unit = utf16Unit;
    ev.down = down ? 1 : 0;
    ev.reserved = 0;
    return sendPacket(LRDP_MSG_UNICODE_EVENT, 0, &ev, sizeof(ev));
}

bool NetClient::sendCursorMode(bool showServerCursor) {
    LrdpCursorMode cm{};
    cm.showServerCursor = showServerCursor ? 1 : 0;
    return sendPacket(LRDP_MSG_CURSOR_MODE, 0, &cm, sizeof(cm));
}

bool NetClient::sendClipboardText(const std::string& utf8) {
    return sendPacket(LRDP_MSG_CLIPBOARD_TEXT, 0, utf8.data(), static_cast<uint32_t>(utf8.size()));
}

bool NetClient::sendPing() {
    LrdpPingPong pp{};
    pp.clientTimeUs = monotonicTimeUs();
    pp.serverTimeUs = 0;
    return sendPacket(LRDP_MSG_PING, 0, &pp, sizeof(pp));
}
