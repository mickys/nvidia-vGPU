/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_STAGING_MIP_COPY_PATTERN_H
#define OSVGPU_STAGING_MIP_COPY_PATTERN_H

#include <stdint.h>

enum {
    COPY_WIDTH = 133, COPY_HEIGHT = 47, COPY_MIPS = 5, COPY_SLICES = 2,
    COPY_BOX_WIDTH = 13, COPY_BOX_HEIGHT = 4,
    COPY_UPDATED_SUBRESOURCE = COPY_MIPS + 2
};

struct staging_copy_region {
    const char *label;
    unsigned src_subresource, dst_subresource;
    unsigned left, top, dst_x, dst_y;
};

static const struct staging_copy_region staging_copy_regions[] = {
    {"mip 1->2 (+X,+Y)", 1, 2, 4, 2, 7, 5},
    {"mip 2->1 (-X,-Y)", 2, 1, 7, 5, 4, 2},
};

/* Slice-major subresource IDs: mip + slice * COPY_MIPS. */
static const struct staging_copy_region staging_array_copy_regions[] = {
    {"slice 0 mip 1 -> slice 1 mip 2", 1, COPY_MIPS + 2, 4, 2, 7, 5},
    {"slice 1 mip 2 -> slice 0 mip 1", COPY_MIPS + 2, 1, 7, 5, 4, 2},
};

static inline uint32_t staging_copy_pixel(unsigned subresource, unsigned x, unsigned y)
{
    return 0xa5000000u | (subresource << 16) | (y << 8) | x;
}

static inline uint32_t staging_copy_expected(unsigned subresource, unsigned x, unsigned y,
    const struct staging_copy_region *region)
{
    if (region && subresource == region->dst_subresource &&
        x >= region->dst_x && x < region->dst_x + COPY_BOX_WIDTH &&
        y >= region->dst_y && y < region->dst_y + COPY_BOX_HEIGHT)
        return staging_copy_pixel(region->src_subresource, x - region->dst_x + region->left,
            y - region->dst_y + region->top);
    return staging_copy_pixel(subresource, x, y);
}

#endif
