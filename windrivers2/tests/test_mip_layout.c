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

/* Field by field: the struct ends in padding, whose bytes mean nothing. */
static int same_layout(const struct osvgpu_mip_layout *a, const struct osvgpu_mip_layout *b)
{
    return a->count == b->count && a->bytes == b->bytes && a->texel_bytes == b->texel_bytes &&
        !memcmp(a->levels, b->levels, sizeof(a->levels)) &&
        !memcmp(a->gob_height_log2, b->gob_height_log2, sizeof(a->gob_height_log2));
}

/* An R8 resource's chain and an A8 one's share one block-linear layout (card
 * #248): one GOB per block at every level, one byte a texel. The format rule
 * the other callers use still gives R8 one level only. */
static void one_byte_chains(void)
{
    static const uint32_t sizes[][3] = {
        {1, 1, 1}, {8, 4, 4}, {20, 12, 5}, {64, 32, 7}, {300, 7, 9}, {2048, 1024, 12},
    };
    for (unsigned c = 0; c < sizeof(sizes) / sizeof(sizes[0]); ++c) {
        const uint32_t width = sizes[c][0], height = sizes[c][1], count = sizes[c][2];
        struct osvgpu_mip_layout r8, a8, expected;
        assert(!osvgpu_one_gob_mip_layout_make(1, width, height, count, &expected));
        assert(!osvgpu_resource_mip_layout_make(61, width, height, count, &r8));
        assert(!osvgpu_resource_mip_layout_make(65, width, height, count, &a8));
        struct osvgpu_mip_layout other;
        assert(!osvgpu_color_mip_layout_make(61, width, height, count, &other) == (count == 1));
        /* What the miniport asks of a descriptor. */
        const uint32_t bytes = (expected.bytes + 4095u) & ~4095u;
        const uint32_t flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (count << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        assert(!osvgpu_mip_layout_from_resource(61, width, height, expected.levels[0].row_bytes,
            bytes, flags, &other) && same_layout(&other, &expected));
        assert(osvgpu_mip_layout_from_resource(61, width, height,
            expected.levels[0].row_bytes + 64, bytes, flags, &other));
        assert(osvgpu_mip_layout_from_resource(61, width, height, expected.levels[0].row_bytes,
            expected.bytes - 1, flags, &other));
        assert(same_layout(&r8, &expected) && same_layout(&a8, &expected));
        assert(r8.texel_bytes == 1 && r8.count == count);
        uint32_t end = 0;
        for (uint32_t mip = 0; mip < count; ++mip) {
            const struct osvgpu_mip_level *l = &r8.levels[mip];
            assert(l->width == (width >> mip ? width >> mip : 1) &&
                l->height == (height >> mip ? height >> mip : 1));
            assert(l->offset == end && !(l->row_bytes & 63) && l->row_bytes >= l->width &&
                l->bytes == l->row_bytes * ((l->height + 7) & ~7u));
            end += l->bytes;
        }
        assert(end == r8.bytes);
        /* One level too many is refused for both. */
        uint32_t extent = width > height ? width : height, levels = 0;
        while (extent) { ++levels; extent >>= 1; }
        assert(osvgpu_resource_mip_layout_make(61, width, height, levels + 1, &r8));
        assert(osvgpu_resource_mip_layout_make(65, width, height, levels + 1, &a8));
    }
}

static void rgba8_4x_storage_and_resolve(void)
{
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_rgba8_4x_layout_make(9, 5, &layout));
    assert(layout.levels[0].width == 18 && layout.levels[0].height == 10);
    assert(layout.levels[0].row_bytes == 128 && layout.bytes == 2048);

    /* Independent GOB offsets at the origin and across each tile boundary. */
    const uint32_t offsets[3][4] = {
        {0, 4, 16, 20}, {512, 516, 528, 532}, {1024, 1028, 1040, 1044}
    };
    const uint32_t coords[3][2] = {{0, 0}, {8, 0}, {0, 4}};
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned sample = 0; sample < 4; ++sample) {
            uint32_t offset;
            assert(!osvgpu_rgba8_4x_sample_offset(&layout, coords[i][0],
                coords[i][1], sample, &offset));
            assert(offset == offsets[i][sample]);
        }

    uint8_t backing[2048] = {0};
    uint8_t seen[2048 / 4] = {0};
    for (unsigned y = 0; y < 5; ++y)
        for (unsigned x = 0; x < 9; ++x)
            for (unsigned sample = 0; sample < 4; ++sample) {
                uint32_t offset;
                assert(!osvgpu_rgba8_4x_sample_offset(&layout, x, y, sample, &offset));
                assert(offset % 4 == 0 && offset + 4 <= sizeof(backing));
                assert(!seen[offset / 4]);
                seen[offset / 4] = 1;
                backing[offset + 0] = x + sample * 2;
                backing[offset + 1] = y + sample * 4;
                backing[offset + 2] = sample & 1 ? 255 : 0;
                backing[offset + 3] = 255;
            }

    const unsigned pitch = 40;
    uint8_t resolved[5 * 40];
    memset(resolved, 0xff, sizeof(resolved));
    assert(osvgpu_rgba8_4x_resolve_linear(9, 5, backing, sizeof(backing) - 1,
        resolved, pitch, sizeof(resolved)));
    assert(osvgpu_rgba8_4x_resolve_linear(9, 5, backing, sizeof(backing),
        resolved, pitch, sizeof(resolved) - 5));
    assert(osvgpu_rgba8_4x_resolve_linear(9, 5, backing, sizeof(backing),
        resolved, 35, sizeof(resolved)));
    for (unsigned y = 0; y < 5; ++y)
        for (unsigned byte = 0; byte < pitch; ++byte)
            assert(resolved[y * pitch + byte] == 0xff);
    assert(!osvgpu_rgba8_4x_resolve_linear(9, 5, backing, sizeof(backing),
        resolved, pitch, sizeof(resolved)));
    for (unsigned y = 0; y < 5; ++y) {
        for (unsigned x = 0; x < 9; ++x) {
            assert(resolved[y * pitch + x * 4 + 0] == x + 3);
            assert(resolved[y * pitch + x * 4 + 1] == y + 6);
            assert(resolved[y * pitch + x * 4 + 2] == 128);
            assert(resolved[y * pitch + x * 4 + 3] == 255);
        }
        for (unsigned byte = 36; byte < pitch; ++byte)
            assert(resolved[y * pitch + byte] == 0xff);
    }

    /* Cross both GOB boundaries and resolve into a different-sized surface.
     * Compare the entire readback, including untouched pixels and row padding. */
    const struct osvgpu_rgba8_resolve_region region = {7, 3, 2, 1, 2, 2};
    uint8_t readback[4 * 28], expected[sizeof(readback)];
    memset(readback, 0xa5, sizeof(readback));
    memset(expected, 0xa5, sizeof(expected));
    const uint8_t pixels[2][8] = {
        {10, 9, 128, 255, 11, 9, 128, 255},
        {10, 10, 128, 255, 11, 10, 128, 255},
    };
    memcpy(expected + 28 + 8, pixels[0], sizeof(pixels[0]));
    memcpy(expected + 56 + 8, pixels[1], sizeof(pixels[1]));

    const struct osvgpu_rgba8_resolve_region invalid[] = {
        {7, 3, 2, 1, 0, 2}, {7, 3, 2, 1, 2, 0},
        {8, 3, 2, 1, 2, 2}, {7, 4, 2, 1, 2, 2},
        {7, 3, 5, 1, 2, 2}, {7, 3, 2, 3, 2, 2},
        {UINT32_MAX, 3, 2, 1, 2, 2}, {7, 3, 2, 1, UINT32_MAX, 2},
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        assert(osvgpu_rgba8_4x_resolve_linear_region(9, 5, backing, sizeof(backing),
            6, 4, readback, 28, sizeof(readback), &invalid[i]));
    assert(osvgpu_rgba8_4x_resolve_linear_region(9, 5, backing, sizeof(backing) - 1,
        6, 4, readback, 28, sizeof(readback), &region));
    assert(osvgpu_rgba8_4x_resolve_linear_region(9, 5, backing, sizeof(backing),
        6, 4, readback, 28, 107, &region));
    assert(osvgpu_rgba8_4x_resolve_linear_region(9, 5, backing, sizeof(backing),
        6, 4, readback, 23, sizeof(readback), &region));
    for (unsigned i = 0; i < sizeof(readback); ++i)
        assert(readback[i] == 0xa5);
    assert(!osvgpu_rgba8_4x_resolve_linear_region(9, 5, backing, sizeof(backing),
        6, 4, readback, 28, 108, &region));
    assert(!memcmp(readback, expected, sizeof(readback)));
    puts("RGBA8 4x bounded resolve: sample reduction, backing limits and readback passed");

    uint32_t offset;
    assert(osvgpu_rgba8_4x_sample_offset(&layout, 9, 0, 0, &offset));
    assert(osvgpu_rgba8_4x_sample_offset(&layout, 0, 5, 0, &offset));
    assert(osvgpu_rgba8_4x_sample_offset(&layout, 0, 0, 4, &offset));
    assert(osvgpu_rgba8_4x_layout_make(0, 5, &layout));
    assert(osvgpu_rgba8_4x_layout_make(UINT32_MAX, 5, &layout));
    assert(osvgpu_rgba8_4x_layout_make(8192, 8192, &layout));
}

static void tiled_array_descriptor(void)
{
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .size = sizeof(desc),
        .version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION,
        .width = 33, .height = 23, .pitch = 192,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        .flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (6u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT),
        .allocation_bytes = 24576,
    };
    struct osvgpu_mip_layout layout;
    struct osvgpu_array_span span;
    assert(!osvgpu_array_layout_from_resource(&desc, &layout) && layout.bytes == 7680);
    assert(!osvgpu_array_span_make(&layout, 3, desc.allocation_bytes, 17, &span));
    assert(span.mip == 5 && span.layer_base == 15360 && span.begin == 22528 && span.end == 23040);
    uint32_t offset;
    assert(!osvgpu_array_texel_offset(&layout, &span, 0, 0, &offset) && offset == 22528);
    assert(osvgpu_array_texel_offset(&layout, &span, 1, 0, &offset));
    assert(osvgpu_array_span_make(&layout, 3, 23039, 17, &span));
    assert(osvgpu_array_span_make(&layout, 3, desc.allocation_bytes, 18, &span));
    assert(osvgpu_array_span_make(&layout, 3, desc.allocation_bytes, UINT32_MAX, &span));
    assert(osvgpu_array_layout_make(33, 23, 6, UINT32_MAX, &layout, &offset));
    assert(osvgpu_array_layout_make(33, 23, UINT32_MAX, 3, &layout, &offset));
    assert(osvgpu_array_layout_make(2048, 2048, 1, 2, &layout, &offset));
    assert(!osvgpu_array_layout_make(2048, 1024, 1, 2, &layout, &offset));
    assert(offset == OSVGPU_RESOURCE_MAX_BYTES);

    const osvgpu_umd_resource_desc valid = desc;
    for (unsigned i = 0; i < 10; ++i) {
        desc = valid;
        switch (i) {
        case 0: desc.version = OSVGPU_UMD_RESOURCE_VERSION; break;
        case 1: desc.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION; break;
        case 2: ++desc.version; break;
        case 3: desc.shared_format = 29; break;
        case 4: --desc.pitch; break;
        case 5: desc.flags |= OSVGPU_UMD_RESOURCE_RGBA8_4X; break;
        case 6: desc.flags &= ~OSVGPU_UMD_RESOURCE_LAYER_MASK; break;
        case 7: desc.allocation_bytes -= OSVGPU_PAGE_BYTES; break;
        case 8: desc.allocation_bytes += OSVGPU_PAGE_BYTES; break;
        case 9: desc.format = OSVGPU_DXGI_FORMAT_BGRA8_SRGB; break;
        }
        assert(osvgpu_array_layout_from_resource(&desc, &layout));
    }
    desc = valid;
    desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    assert(!osvgpu_array_layout_from_resource(&desc, &layout));
    desc = valid;
    desc.flags = 0;
    assert(!osvgpu_umd_resource_version_valid(&desc));
    desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    assert(osvgpu_umd_resource_version_valid(&desc));
    desc.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION;
    desc.shared_format = 29;
    assert(osvgpu_umd_resource_version_valid(&desc));
    puts("Tiled array descriptor versions, spans, bounds and byte cap passed");
}

static void volume_descriptor_versions(void)
{
    struct osvgpu_mip_layout layout;
    const osvgpu_umd_resource_desc volume = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = OSVGPU_UMD_RESOURCE_TILED_VOLUME_VERSION,
        .size = sizeof(osvgpu_umd_resource_desc),
        .width = 8, .height = 8, .pitch = 64,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
        .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (4u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        .allocation_bytes = 8192,
        .shared_format = 8,
    };
#if OSVGPU_INTERNAL_SPIRV_MIP_CHAINS
    assert(!osvgpu_volume_layout_from_resource(&volume, &layout));
    assert(layout.bytes == 7680 && layout.levels[3].offset == 7168);
#else
    assert(!osvgpu_umd_resource_version_valid(&volume));
    assert(osvgpu_volume_layout_from_resource(&volume, &layout));
#endif
    for (unsigned i = 0; i < 6; ++i) {
        osvgpu_umd_resource_desc invalid = volume;
        switch (i) {
        case 0: invalid.shared_format = 0; break;
        case 1: invalid.shared_format = UINT32_MAX; break;
        case 2: invalid.allocation_bytes -= OSVGPU_PAGE_BYTES; break;
        case 3: invalid.flags |= 2u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT; break;
        case 4: invalid.flags += 1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT; break;
        case 5: invalid.version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION; break;
        }
        assert(osvgpu_volume_layout_from_resource(&invalid, &layout));
    }
    puts("Tiled volume descriptor version and bounds passed");
}

static void bc3_linear_layout(void)
{
    struct osvgpu_mip_layout layout;
    const uint32_t dimensions[][2] = {{67, 19}, {33, 9}, {16, 4}, {8, 2}, {4, 1}, {2, 1}, {1, 1}};
    const uint32_t offsets[] = {0, 2560, 3328, 3584, 3840, 4096, 4352};
    assert(!osvgpu_bc3_layout_make(67, 19, 7, &layout));
    for (unsigned mip = 0; mip < 7; ++mip) {
        assert(layout.levels[mip].width == dimensions[mip][0]);
        assert(layout.levels[mip].height == dimensions[mip][1]);
        assert(layout.levels[mip].offset == offsets[mip]);
        assert(layout.levels[mip].row_bytes == (mip == 0 ? 512 : 256));
    }
    assert(layout.bytes == 4608 && osvgpu_bc3_allocation_bytes(&layout) == 8192);
    osvgpu_umd_resource_desc desc = {
        .version = OSVGPU_UMD_RESOURCE_VERSION, .format = OSVGPU_DXGI_FORMAT_BC3_UNORM,
        .width = 67, .height = 19, .pitch = 512, .allocation_bytes = 8192,
        .flags = OSVGPU_UMD_RESOURCE_LINEAR_BC3 | (7u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
    };
    assert(!osvgpu_bc3_layout_from_resource(&desc, &layout));
    desc.allocation_bytes = 4096;
    assert(osvgpu_bc3_layout_from_resource(&desc, &layout));
    desc.allocation_bytes = 8192;
    desc.pitch = 256;
    assert(osvgpu_bc3_layout_from_resource(&desc, &layout));
    desc.pitch = 512;
    desc.flags |= OSVGPU_UMD_RESOURCE_TILED_MIPS;
    assert(osvgpu_bc3_layout_from_resource(&desc, &layout));

    assert(!osvgpu_bc3_layout_make(512, 512, 1, &layout));
    assert(layout.levels[0].row_bytes == 2048 && layout.bytes == 262144);
    assert(!osvgpu_bc3_layout_make(4096, 4096, 1, &layout));
    assert(layout.bytes == OSVGPU_RESOURCE_MAX_BYTES);
    assert(osvgpu_bc3_layout_make(4096, 4096, 2, &layout));
    assert(osvgpu_bc3_layout_make(0, 19, 1, &layout));
    assert(osvgpu_bc3_layout_make(UINT32_MAX, 19, 1, &layout));
    assert(osvgpu_bc3_layout_make(67, 19, 0, &layout));
    assert(osvgpu_bc3_layout_make(67, 19, 8, &layout));
    assert(osvgpu_bc3_upload_pitch_valid(67, 19, 288));
    assert(!osvgpu_bc3_upload_pitch_valid(67, 19, 271));
    assert(osvgpu_bc3_upload_pitch_valid(1, 1, 16));
    assert(!osvgpu_color_texel_bytes(OSVGPU_DXGI_FORMAT_BC3_UNORM));
}

static void bc3_tiled_layout(void)
{
    struct osvgpu_mip_layout layout;
    osvgpu_umd_resource_desc desc = {
        .version = OSVGPU_UMD_RESOURCE_VERSION, .format = OSVGPU_DXGI_FORMAT_BC3_UNORM,
        .width = 67, .height = 517, .pitch = 320, .allocation_bytes = 114688,
        .flags = OSVGPU_UMD_RESOURCE_TILED_BC3 | (10u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
    };
    const uint32_t offsets[] = {0, 81920, 106496, 110592, 111616,
        112128, 112640, 113152, 113664, 114176};
    const uint32_t pitches[] = {320, 192, 64, 64, 64, 64, 64, 64, 64, 64};
    const uint8_t tile_heights[] = {4, 4, 3, 1, 0, 0, 0, 0, 0, 0};
    assert(!osvgpu_bc3_layout_from_resource(&desc, &layout));
    for (unsigned i = 0; i < 10; ++i) {
        assert(layout.levels[i].offset == offsets[i] && layout.levels[i].row_bytes == pitches[i]);
        assert(layout.gob_height_log2[i] == tile_heights[i]);
    }
    uint32_t address;
    assert(!osvgpu_bc3_tiled_block_offset(&layout, 0, 0, 8, &address) && address == 512);
    assert(!osvgpu_bc3_tiled_block_offset(&layout, 0, 4, 0, &address) && address == 8192);
    assert(!osvgpu_bc3_tiled_block_offset(&layout, 0, 16, 128, &address) && address == 73728);
    assert(!osvgpu_bc3_tiled_block_offset(&layout, 9, 0, 0, &address) && address == 114176);
    assert(osvgpu_bc3_tiled_block_offset(&layout, 0, 17, 0, &address));
    assert(osvgpu_bc3_tiled_block_offset(&layout, 0, 16, 130, &address));
    assert(osvgpu_bc3_tiled_block_offset(&layout, 9, 1, 0, &address));
    assert(osvgpu_bc3_tiled_block_offset(&layout, 10, 0, 0, &address));

    desc.allocation_bytes -= 4096;
    assert(osvgpu_bc3_layout_from_resource(&desc, &layout));
    desc.allocation_bytes += 4096;
    ++desc.pitch;
    assert(osvgpu_bc3_layout_from_resource(&desc, &layout));
    --desc.pitch;
    desc.flags |= OSVGPU_UMD_RESOURCE_LINEAR_BC3;
    assert(osvgpu_bc3_layout_from_resource(&desc, &layout));
    assert(osvgpu_bc3_layout_make_storage(67, 517, 1, OSVGPU_UMD_RESOURCE_TILED_BC3, &layout));
    assert(osvgpu_bc3_layout_make_storage(67, 517, 11, OSVGPU_UMD_RESOURCE_TILED_BC3, &layout));
    assert(osvgpu_bc3_layout_make_storage(4096, 4096, 2, OSVGPU_UMD_RESOURCE_TILED_BC3, &layout));
    assert(!osvgpu_bc3_layout_make_storage(17, 257, 2, OSVGPU_UMD_RESOURCE_TILED_BC3, &layout));
    assert(layout.bytes == 18432 && osvgpu_bc3_allocation_bytes(&layout) == 24576);
}

int main(void)
{
    rgba8_4x_storage_and_resolve();
    volume_descriptor_versions();
    bc3_linear_layout();
    bc3_tiled_layout();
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
    one_byte_chains();
    tiled_array_descriptor();
    puts("Bounded tiled mip layout tests passed");
    return 0;
}
