/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_MIP_LAYOUT_H
#define OSVGPU_MIP_LAYOUT_H
#include <stdint.h>
#include <stddef.h>
#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"

/* RGBA32_FLOAT is a private, initialized pitch texture. Keep its layout
 * separate from color targets and their copy, clear and mip paths. */
static inline int osvgpu_rgba32_float_pitch_layout(uint32_t width, uint32_t height,
    uint32_t *pitch, uint32_t *allocation_bytes)
{
    if (!width || !height || width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION)
        return -1;
    const uint32_t row_bytes = width * OSVGPU_RGBA32_FLOAT_TEXEL_BYTES;
    const uint32_t aligned = (row_bytes + OSVGPU_UMD_ROW_ALIGNMENT - 1u) &
        ~(OSVGPU_UMD_ROW_ALIGNMENT - 1u);
    const uint64_t used = (uint64_t)aligned * height;
    if (used > OSVGPU_RESOURCE_MAX_BYTES)
        return -1;
    *pitch = aligned;
    *allocation_bytes = ((uint32_t)used + OSVGPU_PAGE_BYTES - 1u) &
        ~(OSVGPU_PAGE_BYTES - 1u);
    return 0;
}

#define OSVGPU_MAX_MIP_LEVELS 14u
struct osvgpu_mip_level {
    uint32_t width, height, row_bytes, offset, bytes;
};
struct osvgpu_mip_layout {
    uint32_t count, bytes, texel_bytes;
    struct osvgpu_mip_level levels[OSVGPU_MAX_MIP_LEVELS];
    uint8_t gob_height_log2[OSVGPU_MAX_MIP_LEVELS];
};

#define OSVGPU_BC3_BLOCK_EXTENT 4u
#define OSVGPU_BC3_BLOCK_BYTES 16u
#define OSVGPU_BC1_BLOCK_BYTES 8u

static inline uint32_t osvgpu_bc_block_bytes(uint32_t format)
{
    switch (format) {
    case OSVGPU_DXGI_FORMAT_BC1_UNORM:
    case OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB:
    case OSVGPU_DXGI_FORMAT_BC4_UNORM:
    case OSVGPU_DXGI_FORMAT_BC4_SNORM: return 8;
    case OSVGPU_DXGI_FORMAT_BC2_UNORM:
    case OSVGPU_DXGI_FORMAT_BC2_UNORM_SRGB:
    case OSVGPU_DXGI_FORMAT_BC5_UNORM:
    case OSVGPU_DXGI_FORMAT_BC5_SNORM:
    case OSVGPU_DXGI_FORMAT_BC6H_UF16:
    case OSVGPU_DXGI_FORMAT_BC6H_SF16:
    case OSVGPU_DXGI_FORMAT_BC7_UNORM:
    case OSVGPU_DXGI_FORMAT_BC7_UNORM_SRGB:
    case OSVGPU_DXGI_FORMAT_BC3_UNORM:
    case OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB: return OSVGPU_BC3_BLOCK_BYTES;
    default: return 0;
    }
}

static inline uint32_t osvgpu_bc3_blocks(uint32_t texels)
{
    return texels / OSVGPU_BC3_BLOCK_EXTENT + (texels % OSVGPU_BC3_BLOCK_EXTENT != 0);
}

/* Mesa NIL image.rs, extent.rs and tiling.rs, pinned at
 * 0a6fa60abb737d26ac8a316a4aad7c9ddf64f9e4. Minify in texels, convert
 * to complete blocks, then clamp the tile to the mip's GOB extent.
 * Typed BC3 sRGB uses only the pitch-linear layout. */
static inline int osvgpu_bc_layout_make_storage(uint32_t format, uint32_t width, uint32_t height,
    uint32_t count, uint32_t storage, struct osvgpu_mip_layout *out)
{
    struct osvgpu_mip_layout layout = {0, 0, 0, {{0, 0, 0, 0, 0}}, {0}};
    const int tiled = (storage & OSVGPU_UMD_RESOURCE_TILED_BC_MASK) != 0;
    const uint32_t block_bytes = osvgpu_bc_block_bytes(format);
    const int valid_storage = storage == OSVGPU_UMD_RESOURCE_TILED_BC ||
        (format == OSVGPU_DXGI_FORMAT_BC1_UNORM &&
         storage == OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB && count == 1) ||
        (format == OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB &&
         (storage == OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB ||
          (storage == OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB && count >= 2))) ||
        (format == OSVGPU_DXGI_FORMAT_BC3_UNORM &&
         (storage == OSVGPU_UMD_RESOURCE_LINEAR_BC3 ||
          (storage == OSVGPU_UMD_RESOURCE_TILED_BC3 && count >= 2))) ||
        (format == OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB &&
         storage == OSVGPU_UMD_RESOURCE_LINEAR_BC3 && count == 1);
    if (!valid_storage || !block_bytes || !out || !width || !height || width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION || !count || count > OSVGPU_MAX_MIP_LEVELS)
        return -1;

    uint32_t tile_log2 = !tiled ? 0 :
        height >= 86 ? 4 : height >= 43 ? 3 : height >= 22 ? 2 : height >= 11 ? 1 : 0;
    for (uint32_t mip = 0; mip < count; ++mip) {
        const uint32_t row_bytes = osvgpu_bc3_blocks(width) * block_bytes;
        uint32_t rows = osvgpu_bc3_blocks(height);
        const uint32_t alignment = tiled ? 64u : OSVGPU_UMD_ROW_ALIGNMENT;
        const uint32_t pitch = (row_bytes + alignment - 1u) & ~(alignment - 1u);
        if (tiled) {
            /* Ceil(log2(GOB rows)), capped by the base tile. Mip extents
             * only decrease, so the preceding level is an equivalent cap. */
            while (tile_log2 && rows <= (8u << (tile_log2 - 1u)))
                --tile_log2;
            const uint32_t tile_rows = 8u << tile_log2;
            rows = (rows + tile_rows - 1u) & ~(tile_rows - 1u);
            layout.gob_height_log2[mip] = (uint8_t)tile_log2;
        }
        const uint32_t bytes = pitch * rows;
        if (bytes > OSVGPU_RESOURCE_MAX_BYTES - layout.bytes)
            return -1;
        layout.levels[mip] = (struct osvgpu_mip_level){width, height, pitch, layout.bytes, bytes};
        layout.bytes += bytes;
        if (width == 1 && height == 1 && mip + 1 < count)
            return -1;
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
    }
    layout.count = count;
    *out = layout;
    return 0;
}

static inline int osvgpu_bc3_layout_make_storage(uint32_t width, uint32_t height,
    uint32_t count, uint32_t storage, struct osvgpu_mip_layout *out)
{
    return osvgpu_bc_layout_make_storage(OSVGPU_DXGI_FORMAT_BC3_UNORM,
        width, height, count, storage, out);
}

static inline int osvgpu_bc3_layout_make(uint32_t width, uint32_t height,
    uint32_t count, struct osvgpu_mip_layout *out)
{
    return osvgpu_bc3_layout_make_storage(width, height, count,
        OSVGPU_UMD_RESOURCE_LINEAR_BC3, out);
}

static inline uint32_t osvgpu_bc3_alignment(const struct osvgpu_mip_layout *layout)
{
    /* NIL aligns the layer stride to the base tile and the allocation to
     * max(page, base tile). With one layer, round once to the larger. */
    const uint32_t tile = 512u << layout->gob_height_log2[0];
    return tile > OSVGPU_PAGE_BYTES ? tile : OSVGPU_PAGE_BYTES;
}

static inline uint32_t osvgpu_bc3_allocation_bytes(const struct osvgpu_mip_layout *layout)
{
    const uint32_t alignment = osvgpu_bc3_alignment(layout);
    return (layout->bytes + alignment - 1u) & ~(alignment - 1u);
}

static inline int osvgpu_bc_layout_from_resource(const osvgpu_umd_resource_desc *desc,
    struct osvgpu_mip_layout *out)
{
    const uint32_t storage = desc->flags & ~OSVGPU_UMD_RESOURCE_MIP_MASK;
    if (desc->version != OSVGPU_UMD_RESOURCE_VERSION || desc->shared_format ||
        osvgpu_bc_layout_make_storage(desc->format, desc->width, desc->height,
            osvgpu_umd_mip_count(desc->flags), storage, out) ||
        desc->pitch != out->levels[0].row_bytes ||
        desc->allocation_bytes != osvgpu_bc3_allocation_bytes(out))
        return -1;
    return 0;
}

static inline int osvgpu_bc3_layout_from_resource(const osvgpu_umd_resource_desc *desc,
    struct osvgpu_mip_layout *out)
{
    return desc->format == OSVGPU_DXGI_FORMAT_BC3_UNORM ?
        osvgpu_bc_layout_from_resource(desc, out) : -1;
}

/* TuringColor2D byte offset within one GOB. */
static inline uint32_t osvgpu_color_gob_offset(uint32_t xb, uint32_t y)
{
    return ((xb & 32) << 3) | ((xb & 16) << 2) |
        ((y & 4) << 5) | ((y & 3) << 4) | (xb & 15);
}

/* Coordinates are in compression blocks. Layout must describe tiled BC backing. */
static inline int osvgpu_bc_tiled_block_offset(const struct osvgpu_mip_layout *layout,
    uint32_t block_bytes, uint32_t mip, uint32_t x, uint32_t y, uint32_t *out)
{
    if ((block_bytes != OSVGPU_BC1_BLOCK_BYTES && block_bytes != OSVGPU_BC3_BLOCK_BYTES) ||
        !layout || !out || mip >= layout->count || mip >= OSVGPU_MAX_MIP_LEVELS ||
        layout->gob_height_log2[mip] > 4)
        return -1;
    const struct osvgpu_mip_level *level = &layout->levels[mip];
    if (x >= osvgpu_bc3_blocks(level->width) || y >= osvgpu_bc3_blocks(level->height))
        return -1;
    const uint32_t xb = x * block_bytes;
    const uint32_t gobs = 1u << layout->gob_height_log2[mip];
    const uint32_t gob_y = y / 8u;
    const uint64_t tile = (uint64_t)(gob_y / gobs) * (level->row_bytes / 64u) + xb / 64u;
    const uint64_t relative = (tile * gobs + gob_y % gobs) * 512u +
        osvgpu_color_gob_offset(xb, y);
    const uint64_t address = level->offset + relative;
    if (relative + block_bytes > level->bytes ||
        address + block_bytes > layout->bytes)
        return -1;
    *out = (uint32_t)address;
    return 0;
}

static inline int osvgpu_bc3_tiled_block_offset(const struct osvgpu_mip_layout *layout,
    uint32_t mip, uint32_t x, uint32_t y, uint32_t *out)
{
    return osvgpu_bc_tiled_block_offset(layout, OSVGPU_BC3_BLOCK_BYTES, mip, x, y, out);
}

/* Origins must start on blocks. An incomplete final block can only be
 * addressed at the logical edge of the mip. */
static inline int osvgpu_bc3_axis_valid(uint32_t origin, uint32_t length, uint32_t extent)
{
    return origin <= extent && length <= extent - origin &&
        origin % OSVGPU_BC3_BLOCK_EXTENT == 0 &&
        (length % OSVGPU_BC3_BLOCK_EXTENT == 0 || length == extent - origin);
}

static inline int osvgpu_bc_upload_pitch_valid(uint32_t width, uint32_t height,
    uint32_t pitch, uint32_t block_bytes)
{
    const uint64_t row_bytes = (uint64_t)osvgpu_bc3_blocks(width) * block_bytes;
    return width && height && pitch >= row_bytes &&
        (uint64_t)(osvgpu_bc3_blocks(height) - 1u) * pitch + row_bytes <= SIZE_MAX;
}

static inline int osvgpu_bc3_upload_pitch_valid(uint32_t width, uint32_t height, uint32_t pitch)
{
    return osvgpu_bc_upload_pitch_valid(width, height, pitch, OSVGPU_BC3_BLOCK_BYTES);
}

/* Ada uncompressed color, one 64x8-byte GOB per block. Each mip
 * occupies whole GOBs; no compression or multisampling.
 * See NVIDIA clc997tex.h and Mesa NIL image.rs/tiling.rs. Choosing a
 * one-GOB block keeps the same tile geometry at every mip level. */
static inline int osvgpu_one_gob_volume_layout_make(uint32_t texel_bytes, uint32_t width,
    uint32_t height, uint32_t depth, uint32_t count, struct osvgpu_mip_layout *out)
{
    struct osvgpu_mip_layout result = {0, 0, 0, {{0, 0, 0, 0, 0}}, {0}};
    uint32_t max_levels = 0, extent = width > height ? width : height;
    result.texel_bytes = texel_bytes;
    if (!texel_bytes || !out || !width || !height || !depth ||
        width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        depth > OSVGPU_UMD_MAX_TEXTURE_DIMENSION) return -1;
    if (depth > extent)
        extent = depth;
    while (extent) { ++max_levels; extent >>= 1; }
    if (!count || count > max_levels || count > OSVGPU_MAX_MIP_LEVELS) return -1;
    result.count = count;
    for (uint32_t i = 0; i < count; ++i) {
        struct osvgpu_mip_level *level = &result.levels[i];
        uint64_t pitch = ((uint64_t)width * result.texel_bytes + 63) & ~UINT64_C(63);
        uint64_t rows = ((uint64_t)height + 7) & ~UINT64_C(7);
        const uint32_t remaining = OSVGPU_RESOURCE_MAX_BYTES - result.bytes;
        if (pitch > remaining / (rows * depth)) return -1;
        uint64_t bytes = pitch * rows * depth;
        level->width = width; level->height = height;
        level->row_bytes = (uint32_t)pitch;
        level->offset = result.bytes; level->bytes = (uint32_t)bytes;
        result.bytes += (uint32_t)bytes;
        width = width > 1 ? width >> 1 : 1;
        height = height > 1 ? height >> 1 : 1;
        depth = depth > 1 ? depth >> 1 : 1;
    }
    *out = result;
    return 0;
}

static inline int osvgpu_one_gob_mip_layout_make(uint32_t texel_bytes, uint32_t width,
    uint32_t height, uint32_t count, struct osvgpu_mip_layout *out)
{
    return osvgpu_one_gob_volume_layout_make(texel_bytes, width, height, 1, count, out);
}

static inline int osvgpu_volume_layout_from_resource(const osvgpu_umd_resource_desc *desc,
    struct osvgpu_mip_layout *out)
{
    struct osvgpu_mip_layout layout;
    if (!out || desc->magic != OSVGPU_UMD_RESOURCE_MAGIC || desc->size != sizeof(*desc) ||
        desc->version != OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION ||
        !osvgpu_umd_resource_version_valid(desc) || desc->shared_format > 256 ||
        desc->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        osvgpu_one_gob_volume_layout_make(4, desc->width, desc->height, desc->shared_format,
            osvgpu_umd_mip_count(desc->flags), &layout))
        return -1;
    const uint64_t bytes = ((uint64_t)layout.bytes + OSVGPU_PAGE_BYTES - 1u) &
        ~((uint64_t)OSVGPU_PAGE_BYTES - 1u);
    if (desc->pitch != layout.levels[0].row_bytes || desc->allocation_bytes != bytes)
        return -1;
    *out = layout;
    return 0;
}

/* Ada/Turing 1D sampled images use a single GOB in each tile dimension. */
static inline int osvgpu_rgba32_1d_layout_make(uint32_t width,
    struct osvgpu_mip_layout *layout)
{
    return osvgpu_one_gob_mip_layout_make(OSVGPU_RGBA32_FLOAT_TEXEL_BYTES,
        width, 1, 1, layout);
}

static inline int osvgpu_rgba32_1d_layout_matches(uint32_t width, uint32_t height,
    uint32_t pitch, uint64_t bytes)
{
    struct osvgpu_mip_layout layout;
    return height == 1 && !osvgpu_rgba32_1d_layout_make(width, &layout) &&
        pitch == layout.levels[0].row_bytes &&
        bytes == ((layout.bytes + OSVGPU_PAGE_BYTES - 1u) & ~(OSVGPU_PAGE_BYTES - 1u));
}

static inline int osvgpu_color_mip_layout_make(uint32_t format, uint32_t width,
    uint32_t height, uint32_t count, struct osvgpu_mip_layout *out)
{
    const uint32_t storage_texel = osvgpu_optimal_color_texel_bytes(format);
    if (storage_texel && !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format))
        return count == 1 ? osvgpu_one_gob_mip_layout_make(storage_texel, width, height, count, out) : -1;
    if (format == OSVGPU_DXGI_FORMAT_BGRX8_SRGB ||
        (format == OSVGPU_DXGI_FORMAT_BGRX8_UNORM && count < 2) ||
        (osvgpu_color_is_offscreen_float(format) && count != 1))
        return -1;
    const uint32_t typed = osvgpu_color_target_typed(format).texel_bytes;
    if (typed)
        return count == 1 ? osvgpu_one_gob_mip_layout_make(typed, width, height, count, out) : -1;
    if (osvgpu_rgba8_is_srgb(format) && count == 1)
        format = osvgpu_rgba8_storage_format(format);
    return osvgpu_one_gob_mip_layout_make(osvgpu_color_texel_bytes(format), width, height,
        count, out);
}

static inline int osvgpu_mip_layout_make(uint32_t width, uint32_t height,
    uint32_t count, struct osvgpu_mip_layout *out)
{
    return osvgpu_color_mip_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        width, height, count, out);
}

static inline int osvgpu_depth_has_stencil(uint32_t format)
{
    return format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT ||
        format == OSVGPU_DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
}

static inline uint32_t osvgpu_depth_sample_bytes(uint32_t format)
{
    if (format == OSVGPU_DXGI_FORMAT_D32_FLOAT_S8X24_UINT) return 8;
    if (format == OSVGPU_DXGI_FORMAT_D16_UNORM) return 2;
    if (format == OSVGPU_DXGI_FORMAT_D32_FLOAT ||
        format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT) return 4;
    return 0;
}

/* C997 ZT_BLOCK_SIZE encodes width, height and depth as log2 GOB counts.
 * One S8Z24 GOB is 64 bytes by eight sample rows. */
#define OSVGPU_C997_ZT_BLOCK_SIZE 0u

static inline int osvgpu_depth_sample_layout_make(uint32_t format, uint32_t width,
    uint32_t height, uint32_t samples, struct osvgpu_mip_level *level)
{
    uint32_t sample_bytes = osvgpu_depth_sample_bytes(format);
    if (!sample_bytes || !width || !height ||
        width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION) return -1;
    const uint32_t block_rows = 8u << ((OSVGPU_C997_ZT_BLOCK_SIZE >> 4) & 15u);
    uint32_t pitch = (width * osvgpu_msaa_width_scale(samples) * sample_bytes + 63u) & ~63u;
    uint64_t bytes = (uint64_t)pitch *
        ((height * osvgpu_msaa_height_scale(samples) + block_rows - 1u) & ~(block_rows - 1u));
    if (bytes > OSVGPU_RESOURCE_MAX_BYTES) return -1;
    *level = (struct osvgpu_mip_level){width, height, pitch, 0, (uint32_t)bytes};
    return 0;
}

static inline int osvgpu_depth_layout_make(uint32_t format, uint32_t width,
    uint32_t height, struct osvgpu_mip_level *level)
{
    return osvgpu_depth_sample_layout_make(format, width, height, 1, level);
}

static inline int osvgpu_depth_msaa_format(uint32_t format, uint32_t samples)
{
    if (samples == 8)
        return OSVGPU_INTERNAL_D3D_MSAA_EXTENDED &&
            (format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT || format == OSVGPU_DXGI_FORMAT_D32_FLOAT);
    return samples == 4 &&
        (format == OSVGPU_DXGI_FORMAT_D16_UNORM || format == OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT ||
         (OSVGPU_INTERNAL_D3D_MSAA_EXTENDED && format == OSVGPU_DXGI_FORMAT_D32_FLOAT));
}

static inline int osvgpu_depth_msaa_layout_make(uint32_t format, uint32_t width,
    uint32_t height, uint32_t samples, struct osvgpu_mip_level *level)
{
    if (!osvgpu_depth_msaa_format(format, samples))
        return -1;
    return osvgpu_depth_sample_layout_make(format, width, height, samples, level);
}

static inline int osvgpu_depth_4x_layout_make(uint32_t format, uint32_t width,
    uint32_t height, struct osvgpu_mip_level *level)
{
    return osvgpu_depth_msaa_layout_make(format, width, height, 4, level);
}

static inline int osvgpu_depth_msaa_backing_matches(uint32_t format, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t samples)
{
    struct osvgpu_mip_level level;
    return !osvgpu_depth_msaa_layout_make(format, width, height, samples, &level) &&
        pitch == level.row_bytes && bytes == ((level.bytes + 4095u) & ~4095u);
}

static inline int osvgpu_depth_4x_backing_matches(uint32_t format, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes)
{
    return osvgpu_depth_msaa_backing_matches(format, width, height, pitch, bytes, 4);
}

static inline int osvgpu_d24s8_4x_layout_make(uint32_t width, uint32_t height,
    struct osvgpu_mip_level *level)
{
    return osvgpu_depth_4x_layout_make(OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT,
        width, height, level);
}

static inline int osvgpu_d24s8_4x_backing_matches(uint32_t width, uint32_t height,
    uint32_t pitch, uint32_t bytes)
{
    return osvgpu_depth_4x_backing_matches(OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT,
        width, height, pitch, bytes);
}

static inline int osvgpu_depth_layout_matches(uint32_t format, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes)
{
    struct osvgpu_mip_level level;
    return !osvgpu_depth_layout_make(format, width, height, &level) &&
        pitch == level.row_bytes && bytes >= level.bytes &&
        bytes <= OSVGPU_RESOURCE_MAX_BYTES;
}

/* The block-linear chain of a resource. An R8 chain has the one-byte layout an
 * A8 chain has (card #248). The format rule above keeps R8 at the one level its
 * other callers ask it for, so those are unchanged. */
static inline int osvgpu_resource_mip_layout_make(uint32_t format, uint32_t width,
    uint32_t height, uint32_t count, struct osvgpu_mip_layout *out)
{
#if OSVGPU_INTERNAL_D3D12
    if (format == OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET || format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT)
        return osvgpu_one_gob_mip_layout_make(format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ? 8 : 4,
            width, height, count, out);
#endif
    if (format == OSVGPU_ESCAPE_FORMAT_R8_UNORM && count > 1)
        return osvgpu_one_gob_mip_layout_make(1, width, height, count, out);
    return osvgpu_color_mip_layout_make(format, width, height, count, out);
}

static inline int osvgpu_mip_layout_from_resource(uint32_t format, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t flags,
    struct osvgpu_mip_layout *out)
{
    struct osvgpu_mip_layout layout;
    uint32_t count = osvgpu_umd_mip_count(flags);
    if (!out || flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (count << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) ||
        osvgpu_resource_mip_layout_make(format, width, height, count, &layout) ||
        pitch != layout.levels[0].row_bytes || bytes < layout.bytes ||
        bytes > OSVGPU_RESOURCE_MAX_BYTES) return -1;
    *out = layout;
    return 0;
}

/* A one-GOB mip chain ends on a 512-byte boundary, so NIL's
 * level-zero tile alignment adds no padding between layers. */
static inline int osvgpu_color_array_layout_make(uint32_t format, uint32_t width, uint32_t height,
    uint32_t mips, uint32_t layers, struct osvgpu_mip_layout *out, uint32_t *bytes)
{
    struct osvgpu_mip_layout layout;
    uint32_t limit = OSVGPU_RESOURCE_MAX_BYTES;
    if (format == OSVGPU_DXGI_FORMAT_RG32_FLOAT) {
        if (width > 1024 || height > 1024 || layers > 3 || mips != 1)
            return -1;
        limit = OSVGPU_RG32_ARRAY_MAX_BYTES;
    } else if (format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT) {
        /* Only the private six-face cube class uses FP16 array backing. */
        if (layers != 6 || width != height || width > 512)
            return -1;
    } else if (format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
               format != OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM) {
        return -1;
    }
    if (layers < 2 || !mips || layers > OSVGPU_UMD_MAX_ARRAY_SUBRESOURCES / mips ||
        osvgpu_one_gob_mip_layout_make(osvgpu_color_texel_bytes(format), width, height,
            mips, &layout) ||
        layout.bytes > limit / layers)
        return -1;
    uint64_t rounded = ((uint64_t)layout.bytes * layers + OSVGPU_PAGE_BYTES - 1u) &
        ~((uint64_t)OSVGPU_PAGE_BYTES - 1u);
    if (rounded > limit) return -1;
    *out = layout;
    *bytes = (uint32_t)rounded;
    return 0;
}

static inline int osvgpu_array_layout_make(uint32_t width, uint32_t height,
    uint32_t mips, uint32_t layers, struct osvgpu_mip_layout *out, uint32_t *bytes)
{
    return osvgpu_color_array_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        width, height, mips, layers, out, bytes);
}

/* Optimal Vulkan RGBA8 cubes use the v3 per-layer layout. Their validated
 * mip chains need more subresources than the D3D array limit. */
static inline int osvgpu_rgba8_cube_mip_layout_make(uint32_t width, uint32_t height,
    uint32_t mips, struct osvgpu_mip_layout *out, uint32_t *bytes)
{
    struct osvgpu_mip_layout layout;
    if (width != height || width > 512 ||
        osvgpu_one_gob_mip_layout_make(4, width, height, mips, &layout))
        return -1;
    const uint64_t rounded = ((uint64_t)layout.bytes * 6u + OSVGPU_PAGE_BYTES - 1u) &
        ~((uint64_t)OSVGPU_PAGE_BYTES - 1u);
    if (rounded > OSVGPU_RESOURCE_MAX_BYTES)
        return -1;
    *out = layout;
    *bytes = (uint32_t)rounded;
    return 0;
}

static inline int osvgpu_rgba8_cube_mip_layout_from_resource(const osvgpu_umd_resource_desc *desc,
    struct osvgpu_mip_layout *out)
{
    const uint32_t mips = osvgpu_umd_mip_count(desc->flags);
    uint32_t bytes;
    struct osvgpu_mip_layout layout;
    if (!OSVGPU_INTERNAL_SPIRV_MIP_CHAINS ||
        desc->magic != OSVGPU_UMD_RESOURCE_MAGIC || desc->size != sizeof(*desc) ||
        desc->version != OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION ||
        !osvgpu_umd_resource_version_valid(desc) ||
        desc->format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        desc->flags != (OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT) | (mips << OSVGPU_UMD_RESOURCE_MIP_SHIFT)) ||
        osvgpu_rgba8_cube_mip_layout_make(desc->width, desc->height, mips, &layout, &bytes) ||
        desc->pitch != layout.levels[0].row_bytes || desc->allocation_bytes != bytes)
        return -1;
    *out = layout;
    return 0;
}

struct osvgpu_array_span {
    uint32_t mip, layer_base, begin, end;
};

/* Layout must come from the one-GOB mip or array helpers. End is exclusive. */
static inline int osvgpu_array_span_make(const struct osvgpu_mip_layout *layout,
    uint32_t layers, uint32_t bytes, uint32_t sub, struct osvgpu_array_span *out)
{
    if (!layout->count || layout->count > OSVGPU_MAX_MIP_LEVELS ||
        sub / layout->count >= layers) return -1;
    uint32_t mip = sub % layout->count;
    const struct osvgpu_mip_level *level = &layout->levels[mip];
    uint64_t base = (uint64_t)(sub / layout->count) * layout->bytes;
    uint64_t begin = base + level->offset;
    if (!level->bytes || level->offset > layout->bytes ||
        level->bytes > layout->bytes - level->offset ||
        begin > bytes || level->bytes > bytes - begin) return -1;
    *out = (struct osvgpu_array_span){mip, (uint32_t)base,
        (uint32_t)begin, (uint32_t)(begin + level->bytes)};
    return 0;
}

static inline int osvgpu_array_layout_from_resource(const osvgpu_umd_resource_desc *desc,
    struct osvgpu_mip_layout *out)
{
    struct osvgpu_mip_layout layout;
    struct osvgpu_array_span last;
    uint32_t bytes, mips = osvgpu_umd_mip_count(desc->flags);
    uint32_t layers = osvgpu_umd_layer_count(desc->flags);
    const uint32_t mask = OSVGPU_UMD_RESOURCE_MIP_MASK | OSVGPU_UMD_RESOURCE_LAYER_MASK;
    if (desc->magic != OSVGPU_UMD_RESOURCE_MAGIC || desc->size != sizeof(*desc) ||
        desc->version != OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION ||
        !osvgpu_umd_resource_version_valid(desc) ||
        (desc->flags & ~mask) != (OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY) ||
        osvgpu_color_array_layout_make(desc->format, desc->width, desc->height,
            mips, layers, &layout, &bytes) ||
        desc->pitch != layout.levels[0].row_bytes || desc->allocation_bytes != bytes ||
        osvgpu_array_span_make(&layout, layers, bytes, mips * layers - 1, &last))
        return -1;
    *out = layout;
    return 0;
}

/* RG32F array writes reuse the single-target encoder. Its allocation view
 * requires a page-aligned base and span. Storage-only arrays may have a
 * smaller alignment and remain valid for upload and staging copies. */
static inline int osvgpu_rg32_render_slice(const osvgpu_umd_resource_desc *desc,
    uint32_t selector, struct osvgpu_array_span *span)
{
    struct osvgpu_mip_layout layout;
    if (desc->format != OSVGPU_DXGI_FORMAT_RG32_FLOAT || !selector ||
        osvgpu_array_layout_from_resource(desc, &layout) ||
        layout.bytes % OSVGPU_PAGE_BYTES)
        return -1;
    return osvgpu_array_span_make(&layout, osvgpu_umd_layer_count(desc->flags),
        desc->allocation_bytes, selector - 1, span);
}

/* Byte position of a validated color texel within an Ada/Turing 2D GOB.
 * Callers must supply a validated one-GOB layout. This helper
 * never addresses row padding or another mip for out-of-range coordinates. */
static inline int osvgpu_mip_texel_offset(const struct osvgpu_mip_layout *layout,
    uint32_t mip, uint32_t x, uint32_t y, uint32_t *out)
{
    if (!layout || !out || mip >= layout->count || mip >= OSVGPU_MAX_MIP_LEVELS)
        return -1;
    const struct osvgpu_mip_level *level = &layout->levels[mip];
    if (x >= level->width || y >= level->height) return -1;
    uint64_t xb = (uint64_t)x * layout->texel_bytes;
    uint64_t gob = (uint64_t)(y / 8) * (level->row_bytes / 64) + xb / 64;
    uint32_t within = osvgpu_color_gob_offset((uint32_t)xb, y);
    uint64_t relative = gob * 512 + within;
    uint64_t address = level->offset + relative;
    if (relative + layout->texel_bytes > level->bytes ||
        address + layout->texel_bytes > layout->bytes) return -1;
    *out = (uint32_t)address;
    return 0;
}

static inline int osvgpu_array_texel_offset(const struct osvgpu_mip_layout *layout,
    const struct osvgpu_array_span *span, uint32_t x, uint32_t y, uint32_t *out)
{
    uint32_t offset;
    if (osvgpu_mip_texel_offset(layout, span->mip, x, y, &offset)) return -1;
    uint64_t address = (uint64_t)span->layer_base + offset;
    if (address < span->begin || address + layout->texel_bytes > span->end) return -1;
    *out = (uint32_t)address;
    return 0;
}

/* RGBA8 4x uses a 2x2 grid of samples in each logical pixel (Mesa NIL
 * SampleLayout::_2x2). The resulting layout describes sample coordinates. */
static inline int osvgpu_color_msaa_layout_make(uint32_t format, uint32_t width,
    uint32_t height, uint32_t samples, struct osvgpu_mip_layout *out)
{
    const uint32_t x_scale = osvgpu_msaa_width_scale(samples);
    const uint32_t y_scale = osvgpu_msaa_height_scale(samples);
    if ((samples != 4 && samples != 8) ||
        (!OSVGPU_ESCAPE_FORMAT_IS_RGBA8(format) && format != OSVGPU_DXGI_FORMAT_RGBA16_FLOAT) ||
        width > OSVGPU_UMD_MAX_TEXTURE_DIMENSION / x_scale ||
        height > OSVGPU_UMD_MAX_TEXTURE_DIMENSION / y_scale) return -1;
    return osvgpu_color_mip_layout_make(format, width * x_scale, height * y_scale, 1, out);
}

static inline int osvgpu_color_4x_layout_make(uint32_t format, uint32_t width,
    uint32_t height, struct osvgpu_mip_layout *out)
{
    return osvgpu_color_msaa_layout_make(format, width, height, 4, out);
}

static inline int osvgpu_rgba8_4x_layout_make(uint32_t width, uint32_t height,
    struct osvgpu_mip_layout *out)
{
    return osvgpu_color_4x_layout_make(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, width, height, out);
}

static inline int osvgpu_color_msaa_backing_matches(uint32_t format,
    uint32_t width, uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t samples)
{
    struct osvgpu_mip_layout layout;
    return !osvgpu_color_msaa_layout_make(format, width, height, samples, &layout) &&
        pitch == layout.levels[0].row_bytes &&
        bytes == ((layout.bytes + 4095u) & ~4095u);
}

static inline int osvgpu_color_4x_backing_matches(uint32_t format,
    uint32_t width, uint32_t height, uint32_t pitch, uint32_t bytes)
{
    return osvgpu_color_msaa_backing_matches(format, width, height, pitch, bytes, 4);
}

static inline int osvgpu_rgba8_4x_backing_matches(
    uint32_t width, uint32_t height, uint32_t pitch, uint32_t bytes)
{
    return osvgpu_color_4x_backing_matches(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        width, height, pitch, bytes);
}

static inline int osvgpu_color_msaa_sample_offset(
    const struct osvgpu_mip_layout *layout, uint32_t x, uint32_t y,
    uint32_t sample, uint32_t count, uint32_t *out)
{
    const uint32_t x_scale = osvgpu_msaa_width_scale(count);
    if (!layout || (count != 4 && count != 8) || sample >= count ||
        x >= layout->levels[0].width / x_scale || y >= layout->levels[0].height / 2)
        return -1;
    return osvgpu_mip_texel_offset(layout, 0, x * x_scale + sample % x_scale,
        y * 2 + sample / x_scale, out);
}

static inline int osvgpu_rgba8_4x_sample_offset(
    const struct osvgpu_mip_layout *layout, uint32_t x, uint32_t y,
    uint32_t sample, uint32_t *out)
{
    return osvgpu_color_msaa_sample_offset(layout, x, y, sample, 4, out);
}
/* Accumulate finite binary16 inputs exactly in units of 2^-24. The sum
 * becomes the average by increasing the unit exponent by log2(sample count).
 * Round once to the destination, including subnormal results. */
static inline uint16_t osvgpu_average_fp16_msaa(const uint16_t *samples, uint32_t count)
{
    int64_t sum = 0;
    unsigned infinities = 0;
    int negative_zero = 1;
    for (unsigned i = 0; i < count; ++i) {
        const unsigned sign = samples[i] >> 15;
        const unsigned exponent = (samples[i] >> 10) & 31u;
        const unsigned fraction = samples[i] & 1023u;
        negative_zero &= samples[i] == 0x8000u;
        if (exponent == 31u) {
            if (fraction) return 0x7e00u;
            infinities |= 1u << sign;
        } else {
            const int64_t units = exponent ? (int64_t)(1024u + fraction) << (exponent - 1u) : fraction;
            sum += sign ? -units : units;
        }
    }
    if (infinities) return infinities == 3 ? 0x7e00u : infinities == 2 ? 0xfc00u : 0x7c00u;
    if (!sum) return negative_zero ? 0x8000u : 0;
    const uint64_t magnitude = (uint64_t)(sum < 0 ? -sum : sum);
    const unsigned min_shift = count == 8 ? 3 : 2;
    unsigned shift = min_shift;
    while ((magnitude >> shift) >= 2048u) ++shift;
    const uint64_t truncated = magnitude >> shift;
    const uint64_t remainder = magnitude - (truncated << shift);
    const uint64_t halfway = UINT64_C(1) << (shift - 1u);
    const unsigned rounded = (unsigned)truncated +
        (remainder > halfway || (remainder == halfway && (truncated & 1u)));
    return (uint16_t)((sum < 0 ? 0x8000u : 0u) | (((shift - min_shift) << 10) + rounded));
}

static inline int osvgpu_color_msaa_resolve_layout(const osvgpu_umd_resource_desc *src,
    const osvgpu_umd_resource_desc *dst, struct osvgpu_mip_layout *from,
    struct osvgpu_mip_layout *to)
{
    if (!src || !dst || src->format != dst->format ||
        src->width != dst->width || src->height != dst->height ||
        osvgpu_color_msaa_layout_make(src->format, src->width, src->height,
            osvgpu_color_samples(src->flags), from) ||
        src->pitch != from->levels[0].row_bytes || from->bytes > src->allocation_bytes)
        return -1;
    const uint32_t tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    if (dst->flags)
        return dst->flags != tiled ||
            osvgpu_mip_layout_from_resource(dst->format, dst->width, dst->height,
                dst->pitch, dst->allocation_bytes, tiled, to) ? -1 : 0;
    return dst->pitch < dst->width * from->texel_bytes ||
        (uint64_t)dst->pitch * dst->height > dst->allocation_bytes ? -1 : 0;
}

static inline int osvgpu_color_msaa_resolve_offset(const osvgpu_umd_resource_desc *dst,
    const struct osvgpu_mip_layout *to, uint32_t x, uint32_t y, uint32_t bytes, uint32_t *offset)
{
    if (dst->flags) return osvgpu_mip_texel_offset(to, 0, x, y, offset);
    *offset = y * dst->pitch + x * bytes;
    return 0;
}

static inline int osvgpu_rgba8_msaa_resolve(const osvgpu_umd_resource_desc *src,
    const uint8_t *input, const osvgpu_umd_resource_desc *dst, uint8_t *output)
{
    struct osvgpu_mip_layout from, to;
    if (!input || !output || !src || !OSVGPU_ESCAPE_FORMAT_IS_RGBA8(src->format) ||
        osvgpu_color_msaa_resolve_layout(src, dst, &from, &to))
        return -1;
    const uint32_t count = osvgpu_color_samples(src->flags);
    for (uint32_t y = 0; y < src->height; ++y)
        for (uint32_t x = 0; x < src->width; ++x) {
            uint32_t pixel, sum[4] = {0};
            if (osvgpu_color_msaa_resolve_offset(dst, &to, x, y, 4, &pixel)) return -1;
            for (unsigned i = 0; i < count; ++i) {
                uint32_t offset;
                if (osvgpu_color_msaa_sample_offset(&from, x, y, i, count, &offset)) return -1;
                for (unsigned c = 0; c < 4; ++c) sum[c] += input[offset + c];
            }
            for (unsigned c = 0; c < 4; ++c)
                output[pixel + c] = (uint8_t)((sum[c] + count / 2) / count);
        }
    return 0;
}

static inline int osvgpu_rgba16f_msaa_resolve(const osvgpu_umd_resource_desc *src,
    const uint8_t *input, const osvgpu_umd_resource_desc *dst, uint8_t *output)
{
    struct osvgpu_mip_layout from, to;
    if (!input || !output || !src || src->format != OSVGPU_DXGI_FORMAT_RGBA16_FLOAT ||
        osvgpu_color_msaa_resolve_layout(src, dst, &from, &to))
        return -1;
    const uint32_t count = osvgpu_color_samples(src->flags);
    for (uint32_t y = 0; y < src->height; ++y)
        for (uint32_t x = 0; x < src->width; ++x) {
            uint32_t offsets[8], pixel;
            for (unsigned i = 0; i < count; ++i)
                if (osvgpu_color_msaa_sample_offset(&from, x, y, i, count, &offsets[i])) return -1;
            if (osvgpu_color_msaa_resolve_offset(dst, &to, x, y, 8, &pixel)) return -1;
            for (unsigned c = 0; c < 8; c += 2) {
                uint16_t values[8];
                for (unsigned i = 0; i < count; ++i) {
                    const uint8_t *v = input + offsets[i] + c;
                    values[i] = (uint16_t)(v[0] | ((uint16_t)v[1] << 8));
                }
                const uint16_t resolved = osvgpu_average_fp16_msaa(values, count);
                output[pixel + c] = (uint8_t)resolved;
                output[pixel + c + 1] = (uint8_t)(resolved >> 8);
            }
        }
    return 0;
}

struct osvgpu_rgba8_resolve_region {
    uint32_t src_x, src_y, dst_x, dst_y, width, height;
};

/* Validate the whole backing of each surface and the logical rectangle before
 * any pixels are accessed. The 4x source uses the canonical one-GOB pitch. */
static inline int osvgpu_rgba8_4x_resolve_region_layout(
    uint32_t src_width, uint32_t src_height, uint32_t src_bytes,
    uint32_t dst_width, uint32_t dst_height, uint32_t dst_pitch, uint32_t dst_bytes,
    const struct osvgpu_rgba8_resolve_region *region, struct osvgpu_mip_layout *layout)
{
    if (!region || !region->width || !region->height ||
        region->src_x >= src_width || region->src_y >= src_height ||
        region->dst_x >= dst_width || region->dst_y >= dst_height ||
        region->width > src_width - region->src_x ||
        region->height > src_height - region->src_y ||
        region->width > dst_width - region->dst_x ||
        region->height > dst_height - region->dst_y ||
        (uint64_t)dst_width * 4 > dst_pitch ||
        (uint64_t)(dst_height - 1) * dst_pitch + (uint64_t)dst_width * 4 > dst_bytes ||
        osvgpu_rgba8_4x_layout_make(src_width, src_height, layout) ||
        src_bytes < layout->bytes)
        return -1;
    return 0;
}

/* Reference reduction for disjoint, CPU-owned mappings. The caller must
 * synchronize GPU access before mapping and before the next GPU use. */
static inline int osvgpu_rgba8_4x_resolve_linear_region(
    uint32_t src_width, uint32_t src_height, const uint8_t *src, uint32_t src_bytes,
    uint32_t dst_width, uint32_t dst_height, uint8_t *dst, uint32_t dst_pitch,
    uint32_t dst_bytes, const struct osvgpu_rgba8_resolve_region *region)
{
    struct osvgpu_mip_layout layout;
    if (!src || !dst || osvgpu_rgba8_4x_resolve_region_layout(
        src_width, src_height, src_bytes, dst_width, dst_height, dst_pitch,
        dst_bytes, region, &layout))
        return -1;

    for (uint32_t y = 0; y < region->height; ++y) {
        uint8_t *row = dst + (size_t)(region->dst_y + y) * dst_pitch;
        for (uint32_t x = 0; x < region->width; ++x) {
            unsigned sum[4] = {0};
            for (uint32_t sample = 0; sample < 4; ++sample) {
                uint32_t offset;
                if (osvgpu_rgba8_4x_sample_offset(&layout,
                    region->src_x + x, region->src_y + y, sample, &offset))
                    return -1;
                for (unsigned channel = 0; channel < 4; ++channel)
                    sum[channel] += src[offset + channel];
            }
            uint8_t *pixel = row + (region->dst_x + x) * 4;
            for (unsigned channel = 0; channel < 4; ++channel)
                pixel[channel] = (uint8_t)((sum[channel] + 2) / 4);
        }
    }
    return 0;
}

static inline int osvgpu_rgba8_4x_resolve_linear(uint32_t width, uint32_t height,
    const uint8_t *src, uint32_t src_bytes, uint8_t *dst, uint32_t dst_pitch,
    uint32_t dst_bytes)
{
    const struct osvgpu_rgba8_resolve_region region = {0, 0, 0, 0, width, height};
    return osvgpu_rgba8_4x_resolve_linear_region(width, height, src, src_bytes,
        width, height, dst, dst_pitch, dst_bytes, &region);
}
#endif
