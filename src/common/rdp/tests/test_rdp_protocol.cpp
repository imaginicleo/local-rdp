#include "rdp_crypto.h"
#include "rdp_nla.h"
#include "rdp_protocol.h"
#include "rdp_session.h"
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #expr); std::exit(1); } } while (0)

using namespace lrdp::rdp;

namespace {

std::string toHex(const uint8_t* p, size_t n) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out.push_back(hex[p[i] >> 4]);
        out.push_back(hex[p[i] & 0x0F]);
    }
    return out;
}

void testCryptoVectors() {
    // RFC 1320 MD4("abc") = a448017aaf21d8525fc10ae87aa6729d
    const char* abc = "abc";
    auto hMd4 = crypto::md4(reinterpret_cast<const uint8_t*>(abc), 3);
    CHECK(toHex(hMd4.data(), 16) == "a448017aaf21d8525fc10ae87aa6729d");

    // RFC 1321 MD5("abc") = 900150983cd24fb0d6963f7d28e17f72
    auto hMd5 = crypto::md5(reinterpret_cast<const uint8_t*>(abc), 3);
    CHECK(toHex(hMd5.data(), 16) == "900150983cd24fb0d6963f7d28e17f72");

    // FIPS 180-4 SHA-256("abc") = ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad
    auto hSha = crypto::sha256(reinterpret_cast<const uint8_t*>(abc), 3);
    CHECK(toHex(hSha.data(), 32) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");

    // RFC 2202 HMAC-MD5(key="Jefe", data="what do ya want for nothing?") = 750c783e6ab0b503eaa86e310a5db738
    const char* key = "Jefe";
    const char* msg = "what do ya want for nothing?";
    auto hMac = crypto::hmacMd5(reinterpret_cast<const uint8_t*>(key), 4,
                                {{reinterpret_cast<const uint8_t*>(msg), strlen(msg)}});
    CHECK(toHex(hMac.data(), 16) == "750c783e6ab0b503eaa86e310a5db738");

    // RC4 roundtrip
    const uint8_t rk[4] = {1, 2, 3, 4};
    const uint8_t plain[8] = {'L','o','c','a','l','R','D','P'};
    uint8_t enc[8]{}, dec[8]{};
    crypto::Rc4 r1, r2;
    r1.init(rk, 4); r1.xorStream(enc, plain, 8);
    r2.init(rk, 4); r2.xorStream(dec, enc, 8);
    CHECK(memcmp(plain, dec, 8) == 0);

    printf("[PASS] testCryptoVectors (MD4/MD5/HMAC-MD5/SHA-256/RC4)\n");
}

void testChineseUtf16AndUnicodeInput() {
    // UTF-8 <-> UTF-16LE roundtrip with Chinese + ASCII + Emoji (surrogate pair)
    const std::string zh = "\xE4\xBD\xA0\xE5\xA5\xBD\xE4\xB8\x96\xE7\x95\x8C LocalRDP \xF0\x9F\x9A\x80";
    auto u16 = utf8ToUtf16LeBytes(zh);
    std::string back = utf16LeBytesToUtf8(u16);
    CHECK(back == zh);

    // Fast-Path Unicode input event for '中' (U+4E2D -> LE 0x2D, 0x4E)
    std::vector<uint8_t> fp = {
        static_cast<uint8_t>(1 << 2),
        static_cast<uint8_t>(4 << 5), // FASTPATH_INPUT_EVENT_UNICODE, down
        0x2D, 0x4E
    };
    std::vector<InputEvent> evs;
    CHECK(parseFastPathInput(fp.data(), fp.size(), 2560, 1440, evs));
    CHECK(evs.size() == 1 && evs[0].kind == InputEvent::Kind::Unicode && evs[0].unicodeUnit == 0x4E2D && evs[0].down);
    printf("[PASS] testChineseUtf16AndUnicodeInput\n");
}

struct BytePipe {
    std::mutex mu;
    std::condition_variable cv;
    std::deque<uint8_t> buf;
    bool closed = false;

    bool write(const uint8_t* p, size_t n) {
        std::lock_guard<std::mutex> lk(mu);
        if (closed) return false;
        buf.insert(buf.end(), p, p + n);
        cv.notify_all();
        return true;
    }

    bool readExact(uint8_t* dst, size_t n) {
        std::unique_lock<std::mutex> lk(mu);
        size_t got = 0;
        while (got < n) {
            cv.wait(lk, [&] { return !buf.empty() || closed; });
            if (buf.empty() && closed) return false;
            while (got < n && !buf.empty()) {
                dst[got++] = buf.front();
                buf.pop_front();
            }
        }
        return true;
    }

    void close() {
        std::lock_guard<std::mutex> lk(mu);
        closed = true;
        cv.notify_all();
    }
};

std::vector<uint8_t> readTpkt(BytePipe& pipe) {
    uint8_t h[4];
    CHECK(pipe.readExact(h, 4));
    CHECK(h[0] == 3 && h[1] == 0);
    uint16_t len = readU16BE(h + 2);
    CHECK(len >= 4);
    std::vector<uint8_t> body(len - 4);
    if (!body.empty()) CHECK(pipe.readExact(body.data(), body.size()));
    return body;
}

std::vector<uint8_t> makeClientMcsSend(uint16_t ch, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> p = { 0x02, 0xF0, 0x80, 0x64 };
    appendU16BE(p, kUserChannel - 1001);
    appendU16BE(p, ch);
    p.push_back(0x70);
    auto per = makePerLength(payload.size());
    p.insert(p.end(), per.begin(), per.end());
    p.insert(p.end(), payload.begin(), payload.end());
    return makeTpkt(p);
}

std::vector<uint8_t> makeClientStaticVc(uint16_t ch, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> vc;
    appendU32LE(vc, static_cast<uint32_t>(payload.size()));
    appendU32LE(vc, 3);
    vc.insert(vc.end(), payload.begin(), payload.end());
    return makeClientMcsSend(ch, vc);
}

std::vector<uint8_t> buildSyntheticMcsConnectInitial(uint16_t w, uint16_t h) {
    std::vector<uint8_t> core(144, 0);
    core[0] = 0x04; core[2] = 0x08;
    core[4] = static_cast<uint8_t>(w & 0xFF); core[5] = static_cast<uint8_t>(w >> 8);
    core[6] = static_cast<uint8_t>(h & 0xFF); core[7] = static_cast<uint8_t>(h >> 8);
    core[140] = 0x00; core[141] = 0x01;

    // 3 channels: drdynvc (1004), cliprdr (1005), rdpsnd (1006)
    std::vector<uint8_t> net;
    appendU32LE(net, 3);
    auto addCh = [&](const char name[8]) { net.insert(net.end(), name, name + 8); appendU32LE(net, 0); };
    const char c1[8] = {'d','r','d','y','n','v','c',0};
    const char c2[8] = {'c','l','i','p','r','d','r',0};
    const char c3[8] = {'r','d','p','s','n','d',0,0};
    addCh(c1); addCh(c2); addCh(c3);

    std::vector<uint8_t> blocks;
    auto pushBlock = [&](uint16_t kind, const std::vector<uint8_t>& b) {
        appendU16LE(blocks, kind);
        appendU16LE(blocks, static_cast<uint16_t>(4 + b.size()));
        blocks.insert(blocks.end(), b.begin(), b.end());
    };
    pushBlock(0xC001, core);
    pushBlock(0xC003, net);

    std::vector<uint8_t> gcc = { 'D', 'u', 'c', 'a' };
    auto per = makePerLength(blocks.size());
    gcc.insert(gcc.end(), per.begin(), per.end());
    gcc.insert(gcc.end(), blocks.begin(), blocks.end());

    std::vector<uint8_t> body;
    auto append = [&](const std::vector<uint8_t>& v) { body.insert(body.end(), v.begin(), v.end()); };
    const uint8_t t04 = 0x04, t01 = 0x01, t30 = 0x30;
    const uint8_t b01 = 0x01, bff = 0xFF;
    append(makeBerValue({&t04, 1}, {&b01, 1}));
    append(makeBerValue({&t04, 1}, {&b01, 1}));
    append(makeBerValue({&t01, 1}, {&bff, 1}));
    append(makeBerValue({&t30, 1}, {}));
    append(makeBerValue({&t30, 1}, {}));
    append(makeBerValue({&t30, 1}, {}));
    append(makeBerValue({&t04, 1}, gcc));

    std::vector<uint8_t> mcs = { 0x02, 0xF0, 0x80 };
    const uint8_t tInit[2] = { 0x7F, 0x65 };
    auto ber = makeBerValue(tInit, body);
    mcs.insert(mcs.end(), ber.begin(), ber.end());
    return makeTpkt(mcs);
}

std::vector<uint8_t> buildSyntheticClientInfo(const std::string& user, const std::string& pass) {
    auto u = utf8ToUtf16LeBytes(user);
    auto pw = utf8ToUtf16LeBytes(pass);
    std::vector<uint8_t> p;
    appendU16LE(p, 0x0040); appendU16LE(p, 0);
    appendU32LE(p, 0); appendU32LE(p, 0x0010);
    appendU16LE(p, 0);
    appendU16LE(p, static_cast<uint16_t>(u.size()));
    appendU16LE(p, static_cast<uint16_t>(pw.size()));
    appendU16LE(p, 0); appendU16LE(p, 0);
    appendU16LE(p, 0);
    p.insert(p.end(), u.begin(), u.end()); appendU16LE(p, 0);
    p.insert(p.end(), pw.begin(), pw.end()); appendU16LE(p, 0);
    appendU16LE(p, 0); appendU16LE(p, 0);
    return p;
}

std::vector<uint8_t> buildSyntheticConfirmActive() {
    std::vector<uint8_t> gen(24, 0);
    gen[0] = 1; gen[2] = 24; gen[4] = 1; gen[6] = 3; gen[14] = 1;
    std::vector<uint8_t> body;
    appendU32LE(body, kShareId); appendU16LE(body, 1002);
    appendU16LE(body, 5); appendU16LE(body, static_cast<uint16_t>(4 + gen.size()));
    const char desc[5] = "TEST";
    body.insert(body.end(), desc, desc + 5);
    appendU16LE(body, 1); appendU16LE(body, 0);
    body.insert(body.end(), gen.begin(), gen.end());

    std::vector<uint8_t> pdu;
    appendU16LE(pdu, static_cast<uint16_t>(6 + body.size()));
    appendU16LE(pdu, 0x0013); appendU16LE(pdu, kUserChannel);
    pdu.insert(pdu.end(), body.begin(), body.end());
    return pdu;
}

void testFullHevcClipAudioLoopback() {
    BytePipe c2s, s2c;
    bool sessionReady = false;
    VideoCodec gotCodec = VideoCodec::H264_AVC420;
    int unicodeCount = 0;
    std::string gotClipText;

    RdpTransport tr;
    tr.readExact = [&](uint8_t* dst, size_t n) { return c2s.readExact(dst, n); };
    tr.writeAll = [&](const uint8_t* src, size_t n) { return s2c.write(src, n); };
    tr.upgradeToTls = [&]() { return true; };
    tr.close = [&]() { c2s.close(); s2c.close(); };

    RdpSessionCallbacks cbs;
    cbs.onSessionReady = [&](int, int, int, VideoCodec c) { sessionReady = true; gotCodec = c; };
    cbs.onInputEvent = [&](const InputEvent& ev) {
        if (ev.kind == InputEvent::Kind::Unicode && ev.unicodeUnit == 0x4E2D) unicodeCount++;
    };
    cbs.onClipboardText = [&](const std::string& t) { gotClipText = t; };

    RdpSessionConfig cfg;
    cfg.codecPreference = "hevc";
    RdpSession session(std::move(tr), std::move(cbs), cfg);
    std::thread serverThread([&]() { session.run(); });

    // X.224 -> MCS -> Channels (1002..1006)
    const uint8_t x224[] = { 14, 0xE0, 0, 0, 0, 0, 0, 1, 0, 8, 0, 1, 0, 0, 0 };
    auto x224Tpkt = makeTpkt(x224);
    CHECK(c2s.write(x224Tpkt.data(), x224Tpkt.size()));
    (void)readTpkt(s2c);

    auto mcsInit = buildSyntheticMcsConnectInitial(2560, 1440);
    CHECK(c2s.write(mcsInit.data(), mcsInit.size()));
    (void)readTpkt(s2c);

    const uint8_t erectBytes[] = { 2, 0xF0, 0x80, 0x04, 1, 0, 1, 0 };
    auto erect = makeTpkt(erectBytes);
    CHECK(c2s.write(erect.data(), erect.size()));
    const uint8_t attachBytes[] = { 2, 0xF0, 0x80, 0x28 };
    auto attach = makeTpkt(attachBytes);
    CHECK(c2s.write(attach.data(), attach.size()));
    (void)readTpkt(s2c);

    for (uint16_t ch : { uint16_t(1002), uint16_t(1003), uint16_t(1004), uint16_t(1005), uint16_t(1006) }) {
        std::vector<uint8_t> j = { 2, 0xF0, 0x80, 0x38 };
        appendU16BE(j, 1); appendU16BE(j, ch);
        auto t = makeTpkt(j);
        CHECK(c2s.write(t.data(), t.size()));
        (void)readTpkt(s2c);
    }

    auto cinfo = makeClientMcsSend(kIoChannel, buildSyntheticClientInfo("testuser", "secret"));
    CHECK(c2s.write(cinfo.data(), cinfo.size()));
    (void)readTpkt(s2c); (void)readTpkt(s2c); // License + DemandActive

    auto confAct = makeClientMcsSend(kIoChannel, buildSyntheticConfirmActive());
    CHECK(c2s.write(confAct.data(), confAct.size()));
    (void)readTpkt(s2c); (void)readTpkt(s2c); // Sync + Cooperate

    std::vector<uint8_t> fl(8, 0);
    auto flPkt = makeClientMcsSend(kIoChannel, buildShareDataPdu(39, fl));
    CHECK(c2s.write(flPkt.data(), flPkt.size()));
    (void)readTpkt(s2c); // FontMap
    (void)readTpkt(s2c); // LogonInfo (SAVE_SESSION_INFO)
    (void)readTpkt(s2c); // SystemPointer
    (void)readTpkt(s2c); // RDPSND Server Formats
    (void)readTpkt(s2c); // DVC Caps Request

    // DVC Caps -> Create Graphics + DisplayControl
    auto dvcCaps = makeClientStaticVc(1004, { 0x50, 0x00, 0x02, 0x00 });
    CHECK(c2s.write(dvcCaps.data(), dvcCaps.size()));
    (void)readTpkt(s2c); (void)readTpkt(s2c);

    auto gfxOk = makeClientStaticVc(1004, { 0x10, kGfxChannelId, 0, 0, 0, 0 });
    CHECK(c2s.write(gfxOk.data(), gfxOk.size()));

    // Advertise v11.3 with HEVC_ENABLE (0x0400)
    std::vector<uint8_t> capsAdv;
    appendU16LE(capsAdv, 0x0012); appendU16LE(capsAdv, 0); appendU32LE(capsAdv, 22);
    appendU16LE(capsAdv, 1);
    appendU32LE(capsAdv, 0x000B0300); appendU32LE(capsAdv, 4); appendU32LE(capsAdv, 0x0400);
    std::vector<uint8_t> dvcGfx = { 0x30, kGfxChannelId };
    dvcGfx.insert(dvcGfx.end(), capsAdv.begin(), capsAdv.end());
    auto advPkt = makeClientStaticVc(1004, dvcGfx);
    CHECK(c2s.write(advPkt.data(), advPkt.size()));
    (void)readTpkt(s2c); // CapsConfirm
    (void)readTpkt(s2c); // Reset+Surface
    (void)readTpkt(s2c); // ClipCaps
    (void)readTpkt(s2c); // ClipMonitorReady

    // Push an H.265/HEVC Annex-B IDR frame
    const uint8_t hevcIdr[] = { 0,0,0,1, 0x40,0x01,0x0C, 0,0,0,1, 0x42,0x01,0x01, 0,0,0,1, 0x44,0x01,0xC0, 0,0,0,1, 0x26,0x01,0xAF };
    CHECK(session.pushVideoFrame(hevcIdr, sizeof(hevcIdr), 2560, 1440, true, VideoCodec::HEVC_420));
    auto hevcPkt = readTpkt(s2c);
    CHECK(hevcPkt.size() > sizeof(hevcIdr));

    // Test Chinese clipboard response from client -> server
    const std::string zhClip = "\xE4\xB8\xAD\xE6\x96\x87\xE5\x89\xAA\xE8\xB4\xB4\xE6\x9D\xBF";
    auto zhU16 = utf8ToUtf16LeBytes(zhClip);
    appendU16LE(zhU16, 0);
    auto clipResp = makeClientStaticVc(1005, buildClipFormatDataResponsePdu(true, zhU16));
    CHECK(c2s.write(clipResp.data(), clipResp.size()));

    // Test Chinese Unicode Fast-Path input ('中')
    std::vector<uint8_t> fpUni = { 0x04, 0x05, 0x80, 0x2D, 0x4E };
    CHECK(c2s.write(fpUni.data(), fpUni.size()));

    const uint8_t discBytes[] = { 2, 0xF0, 0x80, 0x21 };
    auto disc = makeTpkt(discBytes);
    CHECK(c2s.write(disc.data(), disc.size()));
    serverThread.join();

    CHECK(sessionReady && gotCodec == VideoCodec::HEVC_420);
    CHECK(unicodeCount == 1);
    CHECK(gotClipText == zhClip);
    printf("[PASS] testFullHevcClipAudioLoopback (HEVC420 + CLIPRDR Chinese + Unicode IME)\n");
}

} // namespace

int main() {
    testCryptoVectors();
    testChineseUtf16AndUnicodeInput();
    testFullHevcClipAudioLoopback();
    printf("ALL C++23 RDP CORE TESTS PASSED!\n");
    return 0;
}
