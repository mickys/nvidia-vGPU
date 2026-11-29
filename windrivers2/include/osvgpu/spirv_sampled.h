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
 * reference is a texture; the color target is the only write reference. */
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
