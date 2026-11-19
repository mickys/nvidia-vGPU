/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/mip_layout.h"

static void coverage(uint32_t format, uint32_t width, uint32_t height, uint32_t count)
{
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_color_mip_layout_make(format, width, height, count, &layout));
    const uint32_t texel_bytes = format == 10 ? 8 : 4;
    unsigned char *seen = calloc(layout.bytes / texel_bytes, 1);
    assert(seen);
    uint32_t address;
    for (uint32_t mip = 0; mip < count; ++mip) {
        const struct osvgpu_mip_level *l = &layout.levels[mip];
        for (uint32_t y = 0; y < l->height; ++y)
            for (uint32_t x = 0; x < l->width; ++x) {
                assert(!osvgpu_mip_texel_offset(&layout, mip, x, y, &address));
                assert(address % texel_bytes == 0 && address >= l->offset &&
                    address + texel_bytes <= l->offset + l->bytes);
                assert(!seen[address / texel_bytes]); seen[address / texel_bytes] = 1;
            }
        address = UINT32_MAX;
        assert(osvgpu_mip_texel_offset(&layout, mip, l->width, 0, &address));
        assert(address == UINT32_MAX);
        assert(osvgpu_mip_texel_offset(&layout, mip, 0, l->height, &address));
    }
    assert(osvgpu_mip_texel_offset(&layout, count, 0, 0, &address));
    free(seen);
}

int main(void)
{
    struct osvgpu_mip_layout layout, saved;
    assert(!osvgpu_mip_layout_make(1024, 1, 11, &layout));
    const uint32_t sizes[] = {32768,16384,8192,4096,2048,1024,512,512,512,512,512};
    uint32_t total = 0;
    for (unsigned i = 0; i < 11; ++i) {
        assert(layout.levels[i].offset == total && layout.levels[i].bytes == sizes[i]);
        total += sizes[i];
    }
    assert(layout.bytes == total && layout.levels[10].width == 1);
    /* Independent sector table from TuringColor2D: x=0/4/8/12 texels,
     * y=0..7. Each entry locates the first byte of its 16-byte row. */
    const uint32_t expected[8][4] = {
        {0,64,256,320},{16,80,272,336},{32,96,288,352},{48,112,304,368},
        {128,192,384,448},{144,208,400,464},{160,224,416,480},{176,240,432,496}};
    assert(!osvgpu_mip_layout_make(16, 8, 1, &layout));
    for (unsigned y = 0; y < 8; ++y) for (unsigned c = 0; c < 4; ++c) {
        uint32_t offset; assert(!osvgpu_mip_texel_offset(&layout, 0, c*4, y, &offset));
        assert(offset == expected[y][c]);
    }
    coverage(28,1024,1,11); coverage(28,1,8192,14); coverage(28,8192,1,14);
    coverage(28,67,19,7); coverage(28,1024,1024,11);
    coverage(10,19,11,1);
    assert(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT == 10 && osvgpu_color_texel_bytes(10) == 8);
    assert(!osvgpu_color_mip_layout_make(10,19,11,1,&layout));
    assert(layout.levels[0].row_bytes == 192 && layout.bytes == 3072);
    const uint32_t fp16_offsets[] = {0,8,64,72,256,264,320,328,512};
    for (unsigned x = 0; x < sizeof(fp16_offsets)/sizeof(fp16_offsets[0]); ++x) {
        uint32_t offset;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,0,&offset));
        assert(offset == fp16_offsets[x]);
    }
    assert(osvgpu_color_mip_layout_make(10,19,11,2,&layout));
    assert(osvgpu_color_mip_layout_make(10,2048,2048,1,&layout));
    assert(osvgpu_color_mip_layout_make(9,19,11,1,&layout)); /* typeless */
    assert(!osvgpu_mip_layout_make(2048,2048,1,&layout));
    assert(layout.bytes == OSVGPU_RESOURCE_MAX_BYTES);
    saved = layout;
    assert(osvgpu_mip_layout_make(2048,2048,2,&layout));
    assert(!memcmp(&layout,&saved,sizeof(layout)));
    assert(osvgpu_mip_layout_make(0,1,1,&layout));
    assert(osvgpu_mip_layout_make(UINT32_MAX,1,1,&layout));
    assert(osvgpu_mip_layout_make(1,1,2,&layout));
    assert(osvgpu_mip_layout_make(16,16,0,&layout));
    assert(osvgpu_mip_layout_make(16,16,6,&layout));
    puts("Bounded tiled mip layout tests passed");
    return 0;
}
