/* MIT. Host test of the miniport's validation and encoding of
 * OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW: the texture and sampler headers it
 * builds from allocation metadata, their pool slots, the pool binding in the
 * pushbuffer and the packets it refuses. Built with the sampled switch on and
 * off; when off the miniport must treat the packet as unknown. The header words
 * expected here are written out from the C997 layouts, not computed with the
 * driver's helpers. */
#include <stdio.h>
#include <string.h>

#include "osvgpu/spirv_graphics.h"
#include "osvgpu/texture.h"

static int checks, failures;
#define CHECK(test) do { ++checks; if (!(test)) { ++failures; \
    printf("FAIL line %d: %s\n", __LINE__, #test); } } while (0)

enum { WORDS = OSVGPU_C997_BACKED_DRAW_MAX_DWORDS, REFS = OSVGPU_SPIRV_SAMPLED_MAX_REFS + 1,
    TEXTURE = 4 };
#define POOL_VA UINT64_C(0x200000000)

struct request {
    struct osvgpu_wddm_spirv_sampled_draw packet;
    struct osvgpu_draw_allocation alloc[REFS];
    size_t bytes, count, capacity;
    uint64_t write_mask, pool_va;
};
struct encoded {
    uint32_t push[WORDS];
    size_t words;
    int status;
    struct osvgpu_texture_pools pools;
};

static struct osvgpu_wddm_spirv_draw *draw_of(struct request *r)
{
    return &r->packet.draw.draw.draw.work.pass.draw;
}

static struct osvgpu_wddm_spirv_uniform_draw *uniform_of(struct request *r)
{
    return &r->packet.draw.draw.draw;
}

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* A buffer of `size` bytes; allocations are whole pages. */
static struct osvgpu_draw_allocation buffer_at(uint64_t va, uint32_t size)
{
    return (struct osvgpu_draw_allocation){.gpu_va = va,
        .bytes = (size + UINT64_C(4095)) / 4096 * 4096,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = size, .height = 1, .pitch = size};
}

/* A 64x64 target, two shader images, a vertex buffer and one 4x5 RGBA8 texture
 * with 32-byte rows, sampled nearest with edge clamping. */
static struct request base_request(void)
{
    struct request r;
    memset(&r, 0, sizeof(r));
    for (unsigned i = 0; i < REFS; ++i)
        r.alloc[i] = buffer_at(UINT64_C(0x100000000) + i * 0x100000u, 4096);
    r.alloc[0] = (struct osvgpu_draw_allocation){.gpu_va = UINT64_C(0x100000000),
        .bytes = 16384, .width = 64, .height = 64, .pitch = 256,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM};
    r.alloc[1].width = r.alloc[1].pitch = 256;
    r.alloc[2].width = r.alloc[2].pitch = 256;
    struct osvgpu_wddm_spirv_draw *draw = draw_of(&r);
    draw->magic = OSVGPU_WDDM_COMMAND_MAGIC;
    draw->version = OSVGPU_WDDM_COMMAND_VERSION;
    draw->operation = OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW;
    draw->vertex_bytes = draw->fragment_bytes = 128;
    draw->vertex_gprs = draw->fragment_gprs = 8;
    draw->vertex_inputs = draw->vertex_outputs = draw->fragment_inputs = 1;
    draw->state.scale[0] = draw->state.scale[1] = float_bits(32);
    draw->state.scale[2] = float_bits(1);
    draw->state.offset[0] = draw->state.offset[1] = float_bits(32);
    draw->state.scissor[2] = draw->state.scissor[3] = 64;
    draw->state.vertex_count = 3;
    draw->state.stride = 16;
    uniform_of(&r)->work.pass.instances = 1;
    uniform_of(&r)->draw_refs = 4;
    r.packet.sampled.texture_count = 1;
    r.packet.sampled.sampler_count = 1;
    r.packet.sampled.textures[0] = (struct osvgpu_spirv_texture_binding){
        .allocation = TEXTURE, .slot = 0, .source = OSVGPU_SPIRV_TEXTURE_LINEAR,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .width = 4, .height = 5, .pitch = 32};
    r.packet.sampled.samplers[0] = (struct osvgpu_spirv_sampler_binding){
        .slot = 0, .address_u = OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE,
        .address_v = OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE,
        .address_w = OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE};
    r.bytes = sizeof(r.packet);
    draw->size = sizeof(r.packet);
    r.count = 5;
    r.write_mask = 1;
    r.pool_va = POOL_VA;
    r.capacity = WORDS;
    return r;
}

static struct encoded encode(struct request *r)
{
    static struct encoded e;
    memset(&e, 0, sizeof(e));
    memset(&e.pools, 0x5a, sizeof(e.pools));
    e.status = osvgpu_encode_c997_spirv_sampled_submission(&r->packet, r->bytes, r->alloc,
        r->count, r->write_mask, r->pool_va, &e.pools, e.push, r->capacity, &e.words);
    return e;
}

#if OSVGPU_SPIRV_SAMPLED_ENABLED
static void rejected_at(struct request r, int line)
{
    const struct encoded e = encode(&r);
    ++checks;
    if (e.status == OSVGPU_OK || e.words) {
        ++failures;
        printf("FAIL line %d: packet accepted (status %d, %zu words)\n", line, e.status, e.words);
    }
}
#define REJECTED(r) rejected_at((r), __LINE__)

static void accepted_at(struct request r, int line)
{
    const struct encoded e = encode(&r);
    ++checks;
    if (e.status != OSVGPU_OK || !e.words) {
        ++failures;
        printf("FAIL line %d: packet refused (status %d)\n", line, e.status);
    }
}
#define ACCEPTED(r) accepted_at((r), __LINE__)

/* The values written to a method, in order. */
static unsigned method(const uint32_t *push, size_t words, uint32_t wanted,
    uint32_t values[8])
{
    unsigned seen = 0;
    for (size_t i = 0; i < words;) {
        const uint32_t header = push[i++], kind = header >> 29;
        const uint32_t address = (header & 0x1fffu) << 2, count = (header >> 16) & 0x1fffu;
        if (kind == 4) {
            if (address == wanted && seen < 8) values[seen++] = count;
            continue;
        }
        for (uint32_t n = 0; n < count && i < words; ++n, ++i)
            if (address + (kind == 1 ? n * 4 : 0) == wanted && seen < 8)
                values[seen++] = push[i];
    }
    return seen;
}

static int all_zero(const void *data, size_t bytes)
{
    const unsigned char *p = data;
    for (size_t i = 0; i < bytes; ++i)
        if (p[i]) return 0;
    return 1;
}

/* Every pool entry but the named texture and sampler slots is zero. */
static int only_slots(const struct osvgpu_texture_pools *pools, uint32_t texture_mask,
    uint32_t sampler_mask)
{
    for (unsigned i = 0; i < 256; ++i)
        if (!(i >= 128 && i < 160 && (texture_mask >> (i - 128) & 1)) &&
            !all_zero(pools->textures[i], sizeof(pools->textures[i])))
            return 0;
    for (unsigned i = 0; i < 32; ++i)
        if (!(i >= 16 && (sampler_mask >> (i - 16) & 1)) &&
            !all_zero(pools->samplers[i], sizeof(pools->samplers[i])))
            return 0;
    return 1;
}

static void test_expanded_texture(void)
{
    struct request r = base_request();
    struct osvgpu_spirv_texture_binding *view = &r.packet.sampled.textures[0];
    struct osvgpu_draw_allocation *texture = &r.alloc[TEXTURE];
    texture->format = OSVGPU_STORAGE_FORMAT_TEXEL_2;
    texture->flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    texture->width = view->width;
    texture->height = view->height;
    texture->pitch = 64;
    view->source = OSVGPU_SPIRV_TEXTURE_ALLOCATION;
    view->pitch = 0;
    view->format = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + 17; /* R8G8_SNORM */
    const struct encoded e = encode(&r);
#if OSVGPU_INTERNAL_VULKAN_EXPANDED_SAMPLED
    CHECK(e.status == OSVGPU_OK && e.words);
    /* G8R8 component sizes 0x18, four SNORM type fields, R/G/0/1. */
    CHECK(e.pools.textures[128][0] == UINT32_C(0x70d12498));
    CHECK((e.pools.textures[128][4] & (1u << 22)) == 0);
    texture->format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    REJECTED(r); /* A known selector cannot cross the storage width. */
    texture->format = OSVGPU_STORAGE_FORMAT_TEXEL_2;
    texture->pitch = 128;
    REJECTED(r); /* Pitch must be derived from the allocation shape. */
    texture->pitch = 64;
    view->format = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + 200;
    REJECTED(r); /* Unknown selector: no sample family defines it. */
#else
    CHECK(e.status != OSVGPU_OK && !e.words);
#endif
    view->format = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + 76; /* R16_SFLOAT */
#if OSVGPU_INTERNAL_VULKAN_FLOAT_SAMPLED
    const struct encoded fp = encode(&r);
    CHECK(fp.status == OSVGPU_OK && fp.words);
    CHECK(fp.pools.textures[128][0] == UINT32_C(0x7017ff9b));
    texture->format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    REJECTED(r);
#else
    REJECTED(r);
#endif
    texture->format = OSVGPU_STORAGE_FORMAT_TEXEL_2;
    view->format = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + 75; /* R16_SINT */
#if OSVGPU_INTERNAL_VULKAN_INTEGER_SAMPLED
    const struct encoded integer = encode(&r);
    CHECK(integer.status == OSVGPU_OK && integer.words);
    CHECK(integer.pools.textures[128][0] == UINT32_C(0x60136d9b));
    texture->format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    REJECTED(r);
#else
    REJECTED(r);
#endif
    texture->format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    for (unsigned format = 122; format <= 123; ++format) {
        view->format = OSVGPU_SPIRV_TYPED_SAMPLE_BASE + format;
#if OSVGPU_INTERNAL_VULKAN_PACKED_FLOAT_SAMPLED
        const struct encoded fp = encode(&r);
        CHECK(fp.status == OSVGPU_OK && fp.words);
        CHECK(fp.pools.textures[128][0] == (format == 122 ?
            UINT32_C(0x78d7ffa1) : UINT32_C(0x78d7ffa0)));
#else
        REJECTED(r);
#endif
    }
}

static void test_texture_headers(void)
{
    struct request r = base_request();
    const struct encoded e = encode(&r);
    CHECK(e.status == OSVGPU_OK && e.words);
    CHECK(only_slots(&e.pools, 1, 1));
    const uint32_t *tic = e.pools.textures[128];
    const uint64_t va = r.alloc[TEXTURE].gpu_va;
    /* A8B8G8R8 component sizes (8), UNORM, sources R G B A. */
    CHECK(tic[0] == UINT32_C(0x58d24908));
    CHECK(tic[1] == (uint32_t)va);
    CHECK(tic[2] == ((uint32_t)(va >> 32) | 2u << 21)); /* pitch-linear */
    CHECK(tic[3] == 32u >> 5);
    CHECK(tic[4] == (3u | 7u << 23 | 7u << 29));
    CHECK(tic[5] == (4u | 1u << 31)); /* height - 1, normalized */
    CHECK(!tic[6] && !tic[7]);
    /* BGRA8 differs only in which components feed R and B. */
    r.packet.sampled.textures[0].format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    const struct encoded b = encode(&r);
    CHECK(b.status == OSVGPU_OK);
    CHECK(b.pools.textures[128][0] == UINT32_C(0x54e24908));
    CHECK(!memcmp(&b.pools.textures[128][1], &tic[1], 7 * 4));
    /* R8: R8 component size, (R, 0, 0, 1), the one-byte rows' own width. */
    r = base_request();
    r.packet.sampled.textures[0].format = OSVGPU_SPIRV_FORMAT_R8_UNORM;
    static const uint32_t r8[][2] = {{4, 32}, {8, 32}, {9, 32}, {32, 32}, {100, 128},
        {4096, 4096}};
    for (unsigned i = 0; i < sizeof(r8) / sizeof(r8[0]); ++i) {
        r.packet.sampled.textures[0].width = r8[i][0];
        r.packet.sampled.textures[0].pitch = r8[i][1];
        r.alloc[TEXTURE] = buffer_at(va, r8[i][1] * 5);
        const struct encoded x = encode(&r);
        CHECK(x.status == OSVGPU_OK);
        const uint32_t *h = x.pools.textures[128];
        CHECK(h[0] == UINT32_C(0x7012491d));
        CHECK(h[1] == (uint32_t)va && h[3] == r8[i][1] >> 5);
        CHECK((h[4] & 0xffffu) == r8[i][0] - 1 && (h[4] >> 23) == (7u | 7u << 6));
        CHECK((h[5] & 0xffffu) == 4);
    }
    /* The allocation's own description. */
    r = base_request();
    r.alloc[TEXTURE] = (struct osvgpu_draw_allocation){.gpu_va = va, .bytes = 4096,
        .width = 4, .height = 5, .pitch = 64,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM};
    r.packet.sampled.textures[0].source = OSVGPU_SPIRV_TEXTURE_ALLOCATION;
    r.packet.sampled.textures[0].pitch = 0;
    const struct encoded own = encode(&r);
    CHECK(own.status == OSVGPU_OK);
    CHECK(own.pools.textures[128][3] == 64u >> 5);
    struct request optimal = r;
    optimal.alloc[TEXTURE].flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    struct encoded tiled = encode(&optimal);
    CHECK(tiled.status == OSVGPU_OK);
    CHECK(tiled.pools.textures[128][2] == ((uint32_t)(va >> 32) | 3u << 21));
    CHECK(!tiled.pools.textures[128][3] && !tiled.pools.textures[128][7]);
    optimal.alloc[TEXTURE].format = optimal.packet.sampled.textures[0].format =
        OSVGPU_ESCAPE_FORMAT_R8_UNORM;
#if OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED
    tiled = encode(&optimal);
    CHECK(tiled.status == OSVGPU_OK);
    CHECK(tiled.pools.textures[128][0] == UINT32_C(0x7012491d));
    CHECK(tiled.pools.textures[128][2] == ((uint32_t)(va >> 32) | 3u << 21));
    CHECK((tiled.pools.textures[128][4] & 0xffffu) == 3);
    optimal.alloc[TEXTURE].pitch = 32;
#endif
    REJECTED(optimal);
    {
        struct request bad = r;
        bad.packet.sampled.textures[0].pitch = 64; REJECTED(bad);
        bad = r; bad.packet.sampled.textures[0].width = 3; REJECTED(bad);
        bad = r; bad.packet.sampled.textures[0].height = 4; REJECTED(bad);
        bad = r; bad.packet.sampled.textures[0].format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
        REJECTED(bad);
        bad = r; bad.alloc[TEXTURE].flags = OSVGPU_UMD_RESOURCE_BUFFER; REJECTED(bad);
    }
}

static void test_sampler_headers(void)
{
    struct request r = base_request();
    struct encoded e = encode(&r);
    const uint32_t *tsc = e.pools.samplers[16];
    CHECK(e.status == OSVGPU_OK);
    /* Address selectors 2 (clamp to edge) and the sRGB conversion enable. */
    CHECK(tsc[0] == (2u | 2u << 3 | 2u << 6 | 1u << 13));
    CHECK(tsc[1] == (1u | 1u << 4 | 1u << 6)); /* point mag, point min, no mips */
    CHECK(!tsc[2] && all_zero(&tsc[3], 5 * 4));
    for (uint32_t mag = 0; mag < 2; ++mag)
        for (uint32_t min = 0; min < 2; ++min) {
            r = base_request();
            r.packet.sampled.samplers[0].mag_linear = mag;
            r.packet.sampled.samplers[0].min_linear = min;
            r.packet.sampled.samplers[0].min_lod = 64;
            r.packet.sampled.samplers[0].max_lod = 4095;
            r.packet.sampled.samplers[0].lod_bias = -512;
            e = encode(&r);
            CHECK(e.status == OSVGPU_OK);
            CHECK(e.pools.samplers[16][1] == ((mag ? 2u : 1u) | (min ? 2u : 1u) << 4 |
                1u << 6 | (((uint32_t)-512) & 0x1fffu) << 12));
            CHECK(e.pools.samplers[16][2] == (64u | 4095u << 12));
        }
    /* Address modes per axis: wrap 0, mirror 1, edge 2, border colour 3. */
    static const uint32_t selector[5] = {0, 0, 1, 2, 3};
    for (uint32_t u = 1; u <= 4; ++u)
        for (uint32_t v = 1; v <= 4; ++v)
            for (uint32_t w = 1; w <= 4; ++w) {
                r = base_request();
                r.packet.sampled.samplers[0].address_u = u;
                r.packet.sampled.samplers[0].address_v = v;
                r.packet.sampled.samplers[0].address_w = w;
                e = encode(&r);
                CHECK(e.status == OSVGPU_OK);
                CHECK((e.pools.samplers[16][0] & 0x1ffu) ==
                    (selector[u] | selector[v] << 3 | selector[w] << 6));
            }
    static const uint32_t colors[3][4] = {{0, 0, 0, 0},
        {0, 0, 0, 0x3f800000u}, {0x3f800000u, 0x3f800000u, 0x3f800000u, 0x3f800000u}};
    for (uint32_t color = 0; color < 3; ++color) {
        r = base_request();
        r.packet.sampled.samplers[0].address_u = OSVGPU_SPIRV_ADDRESS_BORDER;
        r.packet.sampled.samplers[0].border_color = color;
        e = encode(&r);
        CHECK(e.status == OSVGPU_OK);
        CHECK(!memcmp(&e.pools.samplers[16][4], colors[color], 16));
    }
}

/* Two textures and two samplers in chosen slots; one texture used twice. */
static struct request two_textures(void)
{
    struct request r = base_request();
    r.count = 6;
    r.packet.sampled.texture_count = 2;
    r.packet.sampled.textures[1] = r.packet.sampled.textures[0];
    r.packet.sampled.textures[1].allocation = TEXTURE + 1;
    r.packet.sampled.textures[0].slot = 2;
    r.packet.sampled.textures[1].slot = 7;
    r.packet.sampled.sampler_count = 2;
    r.packet.sampled.samplers[1] = r.packet.sampled.samplers[0];
    r.packet.sampled.samplers[0].slot = 1;
    r.packet.sampled.samplers[1].slot = 3;
    r.packet.sampled.samplers[1].mag_linear = 1;
    return r;
}

static void test_pools_and_push(void)
{
    struct request r = two_textures();
    struct encoded e = encode(&r);
    CHECK(e.status == OSVGPU_OK);
    CHECK(only_slots(&e.pools, 1u << 2 | 1u << 7, 1u << 1 | 1u << 3));
    CHECK(e.pools.textures[130][1] == (uint32_t)r.alloc[TEXTURE].gpu_va);
    CHECK(e.pools.textures[135][1] == (uint32_t)r.alloc[TEXTURE + 1].gpu_va);
    CHECK((e.pools.samplers[17][1] & 3u) == 1 && (e.pools.samplers[19][1] & 3u) == 2);
    /* One allocation may back two bindings. */
    r.packet.sampled.textures[1].allocation = TEXTURE;
    r.count = 5;
    ACCEPTED(r);
    /* The pushbuffer binds the pools at the given address and drops cached
     * texels after the wait for earlier work. */
    r = base_request();
    e = encode(&r);
    uint32_t bind[14], values[8];
    CHECK(!osvgpu_texture_pool_bind(POOL_VA, bind, 14));
    size_t at = 0;
    for (size_t i = 0; i + 14 <= e.words; ++i)
        if (!memcmp(e.push + i, bind, sizeof(bind))) { at = i + 1; break; }
    CHECK(at);
    CHECK(method(e.push, e.words, 0x1288, values) == 1);
    /* Nothing of a refused packet reaches the pools. */
    r.packet.sampled.samplers[0].slot = 16;
    e = encode(&r);
    CHECK(e.status != OSVGPU_OK && !e.words);
    {
        const unsigned char *p = (const unsigned char *)&e.pools;
        size_t i = 0;
        while (i < sizeof(e.pools) && p[i] == 0x5a) ++i;
        CHECK(i == sizeof(e.pools));
    }
}

/* Every texture and sampler slot a draw can use, each with its own memory. */
static void test_all_slots(void)
{
    struct request r = base_request();
    r.count = TEXTURE + 16;
    r.packet.sampled.texture_count = r.packet.sampled.sampler_count = 16;
    for (unsigned i = 0; i < 16; ++i) {
        r.packet.sampled.textures[i] = r.packet.sampled.textures[0];
        r.packet.sampled.textures[i].allocation = TEXTURE + i;
        r.packet.sampled.textures[i].slot = i;
        r.packet.sampled.samplers[i] = r.packet.sampled.samplers[0];
        r.packet.sampled.samplers[i].slot = i;
        r.packet.sampled.samplers[i].mag_linear = i & 1;
    }
    const struct encoded e = encode(&r);
    CHECK(e.status == OSVGPU_OK && e.words);
    CHECK(only_slots(&e.pools, 0xffffu, 0xffffu));
    for (unsigned i = 0; i < 16; ++i) {
        CHECK(e.pools.textures[128 + i][1] == (uint32_t)r.alloc[TEXTURE + i].gpu_va);
        CHECK((e.pools.samplers[16 + i][1] & 3u) == (i & 1 ? 2u : 1u));
    }
    /* The last binding is checked like the first. */
    struct request bad = r;
    bad.packet.sampled.textures[15].pitch = 20; REJECTED(bad);
    bad = r; bad.packet.sampled.samplers[15].address_u = 0; REJECTED(bad);
    bad = r; bad.packet.sampled.textures[15].slot = 0; REJECTED(bad);
    bad = r; bad.alloc[TEXTURE + 15].gpu_va = bad.alloc[0].gpu_va; REJECTED(bad);
}

/* The inner draw each state selects, with the same bytes otherwise. */
static void test_inner_draw(void)
{
    struct request r = base_request();
    const struct encoded work = encode(&r);
    CHECK(work.status == OSVGPU_OK);
    /* A uniform buffer travels with the textures. */
    r = base_request();
    r.count = 6;
    r.alloc[4].width = r.alloc[4].pitch = 256;
    uniform_of(&r)->uniform[1] = (struct osvgpu_spirv_uniform_binding){4, 0, 0, 256};
    r.packet.sampled.textures[0].allocation = 5;
    struct encoded e = encode(&r);
    uint32_t values[8];
    CHECK(e.status == OSVGPU_OK);
    CHECK(method(e.push, e.words, 0x2380, values) && values[0] == 256);
    /* Raster state. */
    r = base_request();
    r.packet.sampled.state = OSVGPU_SPIRV_SAMPLED_RASTER;
    r.packet.draw.draw.raster.depth_max = float_bits(1);
    ACCEPTED(r);
    /* Raster and output state: a colour mask reaches the target. */
    r.packet.sampled.state = OSVGPU_SPIRV_SAMPLED_RASTER | OSVGPU_SPIRV_SAMPLED_OUTPUT;
    r.packet.draw.output.blend.write_mask = 5;
    e = encode(&r);
    CHECK(e.status == OSVGPU_OK);
    CHECK(method(e.push, e.words, 0x1a00, values) == 1 && values[0] == (1u | 1u << 8));
}

/* One uniform texel buffer and no sampler. */
static struct request texel_request(uint32_t format, uint32_t elements, uint32_t offset,
    uint32_t bytes)
{
    struct request r = base_request();
    r.alloc[TEXTURE] = buffer_at(r.alloc[TEXTURE].gpu_va, bytes);
    r.packet.sampled.textures[0] = (struct osvgpu_spirv_texture_binding){
        .allocation = TEXTURE, .slot = 0, .source = OSVGPU_SPIRV_TEXTURE_BUFFER,
        .format = format, .width = elements, .height = 0, .pitch = offset};
    r.packet.sampled.sampler_count = 0;
    memset(r.packet.sampled.samplers, 0, sizeof(r.packet.sampled.samplers));
    return r;
}

static void test_texel_buffers(void)
{
    /* Word 0: component sizes, the four data types (SNORM 1, UNORM 2, SINT 3,
     * UINT 4, FLOAT 7), then the sources of x y z w (R 2, G 3, B 4, A 5,
     * ZERO 0, ONE_INT 6, ONE_FLOAT 7). Computed from Mesa's nil_formats.csv,
     * by DXGI number. */
    static const struct { uint32_t format, element, word0; } formats[] = {
        {61, 1, UINT32_C(0x7012491d)}, /* R8_UNORM */
        {63, 1, UINT32_C(0x7011249d)}, /* R8_SNORM */
        {62, 1, UINT32_C(0x6014921d)}, /* R8_UINT */
        {64, 1, UINT32_C(0x60136d9d)}, /* R8_SINT */
        {49, 2, UINT32_C(0x70d24918)}, /* R8G8_UNORM */
        {51, 2, UINT32_C(0x70d12498)}, /* R8G8_SNORM */
        {50, 2, UINT32_C(0x60d49218)}, /* R8G8_UINT */
        {52, 2, UINT32_C(0x60d36d98)}, /* R8G8_SINT */
        {28, 4, UINT32_C(0x58d24908)}, /* R8G8B8A8_UNORM */
        {31, 4, UINT32_C(0x58d12488)}, /* R8G8B8A8_SNORM */
        {30, 4, UINT32_C(0x58d49208)}, /* R8G8B8A8_UINT */
        {32, 4, UINT32_C(0x58d36d88)}, /* R8G8B8A8_SINT */
        {87, 4, UINT32_C(0x54e24908)}, /* B8G8R8A8_UNORM */
        {24, 4, UINT32_C(0x58d24909)}, /* R10G10B10A2_UNORM */
        {25, 4, UINT32_C(0x58d49209)}, /* R10G10B10A2_UINT */
        {26, 4, UINT32_C(0x78d7ffa1)}, /* R11G11B10_FLOAT */
        {57, 2, UINT32_C(0x6014921b)}, /* R16_UINT */
        {59, 2, UINT32_C(0x60136d9b)}, /* R16_SINT */
        {54, 2, UINT32_C(0x7017ff9b)}, /* R16_FLOAT */
        {36, 4, UINT32_C(0x60d4920c)}, /* R16G16_UINT */
        {38, 4, UINT32_C(0x60d36d8c)}, /* R16G16_SINT */
        {34, 4, UINT32_C(0x70d7ff8c)}, /* R16G16_FLOAT */
        {12, 8, UINT32_C(0x58d49203)}, /* R16G16B16A16_UINT */
        {14, 8, UINT32_C(0x58d36d83)}, /* R16G16B16A16_SINT */
        {10, 8, UINT32_C(0x58d7ff83)}, /* R16G16B16A16_FLOAT */
        {42, 4, UINT32_C(0x6014920f)}, /* R32_UINT */
        {43, 4, UINT32_C(0x60136d8f)}, /* R32_SINT */
        {41, 4, UINT32_C(0x7017ff8f)}, /* R32_FLOAT */
        {17, 8, UINT32_C(0x60d49204)}, /* R32G32_UINT */
        {18, 8, UINT32_C(0x60d36d84)}, /* R32G32_SINT */
        {16, 8, UINT32_C(0x70d7ff84)}, /* R32G32_FLOAT */
        {3, 16, UINT32_C(0x58d49201)}, /* R32G32B32A32_UINT */
        {4, 16, UINT32_C(0x58d36d81)}, /* R32G32B32A32_SINT */
        {2, 16, UINT32_C(0x58d7ff81)}}; /* R32G32B32A32_FLOAT */
    for (unsigned i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        const uint32_t element = formats[i].element;
        static const uint32_t counts[] = {1, 240, 65535, 65536};
        for (unsigned n = 0; n < 4; ++n) {
            const uint32_t count = counts[n], bytes = 48 + count * element;
            struct request r = texel_request(formats[i].format, count, 48, bytes);
            const struct encoded e = encode(&r);
            CHECK(e.status == OSVGPU_OK && e.words);
            CHECK(only_slots(&e.pools, 1, 0));
            const uint32_t *tic = e.pools.textures[128];
            const uint64_t va = r.alloc[TEXTURE].gpu_va + 48;
            CHECK(tic[0] == formats[i].word0);
            CHECK(tic[1] == (uint32_t)va);
            CHECK(tic[2] == (uint32_t)(va >> 32)); /* one-dimensional buffer */
            CHECK(tic[3] == (count - 1) >> 16);
            CHECK(tic[4] == (((count - 1) & 0xffffu) | 6u << 23));
            CHECK(!tic[5] && !tic[6] && !tic[7]);
            /* The view ends where the buffer ends, and not one byte later. */
            struct request tight = texel_request(formats[i].format, count, 48, bytes - 1);
            REJECTED(tight);
        }
    }
    const uint32_t rgba = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    struct request r = texel_request(rgba, 240, 0, 960);
    ACCEPTED(r);
    /* The element limit, with memory that would hold more. */
    r = texel_request(rgba, 65537, 0, 65537 * 4); REJECTED(r);
    r = texel_request(rgba, 0, 0, 960); REJECTED(r);
    r = texel_request(rgba, UINT32_MAX, 0, 960); REJECTED(r);
    r = texel_request(rgba, 0x40000001u, 0, 960); REJECTED(r);
    /* Offsets are 16-byte aligned and inside the buffer. */
    static const uint32_t unaligned[] = {1, 4, 8, 15, 17};
    for (unsigned i = 0; i < 5; ++i) {
        r = texel_request(rgba, 4, unaligned[i], 960); REJECTED(r);
    }
    r = texel_request(rgba, 4, 944, 960); ACCEPTED(r);
    r = texel_request(rgba, 4, 960, 960); REJECTED(r);
    r = texel_request(rgba, 4, 976, 960); REJECTED(r);
    r = texel_request(rgba, 4, 0xfffffff0u, 960); REJECTED(r);
    /* Fields a buffer view leaves zero, and formats it cannot have. */
    r = texel_request(rgba, 240, 0, 960); r.packet.sampled.textures[0].height = 1;
    REJECTED(r);
    r = texel_request(rgba, 240, 0, 960); r.packet.sampled.textures[0].reserved = 1;
    REJECTED(r);
    /* Only the listed formats: not typeless, sRGB, depth, 16-bit normalized,
     * three-component or BGRX ones. */
    static const uint32_t unlisted[] = {0, 1, 5, 6, 9, 11, 13, 20, 23, 27, 29, 33, 35, 37,
        39, 40, 44, 45, 48, 53, 55, 56, 58, 60, 65, 71, 88, 91, 255, 256 + 28};
    for (unsigned i = 0; i < sizeof(unlisted) / sizeof(unlisted[0]); ++i) {
        r = texel_request(unlisted[i], 4, 0, 960); REJECTED(r);
    }
    r = texel_request(rgba, 240, 0, 960); r.alloc[TEXTURE].flags = 0; REJECTED(r);
    r = texel_request(rgba, 240, 0, 960); r.alloc[TEXTURE].bytes = 512; REJECTED(r);
    r = texel_request(rgba, 240, 0, 960); r.alloc[TEXTURE].gpu_va += 8; REJECTED(r);
    r = texel_request(rgba, 240, 0, 960); r.alloc[TEXTURE].gpu_va = 0; REJECTED(r);
    for (unsigned other = 0; other < TEXTURE; ++other) {
        r = texel_request(rgba, 240, 0, 960); r.alloc[TEXTURE].gpu_va = r.alloc[other].gpu_va;
        REJECTED(r);
    }
    /* Only a draw whose textures are all buffers may go without a sampler. */
    r = base_request();
    r.count = 6;
    r.packet.sampled.texture_count = 2;
    r.packet.sampled.textures[1] = (struct osvgpu_spirv_texture_binding){
        .allocation = TEXTURE + 1, .slot = 1, .source = OSVGPU_SPIRV_TEXTURE_BUFFER,
        .format = rgba, .width = 4, .pitch = 0};
    ACCEPTED(r);
    {
        const struct encoded e = encode(&r);
        CHECK(only_slots(&e.pools, 3, 1));
        CHECK(e.pools.textures[129][4] == (3u | 6u << 23));
    }
    r.packet.sampled.sampler_count = 0;
    memset(r.packet.sampled.samplers, 0, sizeof(r.packet.sampled.samplers));
    REJECTED(r);
    /* The same, with the image first. */
    {
        const struct osvgpu_spirv_texture_binding image = r.packet.sampled.textures[0];
        r.packet.sampled.textures[0] = r.packet.sampled.textures[1];
        r.packet.sampled.textures[1] = image;
        r.packet.sampled.textures[0].allocation = TEXTURE;
        r.packet.sampled.textures[1].allocation = TEXTURE + 1;
        r.alloc[TEXTURE + 1] = buffer_at(r.alloc[TEXTURE + 1].gpu_va, 4096);
        REJECTED(r);
    }
    /* A buffer-only draw still has its unused sampler entries zero. */
    r = texel_request(rgba, 240, 0, 960);
    r.packet.sampled.samplers[0].address_u = OSVGPU_SPIRV_ADDRESS_CLAMP_EDGE;
    REJECTED(r);
}

#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
static void test_sampled_shared_surface(void)
{
    struct request r = base_request();
    struct osvgpu_spirv_texture_binding *texture = &r.packet.sampled.textures[0];
    struct osvgpu_draw_allocation *source = &r.alloc[texture->allocation];
    texture->width = 32;
    texture->height = 16;
    texture->pitch = 256;
    texture->format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    source->flags = 0;
    source->width = texture->width;
    source->height = texture->height;
    source->pitch = texture->pitch;
    source->format = texture->format;
    source->bytes = 4096;
    ACCEPTED(r);
    source->pitch = 128;
    REJECTED(r);
    source->pitch = 256;
    source->format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    REJECTED(r);
    puts("PASS sampled D3D11 shared surface layout and metadata validation");
}
#endif

#if OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED
static void test_sampled_d16(void)
{
    struct request r = base_request();
    struct osvgpu_mip_level level;
    CHECK(!osvgpu_depth_layout_make(OSVGPU_DXGI_FORMAT_D16_UNORM, 64, 64, &level));
    r.alloc[5] = r.alloc[4];
    r.alloc[4] = (struct osvgpu_draw_allocation){.gpu_va = UINT64_C(0x100700000),
        .bytes = (level.bytes + 4095u) & ~4095u, .flags = OSVGPU_UMD_RESOURCE_DEPTH,
        .width = 64, .height = 64, .pitch = level.row_bytes, .format = OSVGPU_DXGI_FORMAT_D16_UNORM};
    r.alloc[0].flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    r.alloc[0].format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    r.count = 6;
    draw_of(&r)->state.vertex_count = 6;
    draw_of(&r)->state.first_vertex = 6;
    r.write_mask = 1u | (1u << 4);
    uniform_of(&r)->draw_refs = 5;
    r.packet.sampled.textures[0].allocation = 5;
    r.packet.sampled.state = OSVGPU_SPIRV_SAMPLED_OUTPUT | OSVGPU_SPIRV_SAMPLED_RASTER |
        OSVGPU_SPIRV_SAMPLED_D16;
    r.packet.sampled.reserved = 5u | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) | OSVGPU_DRAW_DEPTH_WRITE;
    r.packet.draw.draw.raster.depth_max = float_bits(1);
    r.packet.draw.output.blend.write_mask = 15;
    struct encoded e = encode(&r);
    CHECK(e.status == OSVGPU_OK && e.words);
    uint32_t values[8];
    CHECK(method(e.push, e.words, 0x1288, values) == 1); /* texture data invalidate */
    CHECK(method(e.push, e.words, 0x0fe8, values) == 1 && values[0] == 0x13); /* D16 */
    CHECK(method(e.push, e.words, 0x130c, values) == 1 && values[0] == 0x201); /* LESS */
    CHECK(method(e.push, e.words, 0x12e8, values) == 1 && values[0] == 1);
    /* The cube combines the existing texture and depth state with a VS UBO. */
    struct request cube = r;
    cube.count = 7;
    cube.alloc[6] = cube.alloc[5];
    cube.alloc[5] = (struct osvgpu_draw_allocation){.gpu_va = UINT64_C(0x100800000),
        .bytes = 4096, .flags = OSVGPU_UMD_RESOURCE_BUFFER,
        .width = 64, .height = 1, .pitch = 64};
    cube.packet.sampled.textures[0].allocation = 6;
    uniform_of(&cube)->uniform[0] = (struct osvgpu_spirv_uniform_binding){5, 0, 0, 48};
    e = encode(&cube);
    CHECK(e.status == OSVGPU_OK && e.words);
    CHECK(method(e.push, e.words, 0x2380, values) == 1 && values[0] == 256);
    CHECK(method(e.push, e.words, 0x2384, values) == 1 &&
          values[0] == (uint32_t)(cube.alloc[5].gpu_va >> 32));
    CHECK(method(e.push, e.words, 0x2388, values) == 1 &&
          values[0] == (uint32_t)cube.alloc[5].gpu_va);
    CHECK(method(e.push, e.words, 0x1288, values) == 1);
    CHECK(method(e.push, e.words, 0x0fe8, values) == 1 && values[0] == 0x13);
    uniform_of(&cube)->uniform[0].allocation = 4;
    REJECTED(cube);
    puts("PASS cube sampled D16 draw with vertex transform UBO");
    r.write_mask = 1; REJECTED(r);
    r.packet.sampled.reserved &= ~OSVGPU_DRAW_DEPTH_WRITE; ACCEPTED(r);
    r.write_mask |= 1u << 5; REJECTED(r);
    r.write_mask = 1;
    struct request invalid = r;
    invalid.alloc[5].gpu_va = invalid.alloc[4].gpu_va; REJECTED(invalid);
    invalid = r; invalid.alloc[4].height /= 2; REJECTED(invalid);
    invalid = r; invalid.packet.sampled.reserved |= OSVGPU_DRAW_STENCIL_ENABLE; REJECTED(invalid);
    invalid = r; uniform_of(&invalid)->work.pass.instances = 2; REJECTED(invalid);
    invalid = r; invalid.alloc[0].flags = 0; REJECTED(invalid);
}
#endif

static void test_validation(void)
{
    struct request r = base_request();
    ACCEPTED(r);
    /* Wire shape. */
    r.bytes -= 4; draw_of(&r)->size -= 4; REJECTED(r);
    r = base_request(); r.bytes += 4; draw_of(&r)->size += 4; REJECTED(r);
    r = base_request(); draw_of(&r)->size -= 4; REJECTED(r);
    r = base_request(); draw_of(&r)->magic ^= 1; REJECTED(r);
    r = base_request(); draw_of(&r)->version += 1; REJECTED(r);
    r = base_request(); draw_of(&r)->operation = OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW;
    REJECTED(r);
    r = base_request(); r.write_mask = 0; REJECTED(r);
    r = base_request(); r.write_mask = 1u | 1u << TEXTURE; REJECTED(r);
    r = base_request(); r.count = REFS; REJECTED(r);
    r = base_request(); r.capacity = 64; REJECTED(r);
    r = base_request(); r.pool_va = 0; REJECTED(r);
    r = base_request(); r.pool_va = POOL_VA + 4; REJECTED(r);
    /* State bits and the blocks they leave zero. */
    r = base_request(); r.packet.sampled.state = 4; REJECTED(r);
    r = base_request(); r.packet.sampled.state = OSVGPU_SPIRV_SAMPLED_OUTPUT; REJECTED(r);
    r = base_request(); r.packet.sampled.reserved = 1; REJECTED(r);
    r = base_request(); r.packet.draw.draw.raster.depth_max = float_bits(1); REJECTED(r);
    r = base_request(); r.packet.draw.output.blend.write_mask = 15; REJECTED(r);
    /* The draw itself. */
    r = base_request(); draw_of(&r)->state.vertex_count = 0; REJECTED(r);
    r = base_request(); draw_of(&r)->vertex_inputs = 0; REJECTED(r);
    r = base_request(); uniform_of(&r)->draw_refs = 3; REJECTED(r);
    r = base_request(); uniform_of(&r)->draw_refs = 5; REJECTED(r);
    r = base_request(); uniform_of(&r)->draw_refs = 6; REJECTED(r);
    r = base_request(); uniform_of(&r)->uniform[0].slot = 1; REJECTED(r);
    /* Counts and unused entries. */
    r = base_request(); r.packet.sampled.texture_count = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.texture_count = 17; REJECTED(r);
    r = base_request(); r.packet.sampled.texture_count = UINT32_MAX; REJECTED(r);
    r = base_request(); r.packet.sampled.sampler_count = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.sampler_count = 17; REJECTED(r);
    for (unsigned i = 1; i < OSVGPU_SPIRV_SAMPLED_TEXTURES; ++i) {
        r = base_request(); r.packet.sampled.textures[i].reserved = 1; REJECTED(r);
        r = base_request(); r.packet.sampled.samplers[i].border_color = 1; REJECTED(r);
    }
    /* Texture references are the last ones, and each is used. */
    r = base_request(); r.packet.sampled.textures[0].allocation = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].allocation = 3; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].allocation = 5; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].allocation = UINT32_MAX; REJECTED(r);
    r = base_request(); r.count = 6; REJECTED(r);
    r = two_textures(); r.packet.sampled.textures[1].allocation = 6; REJECTED(r);
    r = two_textures(); r.count = 7; r.packet.sampled.textures[1].allocation = 6; REJECTED(r);
    /* Slots. */
    r = base_request(); r.packet.sampled.textures[0].slot = 127; ACCEPTED(r);
    r = base_request(); r.packet.sampled.textures[0].slot = 128; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].slot = UINT32_MAX; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].slot = 15; ACCEPTED(r);
    r = base_request(); r.packet.sampled.samplers[0].slot = 16; REJECTED(r);
    r = two_textures(); r.packet.sampled.textures[1].slot = 2; REJECTED(r);
    r = two_textures(); r.packet.sampled.samplers[1].slot = 1; REJECTED(r);
    /* The texture view stays inside its allocation. */
    r = base_request(); r.packet.sampled.textures[0].width = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].height = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].width = 4097;
    r.packet.sampled.textures[0].pitch = 16416; r.alloc[TEXTURE] = buffer_at(
        r.alloc[TEXTURE].gpu_va, 16416 * 5); REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].height = 4097;
    r.alloc[TEXTURE] = buffer_at(r.alloc[TEXTURE].gpu_va, 32 * 4097); REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].pitch = 20; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].pitch = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].width = 9; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].pitch = 0x80000000u;
    r.packet.sampled.textures[0].height = 2; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].height = 128; ACCEPTED(r);
    r = base_request(); r.packet.sampled.textures[0].height = 129; REJECTED(r);
    r = base_request(); r.alloc[TEXTURE] = buffer_at(r.alloc[TEXTURE].gpu_va, 159);
    REJECTED(r);
    r = base_request(); r.alloc[TEXTURE] = buffer_at(r.alloc[TEXTURE].gpu_va, 160);
    ACCEPTED(r);
    r = base_request(); r.alloc[TEXTURE].bytes = 64; REJECTED(r);
    r = base_request(); r.alloc[TEXTURE].width = 8192; REJECTED(r);
    r = base_request(); r.alloc[TEXTURE].gpu_va += 16; REJECTED(r);
    r = base_request(); r.alloc[TEXTURE].gpu_va = 0; REJECTED(r);
    r = base_request(); r.alloc[TEXTURE].flags = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].reserved = 1; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].source = 0; REJECTED(r);
    /* An unknown source: one past the last defined one. */
    r = base_request(); r.packet.sampled.textures[0].source = OSVGPU_SPIRV_TEXTURE_LINEAR_CUBE + 1; REJECTED(r);
    /* A linear texture's fields do not describe a buffer view. */
    r = base_request(); r.packet.sampled.textures[0].source = OSVGPU_SPIRV_TEXTURE_BUFFER;
    REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].format = 0; REJECTED(r);
    r = base_request(); r.packet.sampled.textures[0].format = 10; REJECTED(r);
    /* A texture shares no memory with the target or another earlier reference. */
    for (unsigned other = 0; other < TEXTURE; ++other) {
        r = base_request(); r.alloc[TEXTURE].gpu_va = r.alloc[other].gpu_va; REJECTED(r);
        r = base_request(); r.alloc[TEXTURE].gpu_va = r.alloc[other].gpu_va + 2048;
        REJECTED(r);
    }
    /* Sampler fields. */
    for (unsigned axis = 0; axis < 3; ++axis) {
        static const uint32_t bad[] = {0, 5, UINT32_MAX};
        for (unsigned i = 0; i < 3; ++i) {
            r = base_request();
            (&r.packet.sampled.samplers[0].address_u)[axis] = bad[i];
            REJECTED(r);
        }
    }
    r = base_request(); r.packet.sampled.samplers[0].min_linear = 2; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].mag_linear = 2; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].border_color = 1; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].address_v = OSVGPU_SPIRV_ADDRESS_BORDER;
    r.packet.sampled.samplers[0].border_color = 3; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].min_lod = 2;
    r.packet.sampled.samplers[0].max_lod = 1; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].max_lod = 4096; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].lod_bias = 4096; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].lod_bias = -4097; REJECTED(r);
    r = base_request(); r.packet.sampled.samplers[0].lod_bias = -4096; ACCEPTED(r);
    /* The older entry point refuses the sampled packet. */
    r = base_request();
    {
        uint32_t push[WORDS];
        size_t words = 1;
        CHECK(osvgpu_encode_c997_spirv_submission(draw_of(&r), r.bytes, r.alloc, r.count,
            r.write_mask, push, WORDS, &words) != OSVGPU_OK && !words);
    }
}
#endif

int main(void)
{
    struct request r = base_request();
#if OSVGPU_SPIRV_SAMPLED_ENABLED
    CHECK(sizeof(struct osvgpu_spirv_texture_binding) == 32);
    CHECK(sizeof(struct osvgpu_spirv_sampler_binding) == 40);
    CHECK(OSVGPU_SPIRV_SAMPLED_TEXTURES == 16 && OSVGPU_SPIRV_SAMPLED_SAMPLERS == 16);
    CHECK(sizeof(r.packet) == sizeof(struct osvgpu_wddm_spirv_output_draw) + 16 + 16 * 72);
    CHECK(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW) == sizeof(r.packet));
#if OSVGPU_SPIRV_OPTIMAL_RGBA8_TARGET_ENABLED
    test_sampled_d16();
#endif
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    test_sampled_shared_surface();
#endif
    test_texture_headers();
    test_expanded_texture();
    test_sampler_headers();
    test_pools_and_push();
    test_all_slots();
    test_inner_draw();
    test_texel_buffers();
    test_validation();
#else
    CHECK(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW) == 0);
    const struct encoded e = encode(&r);
    CHECK(e.status != OSVGPU_OK && !e.words);
    {
        uint32_t push[WORDS];
        size_t words = 1;
        CHECK(osvgpu_encode_c997_spirv_submission(draw_of(&r), r.bytes, r.alloc, r.count,
            r.write_mask, push, WORDS, &words) != OSVGPU_OK && !words);
        /* The longer packet's bytes cannot be passed off as an older operation. */
        draw_of(&r)->operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
        CHECK(osvgpu_encode_c997_spirv_submission(draw_of(&r), r.bytes, r.alloc, 4,
            r.write_mask, push, WORDS, &words) != OSVGPU_OK && !words);
    }
#endif
    printf("sampled encoder switch=%d: checks=%d failures=%d\n",
        OSVGPU_SPIRV_SAMPLED_ENABLED, checks, failures);
    return failures ? 1 : 0;
}
