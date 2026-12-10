/* SPDX-License-Identifier: MIT */
/* Run from the Sunshine DirectX HLSL directory with its include/ subtree.
 * This only compiles and translates. It does not create a D3D device. */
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
static int run(const char *name)
{
    const bool vs = strstr(name, "_vs.hlsl") != NULL;
    const char *profile = vs ? "vs_5_0" : "ps_5_0";
    wchar_t path[MAX_PATH];
    CHECK(MultiByteToWideChar(CP_ACP, 0, name, -1, path, MAX_PATH));
    ID3DBlob *blob = NULL, *messages = NULL;
    HRESULT hr = D3DCompileFromFile(path, NULL, D3D_COMPILE_STANDARD_FILE_INCLUDE,
        vs ? "main_vs" : "main_ps", profile, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &blob, &messages);
    if (FAILED(hr)) {
        printf("%s: HLSL 0x%08lx %s\n", name, (unsigned long)hr,
            messages ? (const char *)messages->lpVtbl->GetBufferPointer(messages) : "");
        if (messages) messages->lpVtbl->Release(messages);
        return 1;
    }
    if (messages) messages->lpVtbl->Release(messages);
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
        .stage = vs ? OSVGPU_SHADER_VERTEX : OSVGPU_SHADER_PIXEL, .sm = 89, .dwords = dwords,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS,
        .code = tokens, .inputs = inputs, .outputs = outputs,
        .input_count = desc.InputParameters, .output_count = desc.OutputParameters,
    };
    struct osvgpu_compiled_program program = {
        .size = sizeof(program), .abi = OSVGPU_COMPILER_ABI,
    };
    char error[512] = {0};
    int status = compile(&request, &program, error, sizeof(error));
    printf("%s\t%s\t%d\t%s\n", name, profile, status, error);
    fflush(stdout);
    if (!status) {
        CHECK(program.code && program.code_bytes);
        release(&program);
    }
    blob->lpVtbl->Release(blob);
    return status != 0;
}

/* SM5 position passthrough with a constant viewport written to every
 * vertex of the strip. The shader probe covers VS routing using upstream HLSL. */
static int test_geometry_viewport(void)
{
    static const uint32_t tokens[] = {
        0x00020050, 66,
        0x0100086a,
        0x05000061, 0x002010f2, 3, 0, 1,
        0x0100185d,
        0x0300008f, 0x00110000, 0,
        0x0100285c,
        0x04000067, 0x001020f2, 0, 1,
        0x04000067, 0x00102012, 1, 5,
        0x0200005e, 3,
        0x06000036, 0x001020f2, 0, 0x00201e46, 0, 0,
        0x05000036, 0x00102012, 1, 0x00004001, 1,
        0x03000075, 0x00110000, 0,
        0x06000036, 0x001020f2, 0, 0x00201e46, 1, 0,
        0x05000036, 0x00102012, 1, 0x00004001, 1,
        0x03000075, 0x00110000, 0,
        0x06000036, 0x001020f2, 0, 0x00201e46, 2, 0,
        0x05000036, 0x00102012, 1, 0x00004001, 1,
        0x03000075, 0x00110000, 0,
        0x0100003e,
    };
    static const struct osvgpu_compiler_signature signature[] = {
        {1, 0, 15}, {5, 1, 1},
    };
    const struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI,
        .stage = OSVGPU_SHADER_GEOMETRY, .sm = 89,
        .dwords = sizeof(tokens) / sizeof(*tokens), .code = tokens,
        .inputs = signature, .input_count = 1,
        .outputs = signature, .output_count = 2,
    };
    CHECK(tokens[1] == request.dwords);
    struct osvgpu_compiled_program program = {
        .size = sizeof(program), .abi = OSVGPU_COMPILER_ABI,
    };
    char error[512] = {0};
    const int status = compile(&request, &program, error, sizeof(error));
    printf("Viewport GS: %d %s\n", status, error);
    if (!status) {
        CHECK(program.code && program.code_bytes);
        release(&program);
    }
    return status;
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s <compiler.dll> <shader.hlsl> [...]\n", argv[0]);
        return 2;
    }
    HMODULE module = LoadLibraryA(argv[1]);
    CHECK(module);
    compile = (osvgpu_compiler_compile_fn)(void *)GetProcAddress(module, "osvgpu_compiler_compile");
    release = (osvgpu_compiler_free_fn)(void *)GetProcAddress(module, "osvgpu_compiler_free");
    CHECK(compile && release);
    const int geometry = test_geometry_viewport();
    int failures = 0;
    for (int i = 2; i < argc; ++i)
        failures += run(argv[i]);
    printf("%d/%d met expected status\n", argc - 2 - failures, argc - 2);
    return failures != 0 || geometry != 0;
}
