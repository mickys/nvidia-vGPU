/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_COMPUTE_TILES_H
#define OSVGPU_COMPUTE_TILES_H

#include <stdint.h>
#include "osvgpu/wire.h"

#define OSVGPU_COMPUTE_LOGICAL_GROUP_LIMIT 65535u

struct osvgpu_compute_tile {
    uint32_t base[3];
    uint32_t count[3];
};

struct osvgpu_compute_tiles {
    uint32_t logical_count[3];
    uint32_t step[3];
    uint32_t next_base[3];
    int done;
};

/* Partition the logical grid into rectangular launches. The caller supplies
 * a workgroup budget appropriate to the admitted shader and local size.
 * Prefer contiguous X runs, then Y rows, then Z slices. */
static inline int osvgpu_compute_tiles_init(struct osvgpu_compute_tiles *tiles,
    const uint32_t logical_count[3], uint32_t group_budget)
{
    if (!tiles || !logical_count || !group_budget)
        return OSVGPU_ERR_ARGUMENT;
    for (unsigned axis = 0; axis < 3; ++axis)
        if (logical_count[axis] > OSVGPU_COMPUTE_LOGICAL_GROUP_LIMIT)
            return OSVGPU_ERR_RANGE;

    tiles->done = !logical_count[0] || !logical_count[1] || !logical_count[2];
    for (unsigned axis = 0; axis < 3; ++axis) {
        const uint32_t count = logical_count[axis];
        tiles->logical_count[axis] = count;
        tiles->next_base[axis] = 0;
        tiles->step[axis] = count < group_budget ? count : group_budget;
        if (tiles->step[axis])
            group_budget /= tiles->step[axis];
    }
    return OSVGPU_OK;
}

/* Advance with constant storage, even for a 65535³ dispatch. The caller
 * submits a tile before requesting the next one and can stop on any error. */
static inline int osvgpu_compute_tiles_next(struct osvgpu_compute_tiles *tiles,
    struct osvgpu_compute_tile *tile)
{
    if (tiles->done)
        return 0;
    for (unsigned axis = 0; axis < 3; ++axis) {
        const uint32_t base = tiles->next_base[axis];
        const uint32_t remaining = tiles->logical_count[axis] - base;
        tile->base[axis] = base;
        tile->count[axis] = remaining < tiles->step[axis] ? remaining : tiles->step[axis];
    }
    for (unsigned axis = 0; axis < 3; ++axis) {
        tiles->next_base[axis] += tile->count[axis];
        if (tiles->next_base[axis] < tiles->logical_count[axis])
            return 1;
        tiles->next_base[axis] = 0;
    }
    tiles->done = 1;
    return 1;
}
#endif
