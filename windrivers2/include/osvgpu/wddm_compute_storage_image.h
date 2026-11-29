// SPDX-License-Identifier: MIT
#ifndef OSVGPU_COMPUTE_STORAGE_IMAGE_H
#define OSVGPU_COMPUTE_STORAGE_IMAGE_H

#include "osvgpu/mip_layout.h"
#include "osvgpu/draw.h"
#include <string.h>

struct osvgpu_storage_image_format {
    unsigned bytes, components, size_code, type_code;
};

/* SPIR-V ImageFormat enumerants select the channel layout and numeric type. */
static inline struct osvgpu_storage_image_format osvgpu_storage_image_format(unsigned format)
{
    switch (format) {
    case 1: return (struct osvgpu_storage_image_format){16, 4, 0x01, 7}; /* Rgba32f */
    case 2: return (struct osvgpu_storage_image_format){8, 4, 0x03, 7}; /* Rgba16f */
    case 3: return (struct osvgpu_storage_image_format){4, 1, 0x0f, 7}; /* R32f */
    case 4: return (struct osvgpu_storage_image_format){4, 4, 0x08, 2}; /* Rgba8 */
    case 5: return (struct osvgpu_storage_image_format){4, 4, 0x08, 1}; /* Rgba8Snorm */
    case 6: return (struct osvgpu_storage_image_format){8, 2, 0x04, 7}; /* Rg32f */
    case 21: return (struct osvgpu_storage_image_format){16, 4, 0x01, 3}; /* Rgba32i */
    case 22: return (struct osvgpu_storage_image_format){8, 4, 0x03, 3}; /* Rgba16i */
    case 23: return (struct osvgpu_storage_image_format){4, 4, 0x08, 3}; /* Rgba8i */
    case 24: return (struct osvgpu_storage_image_format){4, 1, 0x0f, 3}; /* R32i */
    case 25: return (struct osvgpu_storage_image_format){8, 2, 0x04, 3}; /* Rg32i */
    case 30: return (struct osvgpu_storage_image_format){16, 4, 0x01, 4}; /* Rgba32ui */
    case 31: return (struct osvgpu_storage_image_format){8, 4, 0x03, 4}; /* Rgba16ui */
    case 32: return (struct osvgpu_storage_image_format){4, 4, 0x08, 4}; /* Rgba8ui */
    case 33: return (struct osvgpu_storage_image_format){4, 1, 0x0f, 4}; /* R32ui */
    case 35: return (struct osvgpu_storage_image_format){8, 2, 0x04, 4}; /* Rg32ui */
    default: return (struct osvgpu_storage_image_format){0, 0, 0, 0};
    }
}

static inline int osvgpu_storage_image_atomic_format(unsigned format)
{
    return format == 24 || format == 33; /* R32i and R32ui */
}

/* A single-level, single-layer, one-GOB block-linear image descriptor.
 * Kernel-owned allocation metadata supplies the VA and dimensions. */
static inline int osvgpu_encode_storage_image_tic(
    const struct osvgpu_draw_allocation *a, unsigned format, uint32_t tic[8])
{
    struct osvgpu_mip_layout layout;
    const struct osvgpu_storage_image_format f = osvgpu_storage_image_format(format);
    const uint32_t flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    const uint64_t limit = OSVGPU_GPFIFO_GPU_VA_LIMIT;
    if (!a || !tic || !f.bytes || !a->gpu_va || (a->gpu_va & 511u) ||
        a->gpu_va >= limit || a->bytes > limit - a->gpu_va ||
        a->flags != flags || osvgpu_optimal_color_texel_bytes(a->format) != f.bytes ||
        osvgpu_one_gob_mip_layout_make(f.bytes, a->width, a->height, 1, &layout) ||
        a->pitch != layout.levels[0].row_bytes ||
        a->bytes != ((layout.bytes + OSVGPU_PAGE_BYTES - 1u) & ~(OSVGPU_PAGE_BYTES - 1u)))
        return OSVGPU_ERR_RANGE;

    const uint32_t alpha = f.components == 4 ? 5 :
        (f.type_code == 3 || f.type_code == 4) ? 6 : 7;
    const uint32_t words[8] = {
        f.size_code | (f.type_code << 7) | (f.type_code << 10) |
        (f.type_code << 13) | (f.type_code << 16) | (2u << 19) |
        ((f.components >= 2 ? 3u : 0u) << 22) |
        ((f.components == 4 ? 4u : 0u) << 25) | (alpha << 28),
        (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (3u << 21),
        0,
        (a->width - 1) | (1u << 23) | (7u << 29),
        (a->height - 1) | (1u << 31),
        0, 0,
    };
    memcpy(tic, words, sizeof(words));
    return OSVGPU_OK;
}
#endif
