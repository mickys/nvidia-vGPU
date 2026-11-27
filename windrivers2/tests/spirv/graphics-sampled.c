/* MIT. Exercise the sampled-resource SM89 compiler export through the DLL. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "osvgpu/compiler.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); \
} } while (0)

typedef int (*compile_fn)(const struct osvgpu_spirv_request *,
    const struct osvgpu_spirv_request *, struct osvgpu_spirv_graphics_sampled *,
    char *, uint32_t);

static compile_fn compile;
static osvgpu_compiler_free_fn release_program;
static uint32_t vs[4096], fs[4096];

static struct osvgpu_spirv_request load(const char *path, uint32_t *words,
    uint32_t stage, const char *entry)
{
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t count = fread(words, sizeof(*words), 4096, file);
    CHECK(count >= 5 && !ferror(file) && feof(file));
    fclose(file);
    return (struct osvgpu_spirv_request){
        sizeof(struct osvgpu_spirv_request), OSVGPU_SPIRV_ABI, stage, 89,
        (uint32_t)count, (uint32_t)strlen(entry), words, entry,
    };
}

static struct osvgpu_spirv_graphics_sampled run(const struct osvgpu_spirv_request *vertex,
    const struct osvgpu_spirv_request *fragment, int expected)
{
    struct osvgpu_spirv_graphics_sampled out = {.resources.graphics = {
        .vertex = {.size = sizeof(out.resources.graphics.vertex), .abi = OSVGPU_COMPILER_ABI},
        .fragment = {.size = sizeof(out.resources.graphics.fragment), .abi = OSVGPU_COMPILER_ABI},
    }};
    char error[256] = {0};
    int status = compile(vertex, fragment, &out, error, sizeof(error));
    printf("graphics sampled compiler status=%d %s\n", status, error);
    CHECK(status == expected);
    if (status) {
        CHECK(error[0] && !out.resources.graphics.vertex.code && !out.resources.graphics.fragment.code);
    } else {
        CHECK(!error[0] && out.resources.graphics.vertex.code && out.resources.graphics.fragment.code);
        CHECK(out.resources.graphics.vertex.sm == 89 && out.resources.graphics.fragment.sm == 89);
        CHECK(!out.resources.graphics.vertex.local_bytes && !out.resources.graphics.fragment.local_bytes);
        CHECK(out.resources.graphics.fragment_inputs == 1);
        CHECK(!out.resources.graphics.fragment.cb_mask && !out.resources.graphics.vertex.sampler_mask);
        for (unsigned i = 1; i < 4; i++)
            CHECK(!out.resources.graphics.fragment.srv_mask[i]);
    }
    return out;
}

static uint32_t *instruction(struct osvgpu_spirv_request req, unsigned op, unsigned ordinal)
{
    uint32_t *words = (uint32_t *)req.code;
    for (unsigned i = 5; i < req.dwords; i += words[i] >> 16)
        if ((words[i] & 65535) == op && !ordinal--) return words + i;
    CHECK(0);
    return NULL;
}

#include "duplicate-type.h"

static void reject(const struct osvgpu_spirv_request *vertex,
    const struct osvgpu_spirv_request *fragment, uint32_t *field, uint32_t value, int expected)
{
    uint32_t saved = *field;
    *field = value;
    run(vertex, fragment, expected);
    *field = saved;
}

static void check_descriptor(struct osvgpu_spirv_descriptor descriptor,
    unsigned set, unsigned binding)
{
    CHECK(descriptor.set == set && descriptor.binding == binding);
}

/* Decode TEX.B on SM89 and distinguish implicit from explicit LOD. */
static void check_samples(const struct osvgpu_compiled_program *program, unsigned expected,
    unsigned expected_handles)
{
    unsigned samples = 0, handles = 0;
    const uint32_t *code = program->code;
    CHECK(program->gprs && program->code_bytes && program->code_bytes % 16 == 0);
    for (unsigned i = 0; i < program->code_bytes / 4; i += 4) {
        const unsigned opcode = code[i] & 0xfff;
        if (opcode == 0x802 && (code[i + 1] & ~127u) == 0x01000080u)
            handles |= 1u << (code[i + 1] & 31u); /* MOV of TIC/TSC handle. */
        if (opcode != 0x361) continue;
        CHECK(code[i + 1] & (1u << 27)); /* Bindless handle. */
        CHECK(((code[i + 2] >> 8) & 15) == 15); /* All four channels. */
        const unsigned lod_mode = (code[i + 2] >> 23) & 7;
        printf("TEX.B lod mode=%u\n", lod_mode);
        CHECK(!(samples & (1u << lod_mode)));
        samples |= 1u << lod_mode;
    }
    CHECK(samples == expected && handles == expected_handles);
}

int main(void)
{
    HMODULE module = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(module);
    FARPROC export = GetProcAddress(module, "osvgpu_compiler_compile_spirv_graphics_sampled");
    CHECK(export && export == GetProcAddress(module, MAKEINTRESOURCEA(10)));
    memcpy(&compile, &export, sizeof(compile));
    export = GetProcAddress(module, "osvgpu_compiler_free");
    memcpy(&release_program, &export, sizeof(release_program));
    CHECK(release_program);

    struct osvgpu_spirv_request vertex = load("sampled-vertex.spv", vs, OSVGPU_SPIRV_VERTEX, "copyPosition");
    struct osvgpu_spirv_request fragment = load("graphics-sampled.spv", fs,
        OSVGPU_SPIRV_FRAGMENT, "combined");
    struct osvgpu_spirv_graphics_sampled out = run(&vertex, &fragment, 0);
    CHECK(out.resources.graphics.fragment.srv_mask[0] == 1);
    CHECK(out.resources.graphics.fragment.sampler_mask == 1);
    check_descriptor(out.fragment.images[0], 3, 27);
    check_descriptor(out.fragment.samplers[0], 3, 27);
    check_samples(&out.resources.graphics.fragment, 1, 1);
    release_program(&out.resources.graphics.vertex);
    release_program(&out.resources.graphics.fragment);

    fragment.entry = "separate";
    fragment.entry_bytes = (uint32_t)strlen(fragment.entry);
    out = run(&vertex, &fragment, 0);
    CHECK(out.resources.graphics.fragment.srv_mask[0] == 3);
    CHECK(out.resources.graphics.fragment.sampler_mask == 1);
    check_descriptor(out.fragment.images[0], 4, 27);
    check_descriptor(out.fragment.images[1], 4, 29);
    check_descriptor(out.fragment.samplers[0], 2, 19);
    check_samples(&out.resources.graphics.fragment, 1 | (1u << 3), 3);
    release_program(&out.resources.graphics.vertex);
    release_program(&out.resources.graphics.fragment);

    vertex = load("vertex.spv", vs, OSVGPU_SPIRV_VERTEX, "copyPosition");
    run(&vertex, &fragment, OSVGPU_COMPILE_UNSUPPORTED); /* vec4/vec2 linkage mismatch. */
    vertex = load("sampled-vertex.spv", vs, OSVGPU_SPIRV_VERTEX, "copyPosition");
    enum { TYPE_IMAGE = 25, LOAD = 61, DECORATE = 71, SAMPLED_IMAGE = 86, SAMPLE_LOD = 88 };
    const int invalid = OSVGPU_COMPILE_INVALID, unsupported = OSVGPU_COMPILE_UNSUPPORTED;
    enum { TYPE_SAMPLER = 26, TYPE_SAMPLED_IMAGE = 27 };
    const unsigned unique_types[] = {TYPE_IMAGE, TYPE_SAMPLER, TYPE_SAMPLED_IMAGE};
    uint32_t malformed[4096];
    for (unsigned i = 0; i < sizeof(unique_types) / sizeof(unique_types[0]); i++) {
        struct osvgpu_spirv_request duplicate = duplicate_type(fragment, unique_types[i], 0,
            malformed, sizeof(malformed) / sizeof(malformed[0]));
        run(&vertex, &duplicate, invalid);
    }
    uint32_t *image = instruction(fragment, TYPE_IMAGE, 0);
    CHECK(image[3] == 1 && !image[5] && !image[6]);
    reject(&vertex, &fragment, &image[3], 3 /* Cube */, unsupported);
    reject(&vertex, &fragment, &image[5], 1, unsupported);
    reject(&vertex, &fragment, &image[6], 1, unsupported);
    reject(&vertex, &fragment, &instruction(fragment, DECORATE, 2)[3], 32, unsupported);
    reject(&vertex, &fragment, &instruction(fragment, DECORATE, 3)[3], 65536, unsupported);
    reject(&vertex, &fragment, &instruction(fragment, DECORATE, 9)[3], 27, invalid);
    reject(&vertex, &fragment, &instruction(fragment, DECORATE, 3)[2],
        34 /* DescriptorSet */, invalid);
    reject(&vertex, &fragment, &instruction(fragment, LOAD, 1)[3], fs[3], invalid);
    reject(&vertex, &fragment, &instruction(fragment, SAMPLED_IMAGE, 0)[4],
        instruction(fragment, LOAD, 3)[2], invalid);
    uint32_t *lod = instruction(fragment, SAMPLE_LOD, 0);
    reject(&vertex, &fragment, &lod[3], instruction(fragment, LOAD, 1)[2], invalid);
    reject(&vertex, &fragment, &lod[4], UINT32_MAX, invalid);
    reject(&vertex, &fragment, &lod[5], 4 /* Grad */, unsupported);
    reject(&vertex, &fragment, &lod[6], lod[4], invalid);

    export = GetProcAddress(module, "osvgpu_compiler_compile_spirv_graphics_resources");
    CHECK(export);
    int (*legacy)(const struct osvgpu_spirv_request *, const struct osvgpu_spirv_request *,
        struct osvgpu_spirv_graphics_resources *, char *, uint32_t);
    memcpy(&legacy, &export, sizeof(legacy));
    vertex = load("vertex.spv", vs, OSVGPU_SPIRV_VERTEX, "copyPosition");
    CHECK(legacy(&vertex, &fragment, &out.resources, NULL, 0) == unsupported);
    CHECK(!out.resources.graphics.vertex.code && !out.resources.graphics.fragment.code);
    return 0;
}
