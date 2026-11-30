/* SPDX-License-Identifier: MIT */
/* BGRA8 4x colour targets (card #140), built with OSVGPU_INTERNAL_RGBA8_4X=1.
 * The draw validator and encoder and the 4x clear encoder take BGRA8 as they
 * take RGBA8: the same sample storage, with only the render target's hardware
 * format different. Packets are compared on the CPU; nothing runs on a GPU. */
#include "osvgpu/draw.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/wire.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* C997 color target formats A8B8G8R8 and A8R8G8B8. */
#define C997_RT_RGBA8 0xd5u
#define C997_RT_BGRA8 0xcfu

static struct osvgpu_wddm_draw fixture(uint32_t format)
{
    struct osvgpu_wddm_draw d = {0};
    d.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    d.version = OSVGPU_WDDM_COMMAND_VERSION;
    d.size = sizeof(d);
    d.operation = OSVGPU_WDDM_COMMAND_DRAW;
    d.target = 0;
    d.vs = 1;
    d.ps = 2;
    d.vs_bytes = 112;
    d.ps_bytes = 256;
    d.vs_gprs = d.ps_gprs = 24;
    d.blend.write_mask = 15;
    d.width = 32;
    d.height = 16;
    d.pitch = 256;
    d.format = format;
    d.topology = 4;
    d.count = 3;
    d.instances = 1;
    d.buffer_count = 1;
    d.attribute_count = 2;
    d.viewport_scale[0] = 0x41800000;
    d.viewport_scale[1] = 0xc1000000;
    d.viewport_scale[2] = d.depth_max = 0x3f800000;
    d.viewport_offset[0] = 0x41800000;
    d.viewport_offset[1] = 0x41000000;
    d.buffers[0] = (struct osvgpu_draw_buffer){3, 0, 32, 0};
    d.attributes[0] = (struct osvgpu_draw_attribute){0, 0, 0, 2, 0, 0};
    d.attributes[1] = (struct osvgpu_draw_attribute){1, 0, 16, 2, 0, 0};
    return d;
}

/* The two packets differ in exactly one word: the hardware format. */
static void expect_only_format(const uint32_t *rgba, const uint32_t *bgra, size_t words)
{
    unsigned differences = 0;
    for (size_t i = 0; i < words; ++i) {
        if (rgba[i] == bgra[i]) continue;
        assert(rgba[i] == C997_RT_RGBA8 && bgra[i] == C997_RT_BGRA8);
        ++differences;
    }
    assert(differences == 1);
}

static void test_draw(void)
{
    const struct osvgpu_draw_allocation base[] = {
        {0x100000, 8192, OSVGPU_UMD_RESOURCE_RGBA8_4X, 32, 16, 256,
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
        {0x130000, 4096, 1, 96, 1, 96, 0},
    };
    struct osvgpu_draw_allocation a[4];
    uint32_t rgba[OSVGPU_C997_DRAW_MAX_DWORDS], bgra[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t rgba_words, bgra_words;

    memcpy(a, base, sizeof(a));
    struct osvgpu_wddm_draw d = fixture(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM);
    assert(!osvgpu_draw_validate(&d, a, 4, NULL));
    assert(!osvgpu_encode_c997_draw(&d, a, 4, rgba, OSVGPU_C997_DRAW_MAX_DWORDS, &rgba_words));

    a[0].format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    d = fixture(OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
    assert(!osvgpu_draw_validate(&d, a, 4, NULL));
    assert(!osvgpu_encode_c997_draw(&d, a, 4, bgra, OSVGPU_C997_DRAW_MAX_DWORDS, &bgra_words));
    assert(bgra_words == rgba_words);
    expect_only_format(rgba, bgra, rgba_words);

    /* The sample storage is the same, so a single-sample sized one is short. */
    a[0].bytes = 4096;
    assert(osvgpu_draw_validate(&d, a, 4, NULL) == OSVGPU_DRAW_INVALID);

    /* BGRX8 has no 4x storage. */
    memcpy(a, base, sizeof(a));
    a[0].format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    d = fixture(OSVGPU_DXGI_FORMAT_BGRX8_UNORM);
    assert(osvgpu_draw_validate(&d, a, 4, NULL) != 0);
}

/* With a 4x D24S8 buffer (card #228) the two packets still differ only in the
 * colour target's format; a single-sample depth buffer is refused. */
static void test_draw_depth(void)
{
    const struct osvgpu_draw_allocation base[] = {
        {0x100000, 8192, OSVGPU_UMD_RESOURCE_RGBA8_4X, 32, 16, 256,
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
        {0x130000, 4096, 1, 96, 1, 96, 0},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256,
            OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
    };
    const uint32_t formats[] = {
        OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM};
    uint32_t push[2][OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words[2];
    struct osvgpu_draw_allocation a[5];
    for (unsigned i = 0; i < 2; ++i) {
        memcpy(a, base, sizeof(a));
        a[0].format = formats[i];
        struct osvgpu_wddm_draw d = fixture(formats[i]);
        /* Entry 4, compare LESS, writes on. */
        d.depth_control = 5u | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
            OSVGPU_DRAW_DEPTH_WRITE;
        assert(!osvgpu_draw_validate(&d, a, 5, NULL));
        assert(!osvgpu_encode_c997_draw(&d, a, 5, push[i], OSVGPU_C997_DRAW_MAX_DWORDS,
            &words[i]));
        a[4].flags = OSVGPU_UMD_RESOURCE_DEPTH;
        assert(osvgpu_draw_validate(&d, a, 5, NULL) == OSVGPU_DRAW_INVALID);
    }
    assert(words[0] == words[1]);
    expect_only_format(push[0], push[1], words[0]);
}

static void test_clear(void)
{
    const uint32_t color[4] = {0x3e800000u, 0x3f000000u, 0x3f400000u, 0x3f800000u};
    uint32_t old[OSVGPU_NV9097_CLEAR_DWORDS], rgba[OSVGPU_NV9097_CLEAR_DWORDS],
        bgra[OSVGPU_NV9097_CLEAR_DWORDS];
    size_t old_words, rgba_words, bgra_words;
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_rgba8_4x_layout_make(9, 5, &layout));
    const uint32_t pitch = layout.levels[0].row_bytes;
    const uint32_t bytes = (layout.bytes + 4095u) & ~4095u;

    assert(osvgpu_encode_c997_rgba8_4x_clear(0x100000, pitch, 9, 5, bytes, color,
        old, OSVGPU_NV9097_CLEAR_DWORDS, &old_words) == OSVGPU_OK);
    assert(osvgpu_encode_c997_4x_color_clear(0x100000, pitch, 9, 5, bytes,
        OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, color,
        rgba, OSVGPU_NV9097_CLEAR_DWORDS, &rgba_words) == OSVGPU_OK);
    assert(rgba_words == old_words && !memcmp(rgba, old, old_words * sizeof(*old)));
    assert(osvgpu_encode_c997_4x_color_clear(0x100000, pitch, 9, 5, bytes,
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, color,
        bgra, OSVGPU_NV9097_CLEAR_DWORDS, &bgra_words) == OSVGPU_OK);
    assert(bgra_words == rgba_words);
    expect_only_format(rgba, bgra, rgba_words);

    const uint32_t refused[] = {
        OSVGPU_DXGI_FORMAT_BGRX8_UNORM, OSVGPU_DXGI_FORMAT_BGRA8_SRGB,
        OSVGPU_DXGI_FORMAT_RGBA32_FLOAT, 0,
    };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) {
        bgra_words = 1;
        assert(osvgpu_encode_c997_4x_color_clear(0x100000, pitch, 9, 5, bytes,
            refused[i], color, bgra, OSVGPU_NV9097_CLEAR_DWORDS,
            &bgra_words) == OSVGPU_ERR_ARGUMENT && !bgra_words);
    }
    assert(osvgpu_encode_c997_4x_color_clear(0x100000, pitch, 9, 5, bytes - 4096,
        OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, color,
        bgra, OSVGPU_NV9097_CLEAR_DWORDS, &bgra_words) == OSVGPU_ERR_RANGE && !bgra_words);
}

int main(void)
{
    _Static_assert(OSVGPU_INTERNAL_RGBA8_4X, "built with the 4x switch");
    test_draw();
    test_draw_depth();
    test_clear();
    puts("BGRA8 4x draw, draw with 4x D24S8 and clear packets: only the render target format differs PASS");
    return 0;
}
