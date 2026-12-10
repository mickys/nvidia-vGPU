/* SPDX-License-Identifier: MIT */
/* BGRA8 4x colour targets (card #140), built with OSVGPU_INTERNAL_RGBA8_4X=1.
 * The draw validator and encoder and the 4x clear encoder take BGRA8 as they
 * take RGBA8: the same sample storage, with only the render target's hardware
 * format different. Packets are compared on the CPU; nothing runs on a GPU. */
#include "osvgpu/draw.h"
#include "osvgpu/mip_layout.h"
#include "osvgpu/texture.h"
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

    d.flags |= OSVGPU_DRAW_ALPHA_COVERAGE;
    size_t coverage_words;
    assert(!osvgpu_encode_c997_draw(&d, a, 4, rgba, OSVGPU_C997_DRAW_MAX_DWORDS, &coverage_words));
    assert(coverage_words == bgra_words + 8);
    d.flags &= ~OSVGPU_DRAW_ALPHA_COVERAGE;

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

/* Card #227: stencil on a 4x D24S8. The packet turns the stencil test on and
 * keeps stencil storage uncompressed; other depth storage is refused. */
static unsigned methods_of(const uint32_t *push, size_t words, unsigned method, uint32_t *value)
{
    unsigned found = 0;
    for (size_t cursor = 0; cursor < words;) {
        const uint32_t header = push[cursor++];
        const unsigned opcode = header >> 29, address = (header & 0x1fff) * 4;
        const unsigned count = (header >> 16) & 0x1fff;
        if (opcode == 4) {
            if (address == method) { *value = count; ++found; }
            continue;
        }
        assert(count <= words - cursor);
        for (unsigned i = 0; i < count; ++i)
            if (address + 4 * (opcode == 1 ? i : opcode == 5 && i != 0) == method) {
                *value = push[cursor + i];
                ++found;
            }
        cursor += count;
    }
    return found;
}

static void test_stencil(void)
{
    struct osvgpu_draw_allocation a[] = {
        {0x100000, 8192, OSVGPU_UMD_RESOURCE_RGBA8_4X, 32, 16, 256,
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
        {0x130000, 4096, 1, 96, 1, 96, 0},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256,
            OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS], value = ~0u;
    size_t depth_words, words;
    struct osvgpu_wddm_draw d = fixture(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM);
    d.depth_control = 5u | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE;
    assert(!osvgpu_encode_c997_draw(&d, a, 5, push, OSVGPU_C997_DRAW_MAX_DWORDS, &depth_words));
    assert(!methods_of(push, depth_words, 0x111c, &value)); /* depth only: unchanged */

    d.depth_control = 5u | OSVGPU_DRAW_STENCIL_ENABLE;
    d.stencil = (struct osvgpu_stencil_state){
        {1, 1, 3, 8}, {1, 1, 3, 8}, 1, 0xff, 0xff, 0};
    assert(!osvgpu_draw_validate(&d, a, 5, NULL));
    assert(osvgpu_draw_writes_depth(&d));
    assert(!osvgpu_encode_c997_draw(&d, a, 5, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
    assert(words == depth_words + OSVGPU_C997_STENCIL_STATE_DWORDS - 1 + 2);
    assert(methods_of(push, words, 0x111c, &value) == 1 && value == 0);
    assert(methods_of(push, words, 0x1380, &value) && value == 1);
    assert(methods_of(push, words, 0x138c, &value) && value == 3);
    assert(methods_of(push, words, 0x1394, &value) && value == 1);

    /* Only the 4x D24S8 backing: not a D32 one, not single-sample depth. */
    a[4].format = OSVGPU_DXGI_FORMAT_D32_FLOAT;
    assert(osvgpu_draw_validate(&d, a, 5, NULL) == OSVGPU_DRAW_INVALID);
    a[4].format = OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    a[4].flags = OSVGPU_UMD_RESOURCE_DEPTH;
    assert(osvgpu_draw_validate(&d, a, 5, NULL) == OSVGPU_DRAW_INVALID);
}

/* The same indexed stencil draw is refused by the legacy buffer and
 * fits the 4x buffer. Keep canaries past each supplied capacity. */
static void test_stencil_size(void)
{
    const struct osvgpu_draw_allocation a[] = {
        {0x100000, 8192, OSVGPU_UMD_RESOURCE_RGBA8_4X, 32, 16, 256,
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
        {0x130000, 4096, 1, 96, 1, 96, 0},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256,
            OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x150000, 4096, 1, 256, 1, 256, 0}, /* constant buffer */
        {0x160000, 4096, 1, 64, 1, 64, 0},   /* index buffer */
    };
    enum { GUARD = 64 };
    for (size_t capacity = OSVGPU_C997_DRAW_MAX_DWORDS;
         capacity <= OSVGPU_C997_4X_DRAW_MAX_DWORDS;
         capacity += OSVGPU_C997_4X_DRAW_MAX_DWORDS - OSVGPU_C997_DRAW_MAX_DWORDS)
    for (unsigned buffers = 22; buffers <= 28; ++buffers) {
        static struct osvgpu_wddm_indexed_draw packet;
        static struct osvgpu_texture_pools pools;
        static uint32_t push[OSVGPU_C997_4X_DRAW_MAX_DWORDS + GUARD];
        memset(&packet, 0, sizeof(packet));
        struct osvgpu_wddm_draw *d = &packet.draw;
        *d = fixture(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM);
        d->operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
        d->size = sizeof(packet);
        for (unsigned i = 0; i < buffers; ++i) {
            const unsigned stage = i / 14, slot = i % 14;
            d->cb_mask[stage] |= 1u << slot;
            d->cbufs[stage][slot] = (struct osvgpu_draw_cbuf){5, 0, 256};
        }
        d->blend = (struct osvgpu_draw_blend){1, 15, 2, 1, 1, 2, 1, 1, {0, 0, 0, 0}};
        d->depth_bias = d->slope_scaled_depth_bias = d->depth_bias_clamp = 0x3f800000;
        d->flags = OSVGPU_DRAW_SCISSOR | (0x5u << OSVGPU_DRAW_SAMPLE_MASK_SHIFT);
        d->scissor[2] = 31;
        d->scissor[3] = 15;
        d->depth_control = 5u | OSVGPU_DRAW_STENCIL_ENABLE;
        d->stencil = (struct osvgpu_stencil_state){
            {1, 1, 3, 8}, {1, 1, 3, 8}, 1, 0xff, 0xff, 0};
        packet.index_allocation = 6;
        packet.index_format = 57; /* R16_UINT */
        for (unsigned i = 0; i < OSVGPU_C997_4X_DRAW_MAX_DWORDS + GUARD; ++i)
            push[i] = 0xa5a5a5a5u;
        size_t words = 1;
        const int status = osvgpu_indexed_draw_prepare(&packet, sizeof(packet), a, 7,
            0xa00000, &pools, push, capacity, &words, NULL);
        for (size_t i = capacity; i < sizeof(push) / sizeof(push[0]); ++i)
            assert(push[i] == 0xa5a5a5a5u);
        if (capacity == OSVGPU_C997_4X_DRAW_MAX_DWORDS || buffers == 22)
            assert(!status && words == 766u + 4u * (buffers - 22u));
        else
            assert(status == OSVGPU_DRAW_UNSUPPORTED && !words);
    }
}

/* Card #307: osvgpu_c997_draw_words, which the user-mode driver drops
 * oversize draws with, against the encoder: the plain, textured and indexed
 * packets, the last two with no texture and with one bound; no depth, depth, stencil alone and both; blend; no
 * depth bias, a constant one, a sloped one and a clamp alone; the sample mask;
 * scissor with culling and a strip; 0 to 28 declared constant buffers. */
static void test_size_predicate(void)
{
    const struct osvgpu_draw_allocation a[] = {
        {0x100000, 8192, OSVGPU_UMD_RESOURCE_RGBA8_4X, 32, 16, 256,
            OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
        {0x130000, 4096, 1, 96, 1, 96, 0},
        {0x140000, 8192, OSVGPU_UMD_RESOURCE_D24S8_4X, 32, 16, 256,
            OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x150000, 4096, 1, 256, 1, 256, 0}, /* constant buffer */
        {0x160000, 4096, 1, 64, 1, 64, 0},   /* index buffer */
        {0x170000, 4096, 0, 16, 16, 64, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM}, /* texture */
    };
    const struct osvgpu_draw_textures one_texture = {
        .srv_mask = {{0}, {1}}, .sampler_mask = {0, 1}, .allocations = {{0}, {7}},
        .samplers = {{{0}}, {{.address_u = 3, .address_v = 3, .address_w = 3, .max_lod = 4095}}},
    };
    enum { PLAIN, TEXTURED, INDEXED, GUARD = 64 };
    static struct osvgpu_wddm_textured_draw textured;
    static struct osvgpu_wddm_indexed_draw indexed;
    static struct osvgpu_texture_pools pools;
    static uint32_t push[OSVGPU_C997_4X_DRAW_MAX_DWORDS + GUARD];
    unsigned fitted = 0, previously_oversized = 0;
    for (unsigned form = PLAIN; form <= INDEXED; ++form)
    for (unsigned bound = 0; bound < (form == PLAIN ? 1u : 2u); ++bound)
    for (unsigned zs = 0; zs < 4; ++zs)
    for (unsigned blend = 0; blend < 2; ++blend)
    for (unsigned bias = 0; bias < 4; ++bias)
    for (unsigned mask = 0; mask < 2; ++mask)
    for (unsigned other = 0; other < 2; ++other)
    for (unsigned buffers = 0; buffers <= 28; ++buffers) {
        struct osvgpu_wddm_draw d = fixture(OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM);
        if (zs & 1u) /* depth: entry 4, compare LESS, writes on */
            d.depth_control = 5u | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
                OSVGPU_DRAW_DEPTH_WRITE;
        if (zs & 2u) {
            d.depth_control = (zs & 1u ? d.depth_control : 5u) | OSVGPU_DRAW_STENCIL_ENABLE;
            d.stencil = (struct osvgpu_stencil_state){
                {1, 1, 3, 8}, {1, 1, 3, 8}, 1, 0xff, 0xff, 0};
        }
        if (blend) d.blend = (struct osvgpu_draw_blend){1, 15, 2, 1, 1, 2, 1, 1, {0, 0, 0, 0}};
        if (bias == 1) d.depth_bias = 0x3f800000;
        if (bias == 2) d.slope_scaled_depth_bias = 0x3f800000;
        if (bias == 3) d.depth_bias_clamp = 0x3f800000;
        if (mask) d.flags |= 0x5u << OSVGPU_DRAW_SAMPLE_MASK_SHIFT;
        if (other) {
            d.flags |= OSVGPU_DRAW_SCISSOR | OSVGPU_DRAW_CULL_BACK;
            d.scissor[2] = 31;
            d.scissor[3] = 15;
            d.topology = 5;
        }
        for (unsigned i = 0; i < buffers; ++i) {
            d.cb_mask[i / 14] |= 1u << i % 14;
            d.cbufs[i / 14][i % 14] = (struct osvgpu_draw_cbuf){5, 0, 256};
        }
        const unsigned predicted =
            osvgpu_c997_draw_words(&d, NULL, form == TEXTURED, form == INDEXED, 1);
        for (unsigned i = 0; i < OSVGPU_C997_4X_DRAW_MAX_DWORDS + GUARD; ++i)
            push[i] = 0xa5a5a5a5u;
        size_t words = 1;
        int status;
        if (form == PLAIN) {
            status = osvgpu_encode_c997_draw(&d, a, 8, push, OSVGPU_C997_4X_DRAW_MAX_DWORDS,
                &words);
        } else if (form == TEXTURED) {
            memset(&textured, 0, sizeof(textured));
            textured.draw = d;
            if (bound) textured.textures = one_texture;
            textured.draw.size = sizeof(textured);
            textured.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
            status = osvgpu_textured_draw_prepare(&textured, sizeof(textured), a, 8,
                0xa00000, &pools, push, OSVGPU_C997_4X_DRAW_MAX_DWORDS, &words, NULL);
        } else {
            memset(&indexed, 0, sizeof(indexed));
            indexed.draw = d;
            if (bound) indexed.textures = one_texture;
            indexed.draw.size = sizeof(indexed);
            indexed.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
            indexed.index_allocation = 6;
            indexed.index_format = 57; /* R16_UINT */
            status = osvgpu_indexed_draw_prepare(&indexed, sizeof(indexed), a, 8,
                0xa00000, &pools, push, OSVGPU_C997_4X_DRAW_MAX_DWORDS, &words, NULL);
        }
        for (unsigned i = 0; i < GUARD; ++i)
            assert(push[OSVGPU_C997_4X_DRAW_MAX_DWORDS + i] == 0xa5a5a5a5u);
        assert(predicted <= OSVGPU_C997_4X_DRAW_MAX_DWORDS);
        assert(!status && words == predicted);
        if (words > OSVGPU_C997_DRAW_MAX_DWORDS)
            ++previously_oversized;
        ++fitted;
    }
    assert(previously_oversized);
    printf("4x draw size predicate: %u packets match the encoder's count, %u exceed the old limit PASS\n",
        fitted, previously_oversized);
}

static void test_extended_msaa(void)
{
    if (!OSVGPU_INTERNAL_D3D_MSAA_EXTENDED) return;
    const uint32_t formats[] = {OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, OSVGPU_DXGI_FORMAT_RGBA16_FLOAT};
    const uint32_t depths[] = {OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT, OSVGPU_DXGI_FORMAT_D32_FLOAT};
    for (unsigned i = 0; i < 2; ++i)
        for (uint32_t count = 4; count <= 8; count *= 2) {
            struct osvgpu_mip_layout color;
            struct osvgpu_mip_level depth;
            assert(!osvgpu_color_msaa_layout_make(formats[i], 32, 16, count, &color));
            assert(!osvgpu_depth_msaa_layout_make(depths[i], 32, 16, count, &depth));
            const struct osvgpu_draw_allocation a[] = {
                {0x100000, (color.bytes + 4095u) & ~4095u,
                    count == 8 ? OSVGPU_UMD_RESOURCE_COLOR_8X : OSVGPU_UMD_RESOURCE_RGBA8_4X,
                    32, 16, color.levels[0].row_bytes, formats[i]},
                {0x110000, 4096, 1, 240, 1, 240, 0},
                {0x120000, 4096, 1, 384, 1, 384, 0},
                {0x130000, 4096, 1, 96, 1, 96, 0},
                {0x140000, (depth.bytes + 4095u) & ~4095u,
                    count == 8 ? OSVGPU_UMD_RESOURCE_DEPTH_8X : OSVGPU_UMD_RESOURCE_DEPTH_4X,
                    32, 16, depth.row_bytes, depths[i]},
            };
            struct osvgpu_wddm_draw d = fixture(formats[i]);
            d.pitch = a[0].pitch;
            d.flags |= count == 8 ? 0x85u << OSVGPU_DRAW_SAMPLE_MASK_8X_SHIFT :
                0x5u << OSVGPU_DRAW_SAMPLE_MASK_SHIFT;
            d.depth_control = 5u | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE;
            uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS], value;
            size_t words;
            assert(!osvgpu_encode_c997_draw(&d, a, 5, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
            assert(methods_of(push, words, 0x15d0, &value) && value == (count == 8 ? 4u : 2u));
            assert(methods_of(push, words, 0xfe8, &value) && value == (i ? 0xau : 0x16u));
            if (count == 8) {
                unsigned positions = 0, masks = 0;
                for (size_t w = 0; w + 4 < words; ++w) {
                    if (push[w] == 0x20040478u && push[w + 1] == 0x359db759u &&
                        push[w + 2] == 0x1ffb71d3u) ++positions;
                    if (push[w] == 0x200403efu && push[w + 1] == 0x85u) ++masks;
                }
                assert(positions == 1 && masks == 1);
            }
            const uint32_t rgba[4] = {0, 0, 0, 0x3f800000u};
            assert(!osvgpu_encode_c997_msaa_color_clear(a[0].gpu_va, a[0].pitch, 32, 16,
                (uint32_t)a[0].bytes, formats[i], count, rgba, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
            assert(methods_of(push, words, 0x15d0, &value) && value == (count == 8 ? 4u : 2u));
            assert(!osvgpu_encode_c997_typed_depth_clear_msaa(a[4].gpu_va, 32, 16, a[4].pitch,
                (uint32_t)a[4].bytes, depths[i], count, 0x3f800000u, 0, OSVGPU_CLEAR_DEPTH_ASPECT,
                push, OSVGPU_C997_DRAW_MAX_DWORDS, &words));
            assert(methods_of(push, words, 0x15d0, &value) && value == (count == 8 ? 4u : 2u));
        }
    puts("4x and 8x RGBA8/RGBA16F and D24S8/D32F draw and clear methods PASS");
}

int main(void)
{
    _Static_assert(OSVGPU_INTERNAL_RGBA8_4X, "built with the 4x switch");
    test_draw();
    test_draw_depth();
    test_clear();
    test_stencil();
    test_stencil_size();
    test_size_predicate();
    test_extended_msaa();
    puts("4x D24S8 stencil draw: accepted, packet, refusals and size limit checked PASS");
    puts("BGRA8 4x draw, draw with 4x D24S8 and clear packets: only the render target format differs PASS");
    return 0;
}
