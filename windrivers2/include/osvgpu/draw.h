#ifndef OSVGPU_DRAW_H
#define OSVGPU_DRAW_H
#include <stddef.h>
#include <stdint.h>
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#define OSVGPU_WDDM_COMMAND_DRAW 8u
#define OSVGPU_DRAW_SLOTS 32u
#define OSVGPU_DRAW_CBUF_SLOTS 14u
#define OSVGPU_DRAW_CBUF_STAGES 2u /* VS, PS */
#define OSVGPU_DRAW_MAX_ALLOCATIONS 63u
#define OSVGPU_DRAW_UNBOUND UINT32_MAX
#define OSVGPU_DRAW_SCISSOR 1u
#define OSVGPU_DRAW_FRONT_CCW 2u
#define OSVGPU_DRAW_CULL_FRONT 4u
#define OSVGPU_DRAW_CULL_BACK 8u
#define OSVGPU_DRAW_WIREFRAME 16u
struct osvgpu_stencil_face {
    uint8_t fail, depth_fail, pass, compare;
};
struct osvgpu_stencil_state {
    struct osvgpu_stencil_face front, back;
    uint8_t reference, read_mask, write_mask, reserved;
};
/* NULL disables stencil testing. Operation and compare values use D3D enums. */
#define OSVGPU_C997_STENCIL_STATE_DWORDS 16u
/* The methods of OSVGPU_WDDM_COMMAND_TIMESTAMP: wait for idle, then a four-word
 * report semaphore release of `marker` with the GPU time to report_va. */
int osvgpu_encode_c997_timestamp(uint64_t report_va, uint32_t marker,
    uint32_t *push, size_t capacity, size_t *words);
/* The draw of a Direct3D 9 occlusion query: this header, then the unchanged
 * OSVGPU_WDDM_COMMAND_DRAW or _TEXTURED_DRAW packet. The allocation list is the
 * draw's with one more entry at the end, a writable buffer. The miniport zeroes
 * the samples-passed counter before the draw and writes it afterwards to the 16
 * bytes at report_offset, in the same push buffer: every process's draws share
 * one graphics channel, so a counter left running between packets would count
 * their pixels too. */
#define OSVGPU_WDDM_COMMAND_COUNTED_DRAW 50u
struct osvgpu_wddm_counted_draw {
    uint32_t magic, version, size, operation; /* size: header and draw packet */
    uint32_t report_offset; /* in the last allocation, a multiple of 16 */
    uint32_t reserved;      /* zero */
};
/* What the GPU writes there: the samples that passed, then its timer. */
struct osvgpu_sample_report {
    uint64_t samples, nanoseconds;
};
#define OSVGPU_C997_SAMPLE_BEGIN_DWORDS 4u
#define OSVGPU_C997_SAMPLE_END_DWORDS 7u
#define OSVGPU_C997_SAMPLE_DWORDS \
    (OSVGPU_C997_SAMPLE_BEGIN_DWORDS + OSVGPU_C997_SAMPLE_END_DWORDS)
/* The methods that go before and after the draw's own. */
int osvgpu_encode_c997_sample_count(uint64_t report_va,
    uint32_t begin[OSVGPU_C997_SAMPLE_BEGIN_DWORDS],
    uint32_t end[OSVGPU_C997_SAMPLE_END_DWORDS]);
int osvgpu_encode_c997_stencil_state(const struct osvgpu_stencil_state *,
    uint32_t *push, size_t capacity, size_t *written);
/* Single-sample depth targets with one GOB per block. */
#define OSVGPU_C997_DEPTH_STATE_DWORDS 26u
int osvgpu_encode_c997_depth_state(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format, uint32_t compare,
    uint32_t write_enable, uint32_t *push, size_t capacity, size_t *written);
#define OSVGPU_C997_DEPTH_CLEAR_DWORDS 52u
#define OSVGPU_C997_DEPTH_CLEAR_4X_DWORDS 62u
int osvgpu_encode_c997_depth_clear(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes, uint32_t format,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects,
    uint32_t *push, size_t capacity, size_t *written);
int osvgpu_encode_c997_depth_clear_4x_rect(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects, const int32_t bounds[4],
    uint32_t *push, size_t capacity, size_t *written);
int osvgpu_encode_c997_depth_clear_4x(uint64_t gpu_va, uint32_t width,
    uint32_t height, uint32_t pitch, uint32_t bytes,
    uint32_t depth_bits, uint32_t stencil, uint32_t aspects,
    uint32_t *push, size_t capacity, size_t *written);
#define OSVGPU_DRAW_NO_DEPTH_CLIP 64u
#define OSVGPU_DRAW_SMOOTH_LINE 128u
#define OSVGPU_DRAW_DEPTH_ONLY 256u
/* Partial 4x coverage only. Zero retains the legacy full-coverage packet.
 * An empty API sample mask is handled before submission. */
#define OSVGPU_DRAW_SAMPLE_MASK_SHIFT 9u
#define OSVGPU_DRAW_SAMPLE_MASK (0xfu << OSVGPU_DRAW_SAMPLE_MASK_SHIFT)
#define OSVGPU_DRAW_ALPHA_COVERAGE 0x8000u
#define OSVGPU_DRAW_FLAGS_MASK (31u | OSVGPU_DRAW_NO_DEPTH_CLIP | OSVGPU_DRAW_SMOOTH_LINE | OSVGPU_DRAW_DEPTH_ONLY | OSVGPU_DRAW_SAMPLE_MASK)
/* Render-only selector. Zero is ordinary storage; 1..3 are RG32F slices 0..2. */
#define OSVGPU_DRAW_RT_LAYER_SHIFT 13u
#define OSVGPU_DRAW_RT_LAYER_MASK (3u << OSVGPU_DRAW_RT_LAYER_SHIFT)
/* Render-only flag. The last allocation is the writable linear surface. */
#define OSVGPU_DRAW_BATCHED_BACKING 32u
#define OSVGPU_DRAW_INVALID (-1)
#define OSVGPU_DRAW_UNSUPPORTED (-2)
#define OSVGPU_DRAW_NO_SPACE (-3)
/* Target-zero blend state. Factors/ops are validated D3D enums, constants
 * are clamped nonnegative IEEE754 values. Disabled state is canonical zero
 * except the independently active channel write mask. */
struct osvgpu_draw_blend {
    uint32_t enable, write_mask, color_op, color_src, color_dst;
    uint32_t alpha_op, alpha_src, alpha_dst, constant[4];
};
static inline int osvgpu_blend_factor_valid(uint32_t factor)
{return (factor>=1 && factor<=11) || (factor>=14 && factor<=21);}
/* Factors 16..19 read the pixel shader's second colour (SV_Target1), which the
 * class takes from its output 1: only one render target may be written. */
static inline int osvgpu_blend_second_source(const struct osvgpu_draw_blend *b)
{
#define OSVGPU_SECOND(f) ((f)>=16 && (f)<=19)
    return b->enable && (OSVGPU_SECOND(b->color_src) || OSVGPU_SECOND(b->color_dst) ||
        OSVGPU_SECOND(b->alpha_src) || OSVGPU_SECOND(b->alpha_dst));
#undef OSVGPU_SECOND
}
static inline int osvgpu_blend_valid(const struct osvgpu_draw_blend *b)
{
    if(!b || b->enable>1 || b->write_mask>15)return 0;
    if(!b->enable) {
        if(b->color_op || b->color_src || b->color_dst || b->alpha_op ||
           b->alpha_src || b->alpha_dst)return 0;
        for(unsigned i=0;i<4;i++)if(b->constant[i])return 0;
        return 1;
    }
    if(b->color_op<1 || b->color_op>5 || b->alpha_op<1 || b->alpha_op>5 ||
       !osvgpu_blend_factor_valid(b->color_src) || !osvgpu_blend_factor_valid(b->color_dst) ||
       !osvgpu_blend_factor_valid(b->alpha_src) || !osvgpu_blend_factor_valid(b->alpha_dst))return 0;
    for(unsigned i=0;i<4;i++)if(b->constant[i]>0x3f800000u)return 0;
    return 1;
}
/* The equation registers are per target. Blend constants are shared. */
#define OSVGPU_C997_BLEND_EQUATION_DWORDS 8u
int osvgpu_encode_c997_blend_equation(unsigned target,
    const struct osvgpu_draw_blend *, uint32_t *push, size_t capacity, size_t *written);
struct osvgpu_draw_cbuf { uint32_t allocation, offset, bytes; };
struct osvgpu_draw_buffer { uint32_t allocation, offset, stride, reserved; };
struct osvgpu_draw_attribute { uint32_t reg, slot, offset, format, per_instance, step_rate; };
/* The former reserved word is zero for depth-disabled packets. */
#define OSVGPU_DRAW_DEPTH_INDEX_MASK 63u
#define OSVGPU_DRAW_DEPTH_COMPARE_SHIFT 6u
#define OSVGPU_DRAW_DEPTH_WRITE (1u << 10)
#define OSVGPU_DRAW_STENCIL_ENABLE (1u << 11)
#define OSVGPU_DRAW_DEPTH_CONTROL_MASK 0xfffu
/* Non-indexed packet. Float values are IEEE754 bits; kernel validation uses
 * integer operations only. Allocations are WDDM allocation-list indices. */
struct osvgpu_wddm_draw {
    uint32_t magic, version, size, operation;
    uint32_t target, vs, ps, vs_bytes, ps_bytes, vs_gprs, ps_gprs;
    uint32_t width, height, pitch, format;
    uint32_t topology, first, count, instances, first_instance;
    uint32_t buffer_count, attribute_count, flags, depth_control;
    uint32_t viewport_scale[3], viewport_offset[3], depth_min, depth_max;
    int32_t scissor[4];
    struct osvgpu_draw_buffer buffers[OSVGPU_DRAW_SLOTS];
    struct osvgpu_draw_attribute attributes[OSVGPU_DRAW_SLOTS];
    uint32_t cb_mask[OSVGPU_DRAW_CBUF_STAGES];
    struct osvgpu_draw_cbuf cbufs[OSVGPU_DRAW_CBUF_STAGES][OSVGPU_DRAW_CBUF_SLOTS];
    struct osvgpu_draw_blend blend;
    struct osvgpu_stencil_state stencil;
    uint32_t depth_bias, slope_scaled_depth_bias, depth_bias_clamp;
};
/* Internal geometry qualification packet. The miniport has no dispatch for it. */
#define OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW 16u
struct osvgpu_wddm_geometry_draw {
    struct osvgpu_wddm_draw draw;
    uint32_t gs, gs_bytes, gs_gprs;
};
/* One tessellation draw of three-control-point patches. The miniport has a
 * dispatch for it only with OSVGPU_INTERNAL_TESSELLATION_DRAW; no user-mode
 * driver sends it. draw keeps the patch-list topology
 * (OSVGPU_TESS_PATCH_LIST_3); the allocation list holds exactly the target,
 * the two shader images, the vertex buffer and the hull and domain images.
 * The program words and pair values are the caller's description of the two
 * images: the miniport checks them as the encoder does and cannot tell whether
 * the images match them. */
#define OSVGPU_WDDM_COMMAND_TESSELLATION_DRAW 52u
struct osvgpu_wddm_tessellation_program {
    uint32_t code_bytes, gprs;
    uint32_t sph[4]; /* the first four words of the image's shader header */
};
struct osvgpu_wddm_tessellation_draw {
    struct osvgpu_wddm_draw draw;
    uint32_t hs, ds;
    struct osvgpu_wddm_tessellation_program hull, domain;
    uint32_t input_control_points, output_control_points;
    uint32_t control_point_register, control_point_mask;
    uint32_t outer_factor_count, inner_factor_count;
    uint32_t tessellator_domain, partitioning, output_primitive;
};
#define OSVGPU_WDDM_COMMAND_MRT_DRAW 13u
#define OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW 14u
#define OSVGPU_DRAW_COLOR_TARGETS 8u
/* Additional MRT indices reserve the high bit for the sRGB view. */
#define OSVGPU_DRAW_TARGET_SRGB 0x80000000u
struct osvgpu_wddm_mrt_draw {
    struct osvgpu_wddm_draw draw;
    uint32_t target_count;
    uint32_t additional_targets[OSVGPU_DRAW_COLOR_TARGETS-1];
    struct osvgpu_draw_blend additional_blend[OSVGPU_DRAW_COLOR_TARGETS-1];
};
struct osvgpu_draw_index {
    uint32_t allocation, offset, format;
    int32_t base_vertex;
};
/* The draw prefix describes the indexed range. The index buffer is read-only. */
struct osvgpu_wddm_indexed_mrt_draw {
    struct osvgpu_wddm_mrt_draw mrt;
    struct osvgpu_draw_index index;
};
/* Shared by allocation-list construction and miniport access checks. */
static inline int osvgpu_draw_writes_depth(const struct osvgpu_wddm_draw *draw)
{
    return (draw->depth_control & OSVGPU_DRAW_DEPTH_WRITE) ||
        ((draw->depth_control & OSVGPU_DRAW_STENCIL_ENABLE) && draw->stencil.write_mask);
}
/* Kernel-supplied allocation metadata. This is never serialized by the UMD. */
/* Internal sampled draw metadata. Never accepted in a resource descriptor. */
#define OSVGPU_DRAW_VOLUME_DEPTH_SHIFT 22u
#define OSVGPU_DRAW_VOLUME_DEPTH_MASK (0x3ffu << OSVGPU_DRAW_VOLUME_DEPTH_SHIFT)
struct osvgpu_draw_allocation {
    uint64_t gpu_va, bytes;
    uint32_t flags, width, height, pitch, format;
};
/* reason: 1 packet,2 refs,3 target,4 programs,5 buffers,6 attributes,
 * 7 viewport,8 scissor,9 constant buffers,12 blend state. Strict in-range fetches only until robust fetch is
 * encoded; valid API out-of-range fetches return UNSUPPORTED, not success. */
int osvgpu_draw_validate(const struct osvgpu_wddm_draw *,
    const struct osvgpu_draw_allocation *, size_t allocation_count, uint32_t *reason);
/* Vertex-fetch state only; binds C997 on subchannel zero. Does not issue a
 * draw. Instancing remains unsupported until its base/divisor state is encoded.
 * Failure leaves push memory untouched and reports zero words. */
#define OSVGPU_C997_VERTEX_STATE_DWORDS 324u
int osvgpu_encode_c997_vertex_state(const struct osvgpu_wddm_draw *,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint32_t *push, size_t capacity, size_t *written);
/* Viewport zero, D3D [0,W] depth clip, upper-left pixel coordinates,
 * bounded target scissor and explicit reset of the other 15 scissors.
 * State only; no draw or GPU submission. Failure does not modify push. */
#define OSVGPU_C997_VIEWPORT_STATE_DWORDS 100u
int osvgpu_encode_c997_viewport_state(const struct osvgpu_wddm_draw *,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint32_t *push, size_t capacity, size_t *written);
/* Pitch-linear single-sample color target zero. Does not clear the target. */
#define OSVGPU_C997_TARGET_STATE_DWORDS 39u
int osvgpu_encode_c997_target_state(const struct osvgpu_wddm_draw *,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint32_t *push, size_t capacity, size_t *written);
/* Contiguous single-sample color attachments with identity output routing.
 * This emits attachment state only, without programming blend equations. */
int osvgpu_encode_c997_color_attachments(const struct osvgpu_draw_allocation *targets,
    const uint32_t *write_masks, unsigned count, uint32_t *push,size_t capacity,size_t *written);
/* Experimental VS/PS, opaque, depth-disabled draw stream with bound CBs.
 * Instancing is rejected until its fetch state is implemented. This encoder
 * is not a claim of GPU execution or general D3D pipeline support. */
#define OSVGPU_C997_DRAW_MAX_DWORDS 768u
/* Scheduler encoding capacity for plain, textured and indexed 4x color draws. */
#define OSVGPU_C997_4X_DRAW_MAX_DWORDS 800u
/* The words osvgpu_encode_c997_draw and its textured and indexed forms count for
 * a D3D draw into a 4x colour target (card #307): solid triangles, one target, a
 * pixel shader bound, no geometry or tessellation stage and no alpha coverage.
 * textured and indexed name the packet the draw goes in. More than
 * OSVGPU_C997_4X_DRAW_MAX_DWORDS and the miniport refuses the draw, so the
 * user-mode driver drops it first. tests/test_draw_bgra8_4x.c compares this
 * with the encoder; a change of what the encoder writes must change both. */
static inline unsigned osvgpu_c997_4x_draw_words(const struct osvgpu_wddm_draw *d,
    int textured, int indexed)
{
    unsigned words = 621u; /* the plain packet: no depth, no constant buffer */
    if (textured || indexed) words += 14u; /* the texture pools */
    if (indexed) words += 8u;
    if (d->depth_control)
        words = d->depth_control & OSVGPU_DRAW_STENCIL_ENABLE ? words + 8u : words - 9u;
    if (d->blend.enable) words += 15u;
    if ((d->depth_bias | d->slope_scaled_depth_bias) & 0x7fffffffu) words += 7u;
    if (d->flags & OSVGPU_DRAW_SAMPLE_MASK) words += 5u;
    for (unsigned stage = 0; stage < OSVGPU_DRAW_CBUF_STAGES; ++stage)
        for (uint32_t mask = d->cb_mask[stage]; mask; mask &= mask - 1u)
            words += 4u; /* each declared constant buffer */
    return words;
}
#define OSVGPU_C997_BACKED_DRAW_MAX_DWORDS \
    (OSVGPU_C997_DRAW_MAX_DWORDS + 2u * OSVGPU_TWOD_RECT_DWORDS + 4u)
int osvgpu_encode_c997_mrt_draw(const struct osvgpu_wddm_mrt_draw *, size_t packet_bytes,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written);
int osvgpu_encode_c997_indexed_mrt_draw(const struct osvgpu_wddm_indexed_mrt_draw *,
    size_t packet_bytes, const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint32_t *push,size_t capacity,size_t *written);
/* Wrap an already-validated KMD draw stream. Push and draw must be distinct. */
int osvgpu_encode_c997_backed_draw(const osvgpu_twod_surface *linear,
    const osvgpu_twod_surface *tiled, uint32_t x, uint32_t y,
    uint32_t width, uint32_t height, const uint32_t *draw, size_t draw_words,
    uint32_t *push, size_t capacity, size_t *written);

/* write_mask is derived from WDDM WriteOperation flags. The encoder checks
 * packet bounds and GPU VA ranges, without establishing shader provenance
 * or physical backing immutability. */
int osvgpu_encode_c997_geometry_draw(const struct osvgpu_wddm_geometry_draw *,
    size_t packet_bytes, const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint64_t write_mask, uint32_t *push, size_t capacity, size_t *written);
int osvgpu_encode_c997_draw(const struct osvgpu_wddm_draw *,
    const struct osvgpu_draw_allocation *, size_t allocation_count,
    uint32_t *push, size_t capacity, size_t *written);
uint32_t osvgpu_vertex_format_bytes(uint32_t format);
#if defined(__cplusplus)
static_assert(sizeof(osvgpu_wddm_mrt_draw)==2208,"MRT draw packet ABI");
static_assert(sizeof(osvgpu_wddm_indexed_mrt_draw)==2224,"indexed MRT draw packet ABI");
static_assert(sizeof(osvgpu_wddm_draw)==1840,"draw packet ABI");
#else
_Static_assert(sizeof(struct osvgpu_wddm_mrt_draw)==2208,"MRT draw packet ABI");
_Static_assert(sizeof(struct osvgpu_wddm_indexed_mrt_draw)==2224,"indexed MRT draw packet ABI");
_Static_assert(sizeof(struct osvgpu_wddm_draw)==1840,"draw packet ABI");
#endif
#endif
