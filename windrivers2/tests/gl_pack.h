#ifndef GL_PACK_H
#define GL_PACK_H
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
static void pixel(int x, int y, int r, int g, int b, int tolerance)
{
    GLubyte value[4] = {19, 37, 71, 0};
    glReadPixels(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, value);
    if (abs(value[0]-r)>tolerance || abs(value[1]-g)>tolerance || abs(value[2]-b)>tolerance) {
        printf("pixel (%d,%d) RGB %u,%u,%u expected %d,%d,%d tolerance %d\n",
               x,y,value[0],value[1],value[2],r,g,b,tolerance);
        ++failures;
    }
}

static int display_origin(POINT *origin)
{
    for (DWORD i=0;;++i) {
        DISPLAY_DEVICEA output = {.cb=sizeof(output)};
        if (!EnumDisplayDevicesA(NULL,i,&output,0)) return 0;
        if ((output.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) &&
            strstr(output.DeviceString,"Open Source vGPU")) {
            DEVMODEA mode = {.dmSize=sizeof(mode)};
            if (EnumDisplaySettingsA(output.DeviceName,ENUM_CURRENT_SETTINGS,&mode)) {
                *origin=(POINT){mode.dmPosition.x,mode.dmPosition.y};
                return 1;
            }
        }
    }
}

static int run(const char *name, int depth, int stencil, void (*draw)(void))
{
    WNDCLASSA wc = {.style=CS_OWNDC, .lpfnWndProc=DefWindowProcA,
                    .hInstance=GetModuleHandleA(NULL), .lpszClassName="OsVgpuGLPack"};
    POINT origin;
    HWND window=NULL;
    HDC dc=NULL;
    HGLRC context=NULL;
    int passed=0;
    if (!display_origin(&origin) || !RegisterClassA(&wc)) goto done;
    window=CreateWindowA(wc.lpszClassName,name,WS_POPUP|WS_VISIBLE,origin.x,origin.y,
                         64,64,NULL,NULL,wc.hInstance,NULL);
    if (!window || !(dc=GetDC(window))) goto done;
    PIXELFORMATDESCRIPTOR pfd;
    DWORD flags=PFD_DRAW_TO_WINDOW|PFD_SUPPORT_OPENGL|PFD_DOUBLEBUFFER;
    int count=DescribePixelFormat(dc,1,sizeof(pfd),&pfd), format;
    for (format=1;format<=count;++format) {
        if (DescribePixelFormat(dc,format,sizeof(pfd),&pfd) &&
            (pfd.dwFlags & flags)==flags && !(pfd.dwFlags & (PFD_GENERIC_FORMAT|PFD_STEREO)) &&
            pfd.iPixelType==PFD_TYPE_RGBA && pfd.cRedBits>=8 && pfd.cGreenBits>=8 &&
            pfd.cBlueBits>=8 && pfd.cDepthBits>=depth && pfd.cStencilBits>=stencil) break;
    }
    if (format>count) { printf("Missing ICD pixel format depth=%d stencil=%d\n",depth,stencil); goto done; }
    if (!SetPixelFormat(dc,format,&pfd) || !(context=wglCreateContext(dc)) ||
        !wglMakeCurrent(dc,context)) goto done;
    const char *renderer=(const char *)glGetString(GL_RENDERER);
    printf("renderer=%s\n",renderer?renderer:"(null)");
    if (!renderer || strcmp(renderer,"OSVGPU hardware ICD (D3D11 triangle)")) goto done;
    glViewport(0,0,64,64);
    glDrawBuffer(GL_BACK);
    glReadBuffer(GL_BACK);
    glDisable(GL_DITHER);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0,64,0,64,-1,1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0,0,0,1);
    glClear(GL_COLOR_BUFFER_BIT);
    draw();
    GLenum error=glGetError();
    if (error) printf("glGetError=0x%x\n",error);
    passed=!failures && !error;
done:
    if (context) { wglMakeCurrent(NULL,NULL); wglDeleteContext(context); }
    if (dc) ReleaseDC(window,dc);
    if (window) DestroyWindow(window);
    printf("RESULT %s %s\n",name,passed?"PASS":"FAIL");
    return passed?0:1;
}
#endif
