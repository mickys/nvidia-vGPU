#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <CL/cl_ext.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(void)
{
    HMODULE vendor = LoadLibraryW(L".\\osvgpu-opencl.dll");
    CHECK(vendor != NULL);
    cl_int (CL_API_CALL *platforms)(cl_uint, cl_platform_id *, cl_uint *);
    cl_int (CL_API_CALL *info)(cl_platform_id, cl_platform_info, size_t, void *, size_t *);
    cl_int (CL_API_CALL *devices)(cl_platform_id, cl_device_type, cl_uint, cl_device_id *, cl_uint *);
    FARPROC symbol = GetProcAddress(vendor, "clGetPlatformIDs");
    CHECK(symbol != NULL);
    memcpy(&platforms, &symbol, sizeof(platforms));
    symbol = GetProcAddress(vendor, "clGetPlatformInfo");
    CHECK(symbol != NULL);
    memcpy(&info, &symbol, sizeof(info));
    symbol = GetProcAddress(vendor, "clGetDeviceIDs");
    CHECK(symbol != NULL);
    memcpy(&devices, &symbol, sizeof(devices));

    cl_platform_id platform = NULL;
    cl_uint count = 42;
    CHECK(platforms(1, &platform, &count) == CL_SUCCESS && count == 1 && platform);
    char name[96];
    size_t size = 0;
    CHECK(info(platform, CL_PLATFORM_NAME, sizeof(name), name, &size) == CL_SUCCESS);
    CHECK(size == sizeof("OSvGPU discovery") && memcmp(name, "OSvGPU discovery", size) == 0);
    count = 42;
    CHECK(devices(platform, CL_DEVICE_TYPE_GPU, 0, NULL, &count) == CL_DEVICE_NOT_FOUND && count == 0);
    CHECK(devices(platform, 0, 0, NULL, &count) == CL_INVALID_DEVICE_TYPE);
    CHECK(FreeLibrary(vendor));
    puts("Windows vendor DLL: platform name, GPU enumeration and invalid type passed");
    return 0;
}
