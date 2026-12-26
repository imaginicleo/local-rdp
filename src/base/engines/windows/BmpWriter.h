#pragma once
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

inline bool writeBgraToBmp24(const std::string& path, const uint8_t* bgra, uint32_t width, uint32_t height, uint32_t rowPitch) {
    if (!bgra || width == 0 || height == 0) return false;
    uint32_t dstRowBytes = (width * 3 + 3) & ~3U;
    uint32_t imageSize = dstRowBytes * height;
    uint32_t fileSize = 54 + imageSize;

    uint8_t header[54] = {};
    header[0] = 'B';
    header[1] = 'M';
    *reinterpret_cast<uint32_t*>(header + 2) = fileSize;
    *reinterpret_cast<uint32_t*>(header + 10) = 54;
    *reinterpret_cast<uint32_t*>(header + 14) = 40;
    *reinterpret_cast<int32_t*>(header + 18) = static_cast<int32_t>(width);
    *reinterpret_cast<int32_t*>(header + 22) = static_cast<int32_t>(height); // bottom-up
    *reinterpret_cast<uint16_t*>(header + 26) = 1;
    *reinterpret_cast<uint16_t*>(header + 28) = 24;
    *reinterpret_cast<uint32_t*>(header + 34) = imageSize;

    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    fwrite(header, 1, sizeof(header), f);

    std::vector<uint8_t> row(dstRowBytes, 0);
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src = bgra + static_cast<size_t>(height - 1 - y) * rowPitch;
        for (uint32_t x = 0; x < width; ++x) {
            row[x * 3 + 0] = src[x * 4 + 0]; // B
            row[x * 3 + 1] = src[x * 4 + 1]; // G
            row[x * 3 + 2] = src[x * 4 + 2]; // R
        }
        fwrite(row.data(), 1, dstRowBytes, f);
    }
    fclose(f);
    return true;
}
