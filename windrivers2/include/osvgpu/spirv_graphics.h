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
#define OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS 22u
#define OSVGPU_WDDM_COMMAND_SPIRV_INDEXED_PASS 23u
/* Indexed-pass wire struct, with no implicit clear. Zero vertex count instead
 * clears the rectangle in state.scissor. Zero element_bytes selects a draw
 * without an index allocation. */
#define OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK 24u
#define OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW 28u
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW 29u
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW 34u
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR 30u
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT 33u
#define OSVGPU_SPIRV_LEGACY_WIDTH 32u
#define OSVGPU_SPIRV_LEGACY_HEIGHT 24u
#define OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION 1024u
#if defined(OSVGPU_INTERNAL_SPIRV_SUBMIT) && OSVGPU_INTERNAL_SPIRV_SUBMIT && \
    defined(OSVGPU_INTERNAL_VULKAN_BUFFER_COPY) && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY
#define OSVGPU_SPIRV_RENDER_PASS_ENABLED 1
#else
#define OSVGPU_SPIRV_RENDER_PASS_ENABLED 0
#endif
struct osvgpu_wddm_spirv_legacy_pass {
    struct osvgpu_wddm_spirv_draw draw;
    uint32_t rgba[4];
};

struct osvgpu_wddm_spirv_render_pass {
    struct osvgpu_wddm_spirv_draw draw;
    uint32_t rgba[4];
    uint32_t instances;
};

/* The indexed variant keeps the original render-pass packet as a prefix.
 * With five allocation references the fifth is the index buffer. With
 * four the vertex buffer also supplies indices. Byte counts exclude padding. */
#define OSVGPU_SPIRV_MAX_INDEX 0xffffffu
struct osvgpu_spirv_index_binding {
    uint32_t offset, element_bytes, index_bytes, vertex_bytes;
    int32_t vertex_offset;
};
struct osvgpu_wddm_spirv_indexed_pass {
    struct osvgpu_wddm_spirv_render_pass pass;
    struct osvgpu_spirv_index_binding index;
};

/* One uniform binding per shader stage. References 0-4 are reserved for
 * the attachment and draw inputs. Uniform references follow those inputs. */
#define OSVGPU_SPIRV_UNIFORM_MAX_BYTES 65536u
#define OSVGPU_SPIRV_UNIFORM_ALIGNMENT 256u
#define OSVGPU_SPIRV_UNIFORM_MAX_REFS 7u
struct osvgpu_spirv_uniform_binding {
    uint32_t allocation, slot, offset, range;
};
struct osvgpu_wddm_spirv_uniform_draw {
    struct osvgpu_wddm_spirv_indexed_pass work;
    uint32_t draw_refs;
    struct osvgpu_spirv_uniform_binding uniform[2];
};

/* Ordinals are tiled RGBA8, VS, FS, optional vertices, D16, linear RGBA8.
 * The depth compare uses the C997 enum (1 through 8). */
struct osvgpu_wddm_spirv_depth_draw {
    struct osvgpu_wddm_spirv_draw draw;
    uint32_t instances, compare, depth_write;
};

/* References: tiled RGBA8, VS, FS, vertices, D16, one or two constant
 * buffers, then linear RGBA8. Both stage bindings may share a read reference. */
#define OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS 8u
struct osvgpu_wddm_spirv_depth_uniform_draw {
    struct osvgpu_wddm_spirv_depth_draw depth;
    struct osvgpu_spirv_uniform_binding uniform[2];
};

/* A full-surface D16 clear with the depth allocation as its sole reference. */
struct osvgpu_wddm_spirv_depth_clear {
    uint32_t magic, version, size, operation;
    uint32_t value;
};

struct osvgpu_wddm_spirv_depth_clear_rect {
    struct osvgpu_wddm_spirv_depth_clear clear;
    int32_t bounds[4]; /* left, top, right, bottom, exclusive end */
};

/* Called by both the Render dispatcher and encoder. Each operation has
 * exactly one wire size. The pass operations share the advertised build gate. */
static inline size_t osvgpu_spirv_packet_size(uint32_t operation)
{
    if (operation == OSVGPU_WDDM_COMMAND_SPIRV_DRAW)
        return sizeof(struct osvgpu_wddm_spirv_draw);
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) return 0;
    switch (operation) {
    case OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS:
        return sizeof(struct osvgpu_wddm_spirv_legacy_pass);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR:
        return sizeof(struct osvgpu_wddm_spirv_depth_clear);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT:
        return sizeof(struct osvgpu_wddm_spirv_depth_clear_rect);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_depth_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_depth_uniform_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_uniform_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS:
        return sizeof(struct osvgpu_wddm_spirv_render_pass);
    case OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK:
    case OSVGPU_WDDM_COMMAND_SPIRV_INDEXED_PASS:
        return sizeof(struct osvgpu_wddm_spirv_indexed_pass);
    default: return 0;
    }
}

int osvgpu_encode_c997_rgba8_clear_rect(uint64_t gpu_va, uint32_t pitch,
    uint32_t width, uint32_t height, const int32_t rect[4], const uint32_t rgba[4],
    uint32_t *push, size_t capacity, size_t *written);

int osvgpu_encode_c997_spirv_submission(const void *packet,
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
