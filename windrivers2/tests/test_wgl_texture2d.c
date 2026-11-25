#include <math.h>
/* Direct loaded-ICD control, with a public WGL reference for the lifetime case. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <limits.h>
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

struct contexts {
    HDC dc;
    Handle icd[2];
    HGLRC wgl[2];
    const osvgpu_gl_dispatch *(APIENTRY *set)(HDC, Handle, osvgpu_gl_set_dispatch);
    BOOL (APIENTRY *destroy)(Handle);
    BOOL (WINAPI *make_current)(HDC, HGLRC);
    BOOL (WINAPI *delete_wgl)(HGLRC);
};

static void select_context(const struct contexts *ctx, unsigned index)
{
    if (ctx->set) {
        table = ctx->set(ctx->dc, ctx->icd[index], NULL);
        CHECK(table && table->count == 336);
    } else {
        CHECK(ctx->make_current(ctx->dc, ctx->wgl[index]));
    }
}

static void destroy_context(const struct contexts *ctx, unsigned index)
{
    CHECK(ctx->destroy ? ctx->destroy(ctx->icd[index]) : ctx->delete_wgl(ctx->wgl[index]));
}

GL(error, GLenum, (void), (), GET_ERROR)
GL(level_i, void, (GLenum t, GLint l, GLenum p, GLint *v), (t,l,p,v), GET_TEX_LEVEL_PARAMETER_IV)
GL(level_f, void, (GLenum t, GLint l, GLenum p, GLfloat *v), (t,l,p,v), GET_TEX_LEVEL_PARAMETER_FV)
GL(new_list, void, (GLuint id, GLenum mode), (id,mode), NEW_LIST)
GL(end_list, void, (void), (), END_LIST)
GL(push_attrib, void, (GLbitfield bits), (bits), PUSH_ATTRIB)
GL(pop_attrib, void, (void), (), POP_ATTRIB)
GL(call_list, void, (GLuint id), (id), CALL_LIST)
GL(is_list, GLboolean, (GLuint id), (id), IS_LIST)
GL(delete_lists, void, (GLuint id, GLsizei count), (id,count), DELETE_LISTS)
GL(gen, void, (GLsizei n, GLuint *ids), (n, ids), GEN_TEXTURES)
GL(remove_names, void, (GLsizei n, const GLuint *ids), (n, ids), DELETE_TEXTURES)
GL(bind, void, (GLenum target, GLuint id), (target, id), BIND_TEXTURE)
GL(is_texture, GLboolean, (GLuint id), (id), IS_TEXTURE)
GL(prioritize, void, (GLsizei n, const GLuint *ids, const GLclampf *p), (n, ids, p), PRIORITIZE_TEXTURES)
GL(resident, GLboolean, (GLsizei n, const GLuint *ids, GLboolean *r), (n, ids, r), ARE_TEXTURES_RESIDENT)
GL(get_parameter, void, (GLenum t, GLenum p, GLfloat *v), (t, p, v), GET_TEX_PARAMETER_FV)
GL(enabled, GLboolean, (GLenum cap), (cap), IS_ENABLED)
GL(enable, void, (GLenum cap), (cap), ENABLE)
GL(disable, void, (GLenum cap), (cap), DISABLE)
GL(get_int, void, (GLenum name, GLint *out), (name, out), GET_INTEGERV)
GL(get_string, const GLubyte *, (GLenum name), (name), GET_STRING)
GL(get_float, void, (GLenum name, GLfloat *out), (name, out), GET_FLOATV)
GL(param, void, (GLenum target, GLenum name, GLint val), (target, name, val), TEX_PARAMETER_I)
GL(param_f, void, (GLenum target, GLenum name, GLfloat val), (target, name, val), TEX_PARAMETER_F)
GL(env_f, void, (GLenum target, GLenum name, GLfloat val), (target, name, val), TEX_ENV_F)
GL(env_i, void, (GLenum target, GLenum name, GLint val), (target, name, val), TEX_ENV_I)
GL(envfv, void, (GLenum target, GLenum name, const GLfloat *v), (target, name, v), TEX_ENV_FV)
GL(image1d, void, (GLenum t, GLint l, GLint f, GLsizei w, GLint b, GLenum pf,
                   GLenum type, const void *p), (t,l,f,w,b,pf,type,p), TEX_IMAGE1D)
GL(image, void, (GLenum t, GLint l, GLint f, GLsizei w, GLsizei h, GLint b, GLenum pf,
                 GLenum type, const void *p), (t,l,f,w,h,b,pf,type,p), TEX_IMAGE2D)
GL(sub_image, void, (GLenum t, GLint l, GLint x, GLint y, GLsizei w, GLsizei h,
                     GLenum f, GLenum type, const void *p),
   (t,l,x,y,w,h,f,type,p), TEX_SUB_IMAGE2D)
GL(store, void, (GLenum name, GLint val), (name,val), PIXEL_STORE_I)
GL(push_client_attrib, void, (GLbitfield bits), (bits), PUSH_CLIENT_ATTRIB)
GL(pop_client_attrib, void, (void), (), POP_CLIENT_ATTRIB)
GL(store_f, void, (GLenum name, GLfloat val), (name,val), PIXEL_STORE_F)
GL(viewport, void, (GLint x, GLint y, GLsizei w, GLsizei h), (x,y,w,h), VIEWPORT)
GL(clear_color, void, (GLfloat r, GLfloat g, GLfloat b, GLfloat a), (r,g,b,a), CLEAR_COLOR)
GL(clear, void, (GLbitfield bits), (bits), CLEAR)
GL(color, void, (GLfloat r, GLfloat g, GLfloat b, GLfloat a), (r,g,b,a), COLOR4F)
GL(begin, void, (GLenum mode), (mode), BEGIN)
GL(end, void, (void), (), END)
GL(coord, void, (GLfloat s, GLfloat t), (s,t), TEX_COORD2F)
GL(coord4, void, (GLfloat s, GLfloat t, GLfloat r, GLfloat q), (s,t,r,q), TEX_COORD4F)
GL(matrix_mode, void, (GLenum mode), (mode), MATRIX_MODE)
GL(load_matrix, void, (const GLfloat *matrix), (matrix), LOAD_MATRIXF)
GL(load_identity, void, (void), (), LOAD_IDENTITY)
GL(vertex, void, (GLfloat x, GLfloat y), (x,y), VERTEX2F)
GL(read_pixel, void, (GLint x, GLint y, GLsizei w, GLsizei h, GLenum f, GLenum t, void *p),
   (x,y,w,h,f,t,p), READ_PIXELS)
GL(rect_d, void, (GLdouble x, GLdouble y, GLdouble xx, GLdouble yy), (x,y,xx,yy), RECTD)
GL(rect_dv, void, (const GLdouble *a, const GLdouble *b), (a,b), RECTDV)
GL(rect_fv, void, (const GLfloat *a, const GLfloat *b), (a,b), RECTFV)
GL(rect_iv, void, (const GLint *a, const GLint *b), (a,b), RECTIV)
GL(rect_s, void, (GLshort x, GLshort y, GLshort xx, GLshort yy), (x,y,xx,yy), RECTS)
GL(rect_sv, void, (const GLshort *a, const GLshort *b), (a,b), RECTSV)

static void texture_level_queries(void)
{
    const GLenum names[] = {GL_TEXTURE_WIDTH, GL_TEXTURE_HEIGHT, GL_TEXTURE_INTERNAL_FORMAT,
        GL_TEXTURE_BORDER, GL_TEXTURE_RED_SIZE, GL_TEXTURE_GREEN_SIZE,
        GL_TEXTURE_BLUE_SIZE, GL_TEXTURE_ALPHA_SIZE, GL_TEXTURE_LUMINANCE_SIZE, GL_TEXTURE_INTENSITY_SIZE};
    const GLint undefined[] = {0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    const GLint rgb8[] = {4, 2, GL_RGB8, 0, 8, 8, 8, 0, 0, 0};
    const GLint rgba8[] = {2, 4, GL_RGBA8, 0, 8, 8, 8, 8, 0, 0};
    const GLint rgb[] = {8, 4, GL_RGB, 0, 8, 8, 8, 0, 0, 0};
    const GLint rgba[] = {4, 8, GL_RGBA, 0, 8, 8, 8, 8, 0, 0};
    const GLint failed_proxy[sizeof(names)/sizeof(names[0])] = {0};
    for (unsigned pass = 0; pass < 7; ++pass) {
        GLenum target = pass >= 3 ? GL_PROXY_TEXTURE_2D : GL_TEXTURE_2D;
        GLint level = pass == 1 ? 1 : 0;
        const GLint *expected = pass == 0 ? undefined : pass == 1 ? rgb8 :
            pass == 2 ? rgba8 : pass == 3 ? rgb : pass == 4 ? rgba :
            pass == 5 ? rgba8 : failed_proxy;
        if (pass == 1)
            image(target, level, GL_RGB8, 4, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
        if (pass == 2)
            image(target, level, GL_RGBA8, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        if (pass == 3)
            image(target, level, GL_RGB, 8, 4, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
        if (pass == 4)
            image(target, level, GL_RGBA, 4, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        if (pass == 5)
            image(target, level, GL_RGBA8, 2, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        if (pass == 6)
            image(target, level, GL_RGBA8, 2048, 2048, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        for (unsigned i = 0; i < sizeof(names)/sizeof(names[0]); ++i) {
            GLint iv = -77; GLfloat fv = -77;
            level_i(target, level, names[i], &iv);
            level_f(target, level, names[i], &fv);
            if (iv != expected[i] || fv != (GLfloat)expected[i])
                fprintf(stderr, "pass %u pname 0x%x: %d %g expected %d\n",
                        pass, names[i], iv, fv, expected[i]);
            CHECK(iv == expected[i] && fv == (GLfloat)expected[i]);
            CHECK(error() == GL_NO_ERROR);
        }
    }
    GLint iv = -77; GLfloat fv = -77;
    level_i(GL_TEXTURE_2D, -1, GL_TEXTURE_WIDTH, &iv);
    CHECK(error() == GL_INVALID_VALUE && iv == -77);
    level_f(GL_TEXTURE_2D, 11, GL_TEXTURE_WIDTH, &fv);
    CHECK(error() == GL_INVALID_VALUE && fv == -77);
    image1d(GL_TEXTURE_1D, 0, GL_RGBA8, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    CHECK(error() == GL_NO_ERROR);
    level_i(GL_TEXTURE_1D, 0, GL_TEXTURE_WIDTH, &iv);
    CHECK(error() == GL_NO_ERROR && iv == 4);
    level_i(GL_TEXTURE_1D, 0, GL_TEXTURE_HEIGHT, &iv);
    CHECK(error() == GL_NO_ERROR && iv == 1);
    level_f(GL_TEXTURE_2D, 0, GL_TEXTURE_MIN_FILTER, &fv);
    CHECK(error() == GL_INVALID_ENUM && fv == -77);
    begin(GL_TRIANGLES);
    level_i(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &iv);
    CHECK(error() == GL_INVALID_OPERATION && iv == -77);
    end();
    CHECK(error() == GL_NO_ERROR);
}

static void texture_priority_residency(void)
{
    GLuint names[2] = {0, 0}, generated_only = 0, deleted = 0;
    GLboolean output[2] = {0x51, 0x62};
    const GLboolean sentinel[2] = {0x51, 0x62};
    const GLclampf priorities[2] = {0.25f, 0.75f};
    gen(2, names);
    bind(GL_TEXTURE_2D, names[0]);
    bind(GL_TEXTURE_2D, names[1]);
    gen(1, &generated_only);
    gen(1, &deleted);
    bind(GL_TEXTURE_2D, deleted);
    remove_names(1, &deleted);
    bind(GL_TEXTURE_2D, 0);

    CHECK(resident(2, names, output) == GL_TRUE);
    CHECK(output[0] == sentinel[0] && output[1] == sentinel[1]);
    CHECK(error() == GL_NO_ERROR);
    GLboolean one = 0x73;
    CHECK(resident(1, names, &one) == GL_TRUE && one == 0x73);
    CHECK(resident(0, NULL, NULL) == GL_TRUE && error() == GL_NO_ERROR);

    GLuint invalid_arrays[][2] = {{names[0], 0}, {names[0], generated_only}, {names[0], deleted}, {names[0], 0xfedcba98u}};
    for (unsigned i = 0; i < sizeof(invalid_arrays) / sizeof(invalid_arrays[0]); ++i) {
        output[0] = sentinel[0]; output[1] = sentinel[1];
        CHECK(resident(2, invalid_arrays[i], output) == GL_FALSE);
        CHECK(error() == GL_INVALID_VALUE);
        CHECK(output[0] == sentinel[0] && output[1] == sentinel[1]);
    }
    output[0] = sentinel[0]; output[1] = sentinel[1];
    CHECK(resident(2, names, NULL) == GL_FALSE && error() == GL_INVALID_VALUE);

    /* A valid name without any image levels is still resident. */
    output[0] = sentinel[0];
    CHECK(resident(1, &names[0], output) == GL_TRUE && output[0] == sentinel[0]);
    GLfloat value = -1.0f;
    bind(GL_TEXTURE_2D, names[0]);
    get_parameter(GL_TEXTURE_2D, GL_TEXTURE_RESIDENT, &value);
    CHECK(value == GL_TRUE && error() == GL_NO_ERROR);
    bind(GL_TEXTURE_2D, 0);
    get_parameter(GL_TEXTURE_2D, GL_TEXTURE_RESIDENT, &value);
    CHECK(value == GL_TRUE && error() == GL_NO_ERROR);

    prioritize(2, names, priorities);
    CHECK(error() == GL_NO_ERROR);
    const GLuint ignored_names[3] = {0, generated_only, 0xfedcba98u};
    const GLclampf ignored_priorities[3] = {0.1f, 0.2f, 0.3f};
    prioritize(3, ignored_names, ignored_priorities);
    CHECK(error() == GL_NO_ERROR);
    bind(GL_TEXTURE_2D, names[0]);
    param(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, 0);
    value = -1.0f;
    get_parameter(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
    CHECK(value == 0.0f && error() == GL_NO_ERROR);
    param_f(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, 0.5f);
    value = -1.0f;
    get_parameter(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
    CHECK(value == 0.5f && error() == GL_NO_ERROR);
    prioritize(2, names, priorities);
    CHECK(error() == GL_NO_ERROR);
    for (unsigned i = 0; i < 2; ++i) {
        bind(GL_TEXTURE_2D, names[i]);
        value = -1.0f;
        get_parameter(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
        CHECK(value == priorities[i] && error() == GL_NO_ERROR);
    }

    /* List compilation must copy both input arrays before they are mutated. */
    GLuint list_names[2] = {names[0], names[1]};
    GLclampf list_priorities[2] = {0.125f, 0.875f};
    new_list(91, GL_COMPILE);
    prioritize(2, list_names, list_priorities);
    end_list();
    list_names[0] = 0; list_names[1] = generated_only;
    list_priorities[0] = 1.0f; list_priorities[1] = 0.0f;
    call_list(91);
    for (unsigned i = 0; i < 2; ++i) {
        bind(GL_TEXTURE_2D, names[i]);
        value = -1.0f;
        get_parameter(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
        CHECK(value == (i ? 0.875f : 0.125f));
    }
    delete_lists(91, 1);

    /* Residency queries execute immediately and are not compiled. */
    output[0] = sentinel[0];
    new_list(92, GL_COMPILE);
    CHECK(resident(1, names, output) == GL_TRUE);
    CHECK(output[0] == sentinel[0] && error() == GL_NO_ERROR);
    end_list();
    call_list(92);
    CHECK(error() == GL_NO_ERROR);
    delete_lists(92, 1);

    list_priorities[0] = 0.33f;
    list_priorities[1] = 0.66f;
    new_list(93, GL_COMPILE_AND_EXECUTE);
    prioritize(2, names, list_priorities);
    end_list();
    list_names[0] = generated_only; list_names[1] = 0;
    list_priorities[0] = 1.0f; list_priorities[1] = 1.0f;
    for (unsigned i = 0; i < 2; ++i) {
        bind(GL_TEXTURE_2D, names[i]);
        value = -1.0f;
        get_parameter(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
        CHECK(value == (i ? 0.66f : 0.33f));
    }
    prioritize(2, names, (const GLclampf[]){0.01f, 0.02f});
    call_list(93);
    for (unsigned i = 0; i < 2; ++i) {
        bind(GL_TEXTURE_2D, names[i]);
        value = -1.0f;
        get_parameter(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &value);
        CHECK(value == (i ? 0.66f : 0.33f));
    }
    delete_lists(93, 1);
    remove_names(2, names);
    remove_names(1, &generated_only);
    puts("PASS virtual texture residency, validation, sentinels, priorities, copied list inputs and compile modes");
}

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
    if ((GLuint)id != wanted)
        fprintf(stderr, "binding=%lu expected=%u\n", (unsigned long)(GLuint)id, wanted);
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

/* A screen-aligned quad with a controlled texture-coordinate gradient. */
static void textured_quad_size(GLsizei size, GLfloat lo, GLfloat hi, GLfloat modulation)
{
    viewport(0, 0, size, size);
    clear_color(0, 0, 0, 0);
    clear(GL_COLOR_BUFFER_BIT);
    color(modulation, 1, modulation, 1);
    begin(GL_QUADS);
    corner(-1, -1, lo, lo);
    corner(1, -1, hi, lo);
    corner(1, 1, hi, hi);
    corner(-1, 1, lo, hi);
    end();
    expect_error(GL_NO_ERROR);
}

static void textured_quad(GLfloat lo, GLfloat hi, GLfloat modulation)
{
    textured_quad_size(64, lo, hi, modulation);
}

static void quad(BOOL center, GLfloat modulation)
{
    textured_quad(center ? 0.5f : 0.0f, center ? 0.5f : 1.0f, modulation);
}

static const GLubyte atlas[4][4] = {
    {64, 0, 0, 96}, {0, 0, 128, 192}, {0, 255, 0, 64}, {192, 192, 32, 255}
};
static const GLubyte atlas_encoded[4][4] = {
    {137, 0, 0, 96}, {0, 0, 188, 192}, {0, 255, 0, 64}, {225, 225, 99, 255}
};

static void exact_texcoord_slots(void)
{
    const GLdouble d[4] = {2, 4, 6, 8};
    const GLfloat f[4] = {2, 4, 6, 8};
    const GLint i[4] = {2, 4, 6, 8};
    const GLshort h[4] = {2, 4, 6, 8};
    GLfloat actual[4];
    ((void (APIENTRY *)(GLdouble))(void *)table->slots[94])(d[0]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLdouble *))(void *)table->slots[95])(d);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLfloat))(void *)table->slots[96])(f[0]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLfloat *))(void *)table->slots[97])(f);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLint))(void *)table->slots[98])(i[0]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLint *))(void *)table->slots[99])(i);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLshort))(void *)table->slots[100])(h[0]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLshort *))(void *)table->slots[101])(h);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 0 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLdouble, GLdouble))(void *)table->slots[102])(d[0], d[1]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLdouble *))(void *)table->slots[103])(d);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLfloat, GLfloat))(void *)table->slots[104])(f[0], f[1]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLfloat *))(void *)table->slots[105])(f);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLint, GLint))(void *)table->slots[106])(i[0], i[1]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLint *))(void *)table->slots[107])(i);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLshort, GLshort))(void *)table->slots[108])(h[0], h[1]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(const GLshort *))(void *)table->slots[109])(h);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 0 && actual[3] == 1);
    ((void (APIENTRY *)(GLdouble, GLdouble, GLdouble))(void *)table->slots[110])(d[0], d[1], d[2]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(const GLdouble *))(void *)table->slots[111])(d);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(GLfloat, GLfloat, GLfloat))(void *)table->slots[112])(f[0], f[1], f[2]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(const GLfloat *))(void *)table->slots[113])(f);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(GLint, GLint, GLint))(void *)table->slots[114])(i[0], i[1], i[2]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(const GLint *))(void *)table->slots[115])(i);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(GLshort, GLshort, GLshort))(void *)table->slots[116])(h[0], h[1], h[2]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(const GLshort *))(void *)table->slots[117])(h);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 1);
    ((void (APIENTRY *)(GLdouble, GLdouble, GLdouble, GLdouble))(void *)table->slots[118])(d[0], d[1], d[2], d[3]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(const GLdouble *))(void *)table->slots[119])(d);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(GLfloat, GLfloat, GLfloat, GLfloat))(void *)table->slots[120])(f[0], f[1], f[2], f[3]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(const GLfloat *))(void *)table->slots[121])(f);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(GLint, GLint, GLint, GLint))(void *)table->slots[122])(i[0], i[1], i[2], i[3]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(const GLint *))(void *)table->slots[123])(i);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(GLshort, GLshort, GLshort, GLshort))(void *)table->slots[124])(h[0], h[1], h[2], h[3]);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    ((void (APIENTRY *)(const GLshort *))(void *)table->slots[125])(h);
    get_float(GL_CURRENT_TEXTURE_COORDS, actual);
    CHECK(actual[0] == 2 && actual[1] == 4 && actual[2] == 6 && actual[3] == 8);
    expect_error(GL_NO_ERROR);
}

static void projective_cases(BOOL pixels)
{
    for (unsigned slot = OSVGPU_GL_TEX_COORD1D; slot <= OSVGPU_GL_TEX_COORD4SV; ++slot)
        CHECK(table->slots[slot] != NULL);
    CHECK(OSVGPU_GL_VERTEX2D == 126 && OSVGPU_GL_VERTEX2DV == 127);
    expect_error(GL_NO_ERROR);
    if (!pixels)
        return;
    clear_color(0, 0, 0, 0);
    color(1, 1, 1, 1);
    viewport(0, 0, 64, 64);
    matrix_mode(GL_TEXTURE);
    load_identity();
    /* Interpolate homogeneous S and Q, then divide in the fragment shader. */
    clear(GL_COLOR_BUFFER_BIT);
    begin(GL_QUADS);
    coord4(0, .25f, 0, 1); vertex(-1, -1);
    coord4(2, .75f, 0, 3); vertex(1, -1);
    coord4(2, 2.25f, 0, 3); vertex(1, 1);
    coord4(0, .75f, 0, 1); vertex(-1, 1);
    end();
    pixel("projective interpolate then divide left", 24, 16, atlas[0], 1);
    pixel("projective interpolate then divide right", 40, 16, atlas[1], 1);
    /* A texture matrix that changes Q must affect sampling. */
    const GLfloat q_matrix[16] = {1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,2};
    load_matrix(q_matrix);
    quad(FALSE, 1);
    pixel("texture matrix Q", 48, 16, atlas[0], 1);
    load_identity();
    /* Compiled coordinates must retain Q and replay under the caller's matrix. */
    new_list(91, GL_COMPILE);
    begin(GL_QUADS);
    coord4(0, 0, 0, 1); vertex(-1, -1);
    coord4(2, 0, 0, 3); vertex(1, -1);
    coord4(2, 2, 0, 3); vertex(1, 1);
    coord4(0, 1, 0, 1); vertex(-1, 1);
    end();
    end_list();
    clear(GL_COLOR_BUFFER_BIT);
    call_list(91);
    pixel("compiled projective Q", 40, 16, atlas[1], 1);
    delete_lists(91, 1);
    matrix_mode(GL_MODELVIEW);
    expect_error(GL_NO_ERROR);
}

static const GLubyte white[4] = {255, 255, 255, 255};
static const GLubyte black[4] = {0, 0, 0, 0};

static void rectangle_state(void)
{
    const unsigned slots[] = {OSVGPU_GL_RECTD, OSVGPU_GL_RECTDV, OSVGPU_GL_RECTFV,
                              OSVGPU_GL_RECTIV, OSVGPU_GL_RECTS, OSVGPU_GL_RECTSV};
    for (unsigned i = 0; i < sizeof(slots)/sizeof(slots[0]); ++i)
        CHECK(table->slots[slots[i]] && table->slots[slots[i]] != table->slots[OSVGPU_GL_RECTD - 1]);
    const GLdouble d[2] = {0, 0};
    const GLfloat f[2] = {0, 0};
    const GLint iv[2] = {0, 0};
    const GLshort s[2] = {0, 0};
    new_list(93, GL_COMPILE);
    rect_d(0, 0, 1, 1);
    rect_dv(d, d);
    rect_fv(f, f);
    rect_iv(iv, iv);
    rect_s(0, 0, 1, 1);
    rect_sv(s, s);
    end_list();
    expect_error(GL_NO_ERROR);
    begin(GL_POINTS);
    rect_d(0, 0, 1, 1);
    expect_error(GL_INVALID_OPERATION);
    rect_dv(d, d);
    expect_error(GL_INVALID_OPERATION);
    rect_fv(f, f);
    expect_error(GL_INVALID_OPERATION);
    rect_iv(iv, iv);
    expect_error(GL_INVALID_OPERATION);
    rect_s(0, 0, 1, 1);
    expect_error(GL_INVALID_OPERATION);
    rect_sv(s, s);
    expect_error(GL_INVALID_OPERATION);
    end();
    expect_error(GL_NO_ERROR);
}

static void rectangles(void)
{
    const GLdouble d0[2] = {-0.75, -0.75}, d1[2] = {-0.25, -0.25};
    const GLfloat f0[2] = {0.25f, -0.75f}, f1[2] = {0.75f, -0.25f};
    const GLint i0[2] = {1, 1}, i1[2] = {0, 0};
    const GLshort s0[2] = {-1, 1}, s1[2] = {0, 0};
    viewport(0, 0, 64, 64);
    clear_color(0, 0, 0, 0);
    clear(GL_COLOR_BUFFER_BIT);
    color(1, 1, 1, 1);
    rect_dv(d0, d1);
    rect_fv(f0, f1);
    rect_iv(i0, i1);
    rect_sv(s0, s1);
    expect_error(GL_NO_ERROR);
    pixel("rectdv", 12, 12, white, 0);
    pixel("rectfv", 44, 12, white, 0);
    pixel("rectiv reverse", 48, 48, white, 0);
    pixel("rectsv reverse", 16, 48, white, 0);
    pixel("rect gap", 32, 32, black, 0);

    clear(GL_COLOR_BUFFER_BIT);
    new_list(91, GL_COMPILE);
    rect_dv(d0, d1);
    end_list();
    expect_error(GL_NO_ERROR);
    /* The command must own its coordinates after the caller changes them. */
    GLdouble mutable_a[2] = {-0.75, -0.75}, mutable_b[2] = {-0.25, -0.25};
    new_list(92, GL_COMPILE);
    rect_dv(mutable_a, mutable_b);
    end_list();
    mutable_a[0] = mutable_a[1] = 0.5;
    mutable_b[0] = mutable_b[1] = 1.0;
    call_list(92);
    expect_error(GL_NO_ERROR);
    pixel("list copied", 12, 12, white, 0);
    pixel("list not aliased", 56, 56, black, 0);

    begin(GL_POINTS);
    rect_d(-0.5, -0.5, 0.5, 0.5);
    expect_error(GL_INVALID_OPERATION);
    rect_s(-1, -1, 1, 1);
    expect_error(GL_INVALID_OPERATION);
    rect_fv(f0, f1);
    expect_error(GL_INVALID_OPERATION);
    rect_iv(i0, i1);
    expect_error(GL_INVALID_OPERATION);
    rect_sv(s0, s1);
    expect_error(GL_INVALID_OPERATION);
    end();
    expect_error(GL_NO_ERROR);
}
static const GLubyte replacement[4] = {19, 53, 211, 113};
static const GLubyte isolated[4] = {178, 42, 39, 81};
static const GLubyte padded[16] = {19, 53, 211, 113, 253, 253, 253, 253, 178, 42, 39, 81};

static void shared_sub_image(const struct contexts *ctx, BOOL pixels, GLuint previous)
{
    static const GLubyte rgb_rows[2][8] = {
        {255, 0, 0, 99, 99, 99, 99, 99}, {0, 255, 0, 78, 78, 78, 78, 78}
    };
    static const GLubyte rgba_rows[2][8] = {
        {0, 0, 255, 17, 99, 99, 99, 99}, {255, 255, 255, 51, 78, 78, 78, 78}
    };
    static const GLubyte red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    static const GLubyte black[4] = {0, 0, 0, 0}, opaque_black[4] = {0, 0, 0, 255};
    GLuint name;
    select_context(ctx, 0);
    gen(1, &name);
    bind(GL_TEXTURE_2D, name);
    for (GLint level = 0; level < 4; ++level)
        image(GL_TEXTURE_2D, level, GL_RGBA8, 8 >> level, 8 >> level, 0,
              GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    filters(GL_NEAREST);
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    store(GL_UNPACK_ALIGNMENT, 8);
    expect_error(GL_NO_ERROR);

    select_context(ctx, 1);
    bind(GL_TEXTURE_2D, name);
    if (pixels) {
        textured_quad_size(4, 0, 1, 1);
        pixel("shared cached mip before update", 1, 1, black, 0);
    }
    select_context(ctx, 0);
    sub_image(GL_TEXTURE_2D, 1, 1, 1, 1, 2, GL_RGB, GL_UNSIGNED_BYTE, rgb_rows);
    expect_error(GL_NO_ERROR);
    if (pixels) {
        select_context(ctx, 1);
        textured_quad_size(4, 0, 1, 1);
        pixel("shared RGB update", 1, 1, red, 0);
        pixel("shared RGB update padded second row", 1, 2, green, 0);
        pixel("shared neighbor before RGBA update", 2, 1, black, 0);
        select_context(ctx, 0);
    }
    sub_image(GL_TEXTURE_2D, 1, 2, 1, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_NO_ERROR);
    sub_image(GL_TEXTURE_2D, 1, 4, 4, 0, 0, GL_RGB, GL_UNSIGNED_BYTE, NULL);
    expect_error(GL_NO_ERROR);
    sub_image(GL_TEXTURE_2D, 1, 3, 1, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_INVALID_VALUE);
    sub_image(GL_TEXTURE_2D, 1, 1, INT_MAX, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_INVALID_VALUE);
    sub_image(GL_TEXTURE_2D, 1, 1, 1, INT_MAX, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_INVALID_VALUE);
    sub_image(GL_TEXTURE_2D, 1, -1, 1, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_INVALID_VALUE);
    sub_image(GL_TEXTURE_2D, 4, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_INVALID_OPERATION);

    select_context(ctx, 1);
    if (pixels) {
        textured_quad_size(4, 0, 1, 1);
        for (int y = 0; y < 4; ++y) {
            for (int x = 0; x < 4; ++x) {
                const GLubyte *expected = black;
                if (x == 1 && (y == 1 || y == 2))
                    expected = y == 1 ? red : green;
                if (x == 2 && (y == 1 || y == 2))
                    expected = rgba_rows[y - 1];
                pixel("shared updated mip and neighbors", x, y, expected, 0);
            }
        }
        quad(FALSE, 1);
        pixel("base level preserved", 16, 16, black, 0);
    }

    select_context(ctx, 0);
    image(GL_TEXTURE_2D, 0, GL_RGB8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    filters(GL_NEAREST);
    sub_image(GL_TEXTURE_2D, 0, 1, 1, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, rgba_rows);
    expect_error(GL_NO_ERROR);
    select_context(ctx, 1);
    if (pixels) {
        textured_quad_size(4, 0, 1, 1);
        const GLubyte blue[4] = {0, 0, 255, 255};
        pixel("RGBA input to RGB image", 1, 1, blue, 0);
        pixel("RGBA input to RGB image padded second row", 1, 2, white, 0);
        pixel("RGB neighbor preserves opaque alpha", 2, 2, opaque_black, 0);
    }
    bind(GL_TEXTURE_2D, previous);
    select_context(ctx, 0);
    remove_names(1, &name);
    bind(GL_TEXTURE_2D, previous);
    store(GL_UNPACK_ALIGNMENT, 4);
    expect_error(GL_NO_ERROR);
    puts("PASS partial texture update validation and shared mip");
}

static void mip_sample(BOOL pixels, GLfloat span, const char *label,
                       const GLubyte expected[4], int tolerance)
{
    if (pixels) {
        textured_quad(0, span, 1);
        pixel(label, 16, 16, expected, tolerance);
    }
}

static void mip_chain(BOOL pixels, BOOL srgb)
{
    const GLubyte base[8][4] = {
        {64,0,0,255}, {64,0,0,255}, {64,0,0,255}, {64,0,0,255},
        {64,0,0,255}, {64,0,0,255}, {64,0,0,255}, {64,0,0,255},
    };
    const GLubyte middle[2][4] = {{0,64,0,255}, {0,64,0,255}};
    const GLubyte tail[4] = {0,0,128,255};
    GLuint name;
    gen(1, &name);
    bind(GL_TEXTURE_2D, name);
    enable(GL_TEXTURE_2D);
    image(GL_TEXTURE_2D, 2, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, tail);
    expect_error(GL_NO_ERROR);
    upload(4, 2, base[0]);
    param_f(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    expect_error(GL_NO_ERROR);
    mip_sample(pixels, 32, "missing middle level", white, 0);
    image(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, middle);
    expect_error(GL_NO_ERROR);
    mip_sample(pixels, 32, "wrong middle size", white, 0);
    image(GL_TEXTURE_2D, 1, GL_RGB8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, middle);
    expect_error(GL_NO_ERROR);
    mip_sample(pixels, 32, "wrong middle format", white, 0);
    image(GL_TEXTURE_2D, 1, GL_RGBA, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, middle);
    expect_error(GL_NO_ERROR);
    mip_sample(pixels, 1, "mip base", base[0], 0);
    mip_sample(pixels, 32, "mip middle", middle[0], 0);
    mip_sample(pixels, 64, "mip tail", tail, 0);
    if (srgb) {
        enable(GL_FRAMEBUFFER_SRGB);
        mip_sample(pixels, 32, "mip middle sRGB", (const GLubyte[]){0,137,0,255}, 1);
        disable(GL_FRAMEBUFFER_SRGB);
    }
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_LINEAR);
    mip_sample(pixels, 22.627417f, "fractional mip blend", (const GLubyte[]){32,32,0,255}, 2);
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    mip_sample(pixels, 64, "level zero filter after mip chain", base[0], 0);
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_NEAREST);
    mip_sample(pixels, 64, "restore mip chain without upload", tail, 0);
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    mip_sample(pixels, 22.627417f, "trilinear mip blend", (const GLubyte[]){32,32,0,255}, 2);
    upload(2, 2, atlas[0]);
    mip_sample(pixels, 64, "base redefinition invalidates chain", white, 0);
    const GLubyte rgb[8] = {19, 53, 211, 253, 178, 42, 39, 253};
    filters(GL_NEAREST);
    image(GL_TEXTURE_2D, 0, 3, 1, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, rgb);
    expect_error(GL_NO_ERROR);
    if (pixels) {
        quad(FALSE, 1);
        pixel("padded RGB first row", 16, 16, (const GLubyte[]){19,53,211,255}, 0);
        pixel("padded RGB second row", 16, 48, (const GLubyte[]){178,42,39,255}, 0);
    }
    remove_names(1, &name);
    expect_binding(0);
    disable(GL_TEXTURE_2D);
}

static void sample(BOOL pixels, const char *label, const GLubyte expected[4])
{
    if (pixels) {
        quad(FALSE, 1);
        pixel(label, 16, 16, expected, 0);
    } else {
        puts(label);
    }
}

/* Both contexts enter with an empty namespace. A and B each finish with a
 * different object identity for the same numeric name. */
static void shared_lifetime(const struct contexts *ctx, BOOL pixels)
{
    GLuint name = 0;
    select_context(ctx, 0);
    gen(1, &name);
    CHECK(name && !is_texture(name));
    bind(GL_TEXTURE_2D, name);
    filters(GL_NEAREST);
    upload(1, 1, replacement);
    enable(GL_TEXTURE_2D);
    bind(GL_TEXTURE_2D, 0);
    filters(GL_NEAREST);
    upload(1, 1, isolated);
    bind(GL_TEXTURE_2D, name);

    select_context(ctx, 1);
    expect_binding(0);
    CHECK(is_texture(name));
    bind(GL_TEXTURE_2D, name);
    enable(GL_TEXTURE_2D);
    expect_binding(name);
    sample(pixels, "B before delete", replacement);

    select_context(ctx, 0);
    remove_names(1, &name);
    expect_binding(0);
    CHECK(!is_texture(name));
    sample(pixels, "A default after delete", isolated);

    select_context(ctx, 1);
    expect_binding(name);
    CHECK(!is_texture(name));
    sample(pixels, "B retained after delete", replacement);
    remove_names(1, &name);
    expect_binding(name);
    CHECK(!is_texture(name));

    select_context(ctx, 0);
    bind(GL_TEXTURE_2D, name);
    CHECK(is_texture(name));
    filters(GL_NEAREST);
    upload(1, 1, atlas[1]);
    sample(pixels, "A first reused name", atlas[1]);

    select_context(ctx, 1);
    expect_binding(name);
    CHECK(is_texture(name));
    sample(pixels, "B old object after reuse", replacement);
    remove_names(1, &name);
    expect_binding(name);
    CHECK(!is_texture(name));
    sample(pixels, "B old object after deleting A's replacement", replacement);

    select_context(ctx, 0);
    expect_binding(name);
    CHECK(!is_texture(name));
    sample(pixels, "A retained after B's delete", atlas[1]);

    select_context(ctx, 1);
    bind(GL_TEXTURE_2D, name);
    expect_binding(name);
    CHECK(is_texture(name));
    filters(GL_NEAREST);
    upload(1, 1, atlas[0]);
    sample(pixels, "B explicitly rebound the same name", atlas[0]);

    select_context(ctx, 0);
    sample(pixels, "A still sees its retained object", atlas[1]);
    select_context(ctx, 1);
    destroy_context(ctx, 0);
    expect_binding(name);
    CHECK(is_texture(name));
    sample(pixels, "B after teardown of A's retained binding", atlas[0]);
    remove_names(1, &name);
    expect_binding(0);
    CHECK(!is_texture(name));
    expect_error(GL_NO_ERROR);
}

static void list_pixels(BOOL pixels, const char *label, const GLubyte low[4],
                        const GLubyte high[4], const GLubyte right[4])
{
    if (!pixels)
        return;
    quad(FALSE, 1);
    pixel(label, 16, 16, low, 0);
    pixel(label, 16, 48, high, 0);
    pixel(label, 48, 48, right, 0);
}

static void list_texture_uploads(const struct contexts *ctx, BOOL pixels)
{
    const GLubyte red[4] = {255,0,0,255}, green[4] = {0,255,0,255};
    const GLubyte blue[4] = {0,0,255,255};
    GLuint names[2];
    select_context(ctx, 0);
    gen(2, names);
    for (unsigned i = 0; i < 2; ++i) {
        bind(GL_TEXTURE_2D, names[i]);
        filters(GL_NEAREST);
        upload(1, 1, isolated);
    }
    enable(GL_TEXTURE_2D);

    // Upload two RGB rows from a cropped layout. The subimage uses a
    // different unpack layout, and pixel-store calls take effect immediately.
    GLubyte source[48] = {
        [19] = 255, [24] = 255, [36] = 255, [39] = 255
    };
    GLubyte update[8] = {19,53,211,113, 178,42,39,81};
    for (unsigned i = 0; i < 2; ++i) {
        const GLuint list = 81 + i;
        const GLuint destination = names[i], previous = names[1 - i];
        bind(GL_TEXTURE_2D, previous);
        if (i)
            upload(1, 1, isolated);
        new_list(list, i ? GL_COMPILE_AND_EXECUTE : GL_COMPILE);
        bind(GL_TEXTURE_2D, destination);
        store(GL_UNPACK_ALIGNMENT, 8);
        store(GL_UNPACK_ROW_LENGTH, 3);
        store(GL_UNPACK_SKIP_ROWS, 1);
        store(GL_UNPACK_SKIP_PIXELS, 1);
        image(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGB, GL_UNSIGNED_BYTE, source);
        expect_error(GL_NO_ERROR);
        store(GL_UNPACK_ALIGNMENT, 1);
        store(GL_UNPACK_ROW_LENGTH, 0);
        store(GL_UNPACK_SKIP_ROWS, 0);
        store(GL_UNPACK_SKIP_PIXELS, 0);
        sub_image(GL_TEXTURE_2D, 0, 0, 0, 1, 2, GL_RGBA, GL_UNSIGNED_BYTE, update);
        expect_error(GL_NO_ERROR);
        // Grow the command array after both upload payloads have been stored.
        for (int j = 0; j < 65; ++j)
            coord(0, 0);
        end_list();
        expect_binding(i ? destination : previous);
        list_pixels(pixels, "compile-mode bound texture", i ? replacement : isolated,
                    isolated, i ? green : isolated);
        bind(GL_TEXTURE_2D, destination);
        list_pixels(pixels, "compile-mode destination", i ? replacement : isolated,
                    isolated, i ? green : isolated);
    }

    memset(source, 0, sizeof(source));
    memset(update, 0, sizeof(update));
    // Both shared lists must remain valid when their author is destroyed.
    select_context(ctx, 1);
    destroy_context(ctx, 0);
    enable(GL_TEXTURE_2D);
    store(GL_UNPACK_ALIGNMENT, 4);
    store(GL_UNPACK_ROW_LENGTH, 73);
    store(GL_UNPACK_SKIP_ROWS, 3);
    store(GL_UNPACK_SKIP_PIXELS, 7);
    for (unsigned i = 0; i < 2; ++i) {
        call_list(81 + i);
        expect_binding(names[i]);
        list_pixels(pixels, "shared captured image and subimage", replacement, isolated, green);
        if (pixels)
            pixel("captured image bottom-right", 48, 16, blue, 0);
    }
    GLint value;
    get_int(GL_UNPACK_ALIGNMENT, &value); CHECK(value == 4);
    get_int(GL_UNPACK_ROW_LENGTH, &value); CHECK(value == 73);
    get_int(GL_UNPACK_SKIP_ROWS, &value); CHECK(value == 3);
    get_int(GL_UNPACK_SKIP_PIXELS, &value); CHECK(value == 7);
    store(GL_UNPACK_ROW_LENGTH, 0);
    store(GL_UNPACK_SKIP_ROWS, 0);
    store(GL_UNPACK_SKIP_PIXELS, 0);
    new_list(81, GL_COMPILE);
    end_list();
    delete_lists(82, 1);
    upload(1, 1, red);
    call_list(81);
    call_list(82);
    expect_binding(names[1]);
    list_pixels(pixels, "replaced and deleted upload lists", red, red, red);
    delete_lists(81, 1);
    if (ctx->set && !pixels) {
        // A failed redefinition preserves the previous list and its commands.
        GLint size;
        get_int(GL_MAX_TEXTURE_SIZE, &size);
        CHECK(size >= 1024);
        GLubyte *large = calloc((size_t)size * size, 4);
        CHECK(large);
        new_list(83, GL_COMPILE);
        bind(GL_TEXTURE_2D, names[0]);
        end_list();
        new_list(83, GL_COMPILE);
        bind(GL_TEXTURE_2D, 0);
        const size_t uploads = (32u * 1024 * 1024) / ((size_t)size * size * 4);
        for (size_t i = 1; i < uploads; ++i)
            upload(size, size, large);
        image(GL_TEXTURE_2D, 0, GL_RGBA8, size, size, 0, GL_RGBA, GL_UNSIGNED_BYTE, large);
        expect_error(GL_OUT_OF_MEMORY);
        end_list();
        free(large);
        call_list(83);
        expect_binding(names[0]);
        delete_lists(83, 1);
        puts("PASS bounded upload capture preserves the previous list");
    }
    remove_names(2, names);
    expect_error(GL_NO_ERROR);
    puts("PASS texture upload list capture and shared replay");
}

static void reference_lifetime(HDC dc, BOOL uploads)
{
    HMODULE dll = LoadLibraryW(L"opengl32.dll");
    CHECK(dll);
    LOAD(wglCreateContext, HGLRC, (HDC));
    LOAD(wglMakeCurrent, BOOL, (HDC, HGLRC));
    LOAD(wglShareLists, BOOL, (HGLRC, HGLRC));
    LOAD(wglDeleteContext, BOOL, (HGLRC));
    LOAD(glGetString, const GLubyte *, (GLenum));
    CHECK(wglCreateContext && wglMakeCurrent && wglShareLists && wglDeleteContext && glGetString);
    osvgpu_gl_dispatch dispatch = {0};
#define REF(slot, symbol) do { \
    dispatch.slots[OSVGPU_GL_##slot] = GetProcAddress(dll, #symbol); \
    CHECK(dispatch.slots[OSVGPU_GL_##slot]); \
} while (0)
    REF(GET_ERROR, glGetError);
    REF(GEN_TEXTURES, glGenTextures);
    REF(BIND_TEXTURE, glBindTexture);
    REF(DELETE_TEXTURES, glDeleteTextures);
    REF(IS_TEXTURE, glIsTexture);
    REF(GET_INTEGERV, glGetIntegerv);
    REF(TEX_PARAMETER_I, glTexParameteri);
    REF(TEX_IMAGE2D, glTexImage2D);
    REF(TEX_SUB_IMAGE2D, glTexSubImage2D);
    REF(PIXEL_STORE_I, glPixelStorei);
    REF(NEW_LIST, glNewList);
    REF(END_LIST, glEndList);
    REF(CALL_LIST, glCallList);
    REF(DELETE_LISTS, glDeleteLists);
    REF(ENABLE, glEnable);
    REF(VIEWPORT, glViewport);
    REF(CLEAR_COLOR, glClearColor);
    REF(CLEAR, glClear);
    REF(COLOR4F, glColor4f);
    REF(BEGIN, glBegin);
    REF(END, glEnd);
    REF(TEX_COORD2F, glTexCoord2f);
    REF(VERTEX2F, glVertex2f);
    REF(READ_PIXELS, glReadPixels);
#undef REF
    table = &dispatch;
    const struct contexts ctx = {
        .dc = dc, .wgl = {wglCreateContext(dc), wglCreateContext(dc)},
        .make_current = wglMakeCurrent, .delete_wgl = wglDeleteContext,
    };
    CHECK(ctx.wgl[0] && ctx.wgl[1] && wglShareLists(ctx.wgl[0], ctx.wgl[1]));
    select_context(&ctx, 0);
    printf("public WGL vendor=%s renderer=%s version=%s\n",
           glGetString(GL_VENDOR), glGetString(GL_RENDERER), glGetString(GL_VERSION));
    CHECK(wglMakeCurrent(NULL, NULL));
    (uploads ? list_texture_uploads : shared_lifetime)(&ctx, TRUE);
    CHECK(wglMakeCurrent(NULL, NULL));
    destroy_context(&ctx, 1);
    table = NULL;
    FreeLibrary(dll);
}

static void six_clip_planes(HMODULE dll)
{
    void (APIENTRY *set_plane)(GLenum, const GLdouble *) = (void *)table->slots[150];
    void (APIENTRY *get_plane)(GLenum, GLdouble *) = (void *)table->slots[259];
    void (APIENTRY *matrix_mode)(GLenum) = (void *)table->slots[293];
    void (APIENTRY *push_matrix)(void) = (void *)table->slots[298];
    void (APIENTRY *pop_matrix)(void) = (void *)table->slots[297];
    void (APIENTRY *translate)(GLfloat,GLfloat,GLfloat) = (void *)table->slots[304];
    BOOL (APIENTRY *probe)(const GLfloat *, GLfloat *, UINT, UINT *, GLdouble *) =
        (void *)GetProcAddress(dll, "OsvgpuClipBoundaryProbe");
    CHECK(set_plane && get_plane && matrix_mode && push_matrix && pop_matrix && translate && probe);
    GLint maximum = 0;
    get_int(GL_MAX_CLIP_PLANES, &maximum);
    CHECK(maximum == 6);
    for (unsigned i = 0; i < 6; ++i) {
        const GLdouble equation[4] = {1.0 + i, 0, 0, (GLdouble)i};
        GLdouble returned[4] = {};
        set_plane(GL_CLIP_PLANE0 + i, equation);
        get_plane(GL_CLIP_PLANE0 + i, returned);
        CHECK(returned[0] == equation[0] && returned[3] == equation[3]);
        enable(GL_CLIP_PLANE0 + i);
        CHECK(enabled(GL_CLIP_PLANE0 + i));
    }
    expect_error(GL_NO_ERROR);
    set_plane(GL_CLIP_PLANE0 + 6, (const GLdouble[]){1,0,0,0});
    expect_error(GL_INVALID_ENUM);
    get_plane(GL_CLIP_PLANE0 + 6, (GLdouble[4]){});
    expect_error(GL_INVALID_ENUM);
    enable(GL_CLIP_PLANE0 + 6);
    expect_error(GL_INVALID_ENUM);
    for (unsigned i = 0; i < 6; ++i)
        disable(GL_CLIP_PLANE0 + i);
    set_plane(GL_CLIP_PLANE0, (const GLdouble[]){1,0,0,0});
    set_plane(GL_CLIP_PLANE1, (const GLdouble[]){0,1,0,0});
    enable(GL_CLIP_PLANE0);
    enable(GL_CLIP_PLANE1);
    const GLfloat triangle[9] = {-1,-1,0, 1,-1,2, 0,1,4};
    const GLfloat expected[9] = {0,0,2.5f, .5f,0,3, 0,1,4};
    GLfloat output[27] = {};
    UINT count = 0;
    GLdouble area = 0;
    CHECK(probe(triangle, output, 9, &count, &area));
    printf("clip count=%u area=%g v0=(%g,%g,%g) v1=(%g,%g,%g) v2=(%g,%g,%g)\n", count, area,
           output[0],output[1],output[2],output[3],output[4],output[5],output[6],output[7],output[8]);
    CHECK(count == 3 && area / 2 == .25);
    for (unsigned i = 0; i < 9; ++i)
        CHECK(output[i] == expected[i]);
    BOOL (APIENTRY *segment_probe)(const GLfloat *, GLfloat *, UINT *) =
        (void *)GetProcAddress(dll, "OsvgpuClipSegmentProbe");
    CHECK(segment_probe);
    const GLfloat rejected_segment[6] = {-2,1,0, 1,-1,0};
    count = 77;
    CHECK(segment_probe(rejected_segment, output, &count));
    CHECK(count == 0);
    matrix_mode(GL_MODELVIEW);
    push_matrix();
    translate(2,0,0);
    set_plane(GL_CLIP_PLANE2, (const GLdouble[]){1,0,0,0});
    GLdouble transformed[4] = {};
    get_plane(GL_CLIP_PLANE2, transformed);
    CHECK(transformed[0] == 1 && transformed[3] == -2);
    pop_matrix();
    push_attrib(GL_TRANSFORM_BIT | GL_ENABLE_BIT);
    disable(GL_CLIP_PLANE1);
    set_plane(GL_CLIP_PLANE2, (const GLdouble[]){0,0,1,3});
    enable(GL_CLIP_PLANE2);
    pop_attrib();
    CHECK(enabled(GL_CLIP_PLANE1) && !enabled(GL_CLIP_PLANE2));
    get_plane(GL_CLIP_PLANE2, transformed);
    CHECK(transformed[0] == 1 && transformed[3] == -2);
    /* GL_ENABLE_BIT restores enables, but leaves a later equation intact. */
    push_attrib(GL_ENABLE_BIT);
    disable(GL_CLIP_PLANE0);
    set_plane(GL_CLIP_PLANE2, (const GLdouble[]){0,0,1,7});
    enable(GL_CLIP_PLANE2);
    pop_attrib();
    CHECK(enabled(GL_CLIP_PLANE0) && !enabled(GL_CLIP_PLANE2));
    get_plane(GL_CLIP_PLANE2, transformed);
    CHECK(transformed[2] == 1 && transformed[3] == 7);
    /* GL_TRANSFORM_BIT restores both the equation and plane enable. */
    push_attrib(GL_TRANSFORM_BIT);
    set_plane(GL_CLIP_PLANE2, (const GLdouble[]){0,1,0,11});
    enable(GL_CLIP_PLANE2);
    pop_attrib();
    CHECK(!enabled(GL_CLIP_PLANE2));
    get_plane(GL_CLIP_PLANE2, transformed);
    CHECK(transformed[2] == 1 && transformed[3] == 7);
    GLdouble copied[4] = {0,0,1,5};
    new_list(94, GL_COMPILE);
    set_plane(GL_CLIP_PLANE4, copied);
    enable(GL_CLIP_PLANE4);
    end_list();
    copied[3] = 9;
    call_list(94);
    get_plane(GL_CLIP_PLANE4, transformed);
    CHECK(transformed[2] == 1 && transformed[3] == 5 && enabled(GL_CLIP_PLANE4));
    expect_error(GL_NO_ERROR);
}

static void color_state_integer_queries(void)
{
    void (APIENTRY *get_f)(GLenum, GLfloat *) = (void *)table->slots[262];
    void (APIENTRY *fog_fv)(GLenum, const GLfloat *) = (void *)table->slots[154];
    void (APIENTRY *model_fv)(GLenum, const GLfloat *) = (void *)table->slots[164];
    void (APIENTRY *raster)(GLfloat, GLfloat, GLfloat) = (void *)table->slots[72];
    const GLfloat ambient[4] = {-1.0f,-0.75f,-0.25f,1.0f};
    const GLfloat fog[4] = {0.125f,0.375f,0.625f,0.875f};
    const GLfloat raster_input[4] = {0.1875f,0.4375f,0.6875f,0.9375f};
    const GLfloat expected_float[5][4] = {
        {-1.0f,-0.5f,0.5f,1.0f},
        {0.25f,0.5f,0.75f,1.0f},
        {0.125f,0.375f,0.625f,0.875f},
        {-1.0f,-0.75f,-0.25f,1.0f},
        {0.1875f,0.4375f,0.6875f,0.9375f}
    };
    const GLenum pnames[5] = {GL_CURRENT_COLOR, GL_COLOR_CLEAR_VALUE,
        GL_FOG_COLOR, GL_LIGHT_MODEL_AMBIENT, GL_CURRENT_RASTER_COLOR};
    const GLint expected[5][4] = {
        {INT_MIN,-1073741824,1073741823,INT_MAX},
        {536870911,1073741823,1610612735,INT_MAX},
        {268435455,805306367,1342177279,1879048191},
        {INT_MIN,-1610612736,-536870912,INT_MAX},
        {402653183,939524095,1476395007,2013265919}
    };
    CHECK(get_f && fog_fv && model_fv && raster);
    color(-1.0f,-0.5f,0.5f,1.0f);
    clear_color(0.25f,0.5f,0.75f,1.0f);
    fog_fv(GL_FOG_COLOR, fog);
    model_fv(GL_LIGHT_MODEL_AMBIENT, ambient);
    /* Raster color captures a separate current color at a valid position. */
    color(raster_input[0],raster_input[1],raster_input[2],raster_input[3]);
    raster(0,0,0);
    color(-1.0f,-0.5f,0.5f,1.0f);
    for (unsigned p = 0; p < 5; ++p) {
        GLfloat actual_float[5] = {9,9,9,9,9};
        GLint actual_int[5] = {77,77,77,77,77};
        get_f(pnames[p], actual_float);
        CHECK(error() == GL_NO_ERROR);
        get_int(pnames[p], actual_int);
        CHECK(error() == GL_NO_ERROR);
        for (unsigned i = 0; i < 4; ++i) {
            CHECK(actual_float[i] == expected_float[p][i]);
            CHECK(actual_int[i] == expected[p][i]);
        }
        CHECK(actual_int[4] == 77 && actual_float[4] == 9);
    }
    GLint current[4], clear[4], raster_color[4];
    get_int(GL_CURRENT_COLOR, current);
    get_int(GL_COLOR_CLEAR_VALUE, clear);
    get_int(GL_CURRENT_RASTER_COLOR, raster_color);
    CHECK(current[0] == INT_MIN && clear[0] == 536870911 &&
          raster_color[0] == 402653183);
    expect_error(GL_NO_ERROR);
}


static void lighting_dispatch(void)
{
    /* Windows ICD ordinals, independent of the driver's enum. */
    void (APIENTRY *light_f)(GLenum,GLenum,GLfloat) = (void *)table->slots[159];
    void (APIENTRY *light_fv)(GLenum,GLenum,const GLfloat *) = (void *)table->slots[160];
    void (APIENTRY *light_i)(GLenum,GLenum,GLint) = (void *)table->slots[161];
    void (APIENTRY *light_iv)(GLenum,GLenum,const GLint *) = (void *)table->slots[162];
    void (APIENTRY *model_f)(GLenum,GLfloat) = (void *)table->slots[163];
    void (APIENTRY *model_fv)(GLenum,const GLfloat *) = (void *)table->slots[164];
    void (APIENTRY *model_i)(GLenum,GLint) = (void *)table->slots[165];
    void (APIENTRY *model_iv)(GLenum,const GLint *) = (void *)table->slots[166];
    void (APIENTRY *get_float)(GLenum,GLfloat *) = (void *)table->slots[262];
    void (APIENTRY *get_light)(GLenum,GLenum,GLfloat *) = (void *)table->slots[264];
    void (APIENTRY *get_light_int)(GLenum,GLenum,GLint *) = (void *)table->slots[265];
    GLfloat state[4] = {};
    GLfloat ambient[4] = {0.2f,0.4f,0.6f,0.8f};
    GLint integer_ambient[4] = {INT_MAX,0,INT_MIN,INT_MAX};
    void (APIENTRY *material)(GLenum, GLenum, const GLfloat *) = (void *)table->slots[170];
    void (APIENTRY *raster)(GLfloat, GLfloat, GLfloat) = (void *)table->slots[72];
    const GLfloat black[4] = {0, 0, 0, 1}, white[4] = {1, 1, 1, 1};
    push_attrib(GL_LIGHTING_BIT | GL_ENABLE_BIT);
    model_fv(GL_LIGHT_MODEL_AMBIENT, black);
    light_fv(GL_LIGHT0, GL_DIFFUSE, black);
    material(GL_FRONT_AND_BACK, GL_SPECULAR, white);
    material(GL_FRONT_AND_BACK, GL_SHININESS, (const GLfloat[]){2});
    enable(GL_LIGHTING);
    enable(GL_LIGHT0);
    for (int local = 0; local <= 1; ++local) {
        model_i(GL_LIGHT_MODEL_LOCAL_VIEWER, local);
        raster(0.5f, 0, 0);
        get_float(GL_CURRENT_RASTER_COLOR, state);
        CHECK(error() == GL_NO_ERROR);
        for (int i = 0; i < 3; ++i)
            CHECK(fabs(state[i] - (local ? 0.5f : 1.0f)) < 0.0001);
    }
    pop_attrib();
    CHECK(light_i && light_iv && get_light_int && model_f && model_fv && model_i && model_iv);
    get_light(GL_LIGHT0, GL_SPOT_DIRECTION, state);
    CHECK(state[0] == 0 && state[1] == 0 && state[2] == -1);
    get_light(GL_LIGHT0, GL_SPOT_EXPONENT, state);
    CHECK(state[0] == 0);
    get_light(GL_LIGHT0, GL_SPOT_CUTOFF, state);
    CHECK(state[0] == 180);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){1,2,3});
    get_light(GL_LIGHT0, GL_SPOT_DIRECTION, state);
    CHECK(state[0] == 1 && state[1] == 2 && state[2] == 3);
    light_i(GL_LIGHT0, GL_SPOT_EXPONENT, 128);
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 90);
    get_light(GL_LIGHT0, GL_SPOT_EXPONENT, state);
    CHECK(state[0] == 128);
    get_light(GL_LIGHT0, GL_SPOT_CUTOFF, state);
    CHECK(state[0] == 90);
    GLint spot_int[3] = {};
    get_light_int(GL_LIGHT0, GL_SPOT_CUTOFF, spot_int);
    CHECK(spot_int[0] == 90);
    get_light_int(GL_LIGHT0, GL_SPOT_DIRECTION, spot_int);
    CHECK(spot_int[0] == 1 && spot_int[1] == 2 && spot_int[2] == 3);
    /* Getter and setter widths: adjacent sentinels must survive every pname. */
    GLint guarded[5] = {77,77,77,77,77};
    light_iv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLint[]){-2,3,-4});
    get_light_int(GL_LIGHT0, GL_SPOT_DIRECTION, guarded);
    CHECK(guarded[0] == -2 && guarded[1] == 3 && guarded[2] == -4 && guarded[3] == 77);
    guarded[0] = guarded[1] = 77;
    light_i(GL_LIGHT0, GL_SPOT_EXPONENT, 12);
    get_light_int(GL_LIGHT0, GL_SPOT_EXPONENT, guarded);
    CHECK(guarded[0] == 12 && guarded[1] == 77);
    guarded[0] = guarded[1] = 77;
    get_light_int(GL_LIGHT0, GL_SPOT_CUTOFF, guarded);
    CHECK(guarded[0] == 90 && guarded[1] == 77);
    /* All signed color boundaries use the specification's 2^32-1 scale. */
    const GLenum color_pnames[] = {GL_AMBIENT, GL_DIFFUSE, GL_SPECULAR};
    const GLfloat signed_colors[4] = {-1.0f,-0.5f,0.5f,1.0f};
    for (unsigned c = 0; c < 3; ++c) {
        GLint color_out[5] = {77,77,77,77,77};
        light_fv(GL_LIGHT0, color_pnames[c], signed_colors);
        get_light_int(GL_LIGHT0, color_pnames[c], color_out);
        CHECK(color_out[0] == INT_MIN && color_out[1] == -1073741824 &&
              color_out[2] == 1073741823 && color_out[3] == INT_MAX &&
              color_out[4] == 77);
    }
    const GLfloat quarter_colors[4] = {-0.75f,-0.25f,0.25f,0.75f};
    const GLint quarter_expected[4] = {-1610612736,-536870912,536870911,1610612735};
    for (unsigned c = 0; c < 3; ++c) {
        GLint color_out[5] = {77,77,77,77,77};
        light_fv(GL_LIGHT0, color_pnames[c], quarter_colors);
        get_light_int(GL_LIGHT0, color_pnames[c], color_out);
        for (unsigned i = 0; i < 4; ++i) CHECK(color_out[i] == quarter_expected[i]);
        CHECK(color_out[4] == 77);
    }
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 91);
    guarded[0] = guarded[1] = 77;
    get_light_int(GL_LIGHT0, GL_SPOT_EXPONENT, guarded);
    CHECK(guarded[0] == 12 && guarded[1] == 77);
    expect_error(GL_INVALID_VALUE);
    get_light_int(GL_LIGHT0, GL_DIFFUSE, NULL);
    expect_error(GL_INVALID_VALUE);
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 91);
    expect_error(GL_INVALID_VALUE);
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 0);
    get_light(GL_LIGHT0, GL_SPOT_CUTOFF, state);
    CHECK(state[0] == 0);
    light_f(GL_LIGHT0, GL_SPOT_EXPONENT, 129);
    expect_error(GL_INVALID_VALUE);
    light_i(GL_LIGHT0, GL_SPOT_CUTOFF, 180);
    get_light(GL_LIGHT0, GL_SPOT_CUTOFF, state);
    CHECK(state[0] == 180);
    GLfloat copied_direction[3] = {3,4,5};
    new_list(93, GL_COMPILE);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, copied_direction);
    end_list();
    copied_direction[0] = 9;
    call_list(93);
    get_light(GL_LIGHT0, GL_SPOT_DIRECTION, state);
    CHECK(state[0] == 3 && state[1] == 4 && state[2] == 5);
    spot_int[0] = spot_int[1] = spot_int[2] = 77;
    get_light_int(GL_LIGHT0, GL_SPOT_DIRECTION, spot_int);
    CHECK(spot_int[0] == 3 && spot_int[1] == 4 && spot_int[2] == 5);
    void (APIENTRY *matrix_mode)(GLenum) = (void *)table->slots[293];
    void (APIENTRY *push_matrix)(void) = (void *)table->slots[298];
    void (APIENTRY *pop_matrix)(void) = (void *)table->slots[297];
    void (APIENTRY *rotate)(GLfloat,GLfloat,GLfloat,GLfloat) = (void *)table->slots[300];
    matrix_mode(GL_MODELVIEW);
    push_matrix();
    rotate(90,0,1,0);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){0,0,-1});
    get_light(GL_LIGHT0, GL_SPOT_DIRECTION, state);
    CHECK(state[0] < -0.99f && state[2] > -0.01f && state[2] < 0.01f);
    spot_int[0] = spot_int[1] = spot_int[2] = 77;
    get_light_int(GL_LIGHT0, GL_SPOT_DIRECTION, spot_int);
    CHECK(spot_int[0] == -1 && spot_int[1] == 0 && spot_int[2] == 0);
    pop_matrix();
    /* Numeric spotlight checks use the integrated raster-color state query. */
    push_attrib(GL_LIGHTING_BIT | GL_ENABLE_BIT);
    model_fv(GL_LIGHT_MODEL_AMBIENT, black);
    light_fv(GL_LIGHT0, GL_AMBIENT, black);
    light_fv(GL_LIGHT0, GL_SPECULAR, black);
    light_fv(GL_LIGHT0, GL_DIFFUSE, white);
    light_fv(GL_LIGHT0, GL_POSITION, (const GLfloat[]){0,0,1,1});
    material(GL_FRONT_AND_BACK, GL_AMBIENT, black);
    material(GL_FRONT_AND_BACK, GL_DIFFUSE, white);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){0,0,-1});
    light_f(GL_LIGHT0, GL_SPOT_EXPONENT, 0);
    enable(GL_LIGHTING);
    enable(GL_LIGHT0);
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 0);
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] > 0.99f && state[0] <= 1.0f);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){1,0,-1});
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] < 0.01f);
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 90);
    light_f(GL_LIGHT0, GL_SPOT_EXPONENT, 2);
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] > 0.49f && state[0] < 0.51f);
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 180);
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] > 0.99f && state[0] <= 1.0f);
    /* A directional light still has a spotlight cone. Its cone factor
     * depends on the light vector, not the raster position. */
    material(GL_FRONT_AND_BACK, GL_EMISSION, black);
    light_fv(GL_LIGHT0, GL_POSITION, (const GLfloat[]){0,0,1,0});
    light_f(GL_LIGHT0, GL_SPOT_CUTOFF, 45);
    light_f(GL_LIGHT0, GL_SPOT_EXPONENT, 0);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){0,0,1});
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] < 0.01f && state[1] < 0.01f && state[2] < 0.01f);
    raster(0.25f,0,-0.25f);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] < 0.01f && state[1] < 0.01f && state[2] < 0.01f);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){0,0,-1});
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] > 0.99f && state[1] > 0.99f && state[2] > 0.99f);
    raster(0.25f,0,-0.25f);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] > 0.99f && state[1] > 0.99f && state[2] > 0.99f);
    push_matrix();
    rotate(180,0,1,0);
    light_fv(GL_LIGHT0, GL_SPOT_DIRECTION, (const GLfloat[]){0,0,1});
    pop_matrix();
    get_light(GL_LIGHT0, GL_SPOT_DIRECTION, state);
    CHECK(fabs(state[0]) < 0.01f && fabs(state[2] + 1) < 0.01f);
    raster(0,0,0);
    get_float(GL_CURRENT_RASTER_COLOR, state);
    CHECK(state[0] > 0.99f && state[1] > 0.99f && state[2] > 0.99f);
    pop_attrib();
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 0);
    model_f(GL_LIGHT_MODEL_LOCAL_VIEWER, 1.0f);
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 1);
    model_i(GL_LIGHT_MODEL_LOCAL_VIEWER, 0);
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 0);
    model_iv(GL_LIGHT_MODEL_LOCAL_VIEWER, (const GLint[]){-1});
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 1);
    model_fv(GL_LIGHT_MODEL_LOCAL_VIEWER, (const GLfloat[]){0});
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 0);
    model_fv(GL_LIGHT_MODEL_LOCAL_VIEWER, NULL);
    expect_error(GL_INVALID_VALUE);
    model_f(GL_LIGHT_MODEL_LOCAL_VIEWER, 1);
    push_attrib(GL_LIGHTING_BIT);
    model_f(GL_LIGHT_MODEL_LOCAL_VIEWER, 0);
    pop_attrib();
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 1);
    new_list(92, GL_COMPILE);
    model_i(GL_LIGHT_MODEL_LOCAL_VIEWER, 0);
    end_list();
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 1);
    call_list(92);
    get_float(GL_LIGHT_MODEL_LOCAL_VIEWER, state);
    CHECK(state[0] == 0);
    model_fv(GL_LIGHT_MODEL_AMBIENT, ambient);
    get_float(GL_LIGHT_MODEL_AMBIENT, state);
    CHECK(state[0] == ambient[0] && state[3] == ambient[3]);
    model_iv(GL_LIGHT_MODEL_AMBIENT, integer_ambient);
    get_float(GL_LIGHT_MODEL_AMBIENT, state);
    CHECK(state[0] == 1.0f && state[1] > 0.0f && state[1] < 0.000001f && state[2] == -1.0f);
    model_f(GL_LIGHT_MODEL_TWO_SIDE, 1);
    get_float(GL_LIGHT_MODEL_TWO_SIDE, state);
    CHECK(state[0] == 1);
    model_i(GL_LIGHT_MODEL_TWO_SIDE, 0);
    get_float(GL_LIGHT_MODEL_TWO_SIDE, state);
    CHECK(state[0] == 0);
    model_iv(GL_LIGHT_MODEL_TWO_SIDE, (const GLint[]){-1});
    get_float(GL_LIGHT_MODEL_TWO_SIDE, state);
    CHECK(state[0] == 1);
    model_fv(GL_LIGHT_MODEL_TWO_SIDE, (const GLfloat[]){0});
    get_float(GL_LIGHT_MODEL_TWO_SIDE, state);
    CHECK(state[0] == 0);
    model_i(GL_LIGHT_MODEL_AMBIENT, 1);
    expect_error(GL_INVALID_ENUM);
    model_iv(GL_LIGHT_MODEL_AMBIENT, NULL);
    expect_error(GL_INVALID_VALUE);
    light_f(GL_LIGHT0, GL_CONSTANT_ATTENUATION, 1.5f);
    get_light(GL_LIGHT0, GL_CONSTANT_ATTENUATION, state);
    CHECK(state[0] == 1.5f);
    light_fv(GL_LIGHT0, GL_DIFFUSE, ambient);
    get_light(GL_LIGHT0, GL_DIFFUSE, state);
    CHECK(state[0] == ambient[0] && state[3] == ambient[3]);
    light_i(GL_LIGHT0, GL_CONSTANT_ATTENUATION, 3);
    get_light(GL_LIGHT0, GL_CONSTANT_ATTENUATION, state);
    CHECK(state[0] == 3);
    light_iv(GL_LIGHT0, GL_DIFFUSE, integer_ambient);
    get_light(GL_LIGHT0, GL_DIFFUSE, state);
    CHECK(state[0] == 1 && state[1] > 0 && state[1] < 0.000001f && state[2] == -1);
    light_iv(GL_LIGHT0, GL_LINEAR_ATTENUATION, (const GLint[]){2});
    get_light(GL_LIGHT0, GL_LINEAR_ATTENUATION, state);
    CHECK(state[0] == 2);
    light_i(GL_LIGHT0, GL_LINEAR_ATTENUATION, -1);
    expect_error(GL_INVALID_VALUE);
    light_i(GL_LIGHT0, GL_DIFFUSE, 1);
    expect_error(GL_INVALID_ENUM);
    light_iv(GL_LIGHT0, GL_DIFFUSE, NULL);
    expect_error(GL_INVALID_VALUE);
    light_iv(GL_LIGHT0, 0xffff, integer_ambient);
    expect_error(GL_INVALID_ENUM);
    GLfloat copied[4] = {0.1f,0.2f,0.3f,0.4f};
    new_list(91, GL_COMPILE);
    model_fv(GL_LIGHT_MODEL_AMBIENT, copied);
    end_list();
    copied[0] = 0.9f;
    call_list(91);
    get_float(GL_LIGHT_MODEL_AMBIENT, state);
    CHECK(state[0] == 0.1f && state[3] == 0.4f);
    expect_error(GL_NO_ERROR);
}

static void pixel_store_float(void)
{
    GLint value = -99;
    printf("direct ICD vendor=%s renderer=%s version=%s\n",
        get_string(GL_VENDOR), get_string(GL_RENDERER), get_string(GL_VERSION));
    CHECK(OSVGPU_GL_PIXEL_STORE_F == 249 && OSVGPU_GL_PIXEL_STORE_I == 250);
    /* Neighbor ABI ordinals stay unchanged: PixelMapfv remains 251. */

    store_f(GL_PACK_ROW_LENGTH, 1.5f);
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 2 && error() == GL_NO_ERROR);
    store_f(GL_PACK_ROW_LENGTH, 2.5f);
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 3 && error() == GL_NO_ERROR);

    store_f(GL_PACK_SWAP_BYTES, -0.25f);
    get_int(GL_PACK_SWAP_BYTES, &value);
    CHECK(value == GL_TRUE && error() == GL_NO_ERROR);
    store_f(GL_PACK_SWAP_BYTES, 0.0f);
    get_int(GL_PACK_SWAP_BYTES, &value);
    CHECK(value == GL_FALSE && error() == GL_NO_ERROR);

    store_f(GL_UNPACK_ROW_LENGTH, 7.0f);
    value = -99;
    store_f(GL_UNPACK_ROW_LENGTH, -1.6f);
    CHECK(error() == GL_INVALID_VALUE);
    get_int(GL_UNPACK_ROW_LENGTH, &value);
    CHECK(value == 7 && error() == GL_NO_ERROR);
    store_f(GL_PACK_ALIGNMENT, 3.2f);
    CHECK(error() == GL_INVALID_VALUE);
    get_int(GL_PACK_ALIGNMENT, &value);
    CHECK(value == 4 && error() == GL_NO_ERROR);
    store_f(0xdead, 1.0f);
    CHECK(error() == GL_INVALID_ENUM);
    store_f(GL_PACK_ROW_LENGTH, NAN);
    CHECK(error() == GL_INVALID_VALUE);
    store_f(GL_PACK_ROW_LENGTH, INFINITY);
    CHECK(error() == GL_INVALID_VALUE);
    store_f(GL_PACK_ROW_LENGTH, 2147483648.0f);
    CHECK(error() == GL_INVALID_VALUE);
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 3 && error() == GL_NO_ERROR);

    /* Pixel-store state is client state and must round-trip independently. */
    push_client_attrib(GL_CLIENT_PIXEL_STORE_BIT);
    store_f(GL_PACK_ROW_LENGTH, 5.0f);
    store_f(GL_PACK_SKIP_ROWS, 2.0f);
    store_f(GL_PACK_SKIP_PIXELS, 1.0f);
    pop_client_attrib();
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 3 && error() == GL_NO_ERROR);
    get_int(GL_PACK_SKIP_ROWS, &value);
    CHECK(value == 0 && error() == GL_NO_ERROR);
    get_int(GL_PACK_SKIP_PIXELS, &value);
    CHECK(value == 0 && error() == GL_NO_ERROR);

    /* State commands execute while compiling a display list, without being replayed. */
    new_list(92, GL_COMPILE);
    store_f(GL_PACK_ROW_LENGTH, 6.0f);
    end_list();
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 6 && error() == GL_NO_ERROR);
    store(GL_PACK_ROW_LENGTH, 3);
    call_list(92);
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 3 && error() == GL_NO_ERROR);

    /* Reject an address whose row skip cannot fit, before touching a backend. */
    store_f(GL_PACK_ALIGNMENT, 1.0f);
    store_f(GL_PACK_ROW_LENGTH, 4.0f);
    store_f(GL_PACK_SKIP_ROWS, 2147483520.0f);
    CHECK(error() == GL_NO_ERROR);
    store_f(GL_PACK_SKIP_PIXELS, 1.0f);
    read_pixel(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE,
               (void *)(~(ULONG_PTR)0 - 32));
    const GLenum address_error = error();
    if (address_error != GL_INVALID_OPERATION)
        fprintf(stderr, "pack address error 0x%x, last error 0x%08lx\n", address_error, GetLastError());
    CHECK(address_error == GL_INVALID_OPERATION);

    /* Verify the exact destination offset when the backend supports readback. */
    unsigned char pixels[40];
    memset(pixels, 0xcd, sizeof(pixels));
    store_f(GL_PACK_SKIP_ROWS, 1.0f);
    clear_color(0.25f, 0.5f, 0.75f, 1.0f);
    clear(GL_COLOR_BUFFER_BIT);
    SetLastError(ERROR_SUCCESS);
    read_pixel(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    const GLenum read_error = error();
    if (read_error == GL_NO_ERROR) {
        for (unsigned i = 0; i < 20; ++i) CHECK(pixels[i] == 0xcd);
        CHECK(pixels[20] == 64 && pixels[21] == 128 && pixels[22] == 191 && pixels[23] == 255);
        for (unsigned i = 24; i < sizeof(pixels); ++i) CHECK(pixels[i] == 0xcd);
    } else {
        CHECK(read_error == GL_INVALID_OPERATION && GetLastError() == 0x887a0002UL);
        puts("SKIP exact pack destination: backend readback returned DXGI_ERROR_NOT_FOUND");
    }

    store_f(GL_PACK_ROW_LENGTH, 0.0f);
    begin(GL_POINTS);
    store_f(GL_PACK_ROW_LENGTH, 2.0f);
    CHECK(error() == GL_INVALID_OPERATION);
    end();
    get_int(GL_PACK_ROW_LENGTH, &value);
    CHECK(value == 0 && error() == GL_NO_ERROR);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const BOOL reference_uploads = argc == 2 && !strcmp(argv[1], "--wgl-reference-list-uploads");
    const BOOL reference = reference_uploads || (argc == 2 && !strcmp(argv[1], "--wgl-reference"));
    CHECK(reference || argc == 3 || argc == 4);
    const BOOL color_state_test = !reference && argc == 4 && !strcmp(argv[3], "--color-state-integers");
    const BOOL blend_test = !reference && argc == 4 && !strcmp(argv[3], "--texenv-blend");
    const BOOL clip_test = !reference && argc == 4 && !strcmp(argv[3], "--clip-planes");
    const BOOL lighting_test = !reference && argc == 4 && !strcmp(argv[3], "--lighting");
    const BOOL texture_level_test = !reference && argc == 4 && !strcmp(argv[3], "--texture-level");
    const BOOL residency_test = !reference && argc == 4 && !strcmp(argv[3], "--texture-residency");
    const BOOL pixel_store_test = !reference && argc == 4 && !strcmp(argv[3], "--pixel-store-float");
    const BOOL rectangle_state_test = !reference && argc == 4 && !strcmp(argv[3], "--rectangle-state");
    const BOOL rectangle_test = !reference && argc == 4 && !strcmp(argv[3], "--rectangles");
    const BOOL lifetime = !reference && argc == 4 && !strcmp(argv[3], "--shared-lifetime");
    const BOOL list_uploads = !reference && argc == 4 && !strcmp(argv[3], "--list-uploads");
    CHECK(argc != 4 || lifetime || list_uploads || rectangle_test || rectangle_state_test || lighting_test || texture_level_test || residency_test || pixel_store_test || clip_test || color_state_test || blend_test);
    const BOOL pixels = reference || !strcmp(argv[2], "--pixels");
    CHECK(pixels || !strcmp(argv[2], "--state"));

    RECT frame = {0,0,64,64};
    CHECK(AdjustWindowRect(&frame, WS_OVERLAPPEDWINDOW, FALSE));
    WNDCLASSA wc = {0};
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = DefWindowProcA;
    wc.hInstance = GetModuleHandleA(NULL);
    wc.lpszClassName = "OSVGPUTextureProbe";
    CHECK(RegisterClassA(&wc));
    HWND window = CreateWindowA(wc.lpszClassName, "OSVGPU texture probe", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        0, 0, frame.right-frame.left, frame.bottom-frame.top, NULL, NULL, NULL, NULL);
    CHECK(window);
    RECT client;
    CHECK(GetClientRect(window, &client) && client.right >= 64 && client.bottom >= 64);
    HDC dc = GetDC(window);
    CHECK(dc);
    PIXELFORMATDESCRIPTOR pfd = {
        .nSize = sizeof(pfd), .nVersion = 1,
        .dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
        .iPixelType = PFD_TYPE_RGBA, .cColorBits = 32, .cAlphaBits = 8,
    };
    if (reference) {
        const int chosen = ChoosePixelFormat(dc, &pfd);
        CHECK(chosen && DescribePixelFormat(dc, chosen, sizeof(pfd), &pfd));
        CHECK(pfd.cAlphaBits >= 8 && SetPixelFormat(dc, chosen, &pfd));
        reference_lifetime(dc, reference_uploads);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        puts(reference_uploads ? "PASS public WGL texture upload lists" : "PASS public WGL shared lifetime");
        return 0;
    }

    WCHAR dll_path[MAX_PATH];
    const DWORD dll_path_length = GetEnvironmentVariableW(
        L"OSVGPU_GL_ICD_PATH", dll_path, ARRAYSIZE(dll_path));
    CHECK(dll_path_length < ARRAYSIZE(dll_path));
    HMODULE dll = LoadLibraryW(dll_path_length ? dll_path : L".\\osvgpu-gl-icd.dll");
    CHECK(dll);
    char path[MAX_PATH];
    DWORD length = GetModuleFileNameA(dll, path, sizeof(path));
    CHECK(length && length < sizeof(path));
    printf("direct ICD %s\n", path);
    LOAD(DrvSetPixelFormat, BOOL, (HDC,LONG));
    LOAD(DrvCreateContext, Handle, (HDC));
    LOAD(DrvSetContext, const osvgpu_gl_dispatch *, (HDC,Handle,osvgpu_gl_set_dispatch));
    LOAD(DrvShareLists, BOOL, (Handle,Handle));
    LOAD(DrvReleaseContext, BOOL, (Handle));
    LOAD(DrvDeleteContext, BOOL, (Handle));
    CHECK(DrvSetPixelFormat && DrvCreateContext && DrvSetContext && DrvShareLists &&
          DrvReleaseContext && DrvDeleteContext);

    const int format = atoi(argv[1]);
    CHECK(DescribePixelFormat(dc, format, sizeof(pfd), &pfd));
    SetLastError(ERROR_SUCCESS);
    const BOOL drv_set = DrvSetPixelFormat(dc, format);
    const DWORD drv_error = GetLastError();
    SetLastError(ERROR_SUCCESS);
    const BOOL gdi_set = SetPixelFormat(dc, format, &pfd);
    const DWORD gdi_error = GetLastError();
    const int actual_format = GetPixelFormat(dc);
    printf("pixel format result DrvSet=%d err=0x%08lx SetPixelFormat=%d err=0x%08lx GetPixelFormat=%d requested=%d\n", drv_set, drv_error, gdi_set, gdi_error, actual_format, format);
    CHECK(drv_set && gdi_set);
    if (lifetime || list_uploads) {
        const struct contexts ctx = {
            .dc = dc, .icd = {DrvCreateContext(dc), DrvCreateContext(dc)},
            .set = DrvSetContext, .destroy = DrvDeleteContext,
        };
        CHECK(ctx.icd[0] && ctx.icd[1] && DrvShareLists(ctx.icd[0], ctx.icd[1]));
        (list_uploads ? list_texture_uploads : shared_lifetime)(&ctx, pixels);
        CHECK(DrvReleaseContext(ctx.icd[1]));
        destroy_context(&ctx, 1);
        ReleaseDC(window, dc);
        DestroyWindow(window);
        FreeLibrary(dll);
        printf("PASS format=%d %s %s\n", format, argv[2], argv[3]);
        return 0;
    }

    if (texture_level_test || residency_test || pixel_store_test) {
        Handle context = DrvCreateContext(dc);
        CHECK(context);
        table = DrvSetContext(dc, context, NULL);
        CHECK(table && table->count == 336);
        if (texture_level_test) texture_level_queries();
        if (residency_test) texture_priority_residency();
        if (pixel_store_test) pixel_store_float();
        CHECK(DrvReleaseContext(context) && DrvDeleteContext(context));
        ReleaseDC(window, dc);
        DestroyWindow(window);
        FreeLibrary(dll);
        puts(pixel_store_test ? "PASS float pixel store" : texture_level_test ? "PASS texture level queries" : "PASS texture residency and priority");
        return 0;
    }

    Handle a = DrvCreateContext(dc), b = DrvCreateContext(dc), c = DrvCreateContext(dc);
    Handle d = DrvCreateContext(dc);
    CHECK(a && b && c && d);
#define SELECT(ctx) do { table = DrvSetContext(dc, ctx, NULL); CHECK(table && table->count == 336); } while (0)

    SELECT(a);
    if ((rectangle_test || rectangle_state_test || lighting_test || clip_test || color_state_test) && !blend_test) {
        if (color_state_test) color_state_integer_queries();
        if (clip_test) six_clip_planes(dll);
        if (lighting_test) lighting_dispatch();
        if (rectangle_test) rectangles();
        else rectangle_state();
        CHECK(DrvReleaseContext(a));
        CHECK(DrvDeleteContext(a) && DrvDeleteContext(b) &&
              DrvDeleteContext(c) && DrvDeleteContext(d));
        ReleaseDC(window, dc);
        DestroyWindow(window);
        FreeLibrary(dll);
        puts(color_state_test ? "PASS color state integer queries" : clip_test ? "PASS six clip planes" : lighting_test ? "PASS lighting dispatch" : rectangle_test ? "PASS rectangle dispatch" : "PASS rectangle state dispatch");
        return 0;
    }
    exact_texcoord_slots();
    projective_cases(FALSE);
    CHECK(!enabled(GL_TEXTURE_2D));
    expect_binding(0);
    mip_chain(pixels, format == 4);
    GLuint id = 0;
    gen(1, &id);
    expect_error(GL_NO_ERROR);
    CHECK(id && !is_texture(id));
    bind(GL_TEXTURE_2D, id);
    CHECK(is_texture(id));
    expect_binding(id);
    upload(2, 2, atlas[0]);
    image(GL_TEXTURE_2D, 11, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas);
    expect_error(GL_INVALID_VALUE);
    if (pixels) {
        enable(GL_TEXTURE_2D);
        quad(FALSE, 1);
        pixel("incomplete min filter", 16, 16, white, 0);
    }
    filters(GL_NEAREST);
    enable(GL_TEXTURE_2D);
    projective_cases(pixels);
    new_list(72, GL_COMPILE);
    env_f(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
    end_list();
    expect_error(GL_NO_ERROR);
    if (pixels) {
        quad(FALSE, 1);
        pixel("compiled decal leaves modulation active", 16, 16, atlas[0], 0);
    }
    call_list(72);
    expect_error(GL_NO_ERROR);
    env_i(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_ADD);
    expect_error(GL_INVALID_ENUM);
    if (pixels) {
        quad(FALSE, 1);
        pixel("decal partial alpha preserves primary alpha", 16, 16,
              (const GLubyte[]){183,159,159,255}, 1);
        pixel("decal opaque texel", 48, 48, (const GLubyte[]){192,192,32,255}, 0);
        if (format == 4) {
            enable(GL_FRAMEBUFFER_SRGB);
            quad(FALSE, 1);
            pixel("decal with framebuffer sRGB", 16, 16,
                  (const GLubyte[]){220,207,207,255}, 1);
            disable(GL_FRAMEBUFFER_SRGB);
        }
    }
    env_i(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    expect_error(GL_NO_ERROR);
    if (blend_test) {
        const GLfloat env_color[4] = {0.25f, 0.75f, 0.125f, 0.5f};
        envfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, env_color);
        env_i(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_BLEND);
        expect_error(GL_NO_ERROR);
        GLint mode = 0;
        ((void(APIENTRY*)(GLenum,GLenum,GLint*))(void*)table->slots[OSVGPU_GL_GET_TEX_ENV_IV])(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,&mode);
        CHECK(mode == GL_BLEND); expect_error(GL_NO_ERROR);
        if (pixels) {
            /* RGBA atlas and white primary: C=1-T+T*env, A=texture alpha. */
            quad(FALSE, 1);
            pixel("GL_BLEND RGBA red",16,16,(const GLubyte[]){207,255,255,96},1);
            pixel("GL_BLEND RGBA blue",48,16,(const GLubyte[]){255,255,143,192},1);
            pixel("GL_BLEND RGBA green",16,48,(const GLubyte[]){255,191,255,64},1);
            pixel("GL_BLEND RGBA mixed",48,48,(const GLubyte[]){111,207,227,255},1);
            GLint old_unpack[4];
            const GLenum names[4]={GL_UNPACK_ALIGNMENT,GL_UNPACK_ROW_LENGTH,GL_UNPACK_SKIP_ROWS,GL_UNPACK_SKIP_PIXELS};
            for (unsigned j=0;j<4;j++) ((void(APIENTRY*)(GLenum,GLint*))(void*)table->slots[OSVGPU_GL_GET_INTEGERV])(names[j],&old_unpack[j]);
            store(GL_UNPACK_ALIGNMENT,1);store(GL_UNPACK_ROW_LENGTH,0);store(GL_UNPACK_SKIP_ROWS,0);store(GL_UNPACK_SKIP_PIXELS,0);
            GLuint rgb = 0; gen(1,&rgb);bind(GL_TEXTURE_2D,rgb);filters(GL_NEAREST);
            image(GL_TEXTURE_2D,0,GL_RGB8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,atlas);expect_error(GL_NO_ERROR);
            quad(FALSE,1);
            pixel("GL_BLEND RGB red",16,16,(const GLubyte[]){207,255,255,255},1);
            pixel("GL_BLEND RGB blue",48,16,(const GLubyte[]){255,255,143,255},1);
            pixel("GL_BLEND RGB green",16,48,(const GLubyte[]){255,191,255,255},1);
            /* Luminance is an upload source converted to RGB, not a luminance base format. */
            const GLubyte luminance[4]={64,128,255,32};
            image(GL_TEXTURE_2D,0,GL_RGB8,2,2,0,GL_LUMINANCE,GL_UNSIGNED_BYTE,luminance);expect_error(GL_NO_ERROR);
            quad(FALSE,1);
            pixel("GL_BLEND luminance source 64",16,16,(const GLubyte[]){207,239,199,255},1);
            pixel("GL_BLEND luminance source 128",48,16,(const GLubyte[]){159,223,143,255},1);
            pixel("GL_BLEND luminance source 255",16,48,(const GLubyte[]){64,191,32,255},1);
            for(unsigned j=0;j<4;j++) store(names[j],old_unpack[j]);
            bind(GL_TEXTURE_2D,id);remove_names(1,&rgb);expect_error(GL_NO_ERROR);
        }
        env_i(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
        envfv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_COLOR, (const GLfloat[]){0,0,0,0});
        expect_error(GL_NO_ERROR);
    }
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
    SELECT(d);
    CHECK(!is_list(71));
    new_list(71, GL_COMPILE);
    enable(GL_TEXTURE_2D);
    end_list();
    expect_error(GL_NO_ERROR);
    CHECK(is_list(71) && !enabled(GL_TEXTURE_2D));
    CHECK(!DrvShareLists(a, d) && GetLastError() == ERROR_INVALID_OPERATION);
    CHECK(is_list(71) && !is_texture(id));
    call_list(71);
    CHECK(enabled(GL_TEXTURE_2D));
    expect_binding(0);
    delete_lists(71, 1);
    expect_error(GL_NO_ERROR);
    CHECK(!is_list(71));
    disable(GL_TEXTURE_2D);
    CHECK(DrvShareLists(a, d));
    CHECK(is_list(71) && !enabled(GL_TEXTURE_2D) && is_texture(id));
    call_list(71);
    expect_binding(id);
    CHECK(!enabled(GL_TEXTURE_2D));
    expect_error(GL_NO_ERROR);
    puts("PASS destination-only display list refusal, deletion, and source identity");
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

    const struct contexts shared = {.dc = dc, .icd = {a, b}, .set = DrvSetContext};
    shared_sub_image(&shared, pixels, id);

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
    image(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, atlas[2]);
    param(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    expect_error(GL_NO_ERROR);
    SELECT(b);
    mip_sample(pixels, 64, "shared mip after upload", atlas[2], 0);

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
        mip_sample(TRUE, 64, "retained deleted object mip", atlas[2], 0);
    }
    bind(GL_TEXTURE_2D, id);
    if (pixels) {
        quad(FALSE, 1);
        pixel("reused name after source destruction", 16, 16, atlas[1], 0);
    }
    remove_names(1, &id);
    expect_binding(0);
    CHECK(!is_texture(id));
    CHECK(DrvReleaseContext(b) && DrvDeleteContext(b) && DrvDeleteContext(c) &&
          DrvDeleteContext(d));
    ReleaseDC(window, dc);
    DestroyWindow(window);
    FreeLibrary(dll);
    printf("PASS format=%d %s\n", format, argv[2]);
    return 0;
}
