#include "rdp_protocol.h"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace lrdp::rdp {

void appendU16LE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
}

void appendU32LE(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(static_cast<uint8_t>(v & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
}

void appendU16BE(std::vector<uint8_t>& out, uint16_t v) {
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<uint8_t>(v & 0xFF));
}

uint16_t readU16LE(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t readU32LE(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint16_t readU16BE(const uint8_t* p) {
    return (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]);
}

static void appendBytes(std::vector<uint8_t>& out, const void* src, size_t n) {
    if (n == 0 || !src) return;
    const auto* b = static_cast<const uint8_t*>(src);
    out.insert(out.end(), b, b + n);
}

static void appendSpan(std::vector<uint8_t>& out, std::span<const uint8_t> s) {
    out.insert(out.end(), s.begin(), s.end());
}

std::vector<uint8_t> makeTpkt(std::span<const uint8_t> payload) {
    std::vector<uint8_t> out;
    out.reserve(4 + payload.size());
    out.push_back(3);
    out.push_back(0);
    appendU16BE(out, static_cast<uint16_t>(payload.size() + 4));
    appendSpan(out, payload);
    return out;
}

std::vector<uint8_t> makePerLength(size_t n) {
    if (n < 128) return { static_cast<uint8_t>(n) };
    return { static_cast<uint8_t>(0x80 | ((n >> 8) & 0x7F)), static_cast<uint8_t>(n & 0xFF) };
}

bool takePerLength(const uint8_t*& p, size_t& rem, size_t& outLen) {
    if (rem == 0) return false;
    if ((p[0] & 0x80) == 0) {
        outLen = p[0];
        p += 1;
        rem -= 1;
        return true;
    }
    if (rem < 2) return false;
    outLen = (static_cast<size_t>(p[0] & 0x7F) << 8) | static_cast<size_t>(p[1]);
    p += 2;
    rem -= 2;
    return true;
}

std::vector<uint8_t> makeBerValue(std::span<const uint8_t> tag, std::span<const uint8_t> payload) {
    std::vector<uint8_t> out;
    out.reserve(tag.size() + 3 + payload.size());
    appendSpan(out, tag);
    size_t n = payload.size();
    if (n < 128) {
        out.push_back(static_cast<uint8_t>(n));
    } else if (n <= 255) {
        out.push_back(0x81);
        out.push_back(static_cast<uint8_t>(n));
    } else {
        out.push_back(0x82);
        out.push_back(static_cast<uint8_t>((n >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(n & 0xFF));
    }
    appendSpan(out, payload);
    return out;
}

std::vector<uint8_t> makeBerInt(int value) {
    std::vector<uint8_t> p;
    if (value <= 127) {
        p.push_back(static_cast<uint8_t>(value));
    } else {
        uint8_t hi = static_cast<uint8_t>((value >> 8) & 0xFF);
        uint8_t lo = static_cast<uint8_t>(value & 0xFF);
        if (hi & 0x80) p.push_back(0);
        p.push_back(hi);
        p.push_back(lo);
    }
    const uint8_t tag = 0x02;
    return makeBerValue({&tag, 1}, p);
}

bool takeBer(const uint8_t*& p, size_t& rem, const uint8_t* tag, size_t tagLen,
             const uint8_t*& valOut, size_t& valLenOut) {
    if (rem < tagLen + 1 || memcmp(p, tag, tagLen) != 0) return false;
    const uint8_t* cur = p + tagLen;
    size_t r = rem - tagLen;
    size_t n = cur[0];
    size_t off = 1;
    if (n & 0x80) {
        size_t count = n & 0x7F;
        if (count < 1 || count > 3 || r < 1 + count) return false;
        n = 0;
        for (size_t i = 0; i < count; ++i) n = (n << 8) | cur[1 + i];
        off += count;
    }
    if (n > r - off) return false;
    valOut = cur + off;
    valLenOut = n;
    p = cur + off + n;
    rem = r - off - n;
    return true;
}

std::vector<uint8_t> utf8ToUtf16LeBytes(std::string_view utf8) {
    std::vector<uint8_t> out;
    out.reserve(utf8.size() * 2);
    size_t i = 0;
    while (i < utf8.size()) {
        uint32_t cp = 0;
        uint8_t c = static_cast<uint8_t>(utf8[i]);
        if (c < 0x80) { cp = c; i += 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < utf8.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<uint8_t>(utf8[i + 1]) & 0x3F); i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < utf8.size()) {
            cp = ((c & 0x0F) << 12) | ((static_cast<uint8_t>(utf8[i + 1]) & 0x3F) << 6) | (static_cast<uint8_t>(utf8[i + 2]) & 0x3F); i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < utf8.size()) {
            cp = ((c & 0x07) << 18) | ((static_cast<uint8_t>(utf8[i + 1]) & 0x3F) << 12) |
                 ((static_cast<uint8_t>(utf8[i + 2]) & 0x3F) << 6) | (static_cast<uint8_t>(utf8[i + 3]) & 0x3F); i += 4;
        } else { i += 1; continue; }
        if (cp <= 0xFFFF) {
            appendU16LE(out, static_cast<uint16_t>(cp));
        } else {
            cp -= 0x10000;
            appendU16LE(out, static_cast<uint16_t>(0xD800 | (cp >> 10)));
            appendU16LE(out, static_cast<uint16_t>(0xDC00 | (cp & 0x3FF)));
        }
    }
    return out;
}

std::string utf16LeBytesToUtf8(std::span<const uint8_t> utf16le) {
    std::string out;
    out.reserve(utf16le.size() / 2);
    size_t i = 0;
    while (i + 1 < utf16le.size()) {
        uint32_t u = readU16LE(utf16le.data() + i);
        i += 2;
        if (u == 0) break;
        if (u >= 0xD800 && u <= 0xDBFF && i + 1 < utf16le.size()) {
            uint32_t low = readU16LE(utf16le.data() + i);
            if (low >= 0xDC00 && low <= 0xDFFF) {
                i += 2;
                u = 0x10000 + (((u - 0xD800) << 10) | (low - 0xDC00));
            }
        }
        if (u < 0x80) {
            out.push_back(static_cast<char>(u));
        } else if (u < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (u >> 6)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        } else if (u <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (u >> 12)));
            out.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (u >> 18)));
            out.push_back(static_cast<char>(0x80 | ((u >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        }
    }
    return out;
}

static int normalizeScalePercent(uint32_t desktop, uint32_t device) {
    if (desktop < 100 || desktop > 500 || (device != 100 && device != 140 && device != 180)) {
        return 0;
    }
    return static_cast<int>(desktop);
}

bool parseX224ConnectionRequest(const uint8_t* data, size_t len, uint32_t& requestedProtocols) {
    requestedProtocols = 0;
    if (len < 7 || data[1] != 0xE0 || static_cast<size_t>(data[0]) + 1 != len) return false;
    const uint8_t* p = data + 7;
    size_t rem = len - 7;
    if (rem > 0 && p[0] != 1) {
        bool found = false;
        for (size_t i = 0; i + 1 < rem; ++i) {
            if (p[i] == '\r' && p[i + 1] == '\n') {
                p += i + 2;
                rem -= i + 2;
                found = true;
                break;
            }
        }
        if (!found) return false;
    }
    if (rem > 0) {
        if (rem < 8 || p[0] != 1 || readU16LE(p + 2) != 8) return false;
        requestedProtocols = readU32LE(p + 4);
    }
    return true;
}

uint32_t selectSecurityProtocol(uint32_t requested, bool allowNla) {
    if (allowNla) {
        if (requested & kProtocolHybridEx) return kProtocolHybridEx;
        if (requested & kProtocolHybrid) return kProtocolHybrid;
    }
    if (requested & kProtocolSsl) return kProtocolSsl;
    return 0;
}

std::vector<uint8_t> buildX224ConnectionConfirm(uint32_t selectedProtocol, bool failure) {
    std::vector<uint8_t> resp = {
        14, 0xD0, 0, 0, 0, 0, 0,
        static_cast<uint8_t>(failure ? 3 : 2),
        static_cast<uint8_t>(failure ? 0 : 0x03),
        8, 0,
        static_cast<uint8_t>(selectedProtocol & 0xFF),
        static_cast<uint8_t>((selectedProtocol >> 8) & 0xFF),
        static_cast<uint8_t>((selectedProtocol >> 16) & 0xFF),
        static_cast<uint8_t>((selectedProtocol >> 24) & 0xFF)
    };
    return makeTpkt(resp);
}

bool parseMcsConnectInitial(const uint8_t* data, size_t len, ClientData& out, std::string& err) {
    out = ClientData{};
    if (len < 3 || data[0] != 2 || data[1] != 0xF0 || data[2] != 0x80) {
        err = "invalid X.224 data header";
        return false;
    }
    const uint8_t* p = data + 3;
    size_t rem = len - 3;
    const uint8_t tagConnect[2] = { 0x7F, 0x65 };
    const uint8_t* val = nullptr;
    size_t valLen = 0;
    if (!takeBer(p, rem, tagConnect, 2, val, valLen) || rem != 0) {
        err = "invalid MCS Connect-Initial BER";
        return false;
    }
    const uint8_t skipTags[6] = { 0x04, 0x04, 0x01, 0x30, 0x30, 0x30 };
    const uint8_t* cur = val;
    size_t curRem = valLen;
    for (uint8_t t : skipTags) {
        const uint8_t* dummy = nullptr;
        size_t dummyLen = 0;
        if (!takeBer(cur, curRem, &t, 1, dummy, dummyLen)) {
            err = "truncated MCS Connect-Initial fields";
            return false;
        }
    }
    const uint8_t tagOctet = 0x04;
    const uint8_t* gcc = nullptr;
    size_t gccLen = 0;
    if (!takeBer(cur, curRem, &tagOctet, 1, gcc, gccLen) || curRem != 0) {
        err = "missing GCC userData";
        return false;
    }
    size_t ducaPos = std::string::npos;
    for (size_t i = 0; i + 4 <= gccLen; ++i) {
        if (memcmp(gcc + i, "Duca", 4) == 0) { ducaPos = i; break; }
    }
    if (ducaPos == std::string::npos) { err = "missing Duca marker"; return false; }

    const uint8_t* bp = gcc + ducaPos + 4;
    size_t brem = gccLen - (ducaPos + 4);
    size_t blocksLen = 0;
    if (!takePerLength(bp, brem, blocksLen) || blocksLen != brem) {
        err = "invalid GCC block PER length";
        return false;
    }

    int extendedScale = 0;
    while (brem > 0) {
        if (brem < 4) { err = "truncated GCC block header"; return false; }
        uint16_t kind = readU16LE(bp);
        uint16_t size = readU16LE(bp + 2);
        if (size < 4 || size > brem) { err = "invalid GCC block size"; return false; }
        const uint8_t* b = bp + 4;
        size_t blen = size - 4;
        switch (kind) {
        case 0xC001: {
            if (blen < 142) { err = "CS_CORE too short"; return false; }
            out.protocolVersion = readU32LE(b);
            out.width = readU16LE(b + 4);
            out.height = readU16LE(b + 6);
            out.clientBuild = readU32LE(b + 16);
            out.gfxSupported = (readU16LE(b + 140) & 0x0100) != 0;
            if (blen >= 230) {
                int sp = normalizeScalePercent(readU32LE(b + 222), readU32LE(b + 226));
                if (sp > 0) out.scalePercent = sp;
            }
            break;
        }
        case 0xC003: {
            if (blen < 4) { err = "truncated CS_NET"; return false; }
            uint32_t count = readU32LE(b);
            if (count > 31 || blen != 4 + 12 * static_cast<size_t>(count)) {
                err = "invalid CS_NET count";
                return false;
            }
            for (uint32_t i = 0; i < count; ++i) {
                const char* cname = reinterpret_cast<const char*>(b + 4 + i * 12);
                size_t clen = 0;
                while (clen < 8 && cname[clen] != '\0') ++clen;
                std::string name(cname, clen);
                out.channels.push_back(name);
                uint16_t chId = static_cast<uint16_t>(1004 + i);
                if (name == "drdynvc") out.dvcChannel = chId;
                else if (name == "cliprdr") out.clipboardChannel = chId;
                else if (name == "rdpsnd") out.audioChannel = chId;
            }
            break;
        }
        case 0xC008: {
            if (blen == 32 && readU32LE(b) == 0 && readU32LE(b + 4) == 20 && readU32LE(b + 8) == 1) {
                int sp = normalizeScalePercent(readU32LE(b + 24), readU32LE(b + 28));
                if (sp > 0) extendedScale = sp;
            }
            break;
        }
        default: break;
        }
        bp += size;
        brem -= size;
    }
    if (extendedScale > 0) out.scalePercent = extendedScale;
    if (!out.gfxSupported || out.dvcChannel == 0) {
        err = "RDPGFX + drdynvc required";
        return false;
    }
    if (out.width < 2 || out.height < 2 || out.width > 8192 || out.height > 8192) {
        err = "invalid desktop dimensions";
        return false;
    }
    return true;
}

static std::vector<uint8_t> makeBlock(uint16_t kind, std::span<const uint8_t> payload) {
    std::vector<uint8_t> out;
    out.reserve(4 + payload.size());
    appendU16LE(out, kind);
    appendU16LE(out, static_cast<uint16_t>(4 + payload.size()));
    appendSpan(out, payload);
    return out;
}

std::vector<uint8_t> buildMcsConnectResponse(const ClientData& client, uint32_t requestedProtocols) {
    std::vector<uint8_t> core;
    appendU32LE(core, 0x00080004);
    appendU32LE(core, requestedProtocols);
    appendU32LE(core, 0);

    std::vector<uint8_t> sec(8, 0);
    std::vector<uint8_t> net;
    appendU16LE(net, kIoChannel);
    appendU16LE(net, static_cast<uint16_t>(client.channels.size()));
    for (size_t i = 0; i < client.channels.size(); ++i) appendU16LE(net, static_cast<uint16_t>(1004 + i));
    if (client.channels.size() % 2 != 0) appendU16LE(net, 0);

    std::vector<uint8_t> blocks;
    appendSpan(blocks, makeBlock(0x0C01, core));
    appendSpan(blocks, makeBlock(0x0C02, sec));
    appendSpan(blocks, makeBlock(0x0C03, net));

    std::vector<uint8_t> gcc = {
        0x00, 0x05, 0x00, 0x14, 0x7C, 0x00, 0x01, 0x2A,
        0x14, 0x76, 0x0A, 0x01, 0x01, 0x00, 0x01, 0xC0, 0x00,
        'M', 'c', 'D', 'n'
    };
    appendSpan(gcc, makePerLength(blocks.size()));
    appendSpan(gcc, blocks);

    std::vector<uint8_t> domain;
    for (int v : { 34, 2, 0, 1, 0, 1, 65535, 2 }) appendSpan(domain, makeBerInt(v));

    std::vector<uint8_t> body = { 0x0A, 0x01, 0x00 };
    appendSpan(body, makeBerInt(0));
    const uint8_t tSeq = 0x30, tOct = 0x04;
    appendSpan(body, makeBerValue({&tSeq, 1}, domain));
    appendSpan(body, makeBerValue({&tOct, 1}, gcc));

    std::vector<uint8_t> mcs = { 0x02, 0xF0, 0x80 };
    const uint8_t tResp[2] = { 0x7F, 0x66 };
    appendSpan(mcs, makeBerValue(tResp, body));
    return makeTpkt(mcs);
}

std::vector<uint8_t> buildMcsAttachUserConfirm() {
    const uint8_t p[] = { 0x02, 0xF0, 0x80, 0x2E, 0x00, 0x00, 0x01 };
    return makeTpkt(p);
}

std::vector<uint8_t> buildMcsChannelJoinConfirm(uint16_t channelId) {
    std::vector<uint8_t> p = { 0x02, 0xF0, 0x80, 0x3E, 0x00, 0x00, 0x01 };
    appendU16BE(p, channelId);
    appendU16BE(p, channelId);
    return makeTpkt(p);
}

std::vector<uint8_t> buildMcsSendDataIndication(uint16_t channelId, const uint8_t* payload, size_t len) {
    std::vector<uint8_t> p;
    p.reserve(12 + len);
    p.push_back(0x02); p.push_back(0xF0); p.push_back(0x80); p.push_back(0x68);
    appendU16BE(p, kServerChannel - 1001);
    appendU16BE(p, channelId);
    p.push_back(0x70);
    appendSpan(p, makePerLength(len));
    appendBytes(p, payload, len);
    return makeTpkt(p);
}

bool parseMcsSendDataRequest(const uint8_t* data, size_t len, uint16_t& channelId,
                             const uint8_t*& payloadOut, size_t& payloadLenOut) {
    if (len < 10 || data[0] != 2 || data[1] != 0xF0 || data[2] != 0x80 || data[3] != 0x64) return false;
    if (readU16BE(data + 4) + 1001 != kUserChannel) return false;
    channelId = readU16BE(data + 6);
    const uint8_t* p = data + 9;
    size_t rem = len - 9, n = 0;
    if (!takePerLength(p, rem, n) || n != rem) return false;
    payloadOut = p;
    payloadLenOut = n;
    return true;
}

bool parseClientInfoPdu(const uint8_t* data, size_t len, ClientInfo& out, std::string& err) {
    if (len < 22 || (readU16LE(data) & 0x0040) == 0) {
        err = "invalid Client Info header";
        return false;
    }
    const uint8_t* p = data + 4;
    size_t rem = len - 4;
    if ((readU32LE(p + 4) & 0x00000010) == 0) {
        err = "Unicode Client Info required";
        return false;
    }
    size_t off = 18;
    std::string vals[5];
    for (int i = 0; i < 5; ++i) {
        uint16_t n = readU16LE(p + 8 + 2 * i);
        if ((n % 2) != 0 || n > 4096 || off + n + 2 > rem || readU16LE(p + off + n) != 0) {
            err = "invalid Client Info string";
            return false;
        }
        vals[i] = utf16LeBytesToUtf8({p + off, n});
        off += n + 2;
    }
    out.domain = vals[0];
    out.username = vals[1];
    out.password = vals[2];
    return true;
}

std::vector<uint8_t> buildLicenseValidClientPdu() {
    std::vector<uint8_t> p = { 0x80, 0x00, 0x00, 0x00, 0xFF, 0x03, 16, 0 };
    appendU32LE(p, 7); appendU32LE(p, 2); appendU16LE(p, 4); appendU16LE(p, 0);
    return p;
}

static std::vector<uint8_t> makeShareControl(uint16_t pduType, std::span<const uint8_t> body) {
    std::vector<uint8_t> out;
    out.reserve(6 + body.size());
    appendU16LE(out, static_cast<uint16_t>(6 + body.size()));
    appendU16LE(out, static_cast<uint16_t>(0x0010 | (pduType & 0x0F)));
    appendU16LE(out, kServerChannel);
    appendSpan(out, body);
    return out;
}

std::vector<uint8_t> buildShareDataPdu(uint8_t pduType2, std::span<const uint8_t> body) {
    std::vector<uint8_t> h;
    h.reserve(12 + body.size());
    appendU32LE(h, kShareId);
    h.push_back(0); h.push_back(1);
    appendU16LE(h, static_cast<uint16_t>(12 + body.size()));
    h.push_back(pduType2); h.push_back(0); h.push_back(0); h.push_back(0);
    appendSpan(h, body);
    return makeShareControl(7, h);
}

std::vector<uint8_t> buildDemandActivePdu(int width, int height, std::string_view serverName) {
    std::vector<uint8_t> general(20, 0);
    general[4] = 0x00; general[5] = 0x02;
    general[10] = 0x05; general[11] = 0x04;

    std::vector<uint8_t> bitmap(24, 0);
    bitmap[0] = 32;
    bitmap[8] = static_cast<uint8_t>(width & 0xFF); bitmap[9] = static_cast<uint8_t>((width >> 8) & 0xFF);
    bitmap[10] = static_cast<uint8_t>(height & 0xFF); bitmap[11] = static_cast<uint8_t>((height >> 8) & 0xFF);
    bitmap[14] = 1; bitmap[16] = 1; bitmap[19] = 0x0E; bitmap[20] = 1;

    std::vector<uint8_t> order(84, 0);
    order[30] = 2;

    std::vector<uint8_t> pointer;
    appendU16LE(pointer, 1); appendU16LE(pointer, 1); appendU16LE(pointer, 1);

    std::vector<uint8_t> input(84, 0);
    // Scancodes (0x01), MouseX (0x04), FastPath (0x08), Unicode (0x10), FastPath2 (0x20), HWheel (0x100)
    input[0] = 0x3D; input[1] = 0x01;

    std::vector<uint8_t> vchan;
    appendU32LE(vchan, 0); appendU32LE(vchan, static_cast<uint32_t>(kVcChunk));

    std::vector<uint8_t> share;
    appendU16LE(share, kServerChannel); appendU16LE(share, 0);

    std::vector<uint8_t> caps;
    appendSpan(caps, makeBlock(1, general));
    appendSpan(caps, makeBlock(2, bitmap));
    appendSpan(caps, makeBlock(3, order));
    appendSpan(caps, makeBlock(8, pointer));
    appendSpan(caps, makeBlock(13, input));
    appendSpan(caps, makeBlock(20, vchan));
    appendSpan(caps, makeBlock(9, share));

    std::string desc = serverName.empty() ? "LocalRDP" : std::string(serverName);
    desc.push_back('\0');

    std::vector<uint8_t> body;
    appendU32LE(body, kShareId);
    appendU16LE(body, static_cast<uint16_t>(desc.size()));
    appendU16LE(body, static_cast<uint16_t>(4 + caps.size()));
    appendBytes(body, desc.data(), desc.size());
    appendU16LE(body, 7); appendU16LE(body, 0);
    appendSpan(body, caps);
    appendU32LE(body, 0);
    return makeShareControl(1, body);
}

bool parseConfirmActivePdu(const uint8_t* data, size_t len, ClientCapabilities& out, std::string& err) {
    out = ClientCapabilities{};
    if (len < 20 || (readU16LE(data + 2) & 0x0F) != 3 || readU32LE(data + 6) != kShareId) {
        err = "invalid Confirm Active header";
        return false;
    }
    uint16_t descLen = readU16LE(data + 12);
    uint16_t capsLen = readU16LE(data + 14);
    size_t off = 16 + static_cast<size_t>(descLen);
    if (capsLen < 4 || off + capsLen != len) { err = "invalid Confirm Active length"; return false; }
    uint16_t count = readU16LE(data + off);
    const uint8_t* p = data + off + 4;
    size_t rem = capsLen - 4;
    for (uint16_t i = 0; i < count; ++i) {
        if (rem < 4) return false;
        uint16_t type = readU16LE(p);
        uint16_t n = readU16LE(p + 2);
        if (n < 4 || n > rem) return false;
        if (type == 1 && n >= 24) {
            out.osMajor = readU16LE(p + 4);
            out.osMinor = readU16LE(p + 6);
            uint16_t extraFlags = readU16LE(p + 14);
            out.fastPathOutput = (extraFlags & 0x0001) != 0;
            out.longCredentials = (extraFlags & 0x0004) != 0;
        } else if (type == 2 && n >= 28) {
            out.desktopW = readU16LE(p + 12);
            out.desktopH = readU16LE(p + 14);
            out.desktopResize = readU16LE(p + 18) != 0;
        }
        p += n; rem -= n;
    }
    return true;
}

std::vector<uint8_t> buildSynchronizePdu() {
    std::vector<uint8_t> b; appendU16LE(b, 1); appendU16LE(b, kUserChannel);
    return buildShareDataPdu(31, b);
}
std::vector<uint8_t> buildControlCooperatePdu() {
    std::vector<uint8_t> b; appendU16LE(b, 4); appendU16LE(b, 0); appendU32LE(b, 0);
    return buildShareDataPdu(20, b);
}
std::vector<uint8_t> buildControlGrantedPdu() {
    std::vector<uint8_t> b; appendU16LE(b, 2); appendU16LE(b, kUserChannel); appendU32LE(b, kServerChannel);
    return buildShareDataPdu(20, b);
}
std::vector<uint8_t> buildFontMapPdu() {
    std::vector<uint8_t> b; appendU16LE(b, 0); appendU16LE(b, 0); appendU16LE(b, 3); appendU16LE(b, 4);
    return buildShareDataPdu(40, b);
}
std::vector<uint8_t> buildLogonInfoPdu(std::string_view domain, std::string_view username,
                                       uint32_t sessionId, bool longCredentials) {
    auto domBytes = utf8ToUtf16LeBytes(domain);
    appendU16LE(domBytes, 0);
    auto usrBytes = utf8ToUtf16LeBytes(username);
    appendU16LE(usrBytes, 0);

    std::vector<uint8_t> info(576, 0);
    auto put16 = [&](size_t off, uint16_t v) {
        info[off] = static_cast<uint8_t>(v & 0xFF);
        info[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    };
    auto put32 = [&](size_t off, uint32_t v) {
        info[off] = static_cast<uint8_t>(v & 0xFF);
        info[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        info[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        info[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };

    std::vector<uint8_t> body;
    if (longCredentials) {
        // INFOTYPE_LOGON_LONG (1) + TS_LOGON_INFO_VERSION_2
        appendU32LE(body, 1);
        put16(0, 1); // SAVE_SESSION_PDU_VERSION_ONE
        put32(2, static_cast<uint32_t>(info.size()));
        put32(6, sessionId);
        put32(10, static_cast<uint32_t>(domBytes.size()));
        put32(14, static_cast<uint32_t>(usrBytes.size()));
        appendSpan(body, info);
        appendSpan(body, domBytes);
        appendSpan(body, usrBytes);
    } else if (domBytes.size() <= 52 && usrBytes.size() <= 512) {
        // INFOTYPE_LOGON (0) + TS_LOGON_INFO
        appendU32LE(body, 0);
        put32(0, static_cast<uint32_t>(domBytes.size()));
        memcpy(info.data() + 4, domBytes.data(), domBytes.size());
        put32(56, static_cast<uint32_t>(usrBytes.size()));
        memcpy(info.data() + 60, usrBytes.data(), usrBytes.size());
        put32(572, sessionId);
        appendSpan(body, info);
    } else {
        // INFOTYPE_LOGON_PLAINNOTIFY (2)
        appendU32LE(body, 2);
        appendSpan(body, info);
    }
    return buildShareDataPdu(38 /* PDUTYPE2_SAVE_SESSION_INFO */, body);
}
std::vector<uint8_t> buildSystemPointerPdu(bool hidden) {
    // PDUTYPE2_POINTER (27): messageType=TS_PTRMSGTYPE_SYSTEM(1), pad(2), systemPointerType (0=SYSPTR_NULL, 0x7F00=SYSPTR_DEFAULT)
    std::vector<uint8_t> b;
    appendU16LE(b, 1);
    appendU16LE(b, 0);
    appendU32LE(b, hidden ? 0x00000000U : 0x00007F00U);
    return buildShareDataPdu(27, b);
}

std::vector<std::vector<uint8_t>> buildStaticVcPackets(uint16_t channelId, const uint8_t* data, size_t len) {
    std::vector<std::vector<uint8_t>> packets;
    for (size_t off = 0; off < len;) {
        size_t n = std::min(kVcChunk, len - off);
        uint32_t flags = (off == 0 ? 1U : 0U) | (off + n == len ? 2U : 0U);
        std::vector<uint8_t> chunk;
        chunk.reserve(8 + n);
        appendU32LE(chunk, static_cast<uint32_t>(len));
        appendU32LE(chunk, flags);
        appendBytes(chunk, data + off, n);
        packets.push_back(buildMcsSendDataIndication(channelId, chunk.data(), chunk.size()));
        off += n;
    }
    return packets;
}

std::vector<uint8_t> buildDvcCapabilitiesRequest(uint16_t version) {
    std::vector<uint8_t> p = { 0x50, 0x00 };
    appendU16LE(p, version);
    for (int i = 0; i < 8; ++i) p.push_back(0);
    return p;
}

std::vector<uint8_t> buildDvcCreateRequest(uint8_t dvcChannelId, std::string_view channelName) {
    std::vector<uint8_t> p = { 0x10, dvcChannelId };
    appendBytes(p, channelName.data(), channelName.size());
    p.push_back(0);
    return p;
}

std::vector<std::vector<uint8_t>> buildDvcDataMessages(uint8_t dvcChannelId, const uint8_t* data, size_t len) {
    std::vector<std::vector<uint8_t>> out;
    if (len <= kVcChunk - 2) {
        std::vector<uint8_t> m;
        m.reserve(2 + len);
        m.push_back(0x30); m.push_back(dvcChannelId);
        appendBytes(m, data, len);
        out.push_back(std::move(m));
        return out;
    }
    bool first = true;
    size_t off = 0;
    while (off < len) {
        std::vector<uint8_t> m;
        if (first) {
            first = false;
            size_t n = std::min(kVcChunk - 6, len - off);
            m.reserve(6 + n);
            m.push_back(0x28); m.push_back(dvcChannelId);
            appendU32LE(m, static_cast<uint32_t>(len));
            appendBytes(m, data + off, n);
            off += n;
        } else {
            size_t n = std::min(kVcChunk - 2, len - off);
            m.reserve(2 + n);
            m.push_back(0x30); m.push_back(dvcChannelId);
            appendBytes(m, data + off, n);
            off += n;
        }
        out.push_back(std::move(m));
    }
    return out;
}

static std::vector<uint8_t> makeGfxPdu(uint16_t cmdId, std::span<const uint8_t> body) {
    std::vector<uint8_t> out;
    out.reserve(8 + body.size());
    appendU16LE(out, cmdId);
    appendU16LE(out, 0);
    appendU32LE(out, static_cast<uint32_t>(8 + body.size()));
    appendSpan(out, body);
    return out;
}

bool parseGfxCapsAdvertise(const uint8_t* body, size_t len, std::string_view codecPreference,
                           GfxCapNegotiated& out, std::string& err) {
    out = GfxCapNegotiated{};
    if (len < 2) { err = "truncated GFX CapsAdvertise"; return false; }
    uint16_t count = readU16LE(body);
    const uint8_t* p = body + 2;
    size_t rem = len - 2;
    if (count < 1 || count > 64) { err = "invalid GFX cap count"; return false; }

    uint32_t avcVer = 0, avcFlags = 0;
    uint32_t hevcVer = 0, hevcFlags = 0;

    for (uint16_t i = 0; i < count; ++i) {
        if (rem < 8) { err = "truncated GFX cap entry"; return false; }
        uint32_t ver = readU32LE(p);
        uint32_t sz = readU32LE(p + 4);
        if (sz < 4 || sz > rem - 8) { err = "invalid GFX cap size"; return false; }
        uint32_t f = readU32LE(p + 8);

        // HEVC 4:2:0 support (v11.2 / v11.3 / v11.5 with HEVC_ENABLE 0x400)
        if ((ver == 0x000B0200 || ver == 0x000B0300 || ver == 0x000B0500) && sz == 4 && (f & 0x0400) != 0) {
            if (ver > hevcVer) {
                hevcVer = ver;
                hevcFlags = (f & 0x83) | 0x0400;
                if (f & 0x20) hevcFlags |= 0x20;
            }
        }
        // H.264 AVC420 support
        bool supportsAvc = false;
        uint32_t cf = 0;
        if (ver == 0x00080105 && sz == 4 && (f & 0x10) != 0) {
            supportsAvc = true; cf = 0x10;
        } else if (ver == 0x000A0100 && sz == 16) {
            supportsAvc = true; cf = 0;
        } else if ((ver == 0x000A0002 || ver == 0x000A0200 || ver == 0x000A0301 ||
                    ver == 0x000A0400 || ver == 0x000A0502 || ver == 0x000A0600 ||
                    ver == 0x000A0601 || ver == 0x000A0701 ||
                    ver == 0x000B0200 || ver == 0x000B0300 || ver == 0x000B0500) &&
                   sz == 4 && (f & 0x20) == 0) {
            supportsAvc = true;
            cf = (ver >= 0x000A0701) ? (f & 0x80) : 0;
        }
        if (supportsAvc && ver > avcVer) {
            avcVer = ver;
            avcFlags = cf;
        }
        p += 8 + sz;
        rem -= 8 + sz;
    }

    bool preferHevc = (codecPreference.empty() || codecPreference == "auto" || codecPreference == "hevc" || codecPreference == "h265");
    if (preferHevc && hevcVer != 0) {
        out.version = hevcVer;
        out.flags = hevcFlags;
        out.codec = VideoCodec::HEVC_420;
        out.hevcFrameAttributes = (hevcVer == 0x000B0300 || hevcVer == 0x000B0500);
        return true;
    }
    if (avcVer != 0) {
        out.version = avcVer;
        out.flags = avcFlags;
        out.codec = VideoCodec::H264_AVC420;
        out.hevcFrameAttributes = false;
        return true;
    }
    err = "client did not advertise HEVC420 or AVC420 RDPGFX capability";
    return false;
}

std::vector<uint8_t> buildGfxCapsConfirm(uint32_t version, uint32_t flags) {
    std::vector<uint8_t> body;
    appendU32LE(body, version);
    if (version == 0x000A0100) {
        appendU32LE(body, 16);
        body.resize(body.size() + 16, 0);
    } else {
        appendU32LE(body, 4);
        appendU32LE(body, flags);
    }
    return makeGfxPdu(0x0013, body);
}

std::vector<uint8_t> segmentGfxUncompressed(const uint8_t* pdu, size_t len) {
    constexpr size_t kChunk = 65535;
    if (len <= kChunk) {
        std::vector<uint8_t> out;
        out.reserve(2 + len);
        out.push_back(0xE0); out.push_back(0x04);
        appendBytes(out, pdu, len);
        return out;
    }
    size_t segCount = (len + kChunk - 1) / kChunk;
    std::vector<uint8_t> out;
    out.reserve(7 + len + 5 * segCount);
    out.push_back(0xE1);
    appendU16LE(out, static_cast<uint16_t>(segCount));
    appendU32LE(out, static_cast<uint32_t>(len));
    size_t off = 0;
    while (off < len) {
        size_t k = std::min(kChunk, len - off);
        appendU32LE(out, static_cast<uint32_t>(k + 1));
        out.push_back(0x04);
        appendBytes(out, pdu + off, k);
        off += k;
    }
    return out;
}

std::vector<uint8_t> buildGfxResetAndSurface(uint16_t surfaceId, int width, int height, bool deleteExisting) {
    std::vector<uint8_t> out;
    if (deleteExisting) {
        std::vector<uint8_t> delBody;
        appendU16LE(delBody, surfaceId);
        appendSpan(out, makeGfxPdu(0x000A /* DELETE_SURFACE */, delBody));
    }

    std::vector<uint8_t> resetBody(332, 0);
    auto put32 = [&](size_t off, uint32_t v) {
        resetBody[off] = static_cast<uint8_t>(v & 0xFF);
        resetBody[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
        resetBody[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
        resetBody[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
    };
    put32(0, static_cast<uint32_t>(width));
    put32(4, static_cast<uint32_t>(height));
    put32(8, 1);
    put32(20, static_cast<uint32_t>(width - 1));
    put32(24, static_cast<uint32_t>(height - 1));
    put32(28, 1);

    std::vector<uint8_t> createBody;
    appendU16LE(createBody, surfaceId);
    appendU16LE(createBody, static_cast<uint16_t>(width));
    appendU16LE(createBody, static_cast<uint16_t>(height));
    createBody.push_back(0x20);

    std::vector<uint8_t> mapBody;
    appendU16LE(mapBody, surfaceId);
    appendU16LE(mapBody, 0);
    appendU32LE(mapBody, 0);
    appendU32LE(mapBody, 0);

    appendSpan(out, makeGfxPdu(0x000E, resetBody));
    appendSpan(out, makeGfxPdu(0x0009, createBody));
    appendSpan(out, makeGfxPdu(0x000F, mapBody));
    return out;
}

static uint32_t currentGfxTimestamp() {
    using namespace std::chrono;
    auto ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    uint32_t msec = static_cast<uint32_t>(ms % 1000);
    uint32_t sec = static_cast<uint32_t>((ms / 1000) % 60);
    uint32_t min = static_cast<uint32_t>((ms / 60000) % 60);
    uint32_t hr = static_cast<uint32_t>((ms / 3600000) % 24);
    return (msec << 22) | (sec << 16) | (min << 10) | (hr << 5);
}

std::vector<uint8_t> buildGfxAvc420Frame(uint16_t surfaceId, uint32_t frameId, int width, int height,
                                         const uint8_t* annexB, size_t annexBLen, uint8_t quant) {
    std::vector<uint8_t> startBody;
    appendU32LE(startBody, currentGfxTimestamp());
    appendU32LE(startBody, frameId);

    std::vector<uint8_t> avcMeta;
    appendU32LE(avcMeta, 1);
    appendU16LE(avcMeta, 0); appendU16LE(avcMeta, 0);
    appendU16LE(avcMeta, static_cast<uint16_t>(width));
    appendU16LE(avcMeta, static_cast<uint16_t>(height));
    avcMeta.push_back(quant); avcMeta.push_back(100);

    uint32_t bitmapDataLen = static_cast<uint32_t>(avcMeta.size() + annexBLen);
    std::vector<uint8_t> wire;
    wire.reserve(8 + 17 + bitmapDataLen);
    appendU16LE(wire, 0x0001); appendU16LE(wire, 0); appendU32LE(wire, 8 + 17 + bitmapDataLen);
    appendU16LE(wire, surfaceId);
    appendU16LE(wire, static_cast<uint16_t>(VideoCodec::H264_AVC420));
    wire.push_back(0x20);
    appendU16LE(wire, 0); appendU16LE(wire, 0);
    appendU16LE(wire, static_cast<uint16_t>(width)); appendU16LE(wire, static_cast<uint16_t>(height));
    appendU32LE(wire, bitmapDataLen);
    appendSpan(wire, avcMeta);
    appendBytes(wire, annexB, annexBLen);

    std::vector<uint8_t> endBody;
    appendU32LE(endBody, frameId);

    std::vector<uint8_t> out;
    out.reserve(28 + wire.size());
    appendSpan(out, makeGfxPdu(0x000B, startBody));
    appendSpan(out, wire);
    appendSpan(out, makeGfxPdu(0x000C, endBody));
    return out;
}

std::vector<uint8_t> buildGfxHevc420Frame(uint16_t surfaceId, uint32_t frameId, int width, int height,
                                          const uint8_t* annexB, size_t annexBLen, bool isKeyFrame,
                                          bool includeFrameAttributes, uint8_t quant) {
    // Parse 4-byte Annex-B NAL unit boundaries for MS-RDPEGFX HEVC NAL length table
    std::vector<uint32_t> nalSizes;
    size_t lastStart = std::string::npos;
    for (size_t i = 0; i + 4 <= annexBLen; ) {
        if (annexB[i] == 0 && annexB[i + 1] == 0 && annexB[i + 2] == 0 && annexB[i + 3] == 1) {
            if (lastStart != std::string::npos) {
                nalSizes.push_back(static_cast<uint32_t>(i - lastStart));
            }
            lastStart = i;
            i += 4;
        } else {
            ++i;
        }
    }
    if (lastStart != std::string::npos && lastStart < annexBLen) {
        nalSizes.push_back(static_cast<uint32_t>(annexBLen - lastStart));
    }
    if (nalSizes.empty()) {
        nalSizes.push_back(static_cast<uint32_t>(annexBLen));
    }

    std::vector<uint8_t> startBody;
    appendU32LE(startBody, currentGfxTimestamp());
    appendU32LE(startBody, frameId);

    std::vector<uint8_t> meta;
    appendU32LE(meta, 1);
    appendU16LE(meta, 0); appendU16LE(meta, 0);
    appendU16LE(meta, static_cast<uint16_t>(width));
    appendU16LE(meta, static_cast<uint16_t>(height));
    meta.push_back(quant); meta.push_back(100);
    appendU32LE(meta, static_cast<uint32_t>(nalSizes.size() * 4));
    for (uint32_t sz : nalSizes) appendU32LE(meta, sz);
    if (includeFrameAttributes) {
        meta.push_back(isKeyFrame ? 1 : 0);
    }

    uint32_t bitmapDataLen = static_cast<uint32_t>(meta.size() + annexBLen);
    std::vector<uint8_t> wire;
    wire.reserve(8 + 17 + bitmapDataLen);
    appendU16LE(wire, 0x0001); appendU16LE(wire, 0); appendU32LE(wire, 8 + 17 + bitmapDataLen);
    appendU16LE(wire, surfaceId);
    appendU16LE(wire, static_cast<uint16_t>(VideoCodec::HEVC_420));
    wire.push_back(0x20);
    appendU16LE(wire, 0); appendU16LE(wire, 0);
    appendU16LE(wire, static_cast<uint16_t>(width)); appendU16LE(wire, static_cast<uint16_t>(height));
    appendU32LE(wire, bitmapDataLen);
    appendSpan(wire, meta);
    appendBytes(wire, annexB, annexBLen);

    std::vector<uint8_t> endBody;
    appendU32LE(endBody, frameId);

    std::vector<uint8_t> out;
    out.reserve(28 + wire.size());
    appendSpan(out, makeGfxPdu(0x000B, startBody));
    appendSpan(out, wire);
    appendSpan(out, makeGfxPdu(0x000C, endBody));
    return out;
}

std::vector<uint8_t> buildDisplayControlCaps(uint32_t maxMonitors, uint32_t maxWidth, uint32_t maxHeight) {
    std::vector<uint8_t> out;
    appendU32LE(out, 5); appendU32LE(out, 20);
    appendU32LE(out, maxMonitors); appendU32LE(out, maxWidth); appendU32LE(out, maxHeight);
    return out;
}

bool parseDisplayControlMonitorLayout(const uint8_t* data, size_t len, DisplayLayoutRequest& out) {
    if (len != 56 || readU32LE(data) != 2 || readU32LE(data + 4) != 56 ||
        readU32LE(data + 8) != 40 || readU32LE(data + 12) != 1) return false;
    const uint8_t* m = data + 16;
    uint32_t w = readU32LE(m + 12), h = readU32LE(m + 16);
    if (w < 200 || w > 8192 || h < 200 || h > 8192) return false;
    out.width = w & ~1U;
    out.height = h & ~1U;
    int sp = normalizeScalePercent(readU32LE(m + 32), readU32LE(m + 36));
    out.scalePercent = sp > 0 ? sp : 100;
    return true;
}

// MS-RDPECLIP (CLIPRDR)
static std::vector<uint8_t> makeClipPdu(uint16_t msgType, uint16_t flags, std::span<const uint8_t> body) {
    std::vector<uint8_t> out;
    out.reserve(8 + body.size());
    appendU16LE(out, msgType);
    appendU16LE(out, flags);
    appendU32LE(out, static_cast<uint32_t>(body.size()));
    appendSpan(out, body);
    return out;
}

std::vector<uint8_t> buildClipCapsPdu() {
    std::vector<uint8_t> body;
    appendU16LE(body, 1); appendU16LE(body, 0); // cCapabilitiesSets=1, pad
    appendU16LE(body, 1); appendU16LE(body, 12); // CB_CAPSTYPE_GENERAL, length=12
    appendU32LE(body, 2); // CB_CAPS_VERSION_2
    appendU32LE(body, 2); // CB_USE_LONG_FORMAT_NAMES
    return makeClipPdu(7, 0, body);
}

std::vector<uint8_t> buildClipMonitorReadyPdu() {
    return makeClipPdu(1, 0, {});
}

std::vector<uint8_t> buildClipFormatListUnicodePdu(bool longNames) {
    std::vector<uint8_t> body;
    appendU32LE(body, 13); // CF_UNICODETEXT
    if (longNames) {
        appendU16LE(body, 0); // empty UTF-16 null terminator
    } else {
        body.resize(body.size() + 32, 0);
    }
    return makeClipPdu(2, 0, body);
}

std::vector<uint8_t> buildClipFormatListResponsePdu(bool ok) {
    return makeClipPdu(3, ok ? 1 : 2, {});
}

std::vector<uint8_t> buildClipFormatDataRequestPdu(uint32_t formatId) {
    std::vector<uint8_t> body;
    appendU32LE(body, formatId);
    return makeClipPdu(4, 0, body);
}

std::vector<uint8_t> buildClipFormatDataResponsePdu(bool ok, std::span<const uint8_t> data) {
    return makeClipPdu(5, ok ? 1 : 2, data);
}

// MS-RDPEA (RDPSND)
static std::vector<uint8_t> makeAudioPdu(uint8_t msgType, std::span<const uint8_t> body) {
    std::vector<uint8_t> out;
    out.reserve(4 + body.size());
    out.push_back(msgType);
    out.push_back(0);
    appendU16LE(out, static_cast<uint16_t>(body.size()));
    appendSpan(out, body);
    return out;
}

std::vector<uint8_t> buildRdpsndServerFormatsPdu() {
    std::vector<uint8_t> body(20, 0);
    // dwFlags=0, dwVolume=0, dwPitch=0, wDGramPort=0, wNumberOfFormats=1, cLastBlockConfirmed=0, wVersion=8, bPad=0
    body[14] = 1; body[15] = 0; // wNumberOfFormats = 1
    body[17] = 8; body[18] = 0; // wVersion = 8
    // AUDIO_FORMAT: PCM (1), 2 channels, 48000 Hz, 192000 B/s, blockAlign=4, bits=16, cbSize=0
    appendU16LE(body, 1);
    appendU16LE(body, 2);
    appendU32LE(body, 48000);
    appendU32LE(body, 192000);
    appendU16LE(body, 4);
    appendU16LE(body, 16);
    appendU16LE(body, 0);
    return makeAudioPdu(7 /* SNDC_FORMATS */, body);
}

std::vector<uint8_t> buildRdpsndTrainingPdu(uint16_t timestamp) {
    std::vector<uint8_t> body;
    appendU16LE(body, timestamp);
    appendU16LE(body, 0); // wPackSize = 0
    return makeAudioPdu(6 /* SNDC_TRAINING */, body);
}

std::vector<uint8_t> buildRdpsndWave2Pdu(uint16_t timestamp, uint16_t formatIndex, uint8_t blockNo,
                                        uint32_t audioTimeStamp, std::span<const uint8_t> pcmData) {
    std::vector<uint8_t> body;
    body.reserve(12 + pcmData.size());
    appendU16LE(body, timestamp);
    appendU16LE(body, formatIndex);
    body.push_back(blockNo);
    body.push_back(0); body.push_back(0); body.push_back(0); // bPad
    appendU32LE(body, audioTimeStamp);
    appendSpan(body, pcmData);
    return makeAudioPdu(13 /* SNDC_WAVE2 */, body);
}

static void emitMouseEvents(uint16_t flags, uint16_t x, uint16_t y, bool extended,
                            int desktopW, int desktopH, std::vector<InputEvent>& outEvents) {
    float nx = (desktopW > 1) ? std::clamp(static_cast<float>(x) / static_cast<float>(desktopW - 1), 0.0f, 1.0f) : 0.0f;
    float ny = (desktopH > 1) ? std::clamp(static_cast<float>(y) / static_cast<float>(desktopH - 1), 0.0f, 1.0f) : 0.0f;

    if (extended) {
        bool down = (flags & 0x8000) != 0;
        if (flags & 0x0001) {
            InputEvent ev{}; ev.kind = InputEvent::Kind::MouseButton; ev.normX = nx; ev.normY = ny; ev.button = 3; ev.down = down;
            outEvents.push_back(ev);
        }
        if (flags & 0x0002) {
            InputEvent ev{}; ev.kind = InputEvent::Kind::MouseButton; ev.normX = nx; ev.normY = ny; ev.button = 4; ev.down = down;
            outEvents.push_back(ev);
        }
        return;
    }
    if (flags & 0x0600) {
        int delta = static_cast<int>(flags & 0x01FF);
        if (delta & 0x0100) delta -= 0x0200;
        InputEvent ev{};
        ev.kind = InputEvent::Kind::MouseWheel;
        ev.normX = nx; ev.normY = ny;
        if (flags & 0x0200) ev.deltaY = delta; else ev.deltaX = delta;
        outEvents.push_back(ev);
        return;
    }
    if (flags & 0x0800) {
        InputEvent ev{}; ev.kind = InputEvent::Kind::MouseMove; ev.normX = nx; ev.normY = ny;
        outEvents.push_back(ev);
    }
    bool down = (flags & 0x8000) != 0;
    const struct { uint16_t mask; uint8_t btn; } btns[3] = { {0x1000, 0}, {0x2000, 1}, {0x4000, 2} };
    for (auto b : btns) {
        if (flags & b.mask) {
            InputEvent ev{}; ev.kind = InputEvent::Kind::MouseButton; ev.normX = nx; ev.normY = ny; ev.button = b.btn; ev.down = down;
            outEvents.push_back(ev);
        }
    }
}

bool parseFastPathInput(const uint8_t* data, size_t len, int desktopW, int desktopH, std::vector<InputEvent>& outEvents) {
    if (len < 1 || (data[0] & 0xC3) != 0) return false;
    size_t count = (data[0] >> 2) & 0x0F;
    const uint8_t* p = data + 1;
    size_t rem = len - 1;
    if (count == 0) {
        if (rem < 1) return false;
        count = p[0]; p += 1; rem -= 1;
    }
    for (size_t i = 0; i < count; ++i) {
        if (rem < 1) return false;
        uint8_t hdr = p[0]; p += 1; rem -= 1;
        uint8_t code = hdr >> 5;
        if (code == 0) {
            if (rem < 1) return false;
            InputEvent ev{};
            ev.kind = InputEvent::Kind::Key;
            ev.scanCode = p[0];
            ev.down = (hdr & 0x01) == 0;
            ev.extended = (hdr & 0x02) != 0;
            outEvents.push_back(ev);
            p += 1; rem -= 1;
        } else if (code == 1 || code == 2) {
            if (rem < 6) return false;
            emitMouseEvents(readU16LE(p), readU16LE(p + 2), readU16LE(p + 4), code == 2, desktopW, desktopH, outEvents);
            p += 6; rem -= 6;
        } else if (code == 3) {
            // Sync
        } else if (code == 4) { // FASTPATH_INPUT_EVENT_UNICODE (Chinese IME!)
            if (rem < 2) return false;
            InputEvent ev{};
            ev.kind = InputEvent::Kind::Unicode;
            ev.unicodeUnit = readU16LE(p);
            ev.down = (hdr & 0x01) == 0;
            outEvents.push_back(ev);
            p += 2; rem -= 2;
        } else if (code == 5) {
            if (rem < 6) return false;
            p += 6; rem -= 6;
        } else {
            return false;
        }
    }
    return rem == 0;
}

bool parseSlowPathInput(const uint8_t* data, size_t len, int desktopW, int desktopH, std::vector<InputEvent>& outEvents) {
    if (len < 4) return false;
    uint16_t count = readU16LE(data);
    const uint8_t* p = data + 4;
    size_t rem = len - 4;
    if (count > 256 || rem != static_cast<size_t>(count) * 12) return false;
    for (uint16_t i = 0; i < count; ++i) {
        const uint8_t* e = p + i * 12;
        uint16_t kind = readU16LE(e + 4);
        uint16_t flags = readU16LE(e + 6);
        if (kind == 4) {
            InputEvent ev{};
            ev.kind = InputEvent::Kind::Key;
            ev.scanCode = readU16LE(e + 8);
            ev.down = (flags & 0x8000) == 0;
            ev.extended = (flags & 0x0100) != 0;
            outEvents.push_back(ev);
        } else if (kind == 5) { // INPUT_EVENT_UNICODE
            InputEvent ev{};
            ev.kind = InputEvent::Kind::Unicode;
            ev.unicodeUnit = readU16LE(e + 8);
            ev.down = (flags & 0x8000) == 0;
            outEvents.push_back(ev);
        } else if (kind == 0x8001 || kind == 0x8002) {
            emitMouseEvents(flags, readU16LE(e + 8), readU16LE(e + 10), kind == 0x8002, desktopW, desktopH, outEvents);
        }
    }
    return true;
}

} // namespace lrdp::rdp
