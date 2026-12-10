// Initial GLSL 330 subset lowers vec4 attribute copies and one smooth varying
// to the existing interpolated-color triangle backend.
#include "osvgpu_wgl_context.h"

bool display_dc(HDC dc);
bool valid_pixel_format(int index);
thread_local bool creating_wgl_context = false;

HGLRC create_context_variant(HDC dc, HGLRC share, osvgpu_wgl_context_choice choice)
{
    DWORD error = ERROR_SUCCESS;
    switch (choice) {
    case OSWGL_LEGACY: case OSWGL_CORE: case OSWGL_CORE_FORWARD:
    case OSWGL_CORE_DEBUG: case OSWGL_CORE_FORWARD_DEBUG: break;
    case OSWGL_BAD_VERSION: error = ERROR_INVALID_VERSION_ARB; break;
    case OSWGL_BAD_PROFILE: error = ERROR_INVALID_PROFILE_ARB; break;
    case OSWGL_BAD_PARAMETER: error = ERROR_INVALID_PARAMETER; break;
    case OSWGL_BAD_PIXEL_FORMAT: error = ERROR_INVALID_PIXEL_FORMAT; break;
    }
    if (!error && !display_dc(dc)) error = ERROR_DC_NOT_FOUND;
    if (!error && !valid_pixel_format(GetPixelFormat(dc))) error = ERROR_INVALID_PIXEL_FORMAT;
    if (!error && (creating_wgl_context || in_surface_setup)) error = ERROR_BUSY;
    if (error) { SetLastError(error); return nullptr; }
    const auto gl = GetModuleHandleW(L"opengl32.dll");
    auto create = reinterpret_cast<decltype(&wglCreateContext)>(GetProcAddress(gl, "wglCreateContext"));
    if (!create) return nullptr;

    // opengl32 creates the public HGLRC and calls DrvCreateContext on this thread.
    creating_wgl_context = true;
    creating_core = choice != OSWGL_LEGACY;
    creating_forward_context = choice == OSWGL_CORE_FORWARD || choice == OSWGL_CORE_FORWARD_DEBUG;
    creating_debug_context = choice == OSWGL_CORE_DEBUG || choice == OSWGL_CORE_FORWARD_DEBUG;
    HGLRC result = create(dc);
    creating_debug_context = creating_forward_context = creating_core = creating_wgl_context = false;
    if (result && share) {
        const auto join = reinterpret_cast<decltype(&wglShareLists)>(GetProcAddress(gl, "wglShareLists"));
        const auto destroy = reinterpret_cast<decltype(&wglDeleteContext)>(GetProcAddress(gl, "wglDeleteContext"));
        if (!join || !destroy || !join(share, result)) {
            if (destroy) destroy(result);
            SetLastError(ERROR_INVALID_OPERATION);
            return nullptr;
        }
    }
    return result;
}

HGLRC WINAPI create_attrib_context(HDC dc, HGLRC share, const int *attributes)
{
    return create_context_variant(dc, share, osvgpu_choose_context(attributes));
}

HGLRC WINAPI create_experimental_context(HDC dc, HGLRC share, UINT flags)
{
    return create_context_variant(dc, share, osvgpu_choose_experimental_context(flags));
}

GLuint APIENTRY coreCreateShader(GLenum stage)
{
    if (stage != GL_VERTEX_SHADER && stage != GL_FRAGMENT_SHADER && stage != GL_COMPUTE_SHADER) {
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
    shader.log.clear();
    shader.active_inputs.clear();
    shader.input_types.fill(GL_FLOAT);
    std::string tokens;
    for (size_t i = 0; i < shader.source.size(); ++i) {
        if (shader.source.compare(i, 2, "//") == 0) {
            const auto end = shader.source.find_first_of("\r\n", i + 2);
            if (end == std::string::npos) break;
            tokens += ' ';
            i = end;
            continue;
        }
        if (shader.source.compare(i, 2, "/*") == 0) {
            const auto end = shader.source.find("*/", i + 2);
            if (end == std::string::npos) {
                shader.log = "Unterminated block comment.";
                return false;
            }
            tokens += ' ';
            i = end + 1;
            continue;
        }
        if (shader.source.compare(i, 2, "&&") == 0) {
            tokens += " && ";
            ++i;
            continue;
        }
        const char c = shader.source[i];
        const bool sign = c == '+' || c == '-';
        const bool exponent_sign = sign && i >= 2 &&
            (shader.source[i - 1] == 'e' || shader.source[i - 1] == 'E') &&
            ((shader.source[i - 2] >= '0' && shader.source[i - 2] <= '9') || shader.source[i - 2] == '.');
        const bool punctuation = strchr("#(){};=,*/", c) || (sign && !exponent_sign);
        if (punctuation) tokens += ' ';
        tokens += c;
        if (punctuation) tokens += ' ';
    }
    std::istringstream input(tokens);
    std::string token;
    const auto reject = [&] {
        shader.log = "Unsupported GLSL syntax near token '" + token.substr(0, 80) + "'.";
        return false;
    };
    auto take = [&](const char *expected) { return (input >> token) && token == expected; };
    const auto number = [&](float &value) {
        char sign = 0;
        input >> std::ws;
        if (input.peek() == '+' || input.peek() == '-') input >> sign;
        if (!(input >> value) || !std::isfinite(value)) return reject();
        if (sign == '-') value = -value;
        return true;
    };
    const auto vec4 = [&](std::array<float, 4> &value) {
        if (!take("(") || !number(value[0])) return reject();
        for (unsigned i = 1; i < value.size(); ++i)
            if (!take(",") || !number(value[i])) return reject();
        return take(")");
    };
    if (!take("#") || !take("version") || !take("330")) return reject();
    input >> token;
    if (token == "core") input >> token;
    std::map<std::string, std::pair<int, int>> inputs;
    std::string output, varying, uniform, block;
    std::map<std::string, unsigned> located_outputs;
    unsigned locations = 0;
    shader.outputs = {};
    shader.fragment_uniform.clear();
    shader.fragment_block.clear();
    shader.instance_transform = {};
    shader.instance_color = {};
    shader.instance_varying.clear();
    shader.texture_expression = {};
    std::string sampler, direction_uniform;
    GLenum integer_sampler = GL_NONE;
    GLenum sampler_target = GL_TEXTURE_2D;
    std::string instance_name;
    bool writes_instance = false;
    shader.position_zw = {0, 1};
    shader.varying_components = 0;
    shader.fragment_color = {};
    while (token != "void") {
        if (token == "layout" && shader.stage == GL_VERTEX_SHADER) {
            int location;
            std::string name;
            if (!take("(") || !take("location") || !take("=") || !(input >> location) ||
                location < 0 || location >= int(core_vertex_slots) || !take(")") || !take("in") ||
                !(input >> token)) return reject();
            GLenum type = GL_FLOAT;
            if (token.size() == 5 && (token.front() == 'i' || token.front() == 'u')) {
                type = token.front() == 'i' ? GL_INT : GL_UNSIGNED_INT;
                token.erase(0, 1);
            }
            if (token != "vec2" && token != "vec3" && token != "vec4") return reject();
            const int components = token.back() - '0';
            if (!(input >> name) || !take(";")) return reject();
            inputs[name] = {location, components};
            shader.input_types[location] = type;
        } else if (token == "layout" && shader.stage == GL_FRAGMENT_SHADER) {
            if (!take("(") || !(input >> token)) return reject();
            if (token == "location") {
                unsigned location;
                std::string name;
                if (!output.empty() || !take("=") || !(input >> location) || location >= core_color_slots ||
                    (locations & (1u << location)) || !take(")") || !take("out") || !take("vec4") ||
                    !(input >> name) || !take(";") || !located_outputs.emplace(name, location).second)
                    return reject();
                locations |= 1u << location;
            } else if (token == "std140" && uniform.empty()) {
                if (!take(")") || !take("uniform") || !(input >> block) || !take("{") ||
                    !take("vec4") || !(input >> uniform) || !take(";") || !take("}") || !take(";"))
                    return reject();
            } else return reject();
        } else if (token == "uniform" && shader.stage == GL_FRAGMENT_SHADER) {
            if (!(input >> token)) return reject();
            if (token == "vec4" && uniform.empty()) {
                if (!(input >> uniform)) return reject();
            } else if (token == "vec3" && direction_uniform.empty()) {
                if (!(input >> direction_uniform)) return reject();
            } else if (sampler.empty()) {
                const bool typed = token.compare(1, 7, "sampler") == 0 &&
                    (token.front() == 'i' || token.front() == 'u');
                const auto type = typed ? token.substr(1) : token;
                if (typed && type.find("Shadow") != std::string::npos) {
                    shader.log = "GLSL integer shadow samplers are unsupported.";
                    return false;
                }
                if (type == "sampler2D") sampler_target = GL_TEXTURE_2D;
                else if (type == "sampler2DArray") sampler_target = GL_TEXTURE_2D_ARRAY;
                else if (type == "samplerCube") sampler_target = GL_TEXTURE_CUBE_MAP;
                else if (typed && type == "sampler1D") sampler_target = GL_TEXTURE_1D;
                else if (typed && type == "sampler3D") sampler_target = GL_TEXTURE_3D;
                else return reject();
                if (typed) integer_sampler = token.front() == 'i' ? GL_INT : GL_UNSIGNED_INT;
                if (!(input >> sampler)) return reject();
            } else return reject();
            if (!take(";")) return reject();
        } else if (token == "flat" && instance_name.empty()) {
            if (!take(shader.stage == GL_VERTEX_SHADER ? "out" : "in") ||
                !take("int") || !(input >> instance_name) || !take(";")) return reject();
        } else if (token == "out" || (token == "in" && shader.stage == GL_FRAGMENT_SHADER)) {
            const bool output_declaration = token == "out";
            if (output_declaration && locations) return reject();
            auto &name = output_declaration ? output : varying;
            if (!(input >> token) || (token != "vec2" && token != "vec4")) return reject();
            if (output_declaration && shader.stage == GL_FRAGMENT_SHADER) {
                if (token != "vec4") return reject();
            } else shader.varying_components = token == "vec2" ? 2 : 4;
            if (!(input >> name) || !take(";")) return reject();
        } else return reject();
        if (!(input >> token)) return reject();
    }
    if (!take("main") || !take("(") || !take(")") || !take("{")) return reject();
    shader.position = shader.color = -1;
    bool fragment_result = false, constant_fragment = false;
    const auto integer = [&](int64_t &value, bool unsigned_value) {
        if (!(input >> token)) return false;
        const bool negative = token == "-";
        if ((negative || token == "+") && !(input >> token)) return false;
        if (unsigned_value && !token.empty() && (token.back() == 'u' || token.back() == 'U'))
            token.pop_back();
        if (token.empty() || token.front() < '0' || token.front() > '9') return false;
        char *end = nullptr;
        const auto magnitude = strtoull(token.c_str(), &end, 0);
        const uint64_t limit = unsigned_value ? UINT32_MAX : uint64_t(INT32_MAX) + negative;
        if (*end || magnitude > limit || (unsigned_value && negative)) return false;
        value = negative ? -int64_t(magnitude) : int64_t(magnitude);
        return true;
    };
    const auto signed_integer = [&](GLint &value) {
        int64_t parsed;
        if (!integer(parsed, false)) return false;
        value = static_cast<GLint>(parsed);
        return true;
    };
    const unsigned coordinate_count = sampler_target == GL_TEXTURE_1D ? 1 :
        sampler_target == GL_TEXTURE_2D ? 2 : 3;
    const unsigned size_count = sampler_target == GL_TEXTURE_CUBE_MAP ? 2 : coordinate_count;
    const auto texture_call = [&](CoreSampleMode mode, CoreTextureExpression &expression) {
        const bool fetch = mode == CoreSampleMode::texel;
        if (fetch && sampler_target == GL_TEXTURE_CUBE_MAP) {
            shader.log = "GLSL texelFetch has no cube sampler overload.";
            return false;
        }
        if (sampler.empty() || ((fetch || mode == CoreSampleMode::size) && !integer_sampler) ||
            !take("(") || !take(sampler.c_str()) || !take(",")) return reject();
        if (mode == CoreSampleMode::size) {
            if (!signed_integer(expression.level)) return reject();
        } else if (fetch) {
            if (coordinate_count == 1) {
                if (!signed_integer(expression.texel[0]) || !take(",")) return reject();
            } else {
                if (!take(coordinate_count == 2 ? "ivec2" : "ivec3") || !take("(") ||
                    !signed_integer(expression.texel[0]) || !(input >> token)) return reject();
                std::fill_n(expression.texel.begin() + 1, coordinate_count - 1, expression.texel[0]);
                if (token == ",") {
                    for (unsigned i = 1; i < coordinate_count; ++i) {
                        if (!signed_integer(expression.texel[i]) ||
                            !take(i + 1 == coordinate_count ? ")" : ",")) return reject();
                    }
                } else if (token != ")") return reject();
                if (!take(",")) return reject();
            }
            if (!signed_integer(expression.level)) return reject();
        } else {
            if (coordinate_count == 1) {
                if (!number(expression.s)) return reject();
            } else {
                if (!(input >> token)) return reject();
                if (sampler_target == GL_TEXTURE_CUBE_MAP && token == direction_uniform) {
                    expression.direction_uniform = direction_uniform;
                } else if (!integer_sampler && sampler_target == GL_TEXTURE_2D &&
                           mode == CoreSampleMode::implicit && token == varying && shader.varying_components == 2) {
                    expression.interpolated = true;
                } else {
                    if (token != (coordinate_count == 2 ? "vec2" : "vec3") ||
                        !take("(") || !number(expression.s) || !(input >> token)) return reject();
                    expression.t = expression.r = expression.s;
                    if (token == ",") {
                        if (!number(expression.t) ||
                            (coordinate_count == 3 && (!take(",") || !number(expression.r))) ||
                            !take(")")) return reject();
                    } else if (token != ")") return reject();
                }
            }
            if (mode == CoreSampleMode::lod && (!take(",") || !number(expression.lod))) return reject();
        }
        if (!take(")")) return reject();
        expression.target = sampler_target;
        expression.sampler = sampler;
        expression.integer_type = integer_sampler;
        expression.mode = mode;
        return true;
    };
    const auto integer_lookup = [&](const std::string &name, CoreTextureExpression &expression) {
        if (name == "texelFetch") return texture_call(CoreSampleMode::texel, expression);
        if (name == "texture") return texture_call(CoreSampleMode::implicit, expression);
        if (name == "textureLod") return texture_call(CoreSampleMode::lod, expression);
        return reject();
    };
    const auto color_tail = [&](std::array<float, 4> &value) {
        if (!number(value[0])) return reject();
        for (unsigned i = 1; i < value.size(); ++i)
            if (!take(",") || !number(value[i])) return reject();
        return take(")");
    };
    std::string integer_local;
    CoreTextureExpression integer_initializer;
    while (input >> token && token != "}") {
        std::string lhs = token, rhs;
        if (shader.stage == GL_FRAGMENT_SHADER && integer_sampler &&
            lhs == (integer_sampler == GL_INT ? "ivec4" : "uvec4")) {
            if (!integer_local.empty() || !(input >> integer_local) || !take("=") || !(input >> token))
                return reject();
            if (!integer_lookup(token, integer_initializer)) return false;
            if (!take(";")) return reject();
            continue;
        }
        if (shader.stage == GL_FRAGMENT_SHADER && lhs == "if" && !integer_local.empty()) {
            auto branch = integer_initializer;
            if (!take("(")) return reject();
            do {
                if (!(input >> token) || token.size() != integer_local.size() + 2 ||
                    token.compare(0, integer_local.size(), integer_local) || token[integer_local.size()] != '.')
                    return reject();
                const std::string components = "xyzw";
                const auto component = components.find(token.back());
                int64_t value;
                if (component == std::string::npos || !take("=") || !take("=") ||
                    !integer(value, integer_sampler == GL_UNSIGNED_INT) || !(input >> token))
                    return reject();
                branch.comparisons.push_back({static_cast<unsigned>(component), value});
            } while (token == "&&");
            if (token != ")" || !take(output.c_str()) || !take("=") || !take("vec4") ||
                !vec4(branch.matched) || !take(";") || !take("else") || !take(output.c_str()) ||
                !take("=") || !take("vec4") || !vec4(branch.unmatched) || !take(";")) return reject();
            shader.texture_expression = std::move(branch);
            fragment_result = constant_fragment = true;
            continue;
        }
        if (shader.stage == GL_FRAGMENT_SHADER && lhs == "if" && !instance_name.empty()) {
            float value = 0;
            auto &branch = shader.instance_color;
            if (!take("(") || !take(instance_name.c_str()) || !take("=") || !take("=") ||
                !number(value) || value != std::trunc(value) || value < INT_MIN ||
                double(value) > INT_MAX || !take(")") || !take(output.c_str()) ||
                !take("=") || !take("vec4") || !vec4(branch.matched) || !take(";") ||
                !take("else") || !take(output.c_str()) || !take("=") ||
                !take("vec4") || !vec4(branch.unmatched) || !take(";")) return reject();
            branch.value = static_cast<GLint>(value);
            branch.enabled = fragment_result = constant_fragment = true;
            continue;
        }
        if (!take("=") || !(input >> rhs)) return reject();
        if (shader.stage == GL_VERTEX_SHADER && lhs == instance_name && rhs == "gl_InstanceID") {
            writes_instance = true;
        } else if (shader.stage == GL_VERTEX_SHADER && lhs == "gl_Position" && rhs == "vec4") {
            if (!take("(") || !(input >> rhs)) return reject();
            shader.instance_transform = {};
            if (rhs.size() > 2 && rhs.compare(rhs.size() - 2, 2, ".x") == 0) {
                rhs.resize(rhs.size() - 2);
                auto &transform = shader.instance_transform;
                if (instance_name.empty() || !take("*") || !number(transform.x_scale) ||
                    !take("+") || !take("float") || !take("(") || !take(instance_name.c_str()) ||
                    !take(")") || !(input >> token) || (token != "+" && token != "-")) return reject();
                const bool negative = token == "-";
                if (!number(transform.x_bias) || !take(",") || !take((rhs + ".y").c_str())) return reject();
                if (negative) transform.x_bias = -transform.x_bias;
                transform.enabled = true;
            }
            const bool cast = rhs == "vec2" || rhs == "vec3" || rhs == "vec4";
            const int cast_components = cast ? rhs.back() - '0' : 0;
            if (cast && (!take("(") || !(input >> rhs))) return reject();
            if (!inputs.count(rhs)) return reject();
            const auto [location, components] = inputs[rhs];
            if (cast && (components != cast_components || !take(")"))) return reject();
            if (shader.input_types[location] != GL_FLOAT && !cast) return reject();
            if (cast_components == 4) {
                if (!take(")") || !take(";")) return reject();
                shader.position = location;
                shader.position_xy_only = false;
                continue;
            }
            if (components != 2 || !take(",") ||
                !number(shader.position_zw[0]) || !take(",") ||
                !number(shader.position_zw[1]) || !take(")")) return reject();
            shader.position = inputs[rhs].first;
            shader.position_xy_only = true;
        } else if (shader.stage == GL_VERTEX_SHADER && inputs.count(rhs)) {
            if (shader.input_types[inputs[rhs].first] != GL_FLOAT) return reject();
            if (lhs == "gl_Position" && inputs[rhs].second == 4) {
                shader.position = inputs[rhs].first;
                shader.position_zw = {0, 1};
                shader.position_xy_only = false;
                shader.instance_transform = {};
            } else if (lhs == output && inputs[rhs].second == shader.varying_components)
                shader.color = inputs[rhs].first;
            else return reject();
        } else if (shader.stage == GL_FRAGMENT_SHADER && located_outputs.count(lhs)) {
            const auto location = located_outputs.at(lhs);
            if (rhs != "vec4" || !vec4(shader.outputs.colors[location])) return reject();
            shader.outputs.mask |= 1u << location;
            fragment_result = constant_fragment = true;
        } else if (shader.stage == GL_FRAGMENT_SHADER && lhs == output) {
            shader.fragment_uniform.clear();
            shader.instance_color = {};
            shader.texture_expression = {};
            if (rhs == "vec4" && integer_sampler) {
                auto &expression = shader.texture_expression;
                if (!take("(")) return reject();
                input >> std::ws;
                if (std::isdigit(input.peek()) || input.peek() == '.' ||
                    input.peek() == '+' || input.peek() == '-') {
                    if (!color_tail(shader.fragment_color)) return reject();
                } else if (!(input >> token)) return reject();
                else if (token == "textureSize") {
                    if (!texture_call(CoreSampleMode::size, expression)) return false;
                    for (unsigned i = size_count; i < 4; ++i)
                        if (!take(",") || !number(expression.matched[i])) return reject();
                    if (!take(")")) return reject();
                } else {
                    if (token == integer_local) expression = integer_initializer;
                    else if (!integer_lookup(token, expression)) return false;
                    if (!take(")")) return reject();
                }
                input >> std::ws;
                if (expression.mode != CoreSampleMode::none && input.peek() == '/' &&
                    (!take("/") || !number(expression.divisor) || expression.divisor == 0)) return reject();
                constant_fragment = true;
            } else if (rhs == "vec4") {
                if (!vec4(shader.fragment_color)) return reject();
                constant_fragment = true;
            } else if (rhs == "texture" || rhs == "textureLod") {
                if (integer_sampler) {
                    shader.log = "GLSL integer texture lookups require an explicit vec4 conversion for a vec4 output.";
                    return false;
                }
                if (!texture_call(rhs == "texture" ? CoreSampleMode::implicit : CoreSampleMode::lod,
                                  shader.texture_expression)) return false;
                constant_fragment = !shader.texture_expression.interpolated;
            } else if (rhs == uniform) {
                shader.fragment_uniform = uniform;
                constant_fragment = true;
            } else if (rhs == varying) constant_fragment = false;
            else return reject();
            fragment_result = true;
        } else return reject();
        if (!take(";")) return reject();
    }
    if (token != "}" || (input >> token)) return reject();
    if (shader.stage == GL_VERTEX_SHADER && shader.instance_transform.enabled && !writes_instance) return reject();
    if (writes_instance || shader.instance_color.enabled) shader.instance_varying = instance_name;
    if (!shader.fragment_uniform.empty()) shader.fragment_block = block;
    shader.varying = shader.stage == GL_VERTEX_SHADER ? output : constant_fragment ? "" : varying;
    const bool has_result = shader.stage == GL_VERTEX_SHADER ?
        shader.position >= 0 && (output.empty() || shader.color >= 0) : fragment_result;
    if (has_result && shader.stage == GL_VERTEX_SHADER)
        for (const auto &entry : inputs)
            if (entry.second.first == shader.position || entry.second.first == shader.color)
                shader.active_inputs.emplace(entry.first, entry.second.first);
    if (!has_result) shader.log = "Shader must assign its declared output and vertex position.";
    return has_result;
}
bool compile_core_compute(CoreShader &shader);

void APIENTRY coreCompileShader(GLuint id)
{
    auto &s = current->programmable;
    if (!s.shaders.count(id)) { set_error(GL_INVALID_VALUE); return; }
    auto &shader = s.shaders.at(id);
    shader.compiled = shader.stage == GL_COMPUTE_SHADER ? compile_core_compute(shader) : compile_core(shader);
    if (!shader.compiled && !shader.log.empty())
        queue_core_debug(*current, GL_DEBUG_SOURCE_SHADER_COMPILER, GL_DEBUG_TYPE_ERROR,
                         id, GL_DEBUG_SEVERITY_HIGH, shader.log.data(), shader.log.size());
}
constexpr char core_link_log[] = "Link requires a compiled compute stage alone or matching compiled vertex and fragment stages.";

void copy_core_log(const char *log, GLsizei capacity, GLsizei *length, GLchar *out)
{
    if (capacity < 0) { set_error(GL_INVALID_VALUE); return; }
    const auto copied = capacity ? std::min<size_t>(strlen(log), capacity - 1) : 0;
    if (capacity && out) {
        memcpy(out, log, copied);
        out[copied] = 0;
    }
    if (length) *length = static_cast<GLsizei>(copied);
}

void APIENTRY coreGetShaderInfoLog(GLuint id, GLsizei capacity, GLsizei *length, GLchar *out)
{
    const auto &objects = current->programmable.shaders;
    const auto it = objects.find(id);
    if (it == objects.end()) { set_error(GL_INVALID_VALUE); return; }
    copy_core_log(it->second.log.c_str(),
                  capacity, length, out);
}

void APIENTRY coreGetShaderiv(GLuint id, GLenum name, GLint *out)
{
    auto &s = current->programmable;
    if (!s.shaders.count(id)) { set_error(GL_INVALID_VALUE); return; }
    if (name == GL_COMPILE_STATUS) *out = s.shaders[id].compiled;
    else if (name == GL_SHADER_TYPE) *out = s.shaders[id].stage;
    else if (name == GL_DELETE_STATUS) *out = s.shaders[id].delete_pending;
    else if (name == GL_SHADER_SOURCE_LENGTH)
        *out = s.shaders[id].source.empty() ? 0 : static_cast<GLint>(s.shaders[id].source.size() + 1);
    else if (name == GL_INFO_LOG_LENGTH)
        *out = s.shaders[id].log.empty() ? 0 : static_cast<GLint>(s.shaders[id].log.size() + 1);
    else set_error(GL_INVALID_ENUM);
}
GLuint APIENTRY coreCreateProgram()
{
    auto &s = current->programmable;
    GLuint id = s.next++;
    s.programs.emplace(id, CoreProgram{});
    return id;
}
void release_deleted_shader(GLuint shader)
{
    auto &state = current->programmable;
    const auto it = state.shaders.find(shader);
    if (it == state.shaders.end() || !it->second.delete_pending) return;
    for (const auto &entry : state.programs)
        if (entry.second.vertex == shader || entry.second.fragment == shader || entry.second.compute_shader == shader) return;
    state.shaders.erase(it);
    current->debug.labels.erase({GL_SHADER, shader});
}

void APIENTRY coreAttachShader(GLuint program, GLuint shader)
{
    auto &s = current->programmable;
    if (!s.programs.count(program) || !s.shaders.count(shader)) { set_error(GL_INVALID_VALUE); return; }
    auto &p = s.programs.at(program);
    const GLenum stage = s.shaders.at(shader).stage;
    auto &slot = stage == GL_VERTEX_SHADER ? p.vertex : stage == GL_FRAGMENT_SHADER ? p.fragment : p.compute_shader;
    if (slot) { set_error(GL_INVALID_OPERATION); return; }
    slot = shader;
}

void APIENTRY coreDetachShader(GLuint program, GLuint shader)
{
    auto &s = current->programmable;
    if (!s.programs.count(program) || !s.shaders.count(shader)) { set_error(GL_INVALID_VALUE); return; }
    auto &p = s.programs.at(program);
    const GLenum stage = s.shaders.at(shader).stage;
    auto &slot = stage == GL_VERTEX_SHADER ? p.vertex : stage == GL_FRAGMENT_SHADER ? p.fragment : p.compute_shader;
    if (slot != shader) { set_error(GL_INVALID_OPERATION); return; }
    slot = 0;
    release_deleted_shader(shader);
}

void APIENTRY coreDeleteShader(GLuint shader)
{
    if (!shader) return;
    auto &objects = current->programmable.shaders;
    const auto it = objects.find(shader);
    if (it == objects.end()) { set_error(GL_INVALID_VALUE); return; }
    it->second.delete_pending = true;
    release_deleted_shader(shader);
}

GLboolean APIENTRY coreIsShader(GLuint shader)
{
    return current->programmable.shaders.count(shader) ? GL_TRUE : GL_FALSE;
}

void release_deleted_program(GLuint id)
{
    auto &state = current->programmable;
    const auto it = state.programs.find(id);
    if (it == state.programs.end() || !it->second.delete_pending || state.program == id ||
        (state.default_feedback.active && state.default_feedback.program == id)) return;
    for (const auto &entry : state.feedback_objects)
        if (entry.second.active && entry.second.program == id) return;
    const GLuint vertex = it->second.vertex, fragment = it->second.fragment;
    const GLuint compute = it->second.compute_shader;
    state.programs.erase(it);
    current->debug.labels.erase({GL_PROGRAM, id});
    release_deleted_shader(vertex);
    release_deleted_shader(fragment);
    release_deleted_shader(compute);
}

void APIENTRY coreDeleteProgram(GLuint id)
{
    if (!id) return;
    auto &objects = current->programmable.programs;
    const auto it = objects.find(id);
    if (it == objects.end()) { set_error(GL_INVALID_VALUE); return; }
    it->second.delete_pending = true;
    release_deleted_program(id);
}

GLboolean APIENTRY coreIsProgram(GLuint id)
{
    return current->programmable.programs.count(id) ? GL_TRUE : GL_FALSE;
}

void APIENTRY coreLinkProgram(GLuint id)
{
    auto &s = current->programmable;
    if (!s.programs.count(id)) { set_error(GL_INVALID_VALUE); return; }
    auto &p = s.programs[id];
    if (s.feedback().active && s.feedback().program == id) { set_error(GL_INVALID_OPERATION); return; }
    p.link_attempted = true;
    p.compute.reset();
    if (p.compute_shader) {
        const auto &shader = s.shaders.at(p.compute_shader);
        p.linked = !p.vertex && !p.fragment && shader.compiled && shader.compute;
        if (p.linked) {
            p.compute = shader.compute;
            for (size_t i = 0; i < p.compute->resources.size(); ++i)
                p.compute_bindings[i] = p.compute->resources[i].binding;
        }
        return;
    }
    p.linked = p.vertex && p.fragment && s.shaders[p.vertex].compiled && s.shaders[p.fragment].compiled &&
               (s.shaders[p.fragment].varying.empty() ||
                (s.shaders[p.vertex].varying == s.shaders[p.fragment].varying &&
                 s.shaders[p.vertex].varying_components ==
                    (s.shaders[p.fragment].texture_expression.interpolated ? 2 : 4)));
    if (p.linked) {
        const auto &fragment = s.shaders.at(p.fragment);
        const auto &vertex = s.shaders.at(p.vertex);
        if (!fragment.instance_varying.empty() && vertex.instance_varying != fragment.instance_varying) {
            p.linked = false;
            return;
        }
        p.instance_transform = vertex.instance_transform;
        p.instance_color = fragment.instance_color;
        p.texture_expression = fragment.texture_expression;
        p.integer_texture_shader.reset();
        p.outputs = fragment.outputs;
        p.texture_direction = {};
        p.feedback_components = 0;
        p.feedback_attribute = -1;
        if (p.feedback_varying == "gl_Position") p.feedback_components = 4;
        else if (!p.feedback_varying.empty()) {
            if (p.feedback_varying != vertex.varying) { p.linked = false; return; }
            p.feedback_components = vertex.varying_components;
            p.feedback_attribute = vertex.color;
        }
        p.active_inputs = vertex.active_inputs;
        p.input_types = vertex.input_types;
        p.position = vertex.position;
        p.color = fragment.varying.empty() || p.texture_expression.interpolated ? -1 : vertex.color;
        p.texcoord = p.texture_expression.interpolated ? vertex.color : -1;
        p.position_xy_only = s.shaders[p.vertex].position_xy_only;
        p.position_zw = s.shaders[p.vertex].position_zw;
        p.fragment_color = s.shaders[p.fragment].fragment_color;
        p.fragment_uniform = s.shaders[p.fragment].fragment_uniform;
        p.fragment_block = s.shaders[p.fragment].fragment_block;
        p.block_binding = 0;
        if (!p.fragment_uniform.empty()) p.fragment_color = {};
    }
}
void APIENTRY coreGetProgramInfoLog(GLuint id, GLsizei capacity, GLsizei *length, GLchar *out)
{
    const auto &objects = current->programmable.programs;
    const auto it = objects.find(id);
    if (it == objects.end()) { set_error(GL_INVALID_VALUE); return; }
    copy_core_log(it->second.link_attempted && !it->second.linked ? core_link_log : "",
                  capacity, length, out);
}
void APIENTRY coreGetProgramiv(GLuint id, GLenum name, GLint *out)
{
    auto &s = current->programmable;
    if (!s.programs.count(id)) { set_error(GL_INVALID_VALUE); return; }
    if (name == GL_LINK_STATUS) *out = s.programs[id].linked;
    else if (name == GL_DELETE_STATUS) *out = s.programs[id].delete_pending;
    else if (name == GL_ATTACHED_SHADERS)
        *out = (s.programs[id].vertex != 0) + (s.programs[id].fragment != 0) + (s.programs[id].compute_shader != 0);
    else if (name == GL_COMPUTE_WORK_GROUP_SIZE) {
        const auto &program = s.programs[id];
        if (!program.linked || !program.compute) { set_error(GL_INVALID_OPERATION); return; }
        std::copy(program.compute->local.begin(), program.compute->local.end(), out);
    }
    else if (name == GL_ACTIVE_ATTRIBUTES)
        *out = static_cast<GLint>(s.programs[id].active_inputs.size());
    else if (name == GL_INFO_LOG_LENGTH)
        *out = s.programs[id].link_attempted && !s.programs[id].linked ? sizeof(core_link_log) : 0;
    else set_error(GL_INVALID_ENUM);
}
void APIENTRY coreTransformFeedbackVaryings(GLuint id, GLsizei count, const GLchar *const *names,
                                           GLenum mode)
{
    auto &programs = current->programmable.programs;
    const auto it = programs.find(id);
    if (mode != GL_INTERLEAVED_ATTRIBS && mode != GL_SEPARATE_ATTRIBS) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (it == programs.end() || count < 0 || count > 1 || (count && (!names || !names[0]))) {
        set_error(GL_INVALID_VALUE); return;
    }
    it->second.feedback_varying = count ? names[0] : "";
}

void APIENTRY coreUseProgram(GLuint id)
{
    auto &s = current->programmable;
    if (s.feedback().active && !s.feedback().paused) { set_error(GL_INVALID_OPERATION); return; }
    if (id && (!s.programs.count(id) || !s.programs[id].linked)) { set_error(GL_INVALID_OPERATION); return; }
    const GLuint previous = std::exchange(s.program, id);
    release_deleted_program(previous);
}
GLint APIENTRY coreGetAttribLocation(GLuint id, const GLchar *name)
{
    const auto &objects = current->programmable.programs;
    const auto it = objects.find(id);
    if (it == objects.end()) { set_error(GL_INVALID_VALUE); return -1; }
    if (!it->second.linked) { set_error(GL_INVALID_OPERATION); return -1; }
    if (!name) return -1;
    const auto location = it->second.active_inputs.find(name);
    return location == it->second.active_inputs.end() ? -1 : location->second;
}

void APIENTRY coreGetShaderSource(GLuint id, GLsizei capacity, GLsizei *length, GLchar *out)
{
    const auto &objects = current->programmable.shaders;
    const auto it = objects.find(id);
    if (it == objects.end()) { set_error(GL_INVALID_VALUE); return; }
    copy_core_log(it->second.source.c_str(), capacity, length, out);
}

GLint APIENTRY coreGetUniformLocation(GLuint id, const GLchar *name)
{
    const auto &programs = current->programmable.programs;
    const auto it = programs.find(id);
    if (it == programs.end()) { set_error(GL_INVALID_VALUE); return -1; }
    if (!it->second.linked) { set_error(GL_INVALID_OPERATION); return -1; }
    const auto &program = it->second;
    if (name && program.fragment_block.empty() && program.fragment_uniform == name &&
        !program.fragment_uniform.empty()) return 0;
    if (name && !program.texture_expression.sampler.empty() &&
        program.texture_expression.sampler == name) return 1;
    if (name && !program.texture_expression.direction_uniform.empty() &&
        program.texture_expression.direction_uniform == name) return 2;
    return -1;
}

CoreProgram *core_uniform_program(GLuint id, GLint location)
{
    auto &objects = current->programmable.programs;
    const auto it = objects.find(id);
    if (it == objects.end() || !it->second.linked) {
        set_error(GL_INVALID_OPERATION);
        return nullptr;
    }
    return location == -1 ? nullptr : &it->second;
}

void APIENTRY coreProgramUniform1i(GLuint id, GLint location, GLint unit)
{
    auto *program = core_uniform_program(id, location);
    if (!program) return;
    if (location != 1 || program->texture_expression.sampler.empty()) set_error(GL_INVALID_OPERATION);
    else if (unit != 0) set_error(GL_INVALID_VALUE);
}

void APIENTRY coreProgramUniform3f(GLuint id, GLint location, GLfloat x, GLfloat y, GLfloat z)
{
    auto *program = core_uniform_program(id, location);
    if (!program) return;
    if (location != 2 || program->texture_expression.direction_uniform.empty()) {
        set_error(GL_INVALID_OPERATION); return;
    }
    program->texture_direction = {x, y, z};
}

void APIENTRY coreProgramUniform4f(GLuint id, GLint location, GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    auto *program = core_uniform_program(id, location);
    if (!program) return;
    if (location != 0 || !program->fragment_block.empty() || program->fragment_uniform.empty()) {
        set_error(GL_INVALID_OPERATION); return;
    }
    program->fragment_color = {r, g, b, a};
}

bool core_uniform_vector_count(GLsizei count)
{
    if (count < 0) set_error(GL_INVALID_VALUE);
    else if (count > 1) set_error(GL_INVALID_OPERATION);
    return count == 1;
}

void APIENTRY coreProgramUniform1iv(GLuint id, GLint location, GLsizei count, const GLint *value)
{
    if (core_uniform_vector_count(count)) coreProgramUniform1i(id, location, value[0]);
}

void APIENTRY coreProgramUniform3fv(GLuint id, GLint location, GLsizei count, const GLfloat *value)
{
    if (core_uniform_vector_count(count)) coreProgramUniform3f(id, location, value[0], value[1], value[2]);
}

void APIENTRY coreProgramUniform4fv(GLuint id, GLint location, GLsizei count, const GLfloat *value)
{
    if (core_uniform_vector_count(count))
        coreProgramUniform4f(id, location, value[0], value[1], value[2], value[3]);
}

void APIENTRY coreUniform1i(GLint location, GLint unit)
{
    coreProgramUniform1i(current->programmable.program, location, unit);
}

void APIENTRY coreUniform3f(GLint location, GLfloat x, GLfloat y, GLfloat z)
{
    coreProgramUniform3f(current->programmable.program, location, x, y, z);
}

void APIENTRY coreUniform4f(GLint location, GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    coreProgramUniform4f(current->programmable.program, location, r, g, b, a);
}

void APIENTRY coreUniform1iv(GLint location, GLsizei count, const GLint *value)
{
    coreProgramUniform1iv(current->programmable.program, location, count, value);
}

void APIENTRY coreUniform3fv(GLint location, GLsizei count, const GLfloat *value)
{
    coreProgramUniform3fv(current->programmable.program, location, count, value);
}

void APIENTRY coreUniform4fv(GLint location, GLsizei count, const GLfloat *value)
{
    coreProgramUniform4fv(current->programmable.program, location, count, value);
}

void APIENTRY coreGetUniformfv(GLuint id, GLint location, GLfloat *value)
{
    auto *program = core_uniform_program(id, location);
    if (!program) {
        if (location == -1) set_error(GL_INVALID_OPERATION);
        return;
    }
    if (location == 0 && !program->fragment_uniform.empty() && program->fragment_block.empty())
        std::copy(program->fragment_color.begin(), program->fragment_color.end(), value);
    else if (location == 2 && !program->texture_expression.direction_uniform.empty())
        std::copy(program->texture_direction.begin(), program->texture_direction.end(), value);
    else if (location == 1 && !program->texture_expression.sampler.empty()) *value = 0;
    else set_error(GL_INVALID_OPERATION);
}

void APIENTRY coreActiveTexture(GLenum texture)
{
    if (texture != GL_TEXTURE0) set_error(GL_INVALID_ENUM);
}

GLuint APIENTRY coreGetUniformBlockIndex(GLuint id, const GLchar *name)
{
    const auto &programs = current->programmable.programs;
    const auto it = programs.find(id);
    if (it == programs.end()) { set_error(GL_INVALID_VALUE); return GL_INVALID_INDEX; }
    if (!it->second.linked) { set_error(GL_INVALID_OPERATION); return GL_INVALID_INDEX; }
    return name && !it->second.fragment_block.empty() && it->second.fragment_block == name
        ? 0 : GL_INVALID_INDEX;
}

void APIENTRY coreUniformBlockBinding(GLuint id, GLuint index, GLuint binding)
{
    auto &programs = current->programmable.programs;
    const auto it = programs.find(id);
    if (it == programs.end() || index != 0 || binding >= core_uniform_bindings ||
        !it->second.linked || it->second.fragment_block.empty()) {
        set_error(GL_INVALID_VALUE);
        return;
    }
    it->second.block_binding = binding;
}

bool core_buffer_binding(GLuint id, BufferBinding &binding)
{
    auto &objects = current->programmable.buffers;
    if (!id) { binding = {}; return true; }
    const auto found = objects.find(id);
    if (found == objects.end()) { set_error(GL_INVALID_OPERATION); return false; }
    if (!found->second) {
        found->second.reset(new (std::nothrow) CoreBuffer);
        if (!found->second) { set_error(GL_OUT_OF_MEMORY); return false; }
    }
    binding = {id, found->second};
    return true;
}

void APIENTRY coreBindBufferBase(GLenum target, GLuint index, GLuint id)
{
    auto &state = current->programmable;
    if (target != GL_UNIFORM_BUFFER && target != GL_TRANSFORM_FEEDBACK_BUFFER &&
        target != GL_SHADER_STORAGE_BUFFER) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (index >= (target == GL_UNIFORM_BUFFER ? core_uniform_bindings :
                  target == GL_SHADER_STORAGE_BUFFER ? osvgpu_gl_compute::binding_count : 1)) {
        set_error(GL_INVALID_VALUE); return;
    }
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER && state.feedback().active) {
        set_error(GL_INVALID_OPERATION); return;
    }
    BufferBinding binding;
    if (!core_buffer_binding(id, binding)) return;
    if (target == GL_UNIFORM_BUFFER) {
        state.uniform_buffers[index] = {binding, 0, 0};
        state.uniform_buffer = binding;
    } else if (target == GL_SHADER_STORAGE_BUFFER) {
        state.storage_buffers[index] = {binding, 0, 0};
        state.storage_buffer = binding;
    }
    else state.feedback().binding = state.feedback_buffer = binding;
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
void APIENTRY coreGenBuffers(GLsizei n, GLuint *ids)
{
    if (current && outside_primitive()) core_names(current->programmable.buffers, n, ids);
}
void APIENTRY coreBindVertexArray(GLuint id)
{
    auto &s = current->programmable;
    if (id && !s.arrays.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    if (id) s.arrays.at(id).created = true;
    s.vao = id;
}
BufferBinding *buffer_binding(GLenum target)
{
    auto &state = current->programmable;
    if (target == GL_ARRAY_BUFFER) return &state.buffer;
    if (target == GL_COPY_READ_BUFFER && current->core) return &state.copy_read_buffer;
    if (target == GL_COPY_WRITE_BUFFER && current->core) return &state.copy_write_buffer;
    if (target == GL_DRAW_INDIRECT_BUFFER && current->core) return &state.draw_indirect_buffer;
    if (target == GL_PARAMETER_BUFFER && current->core) return &state.parameter_buffer;
    if (target == GL_DISPATCH_INDIRECT_BUFFER && current->core) return &state.dispatch_indirect_buffer;
    if (target == GL_SHADER_STORAGE_BUFFER && current->core) return &state.storage_buffer;
    if (target == GL_UNIFORM_BUFFER && current->core) return &state.uniform_buffer;
    if (target == GL_TRANSFORM_FEEDBACK_BUFFER && current->core) return &state.feedback_buffer;
    if (target == GL_ELEMENT_ARRAY_BUFFER) {
        if (!current->core) return &state.element_buffer;
        if (state.vao) return &state.arrays.at(state.vao).elements;
        set_error(GL_INVALID_OPERATION);
        return nullptr;
    }
    set_error(GL_INVALID_ENUM);
    return nullptr;
}

void APIENTRY coreBindBuffer(GLenum target, GLuint id)
{
    if (!current || !outside_primitive()) return;
    auto *binding = buffer_binding(target);
    if (binding) core_buffer_binding(id, *binding);
}

CoreBuffer *core_bound_buffer(GLenum target)
{
    const auto *binding = buffer_binding(target);
    if (!binding) return nullptr;
    if (!binding->object) set_error(GL_INVALID_OPERATION);
    return binding->object.get();
}

CoreBuffer *core_named_buffer(GLuint id)
{
    const auto &objects = current->programmable.buffers;
    const auto it = objects.find(id);
    if (it == objects.end() || !it->second) { set_error(GL_INVALID_OPERATION); return nullptr; }
    return it->second.get();
}

bool core_buffer_feedback_active(const CoreBuffer &buffer)
{
    const auto &state = current->programmable;
    if (state.default_feedback.active && state.default_feedback.binding.object.get() == &buffer) return true;
    for (const auto &entry : state.feedback_objects)
        if (entry.second.active && entry.second.binding.object.get() == &buffer) return true;
    return false;
}

void core_allocate_buffer(CoreBuffer &buffer, GLsizeiptr size, const void *data, GLenum usage,
                          bool immutable, GLbitfield flags)
{
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (buffer.dx_registered) { set_error(GL_INVALID_OPERATION); return; }
#endif
    if (buffer.immutable || buffer.map_access || core_buffer_feedback_active(buffer)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (size < 0 || (immutable && !size)) { set_error(GL_INVALID_VALUE); return; }
    if (size > 64 * 1024 * 1024) { set_error(GL_OUT_OF_MEMORY); return; }
    std::unique_ptr<GLubyte[]> bytes(size ? new (std::nothrow) GLubyte[size + core_map_alignment - 1]{} : nullptr);
    if (size && !bytes) { set_error(GL_OUT_OF_MEMORY); return; }
    buffer.bytes = std::move(bytes);
    if (data && size) memcpy(buffer.data(), data, size);
    buffer.byte_count = size;
    buffer.usage = usage;
    buffer.immutable = immutable;
    buffer.storage_flags = flags;
}

bool core_buffer_usage(GLenum usage)
{
    switch (usage) {
    case GL_STREAM_DRAW: case GL_STREAM_READ: case GL_STREAM_COPY:
    case GL_STATIC_DRAW: case GL_STATIC_READ: case GL_STATIC_COPY:
    case GL_DYNAMIC_DRAW: case GL_DYNAMIC_READ: case GL_DYNAMIC_COPY:
        return true;
    default:
        set_error(GL_INVALID_ENUM);
        return false;
    }
}

void APIENTRY coreBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
{
    if (!current || !outside_primitive() || !core_buffer_usage(usage)) return;
    if (auto *buffer = core_bound_buffer(target))
        core_allocate_buffer(*buffer, size, data, usage, false, 0);
}

void core_buffer_storage(CoreBuffer &buffer, GLsizeiptr size, const void *data, GLbitfield flags)
{
    constexpr GLbitfield allowed = GL_DYNAMIC_STORAGE_BIT | GL_CLIENT_STORAGE_BIT |
        GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    if ((flags & ~allowed) ||
        (flags & GL_MAP_PERSISTENT_BIT && !(flags & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT))) ||
        (flags & GL_MAP_COHERENT_BIT && !(flags & GL_MAP_PERSISTENT_BIT))) {
        set_error(GL_INVALID_VALUE); return;
    }
    core_allocate_buffer(buffer, size, data, GL_STATIC_DRAW, true, flags);
}

void APIENTRY coreBufferStorage(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags)
{
    if (auto *buffer = core_bound_buffer(target)) core_buffer_storage(*buffer, size, data, flags);
}

void APIENTRY coreCreateBuffers(GLsizei count, GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    for (GLsizei i = 0; i < count; ++i) {
        auto buffer = std::shared_ptr<CoreBuffer>(new (std::nothrow) CoreBuffer);
        if (!buffer) { set_error(GL_OUT_OF_MEMORY); return; }
        ids[i] = state.next++;
        state.buffers.emplace(ids[i], std::move(buffer));
    }
}

void APIENTRY coreNamedBufferData(GLuint id, GLsizeiptr size, const void *data, GLenum usage)
{
    if (!core_buffer_usage(usage)) return;
    if (auto *buffer = core_named_buffer(id)) core_allocate_buffer(*buffer, size, data, usage, false, 0);
}

void APIENTRY coreNamedBufferStorage(GLuint id, GLsizeiptr size, const void *data, GLbitfield flags)
{
    if (auto *buffer = core_named_buffer(id)) core_buffer_storage(*buffer, size, data, flags);
}

bool core_buffer_range(const CoreBuffer &buffer, GLintptr offset, GLsizeiptr size)
{
    if (offset >= 0 && size >= 0 && size_t(offset) <= buffer.size() &&
        size_t(size) <= buffer.size() - size_t(offset)) return true;
    set_error(GL_INVALID_VALUE);
    return false;
}

void core_buffer_sub_data(CoreBuffer &buffer, GLintptr offset, GLsizeiptr size, const void *data)
{
    if (buffer.blocks_gpu_access() || core_buffer_feedback_active(buffer) ||
        (buffer.immutable && !(buffer.storage_flags & GL_DYNAMIC_STORAGE_BIT))) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (core_buffer_range(buffer, offset, size) && size)
        memcpy(buffer.data() + offset, data, size);
}

void core_get_buffer_sub_data(const CoreBuffer &buffer, GLintptr offset, GLsizeiptr size, void *data)
{
    if (buffer.blocks_gpu_access() || core_buffer_feedback_active(buffer)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (core_buffer_range(buffer, offset, size) && size)
        memcpy(data, buffer.data() + offset, size);
}

void APIENTRY coreBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data)
{
    if (auto *buffer = core_bound_buffer(target)) core_buffer_sub_data(*buffer, offset, size, data);
}

void APIENTRY coreGetBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, void *data)
{
    if (const auto *buffer = core_bound_buffer(target)) core_get_buffer_sub_data(*buffer, offset, size, data);
}

void APIENTRY coreNamedBufferSubData(GLuint id, GLintptr offset, GLsizeiptr size, const void *data)
{
    if (auto *buffer = core_named_buffer(id)) core_buffer_sub_data(*buffer, offset, size, data);
}

void APIENTRY coreGetNamedBufferSubData(GLuint id, GLintptr offset, GLsizeiptr size, void *data)
{
    if (const auto *buffer = core_named_buffer(id)) core_get_buffer_sub_data(*buffer, offset, size, data);
}

template<class T>
void core_buffer_parameter(const CoreBuffer &buffer, GLenum name, T *out)
{
    switch (name) {
    case GL_BUFFER_SIZE: *out = static_cast<T>(buffer.size()); break;
    case GL_BUFFER_USAGE: *out = buffer.usage; break;
    case GL_BUFFER_MAPPED: *out = buffer.map_access != 0; break;
    case GL_BUFFER_MAP_OFFSET: *out = static_cast<T>(buffer.map_offset); break;
    case GL_BUFFER_MAP_LENGTH: *out = static_cast<T>(buffer.map_length); break;
    case GL_BUFFER_ACCESS_FLAGS: *out = buffer.map_access; break;
    case GL_BUFFER_ACCESS:
        *out = (buffer.map_access & GL_MAP_READ_BIT) ?
            (buffer.map_access & GL_MAP_WRITE_BIT ? GL_READ_WRITE : GL_READ_ONLY) :
            (buffer.map_access & GL_MAP_WRITE_BIT ? GL_WRITE_ONLY : GL_READ_WRITE);
        break;
    case GL_BUFFER_IMMUTABLE_STORAGE: *out = buffer.immutable; break;
    case GL_BUFFER_STORAGE_FLAGS: *out = buffer.storage_flags; break;
    default: set_error(GL_INVALID_ENUM); break;
    }
}

template<class T>
void APIENTRY coreGetBufferParameter(GLenum target, GLenum name, T *out)
{
    if (const auto *buffer = core_bound_buffer(target)) core_buffer_parameter(*buffer, name, out);
}

template<class T>
void APIENTRY coreGetNamedBufferParameter(GLuint id, GLenum name, T *out)
{
    if (const auto *buffer = core_named_buffer(id)) core_buffer_parameter(*buffer, name, out);
}

void *core_map_buffer(CoreBuffer &buffer, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (buffer.dx_registered && !buffer.dx_locked) { set_error(GL_INVALID_OPERATION); return nullptr; }
#endif
    constexpr GLbitfield permissions = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT |
        GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    constexpr GLbitfield write_hints = GL_MAP_INVALIDATE_RANGE_BIT | GL_MAP_INVALIDATE_BUFFER_BIT |
        GL_MAP_FLUSH_EXPLICIT_BIT | GL_MAP_UNSYNCHRONIZED_BIT;
    if ((access & ~(permissions | write_hints)) || !length) { set_error(GL_INVALID_VALUE); return nullptr; }
    if (!core_buffer_range(buffer, offset, length)) return nullptr;
    if (!(access & (GL_MAP_READ_BIT | GL_MAP_WRITE_BIT)) || buffer.map_access ||
        core_buffer_feedback_active(buffer) ||
        (access & GL_MAP_READ_BIT && access & (write_hints & ~GL_MAP_FLUSH_EXPLICIT_BIT)) ||
        (access & GL_MAP_FLUSH_EXPLICIT_BIT && !(access & GL_MAP_WRITE_BIT)) ||
        (access & GL_MAP_COHERENT_BIT && !(access & GL_MAP_PERSISTENT_BIT)) ||
        (buffer.immutable ? (access & permissions & ~buffer.storage_flags) :
                            (access & (GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT)))) {
        set_error(GL_INVALID_OPERATION); return nullptr;
    }
    auto *mapping = buffer.data() + offset;
    if (access & GL_MAP_FLUSH_EXPLICIT_BIT) {
        auto staging = std::unique_ptr<GLubyte[]>(
            new (std::nothrow) GLubyte[size_t(length) + 2 * (core_map_alignment - 1)]);
        if (!staging) { set_error(GL_OUT_OF_MEMORY); return nullptr; }
        mapping = core_aligned_buffer(staging.get()) + size_t(offset) % core_map_alignment;
        memcpy(mapping, buffer.data() + offset, length);
        buffer.map_staging = std::move(staging);
    }
    buffer.mapping = mapping;
    buffer.map_access = access;
    buffer.map_offset = offset;
    buffer.map_length = length;
    return mapping;
}

void *APIENTRY coreMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    auto *buffer = core_bound_buffer(target);
    return buffer ? core_map_buffer(*buffer, offset, length, access) : nullptr;
}

void *APIENTRY coreMapNamedBufferRange(GLuint id, GLintptr offset, GLsizeiptr length, GLbitfield access)
{
    auto *buffer = core_named_buffer(id);
    return buffer ? core_map_buffer(*buffer, offset, length, access) : nullptr;
}

void *APIENTRY coreMapBuffer(GLenum target, GLenum access)
{
    GLbitfield flags;
    switch (access) {
    case GL_READ_ONLY: flags = GL_MAP_READ_BIT; break;
    case GL_WRITE_ONLY: flags = GL_MAP_WRITE_BIT; break;
    case GL_READ_WRITE: flags = GL_MAP_READ_BIT | GL_MAP_WRITE_BIT; break;
    default: set_error(GL_INVALID_ENUM); return nullptr;
    }
    auto *buffer = core_bound_buffer(target);
    return buffer ? core_map_buffer(*buffer, 0, buffer->size(), flags) : nullptr;
}

GLboolean core_unmap(CoreBuffer &buffer)
{
    if (!buffer.map_access) { set_error(GL_INVALID_OPERATION); return GL_FALSE; }
    buffer.map_access = 0;
    buffer.map_staging.reset();
    buffer.mapping = nullptr;
    buffer.map_offset = 0;
    buffer.map_length = 0;
    return GL_TRUE;
}

GLboolean APIENTRY coreUnmapBuffer(GLenum target)
{
    auto *buffer = core_bound_buffer(target);
    return buffer ? core_unmap(*buffer) : GL_FALSE;
}

GLboolean APIENTRY coreUnmapNamedBuffer(GLuint id)
{
    auto *buffer = core_named_buffer(id);
    return buffer ? core_unmap(*buffer) : GL_FALSE;
}

void core_flush_buffer_range(CoreBuffer &buffer, GLintptr offset, GLsizeiptr length)
{
    if (!(buffer.map_access & GL_MAP_FLUSH_EXPLICIT_BIT)) { set_error(GL_INVALID_OPERATION); return; }
    if (offset < 0 || length < 0 || size_t(offset) > buffer.map_length ||
        size_t(length) > buffer.map_length - size_t(offset)) {
        set_error(GL_INVALID_VALUE); return;
    }
    if (length)
        memcpy(buffer.data() + buffer.map_offset + offset, buffer.mapping + offset, length);
}

void APIENTRY coreFlushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length)
{
    if (auto *buffer = core_bound_buffer(target)) core_flush_buffer_range(*buffer, offset, length);
}

void APIENTRY coreFlushMappedNamedBufferRange(GLuint id, GLintptr offset, GLsizeiptr length)
{
    if (auto *buffer = core_named_buffer(id)) core_flush_buffer_range(*buffer, offset, length);
}

void APIENTRY coreGetBufferPointerv(GLenum target, GLenum pname, void **address)
{
    if (pname != GL_BUFFER_MAP_POINTER) { set_error(GL_INVALID_ENUM); return; }
    if (const auto *buffer = core_bound_buffer(target)) *address = buffer->mapping;
}

void APIENTRY coreGetNamedBufferPointerv(GLuint id, GLenum pname, void **address)
{
    if (pname != GL_BUFFER_MAP_POINTER) { set_error(GL_INVALID_ENUM); return; }
    if (const auto *buffer = core_named_buffer(id)) *address = buffer->mapping;
}

void core_copy_buffer(CoreBuffer &read, CoreBuffer &write, GLintptr read_offset,
                      GLintptr write_offset, GLsizeiptr size)
{
    if (read.blocks_gpu_access() || write.blocks_gpu_access() ||
        core_buffer_feedback_active(read) || core_buffer_feedback_active(write)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (!core_buffer_range(read, read_offset, size) || !core_buffer_range(write, write_offset, size) || !size)
        return;
    if (&read == &write && read_offset < write_offset + size && write_offset < read_offset + size) {
        set_error(GL_INVALID_VALUE); return;
    }
    memcpy(write.data() + write_offset, read.data() + read_offset, size);
}

void APIENTRY coreCopyNamedBufferSubData(GLuint source, GLuint dest, GLintptr read_offset,
                                        GLintptr write_offset, GLsizeiptr size)
{
    auto *read = core_named_buffer(source);
    auto *write = core_named_buffer(dest);
    if (read && write) core_copy_buffer(*read, *write, read_offset, write_offset, size);
}

void APIENTRY coreCopyBufferSubData(GLenum source, GLenum dest, GLintptr read_offset,
                                   GLintptr write_offset, GLsizeiptr size)
{
    auto *read = core_bound_buffer(source);
    auto *write = core_bound_buffer(dest);
    if (read && write) core_copy_buffer(*read, *write, read_offset, write_offset, size);
}

void APIENTRY coreDeleteBuffers(GLsizei count, const GLuint *ids)
{
    if (!current || !outside_primitive()) return;
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    const auto detach = [](BufferBinding &binding, GLuint name) {
        if (binding.name == name) binding = {};
    };
    for (GLsizei i = 0; i < count; ++i) {
        const GLuint id = ids[i];
        const auto it = state.buffers.find(id);
        if (!id || it == state.buffers.end()) continue;
#if OSVGPU_INTERNAL_INTEROP_BACKING
        if (it->second && it->second->dx_registered) {
            set_error(GL_INVALID_OPERATION); continue;
        }
#endif
        if (it->second && core_buffer_feedback_active(*it->second)) {
            set_error(GL_INVALID_OPERATION); continue;
        }
        if (it->second && it->second->map_access) core_unmap(*it->second);
        detach(state.buffer, id);
        detach(state.element_buffer, id);
        detach(state.copy_read_buffer, id);
        detach(state.copy_write_buffer, id);
        detach(state.draw_indirect_buffer, id);
        detach(state.parameter_buffer, id);
        detach(state.dispatch_indirect_buffer, id);
        detach(state.storage_buffer, id);
        for (auto &binding : state.storage_buffers)
            if (binding.buffer.name == id) binding = {};
        detach(state.uniform_buffer, id);
        detach(state.feedback_buffer, id);
        detach(state.feedback().binding, id);
        for (auto &uniform : state.uniform_buffers)
            if (uniform.buffer.name == id) uniform = {};
        if (state.vao) {
            auto &vao = state.arrays.at(state.vao);
            detach(vao.elements, id);
            for (auto &binding : vao.bindings) detach(binding.buffer, id);
        }
        // Unbound array containers and saved compatibility client attributes
        // hold references independently of the public object name.
        if (!current->core && it->second) {
            auto &arrays = current->arrays;
            for (auto *array : {&arrays.vertex, &arrays.color, &arrays.texcoord, &arrays.index_array,
                                &arrays.fog, &arrays.normal, &arrays.edge}) {
                if (array->buffer == it->second) {
                    array->buffer.reset();
                    array->base = 0;
                }
            }
        }
        state.buffers.erase(it);
        current->debug.labels.erase({GL_BUFFER, id});
    }
}

GLboolean APIENTRY coreIsBuffer(GLuint id)
{
    if (!current || !outside_primitive()) return GL_FALSE;
    const auto &objects = current->programmable.buffers;
    const auto it = objects.find(id);
    return it != objects.end() && it->second ? GL_TRUE : GL_FALSE;
}

void APIENTRY coreGenTransformFeedbacks(GLsizei count, GLuint *ids)
{
    core_names(current->programmable.feedback_objects, count, ids);
}

void APIENTRY coreDeleteTransformFeedbacks(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    for (GLsizei i = 0; i < count; ++i) {
        const auto it = state.feedback_objects.find(ids[i]);
        if (it == state.feedback_objects.end()) continue;
        if (it->second.active) { set_error(GL_INVALID_OPERATION); continue; }
        if (state.feedback_id == ids[i]) state.feedback_id = 0;
        state.feedback_objects.erase(it);
        current->debug.labels.erase({GL_TRANSFORM_FEEDBACK, ids[i]});
    }
}

void APIENTRY coreBindTransformFeedback(GLenum target, GLuint id)
{
    auto &state = current->programmable;
    if (target != GL_TRANSFORM_FEEDBACK) { set_error(GL_INVALID_ENUM); return; }
    if (state.feedback().active && !state.feedback().paused) { set_error(GL_INVALID_OPERATION); return; }
    if (id) {
        const auto it = state.feedback_objects.find(id);
        if (it == state.feedback_objects.end()) { set_error(GL_INVALID_OPERATION); return; }
        it->second.created = true;
    }
    state.feedback_id = id;
}

GLboolean APIENTRY coreIsTransformFeedback(GLuint id)
{
    const auto &objects = current->programmable.feedback_objects;
    const auto it = objects.find(id);
    return it != objects.end() && it->second.created ? GL_TRUE : GL_FALSE;
}

void APIENTRY coreBeginTransformFeedback(GLenum mode)
{
    auto &state = current->programmable;
    auto &feedback = state.feedback();
    if (mode != GL_POINTS && mode != GL_LINES && mode != GL_TRIANGLES) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (feedback.active || !state.program || !state.programs.at(state.program).feedback_components ||
        !feedback.binding.object || feedback.binding.object->blocks_gpu_access() ||
        core_buffer_feedback_active(*feedback.binding.object)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    feedback.mode = mode;
    feedback.offset = 0;
    feedback.program = state.program;
    feedback.active = true;
}

void APIENTRY corePauseTransformFeedback()
{
    auto &feedback = current->programmable.feedback();
    if (!feedback.active || feedback.paused) { set_error(GL_INVALID_OPERATION); return; }
    feedback.paused = true;
}

void APIENTRY coreResumeTransformFeedback()
{
    auto &state = current->programmable;
    auto &feedback = state.feedback();
    if (!feedback.active || !feedback.paused || feedback.program != state.program) {
        set_error(GL_INVALID_OPERATION); return;
    }
    feedback.paused = false;
}

void APIENTRY coreEndTransformFeedback()
{
    auto &feedback = current->programmable.feedback();
    if (!feedback.active) { set_error(GL_INVALID_OPERATION); return; }
    feedback.active = feedback.paused = false;
    release_deleted_program(std::exchange(feedback.program, 0));
}

CoreVertexArray *core_current_vao()
{
    auto &state = current->programmable;
    if (!state.vao) { set_error(GL_INVALID_OPERATION); return nullptr; }
    return &state.arrays.at(state.vao);
}

CoreVertexArray *core_named_vao(GLuint id)
{
    auto &arrays = current->programmable.arrays;
    const auto it = arrays.find(id);
    if (it == arrays.end() || !it->second.created) { set_error(GL_INVALID_OPERATION); return nullptr; }
    return &it->second;
}

void APIENTRY coreCreateVertexArrays(GLsizei count, GLuint *ids)
{
    auto &arrays = current->programmable.arrays;
    core_names(arrays, count, ids);
    for (GLsizei i = 0; i < count; ++i) arrays.at(ids[i]).created = true;
}

void APIENTRY coreDeleteVertexArrays(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    for (GLsizei i = 0; i < count; ++i) {
        if (state.vao == ids[i]) state.vao = 0;
        state.arrays.erase(ids[i]);
        current->debug.labels.erase({GL_VERTEX_ARRAY, ids[i]});
    }
}

GLboolean APIENTRY coreIsVertexArray(GLuint id)
{
    const auto &objects = current->programmable.arrays;
    const auto it = objects.find(id);
    return it != objects.end() && it->second.created ? GL_TRUE : GL_FALSE;
}

bool core_vertex_slot(GLuint index)
{
    if (index < core_vertex_slots) return true;
    set_error(GL_INVALID_VALUE);
    return false;
}

size_t core_vertex_component_size(GLenum type)
{
    switch (type) {
    case GL_BYTE: case GL_UNSIGNED_BYTE: return 1;
    case GL_SHORT: case GL_UNSIGNED_SHORT: return 2;
    case GL_INT: case GL_UNSIGNED_INT: case GL_FLOAT: return 4;
    default: return 0;
    }
}

bool core_vertex_format(GLint size, GLenum type, bool integer)
{
    if (size < 1 || size > 4) { set_error(GL_INVALID_VALUE); return false; }
    if (!core_vertex_component_size(type) || (integer && type == GL_FLOAT)) {
        set_error(GL_INVALID_ENUM); return false;
    }
    return true;
}

void core_vertex_attrib_pointer(GLuint index, GLint size, GLenum type, bool normalized,
                                bool integer, GLsizei stride, const void *offset)
{
    if (!core_vertex_slot(index) || !core_vertex_format(size, type, integer)) return;
    if (stride < 0) { set_error(GL_INVALID_VALUE); return; }
    auto *vao = core_current_vao();
    if (!vao) return;
    const auto &buffer = current->programmable.buffer;
    if (!buffer.object) { set_error(GL_INVALID_OPERATION); return; }
    auto &attribute = vao->attributes[index];
    attribute.components = size;
    attribute.type = type;
    attribute.pointer = offset;
    attribute.pointer_stride = stride;
    attribute.normalized = normalized;
    attribute.integer = integer;
    attribute.relative_offset = 0;
    attribute.binding = index;
    auto &binding = vao->bindings[index];
    binding.buffer = buffer;
    binding.offset = reinterpret_cast<uintptr_t>(offset);
    binding.stride = stride ? size_t(stride) : size * core_vertex_component_size(type);
}

void APIENTRY coreVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized,
                                      GLsizei stride, const void *offset)
{
    core_vertex_attrib_pointer(index, size, type, normalized != GL_FALSE, false, stride, offset);
}

void APIENTRY coreVertexAttribIPointer(GLuint index, GLint size, GLenum type, GLsizei stride, const void *offset)
{
    core_vertex_attrib_pointer(index, size, type, false, true, stride, offset);
}

void core_enable_attribute(CoreVertexArray *vao, GLuint index, bool enabled)
{
    if (vao && core_vertex_slot(index)) vao->attributes[index].enabled = enabled;
}

void APIENTRY coreEnableVertexAttribArray(GLuint index)
{
    core_enable_attribute(core_current_vao(), index, true);
}

void APIENTRY coreDisableVertexAttribArray(GLuint index)
{
    core_enable_attribute(core_current_vao(), index, false);
}

void APIENTRY coreEnableVertexArrayAttrib(GLuint id, GLuint index)
{
    core_enable_attribute(core_named_vao(id), index, true);
}

void APIENTRY coreDisableVertexArrayAttrib(GLuint id, GLuint index)
{
    core_enable_attribute(core_named_vao(id), index, false);
}

void core_vertex_buffer(CoreVertexArray *vao, GLuint index, GLuint buffer, GLintptr offset, GLsizei stride)
{
    if (!vao || !core_vertex_slot(index)) return;
    if (offset < 0 || stride < 0 || stride > core_vertex_stride_limit) {
        set_error(GL_INVALID_VALUE); return;
    }
    BufferBinding object;
    if (buffer) {
        const auto &objects = current->programmable.buffers;
        const auto it = objects.find(buffer);
        if (it == objects.end() || !it->second) { set_error(GL_INVALID_OPERATION); return; }
        object = {buffer, it->second};
    }
    auto &binding = vao->bindings[index];
    binding.buffer = std::move(object);
    binding.offset = offset;
    binding.stride = stride;
}

void APIENTRY coreBindVertexBuffer(GLuint index, GLuint buffer, GLintptr offset, GLsizei stride)
{
    core_vertex_buffer(core_current_vao(), index, buffer, offset, stride);
}

void APIENTRY coreVertexArrayVertexBuffer(GLuint id, GLuint index, GLuint buffer, GLintptr offset, GLsizei stride)
{
    core_vertex_buffer(core_named_vao(id), index, buffer, offset, stride);
}

void core_vertex_buffers(CoreVertexArray *vao, GLuint first, GLsizei count, const GLuint *buffers,
                         const GLintptr *offsets, const GLsizei *strides)
{
    if (!vao) return;
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    if (UINT64(first) + count > core_vertex_slots) { set_error(GL_INVALID_OPERATION); return; }
    for (GLsizei i = 0; i < count; ++i)
        core_vertex_buffer(vao, first + i, buffers ? buffers[i] : 0,
                           buffers ? offsets[i] : 0, buffers ? strides[i] : 16);
}

void APIENTRY coreBindVertexBuffers(GLuint first, GLsizei count, const GLuint *buffers,
                                    const GLintptr *offsets, const GLsizei *strides)
{
    core_vertex_buffers(core_current_vao(), first, count, buffers, offsets, strides);
}

void APIENTRY coreVertexArrayVertexBuffers(GLuint id, GLuint first, GLsizei count, const GLuint *buffers,
                                           const GLintptr *offsets, const GLsizei *strides)
{
    core_vertex_buffers(core_named_vao(id), first, count, buffers, offsets, strides);
}

void core_vertex_attrib_format(CoreVertexArray *vao, GLuint index, GLint size, GLenum type,
                               bool normalized, bool integer, GLuint offset)
{
    if (!vao || !core_vertex_slot(index) || !core_vertex_format(size, type, integer)) return;
    if (offset > core_relative_offset_limit) { set_error(GL_INVALID_VALUE); return; }
    auto &attrib = vao->attributes[index];
    attrib.components = size;
    attrib.type = type;
    attrib.normalized = normalized;
    attrib.integer = integer;
    attrib.relative_offset = offset;
}

void APIENTRY coreVertexAttribFormat(GLuint index, GLint size, GLenum type, GLboolean normalized, GLuint offset)
{
    core_vertex_attrib_format(core_current_vao(), index, size, type, normalized != GL_FALSE, false, offset);
}

void APIENTRY coreVertexArrayAttribFormat(GLuint id, GLuint index, GLint size, GLenum type,
                                          GLboolean normalized, GLuint offset)
{
    core_vertex_attrib_format(core_named_vao(id), index, size, type, normalized != GL_FALSE, false, offset);
}

void APIENTRY coreVertexAttribIFormat(GLuint index, GLint size, GLenum type, GLuint offset)
{
    core_vertex_attrib_format(core_current_vao(), index, size, type, false, true, offset);
}

void APIENTRY coreVertexArrayAttribIFormat(GLuint id, GLuint index, GLint size, GLenum type, GLuint offset)
{
    core_vertex_attrib_format(core_named_vao(id), index, size, type, false, true, offset);
}

void core_vertex_attrib_binding(CoreVertexArray *vao, GLuint index, GLuint binding)
{
    if (vao && core_vertex_slot(index) && core_vertex_slot(binding)) vao->attributes[index].binding = binding;
}

void APIENTRY coreVertexAttribBinding(GLuint index, GLuint binding)
{
    core_vertex_attrib_binding(core_current_vao(), index, binding);
}

void APIENTRY coreVertexArrayAttribBinding(GLuint id, GLuint index, GLuint binding)
{
    core_vertex_attrib_binding(core_named_vao(id), index, binding);
}

void APIENTRY coreVertexBindingDivisor(GLuint index, GLuint divisor)
{
    auto *vao = core_current_vao();
    if (vao && core_vertex_slot(index)) vao->bindings[index].divisor = divisor;
}

void APIENTRY coreVertexArrayBindingDivisor(GLuint id, GLuint index, GLuint divisor)
{
    auto *vao = core_named_vao(id);
    if (vao && core_vertex_slot(index)) vao->bindings[index].divisor = divisor;
}

void APIENTRY coreVertexAttribDivisor(GLuint index, GLuint divisor)
{
    auto *vao = core_current_vao();
    if (!vao || !core_vertex_slot(index)) return;
    vao->attributes[index].binding = index;
    vao->bindings[index].divisor = divisor;
}

void APIENTRY coreVertexArrayElementBuffer(GLuint id, GLuint buffer)
{
    auto *vao = core_named_vao(id);
    if (!vao) return;
    if (!buffer) { vao->elements = {}; return; }
    const auto &objects = current->programmable.buffers;
    const auto it = objects.find(buffer);
    if (it == objects.end() || !it->second) { set_error(GL_INVALID_OPERATION); return; }
    vao->elements = {buffer, it->second};
}

void APIENTRY coreGetVertexArrayiv(GLuint id, GLenum name, GLint *out)
{
    const auto *vao = core_named_vao(id);
    if (!vao) return;
    if (name != GL_ELEMENT_ARRAY_BUFFER_BINDING) { set_error(GL_INVALID_ENUM); return; }
    *out = vao->elements.name;
}

void APIENTRY coreGetVertexAttribiv(GLuint index, GLenum name, GLint *out)
{
    if (!core_vertex_slot(index)) return;
    const auto &state = current->programmable;
    const CoreVertexArray defaults;
    const auto &vao = state.vao ? state.arrays.at(state.vao) : defaults;
    const auto &attribute = vao.attributes[index];
    const auto &binding = vao.bindings[attribute.binding];
    switch (name) {
    case GL_VERTEX_ATTRIB_ARRAY_ENABLED: *out = attribute.enabled; break;
    case GL_VERTEX_ATTRIB_ARRAY_SIZE: *out = attribute.components; break;
    case GL_VERTEX_ATTRIB_ARRAY_STRIDE: *out = attribute.pointer_stride; break;
    case GL_VERTEX_ATTRIB_ARRAY_TYPE: *out = attribute.type; break;
    case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED: *out = attribute.normalized; break;
    case GL_VERTEX_ATTRIB_ARRAY_INTEGER: *out = attribute.integer; break;
    case GL_VERTEX_ATTRIB_ARRAY_LONG: *out = GL_FALSE; break;
    case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING: *out = binding.buffer.name; break;
    case GL_VERTEX_ATTRIB_ARRAY_DIVISOR: *out = binding.divisor; break;
    case GL_VERTEX_ATTRIB_BINDING: *out = attribute.binding; break;
    case GL_VERTEX_ATTRIB_RELATIVE_OFFSET: *out = attribute.relative_offset; break;
    default: set_error(GL_INVALID_ENUM); break;
    }
}

void APIENTRY coreGetVertexAttribPointerv(GLuint index, GLenum name, void **out)
{
    if (!core_vertex_slot(index)) return;
    if (name != GL_VERTEX_ATTRIB_ARRAY_POINTER) { set_error(GL_INVALID_ENUM); return; }
    const auto &state = current->programmable;
    *out = state.vao ? const_cast<void *>(state.arrays.at(state.vao).attributes[index].pointer) : nullptr;
}

int core_wrapped_texel(int index, int extent, GLenum wrap)
{
    if (wrap == GL_REPEAT) return (index % extent + extent) % extent;
    if (wrap == GL_MIRRORED_REPEAT) {
        const int cycle = 2 * extent;
        const int phase = (index % cycle + cycle) % cycle;
        return phase < extent ? phase : cycle - 1 - phase;
    }
    if (wrap == GL_CLAMP_TO_EDGE) return std::clamp(index, 0, extent - 1);
    return index;
}

float core_sample_coordinate(float value, GLenum wrap)
{
    if (wrap == GL_REPEAT) return std::fmod(value, 1.0f);
    if (wrap == GL_MIRRORED_REPEAT) return std::fmod(value, 2.0f);
    if (wrap == GL_CLAMP || wrap == GL_CLAMP_TO_EDGE) return std::clamp(value, 0.0f, 1.0f);
    return std::clamp(value, -1.0f, 2.0f); // Already beyond the border footprint.
}

// Signed axis indices for (major, s, t) in +X, -X, +Y, -Y, +Z, -Z order.
constexpr int core_cube_axes[6][3] = {
    {1, -3, -2}, {-1, 3, -2}, {2, 1, 3}, {-2, 1, -3}, {3, 1, -2}, {-3, -1, -2}
};

unsigned core_cube_face(const std::array<float, 3> &direction)
{
    unsigned axis = 0;
    for (unsigned i = 1; i < direction.size(); ++i)
        if (std::abs(direction[i]) > std::abs(direction[axis])) axis = i;
    return 2 * axis + (direction[axis] < 0);
}

std::array<float, 2> core_cube_uv(const std::array<float, 3> &direction, unsigned face)
{
    const auto signed_component = [&](int axis) {
        return direction[std::abs(axis) - 1] * (axis < 0 ? -1 : 1);
    };
    const auto &axes = core_cube_axes[face];
    const float major = signed_component(axes[0]);
    if (major == 0) return {0.5f, 0.5f};
    return {(signed_component(axes[1]) / major + 1) * 0.5f,
            (signed_component(axes[2]) / major + 1) * 0.5f};
}

std::array<float, 4> core_cube_neighbor(const Texture::CubeLevels &faces, unsigned face,
                                        unsigned level, int x, int y)
{
    const auto &axes = core_cube_axes[face];
    const auto &base = faces[face][level];
    const float ray[] = {1, 2 * (x + 0.5f) / base.width - 1, 2 * (y + 0.5f) / base.height - 1};
    std::array<float, 3> direction{};
    for (unsigned i = 0; i < 3; ++i)
        direction[std::abs(axes[i]) - 1] = ray[i] * (axes[i] < 0 ? -1 : 1);
    const auto other = core_cube_face(direction);
    const auto uv = core_cube_uv(direction, other);
    const auto &image = faces[other][level];
    const auto px = std::min(static_cast<UINT>(std::max(0.0f, uv[0]) * image.width), image.width - 1);
    const auto py = std::min(static_cast<UINT>(std::max(0.0f, uv[1]) * image.height), image.height - 1);
    const auto *color = image.rgba() + (size_t(py) * image.width + px) * 4;
    return {color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, color[3] / 255.0f};
}

std::array<float, 4> core_sample_level(const TextureLevel &image, const CoreTextureExpression &sample,
                                      GLenum wrap_s, GLenum wrap_t, const GLfloat *border, bool linear, UINT layer,
                                      const Texture::CubeLevels *faces, unsigned face, unsigned level)
{
    const float x = core_sample_coordinate(sample.s, wrap_s) * image.width - (linear ? 0.5f : 0.0f);
    const float y = core_sample_coordinate(sample.t, wrap_t) * image.height - (linear ? 0.5f : 0.0f);
    const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
    const auto texel = [&](int px, int py) {
        px = core_wrapped_texel(px, image.width, wrap_s);
        py = core_wrapped_texel(py, image.height, wrap_t);
        std::array<float, 4> color{};
        const bool outside_x = px < 0 || px >= int(image.width);
        const bool outside_y = py < 0 || py >= int(image.height);
        if (outside_x || outside_y) {
            if (faces) {
                if (!(outside_x && outside_y)) return core_cube_neighbor(*faces, face, level, px, py);
                const int edge_x = std::clamp(px, 0, int(image.width) - 1);
                const int edge_y = std::clamp(py, 0, int(image.height) - 1);
                const auto a = core_cube_neighbor(*faces, face, level, px, edge_y);
                const auto b = core_cube_neighbor(*faces, face, level, edge_x, py);
                const auto *corner = image.rgba() + (size_t(edge_y) * image.width + edge_x) * 4;
                for (unsigned c = 0; c < color.size(); ++c)
                    color[c] = (a[c] + b[c] + corner[c] / 255.0f) / 3;
            } else std::copy_n(border, 4, color.begin());
        } else {
            const auto *rgba = image.rgba() + ((size_t(layer) * image.height + py) * image.width + px) * 4;
            for (unsigned c = 0; c < color.size(); ++c) color[c] = rgba[c] / 255.0f;
        }
        return color;
    };
    auto color = texel(x0, y0);
    if (linear) {
        const float fx = x - x0, fy = y - y0;
        const auto right = texel(x0 + 1, y0);
        const auto above = texel(x0, y0 + 1), diagonal = texel(x0 + 1, y0 + 1);
        for (unsigned c = 0; c < color.size(); ++c)
            color[c] = (color[c] * (1 - fx) + right[c] * fx) * (1 - fy) +
                       (above[c] * (1 - fx) + diagonal[c] * fx) * fy;
    }
    return color;
}

std::array<float, 4> evaluate_core_texture(const CoreProgram &program)
{
    ListLock<false> lock(current->list_space->texture_lock);
    auto sample = program.texture_expression;
    const auto &texture = current->texture(sample.target);
    const std::array<float, 4> incomplete{0, 0, 0, 1};
    const bool cube = sample.target == GL_TEXTURE_CUBE_MAP;
    unsigned face = 0;
    if (cube) {
        if (!texture.cube_levels) return incomplete;
        const auto direction = sample.direction_uniform.empty() ?
            std::array<float, 3>{sample.s, sample.t, sample.r} : program.texture_direction;
        if (!std::all_of(direction.begin(), direction.end(), [](float v) { return std::isfinite(v); }))
            return incomplete;
        face = core_cube_face(direction);
        const auto uv = core_cube_uv(direction, face);
        sample.s = uv[0];
        sample.t = uv[1];
    }
    const auto image_at = [&](unsigned level) -> const TextureLevel & {
        return cube ? (*texture.cube_levels)[face][level] : texture.levels[level];
    };
    const auto complete = [&](unsigned level, UINT width, UINT height) {
        if (!cube) return true;
        for (const auto &levels : *texture.cube_levels) {
            const auto &image = levels[level];
            if (!image.rgba() || image.width != width || image.height != height ||
                image.requested_format != image_at(0).requested_format) return false;
        }
        return true;
    };
    const auto &base = image_at(0);
    if (!base.rgba() || core_integer_format(base.requested_format).type ||
        !complete(0, base.width, base.height)) return incomplete;
    const auto &state = current->programmable;
    const auto *sampler = state.sampler ? &state.samplers.at(state.sampler) : nullptr;
    const auto min = sampler ? sampler->min_filter : texture.min_filter;
    const auto mag = sampler ? sampler->mag_filter : texture.mag_filter;
    const bool mip = min >= GL_NEAREST_MIPMAP_NEAREST && min <= GL_LINEAR_MIPMAP_LINEAR;
    unsigned last = 0;
    if (mip) {
        for (UINT w = base.width, h = base.height; (w > 1 || h > 1) &&
             (!texture.immutable_levels || last + 1 < texture.immutable_levels);) {
            w = std::max(1u, w / 2);
            h = std::max(1u, h / 2);
            const auto &next = image_at(++last);
            if (!next.rgba() || next.width != w || next.height != h ||
                next.requested_format != base.requested_format || next.depth != base.depth || !complete(last, w, h)) return incomplete;
        }
    }
    if (sampler) {
        if (sample.mode == CoreSampleMode::implicit) sample.lod += sampler->lod_bias;
        sample.lod = std::min(std::max(sample.lod, sampler->min_lod), sampler->max_lod);
    }
    const bool magnifying = sample.lod <= 0.0f;
    const bool linear = magnifying ? mag == GL_LINEAR :
        min == GL_LINEAR || min == GL_LINEAR_MIPMAP_NEAREST || min == GL_LINEAR_MIPMAP_LINEAR;
    const bool blend_levels = !magnifying && (min == GL_NEAREST_MIPMAP_LINEAR || min == GL_LINEAR_MIPMAP_LINEAR);
    const float lod = std::clamp(sample.lod, 0.0f, static_cast<float>(last));
    const unsigned level = static_cast<unsigned>(blend_levels ? std::floor(lod) : std::floor(lod + 0.5f));
    const auto layer = static_cast<UINT>(std::clamp(std::floor(sample.r + 0.5f), 0.0f,
                                                    static_cast<float>(base.depth - 1)));
    const bool seamless = cube && current->seamless_cube;
    const auto read = [&](unsigned index) {
        const GLenum cube_wrap = linear ? GL_CLAMP_TO_BORDER : GL_CLAMP_TO_EDGE;
        return core_sample_level(image_at(index), sample,
                                 seamless ? cube_wrap : sampler ? sampler->wrap_s : texture.wrap_s,
                                 seamless ? cube_wrap : sampler ? sampler->wrap_t : texture.wrap_t,
                                 sampler ? sampler->border_color : texture.border_color, linear, layer,
                                 seamless && linear ? texture.cube_levels.get() : nullptr, face, index);
    };
    auto color = read(level);
    if (blend_levels && level < last) {
        const auto next = read(level + 1);
        const float weight = lod - level;
        for (unsigned c = 0; c < color.size(); ++c)
            color[c] += (next[c] - color[c]) * weight;
    }
    return color;
}

std::array<float, 4> core_integer_texture_size(const CoreTextureExpression &sample)
{
    auto result = sample.matched;
    if (sample.level < 0 || sample.level >= GLint(max_texture_levels)) return result;
    ListLock<false> lock(current->list_space->texture_lock);
    const auto &texture = current->texture(sample.target);
    const bool cube = sample.target == GL_TEXTURE_CUBE_MAP;
    if (cube && !texture.cube_levels) return result;
    const auto &image = cube ? (*texture.cube_levels)[0][sample.level] : texture.levels[sample.level];
    result[0] = static_cast<float>(image.width);
    if (sample.target != GL_TEXTURE_1D) result[1] = static_cast<float>(image.height);
    if (sample.target == GL_TEXTURE_3D || sample.target == GL_TEXTURE_2D_ARRAY)
        result[2] = static_cast<float>(image.depth);
    for (auto &component : result) component /= sample.divisor;
    return result;
}

bool create_core_integer_texture_shader(CoreProgram &program, ID3D11Device &device)
{
    if (program.integer_texture_shader) {
        ID3D11Device *owner = nullptr;
        program.integer_texture_shader->GetDevice(&owner);
        CoreResource<ID3D11Device> owned_device(owner);
        if (owner == &device) return true;
    }

    const auto &sample = program.texture_expression;
    const bool is_unsigned = sample.integer_type == GL_UNSIGNED_INT;
    const std::string type = is_unsigned ? "uint4" : "int4";
    std::string source = "Texture2D<" + type + "> tex : register(t0);"
        "cbuffer Sample : register(b0) { int2 p; uint redOnly; float divisor; float4 yesColor, noColor; };"
        "float4 main() : SV_Target { " + type + " v = tex.Load(int3(p, 0));"
        "if (redOnly != 0) v = " + type + "(v.x, 0, 0, 1);";
    if (sample.comparisons.empty()) source += "return float4(v) / divisor; }";
    else {
        source += "if (true";
        for (const auto &comparison : sample.comparisons) {
            source += " && v[";
            source += std::to_string(comparison.component) + "] == ";
            if (comparison.value == INT32_MIN) source += "(-2147483647 - 1)";
            else source += std::to_string(comparison.value) + (is_unsigned ? "u" : "");
        }
        source += ") return yesColor; return noColor; }";
    }
    HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!compiler) return false;
    const auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler, "D3DCompile"));
    ID3DBlob *code = nullptr;
    HRESULT hr = compile ? compile(source.data(), source.size(), nullptr, nullptr, nullptr,
                                   "main", "ps_4_0", 0, 0, &code, nullptr) : E_FAIL;
    ID3D11PixelShader *shader = nullptr;
    if (SUCCEEDED(hr))
        hr = device.CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
    if (code) code->Release();
    FreeLibrary(compiler);
    if (FAILED(hr)) return false;
    program.integer_texture_shader = std::shared_ptr<ID3D11PixelShader>(shader, CoreReleaseResource{});
    return true;
}

bool bind_core_integer_texture(CoreProgram &program, bool texture_locked)
{
    const auto &sample = program.texture_expression;
    auto coordinates = sample.texel;
    std::optional<ListLock<false>> lock;
    if (!texture_locked) lock.emplace(current->list_space->texture_lock);
    const auto &texture = current->texture(sample.target);
    const auto &state = current->programmable;
    const auto *sampler = state.sampler ? &state.samplers.at(state.sampler) : nullptr;
    const bool cube = sample.target == GL_TEXTURE_CUBE_MAP;
    const bool volume = sample.target == GL_TEXTURE_3D;
    const bool layered = volume || sample.target == GL_TEXTURE_2D_ARRAY;
    const bool fetch = sample.mode == CoreSampleMode::texel;
    unsigned face = 0;
    float s = sample.s, t = sample.t;
    if (cube) {
        if (!texture.cube_levels) return true;
        const auto direction = sample.direction_uniform.empty() ?
            std::array<float, 3>{sample.s, sample.t, sample.r} : program.texture_direction;
        if (!std::all_of(direction.begin(), direction.end(), [](float v) { return std::isfinite(v); }))
            return true;
        face = core_cube_face(direction);
        const auto uv = core_cube_uv(direction, face);
        s = uv[0];
        t = uv[1];
    }
    const auto image_at = [&](unsigned level) -> const TextureLevel & {
        return cube ? (*texture.cube_levels)[face][level] : texture.levels[level];
    };
    const auto matches = [&](const TextureLevel &image, UINT width, UINT height, UINT depth, GLenum format) {
        return image.rgba() && image.width == width && image.height == height &&
            image.depth == depth && image.requested_format == format;
    };
    const auto complete = [&](unsigned level, UINT width, UINT height, UINT depth, GLenum format) {
        if (!cube) return matches(image_at(level), width, height, depth, format);
        for (const auto &levels : *texture.cube_levels)
            if (!matches(levels[level], width, height, depth, format)) return false;
        return true;
    };

    GLint level = sample.level;
    if (!fetch) {
        const auto min = sampler ? sampler->min_filter : texture.min_filter;
        const auto mag = sampler ? sampler->mag_filter : texture.mag_filter;
        if (mag != GL_NEAREST || (min != GL_NEAREST && min != GL_NEAREST_MIPMAP_NEAREST)) return true;
        const auto &base = image_at(0);
        if (!complete(0, base.width, base.height, base.depth, base.requested_format)) return true;
        unsigned last = 0;
        if (min == GL_NEAREST_MIPMAP_NEAREST) {
            UINT w = base.width, h = base.height, d = base.depth;
            const auto max_levels = texture.immutable_levels ? texture.immutable_levels : max_texture_levels;
            while ((w > 1 || h > 1 || (volume && d > 1)) && last + 1 < max_levels) {
                w = std::max(1u, w / 2);
                h = std::max(1u, h / 2);
                if (volume) d = std::max(1u, d / 2);
                if (!complete(++last, w, h, d, base.requested_format)) return true;
            }
        }
        level = static_cast<GLint>(std::floor(std::clamp(sample.lod, 0.0f, float(last)) + 0.5f));
    }
    if (level < 0 || level >= GLint(max_texture_levels)) return true;
    const auto &image = image_at(level);
    const auto format = core_integer_format(image.requested_format);
    if (!image.rgba() || format.sampler_type != sample.integer_type) return true;
    if (!fetch) {
        const auto point = [](float value, UINT extent, GLenum wrap) {
            return core_wrapped_texel(static_cast<int>(std::floor(core_sample_coordinate(value, wrap) * extent)),
                                      extent, wrap);
        };
        coordinates[0] = point(s, image.width, cube ? GL_CLAMP_TO_EDGE : sampler ? sampler->wrap_s : texture.wrap_s);
        if (sample.target != GL_TEXTURE_1D)
            coordinates[1] = point(t, image.height, cube ? GL_CLAMP_TO_EDGE : sampler ? sampler->wrap_t : texture.wrap_t);
        if (volume) coordinates[2] = point(sample.r, image.depth, sampler ? sampler->wrap_r : texture.wrap_r);
        else if (layered)
            coordinates[2] = static_cast<GLint>(std::clamp(std::floor(sample.r + 0.5f), 0.0f, float(image.depth - 1)));
    }
    if (coordinates[0] < 0 || UINT(coordinates[0]) >= image.width ||
        coordinates[1] < 0 || UINT(coordinates[1]) >= image.height ||
        coordinates[2] < 0 || UINT(coordinates[2]) >= image.depth) return true;

    // The existing graphics subset resolves draw-invariant coordinates on
    // the host. Upload the selected face/slice as a typed 2D SRV and issue a
    // typed Load so all 32 bits survive until an explicit GLSL conversion.
    auto &drawable = *current->drawable;
    auto &device = *drawable.device;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = image.width;
    desc.Height = image.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = format.dxgi;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    const UINT pitch = image.width * 4;
    D3D11_SUBRESOURCE_DATA data{image.rgba() + size_t(coordinates[2]) * image.height * pitch, pitch, 0};
    ID3D11Texture2D *raw_image = nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    HRESULT hr = device.CreateTexture2D(&desc, &data, &raw_image);
    CoreResource<ID3D11Texture2D> resource(raw_image);
    if (SUCCEEDED(hr)) hr = device.CreateShaderResourceView(resource.get(), nullptr, &view);
    CoreResource<ID3D11ShaderResourceView> resource_view(view);
    if (FAILED(hr) || !create_core_integer_texture_shader(program, device)) {
        set_error(hr == E_OUTOFMEMORY ? GL_OUT_OF_MEMORY : GL_INVALID_OPERATION);
        return false;
    }
    struct Constants {
        GLint x, y;
        UINT red_only;
        float divisor;
        std::array<float, 4> matched, unmatched;
    };
    auto *&buffer = drawable.core_integer_texture_buffer;
    if (!buffer) {
        D3D11_BUFFER_DESC buffer_desc{};
        buffer_desc.ByteWidth = sizeof(Constants);
        buffer_desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device.CreateBuffer(&buffer_desc, nullptr, &buffer))) {
            set_error(GL_OUT_OF_MEMORY);
            return false;
        }
    }
    const Constants constants{coordinates[0], coordinates[1], format.format == GL_RED_INTEGER,
                              sample.divisor, sample.matched, sample.unmatched};
    auto *queue = drawable.immediate;
    queue->UpdateSubresource(buffer, 0, nullptr, &constants, 0, 0);
    queue->PSSetConstantBuffers(0, 1, &buffer);
    queue->PSSetShaderResources(0, 1, &view);
    queue->PSSetShader(program.integer_texture_shader.get(), nullptr, 0);
    return true;
}

template<class Scalar>
float core_vertex_component(const GLubyte *bytes, bool normalized)
{
    Scalar value;
    memcpy(&value, bytes, sizeof(value));
    if constexpr (std::is_integral_v<Scalar>) {
        if (normalized)
            return static_cast<float>(std::max(-1.0, double(value) / std::numeric_limits<Scalar>::max()));
    }
    return static_cast<float>(value);
}

float core_fetch_vertex_component(const GLubyte *bytes, const CoreAttribute &attribute)
{
    switch (attribute.type) {
    case GL_BYTE: return core_vertex_component<GLbyte>(bytes, attribute.normalized);
    case GL_UNSIGNED_BYTE: return core_vertex_component<GLubyte>(bytes, attribute.normalized);
    case GL_SHORT: return core_vertex_component<GLshort>(bytes, attribute.normalized);
    case GL_UNSIGNED_SHORT: return core_vertex_component<GLushort>(bytes, attribute.normalized);
    case GL_INT: return core_vertex_component<GLint>(bytes, attribute.normalized);
    case GL_UNSIGNED_INT: return core_vertex_component<GLuint>(bytes, attribute.normalized);
    default: return core_vertex_component<GLfloat>(bytes, false);
    }
}

template<class Index>
void draw_core_vertices(GLenum mode, GLsizei count, GLuint last, Index at,
                        const std::vector<GLsizei> *segment_ends = nullptr, GLuint instance = 0, GLuint base_instance = 0)
{
    auto &s = current->programmable;
    if (!count) return;
    if (!s.vao || !s.program || !s.programs[s.program].linked) {
        set_error(GL_INVALID_OPERATION); return;
    }
    auto &p = s.programs[s.program];
    if (p.compute) { set_error(GL_INVALID_OPERATION); return; }
    const auto &vao = s.arrays.at(s.vao);
    auto &feedback = s.feedback();
    const bool capturing = feedback.active && !feedback.paused;
    const int feedback_attribute = capturing ? p.feedback_attribute : -1;
    for (int index : {p.position, p.color, p.texcoord, feedback_attribute}) {
        if (index < 0) continue;
        const auto &attribute = vao.attributes[index];
        const auto &binding = vao.bindings[attribute.binding];
        const auto &buffer = binding.buffer.object;
        const size_t width = attribute.components * core_vertex_component_size(attribute.type);
        const size_t bytes = buffer ? buffer->size() : 0;
        const uint64_t last_index = binding.divisor ? uint64_t(base_instance) + instance / binding.divisor : last;
        if (!attribute.enabled || attribute.integer != (p.input_types[index] != GL_FLOAT) ||
            !buffer || buffer->blocks_gpu_access() ||
            (capturing && buffer == feedback.binding.object) ||
            binding.offset > bytes || attribute.relative_offset > bytes - binding.offset ||
            width > bytes - binding.offset - attribute.relative_offset ||
            (binding.stride && last_index > (bytes - binding.offset - attribute.relative_offset - width) / binding.stride)) {
            set_error(GL_INVALID_OPERATION); return;
        }
    }
    auto color = p.instance_color.enabled ?
        (int64_t(instance) == p.instance_color.value ? p.instance_color.matched : p.instance_color.unmatched) :
        p.fragment_color;
    if (p.texture_expression.interpolated) color = {0, 0, 0, 1};
    else if (p.texture_expression.mode == CoreSampleMode::size) color = core_integer_texture_size(p.texture_expression);
    else if (p.texture_expression.integer_type) color = p.texture_expression.comparisons.empty() ?
        std::array<float, 4>{0, 0, 0, 1} : p.texture_expression.unmatched;
    else if (p.texture_expression.mode != CoreSampleMode::none) color = evaluate_core_texture(p);
    if (!p.fragment_block.empty()) {
        const auto &binding = s.uniform_buffers[p.block_binding];
        const auto &buffer = binding.buffer.object;
        if (!buffer || buffer->blocks_gpu_access() || binding.offset > buffer->size() ||
            sizeof(color) > buffer->size() - binding.offset ||
            (binding.size && (binding.size < sizeof(color) || binding.size > buffer->size() - binding.offset))) {
            set_error(GL_INVALID_OPERATION);
            return;
        }
        memcpy(color.data(), buffer->data() + binding.offset, sizeof(color));
    }
    const auto fetch = [&](int index, GLuint vertex, float *out) {
        const auto &attribute = vao.attributes[index];
        const auto &binding = vao.bindings[attribute.binding];
        const size_t offset = binding.offset + attribute.relative_offset +
            (binding.divisor ? size_t(base_instance) + instance / binding.divisor : vertex) * binding.stride;
        out[3] = 1;
        const auto *components = binding.buffer.object->data() + offset;
        const size_t component_size = core_vertex_component_size(attribute.type);
        for (GLint i = 0; i < attribute.components; ++i)
            out[i] = core_fetch_vertex_component(components + i * component_size, attribute);
    };
    const auto vertex_at = [&](GLsizei i) {
        ArrayVertex vertex{};
        fetch(p.position, at(i), vertex.position);
        if (p.position_xy_only) {
            vertex.position[2] = p.position_zw[0];
            vertex.position[3] = p.position_zw[1];
        }
        if (p.instance_transform.enabled)
            vertex.position[0] = vertex.position[0] * p.instance_transform.x_scale + instance +
                                 p.instance_transform.x_bias;
        if (p.texcoord >= 0) {
            fetch(p.texcoord, at(i), vertex.uv);
            vertex.uv[2] = 0;
            vertex.uv[3] = 1;
        }
        if (p.color >= 0) fetch(p.color, at(i), vertex.color);
        else std::copy(color.begin(), color.end(), vertex.color);
        return vertex;
    };
    if (s.draw_framebuffer) {
        ListLock<false> lock(current->list_space->texture_lock);
        if (core_framebuffer_status(s.framebuffers.at(s.draw_framebuffer)) != GL_FRAMEBUFFER_COMPLETE) {
            set_error(GL_INVALID_FRAMEBUFFER_OPERATION);
            return;
        }
    }
    if (capturing) {
        if (mode != feedback.mode || segment_ends) { set_error(GL_INVALID_OPERATION); return; }
        auto &buffer = *feedback.binding.object;
        const size_t width = p.feedback_components * sizeof(float);
        const GLsizei primitive = mode == GL_TRIANGLES ? 3 : mode == GL_LINES ? 2 : 1;
        const GLsizei captured = count - count % primitive;
        if (feedback.offset > buffer.size() || size_t(captured) > (buffer.size() - feedback.offset) / width) {
            set_error(GL_INVALID_OPERATION); return;
        }
        for (GLsizei i = 0; i < captured; ++i) {
            float varying[4]{};
            if (feedback_attribute >= 0) fetch(feedback_attribute, at(i), varying);
            else {
                const auto vertex = vertex_at(i);
                std::copy_n(vertex.position, 4, varying);
            }
            memcpy(buffer.data() + feedback.offset, varying, width);
            feedback.offset += width;
        }
    }
    if (current->rasterizer_discard) return;
    GLsizei begin = 0;
    const auto submit = [&](GLsizei end) {
        if (end > begin)
            submit_array_draw(mode, end - begin,
                              array_vertex | array_color | (p.texcoord >= 0 ? unsigned(array_texcoord) : 0u),
                              [&](GLsizei i) { return vertex_at(begin + i); });
        if (end < count) begin = end + 1;
    };
    if (segment_ends)
        for (GLsizei end : *segment_ends) submit(end);
    submit(count);
}

bool core_draw_mode(GLenum mode)
{
    if (mode <= GL_TRIANGLE_FAN) return true;
    set_error(GL_INVALID_ENUM);
    return false;
}

void draw_core_arrays(GLenum mode, GLuint first, GLsizei count, GLsizei instances, GLuint base_instance)
{
    if (!core_draw_mode(mode)) return;
    if (count < 0 || instances < 0) { set_error(GL_INVALID_VALUE); return; }
    if (!count || !instances) return;
    const uint64_t last = uint64_t(first) + count - 1;
    if (last > UINT32_MAX) { set_error(GL_INVALID_OPERATION); return; }
    for (GLsizei instance = 0; instance < instances; ++instance)
        draw_core_vertices(mode, count, static_cast<GLuint>(last),
                           [first](GLsizei i) { return first + GLuint(i); },
                           nullptr, instance, base_instance);
}

void draw_core(GLenum mode, GLint first, GLsizei count)
{
    draw_core_arrays(mode, first, count, 1, 0);
}

void APIENTRY coreDrawArraysInstancedBaseInstance(GLenum mode, GLint first, GLsizei count,
                                                 GLsizei instances, GLuint base_instance)
{
    if (first < 0) { set_error(GL_INVALID_VALUE); return; }
    draw_core_arrays(mode, first, count, instances, base_instance);
}

void APIENTRY coreDrawArraysInstanced(GLenum mode, GLint first, GLsizei count, GLsizei instances)
{
    coreDrawArraysInstancedBaseInstance(mode, first, count, instances, 0);
}

void APIENTRY corePrimitiveRestartIndex(GLuint index)
{
    current->programmable.restart_index = index;
}

unsigned core_index_size(GLenum type)
{
    switch (type) {
    case GL_UNSIGNED_BYTE: return 1;
    case GL_UNSIGNED_SHORT: return 2;
    case GL_UNSIGNED_INT: return 4;
    default: set_error(GL_INVALID_ENUM); return 0;
    }
}

void draw_core_indexed(GLenum mode, GLsizei count, GLenum type, size_t offset,
                       GLsizei instances, GLint base_vertex, GLuint base_instance)
{
    if (!core_draw_mode(mode)) return;
    const size_t width = core_index_size(type);
    if (!width) return;
    if (count < 0 || instances < 0) { set_error(GL_INVALID_VALUE); return; }
    if (!count || !instances) return;
    const auto &state = current->programmable;
    if (!state.vao) { set_error(GL_INVALID_OPERATION); return; }
    const auto &buffer = state.arrays.at(state.vao).elements.object;
    if (!buffer || buffer->blocks_gpu_access() || offset > buffer->size() ||
        size_t(count) > (buffer->size() - offset) / width) {
        set_error(GL_INVALID_OPERATION); return;
    }
    const auto raw_index = [&](GLsizei i) {
        GLuint index = 0;
        memcpy(&index, buffer->data() + offset + size_t(i) * width, width);
        return index;
    };
    GLuint last = 0;
    std::vector<GLsizei> segments;
    for (GLsizei i = 0; i < count; ++i) {
        const GLuint index = raw_index(i);
        if (state.primitive_restart && index == state.restart_index) {
            segments.push_back(i);
            continue;
        }
        const auto adjusted = int64_t(index) + base_vertex;
        if (adjusted < 0) { set_error(GL_INVALID_OPERATION); return; }
        last = std::max(last, static_cast<GLuint>(adjusted));
    }
    if (segments.size() == size_t(count)) return;
    const auto index_at = [&](GLsizei i) { return static_cast<GLuint>(int64_t(raw_index(i)) + base_vertex); };
    for (GLsizei instance = 0; instance < instances; ++instance)
        draw_core_vertices(mode, count, last, index_at, segments.empty() ? nullptr : &segments,
                           instance, base_instance);
}

void draw_core_elements(GLenum mode, GLsizei count, GLenum type, const void *indices)
{
    draw_core_indexed(mode, count, type, reinterpret_cast<uintptr_t>(indices), 1, 0, 0);
}

void APIENTRY coreDrawElementsInstancedBaseVertexBaseInstance(GLenum mode, GLsizei count, GLenum type,
                                                             const void *indices, GLsizei instances,
                                                             GLint base_vertex, GLuint base_instance)
{
    draw_core_indexed(mode, count, type, reinterpret_cast<uintptr_t>(indices), instances, base_vertex, base_instance);
}

void APIENTRY coreDrawElementsInstanced(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                       GLsizei instances)
{
    coreDrawElementsInstancedBaseVertexBaseInstance(mode, count, type, indices, instances, 0, 0);
}

void APIENTRY coreDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                        GLint base_vertex)
{
    coreDrawElementsInstancedBaseVertexBaseInstance(mode, count, type, indices, 1, base_vertex, 0);
}

void APIENTRY coreDrawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                                 GLsizei instances, GLint base_vertex)
{
    coreDrawElementsInstancedBaseVertexBaseInstance(mode, count, type, indices, instances, base_vertex, 0);
}

void APIENTRY coreDrawElementsInstancedBaseInstance(GLenum mode, GLsizei count, GLenum type, const void *indices,
                                                   GLsizei instances, GLuint base_instance)
{
    coreDrawElementsInstancedBaseVertexBaseInstance(mode, count, type, indices, instances, 0, base_instance);
}

void APIENTRY coreDrawRangeElements(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type,
                                   const void *indices)
{
    if (end < start) { set_error(GL_INVALID_VALUE); return; }
    draw_core_elements(mode, count, type, indices);
}

void APIENTRY coreDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count,
                                             GLenum type, const void *indices, GLint base_vertex)
{
    if (end < start) { set_error(GL_INVALID_VALUE); return; }
    coreDrawElementsBaseVertex(mode, count, type, indices, base_vertex);
}

void APIENTRY coreMultiDrawElementsBaseVertex(GLenum mode, const GLsizei *count, GLenum type,
                                             const void *const *indices, GLsizei draws, const GLint *base_vertex)
{
    if (!core_draw_mode(mode) || !core_index_size(type)) return;
    if (draws < 0) { set_error(GL_INVALID_VALUE); return; }
    for (GLsizei i = 0; i < draws; ++i) {
        if (count[i] < 0) { set_error(GL_INVALID_VALUE); return; }
    }
    for (GLsizei i = 0; i < draws; ++i)
        coreDrawElementsBaseVertex(mode, count[i], type, indices[i], base_vertex[i]);
}

struct CoreArraysIndirect { GLuint count, instances, first, base_instance; };
struct CoreElementsIndirect { GLuint count, instances, first_index; GLint base_vertex; GLuint base_instance; };
static_assert(sizeof(CoreArraysIndirect) == 16 && sizeof(CoreElementsIndirect) == 20);

template<class Command, class Draw>
void core_multi_indirect(const void *indirect, GLsizei count, GLsizei stride, Draw draw)
{
    if (count < 0 || stride < 0 || (stride && (stride & 3))) { set_error(GL_INVALID_VALUE); return; }
    const auto &buffer = current->programmable.draw_indirect_buffer.object;
    const size_t offset = reinterpret_cast<uintptr_t>(indirect);
    const size_t step = stride ? size_t(stride) : sizeof(Command);
    if (!buffer || buffer->blocks_gpu_access() || (offset & 3) || offset > buffer->size() ||
        (count && (sizeof(Command) > buffer->size() - offset ||
         size_t(count - 1) > (buffer->size() - offset - sizeof(Command)) / step))) {
        set_error(GL_INVALID_OPERATION); return;
    }
    for (GLsizei i = 0; i < count; ++i) {
        Command command{};
        memcpy(&command, buffer->data() + offset + size_t(i) * step, sizeof(command));
        if (command.count > INT_MAX || command.instances > INT_MAX) {
            set_error(GL_INVALID_OPERATION); return;
        }
        draw(command);
    }
}

void APIENTRY coreMultiDrawArraysIndirect(GLenum mode, const void *indirect, GLsizei count, GLsizei stride)
{
    if (!core_draw_mode(mode)) return;
    core_multi_indirect<CoreArraysIndirect>(indirect, count, stride, [mode](const auto &command) {
        draw_core_arrays(mode, command.first, command.count, command.instances, command.base_instance);
    });
}

void APIENTRY coreMultiDrawElementsIndirect(GLenum mode, GLenum type, const void *indirect,
                                           GLsizei count, GLsizei stride)
{
    if (!core_draw_mode(mode)) return;
    const size_t width = core_index_size(type);
    if (!width) return;
    core_multi_indirect<CoreElementsIndirect>(indirect, count, stride, [&](const auto &command) {
        draw_core_indexed(mode, command.count, type, size_t(command.first_index) * width,
                          command.instances, command.base_vertex, command.base_instance);
    });
}

void APIENTRY coreDrawArraysIndirect(GLenum mode, const void *indirect)
{
    coreMultiDrawArraysIndirect(mode, indirect, 1, 0);
}

void APIENTRY coreDrawElementsIndirect(GLenum mode, GLenum type, const void *indirect)
{
    coreMultiDrawElementsIndirect(mode, type, indirect, 1, 0);
}

GLsizei core_indirect_count(GLintptr offset, GLsizei max_count)
{
    if (max_count < 0) { set_error(GL_INVALID_VALUE); return -1; }
    const auto &buffer = current->programmable.parameter_buffer.object;
    if (!buffer || buffer->blocks_gpu_access() || offset < 0 || (offset & 3) ||
        size_t(offset) > buffer->size() || sizeof(GLuint) > buffer->size() - size_t(offset)) {
        set_error(GL_INVALID_OPERATION);
        return -1;
    }
    GLuint count = 0;
    memcpy(&count, buffer->data() + offset, sizeof(count));
    return static_cast<GLsizei>(std::min(count, static_cast<GLuint>(max_count)));
}

void APIENTRY coreMultiDrawArraysIndirectCount(GLenum mode, const void *indirect, GLintptr offset,
                                               GLsizei max_count, GLsizei stride)
{
    const auto count = core_indirect_count(offset, max_count);
    if (count >= 0) coreMultiDrawArraysIndirect(mode, indirect, count, stride);
}

void APIENTRY coreMultiDrawElementsIndirectCount(GLenum mode, GLenum type, const void *indirect,
                                                 GLintptr offset, GLsizei max_count, GLsizei stride)
{
    const auto count = core_indirect_count(offset, max_count);
    if (count >= 0) coreMultiDrawElementsIndirect(mode, type, indirect, count, stride);
}

CoreQueryPtr create_core_query(D3D11_QUERY type)
{
    D3D11_QUERY_DESC desc{type, 0};
    ID3D11Query *query = nullptr;
    if (FAILED(current->drawable->device->CreateQuery(&desc, &query))) {
        set_error(GL_INVALID_OPERATION);
        return {};
    }
    return CoreQueryPtr(query);
}

HRESULT poll_core_query(ID3D11DeviceContext *queue, ID3D11Query *query,
                        void *result, UINT size, GLuint64 timeout_ns)
{
    const auto start = GetTickCount64();
    const auto timeout_ms = timeout_ns / 1000000 + (timeout_ns % 1000000 != 0);
    for (;;) {
        const auto hr = queue->GetData(query, result, size, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr != S_FALSE || GetTickCount64() - start >= timeout_ms)
            return hr;
        Sleep(1);
    }
}

alignas(8) LONG64 core_sync_serial = 0;

std::shared_ptr<CoreGpuFence> find_core_fence(const void *sync)
{
    ListLock<false> lock(current->list_space->fence_lock);
    const auto &fences = current->list_space->fences;
    const auto found = fences.find(reinterpret_cast<UINT_PTR>(sync));
    return found == fences.end() ? nullptr : found->second;
}

GLsync APIENTRY coreFenceSync(GLenum condition, GLbitfield flags)
{
    if (condition != GL_SYNC_GPU_COMMANDS_COMPLETE) { set_error(GL_INVALID_ENUM); return nullptr; }
    if (flags) { set_error(GL_INVALID_VALUE); return nullptr; }
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return nullptr;
    auto event = create_core_query(D3D11_QUERY_EVENT);
    if (!event) return nullptr;
    auto *queue = current->drawable->immediate;
    queue->End(event.get());
    queue->AddRef();
    auto fence = std::make_shared<CoreGpuFence>();
    fence->event = std::move(event);
    fence->queue.reset(queue);
    fence->backend = current->backend;
    const auto id = static_cast<UINT_PTR>(InterlockedIncrement64(&core_sync_serial));
    ListLock<true> lock(current->list_space->fence_lock);
    current->list_space->fences.emplace(id, std::move(fence));
    return reinterpret_cast<GLsync>(id);
}

GLboolean APIENTRY coreIsSync(GLsync sync)
{
    return find_core_fence(sync) ? GL_TRUE : GL_FALSE;
}

GLenum APIENTRY coreClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout)
{
    const auto fence = find_core_fence(sync);
    if (!fence || (flags & ~GL_SYNC_FLUSH_COMMANDS_BIT)) {
        set_error(GL_INVALID_VALUE);
        return GL_WAIT_FAILED;
    }
    if (fence->backend != current->backend) {
        set_error(GL_INVALID_OPERATION);
        return GL_WAIT_FAILED;
    }
    BackendLock backing(current->backend);
    auto *queue = fence->queue.get();
    auto *event = fence->event.get();
    const auto status = queue->GetData(event, nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    if (status == S_OK) return GL_ALREADY_SIGNALED;
    if (FAILED(status)) { set_error(GL_INVALID_OPERATION); return GL_WAIT_FAILED; }
    if ((flags & GL_SYNC_FLUSH_COMMANDS_BIT) && queue == current->drawable->immediate) queue->Flush();
    const auto waited = poll_core_query(queue, event, nullptr, 0, timeout);
    if (waited == S_OK) return GL_CONDITION_SATISFIED;
    if (waited == S_FALSE) return GL_TIMEOUT_EXPIRED;
    set_error(GL_INVALID_OPERATION);
    return GL_WAIT_FAILED;
}

void APIENTRY coreWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout)
{
    const auto fence = find_core_fence(sync);
    if (!fence || flags || timeout != GL_TIMEOUT_IGNORED) { set_error(GL_INVALID_VALUE); return; }
    if (fence->backend != current->backend) { set_error(GL_INVALID_OPERATION); return; }
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return;
    auto *producer = fence->queue.get();
    // Commands issued to the same immediate queue already follow the event.
    if (producer == current->drawable->immediate) return;
    producer->Flush();
    if (poll_core_query(producer, fence->event.get(), nullptr, 0, GL_TIMEOUT_IGNORED) != S_OK)
        set_error(GL_INVALID_OPERATION);
}

void APIENTRY coreGetSynciv(GLsync sync, GLenum pname, GLsizei count, GLsizei *length, GLint *out)
{
    const auto fence = find_core_fence(sync);
    if (!fence || count < 0) { set_error(GL_INVALID_VALUE); return; }
    GLint value;
    switch (pname) {
    case GL_OBJECT_TYPE: value = GL_SYNC_FENCE; break;
    case GL_SYNC_CONDITION: value = GL_SYNC_GPU_COMMANDS_COMPLETE; break;
    case GL_SYNC_FLAGS: value = 0; break;
    case GL_SYNC_STATUS: {
        if (fence->backend != current->backend) { set_error(GL_INVALID_OPERATION); return; }
        BackendLock backing(current->backend);
        const auto status = fence->queue->GetData(fence->event.get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (FAILED(status)) { set_error(GL_INVALID_OPERATION); return; }
        value = status == S_OK ? GL_SIGNALED : GL_UNSIGNALED;
        break;
    }
    default: set_error(GL_INVALID_ENUM); return;
    }
    if (out && count) *out = value;
    if (length) *length = out && count ? 1 : 0;
}

void APIENTRY coreDeleteSync(GLsync sync)
{
    if (!sync) return;
    ListLock<true> lock(current->list_space->fence_lock);
    if (!current->list_space->fences.erase(reinterpret_cast<UINT_PTR>(sync))) set_error(GL_INVALID_VALUE);
}

GLuint *core_active_query(GLenum target)
{
    auto &state = current->programmable;
    switch (target) {
    case GL_SAMPLES_PASSED: return &state.active_occlusion;
    case GL_TIME_ELAPSED: return &state.active_timer;
    default: set_error(GL_INVALID_ENUM); return nullptr;
    }
}

void APIENTRY coreGenQueries(GLsizei count, GLuint *ids)
{
    core_names(current->programmable.queries, count, ids);
}

void APIENTRY coreDeleteQueries(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &queries = current->programmable.queries;
    for (GLsizei i = 0; i < count; ++i) {
        const auto it = queries.find(ids[i]);
        if (it == queries.end()) continue;
        if (it->second.active) it->second.deleted = true;
        else queries.erase(it);
        current->debug.labels.erase({GL_QUERY, ids[i]});
    }
}

void APIENTRY coreBeginQuery(GLenum target, GLuint id)
{
    auto *active = core_active_query(target);
    if (!active) return;
    auto &queries = current->programmable.queries;
    const auto it = queries.find(id);
    if (*active || it == queries.end() || it->second.active ||
        (it->second.target && it->second.target != target)) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return;
    const bool timer = target == GL_TIME_ELAPSED;
    auto result = create_core_query(timer ? D3D11_QUERY_TIMESTAMP_DISJOINT : D3D11_QUERY_OCCLUSION);
    if (!result) return;
    CoreQueryPtr start, end;
    if (timer) {
        start = create_core_query(D3D11_QUERY_TIMESTAMP);
        end = create_core_query(D3D11_QUERY_TIMESTAMP);
        if (!start || !end) return;
    }
    auto *queue = current->drawable->immediate;
    queue->Begin(result.get());
    if (timer) queue->End(start.get());
    it->second = {target, std::move(result), std::move(start), std::move(end), queue, true};
    *active = id;
}

void APIENTRY coreEndQuery(GLenum target)
{
    auto *active = core_active_query(target);
    if (!active) return;
    if (!*active) { set_error(GL_INVALID_OPERATION); return; }
    auto &query = current->programmable.queries.at(*active);
    BackendLock backing(current->backend, current->drawable, current->handle);
    auto *queue = current->drawable->immediate;
    if (!queue || queue != query.queue) { set_error(GL_INVALID_OPERATION); return; }
    if (query.end) queue->End(query.end.get());
    queue->End(query.result.get());
    query.active = false;
    if (query.deleted) current->programmable.queries.erase(*active);
    *active = 0;
}

GLboolean APIENTRY coreIsQuery(GLuint id)
{
    const auto &queries = current->programmable.queries;
    const auto it = queries.find(id);
    return it != queries.end() && it->second.target != 0 && !it->second.deleted;
}

void APIENTRY coreQueryCounter(GLuint id, GLenum target)
{
    if (target != GL_TIMESTAMP) { set_error(GL_INVALID_ENUM); return; }
    auto &queries = current->programmable.queries;
    const auto it = queries.find(id);
    if (it == queries.end() || it->second.active ||
        (it->second.target && it->second.target != target)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    BackendLock backing(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return;
    auto timing = create_core_query(D3D11_QUERY_TIMESTAMP_DISJOINT);
    auto timestamp = create_core_query(D3D11_QUERY_TIMESTAMP);
    if (!timing || !timestamp) return;
    auto *queue = current->drawable->immediate;
    queue->Begin(timing.get());
    queue->End(timestamp.get());
    queue->End(timing.get());
    it->second = {target, std::move(timing), {}, std::move(timestamp), queue, false};
}

void APIENTRY coreGetQueryiv(GLenum target, GLenum name, GLint *out)
{
    const GLuint inactive = 0;
    const auto *active = target == GL_TIMESTAMP ? &inactive : core_active_query(target);
    if (!active) return;
    if (name == GL_CURRENT_QUERY) *out = *active;
    else if (name == GL_QUERY_COUNTER_BITS) *out = 64;
    else set_error(GL_INVALID_ENUM);
}

bool core_query_value(GLuint id, GLenum name, GLuint64 &out)
{
    if (name != GL_QUERY_RESULT && name != GL_QUERY_RESULT_AVAILABLE) {
        set_error(GL_INVALID_ENUM);
        return false;
    }
    const auto &queries = current->programmable.queries;
    const auto it = queries.find(id);
    if (it == queries.end() || it->second.active || !it->second.result) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    const auto &query = it->second;
    BackendLock backing(current->backend, current->drawable, current->handle);
    auto *queue = current->drawable->immediate;
    if (!queue || queue != query.queue) { set_error(GL_INVALID_OPERATION); return false; }
    if (name == GL_QUERY_RESULT_AVAILABLE) {
        const auto hr = queue->GetData(query.result.get(), nullptr, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (FAILED(hr)) { set_error(GL_INVALID_OPERATION); return false; }
        out = hr == S_OK;
        return true;
    }
    queue->Flush();
    const auto read = [&](ID3D11Query *resource, auto &value) {
        if (poll_core_query(queue, resource, &value, sizeof(value), UINT64_MAX) == S_OK)
            return true;
        set_error(GL_INVALID_OPERATION);
        return false;
    };
    if (query.target == GL_SAMPLES_PASSED) return read(query.result.get(), out);
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT timing{};
    UINT64 start = 0, end = 0;
    if (!read(query.result.get(), timing) || !read(query.end.get(), end) ||
        (query.start && !read(query.start.get(), start))) return false;
    const double ns = timing.Disjoint || !timing.Frequency || end < start ? 0 :
        static_cast<double>(end - start) * 1.0e9 / timing.Frequency;
    out = ns >= static_cast<double>(UINT64_MAX) ? UINT64_MAX : static_cast<GLuint64>(ns);
    return true;
}

template<class T>
void core_get_query_object(GLuint id, GLenum name, T *out)
{
    GLuint64 value;
    if (core_query_value(id, name, value))
        *out = static_cast<T>(std::min<GLuint64>(value, std::numeric_limits<T>::max()));
}

void APIENTRY coreGetQueryObjectiv(GLuint id, GLenum name, GLint *out)
{
    core_get_query_object(id, name, out);
}

void APIENTRY coreGetQueryObjectuiv(GLuint id, GLenum name, GLuint *out)
{
    core_get_query_object(id, name, out);
}

void APIENTRY coreGetQueryObjecti64v(GLuint id, GLenum name, GLint64 *out)
{
    core_get_query_object(id, name, out);
}

void APIENTRY coreGetQueryObjectui64v(GLuint id, GLenum name, GLuint64 *out)
{
    core_get_query_object(id, name, out);
}

void APIENTRY coreGenerateMipmap(GLenum target)
{
    if (target != GL_TEXTURE_2D) { set_error(GL_INVALID_ENUM); return; }
    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(target);
    const auto &base = texture.levels[0];
    if (!base.rgba() || core_integer_format(base.requested_format).type) {
        set_error(GL_INVALID_OPERATION);
        return;
    }
    std::array<TextureLevel, max_texture_levels> generated{};
    const auto *source = &base;
    unsigned last = 0;
    while ((source->width > 1 || source->height > 1) &&
           (!texture.immutable_levels || last + 1 < texture.immutable_levels)) {
        auto &dest = generated[++last];
        dest.width = std::max(1u, source->width / 2);
        dest.height = std::max(1u, source->height / 2);
        dest.format = base.format;
        dest.requested_format = base.requested_format;
        std::unique_ptr<GLubyte[]> bytes(new (std::nothrow) GLubyte[size_t(dest.width) * dest.height * 4]);
        if (!bytes) { set_error(GL_OUT_OF_MEMORY); return; }
        dest.replace(std::move(bytes));
        for (UINT y = 0; y < dest.height; ++y) {
            for (UINT x = 0; x < dest.width; ++x) {
                unsigned sum[4]{};
                unsigned count = 0;
                for (UINT sy = y * source->height / dest.height;
                     sy < (y + 1) * source->height / dest.height; ++sy) {
                    for (UINT sx = x * source->width / dest.width;
                         sx < (x + 1) * source->width / dest.width; ++sx) {
                        const auto *pixel = source->rgba() + (size_t(sy) * source->width + sx) * 4;
                        for (unsigned c = 0; c < 4; ++c) sum[c] += pixel[c];
                        ++count;
                    }
                }
                auto *pixel = dest.rgba() + (size_t(y) * dest.width + x) * 4;
                for (unsigned c = 0; c < 4; ++c) pixel[c] = (sum[c] + count / 2) / count;
            }
        }
        source = &dest;
    }
    for (unsigned level = 1; level <= last; ++level) {
        auto &dest = texture.levels[level];
        auto &image = generated[level];
        if (texture.immutable_levels) {
            memcpy(dest.rgba(), image.rgba(), size_t(image.width) * image.height * 4);
        } else std::swap(dest.pixels, image.pixels);
        mark_texture_level(texture, dest);
        dest.width = image.width;
        dest.height = image.height;
        dest.format = image.format;
        dest.requested_format = image.requested_format;
    }
    texture.revision = InterlockedIncrement64(&image_revision);
}

void APIENTRY coreGenSamplers(GLsizei count, GLuint *ids)
{
    core_names(current->programmable.samplers, count, ids);
}

GLboolean APIENTRY coreIsSampler(GLuint id)
{
    return current->programmable.samplers.count(id) ? GL_TRUE : GL_FALSE;
}

void APIENTRY coreDeleteSamplers(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    for (GLsizei i = 0; i < count; ++i) {
        if (state.sampler == ids[i]) state.sampler = 0;
        state.samplers.erase(ids[i]);
        current->debug.labels.erase({GL_SAMPLER, ids[i]});
    }
}

void APIENTRY coreBindSampler(GLuint unit, GLuint id)
{
    auto &state = current->programmable;
    if (unit != 0) { set_error(GL_INVALID_VALUE); return; }
    if (id && !state.samplers.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    state.sampler = id;
}

CoreSampler *core_sampler_object(GLuint id)
{
    auto &objects = current->programmable.samplers;
    const auto it = objects.find(id);
    if (it != objects.end()) return &it->second;
    set_error(GL_INVALID_OPERATION);
    return nullptr;
}

void core_set_sampler_scalar(CoreSampler &sampler, GLenum name, double value)
{
    if (!std::isfinite(value)) { set_error(GL_INVALID_VALUE); return; }
    switch (name) {
    case GL_TEXTURE_MIN_LOD: sampler.min_lod = static_cast<GLfloat>(value); return;
    case GL_TEXTURE_MAX_LOD: sampler.max_lod = static_cast<GLfloat>(value); return;
    case GL_TEXTURE_LOD_BIAS: sampler.lod_bias = static_cast<GLfloat>(value); return;
    }
    const double rounded = std::round(value);
    if (rounded < 0 || rounded > UINT_MAX) { set_error(GL_INVALID_ENUM); return; }
    const auto param = static_cast<GLenum>(rounded);
    switch (name) {
    case GL_TEXTURE_MIN_FILTER:
        if (param == GL_NEAREST || param == GL_LINEAR ||
            (param >= GL_NEAREST_MIPMAP_NEAREST && param <= GL_LINEAR_MIPMAP_LINEAR)) {
            sampler.min_filter = param;
            return;
        }
        break;
    case GL_TEXTURE_MAG_FILTER:
        if (param == GL_NEAREST || param == GL_LINEAR) { sampler.mag_filter = param; return; }
        break;
    case GL_TEXTURE_WRAP_S: case GL_TEXTURE_WRAP_T: case GL_TEXTURE_WRAP_R:
        if (param == GL_REPEAT || param == GL_MIRRORED_REPEAT ||
            param == GL_CLAMP_TO_EDGE || param == GL_CLAMP_TO_BORDER) {
            auto &axis = name == GL_TEXTURE_WRAP_S ? sampler.wrap_s :
                name == GL_TEXTURE_WRAP_T ? sampler.wrap_t : sampler.wrap_r;
            axis = param;
            return;
        }
        break;
    case GL_TEXTURE_COMPARE_MODE:
        if (param == GL_NONE || param == GL_COMPARE_REF_TO_TEXTURE) {
            sampler.compare_mode = param;
            return;
        }
        break;
    case GL_TEXTURE_COMPARE_FUNC:
        if (param >= GL_NEVER && param <= GL_ALWAYS) { sampler.compare_func = param; return; }
        break;
    }
    set_error(GL_INVALID_ENUM);
}

void APIENTRY coreSamplerParameteri(GLuint id, GLenum name, GLint param)
{
    if (auto *sampler = core_sampler_object(id)) core_set_sampler_scalar(*sampler, name, param);
}

void APIENTRY coreSamplerParameterf(GLuint id, GLenum name, GLfloat param)
{
    if (auto *sampler = core_sampler_object(id)) core_set_sampler_scalar(*sampler, name, param);
}

template<class T>
void core_set_sampler_vector(GLuint id, GLenum name, const T *params, bool integer)
{
    auto *sampler = core_sampler_object(id);
    if (!sampler) return;
    if (name != GL_TEXTURE_BORDER_COLOR) {
        core_set_sampler_scalar(*sampler, name, *params);
        return;
    }
    sampler->integer_border = integer;
    for (unsigned i = 0; i < 4; ++i) {
        double value = params[i];
        if (!integer && std::is_same_v<T, GLint>)
            value = std::max(-1.0, value / INT_MAX);
        sampler->border_values[i] = value;
        sampler->border_color[i] = static_cast<GLfloat>(value);
    }
}

void APIENTRY coreSamplerParameterfv(GLuint id, GLenum name, const GLfloat *params)
{
    core_set_sampler_vector(id, name, params, false);
}

void APIENTRY coreSamplerParameteriv(GLuint id, GLenum name, const GLint *params)
{
    core_set_sampler_vector(id, name, params, false);
}

void APIENTRY coreSamplerParameterIiv(GLuint id, GLenum name, const GLint *params)
{
    core_set_sampler_vector(id, name, params, true);
}

void APIENTRY coreSamplerParameterIuiv(GLuint id, GLenum name, const GLuint *params)
{
    core_set_sampler_vector(id, name, params, true);
}

template<class T>
T core_sampler_convert(double value)
{
    if constexpr (std::is_integral_v<T>) {
        if (std::isnan(value)) return 0;
        return static_cast<T>(std::clamp(std::round(value),
            static_cast<double>(std::numeric_limits<T>::lowest()),
            static_cast<double>(std::numeric_limits<T>::max())));
    } else {
        return static_cast<T>(value);
    }
}

template<class T>
void core_get_sampler_parameter(GLuint id, GLenum name, T *out, bool normalized_border)
{
    const auto *sampler = core_sampler_object(id);
    if (!sampler) return;
    double value;
    switch (name) {
    case GL_TEXTURE_MIN_FILTER: value = sampler->min_filter; break;
    case GL_TEXTURE_MAG_FILTER: value = sampler->mag_filter; break;
    case GL_TEXTURE_WRAP_S: value = sampler->wrap_s; break;
    case GL_TEXTURE_WRAP_T: value = sampler->wrap_t; break;
    case GL_TEXTURE_WRAP_R: value = sampler->wrap_r; break;
    case GL_TEXTURE_MIN_LOD: value = sampler->min_lod; break;
    case GL_TEXTURE_MAX_LOD: value = sampler->max_lod; break;
    case GL_TEXTURE_LOD_BIAS: value = sampler->lod_bias; break;
    case GL_TEXTURE_COMPARE_MODE: value = sampler->compare_mode; break;
    case GL_TEXTURE_COMPARE_FUNC: value = sampler->compare_func; break;
    case GL_TEXTURE_BORDER_COLOR:
        for (unsigned i = 0; i < 4; ++i) {
            const double scale = normalized_border && !sampler->integer_border ? INT_MAX : 1;
            out[i] = core_sampler_convert<T>(sampler->border_values[i] * scale);
        }
        return;
    default: set_error(GL_INVALID_ENUM); return;
    }
    *out = core_sampler_convert<T>(value);
}

void APIENTRY coreGetSamplerParameterfv(GLuint id, GLenum name, GLfloat *out)
{
    core_get_sampler_parameter(id, name, out, false);
}

void APIENTRY coreGetSamplerParameteriv(GLuint id, GLenum name, GLint *out)
{
    core_get_sampler_parameter(id, name, out, true);
}

void APIENTRY coreGetSamplerParameterIiv(GLuint id, GLenum name, GLint *out)
{
    core_get_sampler_parameter(id, name, out, false);
}

void APIENTRY coreGetSamplerParameterIuiv(GLuint id, GLenum name, GLuint *out)
{
    core_get_sampler_parameter(id, name, out, false);
}

bool core_upload_rgba8(TextureLevel &image, GLsizei width, GLsizei height, GLsizei depth,
                       const void *pixels, bool layered)
{
    const auto &unpack = current->unpack;
    const size_t row_pixels = unpack.row_length ? unpack.row_length : width;
    const size_t align = unpack.alignment;
    const size_t pitch = (row_pixels * 4 + align - 1) & ~(align - 1);
    const size_t rows = layered && unpack.image_height ? unpack.image_height : height;
    const size_t skip_images = layered ? unpack.skip_images : 0;
    const size_t last_slice = skip_images + depth - 1;
    const size_t max_address = UINTPTR_MAX - reinterpret_cast<uintptr_t>(pixels);
    const size_t skip_pixels = size_t(unpack.skip_pixels) * 4, used_bytes = size_t(width) * 4;
    if (pixels && (skip_pixels + used_bytes > max_address ||
        last_slice > (SIZE_MAX - size_t(unpack.skip_rows) - height) / rows ||
        last_slice * rows + unpack.skip_rows + height - 1 > (max_address - skip_pixels - used_bytes) / pitch)) {
        set_error(GL_INVALID_OPERATION);
        return false;
    }
    const size_t bytes = size_t(width) * height * depth * 4;
    std::unique_ptr<GLubyte[]> data(new (std::nothrow) GLubyte[bytes]{});
    if (!data) { set_error(GL_OUT_OF_MEMORY); return false; }
    if (pixels) {
        const auto *source = static_cast<const GLubyte *>(pixels);
        for (GLsizei layer = 0; layer < depth; ++layer) {
            for (GLsizei row = 0; row < height; ++row) {
                const size_t source_row = (skip_images + layer) * rows + unpack.skip_rows + row;
                memcpy(data.get() + (size_t(layer) * height + row) * used_bytes,
                       source + source_row * pitch + skip_pixels, used_bytes);
            }
        }
    }
    image.replace(std::move(data));
    image.width = width;
    image.height = height;
    image.depth = depth;
    image.format = GL_RGBA;
    image.requested_format = GL_RGBA8;
    return true;
}

bool core_upload_integer(TextureLevel &image, GLsizei width, GLsizei height, GLsizei depth,
                         GLenum internal, const void *pixels, bool layered)
{
    if (!core_upload_rgba8(image, width, height, depth, pixels, layered)) return false;
    image.format = core_integer_format(internal).format;
    image.requested_format = internal;
    return true;
}

void APIENTRY coreTexImage3D(GLenum target, GLint level, GLint internal, GLsizei width, GLsizei height,
                             GLsizei depth, GLint border, GLenum format, GLenum type, const void *pixels)
{
    const auto typed = core_integer_format(internal);
    if ((target != GL_TEXTURE_2D_ARRAY && !(typed.type && target == GL_TEXTURE_3D)) ||
        (typed.type ? (format != typed.format || type != typed.type) :
         (internal != GL_RGBA8 || format != GL_RGBA || type != GL_UNSIGNED_BYTE))) {
        set_error(GL_INVALID_ENUM); return;
    }
    constexpr GLsizei max_layers = 256;
    if (level < 0 || level >= GLint(max_texture_levels) || border != 0 ||
        width <= 0 || height <= 0 || depth <= 0 || width > GLsizei(max_texture_size >> level) ||
        height > GLsizei(max_texture_size >> level) || depth > max_layers) {
        set_error(GL_INVALID_VALUE); return;
    }
    if (size_t(width) * height * depth * 4 > 64 * 1024 * 1024) {
        set_error(GL_OUT_OF_MEMORY); return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(target);
    if (texture.immutable_levels) { set_error(GL_INVALID_OPERATION); return; }
    auto &image = texture.levels[level];
    const bool uploaded = typed.type ? core_upload_integer(image, width, height, depth, internal, pixels, true) :
        core_upload_rgba8(image, width, height, depth, pixels, true);
    if (uploaded) mark_texture_level(texture, image);
}

const TextureLevel *core_attachment_image(const CoreColorAttachment &attachment)
{
    return attachment.texture ? &attachment.texture->levels[attachment.level] : nullptr;
}

GLenum core_framebuffer_status(const CoreFramebuffer &framebuffer)
{
    const TextureLevel *first = nullptr;
    for (const auto &attachment : framebuffer.colors) {
        const auto *image = core_attachment_image(attachment);
        if (!image) continue;
        if (!image->rgba() || !image->width || !image->height || image->requested_format != GL_RGBA8)
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
        if (!first) first = image;
        else if (first->width != image->width || first->height != image->height)
            return GL_FRAMEBUFFER_UNSUPPORTED;
    }
    if (!first && !framebuffer.depth)
        return framebuffer.default_width && framebuffer.default_height ?
            GL_FRAMEBUFFER_COMPLETE : GL_FRAMEBUFFER_INCOMPLETE_MISSING_ATTACHMENT;
    if (framebuffer.depth) {
        const auto &depth = current->programmable.renderbuffers.at(framebuffer.depth);
        if (!depth.width || !depth.height ||
            (first && (depth.width != first->width || depth.height != first->height)))
            return GL_FRAMEBUFFER_INCOMPLETE_ATTACHMENT;
    }
    return GL_FRAMEBUFFER_COMPLETE;
}

bool prepare_core_depth(CoreRenderbuffer &depth, ID3D11Device *device)
{
    if (depth.depth_view && depth.device == device) return true;
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = depth.width;
    desc.Height = depth.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = depth.format;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Texture2D *raw_image = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &raw_image))) return false;
    CoreResource<ID3D11Texture2D> image(raw_image);
    ID3D11DepthStencilView *view = nullptr;
    if (FAILED(device->CreateDepthStencilView(image.get(), nullptr, &view))) return false;
    depth.depth_view.reset(view);
    depth.device = device;
    return true;
}

bool prepare_core_color(CoreColorAttachment &attachment, ID3D11Device *device)
{
    const auto &image = attachment.texture->levels[attachment.level];
    const LONG64 revision = texture_level_revision(*attachment.texture, image);
    if (attachment.target && attachment.device == device && attachment.revision == revision)
        return true;
    const UINT stride = image.width * 4;
    std::unique_ptr<GLubyte[]> top_down(new (std::nothrow) GLubyte[size_t(stride) * image.height]);
    if (!top_down) return false;
    for (UINT y = 0; y < image.height; ++y)
        memcpy(top_down.get() + size_t(y) * stride,
               image.rgba() + size_t(image.height - 1 - y) * stride, stride);
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = image.width;
    desc.Height = image.height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    D3D11_SUBRESOURCE_DATA data{top_down.get(), stride, 0};
    ID3D11Texture2D *raw_target = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, &data, &raw_target))) return false;
    CoreResource<ID3D11Texture2D> target(raw_target);
    ID3D11RenderTargetView *raw_view = nullptr;
    if (FAILED(device->CreateRenderTargetView(target.get(), nullptr, &raw_view))) return false;
    CoreResource<ID3D11RenderTargetView> view(raw_view);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging))) return false;
    attachment.target = std::move(target);
    attachment.view = std::move(view);
    attachment.staging.reset(staging);
    attachment.revision = revision;
    attachment.device = device;
    return true;
}

// The caller holds the backend lock, and the texture lock for a named FBO.
bool prepare_core_surface(GLuint id, bool reading, CoreSurface &surface)
{
    auto *drawable = current->drawable;
    if (!id) {
        const bool front = reading && (current->read_buffer == GL_FRONT || current->read_buffer == GL_FRONT_LEFT);
        surface.width = drawable->width;
        surface.height = drawable->height;
        surface.depth = drawable->depth_view;
        surface.view = current->draw_buffer == GL_NONE ? nullptr : current->color_view();
        surface.target = front ? drawable->front : drawable->target;
        surface.staging = front ? drawable->front_readback : drawable->readback;
        surface.draw_colors[0] = surface;
        return true;
    }
    auto &framebuffer = current->programmable.framebuffers.at(id);
    if (core_framebuffer_status(framebuffer) != GL_FRAMEBUFFER_COMPLETE) {
        set_error(GL_INVALID_FRAMEBUFFER_OPERATION);
        return false;
    }
    for (const auto &attachment : framebuffer.colors) {
        if (const auto *image = core_attachment_image(attachment)) {
            surface.width = image->width;
            surface.height = image->height;
            break;
        }
    }
    const auto prepare_color = [&](GLenum selection, CoreColorSurface &out) {
        if (selection == GL_NONE) return true;
        auto &color = framebuffer.colors[selection - GL_COLOR_ATTACHMENT0];
        if (!color.texture) return true;
#if OSVGPU_INTERNAL_INTEROP_BACKING
        if (color.texture->dx_registered && !color.texture->dx_locked) {
            set_error(GL_INVALID_OPERATION);
            return false;
        }
#endif
        if (!prepare_core_color(color, drawable->device)) {
            set_error(GL_OUT_OF_MEMORY);
            return false;
        }
        out = {&color, color.view.get(), color.target.get(), color.staging.get()};
        return true;
    };
    if (framebuffer.depth) {
        auto &depth = current->programmable.renderbuffers.at(framebuffer.depth);
        if (!prepare_core_depth(depth, drawable->device)) { set_error(GL_OUT_OF_MEMORY); return false; }
        surface.depth = depth.depth_view.get();
        if (!surface.width) {
            surface.width = depth.width;
            surface.height = depth.height;
        }
    }
    if (!surface.width) {
        surface.width = framebuffer.default_width;
        surface.height = framebuffer.default_height;
    }
    if (reading) return prepare_color(framebuffer.read, surface);
    for (unsigned i = 0; i < core_color_slots; ++i)
        if (!prepare_color(framebuffer.draw[i], surface.draw_colors[i])) return false;
    return true;
}

bool store_core_color(const CoreColorSurface &surface, UINT width, UINT height)
{
    auto &attachment = *surface.attachment;
    auto *queue = current->drawable->immediate;
    queue->OMSetRenderTargets(0, nullptr, nullptr);
    const UINT stride = width * 4;
    const auto mapped = map_readback(surface.staging, surface.target, stride);
    if (!mapped.pData) return false;
    auto &image = attachment.texture->levels[attachment.level];
    for (UINT y = 0; y < height; ++y)
        memcpy(image.rgba() + size_t(height - 1 - y) * stride,
               static_cast<const GLubyte *>(mapped.pData) + size_t(y) * mapped.RowPitch, stride);
    queue->Unmap(surface.staging, 0);
    mark_texture_level(*attachment.texture, image);
    attachment.revision = texture_level_revision(*attachment.texture, image);
    return true;
}

GLuint *core_framebuffer_binding(GLenum target)
{
    auto &state = current->programmable;
    if (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER) return &state.draw_framebuffer;
    if (target == GL_READ_FRAMEBUFFER) return &state.read_framebuffer;
    set_error(GL_INVALID_ENUM);
    return nullptr;
}

void APIENTRY coreGenFramebuffers(GLsizei count, GLuint *ids)
{
    core_names(current->programmable.framebuffers, count, ids);
}

void APIENTRY coreDeleteFramebuffers(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    ListLock<true> lock(current->list_space->texture_lock);
    for (GLsizei i = 0; i < count; ++i) {
        const auto it = state.framebuffers.find(ids[i]);
        if (it == state.framebuffers.end()) continue;
        for (auto &color : it->second.colors)
            if (color.texture) color.texture->release();
        state.framebuffers.erase(it);
        current->debug.labels.erase({GL_FRAMEBUFFER, ids[i]});
        if (state.read_framebuffer == ids[i]) state.read_framebuffer = 0;
        if (state.draw_framebuffer == ids[i]) state.draw_framebuffer = 0;
    }
    current->invalidate_depth_state();
}

void APIENTRY coreBindFramebuffer(GLenum target, GLuint id)
{
    auto *binding = core_framebuffer_binding(target);
    if (!binding) return;
    auto &state = current->programmable;
    if (id && !state.framebuffers.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    *binding = id;
    if (target == GL_FRAMEBUFFER) state.read_framebuffer = id;
    current->invalidate_depth_state();
}

GLenum APIENTRY coreCheckFramebufferStatus(GLenum target)
{
    const auto *binding = core_framebuffer_binding(target);
    if (!binding) return 0;
    if (!*binding) return GL_FRAMEBUFFER_COMPLETE;
    ListLock<false> lock(current->list_space->texture_lock);
    return core_framebuffer_status(current->programmable.framebuffers.at(*binding));
}

void APIENTRY coreFramebufferParameteri(GLenum target, GLenum pname, GLint value)
{
    const auto *binding = core_framebuffer_binding(target);
    if (!binding) return;
    if (!*binding) { set_error(GL_INVALID_OPERATION); return; }
    auto &framebuffer = current->programmable.framebuffers.at(*binding);
    switch (pname) {
    case GL_FRAMEBUFFER_DEFAULT_WIDTH: case GL_FRAMEBUFFER_DEFAULT_HEIGHT:
        if (value < 0 || value > GLint(max_texture_size)) { set_error(GL_INVALID_VALUE); return; }
        if (pname == GL_FRAMEBUFFER_DEFAULT_WIDTH) framebuffer.default_width = value;
        else framebuffer.default_height = value;
        break;
    case GL_FRAMEBUFFER_DEFAULT_LAYERS:
        if (value < 0 || value > 1) { set_error(GL_INVALID_VALUE); return; }
        framebuffer.default_layers = value;
        break;
    case GL_FRAMEBUFFER_DEFAULT_SAMPLES:
        if (value) set_error(GL_INVALID_VALUE);
        break;
    case GL_FRAMEBUFFER_DEFAULT_FIXED_SAMPLE_LOCATIONS:
        framebuffer.fixed_sample_locations = value != 0;
        break;
    default: set_error(GL_INVALID_ENUM); break;
    }
}

void APIENTRY coreGetFramebufferParameteriv(GLenum target, GLenum pname, GLint *out)
{
    const auto *binding = core_framebuffer_binding(target);
    if (!binding) return;
    if (!*binding) { set_error(GL_INVALID_OPERATION); return; }
    const auto &framebuffer = current->programmable.framebuffers.at(*binding);
    switch (pname) {
    case GL_FRAMEBUFFER_DEFAULT_WIDTH: *out = framebuffer.default_width; break;
    case GL_FRAMEBUFFER_DEFAULT_HEIGHT: *out = framebuffer.default_height; break;
    case GL_FRAMEBUFFER_DEFAULT_LAYERS: *out = framebuffer.default_layers; break;
    case GL_FRAMEBUFFER_DEFAULT_SAMPLES: *out = 0; break;
    case GL_FRAMEBUFFER_DEFAULT_FIXED_SAMPLE_LOCATIONS: *out = framebuffer.fixed_sample_locations; break;
    default: set_error(GL_INVALID_ENUM); break;
    }
}

void APIENTRY coreFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget,
                                       GLuint name, GLint level)
{
    const auto *binding = core_framebuffer_binding(target);
    if (!binding) return;
    if (!*binding) { set_error(GL_INVALID_OPERATION); return; }
    if (attachment < GL_COLOR_ATTACHMENT0 || attachment >= GL_COLOR_ATTACHMENT0 + core_color_slots ||
        textarget != GL_TEXTURE_2D) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (level < 0 || level >= GLint(max_texture_levels)) { set_error(GL_INVALID_VALUE); return; }
    ListLock<true> lock(current->list_space->texture_lock);
    auto *texture = name ? *find_texture(name) : nullptr;
    if (name && (!texture || texture->target != textarget)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (texture) ++texture->refs;
    auto &color = current->programmable.framebuffers.at(*binding).colors[attachment - GL_COLOR_ATTACHMENT0];
    if (color.texture) color.texture->release();
    color = {};
    color.texture = texture;
    color.level = level;
}

void APIENTRY coreGenRenderbuffers(GLsizei count, GLuint *ids)
{
    core_names(current->programmable.renderbuffers, count, ids);
}

void APIENTRY coreDeleteRenderbuffers(GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    for (GLsizei i = 0; i < count; ++i) {
#if OSVGPU_INTERNAL_INTEROP_BACKING
        const auto it = state.renderbuffers.find(ids[i]);
        if (it != state.renderbuffers.end() && it->second.dx_color) {
            set_error(GL_INVALID_OPERATION);
            continue;
        }
#endif
        if (!state.renderbuffers.erase(ids[i])) continue;
        current->debug.labels.erase({GL_RENDERBUFFER, ids[i]});
        if (state.renderbuffer == ids[i]) state.renderbuffer = 0;
        for (auto &entry : state.framebuffers)
            if (entry.second.depth == ids[i]) entry.second.depth = 0;
    }
    current->invalidate_depth_state();
}

void APIENTRY coreBindRenderbuffer(GLenum target, GLuint id)
{
    if (target != GL_RENDERBUFFER) { set_error(GL_INVALID_ENUM); return; }
    auto &state = current->programmable;
    if (id && !state.renderbuffers.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    state.renderbuffer = id;
}

DXGI_FORMAT core_depth_format(GLenum internal)
{
    switch (internal) {
    case GL_DEPTH_COMPONENT16: return DXGI_FORMAT_D16_UNORM;
    case GL_DEPTH_COMPONENT24: return DXGI_FORMAT_D24_UNORM_S8_UINT;
    case GL_DEPTH_COMPONENT32F: return DXGI_FORMAT_D32_FLOAT;
    default: return DXGI_FORMAT_UNKNOWN;
    }
}

struct CoreFormatInfo {
    GLint red = 0, green = 0, blue = 0, alpha = 0, depth = 0;
    GLenum type = GL_NONE;
    GLenum encoding = GL_NONE;
    bool renderable = false;

    bool supported() const { return type != GL_NONE; }
};

CoreFormatInfo core_format_info(GLenum target, GLenum internal)
{
    if (target == GL_RENDERBUFFER) {
        const auto format = core_depth_format(internal);
        if (format == DXGI_FORMAT_UNKNOWN) return {};
        const GLint bits = format == DXGI_FORMAT_D16_UNORM ? 16 : format == DXGI_FORMAT_D32_FLOAT ? 32 : 24;
        return {0, 0, 0, 0, bits, bits == 32 ? GLenum(GL_FLOAT) : GLenum(GL_UNSIGNED_NORMALIZED),
                GL_NONE, true};
    }
    if (target != GL_TEXTURE_1D && target != GL_TEXTURE_2D &&
        target != GL_TEXTURE_2D_ARRAY && target != GL_TEXTURE_CUBE_MAP) return {};
    if (internal == GL_RGBA8) return {8, 8, 8, 8, 0, GL_UNSIGNED_NORMALIZED, GL_LINEAR, target == GL_TEXTURE_2D};
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_1D) return {};
    switch (internal) {
    case GL_RGBA: return {8, 8, 8, 8, 0, GL_UNSIGNED_NORMALIZED, GL_LINEAR, false};
    case GL_RGB8: case GL_RGB: return {8, 8, 8, 0, 0, GL_UNSIGNED_NORMALIZED, GL_LINEAR, false};
    case GL_SRGB8_ALPHA8: return {8, 8, 8, 8, 0, GL_UNSIGNED_NORMALIZED, GL_SRGB, false};
    case GL_RGBA8UI:
        if (target == GL_TEXTURE_2D) return {8, 8, 8, 8, 0, GL_UNSIGNED_INT, GL_LINEAR, false};
        return {};
    case GL_R32UI:
        if (target == GL_TEXTURE_2D) return {32, 0, 0, 0, 0, GL_UNSIGNED_INT, GL_LINEAR, false};
        return {};
    default: return {};
    }
}

template<class T>
void APIENTRY coreGetInternalformat(GLenum target, GLenum internal, GLenum property, GLsizei count, T *out)
{
    switch (target) {
    case GL_TEXTURE_1D: case GL_TEXTURE_1D_ARRAY: case GL_TEXTURE_2D: case GL_TEXTURE_2D_ARRAY:
    case GL_TEXTURE_2D_MULTISAMPLE: case GL_TEXTURE_2D_MULTISAMPLE_ARRAY: case GL_TEXTURE_3D:
    case GL_TEXTURE_BUFFER: case GL_TEXTURE_CUBE_MAP: case GL_TEXTURE_CUBE_MAP_ARRAY:
    case GL_TEXTURE_RECTANGLE: case GL_RENDERBUFFER: break;
    default: set_error(GL_INVALID_ENUM); return;
    }
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    const auto info = core_format_info(target, internal);
    const bool color = info.red || info.green || info.blue || info.alpha;
    INT64 value;
    switch (property) {
    // All GL allocations in this ICD use non-multisample storage.
    case GL_SAMPLES: return;
    case GL_NUM_SAMPLE_COUNTS: value = 0; break;
    case GL_INTERNALFORMAT_SUPPORTED: value = info.supported(); break;
    case GL_INTERNALFORMAT_PREFERRED: value = info.supported() ? internal : GL_NONE; break;
    case GL_INTERNALFORMAT_RED_SIZE: value = info.red; break;
    case GL_INTERNALFORMAT_GREEN_SIZE: value = info.green; break;
    case GL_INTERNALFORMAT_BLUE_SIZE: value = info.blue; break;
    case GL_INTERNALFORMAT_ALPHA_SIZE: value = info.alpha; break;
    case GL_INTERNALFORMAT_DEPTH_SIZE: value = info.depth; break;
    case GL_INTERNALFORMAT_STENCIL_SIZE: case GL_INTERNALFORMAT_SHARED_SIZE: value = 0; break;
    case GL_INTERNALFORMAT_RED_TYPE: value = info.red ? info.type : GL_NONE; break;
    case GL_INTERNALFORMAT_GREEN_TYPE: value = info.green ? info.type : GL_NONE; break;
    case GL_INTERNALFORMAT_BLUE_TYPE: value = info.blue ? info.type : GL_NONE; break;
    case GL_INTERNALFORMAT_ALPHA_TYPE: value = info.alpha ? info.type : GL_NONE; break;
    case GL_INTERNALFORMAT_DEPTH_TYPE: value = info.depth ? info.type : GL_NONE; break;
    case GL_INTERNALFORMAT_STENCIL_TYPE: value = GL_NONE; break;
    case GL_MAX_WIDTH: value = info.supported() ? max_texture_size : 0; break;
    case GL_MAX_HEIGHT: value = info.supported() && target != GL_TEXTURE_1D ? max_texture_size : 0; break;
    case GL_MAX_DEPTH: case GL_MAX_LAYERS:
        value = info.supported() && target == GL_TEXTURE_2D_ARRAY ? 256 : 0;
        break;
    case GL_MAX_COMBINED_DIMENSIONS:
        value = max_texture_size;
        if (target != GL_TEXTURE_1D) value *= max_texture_size;
        if (target == GL_TEXTURE_2D_ARRAY) value *= 256;
        if (target == GL_TEXTURE_CUBE_MAP) value *= 6;
        if (!info.supported()) value = 0;
        break;
    case GL_COLOR_COMPONENTS: value = color; break;
    case GL_DEPTH_COMPONENTS: value = info.depth != 0; break;
    case GL_STENCIL_COMPONENTS: value = GL_FALSE; break;
    case GL_COLOR_RENDERABLE: value = color && info.renderable; break;
    case GL_DEPTH_RENDERABLE: value = info.depth && info.renderable; break;
    case GL_STENCIL_RENDERABLE: value = GL_FALSE; break;
    case GL_FRAMEBUFFER_RENDERABLE: value = info.renderable ? GL_FULL_SUPPORT : GL_NONE; break;
    case GL_FRAMEBUFFER_RENDERABLE_LAYERED: value = GL_NONE; break;
    case GL_FRAMEBUFFER_BLEND: value = info.renderable && color ? GL_FULL_SUPPORT : GL_NONE; break;
    case GL_COLOR_ENCODING: value = info.encoding; break;
    case GL_FILTER: value = color && info.type != GL_UNSIGNED_INT ? GL_FULL_SUPPORT : GL_NONE; break;
    default: set_error(GL_INVALID_ENUM); return;
    }
    if (count && out)
        *out = static_cast<T>(std::min<INT64>(value, std::numeric_limits<T>::max()));
}

void APIENTRY coreRenderbufferStorage(GLenum target, GLenum internal, GLsizei width, GLsizei height)
{
    if (target != GL_RENDERBUFFER) { set_error(GL_INVALID_ENUM); return; }
    const auto format = core_depth_format(internal);
    if (format == DXGI_FORMAT_UNKNOWN) { set_error(GL_INVALID_ENUM); return; }
    if (width < 0 || height < 0 || width > GLsizei(max_texture_size) || height > GLsizei(max_texture_size)) {
        set_error(GL_INVALID_VALUE); return;
    }
    auto &state = current->programmable;
    if (!state.renderbuffer) { set_error(GL_INVALID_OPERATION); return; }
    auto &buffer = state.renderbuffers.at(state.renderbuffer);
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (buffer.dx_color) { set_error(GL_INVALID_OPERATION); return; }
#endif
    buffer = {};
    buffer.width = width;
    buffer.height = height;
    buffer.internal_format = internal;
    buffer.format = format;
}

void APIENTRY coreRenderbufferStorageMultisample(GLenum target, GLsizei samples, GLenum internal,
                                                GLsizei width, GLsizei height)
{
    if (target != GL_RENDERBUFFER) { set_error(GL_INVALID_ENUM); return; }
    if (samples < 0) { set_error(GL_INVALID_VALUE); return; }
    if (samples != 0) { set_error(GL_INVALID_OPERATION); return; }
    coreRenderbufferStorage(target, internal, width, height);
}

void APIENTRY coreGetRenderbufferParameteriv(GLenum target, GLenum pname, GLint *out)
{
    if (target != GL_RENDERBUFFER) { set_error(GL_INVALID_ENUM); return; }
    const auto &state = current->programmable;
    if (!state.renderbuffer) { set_error(GL_INVALID_OPERATION); return; }
    const auto &rb = state.renderbuffers.at(state.renderbuffer);
    switch (pname) {
    case GL_RENDERBUFFER_WIDTH: *out = rb.width; break;
    case GL_RENDERBUFFER_HEIGHT: *out = rb.height; break;
    case GL_RENDERBUFFER_INTERNAL_FORMAT: *out = rb.internal_format; break;
    case GL_RENDERBUFFER_DEPTH_SIZE: *out = core_format_info(target, rb.internal_format).depth; break;
    case GL_RENDERBUFFER_RED_SIZE: case GL_RENDERBUFFER_GREEN_SIZE: case GL_RENDERBUFFER_BLUE_SIZE:
    case GL_RENDERBUFFER_ALPHA_SIZE: case GL_RENDERBUFFER_STENCIL_SIZE: case GL_RENDERBUFFER_SAMPLES:
        *out = 0;
        break;
    default: set_error(GL_INVALID_ENUM); break;
    }
}

void APIENTRY coreFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffer_target, GLuint id)
{
    const auto *binding = core_framebuffer_binding(target);
    if (!binding) return;
#if OSVGPU_INTERNAL_INTEROP_BACKING
    if (renderbuffer_target == GL_RENDERBUFFER &&
        attachment >= GL_COLOR_ATTACHMENT0 && attachment < GL_COLOR_ATTACHMENT0 + core_color_slots) {
        auto &state = current->programmable;
        const auto it = state.renderbuffers.find(id);
        if (!*binding || (id && (it == state.renderbuffers.end() || !it->second.dx_color))) {
            set_error(GL_INVALID_OPERATION);
            return;
        }
        ListLock<true> lock(current->list_space->texture_lock);
        auto *texture = id ? it->second.dx_color : nullptr;
        if (texture) ++texture->refs;
        auto &color = state.framebuffers.at(*binding).colors[attachment - GL_COLOR_ATTACHMENT0];
        if (color.texture) color.texture->release();
        color = {};
        color.texture = texture;
        return;
    }
#endif
    if (attachment != GL_DEPTH_ATTACHMENT || renderbuffer_target != GL_RENDERBUFFER) {
        set_error(GL_INVALID_ENUM); return;
    }
    auto &state = current->programmable;
    if (!*binding || (id && !state.renderbuffers.count(id))) {
        set_error(GL_INVALID_OPERATION); return;
    }
    state.framebuffers.at(*binding).depth = id;
    current->invalidate_depth_state();
}

bool core_depth_blit(const CoreSurface &source, const CoreSurface &dest, GLbitfield mask,
                     GLint sx0, GLint sy0, GLint sx1, GLint sy1,
                     GLint dx0, GLint dy0, GLint dx1, GLint dy1)
{
    if (!source.depth || !dest.depth) return true;
    const auto &state = current->programmable;
    const bool default_stencil = depth_format(current->pixel_format).stencil_bits != 0;
    const bool source_stencil = !state.read_framebuffer && default_stencil;
    const bool dest_stencil = !state.draw_framebuffer && default_stencil;
    const bool copying_depth = (mask & GL_DEPTH_BUFFER_BIT) != 0;
    const bool copying_stencil = (mask & GL_STENCIL_BUFFER_BIT) && source_stencil && dest_stencil;
    if (!copying_depth && !copying_stencil) return true;
    if (source.depth == dest.depth && sx0 == dx0 && sy0 == dy0 && sx1 == dx1 && sy1 == dy1) return true;

    D3D11_DEPTH_STENCIL_VIEW_DESC source_desc{}, dest_desc{};
    source.depth->GetDesc(&source_desc);
    dest.depth->GetDesc(&dest_desc);
    const auto scissor = current->surface_scissor(dest.width, dest.height);
    if (source_desc.Format != dest_desc.Format || (dest_stencil && !copying_stencil) ||
        source.width != dest.width || source.height != dest.height ||
        sx0 || sy0 || dx0 || dy0 || sx1 != GLint(source.width) || sy1 != GLint(source.height) ||
        dx1 != GLint(dest.width) || dy1 != GLint(dest.height) ||
        (current->scissor.enabled && (scissor.left || scissor.top ||
         scissor.right != LONG(dest.width) || scissor.bottom != LONG(dest.height)))) {
        set_error(GL_INVALID_OPERATION); return false;
    }
    // D3D11 copies depth resources as complete subresources.
    ID3D11Resource *src = nullptr, *dst = nullptr;
    source.depth->GetResource(&src);
    dest.depth->GetResource(&dst);
    CoreResource<ID3D11Resource> src_storage(src), dst_storage(dst);
    auto *queue = current->drawable->immediate;
    queue->OMSetRenderTargets(0, nullptr, nullptr);
    queue->CopyResource(dst, src);
    return true;
}

void APIENTRY coreBlitFramebuffer(GLint sx0, GLint sy0, GLint sx1, GLint sy1,
                                   GLint dx0, GLint dy0, GLint dx1, GLint dy1,
                                   GLbitfield mask, GLenum filter)
{
    if (filter != GL_NEAREST && filter != GL_LINEAR) { set_error(GL_INVALID_ENUM); return; }
    if (mask & ~(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) {
        set_error(GL_INVALID_VALUE); return;
    }
    if ((mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) && filter != GL_NEAREST) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (!mask || sx0 == sx1 || sy0 == sy1 || dx0 == dx1 || dy0 == dy1) return;
    BackendLock backend(current->backend, current->drawable, current->handle);
    if (!prepare_surface()) return;
    const auto &state = current->programmable;
    std::optional<ListLock<true>> framebuffer_lock;
    if (state.read_framebuffer || state.draw_framebuffer)
        framebuffer_lock.emplace(current->list_space->texture_lock);
    CoreSurface source, dest;
    if (!prepare_core_surface(state.read_framebuffer, true, source) ||
        !prepare_core_surface(state.draw_framebuffer, false, dest)) return;
    if ((mask & (GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT)) &&
        !core_depth_blit(source, dest, mask, sx0, sy0, sx1, sy1, dx0, dy0, dx1, dy1)) return;
    if (!(mask & GL_COLOR_BUFFER_BIT)) return;
    const auto writes_color = [](const CoreColorSurface &color) { return color.view != nullptr; };
    if (std::none_of(dest.draw_colors.begin(), dest.draw_colors.end(), writes_color)) return;
    if (!source.target) { set_error(GL_INVALID_OPERATION); return; }

    const D3D11_RECT limit = current->scissor.enabled ?
        current->surface_scissor(dest.width, dest.height) :
        D3D11_RECT{0, 0, static_cast<LONG>(dest.width), static_cast<LONG>(dest.height)};
    const int left = std::max<LONG>(std::min(dx0, dx1), limit.left);
    const int right = std::min<LONG>(std::max(dx0, dx1), limit.right);
    const int bottom = std::max<LONG>(std::min(dy0, dy1), static_cast<LONG>(dest.height) - limit.bottom);
    const int top = std::min<LONG>(std::max(dy0, dy1), static_cast<LONG>(dest.height) - limit.top);
    if (left >= right || bottom >= top) return;
    const auto map_coordinate = [](int dest, int dest0, int dest1, int source0, int source1) {
        return source0 + (double(dest) + 0.5 - dest0) *
            (double(source1) - source0) / (double(dest1) - dest0);
    };
    const auto x_at = [&](int x) { return map_coordinate(x, dx0, dx1, sx0, sx1); };
    const auto y_at = [&](int y) { return map_coordinate(y, dy0, dy1, sy0, sy1); };
    const auto x_inside = [&](int x) { return x_at(x) >= 0 && x_at(x) < source.width; };
    const auto y_inside = [&](int y) { return y_at(y) >= 0 && y_at(y) < source.height; };
    int x0 = left, x1 = right, y0 = bottom, y1 = top;
    while (x0 < x1 && !x_inside(x0)) ++x0;
    while (x0 < x1 && !x_inside(x1 - 1)) --x1;
    while (y0 < y1 && !y_inside(y0)) ++y0;
    while (y0 < y1 && !y_inside(y1 - 1)) --y1;
    if (x0 == x1 || y0 == y1) return;

    const UINT stride = (x1 - x0) * 4;
    std::unique_ptr<GLubyte[]> pixels(new (std::nothrow) GLubyte[size_t(stride) * (y1 - y0)]);
    if (!pixels) { set_error(GL_OUT_OF_MEMORY); return; }
    auto *queue = current->drawable->immediate;
    queue->OMSetRenderTargets(0, nullptr, nullptr);
    const auto mapped = map_readback(source.staging, source.target, source.width * 4);
    if (!mapped.pData) return;
    const auto pixel = [&](int x, int y) {
        x = std::clamp(x, 0, int(source.width) - 1);
        y = std::clamp(y, 0, int(source.height) - 1);
        return static_cast<const GLubyte *>(mapped.pData) +
            size_t(source.height - 1 - y) * mapped.RowPitch + size_t(x) * 4;
    };
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            auto *out = pixels.get() + size_t(y1 - y - 1) * stride + size_t(x - x0) * 4;
            if (filter == GL_NEAREST) {
                memcpy(out, pixel(int(x_at(x)), int(y_at(y))), 4);
            } else {
                const double fx = x_at(x) - 0.5, fy = y_at(y) - 0.5;
                const int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
                const double wx = fx - ix, wy = fy - iy;
                const auto *a = pixel(ix, iy), *b = pixel(ix + 1, iy);
                const auto *c = pixel(ix, iy + 1), *d = pixel(ix + 1, iy + 1);
                for (unsigned channel = 0; channel < 4; ++channel)
                    out[channel] = static_cast<GLubyte>(std::lround((a[channel] * (1 - wx) + b[channel] * wx) * (1 - wy) +
                                                                 (c[channel] * (1 - wx) + d[channel] * wx) * wy));
            }
        }
    }
    queue->Unmap(source.staging, 0);
    const D3D11_BOX box{UINT(x0), dest.height - UINT(y1), 0, UINT(x1), dest.height - UINT(y0), 1};
    for (const auto &color : dest.draw_colors) {
        if (!color.view) continue;
        queue->UpdateSubresource(color.target, 0, &box, pixels.get(), stride, 0);
        if (color.attachment) {
            if (!store_core_color(color, dest.width, dest.height)) return;
        } else current->drawable->has_pixels = true;
    }
}

bool core_invalidate_attachment(GLuint framebuffer, GLenum attachment)
{
    if (framebuffer) {
        if (attachment == GL_DEPTH_ATTACHMENT || attachment == GL_STENCIL_ATTACHMENT) return true;
        if (attachment >= GL_COLOR_ATTACHMENT0 && attachment <= GL_COLOR_ATTACHMENT31) {
            if (attachment < GL_COLOR_ATTACHMENT0 + core_color_slots) return true;
            set_error(GL_INVALID_OPERATION);
            return false;
        }
    } else {
        switch (attachment) {
        case GL_COLOR: case GL_DEPTH: case GL_STENCIL: case GL_ACCUM:
        case GL_FRONT_LEFT: case GL_FRONT_RIGHT: case GL_BACK_LEFT: case GL_BACK_RIGHT:
        case GL_AUX0: case GL_AUX1: case GL_AUX2: case GL_AUX3:
            return true;
        }
    }
    set_error(GL_INVALID_ENUM);
    return false;
}

void core_invalidate_framebuffer(GLuint id, GLsizei count, const GLenum *attachments,
                                 GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (count < 0 || width < 0 || height < 0 || (count && !attachments)) {
        set_error(GL_INVALID_VALUE); return;
    }
    for (GLsizei i = 0; i < count; ++i)
        if (!core_invalidate_attachment(id, attachments[i])) return;
    if (!count || !width || !height) return;

    BackendLock backend(current->backend, current->drawable, current->handle);
    const auto *drawable = current->drawable;
    if (!drawable->immediate) return;
    ID3D11DeviceContext1 *raw = nullptr;
    if (FAILED(drawable->immediate->QueryInterface(__uuidof(ID3D11DeviceContext1),
                                                  reinterpret_cast<void **>(&raw)))) return;
    CoreResource<ID3D11DeviceContext1> queue(raw);
    const auto discard = [&](ID3D11View *view, UINT w, UINT h) {
        if (!view) return;
        const LONG left = static_cast<LONG>(std::clamp<INT64>(x, 0, w));
        const LONG right = static_cast<LONG>(std::clamp<INT64>(INT64(x) + width, 0, w));
        const LONG bottom = static_cast<LONG>(std::clamp<INT64>(y, 0, h));
        const LONG top = static_cast<LONG>(std::clamp<INT64>(INT64(y) + height, 0, h));
        if (left >= right || bottom >= top) return;
        const D3D11_RECT rect{left, LONG(h) - top, right, LONG(h) - bottom};
        queue->DiscardView1(view, &rect, 1);
    };
    bool depth = false, stencil = false;
    if (!id) {
        for (GLsizei i = 0; i < count; ++i) {
            const GLenum attachment = attachments[i];
            depth |= attachment == GL_DEPTH;
            stencil |= attachment == GL_STENCIL;
            if (attachment == GL_COLOR || attachment == GL_BACK_LEFT)
                discard(drawable->view, drawable->width, drawable->height);
        }
        // A D3D11 discard applies to both planes of a packed view.
        if (depth && (stencil || !depth_format(current->pixel_format).stencil_bits))
            discard(drawable->depth_view, drawable->width, drawable->height);
        return;
    }
    const auto &state = current->programmable;
    const auto &framebuffer = state.framebuffers.at(id);
    ListLock<false> lock(current->list_space->texture_lock);
    for (GLsizei i = 0; i < count; ++i) {
        const GLenum attachment = attachments[i];
        if (attachment == GL_DEPTH_ATTACHMENT) { depth = true; continue; }
        if (attachment == GL_STENCIL_ATTACHMENT) continue;
        const auto &color = framebuffer.colors[attachment - GL_COLOR_ATTACHMENT0];
        if (color.view && color.device == drawable->device) {
            const auto &level = color.texture->levels[color.level];
            if (color.revision == texture_level_revision(*color.texture, level))
                discard(color.view.get(), level.width, level.height);
        }
    }
    if (depth && framebuffer.depth) {
        const auto &buffer = state.renderbuffers.at(framebuffer.depth);
        if (buffer.device == drawable->device) discard(buffer.depth_view.get(), buffer.width, buffer.height);
    }
}

void APIENTRY coreInvalidateSubFramebuffer(GLenum target, GLsizei count, const GLenum *attachments,
                                           GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (const auto *id = core_framebuffer_binding(target))
        core_invalidate_framebuffer(*id, count, attachments, x, y, width, height);
}

void APIENTRY coreInvalidateFramebuffer(GLenum target, GLsizei count, const GLenum *attachments)
{
    coreInvalidateSubFramebuffer(target, count, attachments, 0, 0, INT_MAX, INT_MAX);
}

void APIENTRY coreInvalidateNamedFramebufferSubData(GLuint id, GLsizei count, const GLenum *attachments,
                                                     GLint x, GLint y, GLsizei width, GLsizei height)
{
    if (id && !current->programmable.framebuffers.count(id)) { set_error(GL_INVALID_OPERATION); return; }
    core_invalidate_framebuffer(id, count, attachments, x, y, width, height);
}

void APIENTRY coreInvalidateNamedFramebufferData(GLuint id, GLsizei count, const GLenum *attachments)
{
    coreInvalidateNamedFramebufferSubData(id, count, attachments, 0, 0, INT_MAX, INT_MAX);
}

void APIENTRY coreDrawBuffers(GLsizei count, const GLenum *selections)
{
    if (count < 0 || count > GLsizei(core_color_slots)) { set_error(GL_INVALID_VALUE); return; }
    auto &state = current->programmable;
    if (!state.draw_framebuffer) {
        if (count > 1) { set_error(GL_INVALID_OPERATION); return; }
        draw_buffer(count ? selections[0] : GL_NONE);
        return;
    }
    std::array<GLenum, core_color_slots> next{};
    unsigned seen = 0;
    for (GLsizei i = 0; i < count; ++i) {
        const GLenum selection = selections[i];
        if (selection == GL_NONE) continue;
        if (selection < GL_COLOR_ATTACHMENT0 || selection >= GL_COLOR_ATTACHMENT0 + core_color_slots) {
            set_error(GL_INVALID_ENUM); return;
        }
        const unsigned bit = 1u << (selection - GL_COLOR_ATTACHMENT0);
        if (seen & bit) { set_error(GL_INVALID_OPERATION); return; }
        seen |= bit;
        next[i] = selection;
    }
    state.framebuffers.at(state.draw_framebuffer).draw = next;
}

bool bind_core_output_shader(const CoreFragmentOutputs &outputs)
{
    auto *drawable = current->drawable;
    auto *&shader = drawable->core_output_shaders[outputs.mask];
    if (!shader) {
        std::string source = "cbuffer Colors : register(b0) { float4 color[8]; }; struct Out {";
        for (unsigned i = 0; i < core_color_slots; ++i)
            if (outputs.mask & (1u << i))
                source += "float4 c" + std::to_string(i) + ":SV_Target" + std::to_string(i) + ";";
        source += "}; Out main() { Out o;";
        for (unsigned i = 0; i < core_color_slots; ++i)
            if (outputs.mask & (1u << i))
                source += "o.c" + std::to_string(i) + "=color[" + std::to_string(i) + "];";
        source += "return o; }";
        HMODULE compiler = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        ID3DBlob *code = nullptr;
        HRESULT hr = E_FAIL;
        if (compiler) {
            const auto compile = reinterpret_cast<decltype(&D3DCompile)>(GetProcAddress(compiler, "D3DCompile"));
            if (compile)
                hr = compile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "ps_4_0",
                             0, 0, &code, nullptr);
        }
        if (SUCCEEDED(hr))
            hr = drawable->device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader);
        if (code) code->Release();
        if (compiler) FreeLibrary(compiler);
        if (FAILED(hr)) { set_error(GL_INVALID_OPERATION); return false; }
    }
    auto *&buffer = drawable->core_output_buffer;
    if (!buffer) {
        D3D11_BUFFER_DESC desc{};
        desc.ByteWidth = sizeof(outputs.colors);
        desc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(drawable->device->CreateBuffer(&desc, nullptr, &buffer))) {
            set_error(GL_OUT_OF_MEMORY); return false;
        }
    }
    auto *queue = drawable->immediate;
    queue->UpdateSubresource(buffer, 0, nullptr, outputs.colors.data(), 0, 0);
    queue->PSSetConstantBuffers(0, 1, &buffer);
    queue->PSSetShader(shader, nullptr, 0);
    return true;
}

void core_texture_storage(Texture &texture, GLenum target, GLsizei levels, GLenum internal,
                          GLsizei width, GLsizei height, GLsizei layers)
{
    const bool typed = core_is_integer_format(internal);
    if (internal != GL_RGBA8 && !typed) { set_error(GL_INVALID_ENUM); return; }
    if (!texture.name || texture.immutable_levels) { set_error(GL_INVALID_OPERATION); return; }
    const bool cube = target == GL_TEXTURE_CUBE_MAP;
    if (levels < 1 || width < 1 || height < 1 || layers < 1 || layers > 256 ||
        width > GLsizei(max_texture_size) || height > GLsizei(max_texture_size) ||
        (cube && width != height)) {
        set_error(GL_INVALID_VALUE); return;
    }
    const bool volume = target == GL_TEXTURE_3D;
    GLsizei max_levels = 1;
    for (auto extent = std::max({width, height, volume ? layers : 1}); extent > 1; extent /= 2) ++max_levels;
    if (levels > max_levels) { set_error(GL_INVALID_OPERATION); return; }
    if (size_t(width) * height * layers * 4 > 48 * 1024 * 1024) {
        set_error(GL_OUT_OF_MEMORY); return;
    }

    std::array<TextureLevel, max_texture_levels> images{};
    std::unique_ptr<Texture::CubeLevels> faces;
    if (cube) {
        faces.reset(new (std::nothrow) Texture::CubeLevels{});
        if (!faces) { set_error(GL_OUT_OF_MEMORY); return; }
    }
    const auto allocate = [&](TextureLevel &image, GLsizei depth) {
        return typed ? core_upload_integer(image, width, height, depth, internal, nullptr, false) :
            core_upload_rgba8(image, width, height, depth, nullptr, false);
    };
    for (GLsizei level = 0; level < levels; ++level) {
        if (cube) {
            for (auto &face : *faces)
                if (!allocate(face[level], 1)) return;
        } else if (!allocate(images[level], layers)) return;
        width = std::max(1, width / 2);
        height = std::max(1, height / 2);
        if (volume) layers = std::max(1, layers / 2);
    }
    for (unsigned level = 0; level < max_texture_levels; ++level) {
        auto &dest = texture.levels[level];
        auto &source = images[level];
        std::swap(dest.pixels, source.pixels);
        dest.width = source.width;
        dest.height = source.height;
        dest.depth = source.depth;
        dest.format = source.format;
        dest.requested_format = source.requested_format;
    }
    texture.cube_levels = std::move(faces);
    texture.immutable_levels = levels;
    texture.revision = InterlockedIncrement64(&image_revision);
}

void APIENTRY coreTexStorage2D(GLenum target, GLsizei levels, GLenum internal, GLsizei width, GLsizei height)
{
    if (target != GL_TEXTURE_2D && target != GL_TEXTURE_CUBE_MAP) {
        set_error(GL_INVALID_ENUM); return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    core_texture_storage(current->texture(target), target, levels, internal, width, height, 1);
}

void APIENTRY coreTexStorage3D(GLenum target, GLsizei levels, GLenum internal,
                              GLsizei width, GLsizei height, GLsizei layers)
{
    if (target != GL_TEXTURE_2D_ARRAY && !(target == GL_TEXTURE_3D && core_is_integer_format(internal))) {
        set_error(GL_INVALID_ENUM); return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    core_texture_storage(current->texture(target), target, levels, internal, width, height, layers);
}

void APIENTRY coreTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint layer,
                               GLsizei width, GLsizei height, GLsizei depth, GLenum format,
                               GLenum type, const void *pixels)
{
    if ((target == GL_TEXTURE_2D_ARRAY || target == GL_TEXTURE_3D) &&
        core_update_integer_image(target, level, x, y, layer, width, height, depth, format, type, pixels)) return;
    if (target != GL_TEXTURE_2D_ARRAY || format != GL_RGBA || type != GL_UNSIGNED_BYTE) {
        set_error(GL_INVALID_ENUM); return;
    }
    if (level < 0 || level >= GLint(max_texture_levels) || x < 0 || y < 0 || layer < 0 ||
        width < 0 || height < 0 || depth < 0) { set_error(GL_INVALID_VALUE); return; }
    ListLock<true> lock(current->list_space->texture_lock);
    auto &texture = current->texture(target);
    auto &image = texture.levels[level];
    if (!image.rgba() || core_is_integer_format(image.requested_format)) { set_error(GL_INVALID_OPERATION); return; }
    if (INT64(x) + width > image.width || INT64(y) + height > image.height ||
        INT64(layer) + depth > image.depth) { set_error(GL_INVALID_VALUE); return; }
    if (!width || !height || !depth) return;
    if (!pixels) { set_error(GL_INVALID_VALUE); return; }
    TextureLevel upload;
    if (!core_upload_rgba8(upload, width, height, depth, pixels, true)) return;
    for (GLsizei slice = 0; slice < depth; ++slice)
        for (GLsizei row = 0; row < height; ++row)
            memcpy(image.rgba() + ((size_t(layer + slice) * image.height + y + row) * image.width + x) * 4,
                   upload.rgba() + (size_t(slice) * height + row) * width * 4, size_t(width) * 4);
    mark_texture_level(texture, image);
}

void APIENTRY coreCreateTextures(GLenum target, GLsizei count, GLuint *ids)
{
    if (!supported_texture_target(target)) { set_error(GL_INVALID_ENUM); return; }
    if (count < 0 || (count && !ids)) { set_error(GL_INVALID_VALUE); return; }
    if (!count) return;
    std::vector<GLuint> generated(static_cast<size_t>(count), 0);
    gen_textures(count, generated.data());
    if (!generated[0]) return;
    ListLock<true> lock(current->list_space->texture_lock);
    for (GLsizei i = 0; i < count; ++i) {
        auto *texture = *find_texture(generated[i]);
        texture->target = target;
        texture->defined = true;
        ids[i] = texture->name;
    }
}

void APIENTRY coreTextureStorage2D(GLuint id, GLsizei levels, GLenum internal,
                                  GLsizei width, GLsizei height)
{
    ListLock<true> lock(current->list_space->texture_lock);
    auto *texture = id ? *find_texture(id) : nullptr;
    if (!texture || !texture->defined ||
        (texture->target != GL_TEXTURE_2D && texture->target != GL_TEXTURE_CUBE_MAP)) {
        set_error(GL_INVALID_OPERATION); return;
    }
    core_texture_storage(*texture, texture->target, levels, internal, width, height, 1);
}

void APIENTRY coreTextureStorage3D(GLuint id, GLsizei levels, GLenum internal,
                                  GLsizei width, GLsizei height, GLsizei layers)
{
    ListLock<true> lock(current->list_space->texture_lock);
    auto *texture = id ? *find_texture(id) : nullptr;
    if (!texture || !texture->defined ||
        (texture->target != GL_TEXTURE_2D_ARRAY &&
         !(texture->target == GL_TEXTURE_3D && core_is_integer_format(internal)))) {
        set_error(GL_INVALID_OPERATION); return;
    }
    core_texture_storage(*texture, texture->target, levels, internal, width, height, layers);
}

void APIENTRY coreBindTextureUnit(GLuint unit, GLuint id)
{
    if (unit != 0) { set_error(GL_INVALID_VALUE); return; }
    if (!id) {
        for (GLenum target : {GL_TEXTURE_1D, GL_TEXTURE_2D, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_2D_ARRAY, GL_TEXTURE_3D})
            bind_texture(target, 0);
        return;
    }
    GLenum target;
    {
        ListLock<false> lock(current->list_space->texture_lock);
        const auto *texture = *find_texture(id);
        if (!texture || !texture->defined) { set_error(GL_INVALID_OPERATION); return; }
        target = texture->target;
    }
    bind_texture(target, id);
}

void APIENTRY coreBindTextures(GLuint first, GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    if (UINT64(first) + count > 1) { set_error(GL_INVALID_OPERATION); return; }
    if (count) coreBindTextureUnit(first, ids ? ids[0] : 0);
}

void APIENTRY coreBindSamplers(GLuint first, GLsizei count, const GLuint *ids)
{
    if (count < 0) { set_error(GL_INVALID_VALUE); return; }
    if (UINT64(first) + count > 1) { set_error(GL_INVALID_OPERATION); return; }
    if (count) coreBindSampler(first, ids ? ids[0] : 0);
}

void APIENTRY coreTextureView(GLuint name, GLenum target, GLuint original, GLenum internal,
                               GLuint min_level, GLuint levels, GLuint min_layer, GLuint layers)
{
    if (target != GL_TEXTURE_2D || (internal != GL_RGBA8 && internal != GL_R32UI)) {
        set_error(GL_INVALID_ENUM); return;
    }
    ListLock<true> lock(current->list_space->texture_lock);
    auto *view = name ? *find_texture(name) : nullptr;
    auto *source = original ? *find_texture(original) : nullptr;
    if (!view || view->defined || !source || source->target != GL_TEXTURE_2D || !source->immutable_levels) {
        set_error(GL_INVALID_OPERATION); return;
    }
    if (!levels || min_level >= source->immutable_levels || min_layer || layers != 1) {
        set_error(GL_INVALID_VALUE); return;
    }
    if (internal != source->levels[min_level].requested_format) {
        set_error(GL_INVALID_OPERATION); return;
    }
    view->target = GL_TEXTURE_2D;
    view->defined = true;
    view->immutable_levels = std::min(levels, source->immutable_levels - min_level);
    view->view_min_level = source->view_min_level + min_level;
    for (GLuint i = 0; i < view->immutable_levels; ++i)
        view->levels[i] = source->levels[min_level + i];
    view->revision = InterlockedIncrement64(&image_revision);
}

#include "osvgpu_gl_compute.inc"
