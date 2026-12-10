#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/wglext.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_gl_icd_abi.h"

#define CHECK(x) do { if(!(x)){fprintf(stderr,"%d: %s (win32=%lu)\n",__LINE__,#x,GetLastError());return 1;} } while(0)
#define ENTRY(name,type,args) type (APIENTRY *name)args=(void *)GetProcAddress(dll,#name);CHECK(name)

int main(int argc,char **argv)
{
    CHECK(argc==2);
    HMODULE dll=LoadLibraryA(argv[1]);CHECK(dll);
    ENTRY(DrvValidateVersion,BOOL,(ULONG));
    ENTRY(DrvDescribePixelFormat,LONG,(HDC,LONG,ULONG,PIXELFORMATDESCRIPTOR *));
    ENTRY(DrvSetPixelFormat,BOOL,(HDC,LONG));
    ENTRY(DrvCreateContext,osvgpu_gl_context_handle,(HDC));
    ENTRY(DrvCreateLayerContext,osvgpu_gl_context_handle,(HDC,int));
    ENTRY(DrvSetContext,const osvgpu_gl_dispatch *,(HDC,osvgpu_gl_context_handle,osvgpu_gl_set_dispatch));
    ENTRY(DrvGetProcAddress,PROC,(LPCSTR));
    ENTRY(DrvSwapBuffers,BOOL,(HDC));
    ENTRY(DrvReleaseContext,BOOL,(osvgpu_gl_context_handle));
    ENTRY(DrvDeleteContext,BOOL,(osvgpu_gl_context_handle));
    CHECK(DrvValidateVersion(1) && !DrvValidateVersion(2));
    WNDCLASSA wc={.style=CS_OWNDC,.lpfnWndProc=DefWindowProcA,.hInstance=GetModuleHandleA(NULL),
                  .lpszClassName="IcdStartup"};
    CHECK(RegisterClassA(&wc));
    HWND window=CreateWindowA(wc.lpszClassName,"ICD startup test",WS_POPUP|WS_VISIBLE,0,0,64,64,NULL,NULL,wc.hInstance,NULL);
    CHECK(window);HDC dc=GetDC(window);CHECK(dc);
    PIXELFORMATDESCRIPTOR pfd={0};
    LONG count=DrvDescribePixelFormat(dc,0,0,NULL);
    CHECK(count==5);
    const int depth[]={0,16,32,32,24},stencil[]={0,0,0,0,8};
    for(int i=1;i<=count;++i){
        CHECK(DrvDescribePixelFormat(dc,i,sizeof(pfd),&pfd)==count);
        CHECK(pfd.nSize==sizeof(pfd) && pfd.nVersion==1 && pfd.iPixelType==PFD_TYPE_RGBA &&
              pfd.iLayerType==PFD_MAIN_PLANE && pfd.cColorBits==24);
        DWORD flags=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER;
        CHECK((pfd.dwFlags&flags)==flags && !(pfd.dwFlags&PFD_GENERIC_FORMAT));
        CHECK(pfd.cRedBits==8 && pfd.cGreenBits==8 && pfd.cBlueBits==8 && pfd.cAlphaBits==8);
        CHECK(pfd.cDepthBits==depth[i-1] && pfd.cStencilBits==stencil[i-1]);
    }
    CHECK(!DrvDescribePixelFormat(dc,count+1,sizeof(pfd),&pfd));
    CHECK(DrvSetPixelFormat(dc,5) && SetPixelFormat(dc,5,&pfd));
    CHECK(!DrvCreateLayerContext(dc,1));
    for(unsigned layer=0;layer<2;++layer){
        osvgpu_gl_context_handle ctx=layer?DrvCreateLayerContext(dc,0):DrvCreateContext(dc);CHECK(ctx);
        const osvgpu_gl_dispatch *table=DrvSetContext(dc,ctx,NULL);
        CHECK(table && table->count==OSVGPU_GL_DISPATCH_COUNT);
        const GLubyte *(APIENTRY *get)(GLenum)=(void *)table->slots[OSVGPU_GL_GET_STRING];
        CHECK(get && strstr((const char *)get(GL_RENDERER),"OSVGPU"));
        PFNWGLGETEXTENSIONSSTRINGARBPROC strings=(void *)DrvGetProcAddress("wglGetExtensionsStringARB");
        PFNWGLCHOOSEPIXELFORMATARBPROC choose=(void *)DrvGetProcAddress("wglChoosePixelFormatARB");
        PFNWGLGETPIXELFORMATATTRIBIVARBPROC query=(void *)DrvGetProcAddress("wglGetPixelFormatAttribivARB");
        PFNWGLSWAPINTERVALEXTPROC interval=(void *)DrvGetProcAddress("wglSwapIntervalEXT");
        CHECK(strings && choose && query && interval && DrvGetProcAddress("wglCreateContextAttribsARB"));
        const char *extensions=strings(dc);
        CHECK(extensions && strstr(extensions,"WGL_ARB_create_context ") && strstr(extensions,"WGL_OSVGPU_experimental_context") && strstr(extensions,"WGL_ARB_pixel_format"));
        const int request[]={WGL_STENCIL_BITS_ARB,8,WGL_DEPTH_BITS_ARB,24,WGL_DOUBLE_BUFFER_ARB,1,0};
        UINT matches=0;int selected=0;
        CHECK(choose(dc,request,NULL,1,&selected,&matches) && matches==1 && selected==5);
        const int attrs[]={WGL_NUMBER_PIXEL_FORMATS_ARB,WGL_RED_BITS_ARB,WGL_GREEN_BITS_ARB,WGL_BLUE_BITS_ARB,
            WGL_ALPHA_BITS_ARB,WGL_DEPTH_BITS_ARB,WGL_STENCIL_BITS_ARB,WGL_DOUBLE_BUFFER_ARB,WGL_ACCELERATION_ARB};
        int values[ARRAYSIZE(attrs)]={0};
        const int expected[]={5,8,8,8,8,24,8,1,WGL_FULL_ACCELERATION_ARB};
        CHECK(query(dc,selected,0,ARRAYSIZE(attrs),attrs,values) && !memcmp(values,expected,sizeof(values)));
        CHECK(interval(0));
        PFNWGLCREATECONTEXTATTRIBSARBPROC create=(void *)DrvGetProcAddress("wglCreateContextAttribsARB");
        const int defaults[]={0};
        HGLRC boot=create(dc,NULL,defaults);
        CHECK(boot && wglDeleteContext(boot));
        void (APIENTRY *begin)(GLenum)=(void *)table->slots[OSVGPU_GL_BEGIN];
        void (APIENTRY *end)(void)=(void *)table->slots[OSVGPU_GL_END];
        begin(GL_TRIANGLES);
        CHECK(!DrvSwapBuffers(dc) && GetLastError()==ERROR_INVALID_OPERATION);
        end();
        CHECK(DrvReleaseContext(ctx) && DrvDeleteContext(ctx));
        CHECK(!DrvSwapBuffers(dc) && GetLastError()==ERROR_INVALID_HANDLE);
    }
    ReleaseDC(window,dc);DestroyWindow(window);FreeLibrary(dll);
    puts("RESULT host_icd_startup PASS");return 0;
}
