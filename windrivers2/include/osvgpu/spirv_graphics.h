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
