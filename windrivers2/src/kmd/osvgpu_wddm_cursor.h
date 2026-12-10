/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_CURSOR_H
#define OSVGPU_WDDM_CURSOR_H

#include <stdint.h>
#include <string.h>

#define OSVGPU_CURSOR_LIMIT 256u

enum osvgpu_cursor_format {
    OSVGPU_CURSOR_MONO = 1u,
    OSVGPU_CURSOR_COLOR = 2u,
    OSVGPU_CURSOR_MASKED = 4u,
};

struct osvgpu_cursor_image {
    unsigned width, height, pitch, format, hot_x, hot_y;
    uint8_t pixels[OSVGPU_CURSOR_LIMIT * OSVGPU_CURSOR_LIMIT * 4u];
};

struct osvgpu_cursor_under {
    unsigned x, y, width, height;
    uint32_t pixels[OSVGPU_CURSOR_LIMIT * OSVGPU_CURSOR_LIMIT];
};

/* Copy the visible bytes of each input row, preserving BOTH monochrome masks.
 * Validate the input before replacing a live shape. */
static inline int osvgpu_cursor_set_image(struct osvgpu_cursor_image *image,
    unsigned format, unsigned width, unsigned height, unsigned pitch,
    unsigned hot_x, unsigned hot_y, const void *input)
{
    if (!input || !width || !height || width > OSVGPU_CURSOR_LIMIT ||
        height > OSVGPU_CURSOR_LIMIT || hot_x >= width || hot_y >= height ||
        (format != OSVGPU_CURSOR_MONO && format != OSVGPU_CURSOR_COLOR &&
         format != OSVGPU_CURSOR_MASKED))
        return 0;
    const unsigned rows = format == OSVGPU_CURSOR_MONO ? height * 2u : height;
    const unsigned bytes = format == OSVGPU_CURSOR_MONO ? (width + 7u) / 8u : width * 4u;
    if (pitch < bytes || pitch > UINT32_MAX / rows)
        return 0;
    const uint8_t *pixels = input;
    if (format == OSVGPU_CURSOR_MASKED) {
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x) {
                unsigned alpha = pixels[(size_t)y * pitch + x * 4u + 3u];
                if (alpha && alpha != 255u)
                    return 0;
            }
    }
    for (unsigned y = 0; y < rows; ++y)
        memcpy(image->pixels + y * bytes, pixels + (size_t)y * pitch, bytes);
    image->width = width;
    image->height = height;
    image->pitch = bytes;
    image->format = format;
    image->hot_x = hot_x;
    image->hot_y = hot_y;
    return 1;
}

static inline uint32_t osvgpu_cursor_pixel(const struct osvgpu_cursor_image *image,
    unsigned x, unsigned y, uint32_t desktop)
{
    const uint8_t *row = image->pixels + y * image->pitch;
    const uint32_t reserved = desktop & 0xff000000u;
    if (image->format == OSVGPU_CURSOR_MONO) {
        const unsigned bit = 0x80u >> (x & 7u);
        const uint32_t and_mask = row[x / 8u] & bit ? 0x00ffffffu : 0;
        const uint32_t xor_mask = row[image->height * image->pitch + x / 8u] & bit ?
            0x00ffffffu : 0;
        return reserved | ((desktop & and_mask) ^ xor_mask);
    }
    const uint8_t *src = row + x * 4u;
    if (image->format == OSVGPU_CURSOR_MASKED) {
        const uint32_t rgb = src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16);
        return (src[3] ? desktop ^ rgb : reserved | rgb);
    }
    uint32_t result = reserved;
    for (unsigned shift = 0; shift < 24u; shift += 8u) {
        /* Match the source-alpha blend used to display a DXGI color pointer. */
        const unsigned component = (src[shift / 8u] * src[3] +
            ((desktop >> shift) & 255u) * (255u - src[3]) + 127u) / 255u;
        result |= (uint32_t)component << shift;
    }
    return result;
}

/* The caller serializes access to the console framebuffer and restores the
 * last overlay before repainting the desktop or drawing a new pointer. */
static inline void osvgpu_cursor_restore(struct osvgpu_cursor_under *under,
    void *view, unsigned pitch)
{
    for (unsigned y = 0; y < under->height; ++y)
        memcpy((uint8_t *)view + (size_t)(under->y + y) * pitch + under->x * 4u,
            under->pixels + y * under->width, under->width * 4u);
    under->height = 0;
}

static inline void osvgpu_cursor_draw(const struct osvgpu_cursor_image *image,
    struct osvgpu_cursor_under *under, void *view, unsigned pitch,
    unsigned width, unsigned height, int64_t left, int64_t top)
{
    if (!image->width || !image->height || left >= width || top >= height ||
        left <= -(int64_t)image->width || top <= -(int64_t)image->height)
        return;
    const unsigned x = left < 0 ? 0 : (unsigned)left;
    const unsigned y = top < 0 ? 0 : (unsigned)top;
    const unsigned src_x = (unsigned)(x - left), src_y = (unsigned)(y - top);
    const unsigned w = image->width - src_x, h = image->height - src_y;
    under->x = x;
    under->y = y;
    under->width = w < width - x ? w : width - x;
    under->height = h < height - y ? h : height - y;
    for (unsigned row = 0; row < under->height; ++row) {
        uint32_t *output = (uint32_t *)((uint8_t *)view + (size_t)(y + row) * pitch) + x;
        uint32_t *saved = under->pixels + row * under->width;
        memcpy(saved, output, under->width * 4u);
        for (unsigned col = 0; col < under->width; ++col)
            output[col] = osvgpu_cursor_pixel(image, src_x + col, src_y + row, saved[col]);
    }
}

#endif
