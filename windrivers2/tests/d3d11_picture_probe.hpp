// SPDX-License-Identifier: MIT
#ifndef ROUNDS_D3D11_PICTURE_PROBE_HPP
#define ROUNDS_D3D11_PICTURE_PROBE_HPP

#include "native_harness/d3d.h"

#include <cstdio>
#include <cstring>

// Keep the existing spelling for manual runs of the in-process WARP oracle.
inline bool parse_picture_probe(int argc, char **argv, probe_options &options)
{
    bool warp_only = false;
    const auto legacy_option = [](int, char *const args[], void *data) {
        auto &seen = *static_cast<bool *>(data);
        if (seen || std::strcmp(args[0], "--warp-only") != 0)
            return 0;
        seen = true;
        return 1;
    };

    if (!probe_parse(argc, argv, legacy_option, &warp_only, &options) ||
        (warp_only && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        std::fputs("Usage: [--reference warp|basic-render | --warp-only]\n", stderr);
        return false;
    }
    if (warp_only)
        options.adapter = PROBE_WARP;
    return true;
}

#endif
