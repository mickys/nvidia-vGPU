#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "cuda_fixture.h"

/* Load the guest's CUDA driver without requiring the CUDA SDK at build time. */
#define CUDA_API_LIST(X) \
    X(cuInit, (unsigned)) \
    X(cuDeviceGet, (int *, int)) \
    X(cuCtxCreate_v2, (void **, unsigned, int)) \
    X(cuCtxGetCurrent, (void **)) \
    X(cuModuleLoadData, (void **, const void *)) \
    X(cuModuleGetFunction, (void **, void *, const char *)) \
    X(cuMemAlloc_v2, (uint64_t *, size_t)) \
    X(cuMemcpyHtoD_v2, (uint64_t, const void *, size_t)) \
    X(cuLaunchKernel, (void *, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, unsigned, void *, void **, void **)) \
    X(cuCtxSynchronize, (void)) \
    X(cuMemcpyDtoH_v2, (void *, uint64_t, size_t)) \
    X(cuMemFree_v2, (uint64_t)) \
    X(cuModuleUnload, (void *)) \
    X(cuCtxDestroy_v2, (void *))

#define DECLARE(name, args) static int (WINAPI *name) args;
CUDA_API_LIST(DECLARE)

static const char kernel[] =
    ".version 6.0\n.target sm_50\n.address_size 64\n"
    ".visible .entry add7(.param .u64 p) {\n"
    ".reg .u64 addr; .reg .u32 value;\n"
    "ld.param.u64 addr,[p]; ld.global.u32 value,[addr];\n"
    "add.u32 value,value,7; st.global.u32 [addr],value; ret; }\n";

static int succeeded(const char *api, int result)
{
    printf("%s=%d\n", api, result);
    return result == 0;
}

#define CHECK(call) do { \
    puts("calling " #call); \
    if (!succeeded(#call, (call))) goto cleanup; \
} while (0)
#define LOAD(name, args) do { \
    name = (void *)GetProcAddress(driver, #name); \
    if (!name) { printf("missing export %s\n", #name); goto cleanup; } \
} while (0);

int main(void)
{
    HMODULE driver = NULL;
    void *context = NULL, *current = NULL, *module = NULL, *function = NULL;
    uint64_t device_word = 0;
    void *params[] = { &device_word };
    uint32_t input = 35, output = 0;
    int device, pass = 0;
    char driver_path[MAX_PATH];
    /* Make each completed stage available to the runner before the next API call. */
    setvbuf(stdout, NULL, _IONBF, 0);
    puts("stage CUDA fixtures");
    DWORD length = GetFullPathNameA("nvcuda64.dll", MAX_PATH, driver_path, NULL);
    if (!length || length >= MAX_PATH || !stage_cubins() || !SetEnvironmentVariableA("CUDA_DEVICE_MAX_CONNECTIONS", "1"))
        goto cleanup;
    puts("load CUDA driver");
    driver = LoadLibraryExA(driver_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!driver) {
        printf("LoadLibrary error=%lu\n", GetLastError());
        goto cleanup;
    }
    CUDA_API_LIST(LOAD)
    CHECK(cuInit(0));
    CHECK(cuDeviceGet(&device, 0));
    CHECK(cuCtxCreate_v2(&context, 0, device));
    CHECK(cuCtxGetCurrent(&current));
    if (!context || current != context) {
        puts("created context is not current");
        goto cleanup;
    }
    CHECK(cuModuleLoadData(&module, kernel));
    CHECK(cuModuleGetFunction(&function, module, "add7"));
    CHECK(cuMemAlloc_v2(&device_word, sizeof(input)));
    CHECK(cuMemcpyHtoD_v2(device_word, &input, sizeof(input)));
    CHECK(cuLaunchKernel(function, 1, 1, 1, 1, 1, 1, 0, NULL, params, NULL));
    CHECK(cuCtxSynchronize());
    CHECK(cuMemcpyDtoH_v2(&output, device_word, sizeof(output)));
    printf("computed=%u\n", (unsigned)output);
    pass = output == input + 7;
cleanup:
    if (device_word) {
        puts("calling cuMemFree");
        if (!succeeded("cuMemFree", cuMemFree_v2(device_word))) pass = 0;
    }
    if (module) {
        puts("calling cuModuleUnload");
        if (!succeeded("cuModuleUnload", cuModuleUnload(module))) pass = 0;
    }
    if (context) {
        puts("calling cuCtxDestroy");
        if (!succeeded("cuCtxDestroy", cuCtxDestroy_v2(context))) pass = 0;
    }
    if (driver) FreeLibrary(driver);
    printf("RESULT cuda compute %s\nEXIT %d\n", pass ? "PASS" : "FAIL", !pass);
    return !pass;
}
