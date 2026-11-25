/* Discovery-only OpenCL ICD. No compute devices are exposed. */
#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <CL/cl_ext.h>
#include <CL/cl_icd.h>
#include <string.h>

#if defined(_WIN32)
#define OSVGPU_EXPORT __declspec(dllexport)
#else
#define OSVGPU_EXPORT __attribute__((visibility("default")))
#endif

struct _cl_platform_id {
    const struct _cl_icd_dispatch *dispatch;
};

static const struct _cl_icd_dispatch osvgpu_dispatch;
static struct _cl_platform_id osvgpu_platform = {&osvgpu_dispatch};

static cl_int copy_platform_string(const char *text, size_t size, void *value, size_t *size_ret)
{
    const size_t needed = strlen(text) + 1;
    if (value && size < needed)
        return CL_INVALID_VALUE;
    if (size_ret)
        *size_ret = needed;
    if (value)
        memcpy(value, text, needed);
    return CL_SUCCESS;
}

OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clGetPlatformIDs(
    cl_uint num_entries, cl_platform_id *platforms, cl_uint *num_platforms)
{
    if ((!platforms && !num_platforms) || (platforms && !num_entries))
        return CL_INVALID_VALUE;
    if (num_platforms)
        *num_platforms = 1;
    if (platforms)
        platforms[0] = &osvgpu_platform;
    return CL_SUCCESS;
}

OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clIcdGetPlatformIDsKHR(
    cl_uint num_entries, cl_platform_id *platforms, cl_uint *num_platforms)
{
    return clGetPlatformIDs(num_entries, platforms, num_platforms);
}

OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clGetPlatformInfo(
    cl_platform_id platform, cl_platform_info param_name, size_t param_value_size,
    void *param_value, size_t *param_value_size_ret)
{
    if (platform != &osvgpu_platform)
        return CL_INVALID_PLATFORM;
    switch (param_name) {
    case CL_PLATFORM_PROFILE:
        return copy_platform_string("FULL_PROFILE", param_value_size, param_value, param_value_size_ret);
    case CL_PLATFORM_VERSION:
        return copy_platform_string("OpenCL 1.2 OSvGPU discovery", param_value_size, param_value, param_value_size_ret);
    case CL_PLATFORM_NAME:
        return copy_platform_string("OSvGPU discovery", param_value_size, param_value, param_value_size_ret);
    case CL_PLATFORM_VENDOR:
        return copy_platform_string("OSvGPU", param_value_size, param_value, param_value_size_ret);
    case CL_PLATFORM_EXTENSIONS:
        return copy_platform_string("cl_khr_icd", param_value_size, param_value, param_value_size_ret);
    case CL_PLATFORM_ICD_SUFFIX_KHR:
        return copy_platform_string("OSVGPU", param_value_size, param_value, param_value_size_ret);
    default:
        return CL_INVALID_VALUE;
    }
}

OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clGetDeviceIDs(
    cl_platform_id platform, cl_device_type device_type, cl_uint num_entries,
    cl_device_id *devices, cl_uint *num_devices)
{
    const cl_device_type valid = CL_DEVICE_TYPE_DEFAULT | CL_DEVICE_TYPE_CPU |
        CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_ACCELERATOR | CL_DEVICE_TYPE_CUSTOM;
    if (platform != &osvgpu_platform)
        return CL_INVALID_PLATFORM;
    if (!device_type || (device_type != CL_DEVICE_TYPE_ALL && (device_type & ~valid)))
        return CL_INVALID_DEVICE_TYPE;
    if ((!devices && !num_devices) || (devices && !num_entries))
        return CL_INVALID_VALUE;
    if (num_devices)
        *num_devices = 0;
    return CL_DEVICE_NOT_FOUND;
}

OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clGetDeviceInfo(
    cl_device_id device, cl_device_info param_name, size_t param_value_size,
    void *param_value, size_t *param_value_size_ret)
{
    (void)device; (void)param_name; (void)param_value_size;
    (void)param_value; (void)param_value_size_ret;
    return CL_INVALID_DEVICE;
}

OSVGPU_EXPORT CL_API_ENTRY cl_context CL_API_CALL clCreateContextFromType(
    const cl_context_properties *properties, cl_device_type device_type,
    void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *),
    void *user_data, cl_int *errcode_ret)
{
    const cl_device_type valid = CL_DEVICE_TYPE_DEFAULT | CL_DEVICE_TYPE_CPU |
        CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_ACCELERATOR | CL_DEVICE_TYPE_CUSTOM;
    cl_int error = CL_DEVICE_NOT_FOUND;
    int seen_platform = 0, seen_sync = 0;

    if (properties) {
        for (const cl_context_properties *property = properties; *property; property += 2) {
            if (*property == CL_CONTEXT_PLATFORM && !seen_platform) {
                seen_platform = 1;
                if ((cl_platform_id)(uintptr_t)property[1] != &osvgpu_platform) {
                    error = CL_INVALID_PLATFORM;
                    goto done;
                }
            } else if (*property == CL_CONTEXT_INTEROP_USER_SYNC && !seen_sync) {
                seen_sync = 1;
                if (property[1] != CL_TRUE && property[1] != CL_FALSE) {
                    error = CL_INVALID_PROPERTY;
                    goto done;
                }
            } else {
                error = CL_INVALID_PROPERTY;
                goto done;
            }
        }
    }
    if (!device_type || (device_type != CL_DEVICE_TYPE_ALL && (device_type & ~valid)))
        error = CL_INVALID_DEVICE_TYPE;
    else if (user_data && !pfn_notify)
        error = CL_INVALID_VALUE;

done:
    if (errcode_ret)
        *errcode_ret = error;
    return NULL;
}

/* Legacy compiler-resource hint. No compiler resources are allocated by this
 * discovery-only vendor; the OpenCL contract always returns success. */
OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clUnloadCompiler(void)
{
    return CL_SUCCESS;
}

/* OpenCL 1.2 platform-scoped compiler-resource hint. This discovery-only
 * vendor allocates no compiler resources, so repeated valid calls are no-ops. */
OSVGPU_EXPORT CL_API_ENTRY cl_int CL_API_CALL clUnloadPlatformCompiler(
    cl_platform_id platform)
{
    return platform == &osvgpu_platform ? CL_SUCCESS : CL_INVALID_PLATFORM;
}

OSVGPU_EXPORT CL_API_ENTRY void *CL_API_CALL clGetExtensionFunctionAddress(const char *name)
{
    if (name && strcmp(name, "clIcdGetPlatformIDsKHR") == 0)
        return (void *)(uintptr_t)&clIcdGetPlatformIDsKHR;
    return NULL;
}

OSVGPU_EXPORT CL_API_ENTRY void *CL_API_CALL clGetExtensionFunctionAddressForPlatform(
    cl_platform_id platform, const char *name)
{
    return platform == &osvgpu_platform ? clGetExtensionFunctionAddress(name) : NULL;
}

static const struct _cl_icd_dispatch osvgpu_dispatch = {
    .clGetPlatformIDs = clGetPlatformIDs,
    .clGetPlatformInfo = clGetPlatformInfo,
    .clGetDeviceIDs = clGetDeviceIDs,
    .clGetDeviceInfo = clGetDeviceInfo,
    .clCreateContextFromType = clCreateContextFromType,
    .clUnloadCompiler = clUnloadCompiler,
    .clUnloadPlatformCompiler = clUnloadPlatformCompiler,
    .clGetExtensionFunctionAddress = clGetExtensionFunctionAddress,
    .clGetExtensionFunctionAddressForPlatform = clGetExtensionFunctionAddressForPlatform,
};
