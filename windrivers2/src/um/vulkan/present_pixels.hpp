// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>

// Pack the visible bytes of each row into a top-down 32-bit BI_RGB DIB.
// Both spans must describe distinct allocations. DIB ignores the alpha byte.
inline bool osvgpu_pack_present_pixels(const uint8_t *source, size_t source_size,
    size_t source_pitch, uint8_t *dib, size_t dib_size, uint32_t width,
    uint32_t height, bool source_is_bgra)
{
    if (!source || !dib || !width || !height || width > SIZE_MAX / 4)
        return false;

    const size_t row_bytes = size_t{width} * 4;
    if (row_bytes > source_pitch || row_bytes > source_size ||
        height - 1 > (source_size - row_bytes) / source_pitch ||
        height > dib_size / row_bytes)
        return false;

    for (uint32_t y = 0; y < height; ++y) {
        const auto *input = source + size_t{y} * source_pitch;
        auto *output = dib + size_t{y} * row_bytes;
        if (source_is_bgra) {
            std::memcpy(output, input, row_bytes);
            continue;
        }
        for (size_t x = 0; x < row_bytes; x += 4) {
            output[x] = input[x + 2];
            output[x + 1] = input[x + 1];
            output[x + 2] = input[x];
            output[x + 3] = input[x + 3];
        }
    }

    return true;
}
