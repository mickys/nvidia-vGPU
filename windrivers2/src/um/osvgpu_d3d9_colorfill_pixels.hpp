#pragma once
#include <stdint.h>
#include <stddef.h>

namespace osvgpu_colorfill {
constexpr unsigned width = 64, height = 64;
constexpr unsigned left = 9, top = 13, right = 43, bottom = 51;
constexpr uint32_t background = 0x42234a71u, foreground = 0xb7d89136u;
struct Result { unsigned inside, outside, bad; };
inline bool check(const void *pixels, int pitch, Result &result, bool has_alpha = false)
{
    result = {};
    if (!pixels || pitch < static_cast<int>(width * sizeof(uint32_t)) ||
        (pitch % static_cast<int>(sizeof(uint32_t))) != 0)
        return false;
    const uint32_t mask = has_alpha ? 0xffffffffu : 0x00ffffffu;
    const auto *base = static_cast<const unsigned char *>(pixels);
    for (unsigned y = 0; y < height; ++y) {
        const auto *row = reinterpret_cast<const uint32_t *>(base + static_cast<size_t>(y) * pitch);
        for (unsigned x = 0; x < width; ++x) {
            const bool inside = x >= left && x < right && y >= top && y < bottom;
            if (inside) ++result.inside; else ++result.outside;
            result.bad += ((row[x] ^ (inside ? foreground : background)) & mask) != 0;
        }
    }
    return true;
}
}
