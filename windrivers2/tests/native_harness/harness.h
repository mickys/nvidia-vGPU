// SPDX-License-Identifier: MIT
#ifndef ROUNDS_NATIVE_HARNESS_H
#define ROUNDS_NATIVE_HARNESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <wchar.h>

#ifdef __cplusplus
extern "C" {
#endif

enum probe_adapter { PROBE_OURS, PROBE_WARP, PROBE_BASIC_RENDER };

struct probe_options {
    enum probe_adapter adapter;
    const char *out_dir;
    const char *reference_dir;
};

// Consume one probe-specific argument group, or return 0 for invalid input.
typedef int (*probe_parse_arg)(int argc, char *const argv[], void *data);
bool probe_parse(int argc, char *const argv[], probe_parse_arg parse_arg,
                 void *data, struct probe_options *options);

#ifdef _WIN32
bool probe_running_under_wine(void);
#endif

bool probe_adapter_matches(enum probe_adapter kind, const wchar_t *description,
                           uint32_t vendor, uint32_t device, bool software);

// Names are probe-owned single-line labels. Diagnostics go to stderr.
void probe_result(FILE *out, const char *name, bool passed);
// Conventional probe codes: 0 passed, 1 check failed, 2 usage or setup failed.
int probe_finish(FILE *out, int code);

struct probe_pixel_region {
    size_t pixels;
    size_t mismatches;
    unsigned max_delta;
};

struct probe_pixel_diff {
    struct probe_pixel_region edge;
    struct probe_pixel_region interior;
};

// RGBA8 rows with independent byte pitches. A nonzero byte in the tightly
// packed edge mask marks a raster edge. With no mask, use the image perimeter.
// Pixels mismatch if any channel exceeds tolerance. Invalid layouts return false.
bool probe_compare_rgba8(const void *actual, size_t actual_pitch,
                         const void *expected, size_t expected_pitch,
                         size_t width, size_t height, const uint8_t *edge_mask,
                         uint8_t tolerance, struct probe_pixel_diff *diff);

#ifdef __cplusplus
}
#endif
#endif
