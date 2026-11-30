/* SPDX-License-Identifier: MIT */
/* The functions src/um/nvenc/osvgpu_nvenc_blocklinear.c defines. The NVENC
 * client gets this header from the external reference encoder; the capture
 * program test compiles that file without it. */
#ifndef OSVGPU_TEST_BLOCKLINEAR_H
#define OSVGPU_TEST_BLOCKLINEAR_H
#include <stddef.h>
#include <stdint.h>
size_t bl_offset(size_t x, size_t y, size_t pitch, unsigned bh);
size_t bl_plane_size(size_t pitch, size_t rows, unsigned bh);
void bl_tile_plane(uint8_t *dst, const uint8_t *src, size_t src_stride, size_t width,
                   size_t rows, size_t pitch, unsigned bh);
size_t nvenc_in_offset(size_t x, size_t y, size_t pitch);
size_t nvenc_in_plane_size(size_t pitch, size_t rows);
void nvenc_in_tile_plane(uint8_t *dst, const uint8_t *src, size_t src_stride, size_t width,
                         size_t rows, size_t pitch);
void nvenc_in_untile_plane(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t width,
                           size_t rows, size_t pitch);
void nvenc_in_tile_bgra(uint8_t *dst_luma, uint8_t *dst_chroma, const uint8_t *src,
                        size_t src_stride, size_t width, size_t rows, size_t pitch);
void nvenc_in_tile_l10r(uint8_t *dst_luma, uint8_t *dst_chroma, const uint8_t *src,
                        size_t src_stride, size_t width, size_t rows, size_t pitch);
#endif
