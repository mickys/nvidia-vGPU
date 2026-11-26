/* SPDX-License-Identifier: MIT */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define SPV_MAX_IDS 1024
#include "../../src/compiler/osvgpu_spirv_physical_probe.inc"
#ifdef _WIN32
#include <windows.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#endif
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"failure line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
static uint32_t w[4096];
static uint32_t *ins(unsigned op, unsigned ordinal) {
    for (unsigned i=5; i<4096 && w[i]; i+=w[i]>>16)
        if ((w[i]&65535)==op && !ordinal--) return w+i;
    return NULL;
}
int main(int argc, char **argv) {
    CHECK(argc==2); FILE *f=fopen(argv[1],"rb"); CHECK(f);
    size_t bytes=fread(w,1,sizeof(w),f); CHECK(!ferror(f) && feof(f) && bytes%4==0); fclose(f);
    size_t n=bytes/4; CHECK(osvgpu_physical_store_probe(w,n,"main"));
    CHECK(!osvgpu_physical_store_probe(w,n-1,"main"));
    CHECK(!osvgpu_physical_store_probe(w,n,"other"));
    uint32_t *store=ins(62,0), *load=ins(61,0), *convert=ins(120,0), *member=ins(72,0), *constant=ins(43,1);
    CHECK(store && load && convert && member && constant);
    store[4]=8; CHECK(!osvgpu_physical_store_probe(w,n,"main")); store[4]=4;
    store[3]=0; CHECK(!osvgpu_physical_store_probe(w,n,"main")); store[3]=2;
    uint32_t saved=convert[3]; convert[3]=constant[2]; CHECK(!osvgpu_physical_store_probe(w,n,"main")); convert[3]=saved;
    saved=load[3]; load[3]=constant[2]; CHECK(!osvgpu_physical_store_probe(w,n,"main")); load[3]=saved;
    member[4]=8; CHECK(!osvgpu_physical_store_probe(w,n,"main")); member[4]=0;
    constant[3]^=1; CHECK(osvgpu_physical_store_probe(w,n,"main")); constant[3]^=1;
#ifdef _WIN32
    HMODULE dll = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(dll);
    FARPROC symbol = GetProcAddress(dll, "osvgpu_compiler_compile_spirv_physical_store");
    CHECK(symbol && symbol == GetProcAddress(dll, MAKEINTRESOURCEA(8)));
    int (*compile)(const struct osvgpu_spirv_request *, struct osvgpu_compiled_program *,
        char *, uint32_t);
    memcpy(&compile, &symbol, sizeof(compile));
    symbol = GetProcAddress(dll, "osvgpu_compiler_free");
    CHECK(symbol);
    osvgpu_compiler_free_fn release;
    memcpy(&release, &symbol, sizeof(release));
    const struct osvgpu_spirv_request in = {
        sizeof(in), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_COMPUTE, 89, (uint32_t)n, 4, w, "main",
    };
    const struct osvgpu_compiled_program empty = {
        .size = sizeof(empty), .abi = OSVGPU_COMPILER_ABI,
    };
    struct osvgpu_compiled_program out = empty;
    char err[256] = "stale";
    CHECK(!compile(&in, &out, err, sizeof(err)));
    CHECK(!err[0] && out.code && out.code_bytes && out.code_bytes % 16 == 0);
    CHECK(out.sm == 89 && out.stage == OSVGPU_SHADER_COMPUTE && out.cb_mask == 1);
    CHECK(compile(&in, &out, err, sizeof(err)) == OSVGPU_COMPILE_INVALID && out.code);
    struct osvgpu_compiled_program changed = empty;
    constant[3] ^= 1;
    CHECK(!compile(&in, &changed, err, sizeof(err)));
    CHECK(changed.code_bytes != out.code_bytes || memcmp(changed.code, out.code, out.code_bytes));
    constant[3] ^= 1;
    release(&changed);
    release(&out);
    store[4] = 8;
    CHECK(compile(&in, &out, err, sizeof(err)) == OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(err[0] && !out.code && !out.code_bytes);
    store[4] = 4;
    const uint32_t physical_address = convert[3];
    convert[3] = constant[2];
    CHECK(compile(&in, &out, err, sizeof(err)) == OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(err[0] && !out.code && !out.code_bytes);
    convert[3] = physical_address;
    symbol = GetProcAddress(dll, "osvgpu_compiler_compile_spirv_compute");
    CHECK(symbol && symbol == GetProcAddress(dll, MAKEINTRESOURCEA(7)));
    int (*compile_logical)(const struct osvgpu_spirv_request *, struct osvgpu_spirv_compute *,
        char *, uint32_t);
    memcpy(&compile_logical, &symbol, sizeof(compile_logical));
    struct osvgpu_spirv_compute logical = {.program = empty};
    CHECK(compile_logical(&in, &logical, err, sizeof(err)) == OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(err[0] && !logical.program.code && !logical.storage_min_bytes);
    FreeLibrary(dll);
#endif
    puts("physical store code generation and rejection cases passed"); return 0;
}
