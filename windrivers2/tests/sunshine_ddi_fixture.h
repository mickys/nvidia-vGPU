/* SPDX-License-Identifier: MIT */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct sunshine_ddi_case {
    const uint32_t *vs, *ps;
    size_t vs_bytes, ps_bytes;
    const void *input;
    unsigned input_format, input_width, input_pitch;
    unsigned parent, format, width, height, planes, blend;
    const void *matrix;
    float offset[4], white[4];
};

struct sunshine_ddi_result {
    unsigned pitch, offset, bytes, words, count, planes;
    unsigned width, height, texel_bytes;
    unsigned pixel_offsets[192];
    uint8_t readback[192 * 8];
    float viewports[3][6];
    const char *step;
};

typedef long (*sunshine_raster_fn)(void *, struct sunshine_ddi_result *, void *);
long sunshine_ddi_draw(const struct sunshine_ddi_case *, struct sunshine_ddi_result *,
    sunshine_raster_fn, void *);

#ifdef __cplusplus
}
#endif
