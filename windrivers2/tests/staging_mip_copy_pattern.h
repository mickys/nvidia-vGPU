/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_STAGING_MIP_COPY_PATTERN_H
#define OSVGPU_STAGING_MIP_COPY_PATTERN_H

#include <stdint.h>

enum {
    COPY_WIDTH = 133, COPY_HEIGHT = 31, COPY_MIPS = 5,
    COPY_SRC_MIP = 1, COPY_DST_MIP = 2,
    COPY_LEFT = 4, COPY_TOP = 2, COPY_RIGHT = 17, COPY_BOTTOM = 6,
    COPY_DST_X = 7, COPY_DST_Y = 2
};

static inline uint32_t staging_copy_pixel(unsigned mip, unsigned x, unsigned y)
{
    return 0xa5000000u | (mip << 16) | (y << 8) | x;
}

static inline uint32_t staging_copy_expected(unsigned mip, unsigned x, unsigned y,
    int after_region)
{
    if (after_region && mip == COPY_DST_MIP &&
        x >= COPY_DST_X && x < COPY_DST_X + COPY_RIGHT - COPY_LEFT &&
        y >= COPY_DST_Y && y < COPY_DST_Y + COPY_BOTTOM - COPY_TOP)
        return staging_copy_pixel(COPY_SRC_MIP, x - COPY_DST_X + COPY_LEFT,
            y - COPY_DST_Y + COPY_TOP);
    return staging_copy_pixel(mip, x, y);
}

#endif
