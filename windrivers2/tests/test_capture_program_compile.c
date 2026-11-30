/* SPDX-License-Identifier: MIT */
/* The colour pass's two programs through the shader compiler's general compute
 * profile (card #133): the code must fit the miniport's general launch, and the
 * bindings must be the ones capture_program.h documents. Compiles only; nothing
 * runs on a GPU.
 *
 * Usage: test_capture_program_compile <osvgpu-shader-compiler.dll> */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu/capture_program.h"
#include "osvgpu/compiler.h"
#include "osvgpu/spirv_compute.h"
#include "osvgpu/wddm_compute_general_protocol.h"

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s failed\n", __LINE__, #test); \
        return 1; \
    } \
} while (0)

typedef int (*compile_fn)(const struct osvgpu_spirv_request *,
    struct osvgpu_spirv_compute_profile *, char *, uint32_t);

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const HMODULE module = LoadLibraryExA(argv[1], NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    CHECK(module);
    const compile_fn compile = (compile_fn)(void *)GetProcAddress(module,
        "osvgpu_compiler_compile_spirv_compute_profile");
    const osvgpu_compiler_free_fn release = (osvgpu_compiler_free_fn)(void *)
        GetProcAddress(module, "osvgpu_compiler_free");
    CHECK(compile && release);
    for (int plane = 0; plane < 2; ++plane) {
        static uint32_t words[OSVGPU_CAPTURE_SPIRV_WORDS];
        const size_t count = osvgpu_capture_spirv((enum osvgpu_capture_plane)plane, words,
                                                  OSVGPU_CAPTURE_SPIRV_WORDS);
        CHECK(count);
        const struct osvgpu_spirv_request request = {
            .size = sizeof(request), .abi = OSVGPU_SPIRV_ABI, .stage = OSVGPU_SPIRV_COMPUTE,
            .sm = 89, .code = words, .dwords = (uint32_t)count, .entry = "main",
            .entry_bytes = 4,
        };
        static struct osvgpu_spirv_compute_profile compiled;
        memset(&compiled, 0, sizeof(compiled));
        compiled.size = sizeof(compiled);
        compiled.abi = OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI;
        compiled.native.program.size = sizeof(compiled.native.program);
        compiled.native.program.abi = OSVGPU_COMPILER_ABI;
        char error[256] = {0};
        const int status = compile(&request, &compiled, error, sizeof(error));
        if (status) {
            fprintf(stderr, "%s: compiler result %d (%s)\n", plane ? "chroma" : "luma",
                    status, error);
            return 1;
        }
        const struct osvgpu_spirv_compute *native = &compiled.native;
        printf("%s: %zu SPIR-V words, %zu code bytes, %u GPRs, local %u,%u,%u, "
               "storage %u, accesses %u\n", plane ? "chroma" : "luma", count,
               (size_t)native->program.code_bytes, native->program.gprs,
               native->local_size[0], native->local_size[1], native->local_size[2],
               compiled.storage_count, compiled.access_count);
        for (unsigned i = 0; i < compiled.access_count; ++i)
            printf("  access slot %u binding %u mode %u offset %u bytes %u stride %u\n",
                   compiled.accesses[i].slot,
                   compiled.storage[compiled.accesses[i].slot].binding,
                   compiled.accesses[i].access, compiled.accesses[i].offset,
                   compiled.accesses[i].bytes, compiled.accesses[i].stride);
        CHECK(native->program.code && native->program.code_bytes &&
              !(native->program.code_bytes & 15u) &&
              native->program.code_bytes <= OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES);
        CHECK(!native->program.local_bytes && !native->shared_bytes &&
              !native->control_barriers);
        CHECK(native->local_size[0] == OSVGPU_CAPTURE_LOCAL_SIZE &&
              native->local_size[1] == 1 && native->local_size[2] == 1);
        CHECK(compiled.storage_count == 3 && !compiled.reads_num_workgroups &&
              compiled.access_count == (plane ? 12u : 7u));
        for (unsigned i = 0; i < compiled.access_count; ++i) {
            const struct osvgpu_spirv_storage_access *access = &compiled.accesses[i];
            const struct osvgpu_spirv_descriptor *at = &compiled.storage[access->slot];
            CHECK(!at->set && at->binding < 3 && access->bytes == 4);
            /* Only the parameters are read at fixed places. */
            CHECK(access->stride == (at->binding == 2 ? 0u : 4u));
            CHECK(access->access == (at->binding == 1 ? OSVGPU_SPIRV_COMPUTE_WRITE :
                                                        OSVGPU_SPIRV_COMPUTE_READ));
        }
        release(&compiled.native.program);
    }
    puts("capture colour pass compiles: PASS");
    return 0;
}
