// Initial GLSL 330 subset lowers vec4 attribute copies and one smooth varying
// to the existing interpolated-color triangle backend.
HGLRC WINAPI create_attrib_context(HDC dc, HGLRC share, const int *attributes)
{
    int major = 1, minor = 0, profile = WGL_CONTEXT_CORE_PROFILE_BIT_ARB;
    for (auto p = attributes; p && *p; p += 2) {
        switch (*p) {
        case WGL_CONTEXT_MAJOR_VERSION_ARB: major = p[1]; break;
        case WGL_CONTEXT_MINOR_VERSION_ARB: minor = p[1]; break;
        case WGL_CONTEXT_PROFILE_MASK_ARB: profile = p[1]; break;
        case WGL_CONTEXT_FLAGS_ARB: if (!p[1]) break; [[fallthrough]];
        default: SetLastError(ERROR_INVALID_PARAMETER); return nullptr;
        }
    }
    if (share || creating_core) { SetLastError(ERROR_NOT_SUPPORTED); return nullptr; }
    if (major != 3 || minor != 3) { SetLastError(ERROR_INVALID_VERSION_ARB); return nullptr; }
    if (profile != WGL_CONTEXT_CORE_PROFILE_BIT_ARB) {
        SetLastError(ERROR_INVALID_PROFILE_ARB); return nullptr;
    }
    auto create = reinterpret_cast<decltype(&wglCreateContext)>(
        GetProcAddress(GetModuleHandleW(L"opengl32.dll"), "wglCreateContext"));
    if (!create) return nullptr;
    creating_core = true;
    HGLRC result = create(dc);
    creating_core = false;
    return result;
}

GLuint APIENTRY coreCreateShader(GLenum stage)
{
    if (stage != GL_VERTEX_SHADER && stage != GL_FRAGMENT_SHADER) {
        set_error(GL_INVALID_ENUM); return 0;
    }
    auto &s = current->programmable;
    GLuint id = s.next++;
    s.shaders[id].stage = stage;
    return id;
}
void APIENTRY coreShaderSource(GLuint id, GLsizei count, const GLchar *const *parts, const GLint *lengths)
{
    auto &s = current->programmable;
    if (!s.shaders.count(id) || count < 0 || !parts) { set_error(GL_INVALID_VALUE); return; }
    std::string source;
    for (int i = 0; i < count; ++i) {
        if (!parts[i]) { set_error(GL_INVALID_VALUE); return; }
        source.append(parts[i], lengths && lengths[i] >= 0 ? size_t(lengths[i]) : strlen(parts[i]));
    }
    s.shaders[id].source = std::move(source);
}
bool compile_core(CoreShader &shader)
{
    std::string tokens;
    for (char c : shader.source) {
        bool punctuation = strchr("#(){};=", c) != nullptr;
        if (punctuation) tokens += ' ';
        tokens += c;
        if (punctuation) tokens += ' ';
    }
    std::istringstream input(tokens);
    std::string token;
    auto take = [&](const char *expected) { return (input >> token) && token == expected; };
    if (!take("#") || !take("version") || !take("330")) return false;
    input >> token;
    if (token == "core") input >> token;
    std::map<std::string,int> inputs;
    std::string output, varying;
    while (token != "void") {
        if (token == "layout" && shader.stage == GL_VERTEX_SHADER) {
            int location;
            std::string name;
            if (!take("(") || !take("location") || !take("=") || !(input >> location) ||
                location < 0 || location >= 16 || !take(")") || !take("in") ||
                !take("vec4") || !(input >> name) || !take(";")) return false;
            inputs[name] = location;
        } else if (token == "out" || (token == "in" && shader.stage == GL_FRAGMENT_SHADER)) {
            auto &name = token == "out" ? output : varying;
            if (!take("vec4") || !(input >> name) || !take(";")) return false;
        } else return false;
        if (!(input >> token)) return false;
    }
    if (!take("main") || !take("(") || !take(")") || !take("{")) return false;
    shader.position = shader.color = -1;
    bool fragment_result = false;
    while (input >> token && token != "}") {
        std::string lhs = token, rhs;
        if (!take("=") || !(input >> rhs) || !take(";")) return false;
        if (shader.stage == GL_VERTEX_SHADER && inputs.count(rhs)) {
            if (lhs == "gl_Position") shader.position = inputs[rhs];
            else if (lhs == output) shader.color = inputs[rhs];
            else return false;
        } else if (shader.stage == GL_FRAGMENT_SHADER && lhs == output && rhs == varying)
            fragment_result = true;
        else return false;
    }
    if (token != "}" || (input >> token)) return false;
    shader.varying = shader.stage == GL_VERTEX_SHADER ? output : varying;
    return shader.stage == GL_VERTEX_SHADER ? shader.position >= 0 && shader.color >= 0 : fragment_result;
}
void APIENTRY coreCompileShader(GLuint id)
{
    auto &s = current->programmable;
    if (!s.shaders.count(id)) { set_error(GL_INVALID_VALUE); return; }
    s.shaders[id].compiled = compile_core(s.shaders[id]);
}
void APIENTRY coreGetShaderiv(GLuint id, GLenum name, GLint *out)
{
    auto &s = current->programmable;
    if (!s.shaders.count(id)) { set_error(GL_INVALID_VALUE); return; }
    if (name == GL_COMPILE_STATUS) *out = s.shaders[id].compiled;
    else set_error(GL_INVALID_ENUM);
}
GLuint APIENTRY coreCreateProgram()
{
    auto &s = current->programmable;
    GLuint id = s.next++;
    s.programs.emplace(id, CoreProgram{});
    return id;
}
void APIENTRY coreAttachShader(GLuint program, GLuint shader)
{
    auto &s = current->programmable;
    if (!s.programs.count(program) || !s.shaders.count(shader)) { set_error(GL_INVALID_VALUE); return; }
    auto &p = s.programs[program];
    (s.shaders[shader].stage == GL_VERTEX_SHADER ? p.vertex : p.fragment) = shader;
}
void APIENTRY coreLinkProgram(GLuint id)
{
    auto &s = current->programmable;
    if (!s.programs.count(id)) { set_error(GL_INVALID_VALUE); return; }
    auto &p = s.programs[id];
    p.linked = p.vertex && p.fragment && s.shaders[p.vertex].compiled && s.shaders[p.fragment].compiled &&
               s.shaders[p.vertex].varying == s.shaders[p.fragment].varying;
    if (p.linked) {
        p.position = s.shaders[p.vertex].position;
        p.color = s.shaders[p.vertex].color;
    }
}
void APIENTRY coreGetProgramiv(GLuint id, GLenum name, GLint *out)
{
    auto &s = current->programmable;
    if (!s.programs.count(id)) { set_error(GL_INVALID_VALUE); return; }
    if (name == GL_LINK_STATUS) *out = s.programs[id].linked;
    else set_error(GL_INVALID_ENUM);
}
void APIENTRY coreUseProgram(GLuint id)
{
    auto &s = current->programmable;
    if (id && (!s.programs.count(id) || !s.programs[id].linked)) { set_error(GL_INVALID_OPERATION); return; }
    s.program = id;
}
template<class Objects>
void core_names(Objects &objects, GLsizei count, GLuint *names)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    for (int i = 0; i < count; ++i) {
        names[i] = current->programmable.next++;
        objects.try_emplace(names[i]);
    }
}
void APIENTRY coreGenVertexArrays(GLsizei n, GLuint *ids) { core_names(current->programmable.arrays,n,ids); }
void APIENTRY coreGenBuffers(GLsizei n, GLuint *ids) { core_names(current->programmable.buffers,n,ids); }
void APIENTRY coreBindVertexArray(GLuint id)
{
    auto &s = current->programmable;
    if (id && !s.arrays.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    s.vao = id;
}
void APIENTRY coreBindBuffer(GLenum target, GLuint id)
{
    auto &s = current->programmable;
    if (target != GL_ARRAY_BUFFER) { set_error(GL_INVALID_ENUM); return; }
    if (id && !s.buffers.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    s.buffer = id;
}
void APIENTRY coreBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum)
{
    auto &s = current->programmable;
    if (target != GL_ARRAY_BUFFER) { set_error(GL_INVALID_ENUM); return; }
    if (!s.buffer) { set_error(GL_INVALID_OPERATION); return; }
    if (size < 0) { set_error(GL_INVALID_VALUE); return; }
    if (size > 64*1024*1024) { set_error(GL_OUT_OF_MEMORY); return; }
    auto &bytes = s.buffers[s.buffer];
    bytes.resize(size);
    if (data && size) memcpy(bytes.data(),data,size);
}
void APIENTRY coreVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean, GLsizei stride, const void *offset)
{
    auto &s = current->programmable;
    if (!s.buffer || !s.vao) { set_error(GL_INVALID_OPERATION); return; }
    if (index >= 16 || size < 1 || size > 4 || stride < 0) { set_error(GL_INVALID_VALUE); return; }
    if (type != GL_FLOAT) { set_error(GL_INVALID_ENUM); return; }
    auto &a = s.arrays[s.vao][index];
    a = {s.buffer, size, stride ? size_t(stride) : size*sizeof(float), size_t(offset), a.enabled};
}
void APIENTRY coreEnableVertexAttribArray(GLuint index)
{
    auto &s = current->programmable;
    if (!s.vao || index >= 16) { set_error(GL_INVALID_OPERATION); return; }
    s.arrays[s.vao][index].enabled = true;
}
void draw_core(GLenum mode, GLint first, GLsizei count)
{
    auto &s = current->programmable;
    if (!count) return;
    if (!s.vao || !s.program || !s.programs[s.program].linked || mode != GL_TRIANGLES) {
        set_error(GL_INVALID_OPERATION); return;
    }
    auto &p = s.programs[s.program];
    auto &attributes = s.arrays[s.vao];
    for (int index : {p.position, p.color}) {
        auto &a = attributes[index];
        auto bytes = a.buffer ? s.buffers[a.buffer].size() : 0;
        size_t width = a.components * sizeof(float);
        if (!a.enabled || a.offset > bytes || width > bytes-a.offset || !a.stride ||
            size_t(first)+size_t(count)-1 > (bytes-a.offset-width)/a.stride) {
            set_error(GL_INVALID_OPERATION); return;
        }
    }
    submit_array_draw(mode, count, array_vertex | array_color, [&](GLsizei i) {
        ArrayVertex vertex{};
        auto fetch = [&](int index, float *out) {
            auto &a = attributes[index];
            out[3] = 1;
            memcpy(out, s.buffers[a.buffer].data()+a.offset+(size_t(first)+i)*a.stride, a.components*sizeof(float));
        };
        fetch(p.position, vertex.position);
        fetch(p.color, vertex.color);
        return vertex;
    });
}
