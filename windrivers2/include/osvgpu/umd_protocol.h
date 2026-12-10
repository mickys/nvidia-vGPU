#ifndef OSVGPU_UMD_PROTOCOL_H
#define OSVGPU_UMD_PROTOCOL_H

#include <stdint.h>
#include "escape.h"

#define OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING 0x00000004u
#define OSVGPU_UMD_FEATURE3_SPIRV_SPATIAL_TEXTURES 0x00000010u
#define OSVGPU_UMD_FEATURE3_SPIRV_MIP_CHAINS 0x00000400u
#ifndef OSVGPU_INTERNAL_SPIRV_MIP_CHAINS
#define OSVGPU_INTERNAL_SPIRV_MIP_CHAINS 0
#endif
#define OSVGPU_UMD_FEATURE3_FULL_CUBE_BACKING 0x00000080u
#ifndef OSVGPU_INTERNAL_SPIRV_SPATIAL_TEXTURES
#define OSVGPU_INTERNAL_SPIRV_SPATIAL_TEXTURES 0
#endif
/* The miniport renders linear RGBA8 colour targets up to 4096x4096. */
#define OSVGPU_UMD_FEATURE3_LARGE_RENDER_TARGET 0x00800000u

#define OSVGPU_UMD_ADAPTER_INFO_MAGIC 0x4147564fu
#define OSVGPU_UMD_ADAPTER_INFO_VERSION 1u

#ifndef OSVGPU_INTERNAL_DESKTOP_DUPLICATION
#define OSVGPU_INTERNAL_DESKTOP_DUPLICATION 0
#endif

#ifndef OSVGPU_INTERNAL_HDR_SCANOUT
#define OSVGPU_INTERNAL_HDR_SCANOUT 0
#endif

static inline int osvgpu_hdr_scanout_format(uint32_t format)
{
    return OSVGPU_INTERNAL_HDR_SCANOUT &&
        (format == OSVGPU_DXGI_FORMAT_RGB10A2_UNORM ||
         format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT);
}

/* Private single-sample alpha-to-coverage draw commands. */
#define OSVGPU_UMD_FEATURE_ALPHA_COVERAGE_1X 0x08000000u
#ifndef OSVGPU_INTERNAL_ALPHA_COVERAGE_1X
#define OSVGPU_INTERNAL_ALPHA_COVERAGE_1X 0
#endif
#define OSVGPU_UMD_FEATURE_COPY_PAGE 0x00000001u
#define OSVGPU_UMD_FEATURE_DISPLAY_ONLY 0x00000002u
#define OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR 0x00000004u
#define OSVGPU_UMD_FEATURE_TILED_ARRAY 0x00000008u
#define OSVGPU_UMD_FEATURE_ARRAY_SAMPLE 0x00000010u
#define OSVGPU_UMD_FEATURE_PITCH_2D_ANISO_16 0x00000020u
#define OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO 0x00000040u
#define OSVGPU_UMD_FEATURE_BC3_SAMPLE 0x00000080u
#define OSVGPU_UMD_FEATURE_TILED_BC3 0x00000100u
#define OSVGPU_UMD_FEATURE_BC3_MIP_SAMPLE 0x00000200u
#define OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE 0x00000400u
#define OSVGPU_UMD_FEATURE_RG32_FLOAT 0x00000800u
#define OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE 0x00001000u
#define OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE 0x00002000u
/* Sampler prerequisite only. It does not enable RG32F array draws. */
#define OSVGPU_UMD_FEATURE_SCENE_SAMPLER 0x00008000u
#define OSVGPU_UMD_FEATURE_RG32_SCENE_DRAW 0x02000000u
#define OSVGPU_UMD_FEATURE_BC3_SCENE_DRAW 0x04000000u
#ifndef OSVGPU_INTERNAL_BC3_SCENE_DRAW
#define OSVGPU_INTERNAL_BC3_SCENE_DRAW 0
#endif
#define OSVGPU_BC3_SCENE_DRAW_BUILD \
    (OSVGPU_RG32_SCENE_DRAW_BUILD && OSVGPU_INTERNAL_BC3_SRGB_DRAW && \
     OSVGPU_INTERNAL_BC3_SCENE_DRAW)
#ifndef OSVGPU_INTERNAL_RG32_SCENE_DRAW
#define OSVGPU_INTERNAL_RG32_SCENE_DRAW 0
#endif
#define OSVGPU_RG32_SCENE_DRAW_BUILD \
    (OSVGPU_SCENE_SAMPLER_BUILD && OSVGPU_INTERNAL_RG32_SCENE_DRAW)
#define OSVGPU_SCENE_SAMPLER_BUILD (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE && OSVGPU_INTERNAL_RG32_ARRAY_STORAGE)
#ifndef OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV
#define OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV 0
#endif
#ifndef OSVGPU_INTERNAL_BC1_SRGB_SAMPLE
#define OSVGPU_INTERNAL_BC1_SRGB_SAMPLE 0
#endif
#define OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE 0x00004000u
#define OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE 0x00010000u
#define OSVGPU_UMD_FEATURE_BC3_SRGB_DRAW 0x00020000u
#define OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS 0x00040000u
/* Private PLAN4 geometry packet and regular GPU-backed program allocations. */
#define OSVGPU_UMD_FEATURE_GEOMETRY_DRAW 0x20000000u
#define OSVGPU_UMD_FEATURE_SPIRV_SUBMIT 0x40000000u
#define OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY 0x80000000u
#ifndef OSVGPU_INTERNAL_SPIRV_SUBMIT
#define OSVGPU_INTERNAL_SPIRV_SUBMIT 0
#endif
#define OSVGPU_UMD_FEATURE_TILED_BC1_SRGB 0x00080000u
#define OSVGPU_UMD_FEATURE_BC1_PITCH_ANISO 0x00100000u
/* Private typed BGRA sRGB array storage and views. */
#define OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY 0x00800000u
#define OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY_SAMPLE 0x01000000u
#ifndef OSVGPU_INTERNAL_BGRA_SRGB_ARRAY_SAMPLE
#define OSVGPU_INTERNAL_BGRA_SRGB_ARRAY_SAMPLE 0
#endif
#define OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD \
    (OSVGPU_INTERNAL_BGRA_SRGB_ARRAY && OSVGPU_INTERNAL_BGRA_SRGB_ARRAY_SAMPLE)
#ifndef OSVGPU_INTERNAL_BGRA_SRGB_ARRAY
#define OSVGPU_INTERNAL_BGRA_SRGB_ARRAY 0
#endif
#ifndef OSVGPU_INTERNAL_BC1_PITCH_ANISO
#define OSVGPU_INTERNAL_BC1_PITCH_ANISO 0
#endif
#define OSVGPU_BC1_PITCH_ANISO_BUILD \
    (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE && OSVGPU_INTERNAL_BC1_PITCH_ANISO)
/* Private stock horizontal RG32F blur packet only. */
#define OSVGPU_UMD_FEATURE_RG32_HORIZONTAL_BLUR 0x00200000u
#define OSVGPU_UMD_FEATURE_RG32_VERTICAL_BLUR 0x00400000u
#ifndef OSVGPU_INTERNAL_RG32_VERTICAL_BLUR
#define OSVGPU_INTERNAL_RG32_VERTICAL_BLUR 0
#endif
#ifndef OSVGPU_INTERNAL_RG32_HORIZONTAL_BLUR
#define OSVGPU_INTERNAL_RG32_HORIZONTAL_BLUR 0
#endif
#define OSVGPU_RG32_HORIZONTAL_BLUR_BUILD \
    (OSVGPU_INTERNAL_RG32_ARRAY_STORAGE && OSVGPU_INTERNAL_RG32_HORIZONTAL_BLUR)
#define OSVGPU_RG32_VERTICAL_BLUR_BUILD \
    (OSVGPU_RG32_HORIZONTAL_BLUR_BUILD && OSVGPU_INTERNAL_RG32_VERTICAL_BLUR)
#ifndef OSVGPU_INTERNAL_BC1_SRGB_MIP_SAMPLE
#define OSVGPU_INTERNAL_BC1_SRGB_MIP_SAMPLE 0
#endif
#define OSVGPU_BC1_MIP_SAMPLE_BUILD \
    (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE && OSVGPU_INTERNAL_BC1_SRGB_MIP_SAMPLE)
#ifndef OSVGPU_INTERNAL_BC3_SRGB_DRAW
#define OSVGPU_INTERNAL_BC3_SRGB_DRAW 0
#endif
#ifndef OSVGPU_INTERNAL_FP16_CUBE_STORAGE
#define OSVGPU_INTERNAL_FP16_CUBE_STORAGE 0
#endif
#ifndef OSVGPU_INTERNAL_RG32_ARRAY_STORAGE
#define OSVGPU_INTERNAL_RG32_ARRAY_STORAGE 0
#endif
#ifndef OSVGPU_INTERNAL_BC3_MIP_SAMPLE
#define OSVGPU_INTERNAL_BC3_MIP_SAMPLE 0
#endif
#ifndef OSVGPU_INTERNAL_BC3_SAMPLE
#define OSVGPU_INTERNAL_BC3_SAMPLE 0
#endif
#define OSVGPU_UMD_RESOURCE_MAGIC 0x5256474fu
#define OSVGPU_UMD_RESOURCE_VERSION 1u
#define OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION 2u
#define OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION 3u
#define OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION 4u
/* D3D12 upload buffer with existing write-combined process pages. */
#define OSVGPU_UMD_RESOURCE_WRITE_COMBINE_VERSION 5u
/* D3D10 texture dimension bound; the independent allocation byte cap applies. */
#define OSVGPU_UMD_MAX_TEXTURE_DIMENSION 8192u
#define OSVGPU_UMD_ROW_ALIGNMENT 256u
/* Byte-addressed backing; width/pitch are bytes, height is one, format UNKNOWN. */
#define OSVGPU_UMD_RESOURCE_BUFFER 1u
/* Tiled color, with mip count encoded in bits8..11. Existing linear
 * and buffer metadata and packet sizes remain unchanged. Unknown bits fail
 * validation; the count is checked against dimensions and backing size. */
#define OSVGPU_UMD_RESOURCE_TILED_MIPS 2u
#define OSVGPU_UMD_RESOURCE_DEPTH 4u
/* Typed 2x2 depth backing, four samples at quality zero, one mip/layer. */
#define OSVGPU_UMD_RESOURCE_DEPTH_4X 0x1000u
#define OSVGPU_UMD_RESOURCE_D24S8_4X OSVGPU_UMD_RESOURCE_DEPTH_4X
/* Typed RGBA8, one level and layer, 4 samples at quality index zero. */
#define OSVGPU_UMD_RESOURCE_RGBA8_4X 8u
#define OSVGPU_UMD_RESOURCE_COLOR_8X 0x00400000u
#define OSVGPU_UMD_RESOURCE_DEPTH_8X 0x00800000u
static inline uint32_t osvgpu_color_samples(uint32_t flags)
{
    return flags == OSVGPU_UMD_RESOURCE_COLOR_8X ? 8u :
        flags == OSVGPU_UMD_RESOURCE_RGBA8_4X ? 4u : 1u;
}
static inline uint32_t osvgpu_depth_samples(uint32_t flags)
{
    return flags == OSVGPU_UMD_RESOURCE_DEPTH_8X ? 8u :
        flags == OSVGPU_UMD_RESOURCE_DEPTH_4X ? 4u : 1u;
}
static inline uint32_t osvgpu_msaa_width_scale(uint32_t samples)
{
    return samples == 8 ? 4u : samples == 4 ? 2u : 1u;
}
static inline uint32_t osvgpu_msaa_height_scale(uint32_t samples)
{
    return samples > 1 ? 2u : 1u;
}
static inline uint32_t osvgpu_c997_msaa_mode(uint32_t samples)
{
    return samples == 8 ? 4u : samples == 4 ? 2u : 0u; /* 4X2_D3D, 2X2, 1X1 */
}
#ifndef OSVGPU_INTERNAL_RGBA8_4X
#define OSVGPU_INTERNAL_RGBA8_4X 0
#endif
#ifndef OSVGPU_INTERNAL_D3D_MSAA_EXTENDED
#define OSVGPU_INTERNAL_D3D_MSAA_EXTENDED 0
#endif
/* The colour formats a 4x render target may have: RGBA8, and BGRA8 in a build
 * with the 4x qualification switch (card #140). The Vulkan 4x paths and the
 * GPU resolve command keep their own RGBA8 checks. */
static inline int osvgpu_4x_color_format(uint32_t format)
{
    return format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        (OSVGPU_INTERNAL_RGBA8_4X && format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM) ||
        (OSVGPU_INTERNAL_D3D_MSAA_EXTENDED && format == OSVGPU_DXGI_FORMAT_RGBA16_FLOAT);
}
#define OSVGPU_DXGI_FORMAT_D32_FLOAT_S8X24_UINT 20u
#define OSVGPU_DXGI_FORMAT_D32_FLOAT 40u
#define OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT 45u
#define OSVGPU_DXGI_FORMAT_D16_UNORM 55u
#define OSVGPU_UMD_RESOURCE_MIP_SHIFT 8u
#define OSVGPU_UMD_RESOURCE_MIP_MASK 0x0f00u
/* Version 3 is private one-GOB array backing. Bits 16..21 store the
 * layer count and the mip field keeps its version 1 meaning. */
#define OSVGPU_UMD_RESOURCE_TILED_ARRAY 16u
/* Private pitch-linear BC3 backing. sRGB is typed and limited to one mip. */
#define OSVGPU_UMD_RESOURCE_LINEAR_BC3 32u
/* Private Ada block-linear BC3 backing with two or more mips. */
#define OSVGPU_UMD_RESOURCE_TILED_BC3 64u
/* Private pitch-linear BC1 sRGB backing. Sampling is limited to one mip. */
#define OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB 128u
/* Private Ada block-linear BC1 sRGB storage, two or more mips. */
#define OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB 0x2000u
/* Typed, single-layer block-linear BC texture. The mip field gives its levels. */
#define OSVGPU_UMD_RESOURCE_TILED_BC 0x8000u
#define OSVGPU_UMD_RESOURCE_TILED_BC_MASK (OSVGPU_UMD_RESOURCE_TILED_BC | \
    OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB | OSVGPU_UMD_RESOURCE_TILED_BC3)
#define OSVGPU_UMD_RESOURCE_BC_MASK (OSVGPU_UMD_RESOURCE_TILED_BC_MASK | \
    OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | OSVGPU_UMD_RESOURCE_LINEAR_BC3)
#ifndef OSVGPU_INTERNAL_TYPED_BC
#define OSVGPU_INTERNAL_TYPED_BC 0
#endif
#define OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D 0x4000u
#define OSVGPU_UMD_FEATURE_TILED_RGBA32_1D 0x10000000u
#ifndef OSVGPU_INTERNAL_TILED_RGBA32_1D
#define OSVGPU_INTERNAL_TILED_RGBA32_1D 0
#endif
#define OSVGPU_DXGI_FORMAT_BC1_UNORM 71u
#define OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB 72u
#define OSVGPU_DXGI_FORMAT_BC2_UNORM 74u
#define OSVGPU_DXGI_FORMAT_BC2_UNORM_SRGB 75u
#define OSVGPU_DXGI_FORMAT_BC3_UNORM 77u
#define OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB 78u
#define OSVGPU_DXGI_FORMAT_BC4_UNORM 80u
#define OSVGPU_DXGI_FORMAT_BC4_SNORM 81u
#define OSVGPU_DXGI_FORMAT_BC5_UNORM 83u
#define OSVGPU_DXGI_FORMAT_BC5_SNORM 84u
#define OSVGPU_DXGI_FORMAT_BC6H_UF16 95u
#define OSVGPU_DXGI_FORMAT_BC6H_SF16 96u
#define OSVGPU_DXGI_FORMAT_BC7_UNORM 98u
#define OSVGPU_DXGI_FORMAT_BC7_UNORM_SRGB 99u
#define OSVGPU_UMD_RESOURCE_LAYER_SHIFT 16u
#define OSVGPU_UMD_RESOURCE_LAYER_MASK 0x003f0000u
#define OSVGPU_UMD_MAX_ARRAY_SUBRESOURCES 32u
#define OSVGPU_UMD_MAX_LINEAR_ARRAY_LAYERS 256u

static inline uint32_t osvgpu_umd_mip_count(uint32_t flags)
{
    return (flags & OSVGPU_UMD_RESOURCE_MIP_MASK) >> OSVGPU_UMD_RESOURCE_MIP_SHIFT;
}

static inline uint32_t osvgpu_umd_layer_count(uint32_t flags)
{
    return (flags & OSVGPU_UMD_RESOURCE_LAYER_MASK) >> OSVGPU_UMD_RESOURCE_LAYER_SHIFT;
}

#define OSVGPU_WDDM_COMMAND_MAGIC 0x4347564fu
#define OSVGPU_WDDM_COMMAND_VERSION 1u
#define OSVGPU_WDDM_COMMAND_CLEAR_TARGET 1u
#define OSVGPU_WDDM_COMMAND_CLEAR_DEPTH 11u
#define OSVGPU_WDDM_COMMAND_COPY_COLOR 12u
#define OSVGPU_WDDM_COMMAND_COPY_BUFFER 18u
#define OSVGPU_WDDM_COMMAND_FILL_RECT 19u
#define OSVGPU_WDDM_COMMAND_UPLOAD_D16 40u
#define OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR 41u
/* osvgpu_wddm_level_copy (OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY). */
#define OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL 51u
#ifndef OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR
#define OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR 0
#endif
#define OSVGPU_WDDM_COMMAND_READBACK_D16 36u

/* Upload slots: buffer read, D16 image write. Readback uses the same
 * payload with slots D16 image read, buffer write. */
typedef struct osvgpu_wddm_d16_upload {
    uint32_t magic, version, size, operation;
    uint32_t buffer_offset_bytes, buffer_row_pitch_bytes;
    uint32_t image_x, image_y, width, height;
} osvgpu_wddm_d16_upload;
typedef osvgpu_wddm_d16_upload osvgpu_wddm_d16_readback;
#define OSVGPU_VULKAN_COPY_PAGE_BYTES 4096u
/* Bytes the Vulkan ICD puts in one COPY_BUFFER packet; longer transfers are
 * split. Every miniport accepts it. The miniport's own limit stays
 * OSVGPU_TWOD_BYTE_COPY_MAX (wire.h, 65472), which ICDs up to 2026.11.27.357
 * send. */
#define OSVGPU_VULKAN_COPY_CHUNK_BYTES 65280u

typedef struct osvgpu_wddm_buffer_copy {
    uint32_t magic, version, size, operation;
    uint32_t source_offset, destination_offset, bytes;
} osvgpu_wddm_buffer_copy;
typedef struct osvgpu_wddm_color_copy {
    uint32_t magic, version, size, operation;
    uint32_t source_x, source_y, destination_x, destination_y, width, height;
} osvgpu_wddm_color_copy;
/* COPY_COLOR from a pitch-linear surface into one level of a block-linear RGBA8
 * or BGRA8 mip chain of the same channel order, or such a tiled array. The
 * allocation list is COPY_COLOR's; copy.size is the size of this structure and
 * the destination rectangle is in the level's texels. destination_level is the
 * D3D subresource for an array and the mip level otherwise. */
typedef struct osvgpu_wddm_level_copy {
    osvgpu_wddm_color_copy copy;
    uint32_t destination_level;
} osvgpu_wddm_level_copy;

/* #147 diagnostic trial receipt. This is a registry record, separate from the
 * render protocol. Keep the probe's rectangle within one upload-ring surface. */
#ifndef OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE
#define OSVGPU_INTERNAL_LEVEL_ZERO_UPLOAD_TRACE 0
#endif
#define OSVGPU_LEVEL_ZERO_TRACE_WIDTH 320u
#define OSVGPU_LEVEL_ZERO_TRACE_HEIGHT 240u
#define OSVGPU_LEVEL_ZERO_TRACE_VALUE L"LevelZeroUploadRenderTrace"
#define OSVGPU_LEVEL_ZERO_TRACE_VERSION 2u
#define OSVGPU_LEVEL_ZERO_ROUTE_RING 1u
#define OSVGPU_LEVEL_ZERO_ROUTE_LOCK 2u
#define OSVGPU_LEVEL_ZERO_ROUTE_OWNED 3u
typedef struct osvgpu_level_zero_branch {
    uint32_t sequence, format, direct_upload, route, status, trace_status;
} osvgpu_level_zero_branch;
typedef struct osvgpu_level_zero_copy {
    osvgpu_wddm_level_copy level;
    uint32_t sequence, probe_pid;
} osvgpu_level_zero_copy;
typedef struct osvgpu_level_zero_render_trace {
    uint64_t utc_100ns;
    uint32_t version, pid, tid, operation, level, format, x, y, width, height;
    uint32_t sequence, probe_pid;
} osvgpu_level_zero_render_trace;
/* COPY_COLOR_LEVEL whose source is one smaller level of a linear BGRA8 mip
 * chain (OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE, card #296): level.copy.size
 * is the size of this structure, source_level is 1 or more, and the source
 * rectangle is in that level's texels. The level's place is the miniport's to
 * work out (osvgpu_linear_level_make); the packet names no offset. */
typedef struct osvgpu_wddm_level_source_copy {
    osvgpu_wddm_level_copy level;
    uint32_t source_level;
} osvgpu_wddm_level_source_copy;
typedef struct osvgpu_wddm_rect_fill {
    uint32_t magic, version, size, operation;
    uint32_t left, top, right, bottom, color;
} osvgpu_wddm_rect_fill;

/* Depth clear uses rgba[0] for float bits, rgba[1] for stencil and
 * rgba[2] for aspects. An aspect word of zero denotes the legacy depth clear. */
#define OSVGPU_CLEAR_DEPTH_ASPECT 1u
#define OSVGPU_CLEAR_STENCIL_ASPECT 2u

/* UMD to KMD allocation metadata for the initial linear 2D resource path.
 * size is sizeof(this descriptor); allocation_bytes is the pinned backing
 * size. user_address must name page-aligned, user-mode backing. The KMD fills
 * gpu_virtual_address when the allocation is opened by the runtime.
 */
#define OSVGPU_WDDM_PRIMARY_MAGIC 0x5047564fu
#define OSVGPU_WDDM_PRIMARY_VERSION 1u
#define OSVGPU_WDDM_STANDARD_MAGIC 0x5347564fu

/* Allocation-private layout shared by standard surfaces and their openers. */
typedef struct osvgpu_umd_standard_desc {
    uint32_t magic, version, size, width, height, pitch, format;
    uint32_t allocation_bytes;
    uint64_t gpu_virtual_address;
} osvgpu_umd_standard_desc;

typedef struct osvgpu_umd_resource_desc {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t format;
    uint32_t flags;
    uint32_t allocation_bytes;
    /* V2 carries the sRGB or typeless format of shared RGBA8 storage.
     * V4 carries tiled volume depth. Other versions require zero. */
    uint32_t shared_format;
    uint64_t user_address;
    uint64_t gpu_virtual_address;
} osvgpu_umd_resource_desc;

static inline int osvgpu_umd_resource_version_valid(const osvgpu_umd_resource_desc *desc)
{
    if (desc->version == OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION)
        return desc->shared_format == 0 &&
            (desc->flags & OSVGPU_UMD_RESOURCE_TILED_ARRAY);
    if (desc->flags & (OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_LAYER_MASK))
        return 0;
    if (desc->version == OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION)
        return OSVGPU_INTERNAL_SPIRV_MIP_CHAINS && desc->shared_format &&
            (desc->flags & ~OSVGPU_UMD_RESOURCE_MIP_MASK) == OSVGPU_UMD_RESOURCE_TILED_MIPS;
    if (desc->version == OSVGPU_UMD_RESOURCE_VERSION)
        return desc->shared_format == 0;
    return desc->version == OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION &&
        OSVGPU_ESCAPE_FORMAT_IS_RGBA8(desc->format) && desc->shared_format != 0 &&
        desc->shared_format != desc->format &&
        osvgpu_rgba8_storage_format(desc->shared_format) == desc->format;
}

#if defined(__cplusplus)
static_assert(sizeof(osvgpu_umd_resource_desc) == 56,
              "UMD resource allocation ABI");
#else
_Static_assert(sizeof(osvgpu_umd_resource_desc) == 56,
               "UMD resource allocation ABI");
#endif

#define OSVGPU_UMD_FEATURE3_VERTEX_INDEX_DRAW 0x00000100u
/* Linear, section-backed RGBA16F shared resources. */
#define OSVGPU_UMD_FEATURE4_TYPED_BC 0x00000002u
#define OSVGPU_UMD_FEATURE4_D3D_MSAA_EXTENDED 0x00000004u
#define OSVGPU_UMD_FEATURE4_SHARED_RGBA16F 0x00000001u
#define OSVGPU_UMD_FEATURE4_D3D11_COMPUTE 0x00000008u
#ifndef OSVGPU_INTERNAL_WGC_SHARED_RGBA16F
#define OSVGPU_INTERNAL_WGC_SHARED_RGBA16F 0
#endif

#define OSVGPU_UMD_FEATURE3_OPTIMAL_RGBA8_TARGET 0x00000200u
#define OSVGPU_UMD_FEATURE3_OPTIMAL_16BIT_TARGET 0x00002000u
#define OSVGPU_UMD_FEATURE3_OPTIMAL_32BIT_TARGET 0x00004000u
#define OSVGPU_UMD_FEATURE3_OPTIMAL_PACKED_TARGET 0x00008000u

#define OSVGPU_UMD_FEATURE3_EXPANDED_SAMPLED 0x00040000u
#define OSVGPU_UMD_FEATURE3_FLOAT_SAMPLED 0x00080000u
#define OSVGPU_UMD_FEATURE3_INTEGER_SAMPLED 0x00200000u
#define OSVGPU_UMD_FEATURE3_PACKED_FLOAT_SAMPLED 0x00400000u

typedef struct osvgpu_umd_adapter_info {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t device_id;
    uint32_t features;
    uint32_t reserved; /* Second capability word. */
    uint32_t features3; /* Third capability word. */
} osvgpu_umd_adapter_info;

/* Optional 32-byte reply. Older readers keep requesting the 24/28-byte ABI. */
typedef struct osvgpu_umd_adapter_info_extended {
    osvgpu_umd_adapter_info base;
    uint32_t features4;
} osvgpu_umd_adapter_info_extended;

/* The record has two forms, both version 1. The base form is the 24 bytes
 * before features3, with size 24: a miniport built before that field writes
 * it, and the current miniport returns it to a caller that asks for 24 bytes.
 * A caller that asks for 28 bytes or more gets the full record, size 28. */
#define OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES 24u

/* For a reader that queried sizeof(osvgpu_umd_adapter_info) bytes. Returns
 * nonzero if the record has one of the two sizes. In the base form nothing
 * wrote features3, so it is set to zero here. */
static inline int osvgpu_umd_adapter_info_check_size(osvgpu_umd_adapter_info *info)
{
    if (info->size == OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES) {
        info->features3 = 0u;
        return 1;
    }
    return info->size == sizeof(*info);
}
/* Feature word 3. */
#define OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE 0x00000008u
#define OSVGPU_UMD_FEATURE3_GENERAL_DISPATCH_BASE 0x00100000u
#define OSVGPU_UMD_FEATURE3_COMPUTE_STORAGE_IMAGE 0x00001000u
#define OSVGPU_UMD_FEATURE3_COMPUTE_IMAGE_ATOMICS 0x00020000u
/* Feature word 2: copy pitch uses bit 0, compute store reserves bit 1. */
#define OSVGPU_UMD_FEATURE2_SPIRV_INDEXED 4u
#define OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED 8u
#define OSVGPU_UMD_FEATURE2_SPIRV_INSTANCING 0x00400000u
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_INSTANCING 0x02000000u
#define OSVGPU_UMD_FEATURE2_SHADER_DRAW_PARAMETERS 0x80000000u
#define OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK 16u
#define OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM 64u
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW 256u
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_UNIFORM_DRAW 4096u
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT 2048u
/* Reserved for qualified D16 upload ordering, lifetime and visibility.
 * The experimental miniport opcode alone does not advertise this bit. */
#define OSVGPU_UMD_FEATURE2_D16_UPLOAD 8192u
/* D16 readback layout and visibility. Set by miniports built with
 * OSVGPU_INTERNAL_D16_READBACK=1, together with the depth draw bit. */
#define OSVGPU_UMD_FEATURE2_D16_READBACK 16384u

/* Cull mode, front face, triangle list/strip/fan and a vertex buffer offset:
 * OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW. */
#define OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE 0x00000200u
/* Primitive restart, polygon mode and colour blend:
 * OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW. */
#define OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE 0x00000400u
/* The existing SPIR-V indexed packet accepts element_bytes == 1. */
#define OSVGPU_UMD_FEATURE2_SPIRV_UINT8_INDEX 0x04000000u
#ifndef OSVGPU_INTERNAL_SPIRV_UINT8_INDEX
#define OSVGPU_INTERNAL_SPIRV_UINT8_INDEX 0
#endif

/* The output-state packet can restart indexed triangle lists. */
#define OSVGPU_UMD_FEATURE2_SPIRV_LIST_RESTART 0x08000000u
#ifndef OSVGPU_INTERNAL_SPIRV_LIST_RESTART
#define OSVGPU_INTERNAL_SPIRV_LIST_RESTART 0
#endif

/* Draw-state stride flags can disable depth clipping. */
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_ENABLE 0x10000000u
#ifndef OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_ENABLE
#define OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_ENABLE 0
#endif

/* Draw-state stride flags can select the negative-one-to-one clip volume. */
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_CONTROL 0x20000000u
#ifndef OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_CONTROL
#define OSVGPU_INTERNAL_SPIRV_DEPTH_CLIP_CONTROL 0
#endif
/* Fragment textures and samplers (draw operation 43). */
#define OSVGPU_UMD_FEATURE2_SAMPLED_D16 0x00020000u
#define OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED 0x00100000u

/* Depth bias on the D16 draw: OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW. */
#define OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_BIAS 0x00040000u
#define OSVGPU_UMD_FEATURE2_VULKAN_OCCLUSION 0x00080000u
/* In features3. COPY_COLOR takes any two supported pitch-linear surfaces whose
 * GPU address ranges do not overlap, including matching R8 or A8 copies through
 * NV902D Y8. Without the bit it takes two only as two different flip primaries. */
#define OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY 0x01000000u
/* In features3. COPY_COLOR takes matching pitch-linear A8 through NV902D Y8.
 * This is advertised only by a miniport that implements it, independently of
 * LINEAR_COLOR_COPY, which older miniports advertise without A8 support. */
#define OSVGPU_UMD_FEATURE3_A8_COLOR_COPY 0x80000000u
/* In features3. The miniport takes OSVGPU_WDDM_COMMAND_COPY_COLOR_LEVEL. */
#define OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY 0x04000000u
/* In features3. COPY_COLOR also writes a pitch-linear BGRX8 texture (UNORM or
 * sRGB, no layout flag, no primary or standard allocation) from a pitch-linear
 * B8G8R8A8_UNORM surface, byte for byte. */
#define OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY 0x08000000u
/* A textured draw's view may name one smaller level of a linear BGRA8 mip chain
 * (OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, texture.h). */
#define OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW 0x10000000u
/* In features3. COPY_COLOR_LEVEL also writes a level of a block-linear
 * B8G8R8X8_UNORM mip chain (no array layers, no primary or standard
 * allocation) from a pitch-linear B8G8R8A8_UNORM surface, byte for byte. */
#define OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY 0x20000000u
/* In features3. The miniport takes osvgpu_wddm_level_source_copy: set in a
 * build with the D3D9 switch. */
#define OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE 0x40000000u
/* In features3. The miniport accepts OSVGPU_WDDM_COMMAND_TIMESTAMP: set in a
 * build with the D3D9 switch or with the Vulkan timestamp trial. Bit 0x01000000
 * is LINEAR_COLOR_COPY on main, so this takes the free bit 0x00010000. */
#define OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET 0x00010000u
/* In features3. The miniport accepts OSVGPU_WDDM_COMMAND_COUNTED_DRAW, the
 * draw of a Direct3D occlusion query. */
#define OSVGPU_UMD_FEATURE3_COUNTED_DRAW 0x02000000u
/* The alpha-coverage draw flag also accepts RGBA8 4x render targets. */
#define OSVGPU_UMD_FEATURE3_ALPHA_COVERAGE_4X 0x00000800u
#ifndef OSVGPU_INTERNAL_D3D9_HAL
#define OSVGPU_INTERNAL_D3D9_HAL 0
#endif
#ifndef OSVGPU_INTERNAL_D3D_QUERIES
#define OSVGPU_INTERNAL_D3D_QUERIES 0
#endif
#define OSVGPU_COUNTED_DRAW_ENABLED (OSVGPU_INTERNAL_D3D9_HAL || OSVGPU_INTERNAL_D3D_QUERIES)
/* For #if only: the miniport builds with the packet. */
#define OSVGPU_TIMESTAMP_PACKET_ENABLED (OSVGPU_COUNTED_DRAW_ENABLED || \
    (OSVGPU_INTERNAL_VULKAN_TIMESTAMP && OSVGPU_INTERNAL_SPIRV_SUBMIT))
/* In features3. GPU timestamps for Vulkan: OSVGPU_WDDM_COMMAND_TIMESTAMP. */
#define OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP 0x00000001u
#ifndef OSVGPU_INTERNAL_VULKAN_TIMESTAMP
#define OSVGPU_INTERNAL_VULKAN_TIMESTAMP 0
#endif
#ifndef OSVGPU_INTERNAL_VULKAN_OCCLUSION
#define OSVGPU_INTERNAL_VULKAN_OCCLUSION 0
#endif

/* In reserved. COPY_BUFFER surfaces use 128-byte aligned bases and pitches.
 * Zero on 2026.11.27.357 and earlier, whose 64-byte geometry stops Windows
 * for some offsets and lengths; see osvgpu_vulkan_wddm.hpp. */
#define OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 0x00000001u

#define OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY 0x00200000u
#define OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT 0x00800000u
#define OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS 0x01000000u
#define OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED 0x40000000u
#ifndef OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED
#define OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED 0
#endif
#ifndef OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS
#define OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS 0
#endif
#ifndef OSVGPU_INTERNAL_VULKAN_OPTIMAL_BLIT
#define OSVGPU_INTERNAL_VULKAN_OPTIMAL_BLIT 0
#endif

#define OSVGPU_UMD_FEATURE3_D16_MSAA4 0x00000002u
#define OSVGPU_UMD_FEATURE3_D24S8 0x00000040u
#ifndef OSVGPU_INTERNAL_D24S8
#define OSVGPU_INTERNAL_D24S8 0
#endif
#ifndef OSVGPU_INTERNAL_D16_MSAA4
#define OSVGPU_INTERNAL_D16_MSAA4 0
#endif
/* 4x RGBA8 colour render targets and the RGBA8 4x resolve command. */
#define OSVGPU_UMD_FEATURE3_RGBA8_MSAA4 0x00000020u
#ifndef OSVGPU_INTERNAL_RGBA8_MSAA4
#define OSVGPU_INTERNAL_RGBA8_MSAA4 0
#endif

#define OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE 0x00000002u
#define OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_GRID 0x00000020u
#define OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STATIC_STORE 0x00000080u
#define OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES 0x00008000u
#define OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_SUBGROUP 0x00010000u
#ifndef OSVGPU_INTERNAL_SUBGROUP_BASIC
#define OSVGPU_INTERNAL_SUBGROUP_BASIC 0
#endif

/* Bounded WDDM command stream accepted by DxgkDdiRender. Allocation identity
 * travels in the WDDM allocation list; user mode never supplies a GPU VA. */
typedef struct osvgpu_wddm_command {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t operation;
    uint32_t allocation_index;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t format;
    uint32_t reserved; /* CLEAR_TARGET: RG32F array slice plus one, otherwise zero. */
    uint32_t rgba[4];
} osvgpu_wddm_command;

#if defined(__cplusplus)
static_assert(sizeof(osvgpu_wddm_command) == 56,
              "WDDM user command ABI");
#else
_Static_assert(sizeof(osvgpu_wddm_command) == 56,
               "WDDM user command ABI");
#endif

#if defined(__cplusplus)
static_assert(sizeof(osvgpu_umd_adapter_info) == 28,
              "UMD adapter info ABI");
#else
_Static_assert(sizeof(osvgpu_umd_adapter_info) == 28,
               "UMD adapter info ABI");
#endif

#endif
