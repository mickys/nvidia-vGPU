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
/* Compile-only TextureCube.Sample opt-in for the cube-mask entry point. */
#define OSVGPU_COMPILE_CUBE_SAMPLE 32u
/* Require only PS Texture2D.Sample t0/s0 and Texture2DArray.SampleGrad t5/s5.
 * Use the array entry point. Success attests to the pairs before codegen. */
#define OSVGPU_COMPILE_SCENE_PAIRS 64u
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
typedef int (*osvgpu_compiler_compile_fn)(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t);
typedef void (*osvgpu_compiler_free_fn)(struct osvgpu_compiled_program *);
typedef int (*osvgpu_compiler_compile_array_fn)(const struct osvgpu_compile_request *,
    struct osvgpu_compiled_program *, char *, uint32_t, uint32_t array_mask[4]);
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
/* Compile a single-invocation SPIR-V 1.0 shader with one scalar uint32
 * storage-buffer store. Uses the existing program ownership contract. */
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
