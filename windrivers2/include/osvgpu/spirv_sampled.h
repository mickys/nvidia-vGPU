/* MIT. Sampled images of the SPIR-V graphics profile: the draw packet that
 * binds textures and samplers to the fragment stage. Included at the end of
 * spirv_graphics.h. */
#ifndef OSVGPU_SPIRV_SAMPLED_H
#define OSVGPU_SPIRV_SAMPLED_H

#include <stdint.h>

/* The raster/output packet plus textures and samplers of the fragment stage.
 * Needs OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED. It has attachment-work semantics and
 * always draws. */
#define OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW 43u

/* A typed sampler selector occupies the existing format field. Allocation
 * metadata still determines the entire backing layout. */
#define OSVGPU_SPIRV_TYPED_SAMPLE_BASE 0x31000u
typedef struct osvgpu_spirv_sample_format {
    uint32_t tic, texel_bytes, srgb;
} osvgpu_spirv_sample_format;

static inline osvgpu_spirv_sample_format osvgpu_spirv_expanded_sample_format(uint32_t selector)
{
    switch (selector - OSVGPU_SPIRV_TYPED_SAMPLE_BASE) {
    case 3: return (osvgpu_spirv_sample_format){0x2b1a4912u, 2, 0}; /* VK_FORMAT_B4G4R4A4_UNORM_PACK16 */
    case 4: return (osvgpu_spirv_sample_format){0x74e24915u, 2, 0}; /* VK_FORMAT_R5G6B5_UNORM_PACK16 */
    case 8: return (osvgpu_spirv_sample_format){0x54e24914u, 2, 0}; /* VK_FORMAT_A1R5G5B5_UNORM_PACK16 */
    case 10: return (osvgpu_spirv_sample_format){0x7011249du, 1, 0}; /* VK_FORMAT_R8_SNORM */
    case 16: return (osvgpu_spirv_sample_format){0x70d24918u, 2, 0}; /* VK_FORMAT_R8G8_UNORM */
    case 17: return (osvgpu_spirv_sample_format){0x70d12498u, 2, 0}; /* VK_FORMAT_R8G8_SNORM */
    case 38: return (osvgpu_spirv_sample_format){0x58d12488u, 4, 0}; /* VK_FORMAT_R8G8B8A8_SNORM */
    case 43: return (osvgpu_spirv_sample_format){0x58d24908u, 4, 1}; /* VK_FORMAT_R8G8B8A8_SRGB */
    case 50: return (osvgpu_spirv_sample_format){0x54e24908u, 4, 1}; /* VK_FORMAT_B8G8R8A8_SRGB */
    case 51: return (osvgpu_spirv_sample_format){0x58d24908u, 4, 0}; /* VK_FORMAT_A8B8G8R8_UNORM_PACK32 */
    case 52: return (osvgpu_spirv_sample_format){0x58d12488u, 4, 0}; /* VK_FORMAT_A8B8G8R8_SNORM_PACK32 */
    case 57: return (osvgpu_spirv_sample_format){0x58d24908u, 4, 1}; /* VK_FORMAT_A8B8G8R8_SRGB_PACK32 */
    case 64: return (osvgpu_spirv_sample_format){0x58d24909u, 4, 0}; /* VK_FORMAT_A2B10G10R10_UNORM_PACK32 */
    default: return (osvgpu_spirv_sample_format){0, 0, 0};
    }
}

static inline osvgpu_spirv_sample_format osvgpu_spirv_float_sample_format(uint32_t selector)
{
    switch (selector - OSVGPU_SPIRV_TYPED_SAMPLE_BASE) {
    case 76: return (osvgpu_spirv_sample_format){0x7017ff9bu, 2, 0}; /* VK_FORMAT_R16_SFLOAT */
    case 83: return (osvgpu_spirv_sample_format){0x70d7ff8cu, 4, 0}; /* VK_FORMAT_R16G16_SFLOAT */
    case 97: return (osvgpu_spirv_sample_format){0x58d7ff83u, 8, 0}; /* VK_FORMAT_R16G16B16A16_SFLOAT */
    case 100: return (osvgpu_spirv_sample_format){0x7017ff8fu, 4, 0}; /* VK_FORMAT_R32_SFLOAT */
    case 103: return (osvgpu_spirv_sample_format){0x70d7ff84u, 8, 0}; /* VK_FORMAT_R32G32_SFLOAT */
    case 109: return (osvgpu_spirv_sample_format){0x58d7ff81u, 16, 0}; /* VK_FORMAT_R32G32B32A32_SFLOAT */
    default: return (osvgpu_spirv_sample_format){0, 0, 0};
    }
}

static inline osvgpu_spirv_sample_format osvgpu_spirv_integer_sample_format(uint32_t selector)
{
    switch (selector - OSVGPU_SPIRV_TYPED_SAMPLE_BASE) {
    case 13: return (osvgpu_spirv_sample_format){0x6014921du, 1, 0}; /* VK_FORMAT_R8_UINT */
    case 14: return (osvgpu_spirv_sample_format){0x60136d9du, 1, 0}; /* VK_FORMAT_R8_SINT */
    case 20: return (osvgpu_spirv_sample_format){0x60d49218u, 2, 0}; /* VK_FORMAT_R8G8_UINT */
    case 21: return (osvgpu_spirv_sample_format){0x60d36d98u, 2, 0}; /* VK_FORMAT_R8G8_SINT */
    case 41: return (osvgpu_spirv_sample_format){0x58d49208u, 4, 0}; /* VK_FORMAT_R8G8B8A8_UINT */
    case 42: return (osvgpu_spirv_sample_format){0x58d36d88u, 4, 0}; /* VK_FORMAT_R8G8B8A8_SINT */
    case 55: return (osvgpu_spirv_sample_format){0x58d49208u, 4, 0}; /* VK_FORMAT_A8B8G8R8_UINT_PACK32 */
    case 56: return (osvgpu_spirv_sample_format){0x58d36d88u, 4, 0}; /* VK_FORMAT_A8B8G8R8_SINT_PACK32 */
    case 68: return (osvgpu_spirv_sample_format){0x58d49209u, 4, 0}; /* VK_FORMAT_A2B10G10R10_UINT_PACK32 */
    case 74: return (osvgpu_spirv_sample_format){0x6014921bu, 2, 0}; /* VK_FORMAT_R16_UINT */
    case 75: return (osvgpu_spirv_sample_format){0x60136d9bu, 2, 0}; /* VK_FORMAT_R16_SINT */
    case 81: return (osvgpu_spirv_sample_format){0x60d4920cu, 4, 0}; /* VK_FORMAT_R16G16_UINT */
    case 82: return (osvgpu_spirv_sample_format){0x60d36d8cu, 4, 0}; /* VK_FORMAT_R16G16_SINT */
    case 95: return (osvgpu_spirv_sample_format){0x58d49203u, 8, 0}; /* VK_FORMAT_R16G16B16A16_UINT */
    case 96: return (osvgpu_spirv_sample_format){0x58d36d83u, 8, 0}; /* VK_FORMAT_R16G16B16A16_SINT */
    case 98: return (osvgpu_spirv_sample_format){0x6014920fu, 4, 0}; /* VK_FORMAT_R32_UINT */
    case 99: return (osvgpu_spirv_sample_format){0x60136d8fu, 4, 0}; /* VK_FORMAT_R32_SINT */
    case 101: return (osvgpu_spirv_sample_format){0x60d49204u, 8, 0}; /* VK_FORMAT_R32G32_UINT */
    case 102: return (osvgpu_spirv_sample_format){0x60d36d84u, 8, 0}; /* VK_FORMAT_R32G32_SINT */
    case 107: return (osvgpu_spirv_sample_format){0x58d49201u, 16, 0}; /* VK_FORMAT_R32G32B32A32_UINT */
    case 108: return (osvgpu_spirv_sample_format){0x58d36d81u, 16, 0}; /* VK_FORMAT_R32G32B32A32_SINT */
    default: return (osvgpu_spirv_sample_format){0, 0, 0};
    }
}

static inline osvgpu_spirv_sample_format osvgpu_spirv_packed_float_sample_format(uint32_t selector)
{
    switch (selector - OSVGPU_SPIRV_TYPED_SAMPLE_BASE) {
    case 122: return (osvgpu_spirv_sample_format){0x78d7ffa1u, 4, 0}; /* VK_FORMAT_B10G11R11_UFLOAT_PACK32 */
    case 123: return (osvgpu_spirv_sample_format){0x78d7ffa0u, 4, 0}; /* VK_FORMAT_E5B9G9R9_UFLOAT_PACK32 */
    default: return (osvgpu_spirv_sample_format){0, 0, 0};
    }
}

/* The per-stage sampled image and sampler limits the ICD reports (Vulkan 1.0's
 * required minimums); a draw can use all of them. */
#define OSVGPU_SPIRV_SAMPLED_TEXTURES 16u
#define OSVGPU_SPIRV_SAMPLED_SAMPLERS 16u
/* Color, VS, FS, vertices, optional indices, two constant buffers, textures. */
#define OSVGPU_SPIRV_SAMPLED_MAX_REFS \
    (OSVGPU_SPIRV_UNIFORM_MAX_REFS + OSVGPU_SPIRV_SAMPLED_TEXTURES)

/* Which optional blocks of the embedded output packet apply. A block that does
 * not apply is zero. OUTPUT needs RASTER. */
#define OSVGPU_SPIRV_SAMPLED_RASTER 1u
#define OSVGPU_SPIRV_SAMPLED_OUTPUT 2u
/* D16 is reference four. The reserved word then holds draw.depth_control. */
#define OSVGPU_SPIRV_SAMPLED_D16 4u

/* Where the miniport takes a texture's layout from. */
/* Pitch-linear texels from the start of a buffer allocation: format, width,
 * height and pitch come from the binding. */
#define OSVGPU_SPIRV_TEXTURE_LINEAR 1u
/* The allocation's own image description (osvgpu_texture_header, which takes
 * block-linear mip layouts). The binding repeats its format, width and height
 * and has pitch 0. */
#define OSVGPU_SPIRV_TEXTURE_ALLOCATION 2u
/* A uniform texel buffer over a buffer allocation: width is the texel count,
 * pitch the byte offset of the first texel, height 0, format a DXGI number
 * from the miniport's table in src/draw.c. No sampler reads it. */
#define OSVGPU_SPIRV_TEXTURE_BUFFER 3u
#define OSVGPU_SPIRV_TEXEL_BUFFER_MAX_ELEMENTS 65536u /* maxTexelBufferElements */
#define OSVGPU_SPIRV_TEXEL_BUFFER_ALIGNMENT 16u /* minTexelBufferOffsetAlignment */
#define OSVGPU_SPIRV_TEXTURE_LINEAR_3D 4u
#define OSVGPU_SPIRV_TEXTURE_LINEAR_CUBE 5u

/* A pitch texture header needs a 32-byte aligned address and row pitch. */
#define OSVGPU_SPIRV_TEXTURE_PITCH_ALIGNMENT 32u
#define OSVGPU_SPIRV_TEXTURE_PLANE_ALIGNMENT 512u
static inline uint64_t osvgpu_spirv_texture_plane_bytes(uint64_t bytes)
{
    return (bytes + OSVGPU_SPIRV_TEXTURE_PLANE_ALIGNMENT - 1u) &
        ~(uint64_t)(OSVGPU_SPIRV_TEXTURE_PLANE_ALIGNMENT - 1u);
}
#define OSVGPU_SPIRV_TEXTURE_MAX_DIMENSION 4096u
#define OSVGPU_SPIRV_FORMAT_R8_UNORM 61u /* DXGI_FORMAT_R8_UNORM */

/* Sampler address modes, in the order of the C997 sampler header (value - 1). */
#define OSVGPU_SPIRV_ADDRESS_WRAP 1u
#define OSVGPU_SPIRV_ADDRESS_MIRROR 2u
#define OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE 3u
#define OSVGPU_SPIRV_ADDRESS_BORDER 4u
/* The Vulkan float border colors. */
#define OSVGPU_SPIRV_BORDER_TRANSPARENT_BLACK 0u
#define OSVGPU_SPIRV_BORDER_OPAQUE_BLACK 1u
#define OSVGPU_SPIRV_BORDER_OPAQUE_WHITE 2u

/* One fragment texture. `allocation` is a read reference of the packet and
 * `slot` the compiler's image slot (texture header 128 + slot). */
struct osvgpu_spirv_texture_binding {
    uint32_t allocation, slot, source, format, width, height, pitch, reserved;
};
/* One fragment sampler; `slot` is the compiler's sampler slot (sampler header
 * 16 + slot). LOD values are in 1/256 units; no mip filtering. border_color is
 * 0 unless an address mode is BORDER. */
struct osvgpu_spirv_sampler_binding {
    uint32_t slot, min_linear, mag_linear, address_u, address_v, address_w;
    uint32_t min_lod, max_lod;
    int32_t lod_bias;
    uint32_t border_color;
};
struct osvgpu_spirv_sampled_state {
    uint32_t state, texture_count, sampler_count, reserved;
    struct osvgpu_spirv_texture_binding textures[OSVGPU_SPIRV_SAMPLED_TEXTURES];
    struct osvgpu_spirv_sampler_binding samplers[OSVGPU_SPIRV_SAMPLED_SAMPLERS];
};
/* References: the uniform draw's (draw_refs, then constant buffers), then one
 * or more texture allocations. Every reference after the first texture
 * reference is a texture; color and an enabled D16 write are the only writable references. */
struct osvgpu_wddm_spirv_sampled_draw {
    struct osvgpu_wddm_spirv_output_draw draw;
    struct osvgpu_spirv_sampled_state sampled;
};

#if OSVGPU_SPIRV_OUTPUT_STATE_ENABLED && \
    defined(OSVGPU_INTERNAL_SPIRV_SAMPLED) && OSVGPU_INTERNAL_SPIRV_SAMPLED
#define OSVGPU_SPIRV_SAMPLED_ENABLED 1
#else
#define OSVGPU_SPIRV_SAMPLED_ENABLED 0
#endif

#endif
