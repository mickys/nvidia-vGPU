#ifndef OSVGPU_TEXTURE_H
#define OSVGPU_TEXTURE_H
#include <stdint.h>
#include <string.h>
#include "osvgpu/draw.h"
#include "osvgpu/escape.h"
#include "osvgpu/mip_layout.h"
#if OSVGPU_INTERNAL_PLANE_VIEWS
/* Rebase a typed view within its kernel-owned video allocation. */
static inline int osvgpu_draw_plane_view(struct osvgpu_draw_allocation *a, uint32_t format)
{
    struct osvgpu_plane_span p;
    if (!a || a->flags || !a->gpu_va || a->gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        a->bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - a->gpu_va ||
        !osvgpu_plane_span(a->format, format, a->width, a->height, &p) ||
        a->pitch != p.pitch || a->bytes != p.total)
        return 0;
    a->gpu_va += p.offset;
    a->width = p.width;
    a->height = p.height;
    a->bytes = p.bytes;
    a->format = format;
    return 1;
}
#endif
/* NVIDIA clc997tex.h COMPONENTS_SIZES, DATA_TYPE and SOURCE fields.
 * This word is shared by the block-linear and pitch-linear headers. */
static inline uint32_t osvgpu_color_texture_word(uint32_t format)
{
    /* C997 texture component sizes, type and RGBA sources. BC4/5 expand to R001/RG01. */
    switch (format) {
    case OSVGPU_DXGI_FORMAT_BC2_UNORM:
    case OSVGPU_DXGI_FORMAT_BC2_UNORM_SRGB: return 0x58d24925u; /* DXT23 */
    case OSVGPU_DXGI_FORMAT_BC4_UNORM: return 0x70124927u; /* DXN1 UNORM */
    case OSVGPU_DXGI_FORMAT_BC4_SNORM: return 0x701124a7u; /* DXN1 SNORM */
    case OSVGPU_DXGI_FORMAT_BC5_UNORM: return 0x70d24928u; /* DXN2 UNORM */
    case OSVGPU_DXGI_FORMAT_BC5_SNORM: return 0x70d124a8u; /* DXN2 SNORM */
    case OSVGPU_DXGI_FORMAT_BC6H_UF16: return 0x78d7ff91u;
    case OSVGPU_DXGI_FORMAT_BC6H_SF16: return 0x78d7ff90u;
    case OSVGPU_DXGI_FORMAT_BC7_UNORM:
    case OSVGPU_DXGI_FORMAT_BC7_UNORM_SRGB: return 0x58d24917u; /* BC7U */
    case OSVGPU_DXGI_FORMAT_R11G11B10_FLOAT: return 0x78d7ffa1u;
    case OSVGPU_DXGI_FORMAT_R9G9B9E5_SHAREDEXP: return 0x78d7ffa0u;
    case OSVGPU_DXGI_FORMAT_B5G6R5_UNORM: return 0x74e24915u;
    case OSVGPU_DXGI_FORMAT_B5G5R5A1_UNORM: return 0x54e24914u;
    case OSVGPU_DXGI_FORMAT_B4G4R4A4_UNORM: return 0x54e24912u;
    default: break;
    }
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (format == 49 || format == 56 || format == 35) {
        const uint32_t sizes = format == 49 ? 0x18u : format == 56 ? 0x1bu : 0x0cu;
        return sizes | (2u << 7) | (2u << 10) | (2u << 13) | (2u << 16) |
            (2u << 19) | ((format == 56 ? 0u : 3u) << 22) | (7u << 28);
    }
#endif
    if (format == OSVGPU_DXGI_FORMAT_R16_FLOAT)
        return 0x1bu | (7u << 7) | (7u << 10) | (7u << 13) | (7u << 16) |
            (2u << 19) | (7u << 28); /* R16 float, R001 */
    if (format == OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET || format == OSVGPU_DXGI_FORMAT_R32_FLOAT)
        return 0x0fu | (7u << 7) | (7u << 10) | (7u << 13) | (7u << 16) |
            (2u << 19) | (7u << 28); /* R32 float, R001 */
    if (format == OSVGPU_ESCAPE_FORMAT_R8_UNORM)
        return 0x1du | (2u << 7) | (2u << 10) | (2u << 13) | (2u << 16) |
            (2u << 19) | (7u << 28); /* R8 UNORM, (R, 0, 0, 1). */
    if (format == OSVGPU_ESCAPE_FORMAT_A8_UNORM)
        return 0x1du | (2u << 7) | (2u << 10) | (2u << 13) | (2u << 16) |
            (2u << 28); /* The R8 component as alpha: (0, 0, 0, R). */
    if (format == OSVGPU_DXGI_FORMAT_RG32_FLOAT)
        return 4u | (7u << 7) | (7u << 10) | (7u << 13) | (7u << 16) |
            (2u << 19) | (3u << 22) | (7u << 28); /* R32_G32, FLOAT, RG01 */
    const int fp32 = format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT;
    const int fp16 = format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT;
    const int bgrx = osvgpu_bgrx8_format(format);
    const int bgra = bgrx || format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    const uint32_t size = fp32 ? 1u : fp16 ? 3u : format == OSVGPU_DXGI_FORMAT_RGB10A2_UNORM ? 9u :
        (format == OSVGPU_DXGI_FORMAT_BC3_UNORM ||
         format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB) ? 0x26u : /* DXT45 */
        (format == OSVGPU_DXGI_FORMAT_BC1_UNORM ||
         format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB) ? 0x24u : 8u; /* DXT1 */
    const uint32_t type = (fp32 || fp16) ? 7u : format == OSVGPU_DXGI_FORMAT_RGBA8_UINT ? 4u : 2u;
    return size | (type << 7) | (type << 10) | (type << 13) | (type << 16) |
        ((bgra ? 4u : 2u) << 19) | (3u << 22) | ((bgra ? 2u : 4u) << 25) |
        ((bgrx ? 7u : 5u) << 28); /* BGRX has constant float one for alpha. */
}

/* Candidate sampled C997 header for the diagnostic RGBA8 4x RT backing.
 * The exact backing flag denotes one mip and one slice. The RT uses one
 * 64-byte x 8-row GOB per block, equivalent to NIL with a 512-byte tile
 * limit. The TIC uses logical pixels and expands them via MODE_2X2.
 * This encodes the descriptor only. Native qualification must establish the
 * effective GPU mapping and sample reads before runtime view validation uses it. */
static inline int osvgpu_rgba8_4x_texture_header(
    const struct osvgpu_draw_allocation *a, uint32_t output[8])
{
    const uint64_t limit = OSVGPU_GPFIFO_GPU_VA_LIMIT;

    if (!a || !output || a->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        a->flags != OSVGPU_UMD_RESOURCE_RGBA8_4X ||
        !a->gpu_va || (a->gpu_va & (OSVGPU_PAGE_BYTES - 1u)) ||
        a->gpu_va >= limit || a->bytes > limit - a->gpu_va ||
        a->bytes > OSVGPU_RESOURCE_MAX_BYTES ||
        !osvgpu_rgba8_4x_backing_matches(a->width, a->height, a->pitch,
                                       (uint32_t)a->bytes))
        return -1;

    const uint32_t words[8] = {
        osvgpu_color_texture_word(a->format),
        (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (3u << 21), /* BLOCKLINEAR */
        7u << 16, /* One GOB, level zero, NIL LOD quality fields. */
        (a->width - 1) | (1u << 23) | (7u << 29), /* TWO_D, sampler border. */
        (a->height - 1) | (1u << 31), /* One slice, normalized coordinates. */
        (2u << 23) | (1u << 25), /* NIL fine and coarse spread functions. */
        2u << 8, /* MODE_2X2, view min/max mip zero. */
    };
    memcpy(output, words, sizeof(words));
    return 0;
}

/* Dedicated ONE_D TIC. Do not substitute the pitch or buffer header. */
static inline int osvgpu_rgba32_1d_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t output[8])
{
    const uint64_t limit = UINT64_C(1) << 48;
    if (!a || !output || !a->gpu_va || (a->gpu_va & 511u) ||
        a->gpu_va >= limit || a->bytes > limit - a->gpu_va ||
        a->format != OSVGPU_DXGI_FORMAT_RGBA32_FLOAT ||
        a->flags != OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D ||
        !osvgpu_rgba32_1d_layout_matches(a->width, a->height, a->pitch, a->bytes))
        return -1;
    const uint32_t words[8] = {
        osvgpu_color_texture_word(a->format), (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (3u << 21), /* BLOCKLINEAR */
        7u << 16, /* One GOB, high LOD quality, level zero. */
        (a->width - 1) | (7u << 29), /* ONE_D, sampler border. */
        1u << 31, /* Height/depth one, normalized coordinates. */
        (2u << 23) | (1u << 25), 0,
    };
    memcpy(output, words, sizeof(words));
    return 0;
}

/* Mip views retain the original level-zero address/dimensions. Hardware view
 * limits select the exposed levels, so a narrowed view cannot escape the
 * validated chain. Every address derives from kernel-owned allocation data. */
static inline int osvgpu_mip_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t first, uint32_t count, uint32_t output[8])
{
    struct osvgpu_mip_layout layout;
    uint32_t words[8] = {0};
    if (!a || !output || !count || !a->gpu_va || (a->gpu_va & 511) ||
        a->gpu_va >= (UINT64_C(1)<<49) || a->bytes > UINT32_MAX ||
        a->bytes > (UINT64_C(1)<<49)-a->gpu_va ||
        osvgpu_mip_layout_from_resource(a->format,a->width,a->height,a->pitch,
            (uint32_t)a->bytes,a->flags,&layout) ||
        first >= layout.count || count > layout.count-first) return -1;
    words[0]=osvgpu_color_texture_word(a->format);
    words[1]=(uint32_t)a->gpu_va;
    words[2]=(uint32_t)(a->gpu_va>>32)|(3u<<21); /* BLOCKLINEAR */
    words[3]=(layout.count-1)<<28; /* One GOB in every block dimension. */
    words[4]=(a->width-1)|(1u<<23)|(7u<<29); /* TWO_D, sampler border */
    words[5]=(a->height-1)|(1u<<31);
    words[7]=first|((first+count-1)<<4);
    memcpy(output,words,sizeof(words)); return 0;
}
/* Versioned tiled spatial views keep the level-zero dimensions and address. */
static inline int osvgpu_spatial_mip_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t first, uint32_t count, uint32_t output[8])
{
    struct osvgpu_mip_layout layout;
    const uint64_t limit = UINT64_C(1) << 48;
    if (!a || !output || !a->gpu_va || (a->gpu_va & 511u) || a->gpu_va >= limit ||
        a->bytes > limit - a->gpu_va || a->bytes > UINT32_MAX ||
        a->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM)
        return -1;
    const uint32_t depth = (a->flags & OSVGPU_DRAW_VOLUME_DEPTH_MASK) >>
        OSVGPU_DRAW_VOLUME_DEPTH_SHIFT;
    const osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = depth ? OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION :
            OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION,
        .size = sizeof(osvgpu_umd_resource_desc),
        .width = a->width, .height = a->height, .pitch = a->pitch,
        .format = a->format, .flags = a->flags & ~OSVGPU_DRAW_VOLUME_DEPTH_MASK, .allocation_bytes = (uint32_t)a->bytes,
        .shared_format = depth,
        /* A view names no memory of its own; the ICD's C++ build wants every member. */
        .user_address = 0, .gpu_virtual_address = 0,
    };
    if (depth ?
        osvgpu_volume_layout_from_resource(&desc, &layout) :
        osvgpu_rgba8_cube_mip_layout_from_resource(&desc, &layout))
        return -1;
    if (!count || first >= layout.count || count > layout.count - first)
        return -1;
    const uint32_t words[8] = {
        osvgpu_color_texture_word(a->format),
        (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (3u << 21),
        (7u << 16) | ((layout.count - 1u) << 28),
        (a->width - 1u) | ((depth ? 2u : 3u) << 23) | (7u << 29),
        (a->height - 1u) | ((depth ? depth - 1u : 0u) << 16) |
            (1u << 31),
        (2u << 23) | (1u << 25),
        first | ((first + count - 1u) << 4),
    };
    memcpy(output, words, sizeof(words));
    return 0;
}

/* Build a pitch-linear color header from kernel-owned metadata.
 * This helper does not allocate, bind pools or submit GPU work. */
static inline int osvgpu_texture_header(const struct osvgpu_draw_allocation *a,
                                      uint32_t output[8])
{
    uint32_t words[8]={0};
    if(a && (a->flags & OSVGPU_UMD_RESOURCE_TILED_MIPS))
        return osvgpu_mip_texture_header(a,0,
            (a->flags & OSVGPU_UMD_RESOURCE_MIP_MASK)>>OSVGPU_UMD_RESOURCE_MIP_SHIFT,output);
    const int fp32 = a && a->format == OSVGPU_DXGI_FORMAT_RGBA32_FLOAT;
    if (fp32) {
        uint32_t pitch, bytes;
        if (osvgpu_rgba32_float_pitch_layout(a->width, a->height, &pitch, &bytes) ||
            a->pitch != pitch || a->bytes != bytes)
            return -1;
    }
    const uint32_t texel_bytes = fp32 ? OSVGPU_RGBA32_FLOAT_TEXEL_BYTES :
#if OSVGPU_INTERNAL_PLANE_VIEWS
        a && (a->format == 49 || a->format == 56 || a->format == 35) ?
            osvgpu_plane_bpp(a->format) :
#endif
        a ? osvgpu_color_texel_bytes(a->format) : 0;
    if(!texel_bytes || !output || !a->gpu_va || (a->gpu_va&31) ||
       a->gpu_va>=(UINT64_C(1)<<49) || !a->width || !a->height ||
       a->width>OSVGPU_UMD_MAX_TEXTURE_DIMENSION || a->height>OSVGPU_UMD_MAX_TEXTURE_DIMENSION || a->pitch<a->width*texel_bytes ||
       (a->pitch&31) || a->pitch>=(1u<<22) ||
       a->bytes<(uint64_t)a->pitch*a->height ||
       a->flags!=0)return -1;
    if(a->bytes>(UINT64_C(1)<<49)-a->gpu_va)return -1;
    words[0]=osvgpu_color_texture_word(a->format);
    words[1]=(uint32_t)a->gpu_va;
    words[2]=(uint32_t)(a->gpu_va>>32)|(2u<<21);
    words[3]=(a->pitch>>5)&0xffffu;
    /* No texel border is stored in the allocation. Select sampler-provided
     * border color, as opposed to the zero encoding BORDER_SIZE_ONE. */
    words[4]=(a->width-1)|(((a->pitch>>21)&1u)<<17)|(7u<<23)|(7u<<29);
    if (a->format == OSVGPU_DXGI_FORMAT_BGRX8_SRGB)
        words[4] |= 1u << 22; /* SRGB_CONVERSION, independent of alpha swizzle. */
    words[5]=(a->height-1)|(1u<<31); /* normalized coordinates */
    memcpy(output,words,sizeof(words));return 0;
}

/* NIL uses logical texel dimensions and a byte stride between block rows.
 * The typed pitch descriptor covers exactly level zero of a single-level
 * allocation. Linear storage mip offsets are for CPU transfers. */
static inline int osvgpu_bc_pitch_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t format, uint32_t first, uint32_t count, uint32_t output[8])
{
    const int bc1 = format == OSVGPU_DXGI_FORMAT_BC1_UNORM ||
        format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB;
    const int srgb = format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB ||
        format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB;
    const uint32_t storage = bc1 ? OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB :
        OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    /* NIL constrains pre-Hopper addresses to 48 bits. Keep the existing
     * C997 pitch address range for the legacy BC3 caller. */
    const uint64_t limit = UINT64_C(1) << (bc1 || srgb ? 48 : 49);
    struct osvgpu_mip_layout layout;
    if ((!bc1 && !srgb && format != OSVGPU_DXGI_FORMAT_BC3_UNORM) || first || count != 1 ||
        !a || !output || !a->gpu_va || (a->gpu_va & 31) || a->gpu_va >= limit ||
        a->bytes > limit - a->gpu_va || a->bytes > UINT32_MAX || a->format != format ||
        a->flags != (storage | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) ||
        osvgpu_bc_layout_make_storage(format, a->width, a->height, 1, storage, &layout) ||
        a->pitch != layout.levels[0].row_bytes ||
        a->bytes != osvgpu_bc3_allocation_bytes(&layout))
        return -1;

    const uint32_t words[8] = {
        osvgpu_color_texture_word(a->format),
        (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (2u << 21), /* SELECT_PITCH */
        (a->pitch >> 5) | (7u << 16), /* NIL's aniso2, aniso and iso quality */
        /* Bit 150 converts stored RGB to linear. W selects stored alpha. */
        (a->width - 1) | ((uint32_t)srgb << 22) | (7u << 23) | (7u << 29),
        (a->height - 1) | (1u << 31), /* normalized; depth one */
        (2u << 23) | (1u << 25), /* NIL's fine and coarse spread */
        0, /* resource level and view range [0,0], 1x1 samples */
    };
    memcpy(output, words, sizeof(words));
    return 0;
}
static inline int osvgpu_bc3_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t output[8])
{
    return osvgpu_bc_pitch_texture_header(a, OSVGPU_DXGI_FORMAT_BC3_UNORM, 0, 1, output);
}

static inline int osvgpu_bc1_srgb_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t first, uint32_t count, uint32_t output[8])
{
    return osvgpu_bc_pitch_texture_header(a, OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB,
        first, count, output);
}

/* C997 descriptor for private block-linear BC1/BC3. Follow NIL's pre-Hopper
 * path and retain the level-zero address, extent and tile height. */
static inline int osvgpu_bc_mip_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t format, uint32_t first, uint32_t count, uint32_t output[8])
{
    const int srgb = format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB ||
        format == OSVGPU_DXGI_FORMAT_BC2_UNORM_SRGB ||
        format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB || format == OSVGPU_DXGI_FORMAT_BC7_UNORM_SRGB;
    if (!a) return -1;
    const uint32_t storage = a->flags & ~OSVGPU_UMD_RESOURCE_MIP_MASK;
    if (!(storage & OSVGPU_UMD_RESOURCE_TILED_BC_MASK)) return -1;
    const uint64_t limit = UINT64_C(1) << 48; /* NIL's pre-Hopper address range. */
    struct osvgpu_mip_layout layout;
    if (!output || !a->gpu_va || a->gpu_va >= limit ||
        a->bytes > limit - a->gpu_va || a->bytes > UINT32_MAX ||
        a->format != format ||
        osvgpu_bc_layout_make_storage(format, a->width, a->height,
            osvgpu_umd_mip_count(a->flags), storage, &layout) ||
        a->pitch != layout.levels[0].row_bytes || a->bytes != osvgpu_bc3_allocation_bytes(&layout) ||
        (a->gpu_va & (osvgpu_bc3_alignment(&layout) - 1u)) ||
        !count || first >= layout.count || count > layout.count - first)
        return -1;

    const uint32_t last = first + count - 1;
    const uint32_t max_mip = last ? layout.count - 1 : 0;
    const uint32_t words[8] = {
        osvgpu_color_texture_word(a->format),
        (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (3u << 21), /* SELECT_BLOCKLINEAR */
        ((uint32_t)layout.gob_height_log2[0] << 3) | (7u << 16) | (max_mip << 28),
        (a->width - 1) | ((uint32_t)srgb << 22) | (1u << 23) | (7u << 29), /* TWO_D, sampler border */
        (a->height - 1) | (1u << 31), /* Normalized coordinates, depth one */
        (2u << 23) | (1u << 25), /* NIL fine and coarse spread */
        first | (last << 4), /* Absolute view range, 1x1 samples */
    };
    memcpy(output, words, sizeof(words));
    return 0;
}
static inline int osvgpu_bc3_mip_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t first, uint32_t count, uint32_t output[8])
{
    return osvgpu_bc_mip_texture_header(a, OSVGPU_DXGI_FORMAT_BC3_UNORM, first, count, output);
}
/* clc997tex.h data types. */
enum { OSVGPU_TEXEL_SNORM = 1, OSVGPU_TEXEL_UNORM = 2, OSVGPU_TEXEL_SINT = 3,
    OSVGPU_TEXEL_UINT = 4, OSVGPU_TEXEL_SFLOAT = 7 };
/* The typed buffer formats (Direct3D buffer views and Vulkan uniform texel
 * buffers), by their DXGI numbers: clc997tex.h
 * component sizes, the data type of every component, bytes per texel and the
 * component count. Absent components read (0, 0, 0, 1) with one of the
 * format's kind. As in Mesa's nil_formats.csv. */
static const struct osvgpu_texel_format {
    uint8_t format, sizes, type, bytes, channels;
} osvgpu_texel_formats[] = {
    /* R8 */
    {61, 0x1d, OSVGPU_TEXEL_UNORM, 1, 1}, {63, 0x1d, OSVGPU_TEXEL_SNORM, 1, 1},
    {62, 0x1d, OSVGPU_TEXEL_UINT, 1, 1}, {64, 0x1d, OSVGPU_TEXEL_SINT, 1, 1},
    /* G8R8 */
    {49, 0x18, OSVGPU_TEXEL_UNORM, 2, 2}, {51, 0x18, OSVGPU_TEXEL_SNORM, 2, 2},
    {50, 0x18, OSVGPU_TEXEL_UINT, 2, 2}, {52, 0x18, OSVGPU_TEXEL_SINT, 2, 2},
    /* A8B8G8R8; 87 is B8G8R8A8 */
    {28, 0x08, OSVGPU_TEXEL_UNORM, 4, 4}, {31, 0x08, OSVGPU_TEXEL_SNORM, 4, 4},
    {30, 0x08, OSVGPU_TEXEL_UINT, 4, 4}, {32, 0x08, OSVGPU_TEXEL_SINT, 4, 4}, {87, 0x08, OSVGPU_TEXEL_UNORM, 4, 4},
    /* A2B10G10R10 and BF10GF11RF11 */
    {24, 0x09, OSVGPU_TEXEL_UNORM, 4, 4}, {25, 0x09, OSVGPU_TEXEL_UINT, 4, 4}, {26, 0x21, OSVGPU_TEXEL_SFLOAT, 4, 3},
    /* R16, R16_G16, R16_G16_B16_A16 */
    {57, 0x1b, OSVGPU_TEXEL_UINT, 2, 1}, {59, 0x1b, OSVGPU_TEXEL_SINT, 2, 1}, {54, 0x1b, OSVGPU_TEXEL_SFLOAT, 2, 1},
    {36, 0x0c, OSVGPU_TEXEL_UINT, 4, 2}, {38, 0x0c, OSVGPU_TEXEL_SINT, 4, 2}, {34, 0x0c, OSVGPU_TEXEL_SFLOAT, 4, 2},
    {12, 0x03, OSVGPU_TEXEL_UINT, 8, 4}, {14, 0x03, OSVGPU_TEXEL_SINT, 8, 4}, {10, 0x03, OSVGPU_TEXEL_SFLOAT, 8, 4},
    /* R32, R32_G32, R32_G32_B32_A32 */
    {42, 0x0f, OSVGPU_TEXEL_UINT, 4, 1}, {43, 0x0f, OSVGPU_TEXEL_SINT, 4, 1}, {41, 0x0f, OSVGPU_TEXEL_SFLOAT, 4, 1},
    {17, 0x04, OSVGPU_TEXEL_UINT, 8, 2}, {18, 0x04, OSVGPU_TEXEL_SINT, 8, 2}, {16, 0x04, OSVGPU_TEXEL_SFLOAT, 8, 2},
    {3, 0x01, OSVGPU_TEXEL_UINT, 16, 4}, {4, 0x01, OSVGPU_TEXEL_SINT, 16, 4}, {2, 0x01, OSVGPU_TEXEL_SFLOAT, 16, 4},
};

/* The first header word and the element size of a typed buffer format. */
static inline int osvgpu_texel_buffer_word(uint32_t format, uint32_t *element, uint32_t *word0)
{
    for (unsigned i = 0; i < sizeof(osvgpu_texel_formats) /
             sizeof(osvgpu_texel_formats[0]); ++i) {
        const struct osvgpu_texel_format *f = &osvgpu_texel_formats[i];
        if (f->format != format)
            continue;
        const uint32_t type = f->type;
        /* Component sources: ZERO 0, R 2, G 3, B 4, A 5, ONE_INT 6,
         * ONE_FLOAT 7. */
        const int bgra = format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        const uint32_t one = type == OSVGPU_TEXEL_SINT || type == OSVGPU_TEXEL_UINT ? 6u : 7u;
        const uint32_t x = bgra ? 4u : 2u, y = f->channels > 1 ? 3u : 0u;
        const uint32_t z = bgra ? 2u : f->channels > 2 ? 4u : 0u;
        const uint32_t w = f->channels > 3 ? 5u : one;
        *element = f->bytes;
        *word0 = f->sizes | (type << 7) | (type << 10) | (type << 13) |
            (type << 16) | (x << 19) | (y << 22) | (z << 25) | (w << 28);
        return 1;
    }
    return 0;
}

static inline uint32_t osvgpu_buffer_format_bytes(uint32_t format)
{
    uint32_t element = 0, word0 = 0;
    return osvgpu_texel_buffer_word(format, &element, &word0) ? element : 0u;
}
/* Typed buffer descriptor preparation. The view range is checked against the
 * logical buffer width as well as its allocation, excluding page padding. */
static inline int osvgpu_buffer_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t format,uint32_t first,uint32_t count,uint32_t output[8])
{
    uint32_t words[8]={0},element_bytes=0,word0=0;
    if(!osvgpu_texel_buffer_word(format,&element_bytes,&word0))return -1;
    if(!a || !output || a->flags!=OSVGPU_UMD_RESOURCE_BUFFER ||
       !count || !a->gpu_va || (a->gpu_va&15) ||
       a->gpu_va>=(UINT64_C(1)<<49) || !a->width || a->width>a->bytes)
        return -1;
    uint64_t offset=(uint64_t)first*element_bytes,bytes=(uint64_t)count*element_bytes;
    if(offset>a->width || bytes>a->width-offset ||
       a->bytes>(UINT64_C(1)<<49)-a->gpu_va)return -1;
    uint64_t address=a->gpu_va+offset;
    /* clc997tex.h ONE_D_BUFFER. */
    words[0]=word0;
    words[1]=(uint32_t)address;words[2]=(uint32_t)(address>>32);
    words[3]=(count-1)>>16;
    words[4]=((count-1)&0xffffu)|(6u<<23);
    memcpy(output,words,sizeof(words));return 0;
}
/* Portable packet representation, not raw hardware words. Address enums match
 * D3D wrap=1, mirror=2, clamp=3. LOD uses8 fractional bits; bias is signed. */
/* Keep the wire size unchanged. Older validators reject the new mode. */
#define OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 3u
/* Extended packet values 4–11 encode C997 ratio selectors 0–7. */
#define OSVGPU_SAMPLER_ANISO_BASE 4u
#define OSVGPU_SAMPLER_ANISO_LAST (OSVGPU_SAMPLER_ANISO_BASE + 7u)
/* Exact non-comparison stock shadow sampler. This mode implies transparent
 * black, compare NEVER, and no compare enable. Legacy validators reject it. */
#define OSVGPU_SAMPLER_SCENE_SHADOW (OSVGPU_SAMPLER_ANISO_LAST + 1u)
#define OSVGPU_SAMPLER_RG32_HORIZONTAL_BLUR (OSVGPU_SAMPLER_ANISO_LAST + 2u)
#define OSVGPU_RG32_HORIZONTAL_BLUR_SLOT 5u
#define OSVGPU_RG32_HORIZONTAL_BLUR_MASK (1u << OSVGPU_RG32_HORIZONTAL_BLUR_SLOT)

/* The views an anisotropic sampler may read here, one at a time: the native
 * view of RGBA8 or BGRA8 storage, or of one-byte A8 or R8 (card #302). */
static inline int osvgpu_aniso_unorm8_view(uint32_t resource_format, uint32_t view_format)
{
    return !view_format && (resource_format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
                            resource_format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
                            resource_format == OSVGPU_ESCAPE_FORMAT_R8_UNORM ||
                            resource_format == OSVGPU_ESCAPE_FORMAT_A8_UNORM);
}
struct osvgpu_texture_sampler {
    uint32_t min_linear, mag_linear, address_u, address_v, address_w;
    uint32_t mip_filter, min_lod, max_lod; /* none 0, point 1, linear 2, anisotropic modes above */
    int32_t lod_bias;
};
/* Sampler packet address modes are D3D's: wrap 1, mirror 2, clamp 3, border 4,
 * mirror once 5. A sampler has no colour of its own: BORDER with transparent
 * black (4), opaque black or opaque white has a mode for it, and BORDER with
 * any other colour names one of the draw's border colours, mode
 * OSVGPU_ADDRESS_BORDER_CUSTOM plus its index (card #103). */
#define OSVGPU_ADDRESS_BORDER 4u
#define OSVGPU_ADDRESS_BORDER_OPAQUE_BLACK 6u
#define OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE 7u
#define OSVGPU_ADDRESS_BORDER_CUSTOM 8u
#define OSVGPU_BORDER_COLORS 4u
struct osvgpu_border_color {
    uint32_t rgba[4]; /* IEEE binary32, as the sampler state has them */
    /* Red, green and blue as 8-bit sRGB, in bits 0-7, 8-15 and 16-23. An sRGB
     * texture reads these in place of the floats. */
    uint32_t srgb;
};
static inline int osvgpu_address_is_custom_border(uint32_t mode)
{
    return mode >= OSVGPU_ADDRESS_BORDER_CUSTOM &&
        mode - OSVGPU_ADDRESS_BORDER_CUSTOM < OSVGPU_BORDER_COLORS;
}
static inline int osvgpu_address_is_border(uint32_t mode)
{
    return mode == OSVGPU_ADDRESS_BORDER ||
        mode == OSVGPU_ADDRESS_BORDER_OPAQUE_BLACK ||
        mode == OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE ||
        osvgpu_address_is_custom_border(mode);
}
/* The hardware's address selector for a packet address mode: one less, except
 * for mirror once and the border colours. Selector 3 reads the border colour;
 * 4 is OpenGL's clamp; 5 mirrors once, then clamps to the edge. */
static inline uint32_t osvgpu_address_selector(uint32_t mode)
{
    return osvgpu_address_is_border(mode) ? 3u : mode == 5u ? 5u : mode - 1u;
}
/* `borders` is the draw's table of OSVGPU_BORDER_COLORS colours, or NULL for a
 * sampler that may not name one. */
static inline int osvgpu_sampler_header_borders(
    const struct osvgpu_texture_sampler *s,
    const struct osvgpu_border_color *borders, uint32_t output[8])
{
    uint32_t words[8]={0};
    if (s && output && s->mip_filter == OSVGPU_SAMPLER_SCENE_SHADOW) {
        if (s->min_linear != 1 || s->mag_linear != 1 || s->address_u != 3 ||
            s->address_v != 3 || s->address_w != 4 ||
            s->min_lod || s->max_lod || s->lod_bias)
            return -1;
        /* C997 edge/edge/border, sRGB conversion, ratio 16:1, depth compare
         * disabled (function NEVER). Linear mag/mip and anisotropic min. */
        words[0] = 2u | (2u << 3) | (3u << 6) | (1u << 13) | (7u << 20);
        words[1] = 2u | (3u << 4) | (3u << 6);
        memcpy(output, words, sizeof(words));
        return 0;
    }
    if (s && output && s->mip_filter == OSVGPU_SAMPLER_RG32_HORIZONTAL_BLUR) {
        if (s->min_linear || s->mag_linear || s->address_u != 3 ||
            s->address_v != 3 || s->address_w != 4 ||
            s->min_lod || s->max_lod || s->lod_bias)
            return -1;
        /* Point min/mag/mip, edge/edge/zero border, LOD fixed at zero. */
        words[0] = 2u | (2u << 3) | (3u << 6) | (1u << 13);
        words[1] = 1u | (1u << 4) | (2u << 6);
        memcpy(output, words, sizeof(words));
        return 0;
    }
    const uint32_t last_mode = borders ?
        OSVGPU_ADDRESS_BORDER_CUSTOM + OSVGPU_BORDER_COLORS - 1u :
        OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE;
    if(!s || !output || s->min_linear>1 || s->mag_linear>1 ||
       s->address_u<1 || s->address_u>last_mode ||
       s->address_v<1 || s->address_v>last_mode ||
       s->address_w<1 || s->address_w>last_mode ||
       s->mip_filter>OSVGPU_SAMPLER_ANISO_LAST ||
       (s->mip_filter>=OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 &&
        (!s->min_linear || !s->mag_linear)) ||
       s->min_lod>4095 || s->max_lod>4095 || s->min_lod>s->max_lod ||
       s->lod_bias < -4096 || s->lod_bias > 4095)return -1;
    const int extended = s->mip_filter >= OSVGPU_SAMPLER_ANISO_BASE;
    if (extended && (s->min_lod || s->max_lod != 4095 || s->lod_bias))
        return -1;
    const int aniso = s->mip_filter >= OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16;
    const uint32_t ratio = extended ? s->mip_filter - OSVGPU_SAMPLER_ANISO_BASE :
        aniso ? 7u : 0u;
    /* Enable conversion when the bound image descriptor requests it. */
    words[0]=osvgpu_address_selector(s->address_u)|
        (osvgpu_address_selector(s->address_v)<<3)|
        (osvgpu_address_selector(s->address_w)<<6)|(1u<<13);
    /* C997 uses separate selectors for the ratio and minification mode. */
    words[0] |= ratio << 20;
    words[1]=(s->mag_linear?2u:1u)|((ratio?3u:s->min_linear?2u:1u)<<4)|
        ((aniso ? 3u : s->mip_filter+1u)<<6)|(((uint32_t)s->lod_bias&0x1fffu)<<12);
    words[2]=s->min_lod|(s->max_lod<<12);
    /* One sampler has one border colour: its border axes must agree. Words 4-7
     * are the colour as floats. An sRGB texture reads the 8-bit sRGB copy in
     * word 2 bits 24-31 and word 3 bits 12-27 instead. Both stay zero for
     * transparent black. */
    const uint32_t address[3]={s->address_u,s->address_v,s->address_w};
    uint32_t border=0;
    for(unsigned i=0;i<3;++i){
        if(!osvgpu_address_is_border(address[i]))continue;
        if(border && border!=address[i])return -1;
        border=address[i];
    }
    if(border==OSVGPU_ADDRESS_BORDER_OPAQUE_BLACK || border==OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE){
        const uint32_t one=UINT32_C(0x3f800000);
        words[4]=words[5]=words[6]=border==OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE?one:0;
        words[7]=one;
        if(border==OSVGPU_ADDRESS_BORDER_OPAQUE_WHITE){
            words[2]|=UINT32_C(0xff)<<24;
            words[3]|=(UINT32_C(0xff)<<12)|(UINT32_C(0xff)<<20);
        }
    }
    if(osvgpu_address_is_custom_border(border)){
        const struct osvgpu_border_color *color=
            &borders[border-OSVGPU_ADDRESS_BORDER_CUSTOM];
        if(color->srgb>>24)return -1;
        memcpy(&words[4],color->rgba,sizeof(color->rgba));
        words[2]|=(color->srgb&0xffu)<<24;
        words[3]|=(((color->srgb>>8)&0xffu)<<12)|(((color->srgb>>16)&0xffu)<<20);
    }
    memcpy(output,words,sizeof(words));return 0;
}
static inline int osvgpu_sampler_header(const struct osvgpu_texture_sampler *s,
                                      uint32_t output[8])
{
    return osvgpu_sampler_header_borders(s, 0, output);
}
#define OSVGPU_TEXTURE_STAGES 2u
#define OSVGPU_TEXTURE_SLOTS 128u
#define OSVGPU_SAMPLER_SLOTS 16u
/* Optional draw extension. No caller-supplied GPU addresses or descriptor bits. */
struct osvgpu_buffer_view { uint32_t format, first, count; };
/* Negotiated by ARRAY_SAMPLE. Legacy kernels reject this format tag.
 * For the tag, first/count pack mip in bits 0..15 and layer in bits 16..31. */
#define OSVGPU_TEXTURE_ARRAY_VIEW UINT32_C(0x80000000)
#define OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW UINT32_C(0x80000001)
#define OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW UINT32_C(0x80000002)
/* One level of a linear BGRA8 mip chain (OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW):
 * first is the level, 1 or more, and count is 1. The packet names no address,
 * offset or size: the level's place follows from the allocation's own width and
 * height (osvgpu_linear_level_make). Pixel stage only. */
#define OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW UINT32_C(0x80000003)
/* The whole FP16 cube of a six-face allocation: `first` and `count` are its mip
 * range. A header is made only with OSVGPU_INTERNAL_FP16_CUBE_STORAGE=1, and
 * only the pixel stage may bind it (card #335). */
#define OSVGPU_TEXTURE_RGBA8_CUBE_VIEW UINT32_C(0x80000006)
#define OSVGPU_TEXTURE_FP16_CUBE_VIEW UINT32_C(0x80000004)
/* The single level of a tiled RGBA32_FLOAT Texture1D, for a pixel SRV. */
#define OSVGPU_TEXTURE_RGBA32_1D_VIEW UINT32_C(0x80000005)
static inline struct osvgpu_buffer_view osvgpu_array_view(
    uint32_t first_layer, uint32_t layers, uint32_t first_mip, uint32_t mips)
{
    return (struct osvgpu_buffer_view){OSVGPU_TEXTURE_ARRAY_VIEW,
        (first_layer << 16) | first_mip, (layers << 16) | mips};
}

static inline int osvgpu_array_texture_header(const struct osvgpu_draw_allocation *a,
    const struct osvgpu_buffer_view *v, uint32_t output[8])
{
    const uint32_t layers = osvgpu_umd_layer_count(a->flags);
    const uint32_t mips = osvgpu_umd_mip_count(a->flags);
    const uint32_t first_layer = v->first >> 16, layer_count = v->count >> 16;
    const uint32_t first_mip = v->first & 0xffffu, mip_count = v->count & 0xffffu;
    struct osvgpu_mip_layout layout;
    struct osvgpu_array_span first, last;
    uint32_t bytes, words[8] = {0};
    const uint64_t limit = UINT64_C(1) << 48;

    const int srgb = a->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    if (a->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ||
        (srgb && !OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD) ||
        !output || !a->gpu_va || (a->gpu_va & 511) || a->gpu_va >= limit ||
        a->bytes > limit - a->gpu_va ||
        a->flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (layers << OSVGPU_UMD_RESOURCE_LAYER_SHIFT) | (mips << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) ||
        osvgpu_color_array_layout_make(a->format, a->width, a->height,
            mips, layers, &layout, &bytes) ||
        a->bytes != bytes || a->pitch != layout.levels[0].row_bytes ||
        !layer_count || first_layer >= layers || layer_count > layers - first_layer ||
        !mip_count || first_mip >= mips || mip_count > mips - first_mip)
        return -1;

    const uint32_t last_mip = first_mip + mip_count - 1;
    const uint32_t last_layer = first_layer + layer_count - 1;
    if (osvgpu_array_span_make(&layout, layers, bytes, first_layer * mips + first_mip, &first) ||
        osvgpu_array_span_make(&layout, layers, bytes, last_layer * mips + last_mip, &last))
        return -1;

    /* C997 and pinned NIL use level-zero geometry for layer stride, with
     * absolute mip limits and a base rebased to the first visible layer. */
    const uint64_t base = a->gpu_va + first.layer_base;
    words[0] = osvgpu_color_texture_word(a->format);
    words[1] = (uint32_t)base;
    words[2] = (uint32_t)(base >> 32) | (3u << 21);
    words[3] = (layer_count == 1 && !last_mip ? 0 : mips - 1) << 28;
    words[4] = (a->width - 1) | ((uint32_t)srgb << 22) | (5u << 23) | (7u << 29);
    words[5] = (a->height - 1) | ((layer_count - 1) << 16) | (1u << 31);
    words[7] = first_mip | (last_mip << 4);
    memcpy(output, words, sizeof(words));
    return 0;
}

/* Encode one complete FP16 cube. C997 uses the level-zero address and
 * dimensions to resolve faces, even for a view of a narrowed mip range. */
static inline int osvgpu_fp16_cube_texture_header(const struct osvgpu_draw_allocation *a,
    uint32_t first_mip, uint32_t mip_count, uint32_t output[8])
{
    const uint64_t limit = UINT64_C(1) << 48;
    struct osvgpu_mip_layout layout;
    uint32_t bytes;

    if (!a || !output || a->width != a->height ||
        (a->format != OSVGPU_DXGI_FORMAT_RGBA16_FLOAT &&
         a->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM) ||
        !a->gpu_va || (a->gpu_va & 511u) || a->gpu_va >= limit ||
        a->bytes > limit - a->gpu_va)
        return -1;

    const uint32_t mips = osvgpu_umd_mip_count(a->flags);
    if (a->flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT) | (mips << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) ||
        osvgpu_color_array_layout_make(a->format, a->width, a->height, mips, 6, &layout, &bytes) ||
        a->bytes != bytes || a->pitch != layout.levels[0].row_bytes ||
        !mip_count || first_mip >= mips || mip_count > mips - first_mip)
        return -1;

    const uint32_t words[8] = {
        osvgpu_color_texture_word(a->format),
        (uint32_t)a->gpu_va,
        (uint32_t)(a->gpu_va >> 32) | (3u << 21),
        (7u << 16) | ((mips - 1) << 28),
        (a->width - 1) | (3u << 23) | (7u << 29), /* CUBEMAP, sampler border. */
        (a->height - 1) | (1u << 31), /* Depth is one cube. */
        (2u << 23) | (1u << 25),
        first_mip | ((first_mip + mip_count - 1) << 4),
    };
    memcpy(output, words, sizeof(words));
    return 0;
}

static inline int osvgpu_array_sampler_supported(const struct osvgpu_texture_sampler *s)
{
    /* The view bounds select the mip range. Limit arrays to unbiased
     * samplers without an additional sampler LOD clamp. */
    return s->mip_filter && s->mip_filter <= 2 && s->min_lod == 0 && s->max_lod == 4095 && s->lod_bias == 0;
}
struct osvgpu_draw_textures {
    uint32_t srv_mask[2][4], sampler_mask[2];
    uint32_t allocations[2][128];
    /* Texture2D uses zero for native storage, the family sRGB format, or
     * explicit BC3_UNORM. Buffers use a typed format. */
    struct osvgpu_buffer_view views[2][128];
    struct osvgpu_texture_sampler samplers[2][16];
    /* The colours bound samplers name. An entry none names is all zero. */
    struct osvgpu_border_color borders[OSVGPU_BORDER_COLORS];
};
/* Whether a bound pixel slot reads allocation `index` through the FP16 cube
 * view. An unbound slot's index and view are the caller's own values and count
 * for nothing. */
static inline int osvgpu_fp16_cube_binding(const struct osvgpu_draw_textures *t,
    uint32_t index)
{
    for (unsigned slot = 0; slot < 128; ++slot)
        if ((t->srv_mask[1][slot / 32] & (1u << (slot % 32))) &&
            t->allocations[1][slot] == index &&
            t->views[1][slot].format == OSVGPU_TEXTURE_FP16_CUBE_VIEW)
            return 1;
    return 0;
}
/* Require the complete PS binding set. The UMD separately proves texture
 * instruction pairing in the compiler. KMD validates the packet shape. */
static inline int osvgpu_scene_sampler_bindings(const struct osvgpu_draw_textures *t)
{
    const struct osvgpu_buffer_view *material = &t->views[1][0], *shadow = &t->views[1][5];
    const struct osvgpu_texture_sampler *s = &t->samplers[1][0];
    return t->srv_mask[1][0] == 0x21u && !t->srv_mask[1][1] &&
        !t->srv_mask[1][2] && !t->srv_mask[1][3] && t->sampler_mask[1] == 0x21u &&
        (material->format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB ||
         material->format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB) &&
        material->first == 0 && material->count == 1 &&
        shadow->format == OSVGPU_TEXTURE_ARRAY_VIEW &&
        shadow->first == 0 && shadow->count == ((3u << 16) | 1u) &&
        s->min_linear == 1 && s->mag_linear == 1 &&
        s->address_u == 1 && s->address_v == 1 && s->address_w == 1 &&
        s->mip_filter == 2 && !s->min_lod && s->max_lod == 4095 && !s->lod_bias;
}

static inline int osvgpu_scene_bc3_resource(uint32_t format, uint32_t width,
    uint32_t height, uint32_t flags)
{
    return format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB &&
        width == 256 && height == 256 &&
        flags == (OSVGPU_UMD_RESOURCE_LINEAR_BC3 | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
}

static inline int osvgpu_scene_shadow_resource(uint32_t format, uint32_t width,
    uint32_t height, uint32_t flags)
{
    return format == OSVGPU_DXGI_FORMAT_RG32_FLOAT && width == 1024 && height == 1024 &&
        flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT));
}

static inline int osvgpu_rg32_horizontal_blur_target(uint32_t format,
    uint32_t width, uint32_t height, uint32_t flags)
{
    return format == OSVGPU_DXGI_FORMAT_RG32_FLOAT && width == 1024 && height == 1024 &&
        flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
}

static inline int osvgpu_rg32_horizontal_blur_bindings(const struct osvgpu_draw_textures *t)
{
    const unsigned slot = OSVGPU_RG32_HORIZONTAL_BLUR_SLOT;
    return !t->srv_mask[0][0] && !t->srv_mask[0][1] && !t->srv_mask[0][2] &&
        !t->srv_mask[0][3] && !t->sampler_mask[0] &&
        t->srv_mask[1][0] == OSVGPU_RG32_HORIZONTAL_BLUR_MASK &&
        !t->srv_mask[1][1] && !t->srv_mask[1][2] && !t->srv_mask[1][3] &&
        t->sampler_mask[1] == OSVGPU_RG32_HORIZONTAL_BLUR_MASK &&
        (t->views[1][slot].format == OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW ||
         t->views[1][slot].format == OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW) &&
        t->samplers[1][slot].mip_filter == OSVGPU_SAMPLER_RG32_HORIZONTAL_BLUR;
}

#define OSVGPU_WDDM_COMMAND_TEXTURED_DRAW 9u
/* Private Vulkan input draws reuse the textured packet and request the
 * Vulkan viewport sign. Only the samplerless single-source draw admits it. */
#define OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT 0x10000u
/* Opcodes4/5 and6/7 predate explicit blend state; use9/10 for these layouts. */
/* Distinct opcode keeps existing draw packets unambiguous. Base header.size
 * must cover this entire packet; kernel dispatch must validate it explicitly. */
struct osvgpu_wddm_textured_draw {
    struct osvgpu_wddm_draw draw;
    struct osvgpu_draw_textures textures;
};
/* Optional suffix of the D3D11 trial's direct textured packet. An empty
 * scissor disables the slot. The original packet keeps its wire size. */
#define OSVGPU_DRAW_VIEWPORTS 16u
struct osvgpu_draw_viewport {
    uint32_t scale[3], offset[3], depth_min, depth_max;
    int32_t scissor[4];
};
struct osvgpu_wddm_viewport_draw {
    struct osvgpu_wddm_textured_draw textured;
    struct osvgpu_draw_viewport viewports[OSVGPU_DRAW_VIEWPORTS];
};
struct osvgpu_wddm_geometry_viewport_draw {
    struct osvgpu_wddm_geometry_draw geometry;
    struct osvgpu_draw_viewport viewports[OSVGPU_DRAW_VIEWPORTS];
};

#if defined(__cplusplus)
static_assert(sizeof(osvgpu_wddm_textured_draw)==7208,"textured draw ABI");
#else
_Static_assert(sizeof(struct osvgpu_wddm_textured_draw)==7208,"textured draw ABI");
#endif
struct osvgpu_texture_pools;
#define OSVGPU_WDDM_COMMAND_INDEXED_DRAW 10u
/* first/count denote indices. Addresses are resolved solely by the kernel. */
struct osvgpu_wddm_indexed_draw {
    struct osvgpu_wddm_draw draw;
    struct osvgpu_draw_textures textures;
    uint32_t index_allocation, index_offset, index_format;
    int32_t base_vertex;
};
#if defined(__cplusplus)
static_assert(sizeof(osvgpu_wddm_indexed_draw)==7224,"indexed draw ABI");
#else
_Static_assert(sizeof(struct osvgpu_wddm_indexed_draw)==7224,"indexed draw ABI");
#endif
#define OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW 15u
/* A zero index format selects Draw and requires a zero index record. */
struct osvgpu_wddm_textured_mrt_draw {
    struct osvgpu_wddm_indexed_mrt_draw draw;
    struct osvgpu_draw_textures textures;
};
#if defined(__cplusplus)
static_assert(sizeof(osvgpu_wddm_textured_mrt_draw)==7592,"textured MRT draw ABI");
#else
_Static_assert(sizeof(struct osvgpu_wddm_textured_mrt_draw)==7592,"textured MRT draw ABI");
#endif
int osvgpu_textured_mrt_draw_validate(const struct osvgpu_wddm_textured_mrt_draw *,
    size_t,const struct osvgpu_draw_allocation *,size_t,uint32_t *);
int osvgpu_textured_mrt_draw_prepare(const struct osvgpu_wddm_textured_mrt_draw *,
    size_t,const struct osvgpu_draw_allocation *,size_t,uint64_t,
    struct osvgpu_texture_pools *,uint32_t *,size_t,size_t *,uint32_t *);
int osvgpu_indexed_draw_validate(const struct osvgpu_wddm_indexed_draw *,
    size_t,const struct osvgpu_draw_allocation *,size_t,uint32_t *);
int osvgpu_indexed_draw_prepare(const struct osvgpu_wddm_indexed_draw *,
    size_t,const struct osvgpu_draw_allocation *,size_t,uint64_t,
    struct osvgpu_texture_pools *,uint32_t *,size_t,size_t *,uint32_t *);
/* Where level `level` of a linear BGRA8 mip chain lies, as the D3D9 driver
 * lays one out: the levels follow each other from the allocation's start, each
 * half the one before in both directions down to 1, its rows rounded up to
 * OSVGPU_UMD_ROW_ALIGNMENT bytes. Fails for a level the chain cannot have. */
static inline int osvgpu_linear_level_make(uint32_t width, uint32_t height,
    uint32_t level, uint64_t *offset, uint32_t *level_width,
    uint32_t *level_height, uint32_t *pitch)
{
    uint64_t at = 0;
    if (!width || !height || width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION || !offset || !level_width ||
        !level_height || !pitch)
        return -1;
    for (uint32_t i = 0;; ++i) {
        const uint32_t row = (width * 4u + OSVGPU_UMD_ROW_ALIGNMENT - 1u) &
            ~(OSVGPU_UMD_ROW_ALIGNMENT - 1u);
        if (i == level) {
            *offset = at;
            *level_width = width;
            *level_height = height;
            *pitch = row;
            return 0;
        }
        if (width == 1 && height == 1)
            return -1;
        at += (uint64_t)row * height;
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
    }
}

/* The header of one smaller level, as a pitch-linear texture of its own. `a` is
 * the whole chain's allocation. How many levels the chain was made with is not
 * known here: a level the dimensions allow is admitted when it lies inside the
 * allocation, which is the caller's own memory either way. */
static inline int osvgpu_linear_level_texture_header(
    const struct osvgpu_draw_allocation *a, const struct osvgpu_buffer_view *v,
    uint32_t output[8])
{
    uint64_t offset;
    uint32_t width, height, pitch;
    struct osvgpu_draw_allocation level;
    if (!a || !v || v->format != OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW || !v->first ||
        v->count != 1 || a->flags || a->format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        /* Level 0 has to be the chain's: rows rounded up the same way. */
        osvgpu_linear_level_make(a->width, a->height, 0, &offset, &width, &height,
            &pitch) || a->pitch != pitch ||
        osvgpu_linear_level_make(a->width, a->height, v->first, &offset, &width,
            &height, &pitch) ||
        offset > a->bytes || (uint64_t)pitch * height > a->bytes - offset ||
        a->gpu_va > UINT64_MAX - offset)
        return -1;
    level = *a;
    level.gpu_va = a->gpu_va + offset;
    level.width = width;
    level.height = height;
    level.pitch = pitch;
    level.bytes = (uint64_t)pitch * height;
    return osvgpu_texture_header(&level, output);
}

static inline int osvgpu_resource_view_header(const struct osvgpu_draw_allocation *a,
    const struct osvgpu_buffer_view *v,uint32_t output[8])
{
    if (!a || !v) return -1;
#if OSVGPU_INTERNAL_PLANE_VIEWS
    if (osvgpu_planar(a->format)) {
        struct osvgpu_draw_allocation plane = *a;
        return !v->first && !v->count && osvgpu_draw_plane_view(&plane, v->format) ?
            osvgpu_texture_header(&plane, output) : -1;
    }
#endif
    if (v->format == OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW)
        return osvgpu_linear_level_texture_header(a, v, output);
    if (v->format == OSVGPU_TEXTURE_RGBA8_CUBE_VIEW)
        return a->format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ?
            osvgpu_fp16_cube_texture_header(a, v->first, v->count, output) : -1;
#if OSVGPU_INTERNAL_FP16_CUBE_STORAGE
    if (v->format == OSVGPU_TEXTURE_FP16_CUBE_VIEW && a->format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT)
        return osvgpu_fp16_cube_texture_header(a, v->first, v->count, output);
#endif
#if OSVGPU_INTERNAL_TILED_RGBA32_1D
    if (v->format == OSVGPU_TEXTURE_RGBA32_1D_VIEW)
        return !v->first && v->count == 1 ?
            osvgpu_rgba32_1d_texture_header(a, output) : -1;
#endif
    if (v->format == OSVGPU_TEXTURE_ARRAY_VIEW)
        return osvgpu_array_texture_header(a,v,output);
    if (v->format == OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW) {
        /* A size-one Texture2D backing still has an array SRV in the stock
         * pass. Encode ARRAY_2D with depth one and no rebase. */
        if (!osvgpu_rg32_horizontal_blur_target(a->format, a->width, a->height, a->flags) ||
            v->first || v->count != 0x10001u || !output || !a->gpu_va ||
            (a->gpu_va & 511u) || a->gpu_va >= (UINT64_C(1) << 48) ||
            a->bytes > (UINT64_C(1) << 48) - a->gpu_va ||
            a->pitch != 8192 || a->bytes != 8388608)
            return -1;
        const uint32_t words[8] = {
            osvgpu_color_texture_word(a->format), (uint32_t)a->gpu_va,
            (uint32_t)(a->gpu_va >> 32) | (3u << 21), 0,
            1023u | (5u << 23) | (7u << 29), 1023u | (1u << 31), 0, 0,
        };
        memcpy(output, words, sizeof(words));
        return 0;
    }
    if (v->format == OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW)
        return osvgpu_scene_shadow_resource(a->format, a->width, a->height, a->flags) &&
            !(v->first & 0xffffu) && v->count == 0x10001u ?
            osvgpu_array_texture_header(a, v, output) : -1;
    if (a->flags == OSVGPU_UMD_RESOURCE_BUFFER)
        return osvgpu_buffer_texture_header(a,v->format,v->first,v->count,output);
    if (a->flags & OSVGPU_UMD_RESOURCE_TILED_BC)
        return osvgpu_bc_mip_texture_header(a, v->format, v->first, v->count, output);
    if (v->format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB) {
        if (a->flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB)
            return osvgpu_bc_mip_texture_header(a,v->format,v->first,v->count,output);
        return osvgpu_bc1_srgb_texture_header(a,v->first,v->count,output);
    }
    if (v->format == OSVGPU_DXGI_FORMAT_BC1_UNORM || v->format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB)
        return osvgpu_bc_pitch_texture_header(a,v->format,v->first,v->count,output);
    if (v->format == OSVGPU_DXGI_FORMAT_BC3_UNORM) {
        if (a->flags & OSVGPU_UMD_RESOURCE_TILED_BC3)
            return osvgpu_bc3_mip_texture_header(a,v->first,v->count,output);
        return v->first == 0 && v->count == 1 ? osvgpu_bc3_texture_header(a,output) : -1;
    }
#if OSVGPU_INTERNAL_D3D9_HAL
    /* DWM samples a D3D9 flip chain's X8R8G8B8 back buffer through a BGRX8
     * view (card #269). The buffer is a linear BGRA8 surface; the view reads it
     * as BGRX8, whose alpha is one. */
    if (v->format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM &&
        a->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM && !a->flags &&
        !v->first && !v->count) {
        struct osvgpu_draw_allocation opaque = *a;
        opaque.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
        return osvgpu_texture_header(&opaque, output);
    }
#endif
    if (v->format && (!osvgpu_rgba8_is_srgb(v->format) ||
        osvgpu_rgba8_storage_format(v->format) != a->format))
        return -1;
    int status;
    if ((a->flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) && (v->first || v->count))
        status = osvgpu_mip_texture_header(a,v->first,v->count,output);
    else if (v->first || v->count)
        return -1;
    else
        status = osvgpu_texture_header(a,output);
    /* C997 pitch and block-linear TIC S_R_G_B_CONVERSION is bit 150. */
    if (!status && v->format) output[4] |= 1u << 22;
    return status;
}
static inline int osvgpu_bc3_srgb_material_bindings(const struct osvgpu_draw_textures *t)
{
    return t->srv_mask[1][0] == 1 &&
        !(t->srv_mask[1][1] | t->srv_mask[1][2] | t->srv_mask[1][3]) &&
        !(t->srv_mask[0][0] | t->srv_mask[0][1] | t->srv_mask[0][2] | t->srv_mask[0][3]) &&
        t->sampler_mask[1] == 1 && !t->sampler_mask[0];
}

/* The bounded InstancingFX11 material and sky use just PS t0/s0. */
static inline int osvgpu_single_pixel_texture_binding(const struct osvgpu_draw_textures *t)
{
    return t->srv_mask[1][0] == 1 && !t->srv_mask[1][1] && !t->srv_mask[1][2] &&
        !t->srv_mask[1][3] && t->sampler_mask[1] == 1;
}

static inline int osvgpu_aniso_16_wrap_sampler(const struct osvgpu_texture_sampler *s)
{
    return s->mip_filter == OSVGPU_SAMPLER_ANISO_LAST &&
        s->min_linear && s->mag_linear && s->address_u == 1 &&
        s->address_v == 1 && s->address_w == 3 &&
        !s->min_lod && s->max_lod == 4095 && !s->lod_bias;
}

static inline int osvgpu_textures_validate_targets(const struct osvgpu_draw_textures *t,
    const struct osvgpu_draw_allocation *allocations,size_t count,const uint32_t *targets,size_t target_count)
{
    uint32_t header[8];
    uint32_t named_borders = 0;
    if(!t || !allocations || !count || count>OSVGPU_DRAW_MAX_ALLOCATIONS)return -1;
    for(size_t i=0;i<target_count;i++)if(targets[i]>=count)return -1;
    for(unsigned stage=0;stage<2;stage++){
        int array_sample = 0, bc1_aniso = 0, bgra_array = 0;
        unsigned views = 0, pitch_unorm8_views = 0, mip_unorm8_views = 0;
        if(t->sampler_mask[stage]&~0xffffu)return -1;
        for(unsigned slot=0;slot<128;slot++){
            const struct osvgpu_buffer_view *v=&t->views[stage][slot];
            if(!(t->srv_mask[stage][slot/32]&(1u<<(slot%32)))){
                if(v->format || v->first || v->count)return -1;
                continue;
            }
            /* Without a sampler the shader can only ask for the size. */
            if (v->format == OSVGPU_TEXTURE_ARRAY_VIEW) {
                if (stage != 1) return -1;
                array_sample = 1;
            }
            if ((v->format == OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW ||
                 v->format == OSVGPU_TEXTURE_FP16_CUBE_VIEW || v->format == OSVGPU_TEXTURE_RGBA8_CUBE_VIEW ||
                 v->format == OSVGPU_TEXTURE_RGBA32_1D_VIEW) && stage != 1)
                return -1;
            uint32_t index=t->allocations[stage][slot];
            if(index>=count ||
               osvgpu_resource_view_header(&allocations[index],v,header))return -1;
            if (v->format == OSVGPU_TEXTURE_ARRAY_VIEW &&
                allocations[index].format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM) {
                if (slot || !osvgpu_single_pixel_texture_binding(t))
                    return -1;
                bgra_array = 1;
            }
            if (v->format == OSVGPU_DXGI_FORMAT_BC1_UNORM ||
                (v->format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB &&
                 (allocations[index].flags & OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB))) {
                /* A linear BC1 view, UNORM or sRGB: any vertex or pixel
                 * slot and sampler (cards #195, #260 and #294). The
                 * block-linear chain stays narrow, below. */
            } else if ((allocations[index].flags & (OSVGPU_UMD_RESOURCE_TILED_BC3 |
                        OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB)) &&
                (stage != 1 || slot != 0 || !(t->sampler_mask[stage] & 1u)))
                return -1;
            if (allocations[index].flags & OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB) {
                if (stage != 1 || slot != 0 || !osvgpu_single_pixel_texture_binding(t))
                    return -1;
                bc1_aniso = 1;
            }
            if (OSVGPU_BC1_PITCH_ANISO_BUILD && stage == 1 && slot == 0 &&
                (allocations[index].flags & OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB) &&
                osvgpu_single_pixel_texture_binding(t))
                bc1_aniso = 1;
            if (v->format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB &&
                !(allocations[index].flags & OSVGPU_UMD_RESOURCE_TILED_BC) &&
                (stage != 1 || slot != 0 ||
                 (!osvgpu_bc3_srgb_material_bindings(t) &&
                  (t->samplers[1][5].mip_filter != OSVGPU_SAMPLER_SCENE_SHADOW ||
                   !osvgpu_scene_sampler_bindings(t) ||
                   !osvgpu_scene_bc3_resource(allocations[index].format, allocations[index].width,
                       allocations[index].height, allocations[index].flags)))))
                return -1;
            if (v->format == OSVGPU_TEXTURE_RG32_HORIZONTAL_BLUR_VIEW ||
                v->format == OSVGPU_TEXTURE_RG32_VERTICAL_BLUR_VIEW) {
                if (stage != 1 || slot != OSVGPU_RG32_HORIZONTAL_BLUR_SLOT ||
                    target_count != 1 || !osvgpu_rg32_horizontal_blur_bindings(t))
                    return -1;
                const struct osvgpu_draw_allocation *target = &allocations[targets[0]];
                if (!osvgpu_rg32_horizontal_blur_target(target->format, target->width,
                        target->height, target->flags))
                    return -1;
            }
            ++views;
            if (osvgpu_aniso_unorm8_view(allocations[index].format, v->format)) {
                if (!allocations[index].flags)
                    ++pitch_unorm8_views;
                else if (allocations[index].flags & OSVGPU_UMD_RESOURCE_TILED_MIPS)
                    ++mip_unorm8_views;
            }
            /* Reject writable-target aliasing even through a different index. */
            uint64_t start=allocations[index].gpu_va,end=start+allocations[index].bytes;
            for(size_t i=0;i<target_count;i++){
                const uint32_t target=targets[i];
                uint64_t other=allocations[target].gpu_va,bytes=allocations[target].bytes;
                if(index==target || bytes>UINT64_MAX-other ||
                   (start<other+bytes && other<end))return -1;
            }
        }
        for (unsigned slot = 0; slot < 16; slot++) {
            if (!(t->sampler_mask[stage] & (1u << slot))) continue;
            const struct osvgpu_texture_sampler *s = &t->samplers[stage][slot];
            if (osvgpu_sampler_header_borders(s, t->borders, header)) return -1;
            const uint32_t address[3] = {s->address_u, s->address_v, s->address_w};
            for (unsigned axis = 0; axis < 3; ++axis)
                if (osvgpu_address_is_custom_border(address[axis]))
                    named_borders |= 1u <<
                        (address[axis] - OSVGPU_ADDRESS_BORDER_CUSTOM);
            if (s->mip_filter == OSVGPU_SAMPLER_RG32_HORIZONTAL_BLUR) {
                if (stage != 1 || slot != OSVGPU_RG32_HORIZONTAL_BLUR_SLOT ||
                    !osvgpu_rg32_horizontal_blur_bindings(t))
                    return -1;
                continue;
            }
            if (s->mip_filter == OSVGPU_SAMPLER_SCENE_SHADOW) {
                if (stage != 1 || slot != 5 || !osvgpu_scene_sampler_bindings(t)) return -1;
                const struct osvgpu_draw_allocation *shadow = &allocations[t->allocations[1][5]];
                if (!osvgpu_scene_shadow_resource(shadow->format, shadow->width,
                    shadow->height, shadow->flags)) return -1;
                continue;
            }
            if ((bc1_aniso || bgra_array) && osvgpu_aniso_16_wrap_sampler(s))
                continue;
            if ((s->mip_filter == OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16 &&
                 (stage != 1 || views != 1 || pitch_unorm8_views != 1)) ||
                (s->mip_filter >= OSVGPU_SAMPLER_ANISO_BASE &&
                 (stage != 1 || views != 1 || pitch_unorm8_views + mip_unorm8_views != 1)) ||
                (array_sample && !osvgpu_array_sampler_supported(s))) return -1;
        }
    }
    for (unsigned entry = 0; entry < OSVGPU_BORDER_COLORS; entry++) {
        const struct osvgpu_border_color *color = &t->borders[entry];
        if (color->srgb >> 24)
            return -1;
        if (!(named_borders & (1u << entry)) &&
            (color->srgb || color->rgba[0] || color->rgba[1] ||
             color->rgba[2] || color->rgba[3]))
            return -1;
    }
    return 0;
}
static inline int osvgpu_textures_validate(const struct osvgpu_draw_textures *t,
    const struct osvgpu_draw_allocation *allocations,size_t count,uint32_t target)
{
    return osvgpu_textures_validate_targets(t,allocations,count,&target,1);
}
/* Caller supplies non-overlapping output storage and stable, private inputs.
 * Validate before touching output; no large temporary on the kernel stack. */
struct osvgpu_texture_pools {
    uint32_t textures[256][8];
    uint32_t samplers[32][8];
};
static inline int osvgpu_texture_pools_build(const struct osvgpu_draw_textures *t,
    const struct osvgpu_draw_allocation *allocations,size_t count,uint32_t target,
    struct osvgpu_texture_pools *pools)
{
    if(!pools || osvgpu_textures_validate(t,allocations,count,target))return -1;
    memset(pools,0,sizeof(*pools));
    for(unsigned stage=0;stage<2;stage++){
        for(unsigned slot=0;slot<128;slot++)
            if(t->srv_mask[stage][slot/32]&(1u<<(slot%32)))
                osvgpu_resource_view_header(&allocations[t->allocations[stage][slot]],
                                      &t->views[stage][slot],pools->textures[stage*128+slot]);
        for(unsigned slot=0;slot<16;slot++)
            if(t->sampler_mask[stage]&(1u<<slot))
                osvgpu_sampler_header_borders(&t->samplers[stage][slot],t->borders,
                                              pools->samplers[stage*16+slot]);
    }
    return 0;
}
/* C997 pool bindings, subchannel0 already bound. Pool addresses have only
 * eight upper bits in these methods, unlike the wider texture data address. */
#define OSVGPU_TEXTURE_POOL_BIND_WORDS 14u
static inline int osvgpu_texture_pool_bind_layout(uint64_t base,
    size_t bytes, size_t sampler_offset, uint32_t last_texture, uint32_t last_sampler,
    uint32_t *push, size_t capacity)
{
    uint32_t words[OSVGPU_TEXTURE_POOL_BIND_WORDS];
    if(!push || capacity<OSVGPU_TEXTURE_POOL_BIND_WORDS || !base || (base&4095) ||
       base > (UINT64_C(1)<<40) || bytes > (UINT64_C(1)<<40)-base ||
       (sampler_offset & 255u) || last_texture > 0x3fffffu || last_sampler > 0xfffffu ||
       (uint64_t)(last_texture + 1u) * 32u > sampler_offset || sampler_offset > bytes ||
       (uint64_t)(last_sampler + 1u) * 32u > bytes - sampler_offset)return -1;
    uint64_t sampler=base+sampler_offset;
    words[0]=0x20000000u|(3u<<16)|(0x155cu>>2);
    words[1]=(uint32_t)(sampler>>32);words[2]=(uint32_t)sampler;words[3]=last_sampler;
    words[4]=0x20000000u|(3u<<16)|(0x1574u>>2);
    words[5]=(uint32_t)(base>>32);words[6]=(uint32_t)base;words[7]=last_texture;
    words[8]=0x20000000u|(1u<<16)|(0x1234u>>2);words[9]=0;
    words[10]=0x20000000u|(1u<<16)|(0x1330u>>2);words[11]=0;
    words[12]=0x20000000u|(1u<<16)|(0x1334u>>2);words[13]=0;
    memcpy(push,words,sizeof(words));return 0;
}
static inline int osvgpu_texture_pool_bind(uint64_t base, uint32_t *push, size_t capacity)
{
    return osvgpu_texture_pool_bind_layout(base, sizeof(struct osvgpu_texture_pools),
        offsetof(struct osvgpu_texture_pools, samplers), 255, 31, push, capacity);
}

/* The private grass compiler probe uses sampler bits 20+ and TIC bits 0..19.
 * These are pool indices, shared across stages. Scope this extension to the
 * two stock GS texture slots and one sampler. Keep the TSC base aligned. */
#define OSVGPU_GRASS_TIC_COVERAGE 256u
#define OSVGPU_GRASS_TIC_RANDOM   257u
#define OSVGPU_GRASS_TSC_POINT     32u
#define OSVGPU_GRASS_POOL_FEATURES (OSVGPU_UMD_FEATURE_TILED_RGBA32_1D | \
    OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY | OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY_SAMPLE)
struct osvgpu_grass_texture_pools {
    uint32_t textures[OSVGPU_GRASS_TIC_RANDOM + 1][8];
    uint32_t padding[6][8];
    uint32_t samplers[OSVGPU_GRASS_TSC_POINT + 1][8];
};

/* Kernel-owned, stable allocation metadata. The caller owns distinct output
 * storage; inputs can be released only after the eventual GPU work retires. */
static inline int osvgpu_grass_texture_pools_build(uint32_t features,
    const struct osvgpu_texture_pools *ordinary,
    const struct osvgpu_draw_allocation *coverage, const struct osvgpu_buffer_view *view,
    const struct osvgpu_draw_allocation *random, const struct osvgpu_texture_sampler *point,
    struct osvgpu_grass_texture_pools *pools)
{
    uint32_t coverage_tic[8], random_tic[8], point_tsc[8];
    if (!OSVGPU_INTERNAL_TILED_RGBA32_1D || !OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD ||
        (features & OSVGPU_GRASS_POOL_FEATURES) != OSVGPU_GRASS_POOL_FEATURES ||
        !ordinary || !coverage || !view || !random || !point || !pools ||
        coverage == random || coverage->format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM ||
        coverage->width != 256 || coverage->height != 256 ||
        osvgpu_umd_layer_count(coverage->flags) != 5 || osvgpu_umd_mip_count(coverage->flags) != 5 ||
        view->format != OSVGPU_TEXTURE_ARRAY_VIEW || view->first != 0 ||
        view->count != ((5u << 16) | 5u) || random->width != 1024 ||
        point->min_linear || point->mag_linear || point->mip_filter ||
        point->address_u != 1 || point->address_v != 1 || point->min_lod || point->lod_bias ||
        osvgpu_array_texture_header(coverage, view, coverage_tic) ||
        osvgpu_rgba32_1d_texture_header(random, random_tic) ||
        osvgpu_sampler_header(point, point_tsc))
        return -1;
    memcpy(pools->textures, ordinary->textures, sizeof(ordinary->textures));
    memcpy(pools->textures[OSVGPU_GRASS_TIC_COVERAGE], coverage_tic, sizeof(coverage_tic));
    memcpy(pools->textures[OSVGPU_GRASS_TIC_RANDOM], random_tic, sizeof(random_tic));
    memset(pools->padding, 0, sizeof(pools->padding));
    memcpy(pools->samplers, ordinary->samplers, sizeof(ordinary->samplers));
    memcpy(pools->samplers[OSVGPU_GRASS_TSC_POINT], point_tsc, sizeof(point_tsc));
    return 0;
}

static inline int osvgpu_grass_texture_pool_bind(uint64_t base, uint32_t *push, size_t capacity)
{
    return osvgpu_texture_pool_bind_layout(base, sizeof(struct osvgpu_grass_texture_pools),
        offsetof(struct osvgpu_grass_texture_pools, samplers), OSVGPU_GRASS_TIC_RANDOM,
        OSVGPU_GRASS_TSC_POINT, push, capacity);
}
int osvgpu_encode_c997_textured_draw(const struct osvgpu_wddm_draw *,
    const struct osvgpu_draw_textures *,const struct osvgpu_draw_allocation *,
    size_t,uint64_t,uint32_t *,size_t,size_t *);
/* Input must already be a private stable copy of the entire packet. */
int osvgpu_textured_draw_validate(const struct osvgpu_wddm_textured_draw *,
    size_t,const struct osvgpu_draw_allocation *,size_t,uint32_t *);
int osvgpu_textured_draw_prepare(const struct osvgpu_wddm_textured_draw *,
    size_t,const struct osvgpu_draw_allocation *,size_t,uint64_t,
    struct osvgpu_texture_pools *,uint32_t *,size_t,size_t *,uint32_t *);
#endif
