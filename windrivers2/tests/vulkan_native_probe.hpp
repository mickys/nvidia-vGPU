// SPDX-License-Identifier: MIT
#ifndef OSVGPU_VULKAN_NATIVE_PROBE_HPP
#define OSVGPU_VULKAN_NATIVE_PROBE_HPP

#include "native_harness/harness.h"

#include <cstdlib>
#include <cstring>
#include <initializer_list>

namespace vulkan_probe {

inline int finish(const char *name, int code)
{
    probe_result(stdout, name, code == 0);
    return probe_finish(stdout, code);
}

[[noreturn]] inline void stop(const char *name, int code)
{
    std::exit(finish(name, code));
}

struct Arguments {
    const char *positional[4]{};
    unsigned count = 0;
    const char *only = nullptr;
    const char *icd = nullptr;
    bool attachment_work = false;
    bool require_graphics = false;
};

struct Syntax {
    unsigned positional;
    std::initializer_list<const char *> groups{};
    bool optional_icd = false;
    bool attachment_work = false;
    bool optional_path = false;
    bool require_graphics = false;
    std::initializer_list<const char *> path_alternatives{};
};

inline bool value_is(const char *value, std::initializer_list<const char *> choices)
{
    for (const char *choice : choices)
        if (!std::strcmp(value, choice))
            return true;
    return false;
}

inline bool path(const char *value)
{
    return *value && value[0] != '-';
}

inline bool parse(int argc, char **argv, const Syntax &syntax, Arguments &args)
{
    struct State {
        const Syntax &syntax;
        Arguments &args;
    } state{syntax, args};
    const auto consume = [](int remaining, char *const *items, void *data) {
        auto &state = *static_cast<State *>(data);
        auto &args = state.args;
        const auto &syntax = state.syntax;
        const char *value = items[0];
        if (syntax.require_graphics && !args.require_graphics &&
            !std::strcmp(value, "--require-graphics")) {
            args.require_graphics = true;
            return 1;
        }
        if (args.count < syntax.positional && path(value)) {
            args.positional[args.count++] = value;
            return 1;
        }
        if (syntax.optional_path && args.count == syntax.positional &&
            (path(value) || value_is(value, syntax.path_alternatives))) {
            args.positional[args.count++] = value;
            return 1;
        }
        // Fragment restrictions historically accepts its flags before either path.
        if (args.count < syntax.positional && !syntax.require_graphics)
            return 0;
        if (!args.only && !std::strncmp(value, "--only=", 7) &&
            value_is(value + 7, syntax.groups)) {
            args.only = value + 7;
            return 1;
        }
        if (syntax.optional_icd && !args.icd &&
            !std::strncmp(value, "--icd=", 6) && path(value + 6)) {
            args.icd = value + 6;
            return 1;
        }
        if (syntax.attachment_work && remaining == 1 &&
            !std::strcmp(value, "--attachment-work")) {
            args.attachment_work = true;
            return 1;
        }
        return 0;
    };
    probe_options options{};
    return probe_parse(argc, argv, consume, &state, &options) &&
        options.adapter == PROBE_OURS && args.count >= syntax.positional;
}

inline bool parse_core(int argc, char **argv, Arguments &args)
{
    if (argc < 2)
        return false;
    if (!std::strcmp(argv[1], "offline"))
        return parse(argc, argv, {2}, args);
    if (std::strcmp(argv[1], "native"))
        return false;
    if (argc == 5 && std::strcmp(argv[4], "discovery"))
        return false;
    return parse(argc, argv, {argc == 5 ? 4u : 3u}, args);
}

inline bool parse_debug_marker(int argc, char **argv, Arguments &args)
{
    if (argc == 3)
        return parse(argc, argv, {2}, args);
    return argc == 4 && std::strcmp(argv[1], "installed") &&
        value_is(argv[3], {"loader", "icd"}) && parse(argc, argv, {3}, args);
}

inline bool parse_profiled_icd(int argc, char **argv, Arguments &args, bool &direct)
{
    direct = argc == 5 && !std::strcmp(argv[4], "--icd-direct");
    return parse(argc - (direct ? 1 : 0), argv, {3}, args);
}

inline bool parse_fragment(int argc, char **argv, Arguments &args)
{
    return parse(argc, argv, {1, {"gating", "instance-dependency", "boxes", "core-mask", "static", "dynamic-rects",
        "enable-mode", "zero-rectangles", "rectangle-edges", "color-write",
        "color-mask", "viewport", "sample-mask", "interplay", "state", "rejections"},
        false, false, true, true}, args);
}

inline bool parse_large_framebuffer(int argc, char **argv, Arguments &args)
{
    return parse(argc, argv, {1, {"limits", "corners", "full", "bounds",
        "negative-height", "render-area"}, true}, args);
}

} // namespace vulkan_probe
#endif
