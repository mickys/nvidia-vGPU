/* Direct loaded-ICD control. The application uses no opengl32 entry points. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu_gl_icd_abi.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d: %s (Win32 0x%08lx)\n", __LINE__, #expr, GetLastError()); \
    exit(1); \
} } while (0)
#define LOAD(name, result, args) result (APIENTRY *name) args = (void *)GetProcAddress(dll, #name)
#define GL(name, result, args, call, slot) \
    static result name args { \
        result (APIENTRY *fn) args = (void *)table->slots[OSVGPU_GL_##slot]; \
        return fn call; \
    }

typedef osvgpu_gl_context_handle Handle;
static const osvgpu_gl_dispatch *table;

GL(error, GLenum, (void), (), GET_ERROR)
GL(new_list, void, (GLuint id, GLenum mode), (id,mode), NEW_LIST)
GL(end_list, void, (void), (), END_LIST)
GL(call_list, void, (GLuint id), (id), CALL_LIST)
GL(gen, void, (GLsizei n, GLuint *ids), (n, ids), GEN_TEXTURES)
GL(remove_names, void, (GLsizei n, const GLuint *ids), (n, ids), DELETE_TEXTURES)
GL(bind, void, (GLenum target, GLuint id), (target, id), BIND_TEXTURE)
GL(is_texture, GLboolean, (GLuint id), (id), IS_TEXTURE)
GL(enabled, GLboolean, (GLenum cap), (cap), IS_ENABLED)
GL(enable, void, (GLenum cap), (cap), ENABLE)
GL(disable, void, (GLenum cap), (cap), DISABLE)
GL(get_int, void, (GLenum name, GLint *out), (name, out), GET_INTEGERV)
GL(param, void, (GLenum target, GLenum name, GLint val), (target, name, val), TEX_PARAMETER_I)
GL(image, void, (GLenum t, GLint l, GLint f, GLsizei w, GLsizei h, GLint b, GLenum pf,
                 GLenum type, const void *p), (t,l,f,w,h,b,pf,type,p), TEX_IMAGE2D)
GL(store, void, (GLenum name, GLint val), (name,val), PIXEL_STORE_I)
GL(viewport, void, (GLint x, GLint y, GLsizei w, GLsizei h), (x,y,w,h), VIEWPORT)
GL(clear_color, void, (GLfloat r, GLfloat g, GLfloat b, GLfloat a), (r,g,b,a), CLEAR_COLOR)
GL(clear, void, (GLbitfield bits), (bits), CLEAR)
GL(color, void, (GLfloat r, GLfloat g, GLfloat b, GLfloat a), (r,g,b,a), COLOR4F)
GL(begin, void, (GLenum mode), (mode), BEGIN)
GL(end, void, (void), (), END)
GL(coord, void, (GLfloat s, GLfloat t), (s,t), TEX_COORD2F)
GL(vertex, void, (GLfloat x, GLfloat y), (x,y), VERTEX2F)
GL(read_pixel, void, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p),
   (x,y,w,h,f,t,p), READ_PIXELS)

static void expect_error(GLenum expected)
{
    const GLenum actual = error();
    if (actual != expected)
        fprintf(stderr, "GL error 0x%x expected 0x%x\n", actual, expected);
    CHECK(actual == expected);
}

static void expect_binding(GLuint wanted)
{
    GLint id = -1;
    get_int(GL_TEXTURE_BINDING_2D, &id);
    CHECK((GLuint)id == wanted);
    expect_error(GL_NO_ERROR);
}

static void upload(GLsizei w, GLsizei h, const GLubyte *pixels)
{
    image(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    expect_error(GL_NO_ERROR);
}

static void filters(GLint filter)
{
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filter);
    param(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filter);
    expect_error(GL_NO_ERROR);
}

static void pixel(const char *label, int x, int y, const GLubyte expected[4], int tolerance)
{
    GLubyte rgba[4] = {};
    read_pixel(x, y, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    expect_error(GL_NO_ERROR);
    printf("%s (%d,%d) rgba=%u,%u,%u,%u expected=%u,%u,%u,%u\n", label, x, y,
           rgba[0], rgba[1], rgba[2], rgba[3], expected[0], expected[1], expected[2], expected[3]);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(abs(rgba[i] - expected[i]) <= tolerance);
}

static void corner(float x, float y, float s, float t)
{
    coord(s, t);
    vertex(x, y);
}

/* GL 1.1 screen-aligned, modulated texture quad. UVs either span the image
 * or hold at its center as an independent filtering control. */
static void quad(BOOL center, GLfloat modulation)
{
    viewport(0, 0, 64, 64);
    clear_color(0, 0, 0, 0);
    clear(GL_COLOR_BUFFER_BIT);
    color(modulation, 1, modulation, 1);
    const GLfloat lo = center ? 0.5f : 0.0f, hi = center ? 0.5f : 1.0f;
    begin(GL_QUADS);
    corner(-1, -1, lo, lo);
    corner(1, -1, hi, lo);
    corner(1, 1, hi, hi);
    corner(-1, 1, lo, hi);
    end();
    expect_error(GL_NO_ERROR);
}

static const GLubyte atlas[4][4] = {
    {64, 0, 0, 96}, {0, 0, 128, 192}, {0, 255, 0, 64}, {192, 192, 32, 255}
};
static const GLubyte atlas_encoded[4][4] = {
    {137, 0, 0, 96}, {0, 0, 188, 192}, {0, 255, 0, 64}, {225, 225, 99, 255}
};
static const GLubyte white[4] = {255, 255, 255, 255};
static const GLubyte replacement[4] = {19, 53, 211, 113};
static const GLubyte isolated[4] = {178, 42, 39, 81};
static const GLubyte padded[16] = {19, 53, 211, 113, 253, 253, 253, 253, 178, 42, 39, 81};

int main(int argc, char **argv)
{
    CHECK(argc == 3);
    const int format = atoi(argv[1]);
    const BOOL pixels = !strcmp(argv[2], "--pixels");
    CHECK(pixels || !strcmp(argv[2], "--state"));
    HMODULE dll = LoadLibraryW(L".\\osvgpu-gl-icd.dll");
    CHECK(dll);
    LOAD(DrvSetPixelFormat, BOOL, (HDC,LONG));
    LOAD(DrvCreateContext, Handle, (HDC));
    LOAD(DrvSetContext, const osvgpu_gl_dispatch *, (HDC,Handle,osvgpu_gl_set_dispatch));
    LOAD(DrvShareLists, BOOL, (Handle,Handle));
    LOAD(DrvReleaseContext, BOOL, (Handle));
    LOAD(DrvDeleteContext, BOOL, (Handle));
    CHECK(DrvSetPixelFormat && DrvCreateContext && DrvSetContext && DrvShareLists &&
          DrvReleaseContext && DrvDeleteContext);

    RECT frame = {0,0,64,64};
    CHECK(AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE));
    HWND window = CreateWindowA("STATIC", "OSVGPU texture probe", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        0, 0, frame.right-frame.left, frame.bottom-frame.top, NULL, NULL, NULL, NULL);
    CHECK(window);
    RECT client;
    CHECK(GetClientRect(window, &client) && client.right >= 64 && client.bottom >= 64);
    HDC dc = GetDC(window);
    PIXELFORMATDESCRIPTOR pfd;
    CHECK(DescribePixelFormat(dc, format, sizeof(pfd), &pfd));
    CHECK(DrvSetPixelFormat(dc, format) && SetPixelFormat(dc, format, &pfd));
    Handle a = DrvCreateContext(dc), b = DrvCreateContext(dc), c = DrvCreateContext(dc);
    CHECK(a && b && c);
#define SELECT(ctx) do { table = DrvSetContext(dc, ctx, NULL); CHECK(table && table->count == 336); } while (0)

    SELECT(a);
    CHECK(!enabled(GL_TEXTURE_2D));
    expect_binding(0);
    GLuint id = 0;
    gen(1, &id);
    expect_error(GL_NO_ERROR);
    CHECK(id && !is_texture(id));
    bind(GL_TEXTURE_2D, id);
    CHECK(is_texture(id));
    expect_binding(id);
    upload(2, 2, atlas[0]);
    image(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas);
    expect_error(GL_INVALID_VALUE);
    if (pixels) {
        enable(GL_TEXTURE_2D);
        quad(FALSE, 1);
        pixel("incomplete min filter", 16, 16, white, 0);
    }
    filters(GL_NEAREST);
    enable(GL_TEXTURE_2D);
    if (pixels) {
        for (int srgb = 0; srgb < 3; ++srgb) {
            (srgb == 1 ? enable : disable)(GL_FRAMEBUFFER_SRGB);
            quad(FALSE, 1);
            const GLubyte (*expected)[4] = format == 4 && srgb == 1 ? atlas_encoded : atlas;
            for (int i = 0; i < 4; ++i)
                pixel("atlas", i & 1 ? 48 : 16, i & 2 ? 48 : 16, expected[i], 1);
        }
        quad(FALSE, 0.5f);
        pixel("modulate red", 16, 16, (const GLubyte[]){32,0,0,96}, 0);
        pixel("modulate blue", 48, 16, (const GLubyte[]){0,0,64,192}, 0);
        filters(GL_LINEAR);
        quad(TRUE, 1);
        pixel("linear average", 16, 16, (const GLubyte[]){64,112,40,152}, 1);
        filters(GL_NEAREST);
        disable(GL_TEXTURE_2D);
        quad(FALSE, 1);
        pixel("texture disabled", 16, 16, white, 0);
        enable(GL_TEXTURE_2D);
    }

    bind(GL_TEXTURE_2D, 0);
    filters(GL_NEAREST);
    upload(1, 1, isolated);
    if (pixels) {
        quad(FALSE, 1);
        pixel("source default texture", 16, 16, isolated, 0);
    }
    new_list(71, GL_COMPILE);
    bind(GL_TEXTURE_2D, id);
    coord(0.25f, 0.25f);
    end_list();
    expect_binding(0);
    call_list(71);
    expect_binding(id);

    SELECT(c);
    expect_binding(0);
    CHECK(!is_texture(id) && !enabled(GL_TEXTURE_2D));
    bind(GL_TEXTURE_2D, id);
    filters(GL_NEAREST);
    upload(1, 1, isolated);
    CHECK(!DrvShareLists(a, c) && GetLastError() == ERROR_INVALID_OPERATION);
    enable(GL_TEXTURE_2D);
    if (pixels) {
        quad(FALSE, 1);
        pixel("independent same name", 16, 16, isolated, 0);
    }

    CHECK(DrvShareLists(a, b));
    SELECT(b);
    expect_binding(0);
    CHECK(is_texture(id) && !enabled(GL_TEXTURE_2D));
    enable(GL_TEXTURE_2D);
    if (pixels) {
        quad(FALSE, 1);
        pixel("destination default texture is independent", 16, 16, white, 0);
    }
    call_list(71);
    expect_binding(id);
    if (pixels) {
        quad(FALSE, 1);
        pixel("shared initial", 16, 16, atlas[0], 0);
    }

    SELECT(a);
    store(GL_UNPACK_ALIGNMENT, 8);
    upload(1, 2, padded);
    SELECT(b);
    if (pixels) {
        quad(FALSE, 1);
        pixel("cross-device replacement with padded rows", 16, 16, replacement, 0);
        pixel("cross-device replacement upper row", 16, 48, isolated, 0);
    }

    SELECT(a);
    remove_names(1, &id);
    CHECK(!is_texture(id));
    expect_binding(0);
    bind(GL_TEXTURE_2D, id);
    filters(GL_NEAREST);
    upload(1, 1, atlas[1]);
    SELECT(b);
    CHECK(DrvDeleteContext(a));
    expect_binding(id);
    if (pixels) {
        quad(FALSE, 1);
        pixel("retained deleted object", 16, 16, replacement, 0);
    }
    bind(GL_TEXTURE_2D, id);
    if (pixels) {
        quad(FALSE, 1);
        pixel("reused name after source destruction", 16, 16, atlas[1], 0);
    }
    remove_names(1, &id);
    expect_binding(0);
    CHECK(!is_texture(id));
    CHECK(DrvReleaseContext(b) && DrvDeleteContext(b) && DrvDeleteContext(c));
    ReleaseDC(window, dc);
    DestroyWindow(window);
    FreeLibrary(dll);
    printf("PASS format=%d %s\n", format, argv[2]);
    return 0;
}
