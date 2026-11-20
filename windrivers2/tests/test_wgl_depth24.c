#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu_gl_icd_abi.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s failed (Win32 0x%08lx)\n", __LINE__, #expr, GetLastError()); \
    exit(1); \
} } while (0)
#define LOAD(type, name) type name = (void *)GetProcAddress(dll, #name); CHECK(name)
#define SLOT(name, result, args, index) result (APIENTRY *name) args = (void *)table->slots[index]

typedef PROC (APIENTRY *Lookup)(LPCSTR);
typedef LONG (APIENTRY *Describe)(HDC, LONG, ULONG, PIXELFORMATDESCRIPTOR *);
typedef BOOL (APIENTRY *SetFormat)(HDC, LONG);
typedef osvgpu_gl_context_handle (APIENTRY *Create)(HDC);
typedef const osvgpu_gl_dispatch *(APIENTRY *Bind)(
    HDC, osvgpu_gl_context_handle, osvgpu_gl_set_dispatch);
typedef BOOL (APIENTRY *ContextOp)(osvgpu_gl_context_handle);

static void verify_render(const osvgpu_gl_dispatch *table, int format, int width, int height)
{
    SLOT(viewport, void, (GLint, GLint, GLsizei, GLsizei), OSVGPU_GL_VIEWPORT);
    SLOT(enable, void, (GLenum), OSVGPU_GL_ENABLE);
    SLOT(get_error, GLenum, (void), OSVGPU_GL_GET_ERROR);
    SLOT(clear, void, (GLbitfield), OSVGPU_GL_CLEAR);
    SLOT(clear_depth, void, (GLclampd), OSVGPU_GL_CLEAR_DEPTH);
    SLOT(depth_func, void, (GLenum), OSVGPU_GL_DEPTH_FUNC);
    SLOT(begin, void, (GLenum), OSVGPU_GL_BEGIN);
    SLOT(end, void, (void), OSVGPU_GL_END);
    SLOT(vertex, void, (GLfloat, GLfloat, GLfloat), OSVGPU_GL_VERTEX3F);
    SLOT(color, void, (GLfloat, GLfloat, GLfloat), OSVGPU_GL_COLOR3F);
    SLOT(read_pixels, void, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *),
         OSVGPU_GL_READ_PIXELS);

    viewport(0, 0, width, height);
    enable(GL_DEPTH_TEST);
    depth_func(GL_LESS);

    for (int pass = 0; pass < 3; ++pass) {
        /* Window depths 0.375 and 0.375 + 2^-20 round to the same D16 value.
           They differ by about 16 D24 UNORM steps. */
        const double clear_value = pass == 2 ? 0.25 : 1.0;
        clear_depth(clear_value);
        clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        CHECK(get_error() == GL_NO_ERROR);
        for (int triangle = 0; triangle < 2; ++triangle) {
            const BOOL farther = triangle == (pass == 1 ? 1 : 0);
            const GLfloat z = farther ? -0.25f + 0x1p-19f : -0.25f;
            color(farther, !farther, 0);
            begin(GL_TRIANGLES);
            vertex(-1, -1, z);
            vertex(1, -1, z);
            vertex(1, 1, z);
            end();
            CHECK(get_error() == GL_NO_ERROR);
        }
        GLubyte rgba[4] = {};
        read_pixels(width * 3 / 4, height / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
        CHECK(get_error() == GL_NO_ERROR);
        printf("D%d %dx%d clear=%g order=%s pixel=%u,%u,%u\n", format == 2 ? 16 : 32,
               width, height, clear_value, pass == 1 ? "near-first" : "far-first",
               rgba[0], rgba[1], rgba[2]);
        CHECK(rgba[0] == (pass == 0 && format == 2 ? 255 : 0));
        CHECK(rgba[1] == (pass == 1 || (pass == 0 && format == 3) ? 255 : 0));
        CHECK(rgba[2] == 0);
    }
}

static void verify_choice(PFNWGLCHOOSEPIXELFORMATARBPROC choose, HDC dc,
                          const int *request, const FLOAT *float_request, UINT capacity,
                          UINT expected_count, const int *expected_formats)
{
    int matches[] = {-1, -1, -1, -1};
    UINT count = 99;
    CHECK(choose(dc, request, float_request, capacity, matches, &count));
    CHECK(count == expected_count);
    for (UINT i = 0; i < ARRAYSIZE(matches); ++i)
        CHECK(matches[i] == (i < count ? expected_formats[i] : -1));
}

int main(int argc, char **argv)
{
    const BOOL metadata_only = argc == 2 && !strcmp(argv[1], "--metadata");
    CHECK(argc == 1 || metadata_only);
    HMODULE dll = LoadLibraryW(L".\\osvgpu-gl-icd.dll");
    CHECK(dll);
    LOAD(Lookup, DrvGetProcAddress);
    LOAD(Describe, DrvDescribePixelFormat);
    LOAD(SetFormat, DrvSetPixelFormat);
    LOAD(Create, DrvCreateContext);
    LOAD(Bind, DrvSetContext);
    LOAD(ContextOp, DrvReleaseContext);
    LOAD(ContextOp, DrvDeleteContext);
    PFNWGLCHOOSEPIXELFORMATARBPROC choose = (void *)DrvGetProcAddress("wglChoosePixelFormatARB");
    PFNWGLGETPIXELFORMATATTRIBIVARBPROC query_i = (void *)DrvGetProcAddress("wglGetPixelFormatAttribivARB");
    PFNWGLGETPIXELFORMATATTRIBFVARBPROC query_f = (void *)DrvGetProcAddress("wglGetPixelFormatAttribfvARB");
    PFNWGLGETEXTENSIONSSTRINGARBPROC extensions = (void *)DrvGetProcAddress("wglGetExtensionsStringARB");
    CHECK(choose && query_i && query_f && extensions);

    const WNDCLASSW cls = {.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW,
        .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"G04Depth24"};
    CHECK(RegisterClassW(&cls));
    const int reported_depth[] = {0, 16, 32};
    for (int index = 1; index <= 3; ++index) {
        HWND window = CreateWindowW(cls.lpszClassName, cls.lpszClassName, WS_POPUP | WS_VISIBLE,
                                    0, 0, 32, 32, NULL, NULL, cls.hInstance, NULL);
        CHECK(window);
        HDC dc = GetDC(window);
        CHECK(dc);
        const char *ext = extensions(dc);
        CHECK(ext && !strcmp(ext, "WGL_ARB_extensions_string WGL_ARB_pixel_format"));
        const int attr[] = {WGL_NUMBER_PIXEL_FORMATS_ARB, WGL_DEPTH_BITS_ARB, WGL_STENCIL_BITS_ARB};
        int integer[3];
        FLOAT real[3];
        CHECK(query_i(dc, index, 0, 3, attr, integer));
        CHECK(query_f(dc, index, 0, 3, attr, real));
        CHECK(integer[0] == 3 && integer[1] == reported_depth[index - 1] && integer[2] == 0);
        for (UINT i = 0; i < ARRAYSIZE(integer); ++i)
            CHECK(real[i] == (FLOAT)integer[i]);

        if (index == 1) {
            const int all[] = {1, 2, 3}, depth[] = {2, 3}, deep[] = {3};
            const int min16[] = {WGL_DEPTH_BITS_ARB, 16, 0};
            const int min24[] = {WGL_DRAW_TO_WINDOW_ARB, TRUE, WGL_DOUBLE_BUFFER_ARB, TRUE,
                                 WGL_DEPTH_BITS_ARB, 24, 0};
            const int min33[] = {WGL_DEPTH_BITS_ARB, 33, 0};
            const int stencil[] = {WGL_STENCIL_BITS_ARB, 1, 0};
            const FLOAT float16[] = {WGL_DEPTH_BITS_ARB, 15.5f, 0};
            verify_choice(choose, dc, NULL, NULL, 4, 3, all);
            verify_choice(choose, dc, NULL, NULL, 2, 2, all);
            verify_choice(choose, dc, NULL, NULL, 0, 0, NULL);
            verify_choice(choose, dc, min16, NULL, 4, 2, depth);
            verify_choice(choose, dc, min24, float16, 4, 2, depth);
            verify_choice(choose, dc, min24, NULL, 4, 1, deep);
            verify_choice(choose, dc, min33, NULL, 4, 0, NULL);
            verify_choice(choose, dc, stencil, NULL, 4, 0, NULL);
            const int srgb[] = {WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, TRUE, 0};
            int unchanged = -1;
            UINT count = 99;
            SetLastError(0);
            CHECK(!choose(dc, srgb, NULL, 1, &unchanged, &count));
            CHECK(GetLastError() == ERROR_INVALID_DATA && unchanged == -1 && count == 99);
        }
        PIXELFORMATDESCRIPTOR pfd;
        CHECK(DrvDescribePixelFormat(dc, 0, 0, NULL) == 3);
        CHECK(!DrvDescribePixelFormat(dc, 4, sizeof(pfd), &pfd));
        CHECK(!DrvSetPixelFormat(dc, 4));
        CHECK(DrvDescribePixelFormat(dc, index, sizeof(pfd), &pfd) == 3);
        CHECK(pfd.cDepthBits == integer[1] && pfd.cStencilBits == integer[2]);
        CHECK(pfd.dwFlags == (PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER |
                              PFD_SUPPORT_COMPOSITION));
        CHECK(DrvSetPixelFormat(dc, index));
        /* GDI owns the DC index. Under Wine it supplies an index from its own table.
           The candidate descriptor and chooser were checked through the ICD above. */
        CHECK(DescribePixelFormat(dc, index, sizeof(pfd), &pfd));
        CHECK(SetPixelFormat(dc, index, &pfd) && GetPixelFormat(dc) == index);
        const osvgpu_gl_context_handle context = DrvCreateContext(dc);
        CHECK(context);
        const osvgpu_gl_dispatch *table = DrvSetContext(dc, context, NULL);
        CHECK(table);
        SLOT(enable, void, (GLenum), OSVGPU_GL_ENABLE);
        SLOT(get_integer, void, (GLenum, GLint *), OSVGPU_GL_GET_INTEGERV);
        SLOT(get_error, GLenum, (void), OSVGPU_GL_GET_ERROR);
        GLint depth_bits = -1, stencil_bits = -1;
        get_integer(GL_DEPTH_BITS, &depth_bits);
        get_integer(GL_STENCIL_BITS, &stencil_bits);
        CHECK(get_error() == GL_NO_ERROR && depth_bits == integer[1] && stencil_bits == integer[2]);
        enable(GL_FRAMEBUFFER_SRGB);
        CHECK(get_error() == GL_INVALID_ENUM);
        printf("format=%d legacy/ARB/GL depth=%d stencil=%d\n", index, depth_bits, stencil_bits);
        if (!metadata_only && index > 1) {
            verify_render(table, index, 32, 32);
            CHECK(SetWindowPos(window, NULL, 0, 0, 79, 51, SWP_NOMOVE | SWP_NOZORDER));
            verify_render(table, index, 79, 51);
        }
        CHECK(DrvReleaseContext(context) && DrvDeleteContext(context));
        ReleaseDC(window, dc);
        DestroyWindow(window);
    }
    return 0;
}
