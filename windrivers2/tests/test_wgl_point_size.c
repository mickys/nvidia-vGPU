/* Native Windows readback case for aliased GL 1.1 point rasterization. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <stdlib.h>
#include "osvgpu_gl_icd_abi.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s failed (0x%08lx)\n", __LINE__, #x, GetLastError()); exit(1); } } while (0)
#define SLOT(i, type) ((type)(void *)table->slots[(i)])
typedef void (APIENTRY *Void)(void);
typedef void (APIENTRY *EnumFn)(GLenum);
typedef void (APIENTRY *SizeFn)(GLfloat);
typedef void (APIENTRY *VertexFn)(GLfloat, GLfloat, GLfloat);
typedef void (APIENTRY *ColorFn)(GLfloat, GLfloat, GLfloat);
typedef void (APIENTRY *ClearFn)(GLbitfield);
typedef void (APIENTRY *ReadFn)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *);
typedef void (APIENTRY *ClipFn)(GLenum, const GLdouble *);
typedef GLenum (APIENTRY *ErrorFn)(void);

int main(int argc, char **argv)
{
    CHECK(argc == 2);
    const int format = atoi(argv[1]);
    HWND window = CreateWindowA("STATIC", "point size", WS_OVERLAPPEDWINDOW,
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
    CHECK(table && table->count == OSVGPU_GL_DISPATCH_COUNT && table->slots[173]);

    SLOT(OSVGPU_GL_VIEWPORT, void (APIENTRY *)(GLint,GLint,GLsizei,GLsizei))(0,0,64,64);
    SLOT(OSVGPU_GL_CLEAR_COLOR, void (APIENTRY *)(GLfloat,GLfloat,GLfloat,GLfloat))(0,0,0,0);
    SLOT(OSVGPU_GL_COLOR3F, ColorFn)(1,0,0);
    SizeFn size = SLOT(OSVGPU_GL_POINT_SIZE, SizeFn);
    EnumFn begin = SLOT(OSVGPU_GL_BEGIN, EnumFn);
    Void end = SLOT(OSVGPU_GL_END, Void);
    VertexFn vertex = SLOT(OSVGPU_GL_VERTEX3F, VertexFn);
    ClearFn clear = SLOT(OSVGPU_GL_CLEAR, ClearFn);
    ReadFn read = SLOT(OSVGPU_GL_READ_PIXELS, ReadFn);
    ErrorFn get_error = SLOT(OSVGPU_GL_GET_ERROR, ErrorFn);
    EnumFn enable = SLOT(OSVGPU_GL_ENABLE, EnumFn);
    EnumFn disable = SLOT(OSVGPU_GL_DISABLE, EnumFn);
    void (APIENTRY *polygon_mode)(GLenum,GLenum) = SLOT(OSVGPU_GL_POLYGON_MODE, void (APIENTRY *)(GLenum,GLenum));
    ClipFn clip_plane = SLOT(OSVGPU_GL_CLIP_PLANE, ClipFn);

    GLubyte pixels[64 * 64 * 4];
    const GLfloat widths[] = {3, 4, 8};
    const unsigned expected[] = {9, 16, 64};
    for (unsigned i = 0; i < 3; ++i) {
        clear(GL_COLOR_BUFFER_BIT);
        size(widths[i]);
        begin(GL_POINTS); vertex(0,0,0); end();
        CHECK(get_error() == GL_NO_ERROR);
        read(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        CHECK(get_error() == GL_NO_ERROR);
        unsigned red = 0;
        for (unsigned p = 0; p < 64 * 64; ++p)
            red += pixels[p * 4] > 200 && pixels[p * 4 + 1] < 30;
        printf("point width=%g red pixels=%u expected=%u\n", widths[i], red, expected[i]);
        CHECK(red == expected[i]);
    }

    /* Polygon state must not cull or turn expanded points into outlines. */
    clear(GL_COLOR_BUFFER_BIT);
    size(3);
    enable(GL_CULL_FACE);
    polygon_mode(GL_FRONT_AND_BACK, GL_LINE);
    begin(GL_POINTS); vertex(0,0,0); end();
    CHECK(get_error() == GL_NO_ERROR);
    read(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    unsigned polygon_state_pixels = 0;
    for (unsigned p = 0; p < 64 * 64; ++p)
        polygon_state_pixels += pixels[p * 4] > 200;
    CHECK(polygon_state_pixels == 9);
    disable(GL_CULL_FACE);
    polygon_mode(GL_FRONT_AND_BACK, GL_FILL);

    /* A center outside the original homogeneous clip volume cannot leak in. */
    clear(GL_COLOR_BUFFER_BIT);
    size(8);
    begin(GL_POINTS); vertex(1.01f,0,0); end();
    CHECK(get_error() == GL_NO_ERROR);
    read(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    for (unsigned p = 0; p < 64 * 64; ++p) CHECK(pixels[p * 4] == 0);

    /* The original center also obeys user clip planes before quad expansion. */
    const GLdouble plane[4] = {1,0,0,0};
    clip_plane(GL_CLIP_PLANE0, plane);
    enable(GL_CLIP_PLANE0);
    clear(GL_COLOR_BUFFER_BIT);
    begin(GL_POINTS); vertex(-0.1f,0,0); end();
    CHECK(get_error() == GL_NO_ERROR);
    read(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
    for (unsigned p = 0; p < 64 * 64; ++p) CHECK(pixels[p * 4] == 0);

    CHECK(release(ctx) && destroy(ctx));
    ReleaseDC(window,dc);
    DestroyWindow(window);
    FreeLibrary(dll);
    puts("PASS glPointSize native pixel counts, clipping, and polygon-state isolation");
    return 0;
}
