#include "gl_suite/wgl_platform.h"
#include <array>
#include <cstdio>

namespace {
constexpr int frame_count = 120;
constexpr int width = 192, height = 144;

void require(bool ok, const char *what)
{
    if (!ok) throw std::runtime_error(what);
}

template<class T>
T gl_proc(const char *name)
{
    return wgl_probe::load<T>(name);
}

GLuint make_program()
{
    const auto create_shader = gl_proc<PFNGLCREATESHADERPROC>("glCreateShader");
    const auto shader_source = gl_proc<PFNGLSHADERSOURCEPROC>("glShaderSource");
    const auto compile_shader = gl_proc<PFNGLCOMPILESHADERPROC>("glCompileShader");
    const auto get_shader = gl_proc<PFNGLGETSHADERIVPROC>("glGetShaderiv");
    const auto shader_log = gl_proc<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
    const auto create_program = gl_proc<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
    const auto attach_shader = gl_proc<PFNGLATTACHSHADERPROC>("glAttachShader");
    const auto link_program = gl_proc<PFNGLLINKPROGRAMPROC>("glLinkProgram");
    const auto get_program = gl_proc<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
    const auto program_log = gl_proc<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
    const auto compile = [&](GLenum stage, const char *source) {
        const GLuint shader = create_shader(stage);
        shader_source(shader, 1, &source, nullptr);
        compile_shader(shader);
        GLint ok = 0;
        get_shader(shader, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[512]{};
            shader_log(shader, sizeof(log), nullptr, log);
            throw std::runtime_error(std::string(stage == GL_VERTEX_SHADER ? "vertex GLSL compile failed: " : "fragment GLSL compile failed: ") + log);
        }
        return shader;
    };

    const GLuint vertex = compile(GL_VERTEX_SHADER, R"(
#version 330 core
layout(location = 0) in vec2 position;
layout(location = 1) in vec2 texcoord;
out vec2 uv;
void main()
{
    gl_Position = vec4(position, 0.0, 1.0);
    uv = texcoord;
}
)");
    const GLuint fragment = compile(GL_FRAGMENT_SHADER, R"(
#version 330 core
in vec2 uv;
uniform sampler2D image;
out vec4 color;
void main()
{
    color = texture(image, uv);
}
)");
    const GLuint program = create_program();
    attach_shader(program, vertex);
    attach_shader(program, fragment);
    link_program(program);
    GLint ok = 0;
    get_program(program, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512]{};
        program_log(program, sizeof(log), nullptr, log);
        throw std::runtime_error(std::string("GLSL link failed: ") + log);
    }
    const auto delete_shader = gl_proc<PFNGLDELETESHADERPROC>("glDeleteShader");
    const auto detach_shader = gl_proc<PFNGLDETACHSHADERPROC>("glDetachShader");
    for (GLuint shader : {vertex, fragment}) {
        delete_shader(shader);
        detach_shader(program, shader);
    }
    return program;
}

void render_window()
{
    using namespace wgl_probe;
    const POINT origin = display_origin();
    Window bootstrap("OSVGPU bootstrap", origin, 32, 32, false);
    bootstrap.legacy_pixel_format();
    RenderingContext legacy(create_context(bootstrap.dc));
    legacy.bind(bootstrap.dc);
    require_osvgpu();

    const auto choose = load<PFNWGLCHOOSEPIXELFORMATARBPROC>("wglChoosePixelFormatARB");
    const auto create = load<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");
    const auto interval = load<PFNWGLSWAPINTERVALEXTPROC>("wglSwapIntervalEXT");
    Window window("OSVGPU textured triangle", origin, width, height, true);
    const int format_attrs[] = {WGL_DRAW_TO_WINDOW_ARB, TRUE, WGL_SUPPORT_OPENGL_ARB, TRUE,
                                WGL_DOUBLE_BUFFER_ARB, TRUE, WGL_ACCELERATION_ARB, WGL_FULL_ACCELERATION_ARB,
                                WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB, WGL_COLOR_BITS_ARB, 24,
                                WGL_ALPHA_BITS_ARB, 8, WGL_DEPTH_BITS_ARB, 24, 0};
    int format = 0;
    UINT formats = 0;
    require(choose(window.dc, format_attrs, nullptr, 1, &format, &formats) && formats == 1,
            "ARB pixel format selection");
    window.pixel_format(format);
    const int context_attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, 3, WGL_CONTEXT_MINOR_VERSION_ARB, 3,
                                 WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                                 WGL_CONTEXT_FLAGS_ARB, WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB, 0};
    RenderingContext core(create(window.dc, nullptr, context_attrs));
    core.bind(window.dc);
    require_osvgpu();
    require(interval(0), "wglSwapIntervalEXT(0)");

    const GLuint program = make_program();
    gl_proc<PFNGLUSEPROGRAMPROC>("glUseProgram")(program);
    const GLint sampler = gl_proc<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation")(program, "image");
    require(sampler >= 0, "texture uniform");
    gl_proc<PFNGLUNIFORM1IPROC>("glUniform1i")(sampler, 0);

    const float vertices[][4] = {{-.9f, -.9f, 0, 0}, {.9f, -.9f, 1, 0}, {0, .9f, .5f, 1}};
    GLuint vao = 0, buffer = 0;
    gl_proc<PFNGLGENVERTEXARRAYSPROC>("glGenVertexArrays")(1, &vao);
    gl_proc<PFNGLBINDVERTEXARRAYPROC>("glBindVertexArray")(vao);
    gl_proc<PFNGLGENBUFFERSPROC>("glGenBuffers")(1, &buffer);
    gl_proc<PFNGLBINDBUFFERPROC>("glBindBuffer")(GL_ARRAY_BUFFER, buffer);
    gl_proc<PFNGLBUFFERDATAPROC>("glBufferData")(GL_ARRAY_BUFFER, sizeof(vertices), vertices, GL_STATIC_DRAW);
    const auto attr = gl_proc<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
    const auto enable = gl_proc<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
    attr(0, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), nullptr);
    attr(1, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), reinterpret_cast<const void *>(2 * sizeof(float)));
    enable(0);
    enable(1);

    gl_proc<PFNGLACTIVETEXTUREPROC>("glActiveTexture")(GL_TEXTURE0);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const GLubyte pixels[][4] = {{255, 0, 0, 255}, {0, 255, 0, 255},
                                 {0, 0, 255, 255}, {29, 151, 223, 255}};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    glClearColor(0, 0, 0, 1);
    require(glGetError() == GL_NO_ERROR, "GL error during setup");
    RECT client{};
    for (int frame = 0; frame < frame_count; ++frame) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            require(message.message != WM_QUIT, "window closed before all frames");
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        require(GetClientRect(window.handle, &client) && client.right > 0 && client.bottom > 0,
                "drawable lost before all frames");
        glViewport(0, 0, client.right, client.bottom);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        require(glGetError() == GL_NO_ERROR, "GL error during draw");
        if (!swap(window.dc))
            throw std::runtime_error("SwapBuffers/DrvSwapBuffers failed, error=" + std::to_string(GetLastError()));
    }

    std::array<GLubyte, 4> center{}, outside{}, lower_left{};
    glReadBuffer(GL_FRONT);
    glReadPixels(client.right / 2, client.bottom / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, center.data());
    glReadPixels(0, client.bottom - 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, outside.data());
    glReadPixels(client.right / 4, client.bottom / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, lower_left.data());
    require(glGetError() == GL_NO_ERROR, "presented front buffer readback");
    printf("PIXEL center=%u,%u,%u,%u outside=%u,%u,%u,%u lower-left=%u,%u,%u,%u\n",
           unsigned(center[0]), unsigned(center[1]), unsigned(center[2]), unsigned(center[3]),
           unsigned(outside[0]), unsigned(outside[1]), unsigned(outside[2]), unsigned(outside[3]),
           unsigned(lower_left[0]), unsigned(lower_left[1]), unsigned(lower_left[2]), unsigned(lower_left[3]));
    require(center == std::array<GLubyte, 4>{29, 151, 223, 255} &&
            outside == std::array<GLubyte, 4>{0, 0, 0, 255} &&
            lower_left == std::array<GLubyte, 4>{255, 0, 0, 255}, "presented pixels differ");
    glDeleteTextures(1, &texture);
    gl_proc<PFNGLDELETEVERTEXARRAYSPROC>("glDeleteVertexArrays")(1, &vao);
    gl_proc<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers")(1, &buffer);
    gl_proc<PFNGLUSEPROGRAMPROC>("glUseProgram")(0);
    gl_proc<PFNGLDELETEPROGRAMPROC>("glDeleteProgram")(program);
    require(glGetError() == GL_NO_ERROR, "GL object cleanup");
    printf("PASS gl-window-676 frames=%d\n", frame_count);
}
} // namespace

int main()
{
    SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
    try {
        render_window();
        return 0;
    } catch (const std::exception &error) {
        printf("FAIL gl-window-676 %s\n", error.what());
        return 1;
    }
}
