#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <CL/cl_ext.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

typedef cl_int (*platform_ids_fn)(cl_uint, cl_platform_id *, cl_uint *);
typedef cl_int (*platform_info_fn)(cl_platform_id, cl_platform_info, size_t, void *, size_t *);
typedef cl_int (*device_ids_fn)(cl_platform_id, cl_device_type, cl_uint, cl_device_id *, cl_uint *);
typedef void *(*extension_fn)(const char *);
typedef void *(*platform_extension_fn)(cl_platform_id, const char *);
typedef cl_int (*device_info_fn)(cl_device_id, cl_device_info, size_t, void *, size_t *);

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    CHECK(library);
    platform_ids_fn ids = (platform_ids_fn)dlsym(library, "clGetPlatformIDs");
    platform_info_fn info = (platform_info_fn)dlsym(library, "clGetPlatformInfo");
    device_ids_fn devices = (device_ids_fn)dlsym(library, "clGetDeviceIDs");
    CHECK(ids && info && devices);
    cl_uint count = 42;
    cl_platform_id platform = NULL;
    if (strcmp(argv[2], "empty") == 0) {
        CHECK(ids(0, NULL, &count) == CL_PLATFORM_NOT_FOUND_KHR);
        CHECK(count == 0);
        puts("PASS public loader absent vendor returns -1001 and zero count");
        return 0;
    }
    CHECK(ids(0, NULL, &count) == CL_SUCCESS && count == 1);
    CHECK(ids(1, &platform, &count) == CL_SUCCESS && platform && count == 1);
    char text[96] = {};
    size_t size = 0;
    CHECK(info(platform, CL_PLATFORM_EXTENSIONS, 123, NULL, &size) == CL_SUCCESS);
    CHECK(size == strlen("cl_khr_icd") + 1);
    CHECK(info(platform, CL_PLATFORM_EXTENSIONS, sizeof(text), text, &size) == CL_SUCCESS);
    CHECK(strcmp(text, "cl_khr_icd") == 0 && size == strlen(text) + 1);
    CHECK(info(platform, CL_PLATFORM_ICD_SUFFIX_KHR, sizeof(text), text, &size) == CL_SUCCESS);
    CHECK(strcmp(text, "OSVGPU") == 0);
    CHECK(info(platform, CL_PLATFORM_NAME, sizeof(text), text, &size) == CL_SUCCESS);
    CHECK(strcmp(text, "OSvGPU discovery") == 0);
    CHECK(info(platform, CL_PLATFORM_PROFILE, sizeof(text), text, &size) == CL_SUCCESS);
    CHECK(strcmp(text, "FULL_PROFILE") == 0);
    CHECK(info(platform, CL_PLATFORM_VERSION, sizeof(text), text, &size) == CL_SUCCESS);
    CHECK(strcmp(text, "OpenCL 1.2 OSvGPU discovery") == 0);
    count = 42;
    CHECK(devices(platform, CL_DEVICE_TYPE_ALL, 0, NULL, &count) == CL_DEVICE_NOT_FOUND);
    CHECK(count == 0);
    if (strcmp(argv[2], "direct") == 0) {
        platform_ids_fn icd_ids = (platform_ids_fn)dlsym(library, "clIcdGetPlatformIDsKHR");
        extension_fn extension = (extension_fn)dlsym(library, "clGetExtensionFunctionAddress");
        platform_extension_fn platform_extension = (platform_extension_fn)dlsym(
            library, "clGetExtensionFunctionAddressForPlatform");
        device_info_fn device_info = (device_info_fn)dlsym(library, "clGetDeviceInfo");
        CHECK(icd_ids && extension && platform_extension && device_info);
        CHECK(extension("clIcdGetPlatformIDsKHR") == (void *)icd_ids);
        CHECK(platform_extension(platform, "clIcdGetPlatformIDsKHR") == (void *)icd_ids);
        CHECK(platform_extension(NULL, "clIcdGetPlatformIDsKHR") == NULL);
        CHECK(platform_extension(platform, "unknown_extension") == NULL);
        CHECK(extension("unknown_extension") == NULL);
        CHECK(device_info(NULL, CL_DEVICE_NAME, sizeof(text), text, &size) == CL_INVALID_DEVICE);
        CHECK(ids(0, &platform, &count) == CL_INVALID_VALUE);
        CHECK(ids(0, NULL, NULL) == CL_INVALID_VALUE);
        CHECK(info(NULL, CL_PLATFORM_NAME, sizeof(text), text, &size) == CL_INVALID_PLATFORM);
        CHECK(info(platform, CL_PLATFORM_NAME, 1, text, &size) == CL_INVALID_VALUE);
        CHECK(devices(NULL, CL_DEVICE_TYPE_ALL, 0, NULL, &count) == CL_INVALID_PLATFORM);
        CHECK(devices(platform, 0, 0, NULL, &count) == CL_INVALID_DEVICE_TYPE);
        puts("PASS direct ICD platform metadata and no-device contract");
    } else {
        puts("PASS public loader platform metadata and no-device contract");
    }
    return 0;
}
