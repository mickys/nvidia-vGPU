// SPDX-License-Identifier: MIT
#include "vulkan_native_probe.hpp"

int main(int argc, char **argv)
{
    using namespace vulkan_probe;
    if (argc < 2)
        return finish("arguments", 2);

    Arguments args;
    bool valid;
    if (!std::strcmp(argv[1], "core"))
        valid = parse_core(argc - 1, argv + 1, args);
    else if (!std::strcmp(argv[1], "marker"))
        valid = parse_debug_marker(argc - 1, argv + 1, args);
    else if (!std::strcmp(argv[1], "catalog"))
        valid = parse(argc - 1, argv + 1, {2, {}, false, true}, args);
    else if (!std::strcmp(argv[1], "fragment"))
        valid = parse_fragment(argc - 1, argv + 1, args);
    else if (!std::strcmp(argv[1], "optional"))
        valid = parse(argc - 1, argv + 1, {1, {}, false, true, true}, args);
    else if (!std::strcmp(argv[1], "large"))
        valid = parse_large_framebuffer(argc - 1, argv + 1, args);
    else
        valid = parse(argc - 1, argv + 1, {1, {"values", "limits"}, true}, args);
    return valid ? finish("arguments", 0) : finish("arguments", 2);
}
