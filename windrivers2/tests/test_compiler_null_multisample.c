/* SPDX-License-Identifier: MIT */
/* Shaders that declare a texture whose slot is always empty: a multisampled one
 * (card #188: devices can create multisampled resources, but none can bind one
 * as a shader resource) and a Texture3D (card #216: no device can create one).
 * OSVGPU_COMPILE_NULL_MULTISAMPLE and OSVGPU_COMPILE_NULL_VOLUME through a
 * compiler DLL built from the tree. The shaders are compiled by d3dcompiler_47
 * and handed to the compiler as the D3D10 DDI hands them over: the token
 * stream and the signatures.
 *
 *   make compiler-null-multisample-test, then
 *   test_compiler_null_multisample.exe <osvgpu-shader-compiler.dll>
 *
 * Also TextureCube's size query through the cube entry point (card #331): the
 * shader claims the slot as a cube. The user-mode driver draws it only with the
 * slot empty.
 *
 * And Texture1D under OSVGPU_COMPILE_ZERO_1D (card #343): its reads give zero,
 * the slot stays claimed and no sampler is, in vertex and pixel shaders; 1D
 * arrays and comparisons stay refused.
 *
 * And Texture1D's size query with a view bound (card #216), through the 1D
 * entry point as the user-mode driver calls it when built with
 * OSVGPU_INTERNAL_TILED_RGBA32_1D=1 (OSVGPU_COMPILE_SAMPLE_1D, no ZERO_1D): the
 * query claims the slot as 1D, with no sampler, and is not the zero shader. The
 * shapes that entry point already took or refused come out as before; each log
 * line carries a hash of the SM89 code so that two compilers can be compared.
 *
 * Checked, for each of the first two: without its flag each shader is refused as
 * unsupported; with it, it compiles, claims no such slot, and a shader whose
 * result comes only from such a slot gives the same SM89 bytes as one that
 * returns zero. A shader without such a texture gives the same bytes with and
 * without the flags. The SM89 code is not run. */
#include <stdbool.h>
#include <windows.h>
#include <d3dcompiler.h>
#include <d3d11shader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static osvgpu_compiler_compile_fn compile;
static osvgpu_compiler_free_fn release;
static osvgpu_compiler_compile_cube_fn compile_cube;
static osvgpu_compiler_compile_1d_fn compile_1d;
static uint32_t stage = OSVGPU_SHADER_PIXEL;

struct result {
    int status;
    struct osvgpu_compiled_program program;
    unsigned char code[4096];
    uint32_t cube_mask[4];
    uint32_t texture_1d_mask[4];
};

static struct result run(const char *name, const char *source, const char *profile,
                         uint32_t extra_flags)
{
    ID3DBlob *blob = NULL, *messages = NULL;
    const HRESULT hr = D3DCompile(source, strlen(source), name, NULL, NULL, "main",
        profile, 0, 0, &blob, &messages);
    if (FAILED(hr)) {
        printf("%s: D3DCompile 0x%08lx %s\n", name, (unsigned long)hr,
            messages ? (const char *)messages->lpVtbl->GetBufferPointer(messages) : "");
        exit(2);
    }
    const unsigned char *bytes = blob->lpVtbl->GetBufferPointer(blob);
    const uint32_t *header = (const uint32_t *)bytes;
    const uint32_t *tokens = NULL;
    uint32_t dwords = 0;
    CHECK(!memcmp(bytes, "DXBC", 4));
    for (uint32_t i = 0; i < header[7]; ++i) {
        const unsigned char *chunk = bytes + header[8 + i];
        if (!memcmp(chunk, "SHDR", 4) || !memcmp(chunk, "SHEX", 4)) {
            tokens = (const uint32_t *)(chunk + 8);
            dwords = ((const uint32_t *)chunk)[1] / 4u;
        }
    }
    CHECK(tokens != NULL);

    ID3D11ShaderReflection *reflection = NULL;
    CHECK(SUCCEEDED(D3DReflect(bytes, blob->lpVtbl->GetBufferSize(blob),
        &IID_ID3D11ShaderReflection, (void **)&reflection)));
    D3D11_SHADER_DESC desc;
    CHECK(SUCCEEDED(reflection->lpVtbl->GetDesc(reflection, &desc)));
    struct osvgpu_compiler_signature inputs[16], outputs[16];
    CHECK(desc.InputParameters <= 16 && desc.OutputParameters <= 16);
    for (UINT i = 0; i < desc.InputParameters; ++i) {
        D3D11_SIGNATURE_PARAMETER_DESC p;
        CHECK(SUCCEEDED(reflection->lpVtbl->GetInputParameterDesc(reflection, i, &p)));
        inputs[i] = (struct osvgpu_compiler_signature){p.SystemValueType, p.Register, p.Mask};
    }
    for (UINT i = 0; i < desc.OutputParameters; ++i) {
        D3D11_SIGNATURE_PARAMETER_DESC p;
        CHECK(SUCCEEDED(reflection->lpVtbl->GetOutputParameterDesc(reflection, i, &p)));
        /* The DDI gives SV_Target no system value. */
        outputs[i] = (struct osvgpu_compiler_signature){
            p.SystemValueType == D3D_NAME_TARGET ? 0 : p.SystemValueType, p.Register, p.Mask};
    }
    reflection->lpVtbl->Release(reflection);

    struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI,
        .stage = stage, .sm = 89, .dwords = dwords,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS | extra_flags,
        .code = tokens, .inputs = inputs, .outputs = outputs,
        .input_count = desc.InputParameters, .output_count = desc.OutputParameters,
    };
    struct result r = {0};
    r.program.size = sizeof(r.program);
    r.program.abi = OSVGPU_COMPILER_ABI;
    char error[512] = {0};
    r.status = extra_flags & OSVGPU_COMPILE_CUBE_SAMPLE ?
        compile_cube(&request, &r.program, error, sizeof(error), r.cube_mask) :
        extra_flags & OSVGPU_COMPILE_SAMPLE_1D ?
        compile_1d(&request, &r.program, error, sizeof(error), r.texture_1d_mask) :
        compile(&request, &r.program, error, sizeof(error));
    uint32_t hash = 2166136261u; /* FNV-1a of the code, header and register count */
    for (uint32_t i = 0; !r.status && i < r.program.code_bytes; ++i)
        hash = (hash ^ ((const unsigned char *)r.program.code)[i]) * 16777619u;
    for (uint32_t i = 0; !r.status && i < sizeof(r.program.sph); ++i)
        hash = (hash ^ ((const unsigned char *)r.program.sph)[i]) * 16777619u;
    if (!r.status)
        hash = (hash ^ r.program.gprs) * 16777619u;
    printf("%s %s flags=0x%x status=%d code=%u srv=%08x samplers=%08x 1d=%08x fnv=%08x %s\n",
        name, profile, request.flags, r.status, r.status ? 0 : r.program.code_bytes,
        r.status ? 0 : r.program.srv_mask[0], r.status ? 0 : r.program.sampler_mask,
        r.status ? 0 : r.texture_1d_mask[0], r.status ? 0 : hash, error);
    if (!r.status) {
        CHECK(r.program.code_bytes && r.program.code_bytes <= sizeof(r.code));
        memcpy(r.code, r.program.code, r.program.code_bytes);
        /* The free entry clears the structure it is given. */
        const struct osvgpu_compiled_program kept = r.program;
        release(&r.program);
        r.program = kept;
        r.program.code = NULL;
    }
    blob->lpVtbl->Release(blob);
    return r;
}

static bool same_code(const struct result *a, const struct result *b)
{
    return !a->status && !b->status && a->program.code_bytes &&
        a->program.code_bytes == b->program.code_bytes &&
        !memcmp(a->code, b->code, a->program.code_bytes) &&
        a->program.gprs == b->program.gprs &&
        !memcmp(a->program.sph, b->program.sph, sizeof(a->program.sph));
}

static const char zero_shader[] =
    "float4 main(float4 p : SV_Position) : SV_Target { return float4(0, 0, 0, 0); }";

#define CUBE "TextureCube<float4> t : register(t3); SamplerState s : register(s2);\n" \
    "float4 main(float4 p : SV_Position) : SV_Target { float3 c = p.xyz / 64; "
static void check_cube_sampling(void)
{
    const uint32_t flags = OSVGPU_COMPILE_CUBE_SAMPLE | OSVGPU_COMPILE_NULL_MULTISAMPLE |
        OSVGPU_COMPILE_NULL_VOLUME;
    const struct { const char *name, *source; } cases[] = {
        {"cube-sample", CUBE "return t.Sample(s, c); }"},
        {"cube-level-zero", CUBE "return t.SampleLevel(s, c, 0); }"},
        {"cube-level", CUBE "return t.SampleLevel(s, c, p.x / 64); }"},
        {"cube-grad", CUBE "return t.SampleGrad(s, c, c.yzx, c.zxy); }"},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const struct result compiled = run(cases[i].name, cases[i].source, "ps_4_0", flags);
        CHECK(!compiled.status && compiled.program.code_bytes && compiled.program.srv_mask[0] == 8u &&
              compiled.cube_mask[0] == 8u && compiled.program.sampler_mask == 4u);
    }
    puts("COMPILER_CUBE_SAMPLING=PASS cases=4");
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 || (argc == 3 && !strcmp(argv[2], "--cube-only")));
    HMODULE dll = LoadLibraryA(argv[1]);
    CHECK(dll != NULL);
    compile = (osvgpu_compiler_compile_fn)(void *)GetProcAddress(dll, "osvgpu_compiler_compile");
    release = (osvgpu_compiler_free_fn)(void *)GetProcAddress(dll, "osvgpu_compiler_free");
    compile_cube = (osvgpu_compiler_compile_cube_fn)(void *)GetProcAddress(dll,
        "osvgpu_compiler_compile_cube");
    compile_1d = (osvgpu_compiler_compile_1d_fn)(void *)GetProcAddress(dll,
        "osvgpu_compiler_compile_1d");
    CHECK(compile && release && compile_cube && compile_1d);
    if (argc == 3) {
        check_cube_sampling();
        FreeLibrary(dll);
        return 0;
    }


    const struct result uint_load = run("uint-load", "Texture2D<uint4> tex : register(t0);"
        "float4 main(float4 p : SV_Position) : SV_Target { return tex.Load(int3(uint2(p.xy)%2,0))/255.0; }",
        "ps_4_0", 0);
    CHECK(!uint_load.status && uint_load.program.srv_mask[0] == 1 && !uint_load.program.sampler_mask);

    /* The two cases of the card, then the other shapes. Each returns only what
     * the empty slot gives. */
    const struct { const char *name, *profile, *source; } empty_only[] = {
        {"load-4.0", "ps_4_0",
         "Texture2DMS<float4, 4> t : register(t0);\n"
         "float4 main(float4 p : SV_Position) : SV_Target { return t.Load(int2(p.xy), 0); }"},
        {"load-4.1", "ps_4_1",
         "Texture2DMS<float4, 4> t : register(t0);\n"
         "float4 main(float4 p : SV_Position) : SV_Target { return t.Load(int2(p.xy), 3); }"},
        {"load-array", "ps_4_1",
         "Texture2DMSArray<float4, 4> t : register(t2);\n"
         "float4 main(float4 p : SV_Position) : SV_Target { return t.Load(int3(p.xy, 1), 2); }"},
        {"load-uint", "ps_4_0",
         "Texture2DMS<uint4, 4> t : register(t5);\n"
         "float4 main(float4 p : SV_Position) : SV_Target { return float4(t.Load(int2(p.xy), 1)); }"},
        /* No declared sample count: FXC asks with sampleinfo. */
        {"dimensions", "ps_4_1",
         "Texture2DMS<float4> t : register(t0);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  uint w, h, s; t.GetDimensions(w, h, s); return float4(w, h, s, 0); }"},
    };
    const struct result zero40 = run("zero", zero_shader, "ps_4_0",
        OSVGPU_COMPILE_NULL_MULTISAMPLE);
    const struct result zero41 = run("zero", zero_shader, "ps_4_1",
        OSVGPU_COMPILE_NULL_MULTISAMPLE);
    CHECK(!zero40.status && !zero41.status);
    for (unsigned i = 0; i < sizeof(empty_only) / sizeof(empty_only[0]); ++i) {
        const struct result without = run(empty_only[i].name, empty_only[i].source,
            empty_only[i].profile, 0);
        CHECK(without.status == OSVGPU_COMPILE_UNSUPPORTED);
        const struct result with = run(empty_only[i].name, empty_only[i].source,
            empty_only[i].profile, OSVGPU_COMPILE_NULL_MULTISAMPLE);
        CHECK(!with.status && !with.program.srv_mask[0] && !with.program.srv_mask[1] &&
              !with.program.sampler_mask);
        CHECK(same_code(&with, strcmp(empty_only[i].profile, "ps_4_0") ? &zero41 : &zero40));
    }

    /* With a declared count, FXC writes the count into the bytecode itself
     * ("mov o0.zw, l(0,0,4.000000,0)"), so only the size is read from the slot. */
    static const char declared[] =
        "Texture2DMS<float4, 4> t : register(t0);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  uint w, h, s; t.GetDimensions(w, h, s); return float4(w, h, s, 0); }";
    const struct result four = run("four",
        "float4 main(float4 p : SV_Position) : SV_Target { return float4(0, 0, 4, 0); }",
        "ps_4_1", OSVGPU_COMPILE_NULL_MULTISAMPLE);
    CHECK(run("dimensions-declared", declared, "ps_4_1", 0).status ==
          OSVGPU_COMPILE_UNSUPPORTED);
    const struct result sized = run("dimensions-declared", declared, "ps_4_1",
        OSVGPU_COMPILE_NULL_MULTISAMPLE);
    CHECK(!sized.status && !sized.program.srv_mask[0] && same_code(&sized, &four));
    CHECK(!same_code(&four, &zero41)); /* the comparison can tell them apart */

    /* A sampled single-sample texture beside the empty slot keeps its slot. */
    static const char mixed[] =
        "Texture2DMS<float4, 4> m : register(t0);\n"
        "Texture2D a : register(t1); SamplerState s : register(s0);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  return a.Sample(s, p.xy / 64) + m.Load(int2(p.xy), 0); }";
    CHECK(run("mixed", mixed, "ps_4_0", 0).status == OSVGPU_COMPILE_UNSUPPORTED);
    const struct result both = run("mixed", mixed, "ps_4_0", OSVGPU_COMPILE_NULL_MULTISAMPLE);
    CHECK(!both.status && both.program.srv_mask[0] == 2u && both.program.sampler_mask == 1u);

    /* No multisampled texture: the flag changes nothing. */
    static const char plain[] =
        "Texture2D a : register(t1); SamplerState s : register(s0);\n"
        "float4 main(float4 p : SV_Position) : SV_Target { return a.Sample(s, p.xy / 64); }";
    const struct result before = run("plain", plain, "ps_4_0", 0);
    const struct result after = run("plain", plain, "ps_4_0", OSVGPU_COMPILE_NULL_MULTISAMPLE);
    CHECK(!before.status && before.program.srv_mask[0] == 2u && same_code(&before, &after));
    puts("COMPILER_NULL_MULTISAMPLE=PASS");

    /* Texture3D: the reads and queries Direct3D has on it, CalculateLevelOfDetail
     * among them (card #271). The other flag does not admit them. */
#define VOLUME "Texture3D<float4> t : register(t0); SamplerState s : register(s3);\n" \
    "float4 main(float4 p : SV_Position) : SV_Target { float3 c = p.xyz / 64; "
    const struct { const char *name, *profile, *source; } volumes[] = {
        {"volume-sample", "ps_4_0", VOLUME "return t.Sample(s, c); }"},
        {"volume-sample-offset", "ps_4_0",
         VOLUME "return t.Sample(s, c, int3(1, -1, 1)); }"},
        {"volume-bias", "ps_4_0", VOLUME "return t.SampleBias(s, c, p.x / 64); }"},
        {"volume-level", "ps_4_0", VOLUME "return t.SampleLevel(s, c, p.x / 64); }"},
        {"volume-grad", "ps_4_0", VOLUME "return t.SampleGrad(s, c, c.yzx, c.zxy); }"},
        {"volume-load", "ps_4_0", VOLUME "return t.Load(int4(p.xyz, p.w)); }"},
        {"volume-load-uint", "ps_4_0",
         "Texture3D<uint4> t : register(t7);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  return float4(t.Load(int4(p.xy, 1, 0))); }"},
        {"volume-size", "ps_4_0",
         VOLUME "uint w, h, d, m; t.GetDimensions((uint)p.x, w, h, d, m);\n"
         "  return float4(w, h, d, m) + 0 * c.x; }"},
        {"volume-lod", "ps_4_1", VOLUME "return t.CalculateLevelOfDetail(s, c); }"},
        {"volume-lod-unclamped", "ps_4_1",
         VOLUME "return t.CalculateLevelOfDetailUnclamped(s, c); }"},
    };
    for (unsigned i = 0; i < sizeof(volumes) / sizeof(volumes[0]); ++i) {
        CHECK(run(volumes[i].name, volumes[i].source, volumes[i].profile,
                  OSVGPU_COMPILE_NULL_MULTISAMPLE).status == OSVGPU_COMPILE_UNSUPPORTED);
        const struct result with = run(volumes[i].name, volumes[i].source,
            volumes[i].profile, OSVGPU_COMPILE_NULL_VOLUME);
        CHECK(!with.status && !with.program.srv_mask[0] && !with.program.srv_mask[1] &&
              !with.program.sampler_mask);
        CHECK(same_code(&with, &zero40));
    }
    /* The multisampled flag's cases are refused with only the volume one. */
    CHECK(run(empty_only[0].name, empty_only[0].source, empty_only[0].profile,
              OSVGPU_COMPILE_NULL_VOLUME).status == OSVGPU_COMPILE_UNSUPPORTED);
    /* A 2D sample beside the empty volume keeps its slot and its sampler. */
    static const char beside[] =
        "Texture3D v : register(t0);\n"
        "Texture2D a : register(t1); SamplerState s : register(s0);\n"
        "SamplerState other : register(s1);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  return a.Sample(s, p.xy / 64) + v.Sample(other, p.xyz / 64); }";
    CHECK(run("beside", beside, "ps_4_0", 0).status == OSVGPU_COMPILE_UNSUPPORTED);
    const struct result kept = run("beside", beside, "ps_4_0", OSVGPU_COMPILE_NULL_VOLUME);
    CHECK(!kept.status && kept.program.srv_mask[0] == 2u && kept.program.sampler_mask == 1u);
    const struct result untouched = run("plain", plain, "ps_4_0", OSVGPU_COMPILE_NULL_VOLUME);
    CHECK(same_code(&before, &untouched));
    puts("COMPILER_NULL_VOLUME=PASS");

    /* TextureCube.GetDimensions in a pixel shader (card #331): refused by the
     * plain entry point; through the cube one the slot is claimed, as a cube,
     * with no sampler. The flags the user-mode driver always adds ride along.
     * The result depends on the query, so it is not the zero shader's. */
    const uint32_t cube_flags = OSVGPU_COMPILE_CUBE_SAMPLE | OSVGPU_COMPILE_NULL_MULTISAMPLE |
        OSVGPU_COMPILE_NULL_VOLUME;
    const struct { const char *name, *profile, *source; } cube_queries[] = {
        {"cube-size", "ps_4_0",
         CUBE "uint w, h; t.GetDimensions(w, h); return float4(w, h, 0, 0) + 0 * c.x; }"},
        {"cube-size-mips", "ps_4_0",
         CUBE "uint w, h, m; t.GetDimensions((uint)p.x, w, h, m);\n"
         "  return float4(w, h, m, 0) + 0 * c.x; }"},
        {"cube-levels", "ps_4_1",
         CUBE "uint w, h, m; t.GetDimensions(0, w, h, m); return float4(m, 0, 0, 0) + 0 * c.x; }"},
    };
    for (unsigned i = 0; i < sizeof(cube_queries) / sizeof(cube_queries[0]); ++i) {
        CHECK(run(cube_queries[i].name, cube_queries[i].source, cube_queries[i].profile,
                  OSVGPU_COMPILE_NULL_MULTISAMPLE | OSVGPU_COMPILE_NULL_VOLUME).status ==
              OSVGPU_COMPILE_UNSUPPORTED);
        const struct result with = run(cube_queries[i].name, cube_queries[i].source,
            cube_queries[i].profile, cube_flags);
        CHECK(!with.status && with.program.srv_mask[0] == 8u && !with.program.srv_mask[1] &&
              with.cube_mask[0] == 8u && !with.cube_mask[1] && !with.program.sampler_mask);
        CHECK(!same_code(&with, &zero40));
    }
    /* The same bytes as a Texture2D's query of the same slot, which the plain
     * entry point takes. */
#define FLAT "Texture2D<float4> t : register(t3);\n" \
    "float4 main(float4 p : SV_Position) : SV_Target { uint w, h, m; "
#define CUBED "TextureCube<float4> t : register(t3);\n" \
    "float4 main(float4 p : SV_Position) : SV_Target { uint w, h, m; "
    static const char *const queries[2] = {
        "t.GetDimensions(w, h); return float4(w, h, 0, 0); }",
        "t.GetDimensions((uint)p.x, w, h, m); return float4(w, h, m, 0); }"};
    for (unsigned i = 0; i < 2; ++i) {
        char flat_source[512], cube_source[512];
        snprintf(flat_source, sizeof(flat_source), FLAT "%s", queries[i]);
        snprintf(cube_source, sizeof(cube_source), CUBED "%s", queries[i]);
        const struct result flat = run("flat-query", flat_source, "ps_4_0",
            OSVGPU_COMPILE_NULL_MULTISAMPLE | OSVGPU_COMPILE_NULL_VOLUME);
        const struct result cubed = run("cube-query", cube_source, "ps_4_0", cube_flags);
        CHECK(!flat.status && !cubed.status && flat.program.srv_mask[0] == 8u &&
              !flat.cube_mask[0] && cubed.cube_mask[0] == 8u);
        CHECK(same_code(&flat, &cubed));
    }
#undef CUBED
#undef FLAT
    /* A 2D sample beside the query keeps its slot and sampler and is no cube. */
    static const char with_sample[] =
        "TextureCube e : register(t0);\n"
        "Texture2D a : register(t1); SamplerState s : register(s0);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  uint w, h; e.GetDimensions(w, h); return a.Sample(s, p.xy / 64) + float4(w, h, 0, 0); }";
    const struct result queried = run("cube-size-beside-2d", with_sample, "ps_4_0", cube_flags);
    CHECK(!queried.status && queried.program.srv_mask[0] == 3u && queried.cube_mask[0] == 1u &&
          queried.program.sampler_mask == 1u);
    check_cube_sampling();

    /* Still refused through the cube entry point: the other cube sampling variants, the
     * size query of a cube array, and a cube's size in a vertex shader. */
    const struct { const char *name, *profile, *source; } cube_refused[] = {
        {"cube-bias", "ps_4_0", CUBE "return t.SampleBias(s, c, p.x / 64); }"},
        {"cube-compare", "ps_4_0",
         "TextureCube<float> t : register(t3); SamplerComparisonState s : register(s2);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  return t.SampleCmp(s, p.xyz / 64, p.w); }"},
        {"cube-compare-zero", "ps_4_0",
         "TextureCube<float> t : register(t3); SamplerComparisonState s : register(s2);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  return t.SampleCmpLevelZero(s, p.xyz / 64, p.w); }"},
        {"cube-gather", "ps_4_1", CUBE "return t.Gather(s, c); }"},
        {"cube-lod", "ps_4_1", CUBE "return t.CalculateLevelOfDetail(s, c); }"},
        {"cube-array-size", "ps_4_1",
         "TextureCubeArray t : register(t3);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  uint w, h, n; t.GetDimensions(w, h, n); return float4(w, h, n, 0); }"},
    };
    for (unsigned i = 0; i < sizeof(cube_refused) / sizeof(cube_refused[0]); ++i)
        CHECK(run(cube_refused[i].name, cube_refused[i].source, cube_refused[i].profile,
                  cube_flags).status == OSVGPU_COMPILE_UNSUPPORTED);
    stage = OSVGPU_SHADER_VERTEX;
    CHECK(run("cube-size-vertex",
        "TextureCube t : register(t3);\n"
        "float4 main(float4 p : POSITION) : SV_Position {\n"
        "  uint w, h; t.GetDimensions(w, h); return p + float4(w, h, 0, 0); }",
        "vs_4_0", cube_flags).status == OSVGPU_COMPILE_UNSUPPORTED);
    stage = OSVGPU_SHADER_PIXEL;
#undef CUBE
    puts("COMPILER_CUBE_QUERY=PASS");

    /* Texture1D (card #343): refused without the flag, the other two flags set
     * or not; with it the shader compiles to the zero shader's bytes, claims its
     * slot in srv_mask and no sampler. */
    const uint32_t without_1d = OSVGPU_COMPILE_NULL_MULTISAMPLE | OSVGPU_COMPILE_NULL_VOLUME;
    const uint32_t with_1d = without_1d | OSVGPU_COMPILE_ZERO_1D;
#define LINE "Texture1D<float4> t : register(t3); SamplerState s : register(s2);\n" \
    "float4 main(float4 p : SV_Position) : SV_Target { float c = p.x / 64; "
    const struct { const char *name, *profile, *source; } lines[] = {
        {"1d-sample", "ps_4_0", LINE "return t.Sample(s, c); }"},
        {"1d-sample-offset", "ps_4_0", LINE "return t.Sample(s, c, 1); }"},
        {"1d-bias", "ps_4_0", LINE "return t.SampleBias(s, c, p.y / 64); }"},
        {"1d-level", "ps_4_0", LINE "return t.SampleLevel(s, c, p.y / 64); }"},
        {"1d-grad", "ps_4_0", LINE "return t.SampleGrad(s, c, p.y, p.z); }"},
        {"1d-load", "ps_4_0", LINE "return t.Load(int2(p.xy)) + 0 * c; }"},
        {"1d-load-uint", "ps_4_0",
         "Texture1D<uint4> t : register(t3);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  return float4(t.Load(int2(p.x, 0))); }"},
        {"1d-size", "ps_4_0",
         LINE "uint w, m; t.GetDimensions((uint)p.y, w, m); return float4(w, m, 0, 0) + 0 * c; }"},
        {"1d-width", "ps_4_0",
         LINE "uint w; t.GetDimensions(w); return float4(w, 0, 0, 0) + 0 * c; }"},
        {"1d-lod", "ps_4_1", LINE "return t.CalculateLevelOfDetail(s, c); }"},
        {"1d-lod-unclamped", "ps_4_1",
         LINE "return t.CalculateLevelOfDetailUnclamped(s, c); }"},
    };
    for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i) {
        CHECK(run(lines[i].name, lines[i].source, lines[i].profile, without_1d).status ==
              OSVGPU_COMPILE_UNSUPPORTED);
        const struct result with = run(lines[i].name, lines[i].source, lines[i].profile,
                                       with_1d);
        CHECK(!with.status && with.program.srv_mask[0] == 8u && !with.program.srv_mask[1] &&
              !with.program.srv_mask[2] && !with.program.srv_mask[3] &&
              !with.program.buffer_mask[0] && !with.program.sampler_mask);
        CHECK(same_code(&with, &zero40));
    }
    /* A 2D sample beside it keeps its slot and its sampler; the 1D slot is
     * claimed without one. */
    static const char line_beside[] =
        "Texture1D v : register(t0);\n"
        "Texture2D a : register(t1); SamplerState s : register(s0);\n"
        "SamplerState other : register(s1);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  return a.Sample(s, p.xy / 64) + v.Sample(other, p.x / 64); }";
    CHECK(run("1d-beside", line_beside, "ps_4_0", without_1d).status ==
          OSVGPU_COMPILE_UNSUPPORTED);
    const struct result paired = run("1d-beside", line_beside, "ps_4_0", with_1d);
    CHECK(!paired.status && paired.program.srv_mask[0] == 3u &&
          paired.program.sampler_mask == 1u);
    const struct result alone = run("plain", plain, "ps_4_0", with_1d);
    CHECK(same_code(&before, &alone));
    /* Still refused with the flag: a 1D array and a comparison. */
    CHECK(run("1d-array",
        "Texture1DArray t : register(t3); SamplerState s : register(s2);\n"
        "float4 main(float4 p : SV_Position) : SV_Target { return t.Sample(s, p.xy / 64); }",
        "ps_4_0", with_1d).status == OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(run("1d-compare",
        "Texture1D<float> t : register(t3); SamplerComparisonState s : register(s2);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  return t.SampleCmpLevelZero(s, p.x / 64, p.w); }",
        "ps_4_0", with_1d).status == OSVGPU_COMPILE_UNSUPPORTED);
    /* A vertex shader's reads and size query, the same. */
    stage = OSVGPU_SHADER_VERTEX;
    const struct result still = run("still",
        "float4 main(float4 p : POSITION) : SV_Position { return p + float4(0, 0, 0, 0); }",
        "vs_4_0", with_1d);
    static const char line_vertex[] =
        "Texture1D t : register(t3); SamplerState s : register(s2);\n"
        "float4 main(float4 p : POSITION) : SV_Position {\n"
        "  uint w, m; t.GetDimensions(0, w, m);\n"
        "  return p + t.SampleLevel(s, p.x, 0) + t.Load(int2(1, 0)) + float4(w, m, 0, 0); }";
    CHECK(run("1d-vertex", line_vertex, "vs_4_0", without_1d).status ==
          OSVGPU_COMPILE_UNSUPPORTED);
    const struct result moved = run("1d-vertex", line_vertex, "vs_4_0", with_1d);
    CHECK(!still.status && !moved.status && moved.program.srv_mask[0] == 8u &&
          !moved.program.sampler_mask && same_code(&moved, &still));
    stage = OSVGPU_SHADER_PIXEL;
#undef LINE
    puts("COMPILER_ZERO_1D=PASS");

    /* Texture1D through the 1D entry point (card #216), with the flags the
     * user-mode driver passes there: ZERO_1D taken out, SAMPLE_1D put in. First
     * the shapes it took or refused before the size query was admitted. */
    const uint32_t sample_1d = without_1d | OSVGPU_COMPILE_SAMPLE_1D;
#define LINE "Texture1D<float4> t : register(t3); SamplerState s : register(s2);\n" \
    "float4 main(float4 p : SV_Position) : SV_Target { float c = p.x / 64; "
#define ONLY_T3(r) (!(r).status && (r).program.srv_mask[0] == 8u && \
    !(r).program.srv_mask[1] && !(r).program.srv_mask[2] && !(r).program.srv_mask[3] && \
    !(r).program.buffer_mask[0] && (r).texture_1d_mask[0] == 8u && !(r).texture_1d_mask[1] && \
    !(r).texture_1d_mask[2] && !(r).texture_1d_mask[3])
    /* Sample: the slot as 1D with its sampler; the bytes are compared across
     * compilers by the fnv field of the log. */
    const struct result sampled_1d = run("1d-sample", lines[0].source, "ps_4_0", sample_1d);
    CHECK(ONLY_T3(sampled_1d) && sampled_1d.program.sampler_mask == 4u &&
          !same_code(&sampled_1d, &zero40));
    /* A 2D size query: the same bytes as through the plain entry point, and no
     * slot taken as 1D. */
    static const char size_2d[] =
        "Texture2D t : register(t3);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  uint w, h, m; t.GetDimensions((uint)p.y, w, h, m); return float4(w, h, m, 0); }";
    const struct result size_2d_plain = run("2d-size", size_2d, "ps_4_0", without_1d);
    const struct result size_2d_1d = run("2d-size", size_2d, "ps_4_0", sample_1d);
    CHECK(!size_2d_plain.status && size_2d_plain.program.srv_mask[0] == 8u &&
          !size_2d_plain.program.sampler_mask && same_code(&size_2d_plain, &size_2d_1d) &&
          size_2d_1d.program.srv_mask[0] == 8u && !size_2d_1d.texture_1d_mask[0] &&
          !size_2d_1d.program.sampler_mask);
    /* Still refused: the other 1D reads, a 1D array's size and a comparison. */
    for (unsigned i = 0; i < sizeof(lines) / sizeof(lines[0]); ++i)
        if (strcmp(lines[i].name, "1d-sample") && strcmp(lines[i].name, "1d-size") &&
            strcmp(lines[i].name, "1d-width"))
            CHECK(run(lines[i].name, lines[i].source, lines[i].profile, sample_1d).status ==
                  OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(run("1d-array-size",
        "Texture1DArray t : register(t3);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  uint w, n, m; t.GetDimensions(0, w, n, m); return float4(w, n, m, 0); }",
        "ps_4_0", sample_1d).status == OSVGPU_COMPILE_UNSUPPORTED);
    CHECK(run("1d-compare-size",
        "Texture1D<float> t : register(t3); SamplerComparisonState s : register(s2);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  uint w; t.GetDimensions(w); return t.SampleCmpLevelZero(s, p.x / 64, p.w) + w; }",
        "ps_4_0", sample_1d).status == OSVGPU_COMPILE_UNSUPPORTED);
    puts("COMPILER_SAMPLE_1D_UNCHANGED=PASS");

    /* The size query with a view bound: the native probe's shader (G02 trial
     * 1216), then the other forms. Through ZERO_1D, the driver's path when the
     * 1D entry point is absent, each still compiles to zero; through the 1D
     * entry point it reads the slot, so it must not be the zero shader. */
#define VERTEX "struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };\n"
    static const char probe[] =
        "SamplerState state : register(s0);\n" VERTEX
        "float4 size_of(uint a, uint b, uint c) { return float4(0, a / 255.0, b / 255.0, c / 255.0); }\n"
        "Texture1D image : register(t0);\n"
        "float4 main(Vertex v) : SV_Target { uint w, m; image.GetDimensions(0, w, m); return size_of(w, m, 0); }";
    const struct result probe_zero = run("probe-zero",
        VERTEX "float4 main(Vertex v) : SV_Target { return float4(0, 0, 0, 0); }", "ps_4_0",
        without_1d);
    const struct result probe_empty = run("card216-probe", probe, "ps_4_0", with_1d);
    CHECK(!probe_empty.status && probe_empty.program.srv_mask[0] == 1u &&
          !probe_empty.program.sampler_mask && same_code(&probe_empty, &probe_zero));
    const struct result probe_bound = run("card216-probe", probe, "ps_4_0", sample_1d);
    CHECK(!probe_bound.status && probe_bound.program.srv_mask[0] == 1u &&
          !probe_bound.program.srv_mask[1] && !probe_bound.program.srv_mask[2] &&
          !probe_bound.program.srv_mask[3] && probe_bound.texture_1d_mask[0] == 1u &&
          !probe_bound.texture_1d_mask[1] && !probe_bound.texture_1d_mask[2] &&
          !probe_bound.texture_1d_mask[3] && !probe_bound.program.sampler_mask &&
          !same_code(&probe_bound, &probe_zero));
    const struct { const char *name, *profile, *source; } sizes[] = {
        {"1d-size", "ps_4_0", lines[7].source},
        {"1d-width", "ps_4_0", lines[8].source},
        {"1d-levels", "ps_4_1",
         "Texture1D t : register(t3);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  uint w, m; t.GetDimensions(0, w, m); return float4(m, 0, 0, 0); }"},
        {"1d-size-float", "ps_4_0",
         "Texture1D t : register(t3);\n"
         "float4 main(float4 p : SV_Position) : SV_Target {\n"
         "  float w, m; t.GetDimensions(1, w, m); return float4(w, m, 0, 0); }"},
    };
    CHECK(!strcmp(lines[7].name, "1d-size") && !strcmp(lines[8].name, "1d-width"));
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        const struct result size = run(sizes[i].name, sizes[i].source, sizes[i].profile,
                                       sample_1d);
        CHECK(ONLY_T3(size) && !size.program.sampler_mask && !same_code(&size, &zero40) &&
              !same_code(&size, &zero41));
    }
    /* With a sample of the same slot: one 1D slot, the sampler of the sample. */
    const struct result sample_size = run("1d-sample-size",
        LINE "uint w, m; t.GetDimensions(0, w, m); return t.Sample(s, c) + float4(w, m, 0, 0); }",
        "ps_4_0", sample_1d);
    CHECK(ONLY_T3(sample_size) && sample_size.program.sampler_mask == 4u);
    /* Beside a 2D size query: only the 1D slot is marked 1D. */
    const struct result beside_2d = run("1d-size-beside-2d",
        "Texture1D a : register(t0); Texture2D b : register(t1);\n"
        "float4 main(float4 p : SV_Position) : SV_Target {\n"
        "  uint w, m, x, y, n; a.GetDimensions(0, w, m); b.GetDimensions(0, x, y, n);\n"
        "  return float4(w, m, x, y + n); }",
        "ps_4_0", sample_1d);
    CHECK(!beside_2d.status && beside_2d.program.srv_mask[0] == 3u && beside_2d.texture_1d_mask[0] == 1u &&
          !beside_2d.program.sampler_mask);
#undef VERTEX
#undef ONLY_T3
#undef LINE
    puts("COMPILER_BOUND_1D_SIZE=PASS");
    return 0;
}
