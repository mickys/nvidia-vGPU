/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <stdio.h>
#include <inttypes.h>
#include <string.h>
#include "nvml_trace_api.h"
#define TRACE_BASE "nvml664"
#include <winternl.h>
#include <d3dkmthk.h>
#include "kmtring/kmtring.h"
#include "nvml_trace_capture.inc"

static int start_trace(void)
{
    if (!trace_open())
        return 0;
    kmtring_set_observer(capture_call);
    unsigned installed = kmtring_install();
    printf("RESULT install_kmt_hooks=%u\n", installed);
    if (!kmtring_is_hooked("Escape")) {
        puts("RESULT escape_hook=missing");
        return 0;
    }
    return 1;
}

/* Use the public prototypes while loading the kit-selected DLL by path. */
#define RESOLVE(api) \
    union { FARPROC address; __typeof__(&api) call; } api##_fn = \
        { .address = dll ? GetProcAddress(dll, #api) : NULL }

static int result(const char *api, int ready, int available, int rc)
{
    if (!ready) printf("RESULT %s SKIP prerequisite\n", api);
    else if (!available) printf("RESULT %s FAIL missing-export\n", api);
    else printf("RESULT %s=%d\n", api, rc);
    return ready && available && rc == NVML_SUCCESS;
}

#define RUN(dst, api, ready, ...) do { \
    const int enabled = (ready); \
    int rc = -1; \
    if (enabled && api##_fn.address) { \
        phase(#api); \
        rc = (int)api##_fn.call(__VA_ARGS__); \
        phase(NULL); \
    } \
    (dst) = result(#api, enabled, api##_fn.address != NULL, rc); \
} while (0)

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const wchar_t *path = argc > 1 ? argv[1] : L"C:\\spike\\nvml.dll";
    wchar_t full_path[32768];
    const DWORD length = GetFullPathNameW(path, ARRAYSIZE(full_path), full_path, NULL);
    if (!length || length >= ARRAYSIZE(full_path)) {
        puts("RESULT nvml FAIL invalid DLL path");
        return 2;
    }
    if (!start_trace()) return 2;
    HMODULE dll = LoadLibraryExW(full_path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    printf("RESULT LoadLibraryExW=%lu\n", dll ? 0ul : GetLastError());
    RESOLVE(nvmlInit_v2);
    RESOLVE(nvmlDeviceGetCount_v2);
    RESOLVE(nvmlDeviceGetHandleByIndex_v2);
    RESOLVE(nvmlDeviceGetName);
    RESOLVE(nvmlDeviceGetMemoryInfo);
    RESOLVE(nvmlDeviceGetUtilizationRates);
    RESOLVE(nvmlDeviceGetEncoderUtilization);
    RESOLVE(nvmlDeviceGetTemperature);
    RESOLVE(nvmlShutdown);

    unsigned int count = 0, temp = 0, encoder = 0, sampling_us = 0;
    int initialized, counted, got, named, sized, measured, encoded, sensed, stopped;
    nvmlDevice_t device = {0};
    nvmlMemory_t memory = {0};
    nvmlUtilization_t util = {0};
    char name[NVML_DEVICE_NAME_V2_BUFFER_SIZE] = {0};
    RUN(initialized, nvmlInit_v2, dll != NULL);
    RUN(counted, nvmlDeviceGetCount_v2, initialized, &count);
    if (counted) printf("INFO device_count=%u\n", count);
    RUN(got, nvmlDeviceGetHandleByIndex_v2, counted && count > 0, 0, &device);
    int ready = got && device != NULL;
    RUN(named, nvmlDeviceGetName, ready, device, name, sizeof(name));
    if (named) printf("INFO name=%.*s\n", (int)sizeof(name), name);
    RUN(sized, nvmlDeviceGetMemoryInfo, ready, device, &memory);
    if (sized) printf("INFO bytes total=%llu free=%llu used=%llu\n",
                      memory.total, memory.free, memory.used);
    RUN(measured, nvmlDeviceGetUtilizationRates, ready, device, &util);
    if (measured) printf("INFO utilization_pct gpu=%u memory=%u\n", util.gpu, util.memory);
    RUN(encoded, nvmlDeviceGetEncoderUtilization, ready, device, &encoder, &sampling_us);
    if (encoded) printf("INFO encoder_pct=%u sampling_period_us=%u\n", encoder, sampling_us);
    RUN(sensed, nvmlDeviceGetTemperature, ready, device, NVML_TEMPERATURE_GPU, &temp);
    if (sensed) printf("INFO temperature_c=%u\n", temp);
    RUN(stopped, nvmlShutdown, initialized);
    int passed = named && sized && measured && encoded && sensed && stopped;
    if (dll) FreeLibrary(dll);
    printf("D3DKMT calls=%" PRIu64 "\n", kmtring_count());
    kmtring_dump_last(20, stdout);
    printf("RESULT nvml %s\n", passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}
