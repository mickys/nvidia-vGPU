#define CL_TARGET_OPENCL_VERSION 120
#include <CL/cl.h>
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"line %d: %s\n",__LINE__,#x); return 1; } } while(0)
int main(void)
{
    HMODULE vendor=LoadLibraryW(L".\\osvgpu-opencl.dll");
    CHECK(vendor);
    cl_int (CL_API_CALL *ids)(cl_uint,cl_platform_id *,cl_uint *);
    cl_int (CL_API_CALL *unload)(cl_platform_id);
    cl_context (CL_API_CALL *context)(const cl_context_properties *,cl_device_type,
        void (CL_CALLBACK *)(const char *,const void *,size_t,void *),void *,cl_int *);
    FARPROC symbol=GetProcAddress(vendor,"clGetPlatformIDs");
    CHECK(symbol); memcpy(&ids,&symbol,sizeof(ids));
    symbol=GetProcAddress(vendor,"clUnloadPlatformCompiler");
    CHECK(symbol); memcpy(&unload,&symbol,sizeof(unload));
    symbol=GetProcAddress(vendor,"clCreateContextFromType");
    CHECK(symbol); memcpy(&context,&symbol,sizeof(context));
    cl_platform_id platform=NULL; cl_uint count=42;
    CHECK(ids(1,&platform,&count)==CL_SUCCESS && count==1 && platform);
    CHECK(unload(NULL)==CL_INVALID_PLATFORM);
    CHECK(unload((cl_platform_id)(uintptr_t)1)==CL_INVALID_PLATFORM);
    CHECK(unload(platform)==CL_SUCCESS && unload(platform)==CL_SUCCESS);
    cl_context_properties properties[]={CL_CONTEXT_PLATFORM,(cl_context_properties)(uintptr_t)platform,0};
    cl_int error=42;
    CHECK(context(properties,CL_DEVICE_TYPE_GPU,NULL,NULL,&error)==NULL && error==CL_DEVICE_NOT_FOUND);
    CHECK(FreeLibrary(vendor));
    puts("PASS Windows direct unload twice, invalid platforms and no-device context");
    return 0;
}
