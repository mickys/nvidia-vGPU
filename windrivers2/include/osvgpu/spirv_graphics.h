#ifndef OSVGPU_SPIRV_GRAPHICS_H
#define OSVGPU_SPIRV_GRAPHICS_H
#include "osvgpu/compiler.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/draw.h"
#include "osvgpu/mip_layout.h"

/* Positive-height Vulkan viewport, encoded as IEEE754 bits. Use scales
 * (width/2, height/2, 1) and offsets
 * (x+width/2, y+height/2, 0), for the full [0,1] depth range.
 * Scissor contains left, top, exclusive right, exclusive bottom. */
/* The high bits of the stride word carry opt-in Vulkan rasterization state.
 * They preserve the layouts of both the color and D16 draw packets. */
#define OSVGPU_SPIRV_DRAW_NO_DEPTH_CLIP 0x80000000u
#define OSVGPU_SPIRV_DRAW_NEGATIVE_ONE_TO_ONE 0x40000000u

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
#define OSVGPU_WDDM_COMMAND_SPIRV_INSTANCE_DRAW 44u
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_INSTANCE_DRAW 45u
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

/* Full-surface producer packet for the private RGBA8 4x diagnostic.
 * Render checks these logical bounds against the scheduler's allocation. */
static inline int osvgpu_init_wddm_rgba8_4x_clear(
    struct osvgpu_wddm_spirv_indexed_pass *packet, uint32_t width,
    uint32_t height, const uint32_t rgba[4])
{
    if (!packet || !rgba || !width || !height ||
        width > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION ||
        height > OSVGPU_SPIRV_RENDER_PASS_MAX_DIMENSION)
        return -1;
#ifdef __cplusplus
    *packet = {};
#else
    *packet = (struct osvgpu_wddm_spirv_indexed_pass){0};
#endif
    packet->pass.draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet->pass.draw.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet->pass.draw.size = sizeof(*packet);
    packet->pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    packet->pass.draw.state.scissor[2] = (int32_t)width;
    packet->pass.draw.state.scissor[3] = (int32_t)height;
    for (unsigned i = 0; i < 4; ++i) packet->pass.rgba[i] = rgba[i];
    return 0;
}

/* Private resolve packet preflight. Read reference 0 is the MS image and
 * write reference 1 is the single-sample pitch-linear color attachment.
 * The private Render path owns staging through scheduler retirement. */
#define OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE 35u
struct osvgpu_wddm_rgba8_4x_resolve {
    uint32_t magic, version, size, operation;
    uint32_t src_width, src_height, dst_width, dst_height;
    struct osvgpu_rgba8_resolve_region region;
};

struct osvgpu_rgba8_4x_resolve_state {
    uint32_t source_tic[8];
    int32_t scissor[4]; /* Destination rectangle, exclusive right and bottom. */
    int32_t source_delta[2]; /* Add to integer destination pixel coordinates. */
};

int osvgpu_prepare_wddm_rgba8_4x_resolve(const void *packet, size_t bytes,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint64_t write_mask, struct osvgpu_rgba8_4x_resolve_state *);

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

/* Application uniforms follow the draw references. The final reference is
 * the draw-parameter buffer when draw_ids is set. */
struct osvgpu_wddm_spirv_instance_draw {
    struct osvgpu_wddm_spirv_uniform_draw resources;
    uint32_t first_instance, vertex_bytes, per_instance, draw_ids;
};
#define OSVGPU_SPIRV_INSTANCE_MAX_REFS (OSVGPU_SPIRV_UNIFORM_MAX_REFS + 1u)

/* Ordinals are tiled RGBA8, VS, FS, vertices, D16, linear RGBA8.
 * With the D16_MSAA4 gate, the typed 4x color and depth allocations use
 * the same packet and omit the linear color backing. The depth compare
 * uses the C997 enum (1 through 8). */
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

/* A D16 draw whose depth bias changes fragment depth. IEEE754 bits of the
 * Vulkan constant factor, slope factor and clamp. The constant factor counts
 * minimum resolvable differences of the depth format and is bounded by 2^31 in
 * magnitude. All three are finite, and the constant or the slope factor is
 * nonzero: a draw without an offset uses the packets above. Uniform bindings
 * with a zero range are unused and zero; with neither in use the references are
 * those of struct osvgpu_wddm_spirv_depth_draw. Needs
 * OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_BIAS. */
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW 39u
struct osvgpu_spirv_depth_bias {
    uint32_t constant, slope, clamp;
};
static inline int osvgpu_spirv_depth_bias_present(const struct osvgpu_spirv_depth_bias *bias)
{
    return ((bias->constant | bias->slope) & 0x7fffffffu) != 0;
}
struct osvgpu_wddm_spirv_depth_bias_draw {
    struct osvgpu_wddm_spirv_depth_uniform_draw draw;
    struct osvgpu_spirv_depth_bias bias;
};

/* Tiled color, VS, FS, vertices, D16, optional separate indices and
 * uniforms, optional draw IDs, then the linear color copy. */
#define OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS 10u
struct osvgpu_wddm_spirv_depth_instance_draw {
    struct osvgpu_wddm_spirv_depth_bias_draw draw;
    struct osvgpu_spirv_index_binding index;
    uint32_t first_instance, vertex_bytes, per_instance, draw_ids;
};

/* Uses the allocation order of SPIRV_DEPTH_DRAW. Stencil ops and compare
 * functions use the hardware-independent protocol enum range 1..8. */
#define OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW 48u
struct osvgpu_spirv_stencil_face {
    uint32_t fail, depth_fail, pass, compare;
    uint32_t compare_mask, write_mask, reference;
};
struct osvgpu_wddm_spirv_depth_stencil_draw {
    struct osvgpu_wddm_spirv_depth_draw depth;
    uint32_t stencil_enable, front_ccw;
    struct osvgpu_spirv_stencil_face front, back;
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

/* The larger rectangle packet is accepted only for typed D24S8 targets. */
struct osvgpu_wddm_spirv_depth_stencil_clear_rect {
    struct osvgpu_wddm_spirv_depth_clear_rect rect;
    uint32_t stencil, aspects;
};

/* The uniform packet plus the raster state it cannot express. Uniform
 * bindings with a zero range are unused; with neither in use the allocation
 * list ends at draw_refs. Needs OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE. The
 * packet has attachment-work semantics (no implicit clear) and always draws.
 * Cull front and cull back together is not encodable: such a draw produces no
 * fragments, so user mode does not submit it.
 *
 * A raster packet also frees the viewport transform of the older operations:
 * state.scale[1] may be negative (VK_KHR_maintenance1), state.scale[2] is
 * maxDepth - minDepth of either sign, state.offset[2] is minDepth, and the
 * raster state carries the smaller and larger of the two depths (the miniport
 * does no float arithmetic). An indexed raster draw whose one allocation serves
 * both roles keeps separate bounds: index.vertex_bytes for the vertex stream
 * and index.index_bytes for the index stream. */
#define OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW 31u
#define OSVGPU_SPIRV_RASTER_CULL_FRONT 1u
#define OSVGPU_SPIRV_RASTER_CULL_BACK 2u
/* Set: counter-clockwise in framebuffer coordinates is front facing. */
#define OSVGPU_SPIRV_RASTER_FRONT_CCW 4u
#define OSVGPU_SPIRV_RASTER_FLAGS_MASK 7u
#define OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_LIST 0u
#define OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_STRIP 1u
#define OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_FAN 2u
#define OSVGPU_SPIRV_TOPOLOGY_POINT_LIST 3u
#ifndef OSVGPU_INTERNAL_POINT_LIST
#define OSVGPU_INTERNAL_POINT_LIST 0
#endif
struct osvgpu_spirv_raster_state {
    uint32_t flags, topology;
    uint32_t vertex_offset; /* Bytes into the vertex allocation, 4-aligned. */
    uint32_t depth_min, depth_max; /* IEEE754 bits in [0,1], min <= max. */
    uint32_t reserved;
};
struct osvgpu_wddm_spirv_raster_draw {
    struct osvgpu_wddm_spirv_uniform_draw draw;
    struct osvgpu_spirv_raster_state raster;
};
#if OSVGPU_SPIRV_RENDER_PASS_ENABLED && \
    defined(OSVGPU_INTERNAL_SPIRV_RASTER_STATE) && OSVGPU_INTERNAL_SPIRV_RASTER_STATE
#define OSVGPU_SPIRV_RASTER_STATE_ENABLED 1
#else
#define OSVGPU_SPIRV_RASTER_STATE_ENABLED 0
#endif

/* The raster packet plus the output state it cannot express: primitive restart,
 * polygon mode and the colour blend of the single target. The blend block uses
 * the D3D encodings and is canonical (see osvgpu_blend_valid). Needs
 * OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE. Like the raster packet it has
 * attachment-work semantics and always draws; rasterizer discard produces no
 * fragments, so user mode does not submit it. */
#define OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW 32u
/* Only for an indexed strip or fan. The restart index is all ones in the
 * index type. */
#define OSVGPU_SPIRV_OUTPUT_PRIMITIVE_RESTART 1u
#define OSVGPU_SPIRV_OUTPUT_FLAGS_MASK 1u
#define OSVGPU_SPIRV_POLYGON_FILL 0u
#define OSVGPU_SPIRV_POLYGON_LINE 1u
#define OSVGPU_SPIRV_POLYGON_POINT 2u
struct osvgpu_spirv_output_state {
    uint32_t flags, polygon_mode;
    struct osvgpu_draw_blend blend;
    uint32_t reserved;
};
/* Four-word command header followed by the original draw packet. The
 * last allocation is a separate writable 16-byte C997 report destination. */
#define OSVGPU_WDDM_COMMAND_OCCLUSION_DRAW 42u
#define OSVGPU_OCCLUSION_HEADER_BYTES (4u * sizeof(uint32_t))
#define OSVGPU_OCCLUSION_REPORT_BYTES 16u
#define OSVGPU_OCCLUSION_METHOD_WORDS 15u

/* One GPU time report. The only allocation is a writable report of 16 bytes at
 * a 16-byte boundary. When the 3D pipeline is idle, the C997 report semaphore
 * writes the marker and the GPU timer there (struct osvgpu_timestamp_report). */
#define OSVGPU_WDDM_COMMAND_TIMESTAMP 46u
#define OSVGPU_TIMESTAMP_REPORT_BYTES 16u
#define OSVGPU_TIMESTAMP_METHOD_WORDS 9u
struct osvgpu_wddm_timestamp {
    uint32_t magic, version, size, operation;
    uint32_t marker;   /* nonzero; returned in the report */
    uint32_t reserved; /* zero */
};
struct osvgpu_timestamp_report {
    uint32_t marker, zero;
    uint64_t nanoseconds; /* the GPU's 64-bit nanosecond timer */
};

struct osvgpu_wddm_spirv_output_draw {
    struct osvgpu_wddm_spirv_raster_draw draw;
    struct osvgpu_spirv_output_state output;
};
#if OSVGPU_SPIRV_RASTER_STATE_ENABLED && \
    defined(OSVGPU_INTERNAL_SPIRV_OUTPUT_STATE) && OSVGPU_INTERNAL_SPIRV_OUTPUT_STATE
#define OSVGPU_SPIRV_OUTPUT_STATE_ENABLED 1
#else
#define OSVGPU_SPIRV_OUTPUT_STATE_ENABLED 0
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_RGBA8_TARGET) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_RGBA8_TARGET && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && \
    OSVGPU_SPIRV_OUTPUT_STATE_ENABLED
#define OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED 1
#else
#define OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED 0
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_16BIT_TARGET) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_16BIT_TARGET && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && \
    OSVGPU_SPIRV_OUTPUT_STATE_ENABLED
#define OSVGPU_SPIRV_OPTIMAL_16BIT_TARGET_ENABLED 1
#else
#define OSVGPU_SPIRV_OPTIMAL_16BIT_TARGET_ENABLED 0
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_32BIT_TARGET) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_32BIT_TARGET && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && \
    OSVGPU_SPIRV_OUTPUT_STATE_ENABLED
#define OSVGPU_SPIRV_OPTIMAL_32BIT_TARGET_ENABLED 1
#else
#define OSVGPU_SPIRV_OPTIMAL_32BIT_TARGET_ENABLED 0
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_PACKED_TARGET) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_PACKED_TARGET && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR && \
    defined(OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS) && OSVGPU_INTERNAL_VULKAN_OPTIMAL_FORMATS && \
    OSVGPU_SPIRV_OUTPUT_STATE_ENABLED
#define OSVGPU_SPIRV_OPTIMAL_PACKED_TARGET_ENABLED 1
#else
#define OSVGPU_SPIRV_OPTIMAL_PACKED_TARGET_ENABLED 0
#endif

#include "osvgpu/spirv_sampled.h"
#if OSVGPU_INTERNAL_D24S8 && OSVGPU_SPIRV_RENDER_PASS_ENABLED && \
    OSVGPU_INTERNAL_D16_READBACK && OSVGPU_INTERNAL_D16_UPLOAD && OSVGPU_INTERNAL_VULKAN_BUFFER_COPY
#define OSVGPU_D24S8_ENABLED 1
#else
#define OSVGPU_D24S8_ENABLED 0
#endif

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
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW:
        return OSVGPU_INTERNAL_D24S8 ?
            sizeof(struct osvgpu_wddm_spirv_depth_stencil_draw) : 0;
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_depth_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_depth_uniform_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_depth_bias_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_INSTANCE_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_instance_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_INSTANCE_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_depth_instance_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW:
        return sizeof(struct osvgpu_wddm_spirv_uniform_draw);
    case OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW:
        return OSVGPU_SPIRV_RASTER_STATE_ENABLED ?
            sizeof(struct osvgpu_wddm_spirv_raster_draw) : 0;
    case OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW:
        return OSVGPU_SPIRV_OUTPUT_STATE_ENABLED ?
            sizeof(struct osvgpu_wddm_spirv_output_draw) : 0;
    case OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW:
        return OSVGPU_SPIRV_SAMPLED_ENABLED ?
            sizeof(struct osvgpu_wddm_spirv_sampled_draw) : 0;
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

/* OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW. The caller uploads `pools` to
 * `pool_va` before the pushbuffer runs; both outputs are written only on
 * success. */
struct osvgpu_texture_pools;
int osvgpu_encode_c997_spirv_sampled_submission(const void *packet,
    size_t bytes, const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint64_t write_mask, uint64_t pool_va, struct osvgpu_texture_pools *pools,
    uint32_t *push, size_t capacity, size_t *written);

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
