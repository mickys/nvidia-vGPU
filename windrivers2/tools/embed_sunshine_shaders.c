/* SPDX-License-Identifier: MIT */
/* Run from Sunshine's pinned DirectX shader directory with *.hlsl as argv.
 * Write stdout to tests/sunshine_shaders_681_dxbc.inc. */
#include <windows.h>
#include <d3dcompiler.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    if (argc != 26) {
        fputs("expected 25 Sunshine shader paths\n", stderr);
        return 2;
    }
    puts("/* Embedded DXBC compiled from LizardByte/Sunshine at");
    puts(" * 3b81d0fd1930ecd9c008530584878fbffc4a25e8. See tools/embed_sunshine_shaders.c. */");
    for (int i = 1; i < argc; ++i) {
        const char *name = argv[i];
        const size_t n = strlen(name);
        wchar_t path[MAX_PATH];
        if (n < 5 || strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_") != n - 5 ||
            strcmp(name + n - 5, ".hlsl") ||
            !MultiByteToWideChar(CP_ACP, 0, name, -1, path, MAX_PATH))
            return 2;
        const int vertex = n >= 8 && !strcmp(name + n - 8, "_vs.hlsl");
        ID3DBlob *code = NULL, *messages = NULL;
        const HRESULT hr = D3DCompileFromFile(path, NULL, D3D_COMPILE_STANDARD_FILE_INCLUDE,
            vertex ? "main_vs" : "main_ps", vertex ? "vs_5_0" : "ps_5_0",
            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &messages);
        if (messages) {
            fprintf(stderr, "%s: %s\n", name,
                (const char *)messages->lpVtbl->GetBufferPointer(messages));
            messages->lpVtbl->Release(messages);
        }
        if (FAILED(hr) || !code) {
            fprintf(stderr, "%s: 0x%08lx\n", name, (unsigned long)hr);
            return 1;
        }
        const unsigned char *data = code->lpVtbl->GetBufferPointer(code);
        const size_t bytes = code->lpVtbl->GetBufferSize(code);
        if (bytes < 4 || bytes % 4 || memcmp(data, "DXBC", 4))
            return 1;
        printf("\nstatic constexpr uint32_t %.*s[] = {\n", (int)n - 5, name);
        for (size_t j = 0; j < bytes; j += 4) {
            uint32_t word;
            memcpy(&word, data + j, sizeof(word));
            printf("%s0x%08" PRIx32 ",%s",
                j % 32 ? "" : "    ", word, (j + 4) % 32 && j + 4 < bytes ? " " : "\n");
        }
        puts("};");
        code->lpVtbl->Release(code);
    }
    return ferror(stdout) != 0;
}
