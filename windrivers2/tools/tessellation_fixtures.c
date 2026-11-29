/* SPDX-License-Identifier: MIT */
/* Compile a hull and domain DXBC pair and write each stage's shader program
 * header and code, for test_umd_tessellation. The compiler DLL must export
 * osvgpu_compile_tessellation_pair, which the shipped export list leaves out.
 * Usage: tessellation_fixtures <compiler.dll> <hull.dxbc> <domain.dxbc>
 * Writes hull.sph, hull.code, domain.sph and domain.code to the current
 * directory. */
#include <windows.h>
#include <stdio.h>
#include "../src/compiler/osvgpu_tessellation.h"

typedef int (*pair_fn)(const void *, size_t, const void *, size_t,
    struct osvgpu_tessellation_pair *, char *, uint32_t);

static size_t load(const char *path, unsigned char *bytes, size_t capacity)
{
    FILE *file = fopen(path, "rb");
    const size_t size = file ? fread(bytes, 1, capacity, file) : 0;
    if (!file || fclose(file) || size == capacity)
        return 0;
    return size;
}

static int save(const char *path, const void *data, size_t bytes)
{
    FILE *file = fopen(path, "wb");
    if (!file)
        return 1;
    const int short_write = fwrite(data, 1, bytes, file) != bytes;
    return fclose(file) || short_write;
}

int main(int argc, char **argv)
{
    static unsigned char hull[8192], domain[8192];
    if (argc != 4) {
        fprintf(stderr, "usage: %s <compiler.dll> <hull.dxbc> <domain.dxbc>\n", argv[0]);
        return 2;
    }
    char path[MAX_PATH];
    const DWORD length = GetFullPathNameA(argv[1], sizeof(path), path, NULL);
    HMODULE module = length && length < sizeof(path) ?
        LoadLibraryExA(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32) : NULL;
    pair_fn compile = module ?
        (pair_fn)(void *)GetProcAddress(module, "osvgpu_compile_tessellation_pair") : NULL;
    osvgpu_compiler_free_fn release = module ?
        (osvgpu_compiler_free_fn)(void *)GetProcAddress(module, "osvgpu_compiler_free") : NULL;
    if (!compile || !release) {
        fprintf(stderr, "%s does not export the tessellation compiler (%lu)\n", argv[1], GetLastError());
        return 1;
    }
    const size_t hull_bytes = load(argv[2], hull, sizeof(hull));
    const size_t domain_bytes = load(argv[3], domain, sizeof(domain));
    if (!hull_bytes || !domain_bytes) {
        fprintf(stderr, "cannot read the DXBC inputs\n");
        return 1;
    }
    struct osvgpu_tessellation_pair pair = {
        .hull = {.size = sizeof(pair.hull), .abi = OSVGPU_COMPILER_ABI},
        .domain = {.size = sizeof(pair.domain), .abi = OSVGPU_COMPILER_ABI},
    };
    char error[256] = {0};
    if (compile(hull, hull_bytes, domain, domain_bytes, &pair, error, sizeof(error))) {
        fprintf(stderr, "compilation failed: %s\n", error);
        return 1;
    }
    const int failed = save("hull.sph", pair.hull.sph, sizeof(pair.hull.sph)) ||
        save("hull.code", pair.hull.code, pair.hull.code_bytes) ||
        save("domain.sph", pair.domain.sph, sizeof(pair.domain.sph)) ||
        save("domain.code", pair.domain.code, pair.domain.code_bytes);
    release(&pair.hull);
    release(&pair.domain);
    if (failed)
        fprintf(stderr, "cannot write the outputs\n");
    return failed;
}
