#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef cl_int (*platforms_fn)(cl_uint, cl_platform_id *, cl_uint *);
typedef cl_context (*from_type_fn)(const cl_context_properties *, cl_device_type,
                                   void (CL_CALLBACK *)(const char *, const void *, size_t, void *),
                                   void *, cl_int *);
static void CL_CALLBACK notify(const char *message, const void *data, size_t size, void *user)
{ (void)message; (void)data; (void)size; (void)user; }

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    CHECK(library);
    platforms_fn platforms = (platforms_fn)dlsym(library, "clGetPlatformIDs");
    from_type_fn create = (from_type_fn)dlsym(library, "clCreateContextFromType");
    CHECK(platforms && create);
    cl_platform_id platform = NULL;
    cl_uint count = 0;
    CHECK(platforms(1, &platform, &count) == CL_SUCCESS && count == 1 && platform);
    cl_context_properties properties[] = {CL_CONTEXT_PLATFORM, (cl_context_properties)platform, 0};
    if (strcmp(argv[2], "baseline") == 0) {
        cl_int error = 12345;
        cl_context context = create(properties, CL_DEVICE_TYPE_GPU, NULL, NULL, &error);
        printf("baseline context=%p error=%d\n", (void *)context, error);
        return context == NULL && error == CL_DEVICE_NOT_FOUND ? 0 : 2;
    }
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
    puts(strcmp(argv[2], "direct") == 0 ?
        "PASS direct OpenCL vendor context-from-type validation and no-device contract" :
        "PASS public OpenCL loader context-from-type validation and no-device contract");
    return 0;
}
