#ifndef OSVGPU_COMPILER_H
#define OSVGPU_COMPILER_H
#include <stdint.h>
#ifdef _WIN32
#ifdef OSVGPU_COMPILER_BUILD
#define OSVGPU_COMPILER_API __declspec(dllexport)
#else
#define OSVGPU_COMPILER_API __declspec(dllimport)
#endif
#else
#define OSVGPU_COMPILER_API __attribute__((visibility("default")))
#endif
#define OSVGPU_COMPILER_ABI 3u
/* Opt-in bound-CB lowering. Caller must bind cb_mask slots before execution.
 * UMD does not request this until runtime bindings are implemented. */
#define OSVGPU_COMPILE_BOUND_CBUFS 1u
/* Fixed per-stage texture/sampler pools required before execution. */
#define OSVGPU_COMPILE_BOUND_TEXTURES 2u
/* Caller sets VERTEX_ID_BASE=0 on C997: nonindexed IDs are draw ordinals,
 * indexed IDs are raw indices. Indexed fetch uses GLOBAL_BASE_VERTEX_INDEX
 * separately. StartInstanceLocation rebases stream addresses while
 * the shader-visible instance ID stays zero-based. */
#define OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID 4u
/* Compile-only buffer-load opt-in; runtime must validate typed view metadata. */
#define OSVGPU_COMPILE_BUFFER_LOADS 8u
/* SM89 Texture2DArray SAMPLE opt-in. Requires BOUND_TEXTURES.
 * The generated code assumes a layer-rebased 2D-array TIC whose depth and
 * resource-view mip bounds describe the view. */
#define OSVGPU_COMPILE_ARRAY_SAMPLE 16u
/* Compile-only opt-in for the cube-mask entry point: TextureCube.Sample, and in
 * a pixel shader TextureCube's size and mip-count query. */
#define OSVGPU_COMPILE_CUBE_SAMPLE 32u
/* Require only PS Texture2D.Sample t0/s0 and Texture2DArray.SampleGrad t5/s5.
 * Use the array entry point. Success attests to the pairs before codegen. */
#define OSVGPU_COMPILE_SCENE_PAIRS 64u
/* No device can bind a multisampled resource as a shader resource, so every
 * Texture2DMS slot is empty (card #188). Its loads and its size and
 * sample-count queries read zero, as Direct3D defines for an empty slot, and
 * it claims no slot in srv_mask. Without this flag such a shader is refused. */
#define OSVGPU_COMPILE_NULL_MULTISAMPLE 128u
/* No device can create a Texture3D, so every Texture3D slot is empty (card
 * #216). Its samples, loads, size and mip count queries and
 * CalculateLevelOfDetail (card #271) read zero, and it claims no slot in
 * srv_mask and no sampler. Without this flag these are refused. */
#define OSVGPU_COMPILE_NULL_VOLUME 256u
/* A non-array Texture1D's reads and queries give zero, as Direct3D does with
 * nothing bound (card #343). Unlike the two flags above the slot stays in
 * srv_mask: a device can create a 1D texture, so a caller that sets this must
 * refuse a draw with such a view bound in a slot of srv_mask. Vertex and pixel
 * shaders only; 1D arrays and comparisons stay unsupported. */
#define OSVGPU_COMPILE_ZERO_1D 512u
/* Pixel Texture1D<float>.Sample with a dedicated ONE_D TIC. */
#define OSVGPU_COMPILE_SAMPLE_1D 1024u
#define OSVGPU_COMPILE_INVALID (-1)
#define OSVGPU_COMPILE_UNSUPPORTED (-2)
#define OSVGPU_COMPILE_FAILED (-3)
#define OSVGPU_COMPILE_NOMEM (-4)
/* Normalized D3D10 DDI signature; no runtime-owned pointers are retained. */
struct osvgpu_compiler_signature { uint32_t system_value, reg, mask; };
struct osvgpu_compile_request {
    uint32_t size, abi, stage, sm, dwords, input_count, output_count, flags;
    const uint32_t *code;
    const struct osvgpu_compiler_signature *inputs, *outputs;
};
/* Independent input ABI. Stage values are SPIR-V execution model values. */
#define OSVGPU_SPIRV_ABI 1u
#define OSVGPU_SPIRV_VERTEX 0u
#define OSVGPU_SPIRV_FRAGMENT 4u
#define OSVGPU_SPIRV_COMPUTE 5u
struct osvgpu_spirv_request {
    uint32_t size, abi, stage, sm, dwords, entry_bytes;
    const uint32_t *code;
    const char *entry; /* ASCII, entry_bytes excludes the terminator. */
};
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
#define OSVGPU_SPIRV_VIEW_COUNT 6u
struct osvgpu_spirv_view_request {
    struct osvgpu_spirv_request base;
    uint32_t view_index;
};
#endif
struct osvgpu_compiled_program {
    uint32_t size, abi, stage, sm, code_bytes, gprs, local_bytes, cb_mask;
    uint32_t srv_mask[4], sampler_mask;
    /* Subset of srv_mask: typed-buffer Load slots, distinct from Texture2D. */
    uint32_t buffer_mask[4];
    uint32_t sph[32];
    void *code;
};
/* Private SM89 graphics pipeline. Initialize both program outputs as for
 * osvgpu_compiler_compile_spirv. Free each successful stage with the compiler
 * free entry. The masks contain active generic vec4 locations. */
struct osvgpu_spirv_graphics {
    struct osvgpu_compiled_program vertex, fragment;
    uint32_t vertex_inputs, vertex_outputs, fragment_inputs;
};
/* Per-stage C997 slots. Uniform descriptors and push bytes are bound at
 * offset zero of their respective slot. [offset, offset + bytes) bounds
 * all reads conservatively, including loads the optimizer can remove. */
#define OSVGPU_SPIRV_GRAPHICS_CBUFS 14u
struct osvgpu_spirv_cbuf {
    uint32_t set, binding, offset, bytes;
    uint32_t push_constant;
};
#define OSVGPU_SPIRV_DRAW_CBUF 13u
#define OSVGPU_SPIRV_VERTEX_INDEX 1u
#define OSVGPU_SPIRV_INSTANCE_INDEX 2u
#define OSVGPU_SPIRV_BASE_VERTEX 4u
#define OSVGPU_SPIRV_BASE_INSTANCE 8u
#define OSVGPU_SPIRV_DRAW_INDEX 16u
#define OSVGPU_SPIRV_DRAW_PARAMETERS (OSVGPU_SPIRV_BASE_VERTEX | OSVGPU_SPIRV_BASE_INSTANCE | OSVGPU_SPIRV_DRAW_INDEX)
#define OSVGPU_SPIRV_INPUT_FLOAT 1u
#define OSVGPU_SPIRV_INPUT_SINT 2u
#define OSVGPU_SPIRV_INPUT_UINT 3u
struct osvgpu_spirv_input {
    uint8_t components, format; /* Each component occupies 32 bits. */
};
struct osvgpu_spirv_resources {
    struct osvgpu_spirv_cbuf slot[OSVGPU_SPIRV_GRAPHICS_CBUFS];
    struct osvgpu_spirv_input inputs[16];
    /* Nonzero mask reserves slot 13 for two little-endian dwords. Dword 0
     * is firstVertex or the bit pattern of vertexOffset (indexed). Dword 1
     * is firstInstance. Hardware must supply draw-relative VertexIndex
     * (raw index for indexed draws) and zero-based InstanceIndex. */
    uint32_t draw_ids;
};
struct osvgpu_spirv_graphics_resources {
    struct osvgpu_spirv_graphics graphics;
    struct osvgpu_spirv_resources vertex, fragment;
};
/* The program's srv_mask and sampler_mask identify populated slots.
 * Fragment TIC indices are 128 + image slot and TSC indices are 16 +
 * sampler slot. A combined descriptor appears in both arrays. */
#define OSVGPU_SPIRV_INPUT_ATTACHMENT_SLOTS 4u
#define OSVGPU_SPIRV_IMAGE_SLOTS 128u
#define OSVGPU_SPIRV_SAMPLER_SLOTS 16u
struct osvgpu_spirv_descriptor {
    uint32_t set, binding;
};
struct osvgpu_spirv_sampled_resources {
    struct osvgpu_spirv_descriptor images[OSVGPU_SPIRV_IMAGE_SLOTS];
    struct osvgpu_spirv_descriptor samplers[OSVGPU_SPIRV_SAMPLER_SLOTS];
};
struct osvgpu_spirv_graphics_sampled {
    struct osvgpu_spirv_graphics_resources resources;
    struct osvgpu_spirv_sampled_resources fragment;
};
/* Private compute result. Initialize program.size/abi and zero the rest.
 * The dispatcher must validate a writable GPU mapping of at least
 * storage_min_bytes, with a 4-byte-aligned base and no address overflow.
 * Bind its little-endian 64-bit base at address_cb:address_cb_offset and
 * dispatch exactly dispatch_groups. Program code has no graphics header. */
struct osvgpu_spirv_compute {
    struct osvgpu_compiled_program program;
    uint32_t local_size[3], dispatch_groups[3];
    uint32_t storage_set, storage_binding, storage_offset, storage_min_bytes;
    uint32_t address_cb, address_cb_offset;
    uint32_t shared_bytes, call_stack_bytes_per_warp, control_barriers;
};
#define OSVGPU_SPIRV_COMPUTE_PROFILE_ABI 1u
/* CB0 at byte 128 holds the unpartitioned dispatch group counts in both
 * ABIs. The tiled ABI additionally binds the tile origin, in workgroups,
 * as three little-endian uint32 values at byte 144. QMD dimensions hold
 * only the tile's group counts. */
#define OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI 2u
/* Private physical-mode WDDM launch profile. */
#define OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI 3u
#define OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI 4u
#define OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS 16u
#define OSVGPU_SPIRV_COMPUTE_ACCESSES 64u
/* Image access records carry the SPIR-V ImageFormat in bytes. The normal
 * byte-range meaning is retained for buffer records. */
#define OSVGPU_SPIRV_COMPUTE_IMAGE 4u
#define OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC 8u
#define OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER 16u
#define OSVGPU_SPIRV_COMPUTE_READ 1u
#define OSVGPU_SPIRV_COMPUTE_WRITE 2u
#define OSVGPU_SPIRV_COMPUTE_DYNAMIC_ADDRESS 1u
#define OSVGPU_SPIRV_COMPUTE_GROUP_COUNT_OFFSET 128u
#define OSVGPU_SPIRV_COMPUTE_GROUP_BASE_OFFSET 144u
#define OSVGPU_SPIRV_COMPUTE_TILED_CB0_BYTES 160u

struct osvgpu_spirv_storage_access {
    uint32_t slot, access, offset, bytes, stride;
};

struct osvgpu_spirv_compute_profile {
    uint32_t size, abi;
    struct osvgpu_spirv_compute native;
    struct osvgpu_spirv_resources constants;
    uint32_t storage_count, access_count, flags, reads_num_workgroups;
    struct osvgpu_spirv_descriptor storage[OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS];
    struct osvgpu_spirv_storage_access accesses[OSVGPU_SPIRV_COMPUTE_ACCESSES];
};
typedef int (*osvgpu_compiler_compile_fn)(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t);
typedef void (*osvgpu_compiler_free_fn)(struct osvgpu_compiled_program *);
typedef int (*osvgpu_compiler_compile_array_fn)(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t array_mask[4]);
typedef int (*osvgpu_compiler_compile_1d_fn)(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t[4]);
typedef int (*osvgpu_compiler_compile_cube_fn)(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t cube_mask[4]);
#ifdef __cplusplus
extern "C" {
#endif
/* Flags0 admits resource-free SM4 VS/PS and the SM4.0 position-only triangle
 * passthrough GS subset used by the private geometry qualification build.
 * BOUND_CBUFS opt-in reports the required per-stage D3D CB slot mask
 * in cb_mask. Runtime bindings must exist
 * before requesting that flag for GPU execution. Other resources return an
 * error; they must gain real lowering/runtime bindings before being admitted.
 * Zero the output, then initialize output.size/abi. Caller owns inputs;
 * DLL owns returned code until osvgpu_compiler_free(). Busy outputs are rejected. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *error, uint32_t error_bytes);
/* Optional ABI 3 entry point for runtime array sampling. The output mask
 * identifies array SRV slots on success, independently of the buffer mask. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_array(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t array_mask[4]);
/* Offline compilation only. The returned mask identifies the slots that
 * require cube TICs. The UMD has no cube resource binding path yet. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_1d(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t[4]);
OSVGPU_COMPILER_API int osvgpu_compiler_compile_cube(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t cube_mask[4]);
/* Resource-free SPIR-V 1.0 SM89 vertex/fragment compilation. Uses the
 * existing ABI 3 output ownership contract and OSVGPU_SHADER_* output stage.
 * Generic vec4 IO uses native location slots. Fragment color is location 0.
 * Caller must configure matching pipeline linkage, viewport and render state.
 * See src/compiler/osvgpu_spirv.inc for the accepted module profile. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv(const struct osvgpu_spirv_request *,
    struct osvgpu_compiled_program *, char *, uint32_t);
/* Compiles a linked pair. On failure neither stage acquires code ownership. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics(
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    struct osvgpu_spirv_graphics *, char *, uint32_t);
/* Resource-aware pair. Initialize graphics as for the original pair.
 * Each stage's cb_mask indexes its slot array and includes the draw-ID
 * slot if draw_ids is nonzero. Zero bytes means no application resource.
 * Set and binding are Vulkan descriptor coordinates, independent of the slot.
 * Push constants have push_constant == 1 and ignore set and binding. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics_resources(
    const struct osvgpu_spirv_request *, const struct osvgpu_spirv_request *,
    struct osvgpu_spirv_graphics_resources *, char *, uint32_t);
/* Resource-aware pair with fragment Texture2D sampling. Initialize
 * resources.graphics as for the original pair. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics_sampled(
    const struct osvgpu_spirv_request *, const struct osvgpu_spirv_request *,
    struct osvgpu_spirv_graphics_sampled *, char *, uint32_t);
/* Compile a single-invocation SPIR-V 1.0 shader with one scalar uint32
 * storage-buffer store. Uses the existing program ownership contract. */
/* Initialize size/abi and native.program.size/abi. See the compute profile
 * specification before consuming the returned code or metadata. */
/* SM5.0 compute token stream with R32_UINT typed UAVs. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_d3d11_compute(
    const uint32_t *tokens, uint32_t count, struct osvgpu_spirv_compute_profile *,
    char *error, uint32_t error_bytes);
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_compute_profile(
    const struct osvgpu_spirv_request *, struct osvgpu_spirv_compute_profile *,
    char *, uint32_t);
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_compute(
    const struct osvgpu_spirv_request *, struct osvgpu_spirv_compute *,
    char *, uint32_t);
/* Offline SM89 physical-store profile. The entry point reads a runtime
 * little-endian GPU address from CB0 bytes 0–7. One invocation stores a uint32
 * at that address. The returned code is not a descriptor-backed dispatch. */
OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_physical_store(
    const struct osvgpu_spirv_request *, struct osvgpu_compiled_program *,
    char *, uint32_t);
OSVGPU_COMPILER_API void osvgpu_compiler_free(struct osvgpu_compiled_program *);
#ifdef __cplusplus
}
#endif
#endif
