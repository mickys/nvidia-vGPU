static std::string case_detail;

struct CoreRequest {
    HDC dc = wgl_probe::current_dc();
    PFNWGLCREATECONTEXTATTRIBSARBPROC create =
        wgl_probe::load<PFNWGLCREATECONTEXTATTRIBSARBPROC>("wglCreateContextAttribsARB");

    HGLRC context(int major, int minor, int profile, int flags = 0, HGLRC share = nullptr) const
    {
        const int attrs[] = {WGL_CONTEXT_MAJOR_VERSION_ARB, major, WGL_CONTEXT_MINOR_VERSION_ARB, minor,
                             WGL_CONTEXT_PROFILE_MASK_ARB, profile, WGL_CONTEXT_FLAGS_ARB, flags, 0};
        return create(dc, share, attrs);
    }
};

static constexpr int core_profile = WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
static constexpr int compat_profile = WGL_CONTEXT_COMPATIBILITY_PROFILE_BIT_ARB;

static bool extension_present(const char *extensions, const char *name)
{
    if (!extensions) return false;
    const auto length = strlen(name);
    for (auto *match = strstr(extensions, name); match; match = strstr(match + length, name)) {
        if ((match == extensions || match[-1] == ' ') && (match[length] == ' ' || match[length] == 0))
            return true;
    }
    return false;
}

static void wgl_context_requests()
{
    const CoreRequest request;
    const int empty[] = {0};
    for (const int *attributes : {static_cast<const int *>(nullptr), empty}) {
        wgl_probe::RenderingContext legacy(request.create(request.dc, nullptr, attributes));
        legacy.bind(request.dc);
        wgl_probe::require_osvgpu();
        const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
        require(version && !strncmp(version, "1.1 ", 4), "legacy version");
        glMatrixMode(GL_MODELVIEW);
        glLoadIdentity();
        error_check("legacy matrix dispatch");
    }
    SetLastError(0);
    require(!request.context(2, 1, compat_profile) && GetLastError() == ERROR_INVALID_VERSION_ARB,
            "2.1 request must meet the requested version");
}

static void wgl_context_core_profile(bool forward, bool debug = false)
{
    const CoreRequest request;
    const int flags = (forward ? WGL_CONTEXT_FORWARD_COMPATIBLE_BIT_ARB : 0) |
                      (debug ? WGL_CONTEXT_DEBUG_BIT_ARB : 0);
    wgl_probe::RenderingContext modern(wgl_probe::experimental_context(request.dc, nullptr, flags));
    modern.bind(request.dc);
    wgl_probe::require_osvgpu();
    GLint major = 0, minor = 0, profile = 0, actual_flags = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    glGetIntegerv(GL_CONTEXT_PROFILE_MASK, &profile);
    glGetIntegerv(GL_CONTEXT_FLAGS, &actual_flags);
    require(major == 0 && minor == 0 && profile == GL_CONTEXT_CORE_PROFILE_BIT, "experimental profile and version state");
    require(actual_flags == ((forward ? GL_CONTEXT_FLAG_FORWARD_COMPATIBLE_BIT : 0) |
                             (debug ? GL_CONTEXT_FLAG_DEBUG_BIT : 0)), "context flags");
    const auto *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    const auto *language = reinterpret_cast<const char *>(glGetString(GL_SHADING_LANGUAGE_VERSION));
    require(version && !strncmp(version, "0.0 ", 4) && language && !strncmp(language, "0.00 ", 5),
            "version and GLSL string");
    error_check("core state queries");
    glLineWidth(2);
    require(glGetError() == (forward ? GL_INVALID_VALUE : GL_NO_ERROR), "forward-compatible wide lines");
    glBegin(GL_TRIANGLES);
    require(glGetError() == GL_INVALID_OPERATION, "experimental core rejects legacy glBegin");
    glEnable(GL_TEXTURE_2D);
    require(glGetError() == GL_INVALID_ENUM, "experimental core rejects legacy texture enables");
}

static void wgl_context_unavailable_versions()
{
    const CoreRequest request;
    for (int profile : {core_profile, compat_profile}) {
        for (int minor = 0; minor <= 6; ++minor) {
            SetLastError(0);
            const auto context = request.context(4, minor, profile);
            const auto error = GetLastError();
            if (context) wgl_probe::delete_context(context);
            require(!context && error == ERROR_INVALID_VERSION_ARB,
                    "4." + std::to_string(minor) + (profile == core_profile ? " core" : " compatibility"));
        }
    }
    SetLastError(0);
    require(!request.context(3, 3, compat_profile) && GetLastError() == ERROR_INVALID_VERSION_ARB,
            "3.3 compatibility availability");
    SetLastError(0);
    require(!request.context(3, 3, core_profile | compat_profile) && GetLastError() == ERROR_INVALID_PROFILE_ARB,
            "invalid profile mask");
    require(!request.context(3, 3, core_profile) && GetLastError() == ERROR_INVALID_VERSION_ARB,
            "standard 3.3 core request cannot return an experimental context");
    case_detail = "4.0–4.6 in both profiles and standard 3.3 rejected; experimental core is separate";
}

static void wgl_shared_context()
{
    const CoreRequest request;
    const HGLRC original = wgl_probe::current_context();
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    wgl_probe::RenderingContext shared(wgl_probe::experimental_context(request.dc, original));
    shared.bind(request.dc);
    require(glIsTexture(texture), "shared texture namespace");
    require(wgl_probe::make_current(request.dc, original), "restore bootstrap context");
    glDeleteTextures(1, &texture);
    SetLastError(0);
    const auto invalid = wgl_probe::experimental_context(request.dc, reinterpret_cast<HGLRC>(static_cast<UINT_PTR>(0x1234)));
    const DWORD error = GetLastError();
    if (invalid) wgl_probe::delete_context(invalid);
    require(!invalid && error == ERROR_INVALID_OPERATION &&
            wgl_probe::current_context() == original, "invalid sharing preserves the current context");
}

static void wgl_pixel_formats()
{
    const auto choose = wgl_probe::load<PFNWGLCHOOSEPIXELFORMATARBPROC>("wglChoosePixelFormatARB");
    const auto get_int = wgl_probe::load<PFNWGLGETPIXELFORMATATTRIBIVARBPROC>("wglGetPixelFormatAttribivARB");
    const auto get_float = wgl_probe::load<PFNWGLGETPIXELFORMATATTRIBFVARBPROC>("wglGetPixelFormatAttribfvARB");
    wgl_probe::Window window("OSVGPU pixel format", wgl_probe::display_origin(), N, N, false);
    const int count_attr[] = {WGL_NUMBER_PIXEL_FORMATS_ARB};
    int formats = 0;
    require(get_int(window.dc, 0, 0, 1, count_attr, &formats) && formats > 0, "pixel format count");

    const int ints[] = {WGL_DRAW_TO_WINDOW_ARB, TRUE, WGL_SUPPORT_OPENGL_ARB, TRUE,
                        WGL_DOUBLE_BUFFER_ARB, TRUE, WGL_PIXEL_TYPE_ARB, WGL_TYPE_RGBA_ARB,
                        WGL_TRANSPARENT_ARB, TRUE, 0};
    const FLOAT floats[] = {FLOAT(WGL_ALPHA_BITS_ARB), 8, FLOAT(WGL_DEPTH_BITS_ARB), 24, 0};
    int format = 0;
    UINT count = 0;
    require(choose(window.dc, ints, floats, 1, &format, &count) && count == 1, "choose matching format");
    const int attrs[] = {WGL_COLOR_BITS_ARB, WGL_ALPHA_BITS_ARB, WGL_DEPTH_BITS_ARB, WGL_DOUBLE_BUFFER_ARB};
    std::array<int, 4> queried{};
    std::array<FLOAT, 4> queried_float{};
    require(get_int(window.dc, format, 0, queried.size(), attrs, queried.data()) &&
            get_float(window.dc, format, 0, queried_float.size(), attrs, queried_float.data()),
            "integer and float pixel format attributes");
    require(queried == std::array<int, 4>{24, 8, 24, 1} &&
            std::equal(queried.begin(), queried.end(), queried_float.begin()), "nearest format and attribute parity");

    const int srgb[] = {WGL_FRAMEBUFFER_SRGB_CAPABLE_ARB, TRUE, 0};
    int srgb_format = 0;
    require(choose(window.dc, srgb, nullptr, 1, &srgb_format, &count) && count == 1 && srgb_format != format,
            "separate sRGB format");
    const int impossible[] = {WGL_STENCIL_BITS_ARB, 16, 0};
    require(choose(window.dc, impossible, nullptr, 1, &format, &count) && count == 0, "no match");
    const int bogus[] = {0x7fff, 1, 0};
    require(!choose(window.dc, bogus, nullptr, 1, &format, &count), "unknown format attribute");
}

static void wgl_swap_control()
{
    const auto set = wgl_probe::load<PFNWGLSWAPINTERVALEXTPROC>("wglSwapIntervalEXT");
    const auto get = wgl_probe::load<PFNWGLGETSWAPINTERVALEXTPROC>("wglGetSwapIntervalEXT");
    const HDC first_dc = wgl_probe::current_dc();
    const HGLRC first_context = wgl_probe::current_context();
    require(get() == 1 && set(0) && get() == 0, "default interval and interval zero");
    SetLastError(0);
    require(!set(-1) && GetLastError() == ERROR_INVALID_DATA && get() == 0, "negative interval");
    require(set(999) && get() == 4, "DXGI interval clamp");
    wgl_probe::Window second_window("OSVGPU swap control", wgl_probe::display_origin(), N, N, false);
    second_window.legacy_pixel_format(true);
    wgl_probe::RenderingContext second(wgl_probe::create_context(second_window.dc));
    second.bind(second_window.dc);
    require(get() == 1 && set(2) && get() == 2, "independent second window interval");
    require(wgl_probe::make_current(first_dc, first_context) && get() == 4, "restore first window interval");
    require(wgl_probe::make_current(nullptr, nullptr), "release current context");
    SetLastError(0);
    require(!set(1) && GetLastError() == ERROR_DC_NOT_FOUND, "swap interval requires current context");
    require(wgl_probe::make_current(first_dc, first_context), "restore current context");
}

static void gl_extension_reporting()
{
    const auto arb = wgl_probe::load<PFNWGLGETEXTENSIONSSTRINGARBPROC>("wglGetExtensionsStringARB");
    const auto ext = wgl_probe::load<PFNWGLGETEXTENSIONSSTRINGEXTPROC>("wglGetExtensionsStringEXT");
    const CoreRequest request;
    const auto *wgl = arb(request.dc);
    require(wgl && ext() && !strcmp(wgl, ext()), "WGL extension enumeration parity");
    for (const char *name : {"WGL_ARB_create_context", "WGL_OSVGPU_experimental_context",
                            "WGL_ARB_pixel_format", "WGL_EXT_swap_control"})
        require(extension_present(wgl, name), std::string("missing ") + name);
    const auto *legacy = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
    require(extension_present(legacy, "GL_EXT_fog_coord") && !strstr(legacy, "WGL_"), "legacy GL extensions");
    require(!wgl_probe::valid_proc(wgl_probe::lookup("glGetStringi")) &&
            wgl_probe::valid_proc(wgl_probe::lookup("glFogCoordfEXT")), "legacy extension addresses");
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    const auto string_i = wgl_probe::load<PFNGLGETSTRINGIPROC>("glGetStringi");
    GLint count = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &count);
    require(count >= 2 && count < 1024, "indexed extension count");
    std::vector<std::string> indexed;
    for (GLint i = 0; i < count; ++i) {
        const auto *name = reinterpret_cast<const char *>(string_i(GL_EXTENSIONS, i));
        require(name && !strncmp(name, "GL_", 3) && !strchr(name, ' '), "indexed extension syntax");
        require(std::find(indexed.begin(), indexed.end(), name) == indexed.end(), "duplicate extension");
        indexed.emplace_back(name);
    }
    for (const char *name : {"GL_ARB_depth_clamp", "GL_ARB_seamless_cube_map"})
        require(std::find(indexed.begin(), indexed.end(), name) != indexed.end(), std::string("missing ") + name);
    require(!glGetString(GL_EXTENSIONS) && glGetError() == GL_INVALID_ENUM, "core GL_EXTENSIONS string");
    require(!string_i(GL_EXTENSIONS, count) && glGetError() == GL_INVALID_VALUE, "indexed range check");
    require(!string_i(GL_VERSION, 0) && glGetError() == GL_INVALID_ENUM, "indexed name check");
    require(!wgl_probe::valid_proc(wgl_probe::lookup("glFogCoordfEXT")), "removed fog extension");
}

static void gl_core_resolver()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    require(!wgl_probe::valid_proc(wgl_probe::lookup("glNotAnOsvgpuEntry")) &&
            !wgl_probe::valid_proc(wgl_probe::lookup("glgetstringi")), "unknown or mis-cased names");
    for (const char *name : {"glGetStringi", "glGenBuffers", "glGenVertexArrays", "glCompileShader",
                            "glUniform4f", "glBindFramebuffer", "glFenceSync"})
        require(wgl_probe::valid_proc(wgl_probe::lookup(name)), std::string("missing ") + name);
    struct CoreEntry {const char *name; int major, minor;};
    constexpr CoreEntry commands[] = {
#include "core_entrypoints.inc"
    };
    const HMODULE opengl = GetModuleHandleW(L"opengl32.dll");
    require(opengl, "opengl32 module for GL 1.1 lookup fallback");
    unsigned all_found = 0, gl4_found = 0, gl4_total = 0;
    for (const auto &command : commands) {
        const char *provider = "missing";
        if (wgl_probe::valid_proc(wgl_probe::lookup(command.name))) provider = "wgl";
        else if (command.major == 1 && command.minor <= 1 &&
                 wgl_probe::valid_proc(GetProcAddress(opengl, command.name))) provider = "opengl32";
        const bool found = strcmp(provider, "missing") != 0;
        all_found += found;
        if (command.major == 4) {
            ++gl4_total;
            gl4_found += found;
        }
        printf("PROC %d.%d %s %s\n", command.major, command.minor, command.name, provider);
    }
    case_detail = std::to_string(all_found) + "/" + std::to_string(std::size(commands)) +
        " core entry points through 4.6; " + std::to_string(gl4_found) + "/" +
        std::to_string(gl4_total) + " introduced in 4.x; lookup coverage only";
}

static void gl_buffer_dsa()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    GLuint ids[2]{};
    EXT(CREATEBUFFERS)("glCreateBuffers")(2, ids);
    const auto exists = EXT(ISBUFFER)("glIsBuffer");
    require(exists(ids[0]) && exists(ids[1]), "direct buffer creation");
    const unsigned source[] = {7, 23, 68, 96};
    EXT(NAMEDBUFFERSTORAGE)("glNamedBufferStorage")(ids[0], sizeof(source), source,
                                                    GL_DYNAMIC_STORAGE_BIT | GL_MAP_READ_BIT);
    const auto data = EXT(NAMEDBUFFERDATA)("glNamedBufferData");
    data(ids[1], sizeof(source), nullptr, GL_DYNAMIC_DRAW);
    const unsigned patch = 110;
    EXT(NAMEDBUFFERSUBDATA)("glNamedBufferSubData")(ids[0], 2 * sizeof(unsigned), sizeof(patch), &patch);
    EXT(COPYNAMEDBUFFERSUBDATA)("glCopyNamedBufferSubData")(ids[0], ids[1], 0, 0, sizeof(source));
    const auto map = EXT(MAPNAMEDBUFFERRANGE)("glMapNamedBufferRange");
    const auto *mapped = static_cast<const unsigned *>(map(ids[1], 0, sizeof(source), GL_MAP_READ_BIT));
    require(mapped && mapped[0] == 7 && mapped[1] == 23 && mapped[2] == 110 && mapped[3] == 96,
            "named subdata, copy and mapping");
    require(EXT(UNMAPNAMEDBUFFER)("glUnmapNamedBuffer")(ids[1]), "unmap named buffer");
    GLint immutable = 0;
    EXT(GETNAMEDBUFFERPARAMETERIV)("glGetNamedBufferParameteriv")(ids[0], GL_BUFFER_IMMUTABLE_STORAGE, &immutable);
    require(immutable == GL_TRUE, "immutable storage query");
    error_check("buffer DSA");
    data(ids[0], sizeof(source), source, GL_STATIC_DRAW);
    require(glGetError() == GL_INVALID_OPERATION, "immutable store rejects redefinition");
    EXT(DELETEBUFFERS)("glDeleteBuffers")(2, ids);
    require(!exists(ids[0]) && !exists(ids[1]), "deleted object names");
}

static void gl_vertex_binding_dsa()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    GLuint vao = 0, buffer = 0;
    EXT(CREATEVERTEXARRAYS)("glCreateVertexArrays")(1, &vao);
    EXT(CREATEBUFFERS)("glCreateBuffers")(1, &buffer);
    EXT(NAMEDBUFFERDATA)("glNamedBufferData")(buffer, sizeof(tri_xy), tri_xy, GL_STATIC_DRAW);
    EXT(VERTEXARRAYVERTEXBUFFER)("glVertexArrayVertexBuffer")(vao, 3, buffer, 0, 2 * sizeof(float));
    EXT(VERTEXARRAYATTRIBFORMAT)("glVertexArrayAttribFormat")(vao, 0, 2, GL_FLOAT, GL_FALSE, 0);
    EXT(VERTEXARRAYATTRIBBINDING)("glVertexArrayAttribBinding")(vao, 0, 3);
    EXT(ENABLEVERTEXARRAYATTRIB)("glEnableVertexArrayAttrib")(vao, 0);
    EXT(BINDVERTEXARRAY)("glBindVertexArray")(vao);

    const GLuint uniform_program = program(standard_vs, "uniform vec4 ink;out vec4 c;void main(){c=ink;}");
    const GLuint other = program();
    const auto location = EXT(GETUNIFORMLOCATION)("glGetUniformLocation")(uniform_program, "ink");
    require(location >= 0, "named uniform");
    const float color[] = {1, 0, 0, 1};
    EXT(PROGRAMUNIFORM4FV)("glProgramUniform4fv")(uniform_program, location, 1, color);
    GLint active = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &active);
    require(active == GLint(other), "direct uniform update leaves current program alone");
    EXT(USEPROGRAM)("glUseProgram")(uniform_program);
    glViewport(0, 0, N, N);
    clear_color(black);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    tri_image(red);

    const auto destroy = EXT(DELETEPROGRAM)("glDeleteProgram");
    destroy(uniform_program);
    require(EXT(ISPROGRAM)("glIsProgram")(uniform_program), "current program deletion is deferred");
    EXT(USEPROGRAM)("glUseProgram")(0);
    require(!EXT(ISPROGRAM)("glIsProgram")(uniform_program), "unbinding releases deleted program");
    destroy(other);
    EXT(DELETEVERTEXARRAYS)("glDeleteVertexArrays")(1, &vao);
    EXT(DELETEBUFFERS)("glDeleteBuffers")(1, &buffer);
    error_check("vertex binding DSA");
}

static void gl_immutable_texture()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    GLuint texture = 0;
    EXT(CREATETEXTURES)("glCreateTextures")(GL_TEXTURE_2D, 1, &texture);
    EXT(TEXTURESTORAGE2D)("glTextureStorage2D")(texture, 1, GL_RGBA8, 2, 1);
    EXT(BINDTEXTURES)("glBindTextures")(0, 1, &texture);
    const GLubyte data[] = {255, 0, 0, 255, 0, 255, 0, 255};
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RGBA, GL_UNSIGNED_BYTE, data);
    GLint levels = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_LEVELS, &levels);
    require(levels == 1, "immutable mip count");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    geometry();
    program(standard_vs, "uniform sampler2D t;out vec4 c;void main(){c=texture(t,vec2(.75,.5));}");
    glViewport(0, 0, N, N);
    clear_color(black);
    draw();
    solid(green);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    require(glGetError() == GL_INVALID_OPERATION, "immutable texture rejects redefinition");
    EXT(BINDTEXTUREUNIT)("glBindTextureUnit")(0, 0);
    glDeleteTextures(1, &texture);
    error_check("immutable texture");
}

static void gl_feedback_objects()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    geometry(tri_xy, sizeof(tri_xy));
    program("layout(location=0) in vec2 pos;out vec2 captured;void main(){captured=pos;gl_Position=vec4(pos,0.,1.);}",
            green_fs, true);
    GLuint object = 0;
    EXT(GENTRANSFORMFEEDBACKS)("glGenTransformFeedbacks")(1, &object);
    const auto bind = EXT(BINDTRANSFORMFEEDBACK)("glBindTransformFeedback");
    bind(GL_TRANSFORM_FEEDBACK, object);
    require(EXT(ISTRANSFORMFEEDBACK)("glIsTransformFeedback")(object), "feedback object");
    const auto buffer_name = buffer(GL_TRANSFORM_FEEDBACK_BUFFER, nullptr, sizeof(tri_xy) * 2);
    EXT(BINDBUFFERBASE)("glBindBufferBase")(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffer_name);
    glViewport(0, 0, N, N);
    clear_color(black);
    glEnable(GL_RASTERIZER_DISCARD);
    EXT(BEGINTRANSFORMFEEDBACK)("glBeginTransformFeedback")(GL_TRIANGLES);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    EXT(PAUSETRANSFORMFEEDBACK)("glPauseTransformFeedback")();
    bind(GL_TRANSFORM_FEEDBACK, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    bind(GL_TRANSFORM_FEEDBACK, object);
    EXT(RESUMETRANSFORMFEEDBACK)("glResumeTransformFeedback")();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    EXT(ENDTRANSFORMFEEDBACK)("glEndTransformFeedback")();
    clear_color(red);
    glDisable(GL_RASTERIZER_DISCARD);
    solid(black);
    error_check("feedback object and pause/resume");
    const auto *data = static_cast<const float *>(EXT(MAPBUFFERRANGE)("glMapBufferRange")(
        GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(tri_xy) * 2, GL_MAP_READ_BIT));
    require(data && !memcmp(data, tri_xy, sizeof(tri_xy)) &&
            !memcmp(data + std::size(tri_xy), tri_xy, sizeof(tri_xy)), "only unpaused draws enter the buffer");
    require(EXT(UNMAPBUFFER)("glUnmapBuffer")(GL_TRANSFORM_FEEDBACK_BUFFER), "unmap feedback");
    EXT(DELETETRANSFORMFEEDBACKS)("glDeleteTransformFeedbacks")(1, &object);
    EXT(DELETEBUFFERS)("glDeleteBuffers")(1, &buffer_name);
    error_check("feedback cleanup");
}

static void gl_polygon_offset_limit()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    geometry();
    program();
    glViewport(0, 0, N, N);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glEnable(GL_POLYGON_OFFSET_FILL);
    glClearDepth(.45);
    glClear(GL_DEPTH_BUFFER_BIT);
    clear_color(black);
    EXT(POLYGONOFFSETCLAMP)("glPolygonOffsetClamp")(0, -1048576, -.01f);
    const GLenum clamp = GL_POLYGON_OFFSET_CLAMP;
    GLfloat state = 0;
    glGetFloatv(clamp, &state);
    require(state == -.01f, "polygon clamp state");
    draw();
    solid(black);
    glPolygonOffset(0, -1048576);
    glGetFloatv(clamp, &state);
    require(state == 0, "glPolygonOffset resets the clamp");
    draw();
    solid(green);
}

static void gl_indirect_draw_count()
{
    const CoreRequest request;
    wgl_probe::RenderingContext core(wgl_probe::experimental_context(request.dc));
    core.bind(request.dc);
    geometry(tri_xy, sizeof(tri_xy));
    program();
    glViewport(0, 0, N, N);
    clear_color(black);
    // The second command reads outside the VBO if the executor ignores the
    // parameter buffer and takes the maximum draw count instead.
    const GLuint arrays[][4] = {{3, 1, 0, 0}, {3, 1, 200, 0}};
    const GLuint draw_count = 1;
    buffer(GL_DRAW_INDIRECT_BUFFER, arrays, sizeof(arrays));
    buffer(GL_PARAMETER_BUFFER, &draw_count, sizeof(draw_count));
    EXT(MULTIDRAWARRAYSINDIRECTCOUNT)("glMultiDrawArraysIndirectCount")(GL_TRIANGLES, nullptr, 0, 2, 0);
    tri_image(green);

    const float vertices[] = {7, 7, tri_xy[0], tri_xy[1], tri_xy[2], tri_xy[3], tri_xy[4], tri_xy[5]};
    geometry(vertices, sizeof(vertices));
    const GLushort indices[] = {0, 1, 2};
    buffer(GL_ELEMENT_ARRAY_BUFFER, indices, sizeof(indices));
    struct DrawElements {GLuint count, instances, first_index; GLint base_vertex; GLuint base_instance;};
    const DrawElements elements{3, 1, 0, 1, 0};
    buffer(GL_DRAW_INDIRECT_BUFFER, &elements, sizeof(elements));
    clear_color(black);
    EXT(DRAWELEMENTSINDIRECT)("glDrawElementsIndirect")(GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr);
    tri_image(green);
}
