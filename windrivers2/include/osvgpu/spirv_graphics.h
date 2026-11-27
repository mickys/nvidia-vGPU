#ifndef OSVGPU_SPIRV_GRAPHICS_H
#define OSVGPU_SPIRV_GRAPHICS_H
#include "osvgpu/compiler.h"
#include "osvgpu/draw.h"

/* Positive-height Vulkan viewport, encoded as IEEE754 bits. Use scales
 * (width/2, height/2, 1) and offsets
 * (x+width/2, y+height/2, 0), for the full [0,1] depth range.
 * Scissor contains left, top, exclusive right, exclusive bottom. */
struct osvgpu_spirv_draw {
    uint32_t scale[3], offset[3];
    int32_t scissor[4];
    uint32_t first_vertex, vertex_count;
    uint32_t stride, vertex_offsets[16];
};

/* Private scheduler packet. Allocation ordinals are implicit and addresses
 * come exclusively from the scheduler allocation list. */
#define OSVGPU_WDDM_COMMAND_SPIRV_DRAW 17u
struct osvgpu_wddm_spirv_draw {
    uint32_t magic, version, size, operation;
    uint32_t vertex_bytes, fragment_bytes, vertex_gprs, fragment_gprs;
    uint32_t vertex_inputs, vertex_outputs, fragment_inputs;
    struct osvgpu_spirv_draw state;
};

/* Vulkan supplies the clear color. A zero vertex count encodes a clear-only
 * pass with only the color allocation. The original D3D packet stays intact. */
#define OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS 21u
#if defined(OSVGPU_INTERNAL_SPIRV_SUBMIT) && OSVGPU_INTERNAL_SPIRV_SUBMIT && \
    defined(OSVGPU_INTERNAL_VULKAN_BUFFER_COPY) && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY
#define OSVGPU_SPIRV_RENDER_PASS_ENABLED 1
#else
#define OSVGPU_SPIRV_RENDER_PASS_ENABLED 0
#endif
struct osvgpu_wddm_spirv_render_pass {
    struct osvgpu_wddm_spirv_draw draw;
    uint32_t rgba[4];
};

int osvgpu_encode_c997_spirv_submission(const struct osvgpu_wddm_spirv_draw *,
    size_t bytes, const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint64_t write_mask, uint32_t *push, size_t capacity, size_t *written);

/* Internal command builder for one nonindexed triangle-list draw to a
 * single-sample, pitch-linear RGBA8 UNORM attachment. Vertex inputs are
 * vec4 float32 from one binding, with offsets indexed by shader location.
 * Supply trusted, resolved allocations in order: color, VS image, FS image,
 * and vertex buffer (omitted if the selected VS uses no generic inputs).
 * The caller must upload the packed shader images and retain all allocations
 * through completion. This function only encodes a C997 pushbuffer. */
int osvgpu_encode_c997_spirv_draw(const struct osvgpu_spirv_graphics *,
    const struct osvgpu_spirv_draw *, const struct osvgpu_draw_allocation *,
    size_t allocation_count, uint32_t *push, size_t capacity, size_t *written);
#endif
