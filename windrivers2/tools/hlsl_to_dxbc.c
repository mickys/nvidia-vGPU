/* SPDX-License-Identifier: MIT */
/* Compile one HLSL entry point to a DXBC container with the given
 * d3dcompiler_47.dll, as `fxc /T target /E entry /Fo out` does.
 * Usage: hlsl_to_dxbc <d3dcompiler_47.dll> <source.hlsl> <entry> <target> <out> */
#include <windows.h>
#include <d3dcompiler.h>
#include <stdio.h>
#include <stdlib.h>

typedef HRESULT(WINAPI *compile_fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *,
    ID3DInclude *, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

int main(int argc, char **argv)
{
    if (argc != 6) {
        fprintf(stderr, "usage: %s <d3dcompiler_47.dll> <source.hlsl> <entry> <target> <out>\n", argv[0]);
        return 2;
    }
    HMODULE module = LoadLibraryA(argv[1]);
    compile_fn compile = module ? (compile_fn)(void *)GetProcAddress(module, "D3DCompile") : NULL;
    if (!compile) {
        fprintf(stderr, "cannot load D3DCompile from %s (%lu)\n", argv[1], GetLastError());
        return 1;
    }
    static char source[65536];
    FILE *file = fopen(argv[2], "rb");
    const size_t bytes = file ? fread(source, 1, sizeof(source), file) : 0;
    if (!file || !bytes || bytes == sizeof(source)) {
        fprintf(stderr, "cannot read %s\n", argv[2]);
        return 1;
    }
    fclose(file);
    ID3DBlob *code = NULL, *messages = NULL;
    const HRESULT status = compile(source, bytes, NULL, NULL, NULL, argv[3], argv[4], 0, 0,
        &code, &messages);
    if (FAILED(status) || !code) {
        fprintf(stderr, "%s %s: 0x%08lx %s\n", argv[3], argv[4], (unsigned long)status,
            messages ? (const char *)messages->lpVtbl->GetBufferPointer(messages) : "");
        return 1;
    }
    FILE *out = fopen(argv[5], "wb");
    const size_t size = code->lpVtbl->GetBufferSize(code);
    if (!out || fwrite(code->lpVtbl->GetBufferPointer(code), 1, size, out) != size || fclose(out)) {
        fprintf(stderr, "cannot write %s\n", argv[5]);
        return 1;
    }
    return 0;
}
