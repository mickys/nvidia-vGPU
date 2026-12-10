// SPDX-License-Identifier: MIT
#pragma once
#include "osvgpu/mip_layout.h"
#include <cstddef>
#include <cstring>

// Native BGRA targets already have DIB channel order. Each 16-byte run
// within a GOB is contiguous; the next run can start on another GOB row.
inline bool osvgpu_present_tiled_bgra(const osvgpu_mip_layout &layout,
    const uint8_t *source, size_t size, uint8_t *out, size_t capacity,
    uint32_t width, uint32_t height)
{
    if (!source || !out || !width || !height || layout.count != 1 ||
        layout.texel_bytes != 4 || width != layout.levels[0].width ||
        height != layout.levels[0].height || layout.bytes > size ||
        uint64_t(width) * height > capacity / 4) return false;
    for (uint32_t y = 0; y < height; ++y) {
        for (uint32_t x = 0; x < width;) {
            uint32_t offset;
            const uint32_t pixels = width - x < 4 ? width - x : 4;
            if (osvgpu_mip_texel_offset(&layout, 0, x, y, &offset) ||
                offset > size || size - offset < pixels * 4) return false;
            std::memcpy(out, source + offset, pixels * 4);
            out += pixels * 4;
            x += pixels;
        }
    }
    return true;
}
