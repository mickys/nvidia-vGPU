/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include "osvgpu/compute_tiles.h"

static void check_grid(const uint32_t extent[3], uint32_t budget)
{
    const size_t volume = (size_t)extent[0] * extent[1] * extent[2];
    unsigned char *seen = calloc(volume ? volume : 1, 1);
    assert(seen);
    struct osvgpu_compute_tiles tiles;
    struct osvgpu_compute_tile tile;
    assert(osvgpu_compute_tiles_init(&tiles, extent, budget) == OSVGPU_OK);
    while (osvgpu_compute_tiles_next(&tiles, &tile)) {
        uint64_t groups = 1;
        for (unsigned axis = 0; axis < 3; ++axis) {
            assert(tile.count[axis]);
            assert(tile.base[axis] + tile.count[axis] <= extent[axis]);
            groups *= tile.count[axis];
        }
        assert(groups <= budget);
        for (uint32_t z = 0; z < tile.count[2]; ++z)
            for (uint32_t y = 0; y < tile.count[1]; ++y)
                for (uint32_t x = 0; x < tile.count[0]; ++x) {
                    const size_t index = ((size_t)(tile.base[2] + z) * extent[1] +
                        tile.base[1] + y) * extent[0] + tile.base[0] + x;
                    assert(seen[index] == 0);
                    seen[index] = 1;
                }
    }
    for (size_t i = 0; i < volume; ++i)
        assert(seen[i] == 1);
    assert(!osvgpu_compute_tiles_next(&tiles, &tile));
    free(seen);
}

int main(void)
{
    const uint32_t maximum = OSVGPU_COMPUTE_LOGICAL_GROUP_LIMIT;
    for (unsigned axis = 0; axis < 3; ++axis) {
        uint32_t extent[3] = {3, 3, 3};
        extent[axis] = maximum;
        check_grid(extent, 512);
        extent[axis] = 0;
        check_grid(extent, 512);
        extent[axis] = maximum + 1;
        struct osvgpu_compute_tiles tiles;
        assert(osvgpu_compute_tiles_init(&tiles, extent, 512) == OSVGPU_ERR_RANGE);
    }
    const uint32_t odd[3] = {17, 13, 11};
    for (uint32_t budget = 1; budget < 1024; ++budget)
        check_grid(odd, budget);

    const uint32_t largest[3] = {maximum, maximum, maximum};
    struct osvgpu_compute_tiles tiles;
    struct osvgpu_compute_tile tile;
    assert(osvgpu_compute_tiles_init(&tiles, largest, 0) == OSVGPU_ERR_ARGUMENT);
    assert(osvgpu_compute_tiles_init(&tiles, largest, 256) == OSVGPU_OK);
    assert(osvgpu_compute_tiles_next(&tiles, &tile));
    assert(tile.base[0] == 0 && tile.base[1] == 0 && tile.base[2] == 0);
    assert(tile.count[0] == 256 && tile.count[1] == 1 && tile.count[2] == 1);
    assert(osvgpu_compute_tiles_next(&tiles, &tile));
    assert(tile.base[0] == 256 && tile.base[1] == 0 && tile.base[2] == 0);
    puts("PASS bounded rectangular compute tile coverage");
    return 0;
}
