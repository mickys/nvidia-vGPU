static GLuint make_compute(const char *source)
{
    const GLuint shader = EXT(CREATESHADER)("glCreateShader")(GL_COMPUTE_SHADER);
    EXT(SHADERSOURCE)("glShaderSource")(shader, 1, &source, nullptr);
    EXT(COMPILESHADER)("glCompileShader")(shader);
    GLint ok = 0;
    EXT(GETSHADERIV)("glGetShaderiv")(shader, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[768]{};
        EXT(GETSHADERINFOLOG)("glGetShaderInfoLog")(shader, sizeof(log), nullptr, log);
        throw std::runtime_error(std::string("compute compile: ") + log);
    }
    const GLuint result = EXT(CREATEPROGRAM)("glCreateProgram")();
    EXT(ATTACHSHADER)("glAttachShader")(result, shader);
    EXT(LINKPROGRAM)("glLinkProgram")(result);
    EXT(GETPROGRAMIV)("glGetProgramiv")(result, GL_LINK_STATUS, &ok);
    require(ok, "compute link");
    EXT(DELETESHADER)("glDeleteShader")(shader);
    EXT(USEPROGRAM)("glUseProgram")(result);
    return result;
}

static void gl4_tessellation_boundary()
{
    GLint maximum = -1;
    glGetIntegerv(GL_MAX_PATCH_VERTICES, &maximum);
    require(glGetError() == GL_INVALID_ENUM && maximum == -1, "tessellation limit must be unavailable");
    require(!wgl_probe::valid_proc(wgl_probe::lookup("glPatchParameteri")) &&
            !wgl_probe::valid_proc(wgl_probe::lookup("glPatchParameterfv")), "unsupported patch entries");
    glDrawArrays(GL_PATCHES, 0, 3);
    require(glGetError() == GL_INVALID_ENUM, "unsupported patch topology");
    case_detail = "tessellation unavailable; no fabricated limit, topology or entry points";
}

static void gl4_compute()
{
    const GLuint compute = make_compute("#version 430 core\n"
        "layout(local_size_x=2,local_size_y=3) in; void main() {}");
    GLint dims[3]{};
    EXT(GETPROGRAMIV)("glGetProgramiv")(compute, GL_COMPUTE_WORK_GROUP_SIZE, dims);
    require(dims[0] == 2 && dims[1] == 3 && dims[2] == 1, "compute work group shape");
    GLint limit = 0;
    EXT(GETINTEGERI_V)("glGetIntegeri_v")(GL_MAX_COMPUTE_WORK_GROUP_COUNT, 0, &limit);
    const auto dispatch = EXT(DISPATCHCOMPUTE)("glDispatchCompute");
    dispatch(static_cast<GLuint>(limit) + 1, 1, 1);
    require(glGetError() == GL_INVALID_VALUE, "dispatch count validation");
    dispatch(0, 1, 1);
    dispatch(1, 1, 1);
    error_check("FL11 compute dispatch");
    const GLuint counts[] = {2, 1, 1};
    buffer(GL_DISPATCH_INDIRECT_BUFFER, counts, sizeof(counts));
    EXT(DISPATCHCOMPUTEINDIRECT)("glDispatchComputeIndirect")(0);
    error_check("indirect compute dispatch");
}

static void gl4_storage_buffers()
{
    const GLuint compute = make_compute("#version 430 core\nlayout(local_size_x=2) in;"
        "layout(std430,binding=1) readonly buffer Input {uint input_data[];};"
        "layout(std430,binding=3) writeonly buffer Output {uint output_data[];};"
        "void main(){uint k=gl_GlobalInvocationID.x;"
        "output_data[k]=input_data[k]*3u+gl_WorkGroupID.x;}");
    const GLuint source[] = {991, 5, 7, 11, 13, 992};
    const GLuint destination[] = {801, 0, 0, 0, 0, 802};
    const GLuint input = buffer(GL_SHADER_STORAGE_BUFFER, source, sizeof(source));
    const GLuint output = buffer(GL_SHADER_STORAGE_BUFFER, destination, sizeof(destination));
    const auto bind_range = EXT(BINDBUFFERRANGE)("glBindBufferRange");
    const GLuint block = EXT(GETPROGRAMRESOURCEINDEX)("glGetProgramResourceIndex")(compute, GL_SHADER_STORAGE_BLOCK, "Output");
    require(block != GL_INVALID_INDEX, "SSBO block index");
    EXT(SHADERSTORAGEBLOCKBINDING)("glShaderStorageBlockBinding")(compute, block, 2);
    bind_range(GL_SHADER_STORAGE_BUFFER, 1, input, sizeof(GLuint), 4*sizeof(GLuint));
    bind_range(GL_SHADER_STORAGE_BUFFER, 2, output, sizeof(GLuint), 4*sizeof(GLuint));
    EXT(DISPATCHCOMPUTE)("glDispatchCompute")(2, 1, 1);
    EXT(MEMORYBARRIER)("glMemoryBarrier")(GL_BUFFER_UPDATE_BARRIER_BIT);
    error_check("ranged SSBO dispatch");
    std::array<GLuint, 6> actual{};
    EXT(GETNAMEDBUFFERSUBDATA)("glGetNamedBufferSubData")(output, 0, sizeof(actual), actual.data());
    require(actual == std::array<GLuint, 6>{801, 15, 21, 34, 40, 802}, "SSBO values and range guards");
}

static void gl4_image_load_store()
{
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    EXT(TEXSTORAGE2D)("glTexStorage2D")(GL_TEXTURE_2D, 1, GL_R32UI, 2, 2);
    const auto bind_image = EXT(BINDIMAGETEXTURE)("glBindImageTexture");
    bind_image(0, texture, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    make_compute("#version 430 core\nlayout(local_size_x=2,local_size_y=2) in;"
        "layout(r32ui,binding=0) uniform writeonly uimage2D dst;"
        "void main(){uint x=gl_GlobalInvocationID.x;uint y=gl_GlobalInvocationID.y;"
        "imageStore(dst,ivec2(x,y),uvec4(7u+x+10u*y,0u,0u,0u));}");
    EXT(DISPATCHCOMPUTE)("glDispatchCompute")(1, 1, 1);
    EXT(MEMORYBARRIER)("glMemoryBarrier")(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
    error_check("image store");
    bind_image(0, texture, 0, GL_FALSE, 0, GL_READ_ONLY, GL_R32UI);
    make_compute("#version 430 core\nlayout(local_size_x=2,local_size_y=2) in;"
        "layout(r32ui,binding=0) uniform readonly uimage2D img;"
        "layout(std430,binding=1) writeonly buffer Readback {uint data[];};"
        "void main(){uint x=gl_GlobalInvocationID.x;uint y=gl_GlobalInvocationID.y;"
        "data[x+y*2u]=imageLoad(img,ivec2(x,y)).r;}");
    const GLuint output = buffer(GL_SHADER_STORAGE_BUFFER, nullptr, 4*sizeof(GLuint));
    EXT(BINDBUFFERBASE)("glBindBufferBase")(GL_SHADER_STORAGE_BUFFER, 1, output);
    EXT(DISPATCHCOMPUTE)("glDispatchCompute")(1, 1, 1);
    EXT(MEMORYBARRIER)("glMemoryBarrier")(GL_BUFFER_UPDATE_BARRIER_BIT);
    error_check("image load into SSBO");
    std::array<GLuint, 4> actual{}, texels{};
    EXT(GETNAMEDBUFFERSUBDATA)("glGetNamedBufferSubData")(output, 0, sizeof(actual), actual.data());
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, texels.data());
    require(actual == std::array<GLuint, 4>{7, 8, 17, 18} && texels == actual, "typed image and shader readback agree");
}

struct DebugProbe {
    GLenum source = 0, type = 0;
    GLuint id = 0, count = 0;
};

static void APIENTRY debug_capture(GLenum source, GLenum type, GLuint id, GLenum, GLsizei,
                                    const GLchar *, const void *cookie)
{
    auto &capture = *const_cast<DebugProbe *>(static_cast<const DebugProbe *>(cookie));
    capture.source = source;
    capture.type = type;
    capture.id = id;
    ++capture.count;
}

static void gl4_debug_output()
{
    const auto insert = EXT(DEBUGMESSAGEINSERT)("glDebugMessageInsert");
    const auto control = EXT(DEBUGMESSAGECONTROL)("glDebugMessageControl");
    const auto get_log = EXT(GETDEBUGMESSAGELOG)("glGetDebugMessageLog");
    const auto callback = EXT(DEBUGMESSAGECALLBACK)("glDebugMessageCallback");
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    EXT(PUSHDEBUGGROUP)("glPushDebugGroup")(GL_DEBUG_SOURCE_APPLICATION, 7, -1, "frame");
    const GLuint hidden = 13;
    control(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, GL_DONT_CARE, 1, &hidden, GL_FALSE);
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, hidden, GL_DEBUG_SEVERITY_NOTIFICATION, -1, "filtered");
    EXT(POPDEBUGGROUP)("glPopDebugGroup")();
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, hidden, GL_DEBUG_SEVERITY_NOTIFICATION, -1, "visible");
    std::array<GLenum, 3> types{};
    std::array<GLuint, 3> ids{};
    char messages[128]{};
    const auto count = get_log(3, sizeof(messages), nullptr, types.data(), ids.data(), nullptr, nullptr, messages);
    require(count == 3 && ids == std::array<GLuint, 3>{7, 7, 13} &&
            types == std::array<GLenum, 3>{GL_DEBUG_TYPE_PUSH_GROUP, GL_DEBUG_TYPE_POP_GROUP, GL_DEBUG_TYPE_MARKER},
            "debug group filtering and restored parent policy");
    require(!strcmp(messages, "frame") && !strcmp(messages + 6, "frame") && !strcmp(messages + 12, "visible"),
            "log message packing");
    DebugProbe capture;
    callback(debug_capture, &capture);
    void *cookie = nullptr;
    proc<void (APIENTRY *)(GLenum, void **)>("glGetPointerv")(GL_DEBUG_CALLBACK_USER_PARAM, &cookie);
    require(cookie == &capture, "debug callback user parameter");
    glEnable(0x7fff);
    require(glGetError() == GL_INVALID_ENUM && capture.count == 1 && capture.id == GL_INVALID_ENUM &&
            capture.source == GL_DEBUG_SOURCE_API && capture.type == GL_DEBUG_TYPE_ERROR,
            "synchronous API error callback");
    callback(nullptr, nullptr);

    GLuint named = 0;
    EXT(CREATEBUFFERS)("glCreateBuffers")(1, &named);
    EXT(OBJECTLABEL)("glObjectLabel")(GL_BUFFER, named, -1, "debug buffer");
    char label[32]{};
    EXT(GETOBJECTLABEL)("glGetObjectLabel")(GL_BUFFER, named, sizeof(label), nullptr, label);
    require(!strcmp(label, "debug buffer"), "buffer label");
    const auto sync = EXT(FENCESYNC)("glFenceSync")(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    require(sync, "labelable fence");
    EXT(OBJECTPTRLABEL)("glObjectPtrLabel")(sync, -1, "debug fence");
    EXT(GETOBJECTPTRLABEL)("glGetObjectPtrLabel")(sync, sizeof(label), nullptr, label);
    require(!strcmp(label, "debug fence"), "sync label");
    EXT(DELETESYNC)("glDeleteSync")(sync);
    error_check("debug output");
}

static void gl4_texture_view()
{
    GLuint texture = 0, view = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    EXT(TEXSTORAGE2D)("glTexStorage2D")(GL_TEXTURE_2D, 3, GL_RGBA8, 4, 4);
    const GLubyte green_pixels[] = {0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255, 0, 255};
    const GLubyte red_pixels[] = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
    glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, green_pixels);
    glGenTextures(1, &view);
    EXT(TEXTUREVIEW)("glTextureView")(view, GL_TEXTURE_2D, texture, GL_RGBA8, 1, 1, 0, 1);
    glBindTexture(GL_TEXTURE_2D, view);
    GLint level = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_VIEW_MIN_LEVEL, &level);
    require(level == 1, "view starts at parent mip one");
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    const float vertices[][4] = {
        {-1, -1, .5, .5}, {1, -1, .5, .5}, {-1, 1, .5, .5},
        {-1, 1, .5, .5}, {1, -1, .5, .5}, {1, 1, .5, .5},
    };
    GLuint vao = 0;
    EXT(GENVERTEXARRAYS)("glGenVertexArrays")(1, &vao);
    EXT(BINDVERTEXARRAY)("glBindVertexArray")(vao);
    buffer(GL_ARRAY_BUFFER, vertices, sizeof(vertices));
    const auto attribute = EXT(VERTEXATTRIBPOINTER)("glVertexAttribPointer");
    const auto enable = EXT(ENABLEVERTEXATTRIBARRAY)("glEnableVertexAttribArray");
    attribute(0, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), nullptr);
    attribute(1, 2, GL_FLOAT, GL_FALSE, sizeof(vertices[0]), reinterpret_cast<const void *>(2*sizeof(float)));
    enable(0);
    enable(1);
    program("layout(location=0) in vec2 pos;layout(location=1) in vec2 tc;"
            "out vec2 uv;void main(){gl_Position=vec4(pos,0.,1.);uv=tc;}",
            "in vec2 uv;uniform sampler2D tex;out vec4 c;void main(){c=texture(tex,uv);}");
    draw();
    solid(green);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexSubImage2D(GL_TEXTURE_2D, 1, 0, 0, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, red_pixels);
    glBindTexture(GL_TEXTURE_2D, view);
    draw();
    solid(red);
    glDeleteTextures(1, &texture);
    draw();
    solid(red);
    error_check("texture view cache and retained storage");
}

static void gl4_multi_draw_indirect()
{
    geometry(tri_xy, sizeof(tri_xy));
    program();
    glViewport(0, 0, N, N);
    clear_color(black);
    const GLuint arrays[][4] = {{0, 1, 0, 0}, {3, 1, 0, 0}};
    buffer(GL_DRAW_INDIRECT_BUFFER, arrays, sizeof(arrays));
    EXT(MULTIDRAWARRAYSINDIRECT)("glMultiDrawArraysIndirect")(GL_TRIANGLES, nullptr, 2, sizeof(arrays[0]));
    tri_image(green);

    const GLushort indices[] = {0, 1, 2};
    buffer(GL_ELEMENT_ARRAY_BUFFER, indices, sizeof(indices));
    const GLuint elements[][5] = {{0, 1, 0, 0, 0}, {3, 1, 0, 0, 0}};
    buffer(GL_DRAW_INDIRECT_BUFFER, elements, sizeof(elements));
    clear_color(black);
    EXT(MULTIDRAWELEMENTSINDIRECT)("glMultiDrawElementsIndirect")(
        GL_TRIANGLES, GL_UNSIGNED_SHORT, nullptr, 2, sizeof(elements[0]));
    tri_image(green);
    error_check("multi-draw indirect");
}

static void gl4_vertex_attrib_binding()
{
    GLuint vao = 0;
    EXT(GENVERTEXARRAYS)("glGenVertexArrays")(1, &vao);
    EXT(BINDVERTEXARRAY)("glBindVertexArray")(vao);
    const GLuint vertices = buffer(GL_ARRAY_BUFFER, tri_xy, sizeof(tri_xy));
    EXT(BINDVERTEXBUFFER)("glBindVertexBuffer")(3, vertices, 0, 2 * sizeof(float));
    EXT(VERTEXATTRIBFORMAT)("glVertexAttribFormat")(0, 2, GL_FLOAT, GL_FALSE, 0);
    EXT(VERTEXATTRIBBINDING)("glVertexAttribBinding")(0, 3);
    EXT(VERTEXBINDINGDIVISOR)("glVertexBindingDivisor")(3, 0);
    EXT(ENABLEVERTEXATTRIBARRAY)("glEnableVertexAttribArray")(0);
    program();
    glViewport(0, 0, N, N);
    clear_color(black);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    tri_image(green);
    error_check("vertex attribute binding");
}
