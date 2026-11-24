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
typedef BOOL (APIENTRY *Swap)(HDC);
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
    SLOT(clear_color, void, (GLclampf, GLclampf, GLclampf, GLclampf), OSVGPU_GL_CLEAR_COLOR);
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
    clear_color(0, 0, 0, 0);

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
        CHECK(rgba[1] == (pass == 1 || (pass == 0 && format >= 3) ? 255 : 0));
        CHECK(rgba[2] == 0);
    }
}

static void expect_pixel(const osvgpu_gl_dispatch *table, const char *operation,
                         int mode, int width, const int expected[4])
{
    SLOT(get_error, GLenum, (void), OSVGPU_GL_GET_ERROR);
    SLOT(read_pixels, void, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, GLvoid *),
         OSVGPU_GL_READ_PIXELS);
    GLubyte rgba[4] = {};
    CHECK(get_error() == GL_NO_ERROR);
    read_pixels(width - 8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    CHECK(get_error() == GL_NO_ERROR);
    printf("%s mode=%d width=%d rgba=%u,%u,%u,%u\n",
           operation, mode, width, rgba[0], rgba[1], rgba[2], rgba[3]);
    for (int channel = 0; channel < 4; ++channel)
        CHECK(abs(rgba[channel] - expected[channel]) <= 1);
}

static void triangle(const osvgpu_gl_dispatch *table, GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    SLOT(begin, void, (GLenum), OSVGPU_GL_BEGIN);
    SLOT(end, void, (void), OSVGPU_GL_END);
    SLOT(vertex, void, (GLfloat, GLfloat, GLfloat), OSVGPU_GL_VERTEX3F);
    SLOT(color, void, (GLfloat, GLfloat, GLfloat, GLfloat), OSVGPU_GL_COLOR4F);
    color(r, g, b, a);
    begin(GL_TRIANGLES);
    vertex(-1, -1, 0);
    vertex(1, -1, 0);
    vertex(1, 1, 0);
    end();
}

static void verify_srgb(const osvgpu_gl_dispatch *table, BOOL capable, int width, int height)
{
    SLOT(viewport, void, (GLint, GLint, GLsizei, GLsizei), OSVGPU_GL_VIEWPORT);
    SLOT(enable, void, (GLenum), OSVGPU_GL_ENABLE);
    SLOT(disable, void, (GLenum), OSVGPU_GL_DISABLE);
    SLOT(is_enabled, GLboolean, (GLenum), OSVGPU_GL_IS_ENABLED);
    SLOT(blend_func, void, (GLenum, GLenum), OSVGPU_GL_BLEND_FUNC);
    SLOT(clear, void, (GLbitfield), OSVGPU_GL_CLEAR);
    SLOT(clear_color, void, (GLclampf, GLclampf, GLclampf, GLclampf), OSVGPU_GL_CLEAR_COLOR);
    static const int direct[2][4] = {{64, 128, 191, 96}, {137, 188, 225, 96}};
    static const int blended[2][4] = {{128, 96, 128, 112}, {188, 165, 188, 112}};
    static const int mixed[4] = {164, 126, 144, 112};

    viewport(0, 0, width, height);
    disable(GL_DEPTH_TEST);
    blend_func(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    // Set the clear color once. Conversion depends on the state at glClear.
    clear_color(0.25f, 0.5f, 0.75f, 0.375f);
    for (int mode = 0; mode < 3; ++mode) {
        const BOOL encode = capable && mode == 1;
        (mode == 1 ? enable : disable)(GL_FRAMEBUFFER_SRGB);
        CHECK(is_enabled(GL_FRAMEBUFFER_SRGB) == (mode == 1));
        disable(GL_BLEND);
        clear(GL_COLOR_BUFFER_BIT);
        expect_pixel(table, "clear", mode, width, direct[encode]);
        triangle(table, 0.25f, 0.5f, 0.75f, 0.375f);
        expect_pixel(table, "draw", mode, width, direct[encode]);
        enable(GL_BLEND);
        clear(GL_COLOR_BUFFER_BIT);
        expect_pixel(table, "clear with blending enabled", mode, width, direct[encode]);
        triangle(table, 0.75f, 0.25f, 0.25f, 0.5f);
        expect_pixel(table, "blend", mode, width, blended[encode]);
        if (encode) {
            clear(GL_COLOR_BUFFER_BIT);
            disable(GL_FRAMEBUFFER_SRGB);
            triangle(table, 0.75f, 0.25f, 0.25f, 0.5f);
            expect_pixel(table, "disabled blend over encoded destination", mode, width, mixed);
        }
    }
    disable(GL_BLEND);
    enable(GL_FRAMEBUFFER_SRGB);
    clear(GL_COLOR_BUFFER_BIT);
    expect_pixel(table, "before present", 1, width, direct[capable]);
}

static BOOL verify_present(HWND window, int width, int height, BOOL capable)
{
    static const int rgb[2][3] = {{64, 128, 191}, {137, 188, 225}};
    POINT sample = {width / 2, height / 2};
    CHECK(ClientToScreen(window, &sample));
    HDC screen = GetDC(NULL);
    CHECK(screen);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, 1, 1);
    CHECK(memory && bitmap);
    HGDIOBJ previous = SelectObject(memory, bitmap);
    CHECK(previous && previous != HGDI_ERROR);
    COLORREF color = CLR_INVALID;
    BOOL match = FALSE;
    for (int i = 0; i < 40 && !match; ++i) {
        Sleep(25);
        MSG message;
        while (PeekMessageW(&message, NULL, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        CHECK(BitBlt(memory, 0, 0, 1, 1, screen, sample.x, sample.y, SRCCOPY | CAPTUREBLT));
        color = GetPixel(memory, 0, 0);
        match = color != CLR_INVALID &&
            abs(GetRValue(color) - rgb[capable][0]) <= 1 &&
            abs(GetGValue(color) - rgb[capable][1]) <= 1 &&
            abs(GetBValue(color) - rgb[capable][2]) <= 1;
    }
    SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(NULL, screen);
    printf("present width=%d rgb=%u,%u,%u\n",
           width, GetRValue(color), GetGValue(color), GetBValue(color));
    return match;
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
    setvbuf(stdout, NULL, _IONBF, 0);
    const BOOL metadata_only = argc == 2 && !strcmp(argv[1], "--metadata");
    const BOOL submit_only = argc == 2 && !strcmp(argv[1], "--submit-only");
    const BOOL state_only = argc == 2 && !strcmp(argv[1], "--state-only");
    CHECK(argc == 1 || metadata_only || submit_only || state_only);
    HMODULE dll = LoadLibraryW(L".\\osvgpu-gl-icd.dll");
    CHECK(dll);
    LOAD(Lookup, DrvGetProcAddress);
    LOAD(Describe, DrvDescribePixelFormat);
    LOAD(SetFormat, DrvSetPixelFormat);
    LOAD(Swap, DrvSwapBuffers);
    LOAD(Create, DrvCreateContext);
    LOAD(Bind, DrvSetContext);
    LOAD(ContextOp, DrvReleaseContext);
    LOAD(ContextOp, DrvDeleteContext);
    PFNWGLCHOOSEPIXELFORMATARBPROC choose = (void *)DrvGetProcAddress("wglChoosePixelFormatARB");
    PFNWGLGETPIXELFORMATATTRIBIVARBPROC query_i = (void *)DrvGetProcAddress("wglGetPixelFormatAttribivARB");
    PFNWGLGETPIXELFORMATATTRIBFVARBPROC query_f = (void *)DrvGetProcAddress("wglGetPixelFormatAttribfvARB");
    PFNWGLGETEXTENSIONSSTRINGARBPROC extensions = (void *)DrvGetProcAddress("wglGetExtensionsStringARB");
    PFNWGLGETEXTENSIONSSTRINGEXTPROC extensions_ext = (void *)DrvGetProcAddress("wglGetExtensionsStringEXT");
    PFNWGLSWAPINTERVALEXTPROC set_interval = (void *)DrvGetProcAddress("wglSwapIntervalEXT");
    PFNWGLGETSWAPINTERVALEXTPROC get_interval = (void *)DrvGetProcAddress("wglGetSwapIntervalEXT");
    CHECK(set_interval && get_interval);
    SetLastError(0);
    CHECK(!set_interval(0) && GetLastError() == ERROR_DC_NOT_FOUND);
    CHECK(choose && query_i && query_f && extensions && extensions_ext);
    CHECK(DrvGetProcAddress("wglChoosePixelFormatEXT") == (void *)choose);
    CHECK(DrvGetProcAddress("wglGetPixelFormatAttribivEXT") == (void *)query_i);
    CHECK(DrvGetProcAddress("wglGetPixelFormatAttribfvEXT") == (void *)query_f);

    const WNDCLASSW cls = {.style = CS_OWNDC, .lpfnWndProc = DefWindowProcW,
        .hInstance = GetModuleHandleW(NULL), .lpszClassName = L"G04Depth24"};
    CHECK(RegisterClassW(&cls));
    BOOL visible = TRUE;
    const int reported_depth[] = {0, 16, 32, 32};
    for (int index = 1; index <= 4; ++index) {
        HWND window = CreateWindowW(cls.lpszClassName, cls.lpszClassName, WS_POPUP | WS_VISIBLE,
                                    0, 0, 32, 32, NULL, NULL, cls.hInstance, NULL);
        CHECK(window);
        UpdateWindow(window);
        HDC dc = GetDC(window);
        CHECK(dc);
        const char *ext = extensions(dc);
        CHECK(ext && strstr(ext, "WGL_ARB_framebuffer_sRGB"));
        const int attr[] = {WGL_NUMBER_PIXEL_FORMATS_ARB, WGL_DEPTH_BITS_ARB, WGL_STENCIL_BITS_ARB,
                            WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB};
        int integer[4];
        FLOAT real[4];
        CHECK(query_i(dc, index, 0, 4, attr, integer));
        CHECK(query_f(dc, index, 0, 4, attr, real));
        CHECK(integer[0] == 4 && integer[1] == reported_depth[index - 1] && integer[2] == 0);
        const BOOL capable = index == 4;
        CHECK(integer[3] == capable);
        for (UINT i = 0; i < ARRAYSIZE(integer); ++i)
            CHECK(real[i] == (FLOAT)integer[i]);

        if (index == 1) {
            const int all[] = {1, 2, 3, 4}, depth[] = {2, 3, 4}, deep[] = {3, 4};
            const int min16[] = {WGL_DEPTH_BITS_ARB, 16, 0};
            const int min24[] = {WGL_DRAW_TO_WINDOW_ARB, TRUE, WGL_DOUBLE_BUFFER_ARB, TRUE,
                                 WGL_DEPTH_BITS_ARB, 24, 0};
            const int min33[] = {WGL_DEPTH_BITS_ARB, 33, 0};
            const int stencil[] = {WGL_STENCIL_BITS_ARB, 1, 0};
            const FLOAT float16[] = {WGL_DEPTH_BITS_ARB, 15.5f, 0};
            verify_choice(choose, dc, NULL, NULL, 4, 4, all);
            verify_choice(choose, dc, NULL, NULL, 2, 2, all);
            verify_choice(choose, dc, NULL, NULL, 0, 0, NULL);
            verify_choice(choose, dc, min16, NULL, 4, 3, depth);
            verify_choice(choose, dc, min24, float16, 4, 3, depth);
            verify_choice(choose, dc, min24, NULL, 4, 2, deep);
            verify_choice(choose, dc, min33, NULL, 4, 0, NULL);
            verify_choice(choose, dc, stencil, NULL, 4, 0, NULL);
            const int srgb24[] = {WGL_SUPPORT_OPENGL_ARB, TRUE, WGL_DRAW_TO_WINDOW_ARB, TRUE,
                                  WGL_COLOR_BITS_ARB, 24, WGL_DEPTH_BITS_ARB, 24,
                                  WGL_DOUBLE_BUFFER_ARB, TRUE,
                                  WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, TRUE, 0};
            const int linear24[] = {WGL_DEPTH_BITS_ARB, 24,
                                    WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, FALSE, 0};
            const FLOAT srgb[] = {WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, TRUE, 0};
            const int encoded[] = {4};
            verify_choice(choose, dc, srgb24, NULL, 1, 1, encoded);
            verify_choice(choose, dc, min24, srgb, 4, 1, encoded);
            verify_choice(choose, dc, linear24, NULL, 4, 1, deep);
            verify_choice(choose, dc, min33, srgb, 4, 0, NULL);
            verify_choice(choose, dc, min24, NULL, 1, 1, deep);
        }
        PIXELFORMATDESCRIPTOR pfd;
        CHECK(DrvDescribePixelFormat(dc, 0, 0, NULL) == 4);
        CHECK(!DrvDescribePixelFormat(dc, 5, sizeof(pfd), &pfd));
        CHECK(!DrvSetPixelFormat(dc, 5));
        CHECK(DrvDescribePixelFormat(dc, index, sizeof(pfd), &pfd) == 4);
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
        CHECK(extensions_ext() && !strcmp(extensions_ext(), ext));
        CHECK(strstr(ext, "WGL_EXT_swap_control"));
        SLOT(get_string, const GLubyte *, (GLenum), OSVGPU_GL_GET_STRING);
        const char *gl_ext = (const char *)get_string(GL_EXTENSIONS);
        CHECK(gl_ext && strstr(gl_ext, "GL_EXT_SWAP_CONTROL"));
        CHECK(get_interval() == 1); /* A fresh drawable has its own default. */
        CHECK(set_interval(index & 1 ? 0 : 2));
        if (index == 1) {
            HWND other = CreateWindowW(cls.lpszClassName, cls.lpszClassName,
                                       WS_POPUP | WS_VISIBLE, 40, 0, 32, 32,
                                       NULL, NULL, cls.hInstance, NULL);
            CHECK(other);
            HDC other_dc = GetDC(other);
            CHECK(other_dc);
            CHECK(SetPixelFormat(other_dc, index, &pfd));
            osvgpu_gl_context_handle other_context = DrvCreateContext(other_dc);
            CHECK(other_context);
            CHECK(DrvReleaseContext(context));
            CHECK(DrvSetContext(other_dc, other_context, NULL));
            CHECK(get_interval() == 1 && set_interval(3) && get_interval() == 3);
            CHECK(DrvReleaseContext(other_context));
            CHECK(DrvSetContext(dc, context, NULL));
            CHECK(get_interval() == 0);
            CHECK(DrvDeleteContext(other_context));
            ReleaseDC(other, other_dc);
            DestroyWindow(other);
        }
        CHECK(get_interval() == (index & 1 ? 0 : 2));
        SetLastError(0);
        CHECK(!set_interval(-1) && GetLastError() == ERROR_INVALID_DATA);
        CHECK(get_interval() == (index & 1 ? 0 : 2));
        CHECK(set_interval(99) && get_interval() == 4);
        CHECK(set_interval(index & 1 ? 0 : 2));
        if (state_only) {
            CHECK(DrvReleaseContext(context) && DrvDeleteContext(context));
            ReleaseDC(window, dc);
            DestroyWindow(window);
            continue;
        }
        SLOT(enable, void, (GLenum), OSVGPU_GL_ENABLE);
        SLOT(get_integer, void, (GLenum, GLint *), OSVGPU_GL_GET_INTEGERV);
        SLOT(get_error, GLenum, (void), OSVGPU_GL_GET_ERROR);
        GLint depth_bits = -1, stencil_bits = -1;
        get_integer(GL_DEPTH_BITS, &depth_bits);
        get_integer(GL_STENCIL_BITS, &stencil_bits);
        CHECK(get_error() == GL_NO_ERROR && depth_bits == integer[1] && stencil_bits == integer[2]);
        GLint srgb_state = -1, srgb_format = -1;
        get_integer(GL_FRAMEBUFFER_SRGB, &srgb_state);
        get_integer(GL_FRAMEBUFFER_SRGB_CAPABLE_EXT, &srgb_format);
        CHECK(get_error() == GL_NO_ERROR && !srgb_state && srgb_format == capable);
        enable(GL_FRAMEBUFFER_SRGB);
        get_integer(GL_FRAMEBUFFER_SRGB, &srgb_state);
        CHECK(get_error() == GL_NO_ERROR && srgb_state == GL_TRUE);
        SLOT(disable, void, (GLenum), OSVGPU_GL_DISABLE);
        disable(GL_FRAMEBUFFER_SRGB);
        printf("format=%d legacy/ARB/GL depth=%d stencil=%d\n", index, depth_bits, stencil_bits);
        if (!metadata_only) {
            if (index > 1)
                verify_render(table, index, 32, 32);
            verify_srgb(table, capable, 32, 32);
            CHECK(DrvSwapBuffers(dc));
            if (!submit_only && !verify_present(window, 32, 32, capable))
                visible = FALSE;
            CHECK(SetWindowPos(window, NULL, 0, 0, 79, 51, SWP_NOMOVE | SWP_NOZORDER));
            SLOT(is_enabled, GLboolean, (GLenum), OSVGPU_GL_IS_ENABLED);
            CHECK(is_enabled(GL_FRAMEBUFFER_SRGB));
            SLOT(clear, void, (GLbitfield), OSVGPU_GL_CLEAR);
            clear(GL_COLOR_BUFFER_BIT);
            const int resized[2][4] = {{64, 128, 191, 96}, {137, 188, 225, 96}};
            expect_pixel(table, "first clear after resize", 1, 79, resized[capable]);
            if (index > 1)
                verify_render(table, index, 79, 51);
            verify_srgb(table, capable, 79, 51);
            CHECK(DrvSwapBuffers(dc));
            if (!submit_only && !verify_present(window, 79, 51, capable))
                visible = FALSE;
        }
        CHECK(DrvReleaseContext(context) && DrvDeleteContext(context));
        ReleaseDC(window, dc);
        DestroyWindow(window);
    }
    if (!visible)
        fprintf(stderr, "desktop presentation oracle failed\n");
    return visible ? 0 : 1;
}
