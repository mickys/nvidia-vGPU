#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef cl_int (CL_API_CALL *platforms_fn)(cl_uint, cl_platform_id *, cl_uint *);
typedef cl_context (CL_API_CALL *from_type_fn)(const cl_context_properties *, cl_device_type,
    void (CL_CALLBACK *)(const char *, const void *, size_t, void *), void *, cl_int *);
static void CL_CALLBACK notify(const char *message, const void *data, size_t size, void *user)
{ (void)message; (void)data; (void)size; (void)user; }

int main(void)
{
    HMODULE vendor = LoadLibraryW(L".\\osvgpu-opencl.dll");
    CHECK(vendor);
    FARPROC symbol = GetProcAddress(vendor, "clGetPlatformIDs");
    CHECK(symbol);
    platforms_fn platforms;
    memcpy(&platforms, &symbol, sizeof(platforms));
    symbol = GetProcAddress(vendor, "clCreateContextFromType");
    CHECK(symbol);
    from_type_fn create;
    memcpy(&create, &symbol, sizeof(create));
    cl_platform_id platform = NULL;
    cl_uint count = 0;
    CHECK(platforms(1, &platform, &count) == CL_SUCCESS && count == 1 && platform);
    cl_context_properties properties[] = {CL_CONTEXT_PLATFORM, (cl_context_properties)platform, 0};
    cl_int error = 12345;
    CHECK(create(properties, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_DEVICE_NOT_FOUND);
    CHECK(create(properties, CL_DEVICE_TYPE_GPU, NULL, NULL, NULL) == NULL);
    error = 12345;
    CHECK(create(properties, 0, NULL, NULL, &error) == NULL);
    CHECK(error == CL_INVALID_DEVICE_TYPE);
    error = 12345;
    CHECK(create(properties, CL_DEVICE_TYPE_GPU, NULL, &count, &error) == NULL);
    CHECK(error == CL_INVALID_VALUE);
    error = 12345;
    CHECK(create(properties, CL_DEVICE_TYPE_GPU, notify, &count, &error) == NULL);
    CHECK(error == CL_DEVICE_NOT_FOUND);
    properties[1] = 0;
    error = 12345;
    CHECK(create(properties, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_INVALID_PLATFORM);
    cl_context_properties duplicate_sync[] = {
        CL_CONTEXT_PLATFORM, (cl_context_properties)platform,
        CL_CONTEXT_INTEROP_USER_SYNC, CL_FALSE,
        CL_CONTEXT_INTEROP_USER_SYNC, CL_TRUE, 0};
    error = 12345;
    CHECK(create(duplicate_sync, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_INVALID_PROPERTY);
    cl_context_properties duplicate_platform[] = {
        CL_CONTEXT_PLATFORM, (cl_context_properties)platform,
        CL_CONTEXT_INTEROP_USER_SYNC, CL_FALSE,
        CL_CONTEXT_PLATFORM, (cl_context_properties)platform, 0};
    error = 12345;
    CHECK(create(duplicate_platform, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_INVALID_PROPERTY);
    cl_context_properties sync_first[] = {
        CL_CONTEXT_INTEROP_USER_SYNC, CL_TRUE,
        CL_CONTEXT_PLATFORM, (cl_context_properties)platform, 0};
    error = 12345;
    CHECK(create(sync_first, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_DEVICE_NOT_FOUND);
    cl_context_properties platform_first[] = {
        CL_CONTEXT_PLATFORM, (cl_context_properties)platform,
        CL_CONTEXT_INTEROP_USER_SYNC, CL_FALSE, 0};
    error = 12345;
    CHECK(create(platform_first, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_DEVICE_NOT_FOUND);
    platform_first[3] = 2;
    error = 12345;
    CHECK(create(platform_first, CL_DEVICE_TYPE_GPU, NULL, NULL, &error) == NULL);
    CHECK(error == CL_INVALID_PROPERTY);
    CHECK(FreeLibrary(vendor));
    puts("PASS direct Windows vendor context-from-type validation and no-device contract");
    return 0;
}
