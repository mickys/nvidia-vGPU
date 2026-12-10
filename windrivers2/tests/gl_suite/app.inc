static void app_mapped_vertices()
{
    const GLfloat initial[] = {17, 18, 0, 0, 0, 0, 0, 0, 19, 20};
    GLuint vao = 0;
    EXT(GENVERTEXARRAYS)("glGenVertexArrays")(1, &vao);
    EXT(BINDVERTEXARRAY)("glBindVertexArray")(vao);
    const auto vertices = buffer(GL_ARRAY_BUFFER, initial, sizeof(initial));
    constexpr GLintptr position = 2 * sizeof(GLfloat);
    const auto map = EXT(MAPBUFFERRANGE)("glMapBufferRange");
    const auto pointer = EXT(GETBUFFERPOINTERV)("glGetBufferPointerv");
    const auto flush = EXT(FLUSHMAPPEDBUFFERRANGE)("glFlushMappedBufferRange");
    const auto unmap = EXT(UNMAPBUFFER)("glUnmapBuffer");
    auto *mapped = static_cast<GLfloat *>(map(GL_ARRAY_BUFFER, sizeof(GLfloat),
        sizeof(initial) - 2 * sizeof(GLfloat), GL_MAP_WRITE_BIT | GL_MAP_FLUSH_EXPLICIT_BIT));
    require(mapped, "map write range");
    GLint alignment = 0;
    glGetIntegerv(GL_MIN_MAP_BUFFER_ALIGNMENT, &alignment);
    require(alignment >= 64 && (reinterpret_cast<uintptr_t>(mapped) - sizeof(GLfloat)) % alignment == 0,
            "map alignment relative to the store");
    void *queried = nullptr;
    pointer(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &queried);
    require(queried == mapped, "bound buffer map pointer");
    mapped[0] = 77;
    memcpy(mapped + 1, tri_xy, sizeof(tri_xy));
    mapped[7] = 88;
    flush(GL_ARRAY_BUFFER, sizeof(GLfloat), sizeof(tri_xy));
    mapped[1] = -9;
    require(unmap(GL_ARRAY_BUFFER) == GL_TRUE, "unmap");
    pointer(GL_ARRAY_BUFFER, GL_BUFFER_MAP_POINTER, &queried);
    require(!queried, "unmap clears the pointer");
    const auto *actual = static_cast<const GLfloat *>(map(GL_ARRAY_BUFFER, 0, sizeof(initial), GL_MAP_READ_BIT));
    require(actual && actual[0] == 17 && actual[1] == 18 && actual[8] == 19 && actual[9] == 20 &&
            !memcmp(actual + 2, tri_xy, sizeof(tri_xy)), "only explicitly flushed bytes were published");
    require(unmap(GL_ARRAY_BUFFER) == GL_TRUE, "unmap read range");
    EXT(BINDVERTEXBUFFER)("glBindVertexBuffer")(3, vertices, position, 2 * sizeof(GLfloat));
    EXT(VERTEXATTRIBFORMAT)("glVertexAttribFormat")(0, 2, GL_FLOAT, GL_FALSE, 0);
    EXT(VERTEXATTRIBBINDING)("glVertexAttribBinding")(0, 3);
    EXT(ENABLEVERTEXATTRIBARRAY)("glEnableVertexAttribArray")(0);
    program();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    tri_image(green);
    case_detail = "explicit flush snapshot, range guards, pointer and bound vertex fetch";
}

static void app_integer_vertices()
{
    GLuint vao = 0;
    EXT(GENVERTEXARRAYS)("glGenVertexArrays")(1, &vao);
    EXT(BINDVERTEXARRAY)("glBindVertexArray")(vao);
    const GLshort padded[] = {71, -1, -1, 1, -1, 0, 1};
    const GLuint vertices = buffer(GL_ARRAY_BUFFER, padded, sizeof(padded));
    const auto offset = reinterpret_cast<const void *>(sizeof(GLshort));
    EXT(VERTEXATTRIBIPOINTER)("glVertexAttribIPointer")(0, 2, GL_SHORT, 0, offset);
    void *queried = nullptr;
    EXT(GETVERTEXATTRIBPOINTERV)("glGetVertexAttribPointerv")(0, GL_VERTEX_ATTRIB_ARRAY_POINTER, &queried);
    require(queried == offset, "integer pointer query");
    EXT(ENABLEVERTEXATTRIBARRAY)("glEnableVertexAttribArray")(0);
    GLint integer = 0, type = 0;
    const auto query = EXT(GETVERTEXATTRIBIV)("glGetVertexAttribiv");
    query(0, GL_VERTEX_ATTRIB_ARRAY_INTEGER, &integer);
    query(0, GL_VERTEX_ATTRIB_ARRAY_TYPE, &type);
    require(integer && type == GL_SHORT, "integer attribute state");
    program("layout(location=0) in ivec2 pos;void main(){gl_Position=vec4(vec2(pos),0.,1.);}");
    glDrawArrays(GL_TRIANGLES, 0, 3);
    capture();
    pixel(N / 2, N / 2, green);
    pixel(5, N - 5, black);

    clear_color(black);
    EXT(BINDVERTEXBUFFER)("glBindVertexBuffer")(4, vertices, sizeof(GLshort), 2 * sizeof(GLshort));
    EXT(VERTEXATTRIBIFORMAT)("glVertexAttribIFormat")(0, 2, GL_SHORT, 0);
    EXT(VERTEXATTRIBBINDING)("glVertexAttribBinding")(0, 4);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    capture();
    pixel(N / 2, N / 2, green);

    clear_color(black);
    const GLbyte normalized[] = {-128, -128, 127, -128, 0, 127};
    const auto packed = buffer(GL_ARRAY_BUFFER, normalized, sizeof(normalized));
    EXT(BINDVERTEXBUFFER)("glBindVertexBuffer")(4, packed, 0, 2 * sizeof(GLbyte));
    EXT(VERTEXATTRIBFORMAT)("glVertexAttribFormat")(0, 2, GL_BYTE, GL_TRUE, 0);
    program();
    glDrawArrays(GL_TRIANGLES, 0, 3);
    capture();
    pixel(N / 2, N / 2, green);
    pixel(5, N - 5, black);
    case_detail = "integer pointer, split integer format and normalized byte format render correctly";
}

static void app_sync_ordering()
{
    geometry();
    program();
    draw();
    const auto fence = EXT(FENCESYNC)("glFenceSync")(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    const auto is_sync = EXT(ISSYNC)("glIsSync");
    require(fence && is_sync(fence), "live sync object");
    const auto server = EXT(WAITSYNC)("glWaitSync");
    server(fence, 0, 0);
    require(glGetError() == GL_INVALID_VALUE, "wait requires TIMEOUT_IGNORED");
    server(fence, 0, GL_TIMEOUT_IGNORED);
    error_check("server wait");
    const auto status = EXT(CLIENTWAITSYNC)("glClientWaitSync")(fence, GL_SYNC_FLUSH_COMMANDS_BIT, 2500000000ULL);
    require(status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED, "client wait completes");
    GLint value = 0;
    GLsizei written = 0;
    EXT(GETSYNCIV)("glGetSynciv")(fence, GL_SYNC_STATUS, 1, &written, &value);
    require(written == 1 && value == GL_SIGNALED, "signaled fence query");
    EXT(DELETESYNC)("glDeleteSync")(fence);
    require(!is_sync(fence), "released fence");
    solid(green);
    case_detail = "D3D11 event, server ordering, bounded client wait and readback";
}

static void app_depth_attachment(GLenum format)
{
    GLuint rb = 0;
    EXT(GENRENDERBUFFERS)("glGenRenderbuffers")(1, &rb);
    EXT(BINDRENDERBUFFER)("glBindRenderbuffer")(GL_RENDERBUFFER, rb);
    EXT(RENDERBUFFERSTORAGE)("glRenderbufferStorage")(GL_RENDERBUFFER, format, N, N);
    EXT(FRAMEBUFFERRENDERBUFFER)("glFramebufferRenderbuffer")(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb);
    require(EXT(CHECKFRAMEBUFFERSTATUS)("glCheckFramebufferStatus")(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE,
            "depth framebuffer complete");
}

static void app_framebuffer_blit_discard()
{
    const auto source = fbo(1);
    app_depth_attachment(GL_DEPTH_COMPONENT16);
    clear_color(red);
    glClearDepth(.25);
    glClear(GL_DEPTH_BUFFER_BIT);
    fbo(2);
    app_depth_attachment(GL_DEPTH_COMPONENT16);
    clear_color(black);
    glClearDepth(.75);
    glClear(GL_DEPTH_BUFFER_BIT);
    EXT(BINDFRAMEBUFFER)("glBindFramebuffer")(GL_READ_FRAMEBUFFER, source);
    EXT(BLITFRAMEBUFFER)("glBlitFramebuffer")(0, 0, N, N, 0, 0, N, N,
        GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT, GL_NEAREST);
    error_check("whole depth and color blit");

    const GLenum secondary = GL_COLOR_ATTACHMENT1;
    const auto sub = EXT(INVALIDATESUBFRAMEBUFFER)("glInvalidateSubFramebuffer");
    sub(GL_DRAW_FRAMEBUFFER, 1, &secondary, -4, 8, 24, 16);
    const GLenum absent = GL_STENCIL_ATTACHMENT;
    EXT(INVALIDATEFRAMEBUFFER)("glInvalidateFramebuffer")(GL_DRAW_FRAMEBUFFER, 1, &absent);
    const GLenum invalid = GL_COLOR_ATTACHMENT31;
    EXT(INVALIDATEFRAMEBUFFER)("glInvalidateFramebuffer")(GL_DRAW_FRAMEBUFFER, 1, &invalid);
    require(glGetError() == GL_INVALID_OPERATION, "oversized attachment index");
    GLint dest = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &dest);
    EXT(INVALIDATENAMEDFRAMEBUFFERSUBDATA)("glInvalidateNamedFramebufferSubData")(
        dest, 1, &secondary, -4, 8, 24, 16);
    EXT(INVALIDATENAMEDFRAMEBUFFERDATA)("glInvalidateNamedFramebufferData")(dest, 1, &secondary);
    EXT(BINDFRAMEBUFFER)("glBindFramebuffer")(GL_READ_FRAMEBUFFER, dest);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    solid(red);

    geometry();
    program();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    draw();
    solid(red);
    glClearDepth(.75);
    glClear(GL_DEPTH_BUFFER_BIT);
    draw();
    solid(green);
    case_detail = "color and depth blit preserve draw order, discard leaves other attachments intact";
}

static void app_internalformat()
{
    const auto query = EXT(GETINTERNALFORMATIV)("glGetInternalformativ");
    const auto wide = EXT(GETINTERNALFORMATI64V)("glGetInternalformati64v");
    GLint result = -1;
    query(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, GL_INTERNALFORMAT_DEPTH_SIZE, 1, &result);
    require(result == 16, "D16 renderbuffer precision");
    query(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, GL_NUM_SAMPLE_COUNTS, 1, &result);
    require(result == 0, "no multisample renderbuffer allocation");
    result = -1;
    query(GL_RENDERBUFFER, GL_DEPTH_COMPONENT16, GL_SAMPLES, 1, &result);
    require(result == -1, "empty positive sample count list");
    query(GL_TEXTURE_2D, GL_RGBA8, GL_FRAMEBUFFER_RENDERABLE, 1, &result);
    require(result == GL_FULL_SUPPORT, "RGBA8 framebuffer format");
    query(GL_TEXTURE_2D, GL_R32UI, GL_INTERNALFORMAT_RED_TYPE, 1, &result);
    require(result == GL_UNSIGNED_INT, "R32UI component type");
    query(GL_TEXTURE_2D_MULTISAMPLE, GL_RGBA8, GL_INTERNALFORMAT_SUPPORTED, 1, &result);
    require(result == GL_FALSE, "unavailable multisample texture target");
    GLint64 combined = 0;
    wide(GL_TEXTURE_2D_ARRAY, GL_RGBA8, GL_MAX_COMBINED_DIMENSIONS, 1, &combined);
    GLint size = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &size);
    require(combined == GLint64(size) * size * 256, "array dimensions use 64-bit results");
    GLuint framebuffer = 0;
    EXT(GENFRAMEBUFFERS)("glGenFramebuffers")(1, &framebuffer);
    EXT(BINDFRAMEBUFFER)("glBindFramebuffer")(GL_FRAMEBUFFER, framebuffer);
    const auto set = EXT(FRAMEBUFFERPARAMETERI)("glFramebufferParameteri");
    set(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_WIDTH, N);
    set(GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_HEIGHT, N);
    EXT(GETFRAMEBUFFERPARAMETERIV)("glGetFramebufferParameteriv")(
        GL_FRAMEBUFFER, GL_FRAMEBUFFER_DEFAULT_WIDTH, &result);
    require(result == N && EXT(CHECKFRAMEBUFFERSTATUS)("glCheckFramebufferStatus")(GL_FRAMEBUFFER) ==
            GL_FRAMEBUFFER_COMPLETE, "attachment-free framebuffer dimensions");

    fbo(1);
    app_depth_attachment(GL_DEPTH_COMPONENT16);
    EXT(RENDERBUFFERSTORAGEMULTISAMPLE)("glRenderbufferStorageMultisample")(
        GL_RENDERBUFFER, 0, GL_DEPTH_COMPONENT16, N, N);
    EXT(GETRENDERBUFFERPARAMETERIV)("glGetRenderbufferParameteriv")(
        GL_RENDERBUFFER, GL_RENDERBUFFER_DEPTH_SIZE, &result);
    require(result == 16, "allocated renderbuffer reports queried precision");
    clear_color(blue);
    solid(blue);
    case_detail = "capabilities match RGBA8 and D16 allocation and readback";
}

static void app_debug_error()
{
    const auto callback = EXT(DEBUGMESSAGECALLBACK)("glDebugMessageCallback");
    const auto control = EXT(DEBUGMESSAGECONTROL)("glDebugMessageControl");
    const auto insert = EXT(DEBUGMESSAGEINSERT)("glDebugMessageInsert");
    DebugProbe observed;
    const GLuint id = buffer(GL_ARRAY_BUFFER, nullptr, 16);
    EXT(OBJECTLABEL)("glObjectLabel")(GL_BUFFER, id, -1, "upload vertices");
    char label[32]{};
    EXT(GETOBJECTLABEL)("glGetObjectLabel")(GL_BUFFER, id, sizeof(label), nullptr, label);
    require(!strcmp(label, "upload vertices"), "labelled bound buffer");
    glEnable(GL_DEBUG_OUTPUT);
    glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS);
    callback(debug_capture, &observed);
    control(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR, GL_DEBUG_SEVERITY_HIGH, 0, nullptr, GL_FALSE);
    EXT(INVALIDATEFRAMEBUFFER)("glInvalidateFramebuffer")(GL_ARRAY_BUFFER, 0, nullptr);
    require(glGetError() == GL_INVALID_ENUM && observed.count == 0, "filter suppresses callback only");
    control(GL_DEBUG_SOURCE_API, GL_DEBUG_TYPE_ERROR, GL_DEBUG_SEVERITY_HIGH, 0, nullptr, GL_TRUE);
    EXT(INVALIDATEFRAMEBUFFER)("glInvalidateFramebuffer")(GL_ARRAY_BUFFER, 0, nullptr);
    require(observed.count == 1 && observed.id == GL_INVALID_ENUM &&
            observed.source == GL_DEBUG_SOURCE_API && observed.type == GL_DEBUG_TYPE_ERROR &&
            glGetError() == GL_INVALID_ENUM, "synchronous callback reported the API error");
    insert(GL_DEBUG_SOURCE_APPLICATION, GL_DEBUG_TYPE_MARKER, 73, GL_DEBUG_SEVERITY_NOTIFICATION, -1, "upload");
    require(observed.count == 2 && observed.id == 73, "application debug marker");
    callback(nullptr, nullptr);
    geometry();
    program();
    draw();
    solid(green);
    case_detail = "KHR_debug callback reports API error and insertion, with label round-trip";
}

static void app_uniform_buffer_range()
{
    geometry();
    const GLuint p = program(standard_vs,
        "layout(std140) uniform Paint{vec4 ink;};out vec4 c;void main(){c=ink;}");
    const auto block = EXT(GETUNIFORMBLOCKINDEX)("glGetUniformBlockIndex");
    const auto index = block(p, "Paint");
    require(index != GL_INVALID_INDEX && block(p, "Missing") == GL_INVALID_INDEX, "uniform block lookup");
    EXT(UNIFORMBLOCKBINDING)("glUniformBlockBinding")(p, index, 3);

    GLint alignment = 0;
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &alignment);
    require(alignment > 0, "positive uniform buffer alignment");
    const GLintptr offset = 16 * alignment;
    const GLfloat base_color[] = {1, 0, 0, 1};
    const GLfloat range_color[] = {0, 0, 1, 1};
    std::vector<GLubyte> bytes(offset + sizeof(range_color));
    memcpy(bytes.data(), base_color, sizeof(base_color));
    memcpy(bytes.data() + offset, range_color, sizeof(range_color));
    const auto id = buffer(GL_UNIFORM_BUFFER, bytes.data(), bytes.size());
    const auto range = EXT(BINDBUFFERRANGE)("glBindBufferRange");
    range(GL_UNIFORM_BUFFER, 3, id, offset, sizeof(range_color));
    const auto state = EXT(GETINTEGERI_V)("glGetIntegeri_v");
    GLint start = 0, size = 0, bound = 0;
    state(GL_UNIFORM_BUFFER_START, 3, &start);
    state(GL_UNIFORM_BUFFER_SIZE, 3, &size);
    state(GL_UNIFORM_BUFFER_BINDING, 3, &bound);
    require(start == offset && size == GLint(sizeof(range_color)) && bound == GLint(id),
            "indexed uniform buffer range state");
    if (alignment > 1) {
        range(GL_UNIFORM_BUFFER, 3, id, offset - 1, sizeof(range_color));
        require(glGetError() == GL_INVALID_VALUE, "unaligned bind rejected");
    }
    draw();
    solid(blue);
    EXT(BINDBUFFERBASE)("glBindBufferBase")(GL_UNIFORM_BUFFER, 3, id);
    draw();
    solid(red);
}

static void app_sampler_parameters()
{
    geometry();
    texture_object(GL_TEXTURE_2D);
    const GLubyte data[] = {255, 0, 0, 255, 255, 0, 0, 255};
    const GLubyte mip[] = {0, 255, 0, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, mip);

    GLuint sampler_id = 0;
    EXT(GENSAMPLERS)("glGenSamplers")(1, &sampler_id);
    const auto is_sampler = EXT(ISSAMPLER)("glIsSampler");
    require(is_sampler(sampler_id), "generated sampler exists");
    const auto set_iv = EXT(SAMPLERPARAMETERIV)("glSamplerParameteriv");
    const auto set_f = EXT(SAMPLERPARAMETERF)("glSamplerParameterf");
    const GLint nearest_mip = GL_NEAREST_MIPMAP_NEAREST;
    set_iv(sampler_id, GL_TEXTURE_MIN_FILTER, &nearest_mip);
    set_f(sampler_id, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    set_f(sampler_id, GL_TEXTURE_MIN_LOD, 1.0f);
    GLfloat lod = 0;
    EXT(GETSAMPLERPARAMETERFV)("glGetSamplerParameterfv")(sampler_id, GL_TEXTURE_MIN_LOD, &lod);
    require(lod == 1.0f, "sampler LOD query");

    const GLint signed_color[] = {-3, 5, INT32_MIN, INT32_MAX};
    const GLuint unsigned_color[] = {1, 2, 0x80000000u, UINT32_MAX};
    GLint signed_read[4]{};
    GLuint unsigned_read[4]{};
    EXT(SAMPLERPARAMETERIIV)("glSamplerParameterIiv")(sampler_id, GL_TEXTURE_BORDER_COLOR, signed_color);
    EXT(GETSAMPLERPARAMETERIIV)("glGetSamplerParameterIiv")(sampler_id, GL_TEXTURE_BORDER_COLOR, signed_read);
    EXT(SAMPLERPARAMETERIUIV)("glSamplerParameterIuiv")(sampler_id, GL_TEXTURE_BORDER_COLOR, unsigned_color);
    EXT(GETSAMPLERPARAMETERIUIV)("glGetSamplerParameterIuiv")(sampler_id, GL_TEXTURE_BORDER_COLOR, unsigned_read);
    require(!memcmp(signed_color, signed_read, sizeof(signed_color)) &&
            !memcmp(unsigned_color, unsigned_read, sizeof(unsigned_color)), "integer border round trip");

    const GLfloat border[] = {0, 0, 0, 0};
    EXT(SAMPLERPARAMETERFV)("glSamplerParameterfv")(sampler_id, GL_TEXTURE_BORDER_COLOR, border);
    EXT(BINDSAMPLER)("glBindSampler")(0, sampler_id);
    program(standard_vs, "uniform sampler2D t;out vec4 c;void main(){c=textureLod(t,vec2(.25),0.);}");
    draw();
    solid(green);
    EXT(DELETESAMPLERS)("glDeleteSamplers")(1, &sampler_id);
    require(!is_sampler(sampler_id), "deleted sampler");
    draw();
    solid(red);
}

static void app_instanced_divisor()
{
    geometry();
    const GLfloat colors[] = {1, 0, 0, 1, 0, 0, 1, 1};
    buffer(GL_ARRAY_BUFFER, colors, sizeof(colors));
    EXT(VERTEXATTRIBPOINTER)("glVertexAttribPointer")(1, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    EXT(ENABLEVERTEXATTRIBARRAY)("glEnableVertexAttribArray")(1);
    EXT(VERTEXATTRIBDIVISOR)("glVertexAttribDivisor")(1, 2);
    program("layout(location=0) in vec2 pos;layout(location=1) in vec4 color;"
            "out vec4 v;flat out int id;void main(){v=color;id=gl_InstanceID;"
            "gl_Position=vec4(pos.x*.25+float(id)-1.,pos.y,0.,1.);}",
            "in vec4 v;out vec4 c;void main(){c=v;}");
    EXT(DRAWARRAYSINSTANCED)("glDrawArraysInstanced")(GL_TRIANGLES, 0, 6, 3);
    capture();
    pixel(8, 64, red);
    pixel(64, 64, red);
    pixel(120, 64, blue);
    pixel(40, 64, black);

    // Instances 0 and 1 address the same color. Instance 2 advances the
    // attribute and overlays them in this second, centered draw.
    clear_color(black);
    program("layout(location=0) in vec2 pos;layout(location=1) in vec4 color;"
            "out vec4 v;void main(){v=color;gl_Position=vec4(pos,0.,1.);}",
            "in vec4 v;out vec4 c;void main(){c=v;}");
    const GLushort indices[] = {0, 1, 2, 3, 4, 5};
    buffer(GL_ELEMENT_ARRAY_BUFFER, indices, sizeof(indices));
    EXT(DRAWELEMENTSINSTANCED)("glDrawElementsInstanced")(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 3);
    solid(blue);
}

static void app_base_vertex()
{
    const GLfloat vertices[] = {0, 0, -1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, 1};
    geometry(vertices, sizeof(vertices));
    program();
    const auto base = EXT(DRAWELEMENTSBASEVERTEX)("glDrawElementsBaseVertex");
    const GLushort indices[] = {77, 0, 1, 2, 3, 4, 5};
    buffer(GL_ELEMENT_ARRAY_BUFFER, indices, sizeof(indices));
    base(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, reinterpret_cast<const void *>(sizeof(GLushort)), 1);
    solid(green);

    clear_color(black);
    const GLuint wrap[] = {UINT32_MAX, 0, 1, 2, 3, 4};
    buffer(GL_ELEMENT_ARRAY_BUFFER, wrap, sizeof(wrap));
    const GLsizei counts[] = {3, 3};
    const void *offsets[] = {nullptr, reinterpret_cast<const void *>(3 * sizeof(GLuint))};
    const GLint bases[] = {2, 2};
    EXT(MULTIDRAWELEMENTSBASEVERTEX)("glMultiDrawElementsBaseVertex")(
        GL_TRIANGLES, counts, GL_UNSIGNED_INT, offsets, 2, bases);
    solid(green);

    clear_color(black);
    const GLubyte negative[] = {2, 3, 4, 5, 6, 7};
    buffer(GL_ELEMENT_ARRAY_BUFFER, negative, sizeof(negative));
    base(GL_TRIANGLES, 6, GL_UNSIGNED_BYTE, nullptr, -1);
    solid(green);
}

static void app_query_counter()
{
    geometry();
    program();
    GLuint queries[4]{};
    EXT(GENQUERIES)("glGenQueries")(4, queries);
    const auto is_query = EXT(ISQUERY)("glIsQuery");
    require(!is_query(queries[0]), "generated query has no type before first use");
    const auto counter = EXT(QUERYCOUNTER)("glQueryCounter");
    const auto begin = EXT(BEGINQUERY)("glBeginQuery");
    const auto end = EXT(ENDQUERY)("glEndQuery");
    counter(queries[0], GL_TIMESTAMP);
    begin(GL_TIME_ELAPSED, queries[1]);
    begin(GL_SAMPLES_PASSED, queries[2]);
    draw();
    end(GL_SAMPLES_PASSED);
    end(GL_TIME_ELAPSED);
    counter(queries[3], GL_TIMESTAMP);

    require(is_query(queries[0]) && is_query(queries[1]) && is_query(queries[2]), "typed queries exist");
    GLuint samples = 0;
    EXT(GETQUERYOBJECTUIV)("glGetQueryObjectuiv")(queries[2], GL_QUERY_RESULT, &samples);
    require(samples == N * N, "full covered sample count");
    GLint64 elapsed = -1;
    EXT(GETQUERYOBJECTI64V)("glGetQueryObjecti64v")(queries[1], GL_QUERY_RESULT, &elapsed);
    require(elapsed >= 0, "elapsed nanoseconds");
    GLuint64 first = 0, last = 0;
    const auto get = EXT(GETQUERYOBJECTUI64V)("glGetQueryObjectui64v");
    get(queries[0], GL_QUERY_RESULT, &first);
    get(queries[3], GL_QUERY_RESULT, &last);
    require(first > 0 && last >= first, "ordered GPU timestamps");
    GLint available = 0, bits = 0;
    EXT(GETQUERYOBJECTIV)("glGetQueryObjectiv")(queries[3], GL_QUERY_RESULT_AVAILABLE, &available);
    EXT(GETQUERYIV)("glGetQueryiv")(GL_TIMESTAMP, GL_QUERY_COUNTER_BITS, &bits);
    require(available == GL_TRUE && bits >= 30, "completed timestamp is available");
    EXT(DELETEQUERIES)("glDeleteQueries")(4, queries);
    require(!is_query(queries[3]), "deleted query");
    solid(green);
}

static void app_unsigned_sampler()
{
    geometry();
    texture_object(GL_TEXTURE_2D);
    const GLuint values[] = {0xfedcba97u, 0xfedcba98u};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32UI, 2, 1, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, values);
    error_check("R32UI upload");
    program(standard_vs,
        "uniform usampler2D t;out vec4 c;void main(){"
        "uvec4 v=texelFetch(t,ivec2(1,0),0);"
        "if(v.x==0xfedcba98u && v.y==0u && v.z==0u && v.w==1u)"
        "c=vec4(0.,1.,0.,1.);else c=vec4(1.,0.,0.,1.);}");
    draw();
    solid(green);
    case_detail = "R32UI typed load distinguishes adjacent values above float precision";
}

static void app_signed_sampler()
{
    geometry();
    texture_object(GL_TEXTURE_2D);
    const GLbyte values[] = {-128, 127, -3, 4};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8I, 1, 1, 0, GL_RGBA_INTEGER, GL_BYTE, values);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    error_check("RGBA8I upload");
    program(standard_vs,
        "uniform isampler2D t;out vec4 c;void main(){"
        "ivec4 v=texelFetch(t,ivec2(0),0);"
        "if(v.x==-128 && v.y==127 && v.z==-3 && v.w==4)"
        "c=vec4(0.,1.,0.,1.);else c=vec4(1.,0.,0.,1.);}");
    draw();
    solid(green);
    program(standard_vs,
        "uniform isampler2D t;out vec4 c;void main(){c=vec4(texture(t,vec2(.5)))/127.;}");
    draw();
    solid({0, 255, 0, 8});
    case_detail = "RGBA8I preserves signed byte components through fetch and nearest texture sampling";
}

static void app_integer_texture_size()
{
    geometry();
    texture_object(GL_TEXTURE_2D_ARRAY);
    EXT(TEXIMAGE3D)("glTexImage3D")(GL_TEXTURE_2D_ARRAY, 1, GL_R32UI, 2, 1, 4, 0,
                                  GL_RED_INTEGER, GL_UNSIGNED_INT, nullptr);
    error_check("array mip allocation");
    program(standard_vs,
        "uniform usampler2DArray t;out vec4 c;void main(){c=vec4(textureSize(t,1),255.)/255.;}");
    draw();
    solid({2, 1, 4});
    case_detail = "textureSize returns mip extents and the unchanged array layer count";
}

static void app_integer_sampler_rejection()
{
    const auto create = EXT(CREATESHADER)("glCreateShader");
    const auto source = EXT(SHADERSOURCE)("glShaderSource");
    const auto compile = EXT(COMPILESHADER)("glCompileShader");
    const auto query = EXT(GETSHADERIV)("glGetShaderiv");
    const auto info = EXT(GETSHADERINFOLOG)("glGetShaderInfoLog");
    const auto reject = [&](const char *text, const char *diagnostic) {
        const GLuint shader = create(GL_FRAGMENT_SHADER);
        source(shader, 1, &text, nullptr);
        compile(shader);
        GLint status = GL_TRUE;
        query(shader, GL_COMPILE_STATUS, &status);
        char log[256]{};
        info(shader, sizeof(log), nullptr, log);
        EXT(DELETESHADER)("glDeleteShader")(shader);
        require(status == GL_FALSE && strstr(log, diagnostic), log);
    };
    reject("#version 330\nuniform isampler2DShadow t;out vec4 c;"
           "void main(){c=vec4(0.,0.,0.,1.);}", "integer shadow samplers");
    reject("#version 330\nuniform usamplerCube t;out vec4 c;"
           "void main(){c=vec4(texelFetch(t,ivec3(0),0));}", "no cube sampler overload");
    case_detail = "integer shadow declarations and cube texelFetch report specific diagnostics";
}

static void app_integer_sampler_dimensions()
{
    geometry();
    texture_object(GL_TEXTURE_1D);
    const GLint line[] = {7, -2147483647 - 1};
    glTexImage1D(GL_TEXTURE_1D, 0, GL_R32I, 2, 0, GL_RED_INTEGER, GL_INT, line);
    program(standard_vs,
        "uniform isampler1D t;out vec4 c;void main(){ivec4 v=texelFetch(t,1,0);"
        "if(v.x==-2147483648)c=vec4(0.,1.,0.,1.);else c=vec4(1.,0.,0.,1.);}");
    draw();
    solid(green);

    for (GLenum target : {GL_TEXTURE_3D, GL_TEXTURE_2D_ARRAY}) {
        texture_object(target);
        const GLuint slices[] = {11, 12};
        EXT(TEXIMAGE3D)("glTexImage3D")(target, 0, GL_R32UI, 1, 1, 2, 0,
                                      GL_RED_INTEGER, GL_UNSIGNED_INT, slices);
        glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        error_check("layered integer upload");
        program(standard_vs, target == GL_TEXTURE_3D ?
            "uniform usampler3D t;out vec4 c;void main(){uvec4 v=texture(t,vec3(.5,.5,.75));"
            "if(v.x==12u)c=vec4(0.,1.,0.,1.);else c=vec4(1.,0.,0.,1.);}" :
            "uniform usampler2DArray t;out vec4 c;void main(){uvec4 v=texelFetch(t,ivec3(0,0,1),0);"
            "if(v.x==12u)c=vec4(0.,1.,0.,1.);else c=vec4(1.,0.,0.,1.);}");
        draw();
        solid(green);
    }

    texture_object(GL_TEXTURE_CUBE_MAP);
    EXT(TEXSTORAGE2D)("glTexStorage2D")(GL_TEXTURE_CUBE_MAP, 2, GL_RGBA8UI, 2, 2);
    const GLubyte different[] = {17, 91, 207, 255};
    glTexSubImage2D(GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 1, 0, 0, 1, 1,
                    GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, different);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    error_check("integer cube mip upload");
    program(standard_vs,
        "uniform usamplerCube t;out vec4 c;void main(){c=vec4(textureLod(t,vec3(0.,0.,-1.),1.))/255.;}");
    draw();
    solid({17, 91, 207});
    case_detail = "1D, volume, array and cube lookups select the correct texel, slice, face and LOD";
}
