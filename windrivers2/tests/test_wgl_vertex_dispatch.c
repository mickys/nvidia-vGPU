/* Windows OpenGL 1.1 ICD dispatch order: the 24 glVertex entries at 126..149.
 * Indices below are deliberately independent of osvgpu_gl_icd_abi.h. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu_gl_icd_abi.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define PROC(i, type) ((type)(void *)table->slots[i])
typedef void (APIENTRY *V2d)(GLdouble, GLdouble);
typedef void (APIENTRY *V2f)(GLfloat, GLfloat);
typedef void (APIENTRY *V2i)(GLint, GLint);
typedef void (APIENTRY *V2s)(GLshort, GLshort);
typedef void (APIENTRY *V3d)(GLdouble, GLdouble, GLdouble);
typedef void (APIENTRY *V3f)(GLfloat, GLfloat, GLfloat);
typedef void (APIENTRY *V3i)(GLint, GLint, GLint);
typedef void (APIENTRY *V3s)(GLshort, GLshort, GLshort);
typedef void (APIENTRY *V4d)(GLdouble, GLdouble, GLdouble, GLdouble);
typedef void (APIENTRY *V4f)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (APIENTRY *V4i)(GLint, GLint, GLint, GLint);
typedef void (APIENTRY *V4s)(GLshort, GLshort, GLshort, GLshort);
typedef void (APIENTRY *Vector)(const void *);
typedef void (APIENTRY *Mode)(GLenum);
typedef GLenum (APIENTRY *Error)(void);
typedef void (APIENTRY *Read)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *);
typedef void (APIENTRY *Clear)(GLbitfield);
typedef void (APIENTRY *ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat);
typedef void (APIENTRY *Viewport)(GLint, GLint, GLsizei, GLsizei);
typedef void (APIENTRY *Color)(GLfloat, GLfloat, GLfloat);
typedef void (APIENTRY *List)(GLuint, GLenum);
typedef void (APIENTRY *Call)(GLuint);

static const char *const names[24] = {
    "glVertex2d", "glVertex2dv", "glVertex2f", "glVertex2fv",
    "glVertex2i", "glVertex2iv", "glVertex2s", "glVertex2sv",
    "glVertex3d", "glVertex3dv", "glVertex3f", "glVertex3fv",
    "glVertex3i", "glVertex3iv", "glVertex3s", "glVertex3sv",
    "glVertex4d", "glVertex4dv", "glVertex4f", "glVertex4fv",
    "glVertex4i", "glVertex4iv", "glVertex4s", "glVertex4sv"
};

static void vertex(const osvgpu_gl_dispatch *table, int ordinal, int x)
{
    GLdouble d[4] = {x, 0, -1, 2};
    GLfloat f[4] = {x, 0, -1, 2};
    GLint i[4] = {x, 0, -1, 2};
    GLshort s[4] = {x, 0, -1, 2};
    switch (ordinal) {
    case 126: PROC(126,V2d)(d[0],d[1]); break;
    case 127: PROC(127,Vector)(d); break;
    case 128: PROC(128,V2f)(f[0],f[1]); break;
    case 129: PROC(129,Vector)(f); break;
    case 130: PROC(130,V2i)(i[0],i[1]); break;
    case 131: PROC(131,Vector)(i); break;
    case 132: PROC(132,V2s)(s[0],s[1]); break;
    case 133: PROC(133,Vector)(s); break;
    case 134: PROC(134,V3d)(d[0],d[1],d[2]); break;
    case 135: PROC(135,Vector)(d); break;
    case 136: PROC(136,V3f)(f[0],f[1],f[2]); break;
    case 137: PROC(137,Vector)(f); break;
    case 138: PROC(138,V3i)(i[0],i[1],i[2]); break;
    case 139: PROC(139,Vector)(i); break;
    case 140: PROC(140,V3s)(s[0],s[1],s[2]); break;
    case 141: PROC(141,Vector)(s); break;
    case 142: PROC(142,V4d)(d[0],d[1],d[2],d[3]); break;
    case 143: PROC(143,Vector)(d); break;
    case 144: PROC(144,V4f)(f[0],f[1],f[2],f[3]); break;
    case 145: PROC(145,Vector)(f); break;
    case 146: PROC(146,V4i)(i[0],i[1],i[2],i[3]); break;
    case 147: PROC(147,Vector)(i); break;
    case 148: PROC(148,V4s)(s[0],s[1],s[2],s[3]); break;
    case 149: PROC(149,Vector)(s); break;
    default: CHECK(0);
    }
}

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const int format = atoi(argv[1]);
    HWND window = CreateWindowA("STATIC", "vertex dispatch", WS_OVERLAPPEDWINDOW,
                                0, 0, 128, 128, NULL, NULL, NULL, NULL);
    CHECK(window);
    HDC dc = GetDC(window);
    CHECK(dc);
    HMODULE dll = LoadLibraryW(L".\\osvgpu-gl-icd.dll");
    CHECK(dll);
    BOOL (APIENTRY *set_format)(HDC,LONG) = (void *)GetProcAddress(dll,"DrvSetPixelFormat");
    osvgpu_gl_context_handle (APIENTRY *create)(HDC) = (void *)GetProcAddress(dll,"DrvCreateContext");
    const osvgpu_gl_dispatch *(APIENTRY *bind)(HDC,osvgpu_gl_context_handle,osvgpu_gl_set_dispatch) =
        (void *)GetProcAddress(dll,"DrvSetContext");
    BOOL (APIENTRY *release)(osvgpu_gl_context_handle) = (void *)GetProcAddress(dll,"DrvReleaseContext");
    BOOL (APIENTRY *destroy)(osvgpu_gl_context_handle) = (void *)GetProcAddress(dll,"DrvDeleteContext");
    CHECK(set_format && create && bind && release && destroy);
    PIXELFORMATDESCRIPTOR pfd;
    CHECK(DescribePixelFormat(dc,format,sizeof(pfd),&pfd));
    CHECK(set_format(dc,format) && SetPixelFormat(dc,format,&pfd));
    osvgpu_gl_context_handle ctx = create(dc);
    CHECK(ctx);
    const osvgpu_gl_dispatch *table = bind(dc,ctx,NULL);
    CHECK(table && table->count == 336);
    for (int n = 0; n < 24; ++n) {
        CHECK(table->slots[126+n]);
        printf("ordinal=%d name=%s present\n",126+n,names[n]);
    }
    PROC(OSVGPU_GL_VIEWPORT,Viewport)(0,0,64,64);
    PROC(OSVGPU_GL_CLEAR_COLOR,ClearColor)(0,0,0,0);
    PROC(OSVGPU_GL_COLOR3F,Color)(1,0,0);
    for (int n = 0; n < 24; ++n) {
        /* Compilation exercises the real dispatch path without a render device. */
        PROC(OSVGPU_GL_NEW_LIST,List)(1+n,GL_COMPILE);
        PROC(OSVGPU_GL_BEGIN,Mode)(GL_POINTS);
        vertex(table,126+n,n >= 16 ? 1 : 0);
        PROC(OSVGPU_GL_END,void (APIENTRY *)(void))();
        PROC(OSVGPU_GL_END_LIST,void (APIENTRY *)(void))();
        CHECK(PROC(OSVGPU_GL_GET_ERROR,Error)() == GL_NO_ERROR);
    }
    for (int n = 0; n < 24; ++n) {
        int ordinal = 126+n;
        int x = ordinal >= 142 ? 1 : 0;
        int pixel_x = ordinal >= 142 ? 48 : 32;
        GLubyte hit[4] = {0}, miss[4] = {0};
        PROC(OSVGPU_GL_CLEAR,Clear)(GL_COLOR_BUFFER_BIT);
        PROC(OSVGPU_GL_BEGIN,Mode)(GL_POINTS);
        vertex(table,ordinal,x);
        PROC(OSVGPU_GL_END,void (APIENTRY *)(void))();
        GLenum draw_error = PROC(OSVGPU_GL_GET_ERROR,Error)();
        printf("ordinal=%d draw_error=0x%x\n", ordinal, draw_error);
        CHECK(draw_error == GL_NO_ERROR);
        PROC(OSVGPU_GL_READ_PIXELS,Read)(pixel_x,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,hit);
        PROC(OSVGPU_GL_READ_PIXELS,Read)(pixel_x == 48 ? 32 : 48,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,miss);
        CHECK(PROC(OSVGPU_GL_GET_ERROR,Error)() == GL_NO_ERROR);
        printf("ordinal=%d hit=%u,%u,%u miss=%u,%u,%u\n",ordinal,
               hit[0],hit[1],hit[2],miss[0],miss[1],miss[2]);
        CHECK(hit[0] > 200 && hit[1] < 30 && hit[2] < 30 && miss[0] < 30);
    }
    /* Vector values must be copied when the display list is compiled. */
    GLint captured[4] = {1,0,-1,2};
    PROC(OSVGPU_GL_NEW_LIST,List)(80,GL_COMPILE);
    PROC(OSVGPU_GL_BEGIN,Mode)(GL_POINTS);
    PROC(147,Vector)(captured);
    PROC(OSVGPU_GL_END,void (APIENTRY *)(void))();
    PROC(OSVGPU_GL_END_LIST,void (APIENTRY *)(void))();
    captured[0] = 100;
    PROC(OSVGPU_GL_CLEAR,Clear)(GL_COLOR_BUFFER_BIT);
    PROC(OSVGPU_GL_CALL_LIST,Call)(80);
    GLubyte captured_pixel[4] = {0};
    PROC(OSVGPU_GL_READ_PIXELS,Read)(48,32,1,1,GL_RGBA,GL_UNSIGNED_BYTE,captured_pixel);
    CHECK(PROC(OSVGPU_GL_GET_ERROR,Error)() == GL_NO_ERROR && captured_pixel[0] > 200);
    CHECK(release(ctx) && destroy(ctx));
    ReleaseDC(window,dc);
    DestroyWindow(window);
    FreeLibrary(dll);
    puts("PASS 24 Windows vertex dispatch ordinals and projected pixel positions");
    return 0;
}
