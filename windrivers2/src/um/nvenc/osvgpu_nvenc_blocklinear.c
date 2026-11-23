/* Portable implementation of the mickys/nvenc blocklinear.h interface: the
 * same layouts as its blocklinear.c without the macOS-only acceleration. */
#include "blocklinear.h"
#include <string.h>

size_t bl_offset(size_t x, size_t y, size_t pitch, unsigned bh)
{
    size_t gob = ((x % 64) / 32) * 256 + ((y % 8) / 2) * 64 + ((x % 32) / 16) * 32 + (y % 2) * 16 + (x % 16);
    size_t blockRows = (size_t)8 << bh, blocksPerRow = pitch / 64;
    size_t block = (y / blockRows) * blocksPerRow + x / 64;
    return block * ((size_t)512 << bh) + ((y / 8) % ((size_t)1 << bh)) * 512 + gob;
}

size_t bl_plane_size(size_t pitch, size_t rows, unsigned bh)
{
    size_t blockRows = (size_t)8 << bh;
    return pitch * ((rows + blockRows - 1) / blockRows) * blockRows;
}

void bl_tile_plane(uint8_t *dst, const uint8_t *src, size_t src_stride, size_t width, size_t rows, size_t pitch, unsigned bh)
{
    for (size_t y = 0; y < rows; y++)
        for (size_t x = 0; x < width; x += 16) {
            size_t n = width - x < 16 ? width - x : 16;
            memcpy(dst + bl_offset(x, y, pitch, bh), src + y * src_stride + x, n);
        }
}

/* NVENC's input layout: 64x16 tiles of 1 KB, 16-byte runs contiguous. */
size_t nvenc_in_offset(size_t x, size_t y, size_t pitch)
{
    size_t in = (x % 16) + (y % 4) * 16 + ((x / 16) % 2) * 64 + ((y / 4) % 2) * 128 + ((x / 32) % 2) * 256 + ((y / 8) % 2) * 512;
    return (y / 16) * pitch * 16 + (x / 64) * 1024 + in;
}

size_t nvenc_in_plane_size(size_t pitch, size_t rows) { return pitch * ((rows + 15) / 16) * 16; }

void nvenc_in_tile_plane(uint8_t *dst, const uint8_t *src, size_t src_stride, size_t width, size_t rows, size_t pitch)
{
    for (size_t y = 0; y < rows; y++)
        for (size_t x = 0; x < width; x += 16) {
            size_t n = width - x < 16 ? width - x : 16;
            memcpy(dst + nvenc_in_offset(x, y, pitch), src + y * src_stride + x, n);
        }
}

void nvenc_in_untile_plane(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t width, size_t rows, size_t pitch)
{
    for (size_t y = 0; y < rows; y++)
        for (size_t x = 0; x < width; x += 16) {
            size_t n = width - x < 16 ? width - x : 16;
            memcpy(dst + y * dst_stride + x, src + nvenc_in_offset(x, y, pitch), n);
        }
}

/* BGRA to NV12, BT.709 video range, chroma from the 2x2 average. */
void nvenc_in_tile_bgra(uint8_t *dst_luma, uint8_t *dst_chroma, const uint8_t *src, size_t src_stride, size_t width, size_t rows, size_t pitch)
{
    for (size_t y = 0; y < rows; y++) {
        const uint8_t *row = src + y * src_stride;
        for (size_t x = 0; x < width; x++) {
            const int b = row[x * 4], g = row[x * 4 + 1], r = row[x * 4 + 2];
            dst_luma[nvenc_in_offset(x, y, pitch)] = (uint8_t)(16 + ((47 * r + 157 * g + 16 * b + 128) >> 8));
        }
    }
    for (size_t y = 0; y < rows; y += 2) {
        const uint8_t *row0 = src + y * src_stride;
        const uint8_t *row1 = y + 1 < rows ? row0 + src_stride : row0;
        for (size_t x = 0; x < width; x += 2) {
            const size_t x1 = x + 1 < width ? x + 1 : x;
            const int b = row0[x * 4] + row0[x1 * 4] + row1[x * 4] + row1[x1 * 4];
            const int g = row0[x * 4 + 1] + row0[x1 * 4 + 1] + row1[x * 4 + 1] + row1[x1 * 4 + 1];
            const int r = row0[x * 4 + 2] + row0[x1 * 4 + 2] + row1[x * 4 + 2] + row1[x1 * 4 + 2];
            dst_chroma[nvenc_in_offset(x, y / 2, pitch)] = (uint8_t)(128 + ((-26 * r - 87 * g + 112 * b + 512) >> 10));
            dst_chroma[nvenc_in_offset(x + 1, y / 2, pitch)] = (uint8_t)(128 + ((112 * r - 102 * g - 10 * b + 512) >> 10));
        }
    }
}

/* 10-bit packed RGB input is a macOS capture format; not offered here. */
void nvenc_in_tile_l10r(uint8_t *dst_luma, uint8_t *dst_chroma, const uint8_t *src, size_t src_stride, size_t width, size_t rows, size_t pitch)
{
    (void)dst_luma; (void)dst_chroma; (void)src; (void)src_stride; (void)width; (void)rows; (void)pitch;
}
