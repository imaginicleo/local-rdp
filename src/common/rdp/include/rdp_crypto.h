#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace lrdp::rdp::crypto {

std::array<uint8_t, 16> md4(const uint8_t* data, size_t len);
std::array<uint8_t, 16> md5(const uint8_t* data, size_t len);
std::array<uint8_t, 16> hmacMd5(const uint8_t* key, size_t keyLen,
                                const std::vector<std::pair<const uint8_t*, size_t>>& parts);
std::array<uint8_t, 32> sha256(const uint8_t* data, size_t len);

struct Rc4 {
    uint8_t s[256];
    uint8_t i = 0;
    uint8_t j = 0;

    void init(const uint8_t* key, size_t keyLen);
    void xorStream(uint8_t* dst, const uint8_t* src, size_t len);
};

bool constantTimeEqual(const uint8_t* a, const uint8_t* b, size_t len);
void randomBytes(uint8_t* dst, size_t len);

} // namespace lrdp::rdp::crypto
