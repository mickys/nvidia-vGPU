// SPDX-License-Identifier: MIT
#define GL_GLEXT_PROTOTYPES
#include <EGL/egl.h>
#include <GL/glcorearb.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/texture.h"

enum { SRC_W = 9, SRC_H = 5, DST_W = 6, DST_H = 4, PITCH = 128 };
static const struct osvgpu_wddm_rgba8_4x_resolve packet = {
    OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(packet),
    OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE, SRC_W, SRC_H, DST_W, DST_H,
    {7, 3, 2, 1, 2, 2}
};
static const struct osvgpu_draw_allocation allocations[2] = {
    {0x123400000, 4096, OSVGPU_UMD_RESOURCE_RGBA8_4X, SRC_W, SRC_H, 128,
     OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
    {0x123401000, 4096, 0, DST_W, DST_H, PITCH,
     OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM}
};

static void rejects(struct osvgpu_wddm_rgba8_4x_resolve p,
    const struct osvgpu_draw_allocation *a, size_t bytes, size_t n, uint64_t writes)
{
    struct osvgpu_rgba8_4x_resolve_state state, before;
    memset(&state, 0xab, sizeof(state));
    memcpy(&before, &state, sizeof(state));
    assert(osvgpu_prepare_wddm_rgba8_4x_resolve(&p, bytes, a, n, writes, &state));
    assert(!memcmp(&state, &before, sizeof(state)));
}

static void validate_packet(struct osvgpu_rgba8_4x_resolve_state *state)
{
    struct osvgpu_wddm_rgba8_4x_resolve p = packet;
    struct osvgpu_draw_allocation a[2];
    memcpy(a, allocations, sizeof(a));
    assert(!osvgpu_spirv_packet_size(packet.operation));
    rejects(p, a, sizeof(p)-1, 2, 2);
    rejects(p, a, sizeof(p), 1, 2);
    for (uint64_t writes = 0; writes < 4; ++writes)
        if (writes != 2)
            rejects(p, a, sizeof(p), 2, writes);
    ++p.version;
    rejects(p, a, sizeof(p), 2, 2);
    p = packet;
    ++p.size;
    rejects(p, a, sizeof(p), 2, 2);
    p = packet;
    --p.src_width;
    rejects(p, a, sizeof(p), 2, 2);
    p = packet;
    --p.dst_height;
    rejects(p, a, sizeof(p), 2, 2);
    p = packet;
    ++p.region.src_x;
    rejects(p, a, sizeof(p), 2, 2);
    p = packet;
    p.region.dst_y = DST_H - 1;
    rejects(p, a, sizeof(p), 2, 2);
    p = packet;
    p.region.height = 0;
    rejects(p, a, sizeof(p), 2, 2);
    a[0].pitch /= 2;
    rejects(packet, a, sizeof(p), 2, 2);
    a[0] = allocations[0];
    a[0].gpu_va = a[1].gpu_va;
    rejects(packet, a, sizeof(p), 2, 2);
    a[0] = allocations[0];
    a[0].flags = 0;
    rejects(packet, a, sizeof(p), 2, 2);
    a[0] = allocations[0];
    a[1].pitch /= 2;
    rejects(packet, a, sizeof(p), 2, 2);
    a[1] = allocations[1];
    a[1].pitch = 2048;
    rejects(packet, a, sizeof(p), 2, 2);
    a[1] = allocations[1];
    a[1].bytes = 0;
    rejects(packet, a, sizeof(p), 2, 2);
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        rejects(packet, allocations, sizeof(packet), 2, 2);
        return;
    }
    assert(!osvgpu_prepare_wddm_rgba8_4x_resolve(
        &packet, sizeof(packet), allocations, 2, 2, state));
    assert(state->source_tic[1] == (uint32_t)allocations[0].gpu_va);
    assert((state->source_tic[2] & 0x1fffff) == allocations[0].gpu_va >> 32);
    assert((state->source_tic[4] & 0xffff) + 1 == SRC_W);
    assert((state->source_tic[5] & 0xffff) + 1 == SRC_H);
    assert(state->source_tic[7] == 2u << 8);
    const int32_t scissor[] = {2, 1, 4, 3};
    assert(!memcmp(state->scissor, scissor, sizeof(scissor)));
    assert(state->source_delta[0] == 5 && state->source_delta[1] == 2);
}

static GLuint shader(GLenum stage, const char *source)
{
    GLuint object = glCreateShader(stage);
    glShaderSource(object, 1, &source, NULL);
    glCompileShader(object);
    GLint ok;
    glGetShaderiv(object, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096];
        glGetShaderInfoLog(object, sizeof(log), NULL, log);
        fprintf(stderr, "%s\n", log);
        abort();
    }
    return object;
}

static GLuint program(const char *fragment)
{
    static const char vertex[] = "#version 450\n"
        "void main() { vec2 p[3] = vec2[3](vec2(-1,-1),vec2(3,-1),vec2(-1,3));"
        "gl_Position = vec4(p[gl_VertexID],0,1); }";
    GLuint vs = shader(GL_VERTEX_SHADER, vertex), fs = shader(GL_FRAGMENT_SHADER, fragment);
    GLuint object = glCreateProgram();
    glAttachShader(object, vs);
    glAttachShader(object, fs);
    glLinkProgram(object);
    GLint ok;
    glGetProgramiv(object, GL_LINK_STATUS, &ok);
    assert(ok);
    glDeleteShader(vs);
    glDeleteShader(fs);
    return object;
}

static void execute_shader(const char *source, const struct osvgpu_rgba8_4x_resolve_state *state)
{
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    assert(display != EGL_NO_DISPLAY && eglInitialize(display, NULL, NULL));
    assert(eglBindAPI(EGL_OPENGL_API));
    const EGLint config_attrs[] = {
        EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE
    };
    const EGLint ctx_attrs[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 5, EGL_NONE};
    EGLConfig config;
    EGLint configs;
    assert(eglChooseConfig(display, config_attrs, &config, 1, &configs) && configs == 1);
    EGLContext ctx = eglCreateContext(display, config, EGL_NO_CONTEXT, ctx_attrs);
    assert(ctx != EGL_NO_CONTEXT && eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx));

    GLuint vao, textures[2], fbos[2];
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenTextures(2, textures);
    glGenFramebuffers(2, fbos);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, textures[0]);
    glTexStorage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, SRC_W, SRC_H, GL_TRUE);
    GLint samples;
    glGetTexLevelParameteriv(GL_TEXTURE_2D_MULTISAMPLE, 0, GL_TEXTURE_SAMPLES, &samples);
    assert(samples == 4);
    glBindFramebuffer(GL_FRAMEBUFFER, fbos[0]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, textures[0], 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glDisable(GL_DITHER);
    glViewport(0, 0, SRC_W, SRC_H);
    glEnable(GL_SAMPLE_MASK);
    GLuint producer = program("#version 450\n"
        "layout(location=0) out vec4 color; uniform int sample_index;"
        "void main() { ivec2 p = ivec2(gl_FragCoord.xy);"
        "uvec4 v = uvec4(p.x, p.y, p.x + p.y, 0);"
        "v[sample_index] += 202u; color = vec4(v) / 255.0; }");
    glUseProgram(producer);
    for (unsigned sample = 0; sample < 4; ++sample) {
        glSampleMaski(0, 1u << sample);
        glUniform1i(glGetUniformLocation(producer, "sample_index"), sample);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }
    glDisable(GL_SAMPLE_MASK);

    uint8_t initial[DST_H * PITCH], expected[sizeof(initial)], actual[sizeof(initial)];
    memset(initial, 0xa5, sizeof(initial));
    memcpy(expected, initial, sizeof(expected));
    memcpy(actual, initial, sizeof(actual));
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, PITCH / 4);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, DST_W, DST_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, initial);
    glBindFramebuffer(GL_FRAMEBUFFER, fbos[1]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[1], 0);
    assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, DST_W, DST_H);
    glEnable(GL_SCISSOR_TEST);
    glScissor(state->scissor[0], state->scissor[1],
        state->scissor[2]-state->scissor[0], state->scissor[3]-state->scissor[1]);
    GLuint resolve = program(source);
    glUseProgram(resolve);
    glUniform2iv(glGetUniformLocation(resolve, "source_delta"), 1, state->source_delta);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glPixelStorei(GL_PACK_ROW_LENGTH, PITCH / 4);
    glReadPixels(0, 0, DST_W, DST_H, GL_RGBA, GL_UNSIGNED_BYTE, actual);
    assert(glGetError() == GL_NO_ERROR);

    uint8_t backing[4096] = {0};
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_rgba8_4x_layout_make(SRC_W, SRC_H, &layout));
    for (unsigned y = 0; y < SRC_H; ++y)
        for (unsigned x = 0; x < SRC_W; ++x)
            for (unsigned sample = 0; sample < 4; ++sample) {
                uint32_t offset;
                assert(!osvgpu_rgba8_4x_sample_offset(&layout, x, y, sample, &offset));
                uint8_t pixel[] = {x, y, x + y, 0};
                pixel[sample] += 202;
                memcpy(backing + offset, pixel, sizeof(pixel));
            }
    assert(!osvgpu_rgba8_4x_resolve_linear_region(SRC_W, SRC_H, backing, sizeof(backing),
        DST_W, DST_H, expected, PITCH, sizeof(expected), &packet.region));
    assert(!memcmp(expected, actual, sizeof(actual)));
    printf("RGBA8 4x shader and packet PASS (%s)\n", glGetString(GL_RENDERER));
    assert(eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
    assert(eglDestroyContext(display, ctx));
    assert(eglTerminate(display));
}

int main(int argc, char **argv)
{
    struct osvgpu_rgba8_4x_resolve_state state;
    validate_packet(&state);
    if (!OSVGPU_SPIRV_RENDER_PASS_ENABLED) {
        puts("RGBA8 4x resolve packet gate PASS");
        return 0;
    }
    assert(argc == 2);
    FILE *file = fopen(argv[1], "rb");
    assert(file);
    char source[4096];
    size_t size = fread(source, 1, sizeof(source)-1, file);
    assert(size && feof(file) && !ferror(file));
    fclose(file);
    source[size] = '\0';
    execute_shader(source, &state);
    return 0;
}
