#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <CL/cl_icd.h>
#include <string.h>
#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef cl_int (*platform_ids_fn)(cl_uint,cl_platform_id *,cl_uint *);
typedef cl_int (*unload_fn)(cl_platform_id);
typedef cl_context (*context_fn)(const cl_context_properties *,cl_device_type,
    void (CL_CALLBACK *)(const char *,const void *,size_t,void *),void *,cl_int *);

int main(int argc,char **argv)
{
    CHECK(argc == 3);
    void *library = dlopen(argv[1],RTLD_NOW|RTLD_LOCAL);
    CHECK(library);
    platform_ids_fn ids = (platform_ids_fn)dlsym(library,"clGetPlatformIDs");
    unload_fn unload = (unload_fn)dlsym(library,"clUnloadPlatformCompiler");
    context_fn context = (context_fn)dlsym(library,"clCreateContextFromType");
    cl_int (CL_API_CALL *legacy)(void) = (cl_int (CL_API_CALL *)(void))dlsym(library,"clUnloadCompiler");
    CHECK(ids && unload && context && legacy);
    CHECK(legacy() == CL_SUCCESS && legacy() == CL_SUCCESS);
    cl_platform_id platform = NULL;
    cl_uint count = 42;
    CHECK(ids(1,&platform,&count) == CL_SUCCESS && count == 1 && platform);
    if (argv[2][0] == 'd') {
        const struct _cl_icd_dispatch *dispatch = NULL;
        memcpy(&dispatch, platform, sizeof(dispatch));
        CHECK(dispatch && dispatch->clUnloadCompiler == legacy);
        for (unsigned i = 0; i < 16; ++i)
            CHECK(dispatch->clUnloadCompiler() == CL_SUCCESS);
        CHECK(unload(NULL) == CL_INVALID_PLATFORM);
        CHECK(unload((cl_platform_id)(uintptr_t)1) == CL_INVALID_PLATFORM);
    }
    /* Isolate a loader null-dispatch failure from the parent suite. */
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        if (unload(platform) != CL_SUCCESS || unload(platform) != CL_SUCCESS)
            _exit(2);
        cl_context_properties properties[] = {CL_CONTEXT_PLATFORM,(cl_context_properties)(uintptr_t)platform,0};
        cl_int error = 42;
        if (context(properties,CL_DEVICE_TYPE_GPU,NULL,NULL,&error) != NULL ||
            error != CL_DEVICE_NOT_FOUND)
            _exit(3);
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(child,&status,0) == child);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(dlclose(library) == 0);
    printf("PASS %s legacy compiler hint, platform unload twice and no-device context contract\n",argv[2]);
    return 0;
}
