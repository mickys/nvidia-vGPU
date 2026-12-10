#ifndef OSVGPU_GL_COMPUTE_H
#define OSVGPU_GL_COMPUTE_H

#include <array>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

namespace osvgpu_gl_compute {

constexpr unsigned binding_count = 8;
constexpr std::array<unsigned, 3> work_group_size{1024, 1024, 64};
constexpr unsigned max_invocations = 1024;
constexpr unsigned max_dispatch = 65535;

struct Resource {
    enum class Kind { buffer, image };
    enum class Access { read_write, read_only, write_only };
    Kind kind;
    Access access;
    unsigned binding;
    std::string name;
};

struct Module {
    std::array<unsigned, 3> local{1, 1, 1};
    std::vector<Resource> resources;
    std::vector<unsigned char> bytecode;
};

class Parser {
    const std::string &source;
    Module &module;
    std::vector<std::string> tokens;
    size_t cursor = 0;
    unsigned nesting = 0;
    std::map<std::string, std::string> locals;
    std::map<std::string, unsigned> resources;
    std::string declarations, statements;

    static bool digit(char c) { return c >= '0' && c <= '9'; }
    static bool alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
    static bool space(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f'; }

    bool tokenize()
    {
        if (source.size() > 64 * 1024) return false;
        for (size_t i = 0; i < source.size();) {
            const size_t first = i;
            const char c = source[i++];
            if (space(c)) continue;
            if (c == '/' && i < source.size() && source[i] == '/') {
                i = source.find_first_of("\r\n", i + 1);
                if (i == std::string::npos) break;
                continue;
            }
            if (c == '/' && i < source.size() && source[i] == '*') {
                i = source.find("*/", i + 1);
                if (i == std::string::npos) return false;
                i += 2;
                continue;
            }
            if (alpha(c))
                while (i < source.size() && (alpha(source[i]) || digit(source[i]))) ++i;
            else if (digit(c)) {
                while (i < source.size() && digit(source[i])) ++i;
                if (i < source.size() && (source[i] == 'u' || source[i] == 'U')) ++i;
            }
            tokens.emplace_back(source.substr(first, i - first));
            if (tokens.size() > 8192) return false;
        }
        return true;
    }

    const std::string &peek() const
    {
        static const std::string empty;
        return cursor < tokens.size() ? tokens[cursor] : empty;
    }

    bool take(const char *token)
    {
        if (peek() != token) return false;
        ++cursor;
        return true;
    }

    bool identifier(std::string &name)
    {
        if (peek().empty() || !alpha(peek().front()) || peek().compare(0, 3, "gl_") == 0)
            return false;
        name = tokens[cursor++];
        return true;
    }

    bool integer(unsigned &value)
    {
        const auto &text = peek();
        if (text.empty() || !digit(text[0])) return false;
        uint64_t number = 0;
        for (size_t i = 0; i < text.size() && digit(text[i]); ++i) {
            number = number * 10 + unsigned(text[i] - '0');
            if (number > UINT32_MAX) return false;
        }
        value = static_cast<unsigned>(number);
        ++cursor;
        return true;
    }

    bool layout(std::map<std::string, unsigned> &values)
    {
        if (!take("layout") || !take("(")) return false;
        do {
            std::string name;
            unsigned value = 0;
            if (!identifier(name)) return false;
            if (take("=")) {
                if (!integer(value) || name == "std430" || name == "r32ui") return false;
            } else if (name != "std430" && name != "r32ui") return false;
            if (!values.emplace(name, value).second) return false;
        } while (take(","));
        return take(")");
    }

    bool local_size(const std::map<std::string, unsigned> &values)
    {
        constexpr const char *names[] = {"local_size_x", "local_size_y", "local_size_z"};
        unsigned product = 1, found = 0;
        for (unsigned i = 0; i < 3; ++i) {
            const auto it = values.find(names[i]);
            if (it == values.end()) continue;
            if (!it->second || it->second > work_group_size[i]) return false;
            module.local[i] = it->second;
            if (module.local[i] > max_invocations / product) return false;
            product *= module.local[i];
            ++found;
        }
        return found == values.size() && take("in") && take(";");
    }

    Resource::Access access()
    {
        if (take("readonly")) return Resource::Access::read_only;
        if (take("writeonly")) return Resource::Access::write_only;
        return Resource::Access::read_write;
    }

    bool resource(const std::map<std::string, unsigned> &values)
    {
        const auto binding = values.find("binding");
        if (values.size() != 2 || binding == values.end() || binding->second >= binding_count ||
            module.resources.size() >= binding_count) return false;
        auto mode = access();
        std::string block, variable;
        const bool buffer = values.count("std430") != 0;
        if (buffer) {
            if (!take("buffer") || !identifier(block) || !take("{") || !take("uint") ||
                !identifier(variable) || !take("[") || !take("]") || !take(";") || !take("}") || !take(";"))
                return false;
        } else {
            if (!values.count("r32ui") || !take("uniform")) return false;
            if (mode == Resource::Access::read_write) mode = access();
            if (!take("uimage2D") || !identifier(variable) || !take(";")) return false;
            block = variable;
        }
        const auto slot = static_cast<unsigned>(module.resources.size());
        const auto kind = buffer ? Resource::Kind::buffer : Resource::Kind::image;
        for (const auto &other : module.resources)
            if (other.kind == kind && (other.binding == binding->second || other.name == block)) return false;
        if (!resources.emplace(variable, slot).second) return false;
        module.resources.push_back({kind, mode, binding->second, block});
        declarations += buffer ? "RWBuffer<uint> " : "RWTexture2D<uint> ";
        declarations += "r" + std::to_string(slot) + ":register(u" + std::to_string(slot) + ");\n";
        return true;
    }

    bool resource_name(const std::string &name, Resource::Kind kind, bool write, std::string &out)
    {
        const auto it = resources.find(name);
        if (it == resources.end()) return false;
        const auto &resource = module.resources[it->second];
        if (resource.kind != kind || (write ? resource.access == Resource::Access::read_only :
                                             resource.access == Resource::Access::write_only)) return false;
        out = "r" + std::to_string(it->second);
        return true;
    }

    bool coordinate(std::string &out)
    {
        std::string x, y;
        if (!take("ivec2") || !take("(") || !expression(x) || !take(",") ||
            !expression(y) || !take(")")) return false;
        out = "int2(" + x + "," + y + ")";
        return true;
    }

    bool term(std::string &out)
    {
        if (take("(")) {
            std::string inner;
            if (!expression(inner) || !take(")")) return false;
            out = "(" + inner + ")";
            return true;
        }
        if (take("uint") || take("int")) {
            const auto &type = tokens[cursor - 1];
            std::string inner;
            if (!take("(") || !expression(inner) || !take(")")) return false;
            out = type + "(" + inner + ")";
            return true;
        }
        if (take("gl_GlobalInvocationID") || take("gl_LocalInvocationID") || take("gl_WorkGroupID")) {
            const auto &id = tokens[cursor - 1];
            if (!take(".") || (peek() != "x" && peek() != "y" && peek() != "z")) return false;
            out = (id == "gl_GlobalInvocationID" ? "dispatch_id." :
                   id == "gl_LocalInvocationID" ? "group_thread." : "group_id.") + tokens[cursor++];
            return true;
        }
        unsigned value = 0;
        if (integer(value)) { out = std::to_string(value) + "u"; return true; }
        if (take("imageLoad")) {
            std::string name, coord;
            if (!take("(") || !identifier(name) || !resource_name(name, Resource::Kind::image, false, out) ||
                !take(",") || !coordinate(coord) || !take(")") || !take(".") || !take("r")) return false;
            out += "[" + coord + "]";
            return true;
        }
        std::string name;
        if (!identifier(name)) return false;
        const auto local = locals.find(name);
        if (local != locals.end()) { out = local->second; return true; }
        std::string index;
        if (!resource_name(name, Resource::Kind::buffer, false, out) ||
            !take("[") || !expression(index) || !take("]")) return false;
        out += "[" + index + "]";
        return true;
    }

    bool expression(std::string &out)
    {
        if (nesting >= 32) return false;
        ++nesting;
        const bool valid = expression_terms(out);
        --nesting;
        return valid;
    }

    bool expression_terms(std::string &out)
    {
        if (!term(out)) return false;
        for (;;) {
            const auto &op = peek();
            if (op != "+" && op != "-" && op != "*" && op != "/" && op != "%" &&
                op != "&" && op != "|" && op != "^") return true;
            ++cursor;
            std::string rhs;
            if (!term(rhs)) return false;
            out += " " + op + " " + rhs;
        }
    }

    bool statement()
    {
        std::string name, value;
        if (take("uint") || take("int")) {
            const auto &type = tokens[cursor - 1];
            if (!identifier(name) || resources.count(name) || locals.count(name) ||
                !take("=") || !expression(value) || !take(";")) return false;
            const auto variable = "v" + std::to_string(locals.size());
            locals.emplace(name, variable);
            statements += type + " " + variable + "=" + value + ";\n";
            return true;
        }
        if (take("imageStore")) {
            std::string image, coord, discarded;
            if (!take("(") || !identifier(name) || !resource_name(name, Resource::Kind::image, true, image) ||
                !take(",") || !coordinate(coord) || !take(",") || !take("uvec4") || !take("(") ||
                !expression(value)) return false;
            for (unsigned i = 0; i < 3; ++i)
                if (!take(",") || !expression(discarded)) return false;
            if (!take(")") || !take(")") || !take(";")) return false;
            // R32UI stores only the first component; the others are discarded.
            statements += image + "[" + coord + "]=" + value + ";\n";
            return true;
        }
        if (!identifier(name)) return false;
        std::string dest, index;
        const auto local = locals.find(name);
        if (local != locals.end()) dest = local->second;
        else {
            if (!resource_name(name, Resource::Kind::buffer, true, dest) ||
                !take("[") || !expression(index) || !take("]")) return false;
            dest += "[" + index + "]";
        }
        if (!take("=") || !expression(value) || !take(";")) return false;
        statements += dest + "=" + value + ";\n";
        return true;
    }

public:
    Parser(const std::string &text, Module &result) : source(text), module(result) {}

    bool translate(std::string &hlsl, std::string &log)
    {
        if (!parse(hlsl)) {
            log = "Unsupported compute GLSL near '" + peek().substr(0, 64) + "'.";
            return false;
        }
        return true;
    }

private:
    bool parse(std::string &hlsl)
    {
        if (!tokenize() || !take("#") || !take("version") || !take("430")) return false;
        take("core");
        bool local = false;
        while (peek() == "layout") {
            std::map<std::string, unsigned> values;
            if (!layout(values)) return false;
            if (peek() == "in") {
                if (local || !local_size(values)) return false;
                local = true;
            } else if (!resource(values)) return false;
        }
        if (!local || !take("void") || !take("main") || !take("(") || !take(")") || !take("{"))
            return false;
        while (peek() != "}")
            if (!statement()) return false;
        if (!take("}") || !peek().empty()) return false;
        hlsl = declarations + "[numthreads(" + std::to_string(module.local[0]) + "," +
            std::to_string(module.local[1]) + "," + std::to_string(module.local[2]) +
            ")] void main(uint3 dispatch_id:SV_DispatchThreadID, uint3 group_thread:SV_GroupThreadID,"
            " uint3 group_id:SV_GroupID) {\n" + statements + "}\n";
        return true;
    }
};

} // namespace osvgpu_gl_compute
#endif
