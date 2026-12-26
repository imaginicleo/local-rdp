#include "rdp_crypto.h"
#include <cstring>
#include <random>

#if defined(__APPLE__)
#include <stdlib.h>
#endif

namespace lrdp::rdp::crypto {

static inline uint32_t rotl32(uint32_t x, uint32_t n) { return (x << n) | (x >> (32 - n)); }
static inline uint32_t rotr32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static inline uint32_t loadLE32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
static inline void storeLE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}
static inline uint32_t loadBE32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}
static inline void storeBE32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

// RFC 1320 MD4 (required for NTLMv2 NT hash inside TLS)
std::array<uint8_t, 16> md4(const uint8_t* data, size_t len) {
    uint32_t a = 0x67452301U, b = 0xEFCDAB89U, c = 0x98BADCFEU, d = 0x10325476U;
    std::vector<uint8_t> msg(data, data + len);
    uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(static_cast<uint8_t>((bitLen >> (8 * i)) & 0xFF));

    auto F = [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (~x & z); };
    auto G = [](uint32_t x, uint32_t y, uint32_t z) { return (x & y) | (x & z) | (y & z); };
    auto H = [](uint32_t x, uint32_t y, uint32_t z) { return x ^ y ^ z; };

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t X[16];
        for (int i = 0; i < 16; ++i) X[i] = loadLE32(msg.data() + off + i * 4);
        uint32_t A = a, B = b, C = c, D = d;

        static const uint32_t s1[4] = {3, 7, 11, 19};
        for (int i = 0; i < 16; ++i) {
            uint32_t t = rotl32(A + F(B, C, D) + X[i], s1[i & 3]);
            A = D; D = C; C = B; B = t;
        }
        static const int k2[16] = {0, 4, 8, 12, 1, 5, 9, 13, 2, 6, 10, 14, 3, 7, 11, 15};
        static const uint32_t s2[4] = {3, 5, 9, 13};
        for (int i = 0; i < 16; ++i) {
            uint32_t t = rotl32(A + G(B, C, D) + X[k2[i]] + 0x5A827999U, s2[i & 3]);
            A = D; D = C; C = B; B = t;
        }
        static const int k3[16] = {0, 8, 4, 12, 2, 10, 6, 14, 1, 9, 5, 13, 3, 11, 7, 15};
        static const uint32_t s3[4] = {3, 9, 11, 15};
        for (int i = 0; i < 16; ++i) {
            uint32_t t = rotl32(A + H(B, C, D) + X[k3[i]] + 0x6ED9EBA1U, s3[i & 3]);
            A = D; D = C; C = B; B = t;
        }
        a += A; b += B; c += C; d += D;
    }

    std::array<uint8_t, 16> out{};
    storeLE32(out.data() + 0, a);
    storeLE32(out.data() + 4, b);
    storeLE32(out.data() + 8, c);
    storeLE32(out.data() + 12, d);
    return out;
}

// RFC 1321 MD5
std::array<uint8_t, 16> md5(const uint8_t* data, size_t len) {
    static const uint32_t K[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391
    };
    static const uint32_t S[64] = {
        7,12,17,22, 7,12,17,22, 7,12,17,22, 7,12,17,22,
        5, 9,14,20, 5, 9,14,20, 5, 9,14,20, 5, 9,14,20,
        4,11,16,23, 4,11,16,23, 4,11,16,23, 4,11,16,23,
        6,10,15,21, 6,10,15,21, 6,10,15,21, 6,10,15,21
    };

    uint32_t a0 = 0x67452301U, b0 = 0xEFCDAB89U, c0 = 0x98BADCFEU, d0 = 0x10325476U;
    std::vector<uint8_t> msg(data, data + len);
    uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    for (int i = 0; i < 8; ++i) msg.push_back(static_cast<uint8_t>((bitLen >> (8 * i)) & 0xFF));

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t M[16];
        for (int i = 0; i < 16; ++i) M[i] = loadLE32(msg.data() + off + i * 4);
        uint32_t A = a0, B = b0, C = c0, D = d0;
        for (int i = 0; i < 64; ++i) {
            uint32_t F = 0, g = 0;
            if (i < 16)      { F = (B & C) | (~B & D); g = i; }
            else if (i < 32) { F = (D & B) | (~D & C); g = (5 * i + 1) & 15; }
            else if (i < 48) { F = B ^ C ^ D;          g = (3 * i + 5) & 15; }
            else             { F = C ^ (B | ~D);       g = (7 * i) & 15; }
            F = F + A + K[i] + M[g];
            A = D; D = C; C = B; B = B + rotl32(F, S[i]);
        }
        a0 += A; b0 += B; c0 += C; d0 += D;
    }

    std::array<uint8_t, 16> out{};
    storeLE32(out.data() + 0, a0);
    storeLE32(out.data() + 4, b0);
    storeLE32(out.data() + 8, c0);
    storeLE32(out.data() + 12, d0);
    return out;
}

std::array<uint8_t, 16> hmacMd5(const uint8_t* key, size_t keyLen,
                                const std::vector<std::pair<const uint8_t*, size_t>>& parts) {
    uint8_t kBlock[64] = {};
    if (keyLen > 64) {
        auto h = md5(key, keyLen);
        memcpy(kBlock, h.data(), 16);
    } else if (keyLen > 0) {
        memcpy(kBlock, key, keyLen);
    }

    std::vector<uint8_t> inner;
    size_t totalParts = 0;
    for (const auto& pr : parts) totalParts += pr.second;
    inner.reserve(64 + totalParts);
    for (int i = 0; i < 64; ++i) inner.push_back(kBlock[i] ^ 0x36);
    for (const auto& pr : parts) {
        if (pr.second > 0 && pr.first) inner.insert(inner.end(), pr.first, pr.first + pr.second);
    }
    auto ih = md5(inner.data(), inner.size());

    uint8_t outer[64 + 16];
    for (int i = 0; i < 64; ++i) outer[i] = kBlock[i] ^ 0x5C;
    memcpy(outer + 64, ih.data(), 16);
    return md5(outer, sizeof(outer));
}

// FIPS 180-4 SHA-256
std::array<uint8_t, 32> sha256(const uint8_t* data, size_t len) {
    static const uint32_t K[64] = {
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
    };
    uint32_t H[8] = {
        0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
        0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19
    };

    std::vector<uint8_t> msg(data, data + len);
    uint64_t bitLen = static_cast<uint64_t>(len) * 8ULL;
    msg.push_back(0x80);
    while ((msg.size() % 64) != 56) msg.push_back(0);
    for (int i = 7; i >= 0; --i) msg.push_back(static_cast<uint8_t>((bitLen >> (8 * i)) & 0xFF));

    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = loadBE32(msg.data() + off + i * 4);
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a=H[0], b=H[1], c=H[2], d=H[3], e=H[4], f=H[5], g=H[6], h=H[7];
        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ (~e & g);
            uint32_t t1 = h + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e; H[5]+=f; H[6]+=g; H[7]+=h;
    }

    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) storeBE32(out.data() + i * 4, H[i]);
    return out;
}

void Rc4::init(const uint8_t* key, size_t keyLen) {
    for (int k = 0; k < 256; ++k) s[k] = static_cast<uint8_t>(k);
    uint8_t jj = 0;
    for (int k = 0; k < 256; ++k) {
        jj = static_cast<uint8_t>(jj + s[k] + key[k % keyLen]);
        std::swap(s[k], s[jj]);
    }
    i = 0;
    j = 0;
}

void Rc4::xorStream(uint8_t* dst, const uint8_t* src, size_t len) {
    for (size_t k = 0; k < len; ++k) {
        i = static_cast<uint8_t>(i + 1);
        j = static_cast<uint8_t>(j + s[i]);
        std::swap(s[i], s[j]);
        uint8_t ks = s[static_cast<uint8_t>(s[i] + s[j])];
        dst[k] = src[k] ^ ks;
    }
}

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) diff |= (a[i] ^ b[i]);
    return diff == 0;
}

void randomBytes(uint8_t* dst, size_t len) {
#if defined(__APPLE__)
    arc4random_buf(dst, len);
#else
    std::random_device rd;
    for (size_t i = 0; i < len; ++i) dst[i] = static_cast<uint8_t>(rd() & 0xFF);
#endif
}

} // namespace lrdp::rdp::crypto
