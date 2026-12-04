// SPDX-License-Identifier: MIT
#include "harness.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>

bool probe_running_under_wine(void)
{
    return GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != NULL;
}
#endif

static const char *directory(const char *variable)
{
    const char *value = getenv(variable);
    return value && *value ? value : NULL;
}

bool probe_parse(int argc, char *const argv[], probe_parse_arg parse_arg,
                 void *data, struct probe_options *options)
{
    struct probe_options parsed = {
        PROBE_OURS, directory("ROUNDS_OUT_DIR"), directory("ROUNDS_REFERENCE_DIR")
    };

    for (int i = 1; i < argc;) {
        if (strcmp(argv[i], "--reference") == 0) {
            if (parsed.adapter != PROBE_OURS || argc - i < 2)
                return false;
            if (strcmp(argv[i + 1], "warp") == 0)
                parsed.adapter = PROBE_WARP;
            else if (strcmp(argv[i + 1], "basic-render") == 0)
                parsed.adapter = PROBE_BASIC_RENDER;
            else
                return false;
            i += 2;
        } else {
            int consumed = parse_arg ? parse_arg(argc - i, argv + i, data) : 0;
            if (consumed <= 0 || consumed > argc - i)
                return false;
            i += consumed;
        }
    }
    *options = parsed;
    return true;
}

bool probe_adapter_matches(enum probe_adapter kind, const wchar_t *description,
                           uint32_t vendor, uint32_t device, bool software)
{
    switch (kind) {
    case PROBE_OURS:
        return !software && vendor == 0x10de && device == 0x26b1 &&
            wcsstr(description, L"Open Source vGPU") != NULL;
    case PROBE_WARP:
    case PROBE_BASIC_RENDER:
        return software && vendor == 0x1414 && device == 0x008c &&
            wcscmp(description, L"Microsoft Basic Render Driver") == 0;
    }
    return false;
}

void probe_result(FILE *out, const char *name, bool passed)
{
    fprintf(out, "RESULT %s %s\n", name, passed ? "PASS" : "FAIL");
    fflush(out);
}

int probe_finish(FILE *out, int code)
{
    fprintf(out, "EXIT %d\n", code);
    fflush(out);
    return code;
}

static bool valid_layout(size_t pitch, size_t row_bytes, size_t height)
{
    return pitch >= row_bytes && height - 1 <= (SIZE_MAX - row_bytes) / pitch;
}

bool probe_compare_rgba8(const void *actual, size_t actual_pitch,
                         const void *expected, size_t expected_pitch,
                         size_t width, size_t height, const uint8_t *edge_mask,
                         uint8_t tolerance, struct probe_pixel_diff *diff)
{
    if (!actual || !expected || !diff || !width || !height || width > SIZE_MAX / 4 ||
        !valid_layout(actual_pitch, width * 4, height) ||
        !valid_layout(expected_pitch, width * 4, height))
        return false;

    *diff = (struct probe_pixel_diff){0};
    for (size_t y = 0; y < height; ++y) {
        const uint8_t *a = (const uint8_t *)actual + y * actual_pitch;
        const uint8_t *b = (const uint8_t *)expected + y * expected_pitch;

        for (size_t x = 0; x < width; ++x) {
            bool edge = edge_mask ? edge_mask[y * width + x] != 0 :
                x == 0 || y == 0 || x == width - 1 || y == height - 1;
            struct probe_pixel_region *region = edge ? &diff->edge : &diff->interior;
            unsigned delta = 0;

            for (size_t channel = 0; channel < 4; ++channel) {
                unsigned difference = (unsigned)abs(a[x * 4 + channel] - b[x * 4 + channel]);
                if (difference > delta)
                    delta = difference;
            }
            ++region->pixels;
            region->mismatches += delta > tolerance;
            if (delta > region->max_delta)
                region->max_delta = delta;
        }
    }
    return true;
}
