/* MIT. Load the production DLL and exercise the direct binary ABI. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"

typedef int (*compile_fn)(const struct osvgpu_spirv_request *,
    struct osvgpu_compiled_program *, char *, uint32_t);
static compile_fn compile_spirv;
static osvgpu_compiler_free_fn release_program;

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    exit(1); \
} } while (0)

static uint32_t words[4096];
static struct osvgpu_spirv_request load(const char *path, uint32_t stage, const char *name)
{
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t bytes = fread(words, 1, sizeof(words), file);
    CHECK(!ferror(file) && feof(file) && bytes % 4 == 0);
    fclose(file);
    return (struct osvgpu_spirv_request){
        sizeof(struct osvgpu_spirv_request), OSVGPU_SPIRV_ABI, stage, 89,
        (uint32_t)(bytes / 4), (uint32_t)strlen(name), words, name,
    };
}

static struct osvgpu_compiled_program run(struct osvgpu_spirv_request in, int expected)
{
    struct osvgpu_compiled_program out = {.size = sizeof(out), .abi = OSVGPU_COMPILER_ABI};
    char error[256] = "stale";
    int status = compile_spirv(&in, &out, error, sizeof(error));
    printf("stage=%u entry=%.*s status=%d %s\n", in.stage, (int)in.entry_bytes, in.entry, status, error);
    CHECK(status == expected);
    if (expected) {
        CHECK(error[0] && !out.code && !out.code_bytes && !out.gprs);
    } else {
        CHECK(!error[0] && out.code && out.code_bytes && out.code_bytes % 16 == 0);
        CHECK(out.size == sizeof(out) && out.abi == OSVGPU_COMPILER_ABI);
        CHECK(out.sm == 89 && out.gprs && !out.local_bytes);
        CHECK(out.stage == (in.stage == OSVGPU_SPIRV_VERTEX ? OSVGPU_SHADER_VERTEX : OSVGPU_SHADER_PIXEL));
        CHECK(!out.cb_mask && !out.sampler_mask);
        for (unsigned i = 0; i < 4; i++) CHECK(!out.srv_mask[i] && !out.buffer_mask[i]);
        CHECK(memcmp(out.sph, (uint32_t[32]){0}, sizeof(out.sph)));
        printf("native bytes=%u gprs=%u sph0=%08x\n", out.code_bytes, out.gprs, out.sph[0]);
    }
    return out;
}

int main(void)
{
    HMODULE module = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(module);
    FARPROC export = GetProcAddress(module, "osvgpu_compiler_compile_spirv");
    memcpy(&compile_spirv, &export, sizeof(compile_spirv));
    export = GetProcAddress(module, "osvgpu_compiler_free");
    memcpy(&release_program, &export, sizeof(release_program));
    CHECK(compile_spirv && release_program);
    CHECK(export == GetProcAddress(module, MAKEINTRESOURCEA(4)));
    CHECK(GetProcAddress(module, "osvgpu_compiler_compile") ==
        GetProcAddress(module, MAKEINTRESOURCEA(1)));

    struct osvgpu_spirv_request vertex = load("vertex.spv", OSVGPU_SPIRV_VERTEX, "copyPosition");
    struct osvgpu_compiled_program copy = run(vertex, 0);
    CHECK(compile_spirv(&vertex, &copy, NULL, 0) == OSVGPU_COMPILE_INVALID && copy.code);
    vertex.entry = "offsetPosition";
    vertex.entry_bytes = (uint32_t)strlen(vertex.entry);
    struct osvgpu_compiled_program offset = run(vertex, 0);
    CHECK(copy.code_bytes != offset.code_bytes || memcmp(copy.code, offset.code, copy.code_bytes));
    release_program(&copy);
    release_program(&offset);
    CHECK(!copy.code && !offset.code && copy.abi == OSVGPU_COMPILER_ABI);
    vertex.entry_bytes--;
    run(vertex, OSVGPU_COMPILE_INVALID);
    vertex.entry_bytes++;
    vertex.stage = OSVGPU_SPIRV_FRAGMENT;
    run(vertex, OSVGPU_COMPILE_UNSUPPORTED);
    vertex.stage = 5; /* GLCompute */
    run(vertex, OSVGPU_COMPILE_UNSUPPORTED);
    vertex.stage = OSVGPU_SPIRV_VERTEX;
    static const char copy_name[] = {'c','o','p','y','P','o','s','i','t','i','o','n'};
    vertex.entry = copy_name;
    vertex.entry_bytes = sizeof(copy_name);
    copy = run(vertex, 0);
    release_program(&copy);

    /* Corrupt the second entry's final store operand while selecting the first. */
    words[vertex.dwords - 3] = words[3];
    run(vertex, OSVGPU_COMPILE_INVALID);

    struct osvgpu_spirv_request frag = load("fragment.spv", OSVGPU_SPIRV_FRAGMENT, "shade");
    struct osvgpu_compiled_program color = run(frag, 0);
    release_program(&color);
    uint32_t magic = words[0];
    words[0] = 0;
    run(frag, OSVGPU_COMPILE_INVALID);
    words[0] = magic;
    words[frag.dwords - 1] = 0;
    run(frag, OSVGPU_COMPILE_INVALID);
    frag.dwords--;
    run(frag, OSVGPU_COMPILE_INVALID);

    run(load("uniform.spv", OSVGPU_SPIRV_FRAGMENT, "shade"), OSVGPU_COMPILE_UNSUPPORTED);
    FreeLibrary(module);
    return 0;
}
