/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_STAGING_MIP_COPY_PATTERN_H
#define OSVGPU_STAGING_MIP_COPY_PATTERN_H

#include <stdint.h>

enum {
    COPY_WIDTH = 133, COPY_HEIGHT = 47, COPY_MIPS = 5,
    COPY_BOX_WIDTH = 13, COPY_BOX_HEIGHT = 4
};

struct staging_copy_region {
    const char *label;
    unsigned src_mip, dst_mip;
    unsigned left, top, dst_x, dst_y;
};

static const struct staging_copy_region staging_copy_regions[] = {
    {"mip 1->2 (+X,+Y)", 1, 2, 4, 2, 7, 5},
    {"mip 2->1 (-X,-Y)", 2, 1, 7, 5, 4, 2},
};

static inline uint32_t staging_copy_pixel(unsigned mip, unsigned x, unsigned y)
{
    return 0xa5000000u | (mip << 16) | (y << 8) | x;
}

static inline uint32_t staging_copy_expected(unsigned mip, unsigned x, unsigned y,
    const struct staging_copy_region *region)
{
    if (region && mip == region->dst_mip &&
        x >= region->dst_x && x < region->dst_x + COPY_BOX_WIDTH &&
        y >= region->dst_y && y < region->dst_y + COPY_BOX_HEIGHT)
        return staging_copy_pixel(region->src_mip, x - region->dst_x + region->left,
            y - region->dst_y + region->top);
    return staging_copy_pixel(mip, x, y);
}

#endif
