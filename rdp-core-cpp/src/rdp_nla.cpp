#include "rdp_nla.h"
#include "rdp_crypto.h"
#include "rdp_protocol.h"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace lrdp::rdp::nla {

namespace {

constexpr uint32_t kNtlmUnicode  = 0x00000001U;
constexpr uint32_t kNtlmSign     = 0x00000010U;
constexpr uint32_t kNtlmSeal     = 0x00000020U;
constexpr uint32_t kNtlmNTLM     = 0x00000200U;
constexpr uint32_t kNtlmESS      = 0x00080000U;
constexpr uint32_t kNtlmVersion  = 0x02000000U;
constexpr uint32_t kNtlm128      = 0x20000000U;
constexpr uint32_t kNtlmKeyExch  = 0x40000000U;
constexpr uint32_t kNtlmRequired = kNtlmUnicode | kNtlmSign | kNtlmSeal | kNtlmNTLM | kNtlmESS | kNtlm128;

static const uint8_t kNtlmSig[8] = { 'N','T','L','M','S','S','P',0 };
// DER-encoded OIDs:
// SPNEGO 1.3.6.1.5.5.2 -> 06 06 2B 06 01 05 05 02
static const uint8_t kSpnegoOidDer[] = { 0x06, 0x06, 0x2B, 0x06, 0x01, 0x05, 0x05, 0x02 };
// NTLM 1.3.6.1.4.1.311.2.2.10 -> 06 0A 2B 06 01 04 01 82 37 02 02 0A
static const uint8_t kNtlmOidDer[]   = { 0x06, 0x0A, 0x2B, 0x06, 0x01, 0x04, 0x01, 0x82, 0x37, 0x02, 0x02, 0x0A };

std::vector<uint8_t> derWrap(uint8_t tag, const uint8_t* data, size_t len) {
    std::vector<uint8_t> out;
    out.reserve(4 + len);
    out.push_back(tag);
    if (len < 128) {
        out.push_back(static_cast<uint8_t>(len));
    } else if (len <= 255) {
        out.push_back(0x81);
        out.push_back(static_cast<uint8_t>(len));
    } else {
        out.push_back(0x82);
        out.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        out.push_back(static_cast<uint8_t>(len & 0xFF));
    }
    out.insert(out.end(), data, data + len);
    return out;
}

std::vector<uint8_t> derWrap(uint8_t tag, const std::vector<uint8_t>& v) {
    return derWrap(tag, v.data(), v.size());
}

std::vector<uint8_t> derInt(int64_t val) {
    std::vector<uint8_t> b;
    if (val == 0) {
        b.push_back(0);
    } else {
        uint64_t u = static_cast<uint64_t>(val);
        // Minimal big-endian signed two's complement
        uint8_t tmp[8];
        for (int i = 0; i < 8; ++i) tmp[7 - i] = static_cast<uint8_t>((u >> (8 * i)) & 0xFF);
        int start = 0;
        if (val > 0) {
            while (start < 7 && tmp[start] == 0 && (tmp[start + 1] & 0x80) == 0) start++;
        } else {
            while (start < 7 && tmp[start] == 0xFF && (tmp[start + 1] & 0x80) != 0) start++;
        }
        b.assign(tmp + start, tmp + 8);
    }
    return derWrap(0x02, b);
}

struct DerElem {
    uint8_t tag = 0;
    const uint8_t* val = nullptr;
    size_t len = 0;
};

bool takeDer(const uint8_t*& p, size_t& rem, DerElem& out) {
    if (rem < 2) return false;
    out.tag = p[0];
    size_t n = p[1];
    size_t off = 2;
    if (n & 0x80) {
        size_t cnt = n & 0x7F;
        if (cnt < 1 || cnt > 3 || rem < 2 + cnt) return false;
        n = 0;
        for (size_t i = 0; i < cnt; ++i) n = (n << 8) | p[2 + i];
        off += cnt;
    }
    if (n > rem - off) return false;
    out.val = p + off;
    out.len = n;
    p += off + n;
    rem -= off + n;
    return true;
}

bool parseDerInt(const uint8_t* val, size_t len, int64_t& out) {
    if (len == 0 || len > 8) return false;
    int64_t v = (val[0] & 0x80) ? -1 : 0;
    for (size_t i = 0; i < len; ++i) v = (v << 8) | val[i];
    out = v;
    return true;
}

std::vector<uint8_t> utf8ToUtf16LE(const std::string& s) {
    std::vector<uint8_t> out;
    out.reserve(s.size() * 2);
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = 0;
        uint8_t c = static_cast<uint8_t>(s[i]);
        if (c < 0x80) { cp = c; i += 1; }
        else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (static_cast<uint8_t>(s[i + 1]) & 0x3F); i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 6) | (static_cast<uint8_t>(s[i + 2]) & 0x3F); i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) | ((static_cast<uint8_t>(s[i + 1]) & 0x3F) << 12) |
                 ((static_cast<uint8_t>(s[i + 2]) & 0x3F) << 6) | (static_cast<uint8_t>(s[i + 3]) & 0x3F); i += 4;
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

bool utf16LEToUtf8(const uint8_t* p, size_t len, std::string& out) {
    if ((len % 2) != 0 || len > 4096) return false;
    out.clear();
    out.reserve(len / 2);
    for (size_t i = 0; i < len; i += 2) {
        uint16_t u = readU16LE(p + i);
        if (u < 0x80) out.push_back(static_cast<char>(u));
        else if (u < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (u >> 6)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (u >> 12)));
            out.push_back(static_cast<char>(0x80 | ((u >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (u & 0x3F)));
        }
    }
    return true;
}

std::string asciiUpper(const std::string& s) {
    std::string out = s;
    for (char& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}

bool iequals(const std::string& a, const std::string& b) {
    return asciiUpper(a) == asciiUpper(b);
}

bool sameCredentials(const std::string& u1, const std::string& p1,
                     const std::string& u2, const std::string& p2) {
    auto hu1 = crypto::sha256(reinterpret_cast<const uint8_t*>(u1.data()), u1.size());
    auto hu2 = crypto::sha256(reinterpret_cast<const uint8_t*>(u2.data()), u2.size());
    auto hp1 = crypto::sha256(reinterpret_cast<const uint8_t*>(p1.data()), p1.size());
    auto hp2 = crypto::sha256(reinterpret_cast<const uint8_t*>(p2.data()), p2.size());
    return crypto::constantTimeEqual(hu1.data(), hu2.data(), 32) &&
           crypto::constantTimeEqual(hp1.data(), hp2.data(), 32);
}

struct TsRequest {
    int64_t version = 6;
    bool hasNegoToken = false;
    std::vector<uint8_t> negoToken;
    bool hasAuthInfo = false;
    std::vector<uint8_t> authInfo;
    bool hasPubKeyAuth = false;
    std::vector<uint8_t> pubKeyAuth;
    bool hasErrorCode = false;
    int64_t errorCode = 0;
    bool hasClientNonce = false;
    std::vector<uint8_t> clientNonce;
};

bool readTsRequest(const std::function<bool(uint8_t*, size_t)>& readExact, TsRequest& out) {
    out = TsRequest{};
    uint8_t hdr[2];
    if (!readExact(hdr, 2) || hdr[0] != 0x30) return false;
    size_t bodyLen = hdr[1];
    if (bodyLen & 0x80) {
        size_t cnt = bodyLen & 0x7F;
        if (cnt < 1 || cnt > 2) return false;
        uint8_t lb[2];
        if (!readExact(lb, cnt)) return false;
        bodyLen = 0;
        for (size_t i = 0; i < cnt; ++i) bodyLen = (bodyLen << 8) | lb[i];
    }
    if (bodyLen == 0 || bodyLen > 65535) return false;
    std::vector<uint8_t> body(bodyLen);
    if (!readExact(body.data(), bodyLen)) return false;

    const uint8_t* p = body.data();
    size_t rem = body.size();
    while (rem > 0) {
        DerElem ctx;
        if (!takeDer(p, rem, ctx)) return false;
        const uint8_t* ip = ctx.val;
        size_t irem = ctx.len;
        DerElem inner;
        if (!takeDer(ip, irem, inner) || irem != 0) return false;
        switch (ctx.tag) {
        case 0xA0: // version
            if (inner.tag != 0x02 || !parseDerInt(inner.val, inner.len, out.version)) return false;
            break;
        case 0xA1: { // negoTokens: SEQUENCE OF SEQUENCE { [0] OCTET STRING }
            if (inner.tag != 0x30) return false;
            const uint8_t* sp = inner.val;
            size_t srem = inner.len;
            DerElem item, t0, oct;
            if (!takeDer(sp, srem, item) || item.tag != 0x30 || srem != 0) return false;
            const uint8_t* tp = item.val; size_t trem = item.len;
            if (!takeDer(tp, trem, t0) || t0.tag != 0xA0 || trem != 0) return false;
            const uint8_t* op = t0.val; size_t orem = t0.len;
            if (!takeDer(op, orem, oct) || oct.tag != 0x04 || orem != 0) return false;
            out.hasNegoToken = true;
            out.negoToken.assign(oct.val, oct.val + oct.len);
            break;
        }
        case 0xA2: // authInfo
            if (inner.tag != 0x04) return false;
            out.hasAuthInfo = true;
            out.authInfo.assign(inner.val, inner.val + inner.len);
            break;
        case 0xA3: // pubKeyAuth
            if (inner.tag != 0x04) return false;
            out.hasPubKeyAuth = true;
            out.pubKeyAuth.assign(inner.val, inner.val + inner.len);
            break;
        case 0xA4: // errorCode
            if (inner.tag != 0x02 || !parseDerInt(inner.val, inner.len, out.errorCode)) return false;
            out.hasErrorCode = true;
            break;
        case 0xA5: // clientNonce
            if (inner.tag != 0x04) return false;
            out.hasClientNonce = true;
            out.clientNonce.assign(inner.val, inner.val + inner.len);
            break;
        default:
            break;
        }
    }
    return true;
}

std::vector<uint8_t> encodeTsRequest(const TsRequest& req) {
    std::vector<uint8_t> seq;
    auto push = [&](const std::vector<uint8_t>& v) { seq.insert(seq.end(), v.begin(), v.end()); };
    push(derWrap(0xA0, derInt(req.version)));
    if (req.hasNegoToken) {
        auto oct = derWrap(0x04, req.negoToken);
        auto t0 = derWrap(0xA0, oct);
        auto item = derWrap(0x30, t0);
        auto list = derWrap(0x30, item);
        push(derWrap(0xA1, list));
    }
    if (req.hasAuthInfo) push(derWrap(0xA2, derWrap(0x04, req.authInfo)));
    if (req.hasPubKeyAuth) push(derWrap(0xA3, derWrap(0x04, req.pubKeyAuth)));
    if (req.hasErrorCode) push(derWrap(0xA4, derInt(req.errorCode)));
    if (req.hasClientNonce) push(derWrap(0xA5, derWrap(0x04, req.clientNonce)));
    return derWrap(0x30, seq);
}

bool unwrapNtlmWithMic(const std::vector<uint8_t>& tok, std::vector<uint8_t>& outNtlm,
                       bool& outWrapped, std::vector<uint8_t>& outMic) {
    outWrapped = false;
    outMic.clear();
    if (tok.size() >= 8 && memcmp(tok.data(), kNtlmSig, 8) == 0) {
        outNtlm = tok;
        return true;
    }
    const uint8_t* p = tok.data();
    size_t rem = tok.size();
    DerElem outer;
    if (!takeDer(p, rem, outer) || rem != 0) return false;
    if (outer.tag == 0x60) { // GSS-API InitialContextToken
        const uint8_t* gp = outer.val;
        size_t grem = outer.len;
        DerElem oid;
        if (!takeDer(gp, grem, oid) || oid.tag != 0x06) return false;
        if (!takeDer(gp, grem, outer) || grem != 0) return false;
    }
    if (outer.tag != 0xA0 && outer.tag != 0xA1) return false;
    const uint8_t* sp = outer.val;
    size_t srem = outer.len;
    DerElem seq;
    if (!takeDer(sp, srem, seq) || seq.tag != 0x30 || srem != 0) return false;

    const uint8_t* fp = seq.val;
    size_t frem = seq.len;
    bool gotTok = false;
    while (frem > 0) {
        DerElem field;
        if (!takeDer(fp, frem, field)) return false;
        const uint8_t* ip = field.val;
        size_t irem = field.len;
        DerElem inner;
        if (!takeDer(ip, irem, inner) || irem != 0) return false;
        if (field.tag == 0xA2 && inner.tag == 0x04) {
            outNtlm.assign(inner.val, inner.val + inner.len);
            gotTok = true;
        } else if (field.tag == 0xA3 && inner.tag == 0x04) {
            outMic.assign(inner.val, inner.val + inner.len);
        }
    }
    if (!gotTok || outNtlm.size() < 8 || memcmp(outNtlm.data(), kNtlmSig, 8) != 0) return false;
    outWrapped = true;
    return true;
}

std::vector<uint8_t> wrapNtlmSpnego(const std::vector<uint8_t>* token, bool complete, const std::vector<uint8_t>* mic) {
    uint8_t stateVal = complete ? 0 : 1;
    std::vector<uint8_t> fields = derWrap(0xA0, derWrap(0x0A, &stateVal, 1));
    if (!complete && token) {
        auto oidField = derWrap(0xA1, kNtlmOidDer, sizeof(kNtlmOidDer));
        auto tokField = derWrap(0xA2, derWrap(0x04, *token));
        fields.insert(fields.end(), oidField.begin(), oidField.end());
        fields.insert(fields.end(), tokField.begin(), tokField.end());
    }
    if (mic && !mic->empty()) {
        auto micField = derWrap(0xA3, derWrap(0x04, *mic));
        fields.insert(fields.end(), micField.begin(), micField.end());
    }
    return derWrap(0xA1, derWrap(0x30, fields));
}

struct NtlmDirection {
    std::array<uint8_t, 16> signing{};
    std::array<uint8_t, 16> sealing{};
    crypto::Rc4 rc4;
    uint32_t seq = 0;

    std::array<uint8_t, 16> sign(const uint8_t* p, size_t len, bool keyExch) {
        uint8_t seqLE[4] = {
            static_cast<uint8_t>(seq & 0xFF), static_cast<uint8_t>((seq >> 8) & 0xFF),
            static_cast<uint8_t>((seq >> 16) & 0xFF), static_cast<uint8_t>((seq >> 24) & 0xFF)
        };
        auto h = crypto::hmacMd5(signing.data(), 16, { {seqLE, 4}, {p, len} });
        uint8_t csum[8];
        memcpy(csum, h.data(), 8);
        if (keyExch) rc4.xorStream(csum, csum, 8);
        std::array<uint8_t, 16> sig{};
        sig[0] = 1; // version 1
        memcpy(sig.data() + 4, csum, 8);
        memcpy(sig.data() + 12, seqLE, 4);
        seq++;
        return sig;
    }
};

struct NtlmSecurity {
    NtlmDirection in, out;
    bool keyExch = false;

    static NtlmSecurity create(const uint8_t key[16], bool keyExch) {
        NtlmSecurity s;
        s.keyExch = keyExch;
        auto initDir = [&](NtlmDirection& d, const char* dirName) {
            std::string signConst = std::string("session key to ") + dirName + " signing key magic constant";
            std::string sealConst = std::string("session key to ") + dirName + " sealing key magic constant";
            std::vector<uint8_t> b1(key, key + 16);
            b1.insert(b1.end(), signConst.begin(), signConst.end());
            b1.push_back(0);
            d.signing = crypto::md5(b1.data(), b1.size());

            std::vector<uint8_t> b2(key, key + 16);
            b2.insert(b2.end(), sealConst.begin(), sealConst.end());
            b2.push_back(0);
            d.sealing = crypto::md5(b2.data(), b2.size());
            d.rc4.init(d.sealing.data(), 16);
        };
        initDir(s.in, "client-to-server");
        initDir(s.out, "server-to-client");
        return s;
    }

    bool verifyMic(const std::vector<uint8_t>& msg, const std::vector<uint8_t>& mic) {
        if (mic.size() != 16) return false;
        auto expected = in.sign(msg.data(), msg.size(), keyExch);
        if (!crypto::constantTimeEqual(expected.data(), mic.data(), 16)) return false;
        in.rc4.init(in.sealing.data(), 16);
        return true;
    }

    std::vector<uint8_t> mechMic(const std::vector<uint8_t>& msg) {
        auto sig = out.sign(msg.data(), msg.size(), keyExch);
        out.rc4.init(out.sealing.data(), 16);
        return std::vector<uint8_t>(sig.begin(), sig.end());
    }

    std::vector<uint8_t> seal(const uint8_t* p, size_t len) {
        std::vector<uint8_t> ct(len);
        out.rc4.xorStream(ct.data(), p, len);
        auto sig = out.sign(p, len, keyExch);
        std::vector<uint8_t> res(16 + len);
        memcpy(res.data(), sig.data(), 16);
        if (len > 0) memcpy(res.data() + 16, ct.data(), len);
        return res;
    }

    bool unseal(const std::vector<uint8_t>& p, std::vector<uint8_t>& outPlain) {
        if (p.size() < 16) return false;
        size_t plen = p.size() - 16;
        outPlain.resize(plen);
        if (plen > 0) in.rc4.xorStream(outPlain.data(), p.data() + 16, plen);
        auto sig = in.sign(outPlain.data(), plen, keyExch);
        return crypto::constantTimeEqual(sig.data(), p.data(), 16);
    }
};

struct NtlmAcceptor {
    std::vector<uint8_t> negotiate;
    std::vector<uint8_t> challenge;
    uint32_t flags = 0;
    uint8_t timestamp[8] = {};

    bool init(const std::vector<uint8_t>& neg, std::string& err) {
        if (neg.size() < 32 || memcmp(neg.data(), kNtlmSig, 8) != 0 || readU32LE(neg.data() + 8) != 1) {
            err = "invalid NTLM Negotiate message";
            return false;
        }
        uint32_t cf = readU32LE(neg.data() + 12);
        if ((cf & kNtlmRequired) != kNtlmRequired) {
            err = "NLA requires NTLMv2 with 128-bit signing and sealing";
            return false;
        }
        flags = (cf & (kNtlmRequired | kNtlmVersion | kNtlmKeyExch | 0x80008000U)) | 0x00820004U;
        size_t header = 48;
        if (flags & kNtlmVersion) {
            if (neg.size() < 40) { err = "truncated NTLM version"; return false; }
            header += 8;
        }
        negotiate = neg;

        using namespace std::chrono;
        uint64_t ns100 = static_cast<uint64_t>(duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count() / 100) + 116444736000000000ULL;
        for (int i = 0; i < 8; ++i) timestamp[i] = static_cast<uint8_t>((ns100 >> (8 * i)) & 0xFF);

        auto target = utf8ToUtf16LE("LOCALRDP");
        std::vector<uint8_t> info;
        appendU16LE(info, 1); appendU16LE(info, static_cast<uint16_t>(target.size())); info.insert(info.end(), target.begin(), target.end());
        appendU16LE(info, 2); appendU16LE(info, static_cast<uint16_t>(target.size())); info.insert(info.end(), target.begin(), target.end());
        appendU16LE(info, 7); appendU16LE(info, 8); info.insert(info.end(), timestamp, timestamp + 8);
        appendU16LE(info, 6); appendU16LE(info, 4); appendU32LE(info, 2); // MsvAvFlags = MIC present
        appendU32LE(info, 0); // MsvAvEOL

        std::vector<uint8_t> p(header, 0);
        memcpy(p.data(), kNtlmSig, 8);
        p[8] = 2; // MessageType = CHALLENGE
        // flags at 20
        p[20] = static_cast<uint8_t>(flags & 0xFF);
        p[21] = static_cast<uint8_t>((flags >> 8) & 0xFF);
        p[22] = static_cast<uint8_t>((flags >> 16) & 0xFF);
        p[23] = static_cast<uint8_t>((flags >> 24) & 0xFF);
        crypto::randomBytes(p.data() + 24, 8);

        auto putField = [&](size_t off, size_t start, size_t sz) {
            p[off + 0] = static_cast<uint8_t>(sz & 0xFF);
            p[off + 1] = static_cast<uint8_t>((sz >> 8) & 0xFF);
            p[off + 2] = p[off + 0];
            p[off + 3] = p[off + 1];
            p[off + 4] = static_cast<uint8_t>(start & 0xFF);
            p[off + 5] = static_cast<uint8_t>((start >> 8) & 0xFF);
            p[off + 6] = static_cast<uint8_t>((start >> 16) & 0xFF);
            p[off + 7] = static_cast<uint8_t>((start >> 24) & 0xFF);
        };
        putField(12, header, target.size());
        putField(40, header + target.size(), info.size());
        if (flags & kNtlmVersion) {
            static const uint8_t ver[8] = { 6, 1, 0, 0, 0, 0, 0, 15 };
            memcpy(p.data() + 48, ver, 8);
        }
        challenge = std::move(p);
        challenge.insert(challenge.end(), target.begin(), target.end());
        challenge.insert(challenge.end(), info.begin(), info.end());
        return true;
    }

    bool authenticate(const std::vector<uint8_t>& auth, const std::string& expectUser,
                      const std::string& expectPass, NtlmSecurity& outSec, std::string& err) {
        if (auth.size() < 64 || memcmp(auth.data(), kNtlmSig, 8) != 0 || readU32LE(auth.data() + 8) != 3) {
            err = "invalid NTLM Authenticate message";
            return false;
        }
        uint32_t af = readU32LE(auth.data() + 60);
        if ((af & kNtlmRequired) != kNtlmRequired ||
            (af & (kNtlmKeyExch | kNtlmVersion)) != (flags & (kNtlmKeyExch | kNtlmVersion))) {
            err = "NTLM flags mismatch";
            return false;
        }
        size_t micOff = 64 + ((af & kNtlmVersion) ? 8 : 0);
        if (auth.size() < micOff + 16) { err = "truncated NTLM MIC"; return false; }

        auto getField = [&](size_t off, const uint8_t*& ptr, size_t& sz) -> bool {
            uint16_t n = readU16LE(auth.data() + off);
            uint16_t alloc = readU16LE(auth.data() + off + 2);
            uint32_t start = readU32LE(auth.data() + off + 4);
            if (alloc < n || start > auth.size() || n > auth.size() - start) return false;
            ptr = auth.data() + start;
            sz = n;
            return true;
        };

        const uint8_t *ntResp = nullptr, *domPtr = nullptr, *usrPtr = nullptr, *sessPtr = nullptr;
        size_t ntRespLen = 0, domLen = 0, usrLen = 0, sessLen = 0;
        if (!getField(20, ntResp, ntRespLen) || !getField(28, domPtr, domLen) ||
            !getField(36, usrPtr, usrLen) || !getField(52, sessPtr, sessLen)) {
            err = "invalid NTLM field offsets";
            return false;
        }

        std::string domain, user;
        if (!utf16LEToUtf8(domPtr, domLen, domain) || !utf16LEToUtf8(usrPtr, usrLen, user)) {
            err = "invalid NTLM UTF-16 user/domain";
            return false;
        }
        if (!iequals(user, expectUser)) {
            err = "NLA username mismatch";
            return false;
        }
        if (ntRespLen < 16 + 32) {
            err = "NTLMv2 response too short";
            return false;
        }
        const uint8_t* proof = ntResp;
        const uint8_t* blob = ntResp + 16;
        size_t blobLen = ntRespLen - 16;

        auto passU16 = utf8ToUtf16LE(expectPass);
        auto ntHash = crypto::md4(passU16.data(), passU16.size());
        auto userDomU16 = utf8ToUtf16LE(asciiUpper(user) + domain);
        auto respKey = crypto::hmacMd5(ntHash.data(), 16, { {userDomU16.data(), userDomU16.size()} });

        auto expectedProof = crypto::hmacMd5(respKey.data(), 16, { {challenge.data() + 24, 8}, {blob, blobLen} });
        if (!crypto::constantTimeEqual(proof, expectedProof.data(), 16)) {
            err = "NTLMv2 password proof failed";
            return false;
        }

        auto sessionKey = crypto::hmacMd5(respKey.data(), 16, { {proof, 16} });
        if (af & kNtlmKeyExch) {
            if (sessLen != 16) { err = "invalid encrypted session key"; return false; }
            crypto::Rc4 rc4;
            rc4.init(sessionKey.data(), 16);
            std::array<uint8_t, 16> exported{};
            rc4.xorStream(exported.data(), sessPtr, 16);
            sessionKey = exported;
        }

        std::vector<uint8_t> authCopy = auth;
        memset(authCopy.data() + micOff, 0, 16);
        auto expectedMic = crypto::hmacMd5(sessionKey.data(), 16, {
            {negotiate.data(), negotiate.size()},
            {challenge.data(), challenge.size()},
            {authCopy.data(), authCopy.size()}
        });
        if (!crypto::constantTimeEqual(auth.data() + micOff, expectedMic.data(), 16)) {
            err = "NTLM MIC verification failed";
            return false;
        }

        outSec = NtlmSecurity::create(sessionKey.data(), (af & kNtlmKeyExch) != 0);
        return true;
    }
};

std::array<uint8_t, 32> credSspBinding(const std::vector<uint8_t>& pubKey,
                                       const std::vector<uint8_t>& nonce,
                                       const char* direction) {
    std::string prefix = std::string("CredSSP ") + direction + " Binding Hash";
    std::vector<uint8_t> buf(prefix.begin(), prefix.end());
    buf.push_back(0);
    buf.insert(buf.end(), nonce.begin(), nonce.end());
    buf.insert(buf.end(), pubKey.begin(), pubKey.end());
    return crypto::sha256(buf.data(), buf.size());
}

} // namespace

bool extractSubjectPublicKeyFromDerCert(const uint8_t* derCert, size_t len, std::vector<uint8_t>& outPubKey) {
    // Certificate ::= SEQUENCE { tbsCertificate SEQUENCE { [0] version?, serialNumber, signature, issuer, validity, subject, subjectPublicKeyInfo SEQUENCE { algorithm, subjectPublicKey BIT STRING } } }
    const uint8_t* p = derCert;
    size_t rem = len;
    DerElem certSeq, tbsSeq;
    if (!takeDer(p, rem, certSeq) || certSeq.tag != 0x30) return false;
    const uint8_t* cp = certSeq.val; size_t crem = certSeq.len;
    if (!takeDer(cp, crem, tbsSeq) || tbsSeq.tag != 0x30) return false;

    const uint8_t* tp = tbsSeq.val; size_t trem = tbsSeq.len;
    DerElem elem;
    if (!takeDer(tp, trem, elem)) return false;
    if (elem.tag == 0xA0) { // optional version
        if (!takeDer(tp, trem, elem)) return false; // serialNumber
    }
    // Skip signature, issuer, validity, subject (4 elements)
    for (int i = 0; i < 4; ++i) {
        if (!takeDer(tp, trem, elem)) return false;
    }
    // Next element is subjectPublicKeyInfo SEQUENCE
    DerElem spki;
    if (!takeDer(tp, trem, spki) || spki.tag != 0x30) return false;
    const uint8_t* sp = spki.val; size_t srem = spki.len;
    DerElem alg, bitStr;
    if (!takeDer(sp, srem, alg) || !takeDer(sp, srem, bitStr) || bitStr.tag != 0x03 || bitStr.len < 2) {
        return false;
    }
    // Skip unused-bits leading byte (bitStr.val[0] == 0 for RSA/ECDSA keys)
    outPubKey.assign(bitStr.val + 1, bitStr.val + bitStr.len);
    return true;
}

bool authenticateCredSSP(
    const std::function<bool(uint8_t* dst, size_t len)>& readExact,
    const std::function<bool(const uint8_t* src, size_t len)>& writeAll,
    const std::vector<uint8_t>& serverPubKey,
    const std::string& expectedUser,
    const std::string& expectedPass,
    std::string& outUser,
    std::string& outDomain,
    std::string& outErr) {

    auto sendFailure = [&]() {
        TsRequest fail;
        fail.version = 6;
        fail.hasErrorCode = true;
        fail.errorCode = 0xC000006D; // STATUS_LOGON_FAILURE
        auto enc = encodeTsRequest(fail);
        writeAll(enc.data(), enc.size());
    };

    if (serverPubKey.empty()) {
        outErr = "missing server TLS public key for CredSSP binding";
        return false;
    }

    // Step 1: Client -> Server TSRequest (Negotiate)
    TsRequest req;
    if (!readTsRequest(readExact, req) || req.version < 5 || !req.hasNegoToken) {
        outErr = "invalid initial CredSSP TSRequest (requires v5+)";
        sendFailure();
        return false;
    }
    int64_t clientVer = req.version;

    std::vector<uint8_t> negotiate, dummyMic;
    bool wrapped = false;
    if (!unwrapNtlmWithMic(req.negoToken, negotiate, wrapped, dummyMic)) {
        outErr = "failed to unwrap NTLM Negotiate token";
        sendFailure();
        return false;
    }

    NtlmAcceptor acceptor;
    if (!acceptor.init(negotiate, outErr)) {
        sendFailure();
        return false;
    }

    TsRequest chResp;
    chResp.version = 6;
    chResp.hasNegoToken = true;
    chResp.negoToken = wrapped ? wrapNtlmSpnego(&acceptor.challenge, false, nullptr) : acceptor.challenge;
    auto chBytes = encodeTsRequest(chResp);
    if (!writeAll(chBytes.data(), chBytes.size())) return false;

    // Step 2: Client -> Server TSRequest (Authenticate + PubKeyAuth + ClientNonce)
    if (!readTsRequest(readExact, req) || req.version != clientVer ||
        !req.hasNegoToken || !req.hasClientNonce || req.clientNonce.size() != 32 || !req.hasPubKeyAuth) {
        outErr = "invalid CredSSP Authenticate TSRequest";
        sendFailure();
        return false;
    }

    std::vector<uint8_t> authTok, mechMic;
    bool authWrapped = false;
    if (!unwrapNtlmWithMic(req.negoToken, authTok, authWrapped, mechMic) || authWrapped != wrapped) {
        outErr = "failed to unwrap NTLM Authenticate token";
        sendFailure();
        return false;
    }

    NtlmSecurity sec;
    if (!acceptor.authenticate(authTok, expectedUser, expectedPass, sec, outErr)) {
        sendFailure();
        return false;
    }

    std::vector<uint8_t> respMic;
    if (wrapped && !mechMic.empty()) {
        std::vector<uint8_t> mechList = derWrap(0x30, kNtlmOidDer, sizeof(kNtlmOidDer));
        if (!sec.verifyMic(mechList, mechMic)) {
            outErr = "SPNEGO mechListMIC verification failed";
            sendFailure();
            return false;
        }
        respMic = sec.mechMic(mechList);
    }

    std::vector<uint8_t> clientBinding;
    auto expectedClientBinding = credSspBinding(serverPubKey, req.clientNonce, "Client-To-Server");
    if (!sec.unseal(req.pubKeyAuth, clientBinding) ||
        clientBinding.size() != 32 ||
        !crypto::constantTimeEqual(clientBinding.data(), expectedClientBinding.data(), 32)) {
        outErr = "CredSSP TLS public-key binding failed";
        sendFailure();
        return false;
    }

    auto serverBinding = credSspBinding(serverPubKey, req.clientNonce, "Server-To-Client");
    TsRequest pubResp;
    pubResp.version = 6;
    pubResp.hasPubKeyAuth = true;
    pubResp.pubKeyAuth = sec.seal(serverBinding.data(), 32);
    if (wrapped) {
        pubResp.hasNegoToken = true;
        pubResp.negoToken = wrapNtlmSpnego(nullptr, true, respMic.empty() ? nullptr : &respMic);
    }
    auto pubBytes = encodeTsRequest(pubResp);
    if (!writeAll(pubBytes.data(), pubBytes.size())) return false;

    // Step 3: Client -> Server TSRequest (AuthInfo = sealed TSCredentials)
    if (!readTsRequest(readExact, req) || req.version != clientVer || !req.hasAuthInfo) {
        outErr = "missing CredSSP AuthInfo";
        sendFailure();
        return false;
    }
    std::vector<uint8_t> plainCreds;
    if (!sec.unseal(req.authInfo, plainCreds)) {
        outErr = "failed to unseal CredSSP AuthInfo";
        sendFailure();
        return false;
    }

    // Parse TSCredentials ::= SEQUENCE { [0] credType INTEGER (1), [1] credentials OCTET STRING }
    const uint8_t* cp = plainCreds.data();
    size_t crem = plainCreds.size();
    DerElem seq, t0, t1, credTypeEl, credOctEl;
    if (!takeDer(cp, crem, seq) || seq.tag != 0x30) { outErr = "bad TSCredentials"; return false; }
    const uint8_t* sp = seq.val; size_t srem = seq.len;
    if (!takeDer(sp, srem, t0) || t0.tag != 0xA0 || !takeDer(sp, srem, t1) || t1.tag != 0xA1) { outErr = "bad TSCredentials fields"; return false; }
    const uint8_t* p0 = t0.val; size_t r0 = t0.len;
    const uint8_t* p1 = t1.val; size_t r1 = t1.len;
    int64_t credType = 0;
    if (!takeDer(p0, r0, credTypeEl) || !parseDerInt(credTypeEl.val, credTypeEl.len, credType) || credType != 1 ||
        !takeDer(p1, r1, credOctEl) || credOctEl.tag != 0x04) {
        outErr = "unsupported CredSSP credential type";
        return false;
    }

    // Parse TSPasswordCreds ::= SEQUENCE { [0] domain OCTET STRING, [1] user OCTET STRING, [2] pass OCTET STRING }
    const uint8_t* pp = credOctEl.val; size_t prem = credOctEl.len;
    DerElem pseq;
    if (!takeDer(pp, prem, pseq) || pseq.tag != 0x30) { outErr = "bad TSPasswordCreds"; return false; }
    const uint8_t* qp = pseq.val; size_t qrem = pseq.len;
    std::string dom, usr, pwd;
    while (qrem > 0) {
        DerElem fld, oct;
        if (!takeDer(qp, qrem, fld)) break;
        const uint8_t* fp = fld.val; size_t frem = fld.len;
        if (!takeDer(fp, frem, oct) || oct.tag != 0x04) continue;
        if (fld.tag == 0xA0) utf16LEToUtf8(oct.val, oct.len, dom);
        else if (fld.tag == 0xA1) utf16LEToUtf8(oct.val, oct.len, usr);
        else if (fld.tag == 0xA2) utf16LEToUtf8(oct.val, oct.len, pwd);
    }

    if (!iequals(usr, expectedUser) || !sameCredentials(expectedUser, pwd, expectedUser, expectedPass)) {
        outErr = "CredSSP delegated credentials mismatch";
        sendFailure();
        return false;
    }

    outUser = usr;
    outDomain = dom;
    return true;
}

} // namespace lrdp::rdp::nla
