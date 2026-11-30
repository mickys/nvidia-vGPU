/* SPDX-License-Identifier: MIT */
/* The batched draw command: format and validator (include/osvgpu/draw_batch.h). */
#include "osvgpu/draw_batch.h"
#include "osvgpu/mip_layout.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { RT, VS, PS, VB, RT2, SAMPLED, ZS, ALLOCATIONS };
static struct osvgpu_draw_allocation list[ALLOCATIONS] = {
    {0x100000, 4096, 0, 32, 16, 128, 28},
    {0x200000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 512, 1, 512, 0},
    {0x300000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 512, 1, 512, 0},
    {0x400000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 512, 1, 512, 0},
    {0x500000, 4096, 0, 32, 16, 128, 87},
    {0x600000, 4096, 0, 4, 4, 32, OSVGPU_DXGI_FORMAT_RGB10A2_UNORM},
    {0x700000, 0, OSVGPU_UMD_RESOURCE_DEPTH, 32, 16, 0, OSVGPU_DXGI_FORMAT_D16_UNORM},
};
#define COLOR_WRITES ((UINT64_C(1) << RT) | (UINT64_C(1) << RT2))

static struct osvgpu_wddm_draw plain(void)
{
    struct osvgpu_wddm_draw d = {0};
    d.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    d.version = OSVGPU_WDDM_COMMAND_VERSION;
    d.size = sizeof(d);
    d.operation = OSVGPU_WDDM_COMMAND_DRAW;
    d.target = RT; d.vs = VS; d.ps = PS;
    d.vs_bytes = 112; d.ps_bytes = 256; d.vs_gprs = d.ps_gprs = 24;
    d.blend.write_mask = 15;
    d.width = 32; d.height = 16; d.pitch = 128; d.format = 28;
    d.topology = 4; d.count = 3; d.instances = 1;
    d.buffer_count = 1; d.attribute_count = 2;
    d.viewport_scale[0] = 0x41800000; d.viewport_scale[1] = 0xc1000000;
    d.viewport_scale[2] = d.depth_max = 0x3f800000;
    d.viewport_offset[0] = 0x41800000; d.viewport_offset[1] = 0x41000000;
    d.buffers[0] = (struct osvgpu_draw_buffer){VB, 0, 32, 0};
    d.attributes[0] = (struct osvgpu_draw_attribute){0, 0, 0, 2, 0, 0};
    d.attributes[1] = (struct osvgpu_draw_attribute){1, 0, 16, 2, 0, 0};
    return d;
}

static struct osvgpu_wddm_draw depth_only(void)
{
    struct osvgpu_wddm_draw d = plain();
    d.flags = OSVGPU_DRAW_DEPTH_ONLY;
    d.target = ZS;
    d.ps = OSVGPU_DRAW_UNBOUND; d.ps_bytes = d.ps_gprs = 0;
    memset(&d.blend, 0, sizeof(d.blend));
    d.format = list[ZS].format; d.pitch = list[ZS].pitch;
    d.depth_control = (ZS + 1u) | (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT) |
        OSVGPU_DRAW_DEPTH_WRITE;
    return d;
}

static struct osvgpu_wddm_mrt_draw mrt(void)
{
    struct osvgpu_wddm_mrt_draw m = {0};
    m.draw = plain();
    m.draw.size = sizeof(m);
    m.draw.operation = OSVGPU_WDDM_COMMAND_MRT_DRAW;
    m.target_count = 2;
    m.additional_targets[0] = RT2;
    m.additional_blend[0].write_mask = 15;
    return m;
}

static struct osvgpu_wddm_indexed_mrt_draw indexed_mrt(void)
{
    struct osvgpu_wddm_indexed_mrt_draw p = {0};
    p.mrt = mrt();
    p.mrt.draw.size = sizeof(p);
    p.mrt.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW;
    p.index = (struct osvgpu_draw_index){VB, 4, 57, -3};
    return p;
}

static struct osvgpu_wddm_textured_draw textured(void)
{
    struct osvgpu_wddm_textured_draw p = {0};
    p.draw = plain();
    p.draw.size = sizeof(p);
    p.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    p.textures.srv_mask[1][0] = 1;
    p.textures.allocations[1][0] = SAMPLED;
    p.textures.sampler_mask[1] = 1;
    p.textures.samplers[1][0] = (struct osvgpu_texture_sampler){
        .address_u = 3, .address_v = 3, .address_w = 3, .mip_filter = 1};
    return p;
}

static struct osvgpu_wddm_indexed_draw indexed(void)
{
    struct osvgpu_wddm_indexed_draw p = {0};
    const struct osvgpu_wddm_textured_draw t = textured();
    p.draw = t.draw;
    p.textures = t.textures;
    p.draw.size = sizeof(p);
    p.draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
    p.index_allocation = VB; p.index_offset = 4; p.index_format = 57;
    return p;
}

static struct osvgpu_wddm_textured_mrt_draw textured_mrt(void)
{
    struct osvgpu_wddm_textured_mrt_draw p = {0};
    p.draw = indexed_mrt();
    p.draw.mrt.draw.size = sizeof(p);
    p.draw.mrt.draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW;
    p.textures = textured().textures;
    return p;
}

/* An 8-byte aligned command under construction. */
struct command {
    uint64_t storage[OSVGPU_DRAW_BATCH_MAX_BYTES / 8 + 16];
    size_t bytes;
};
static unsigned char *data(struct command *c) { return (unsigned char *)c->storage; }
static struct osvgpu_wddm_draw_batch *header(struct command *c)
{ return (struct osvgpu_wddm_draw_batch *)c->storage; }

static void begin(struct command *c)
{
    memset(c, 0, sizeof(*c));
    c->bytes = sizeof(struct osvgpu_wddm_draw_batch);
    *header(c) = (struct osvgpu_wddm_draw_batch){
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = (uint32_t)c->bytes, .operation = OSVGPU_WDDM_COMMAND_DRAW_BATCH,
        .batch_version = OSVGPU_DRAW_BATCH_VERSION};
}

static uint32_t add(struct command *c, const void *record, size_t bytes)
{
    const uint32_t at = (uint32_t)c->bytes;
    assert(c->bytes + bytes <= sizeof(c->storage));
    memcpy(data(c) + c->bytes, record, bytes);
    c->bytes += bytes;
    header(c)->size = (uint32_t)c->bytes;
    header(c)->count++;
    return at;
}
#define ADD(c, value) add((c), &(value), sizeof(value))

/* The command in an allocation of exactly its size, so that a sanitizer sees a
 * read past the end. */
static int validate_n(struct command *c, size_t bytes, size_t allocations,
    uint64_t write_mask, struct osvgpu_draw_batch_layout *layout, uint32_t *reason)
{
    void *copy = malloc(bytes ? bytes : 1);
    assert(copy);
    memcpy(copy, c->storage, bytes);
    memset(layout, 0xa5, sizeof(*layout));
    *reason = 999;
    const int status = osvgpu_draw_batch_validate(copy, bytes, list, allocations,
        write_mask, layout, reason);
    free(copy);
    if (status)
        assert(!layout->count);
    return status;
}

static void expect(struct command *c, uint64_t write_mask, int status, uint32_t reason,
    uint32_t record, int line)
{
    struct osvgpu_draw_batch_layout layout;
    uint32_t got_reason;
    const int got = validate_n(c, c->bytes, ALLOCATIONS, write_mask, &layout, &got_reason);
    if (got != status || got_reason != reason || layout.failed_record != record) {
        fprintf(stderr, "line %d: got %d reason %u record %u, expected %d/%u/%u\n", line,
            got, got_reason, layout.failed_record, status, reason, record);
        abort();
    }
}
#define NONE OSVGPU_DRAW_BATCH_NO_RECORD
#define OK(c) expect((c), COLOR_WRITES | (UINT64_C(1) << ZS), 0, 0, NONE, __LINE__)
#define REFUSED(c, reason, record) \
    expect((c), COLOR_WRITES | (UINT64_C(1) << ZS), OSVGPU_DRAW_INVALID, reason, record, __LINE__)

static void two_draws(struct command *c)
{
    const struct osvgpu_wddm_draw a = plain();
    struct osvgpu_wddm_draw b = plain();
    b.first = 3;
    begin(c);
    ADD(c, a);
    ADD(c, b);
}

static void test_every_record_kind(struct command *c)
{
    const struct osvgpu_wddm_draw a = plain(), z = depth_only();
    const struct osvgpu_wddm_mrt_draw m = mrt();
    const struct osvgpu_wddm_indexed_mrt_draw im = indexed_mrt();
    const struct osvgpu_wddm_textured_draw t = textured();
    const struct osvgpu_wddm_indexed_draw i = indexed();
    const struct osvgpu_wddm_textured_mrt_draw tm = textured_mrt();
    struct osvgpu_draw_batch_layout layout;
    uint32_t reason;
    uint32_t at[8], sizes[8] = {sizeof(a), sizeof(m), sizeof(im), sizeof(t), sizeof(i),
        sizeof(tm), sizeof(z), sizeof(a)};
    begin(c);
    at[0] = ADD(c, a); at[1] = ADD(c, m); at[2] = ADD(c, im); at[3] = ADD(c, t);
    at[4] = ADD(c, i); at[5] = ADD(c, tm); at[6] = ADD(c, z); at[7] = ADD(c, a);
    assert(!validate_n(c, c->bytes, ALLOCATIONS, COLOR_WRITES | (UINT64_C(1) << ZS),
        &layout, &reason));
    assert(!reason && layout.count == 8 && layout.failed_record == NONE);
    for (unsigned r = 0; r < 8; ++r) {
        assert(layout.records[r].offset == at[r] && layout.records[r].bytes == sizes[r] &&
            !(at[r] % 8));
        assert(layout.records[r].operation ==
            ((const struct osvgpu_wddm_draw *)(const void *)(data(c) + at[r]))->operation);
    }
    /* Eight of the largest record are inside the command limit. */
    begin(c);
    for (unsigned r = 0; r < 8; ++r)
        ADD(c, tm);
    assert(c->bytes <= OSVGPU_DRAW_BATCH_MAX_BYTES);
    OK(c);
}

static void test_container(struct command *c)
{
    struct osvgpu_draw_batch_layout layout;
    uint32_t reason;
    const struct osvgpu_wddm_draw a = plain();

    begin(c);
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_COUNT, NONE); /* count 0 */
    for (unsigned r = 0; r < 9; ++r)
        ADD(c, a);
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_COUNT, NONE); /* count 9 */
    header(c)->count = UINT32_MAX;
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_COUNT, NONE);

#define HEADER_CASE(statement) do { two_draws(c); statement; \
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_HEADER, NONE); } while (0)
    HEADER_CASE(header(c)->magic ^= 1);
    HEADER_CASE(header(c)->version++);
    HEADER_CASE(header(c)->size -= 8);
    HEADER_CASE(header(c)->size += 8);
    HEADER_CASE(header(c)->operation = OSVGPU_WDDM_COMMAND_DRAW);
    HEADER_CASE(header(c)->batch_version = 0);
    HEADER_CASE(header(c)->batch_version = OSVGPU_DRAW_BATCH_VERSION + 1);
    HEADER_CASE(header(c)->reserved[0] = 1);
    HEADER_CASE(header(c)->reserved[1] = 1);
#undef HEADER_CASE
    two_draws(c);
    c->bytes = OSVGPU_DRAW_BATCH_MAX_BYTES + 8;
    header(c)->size = (uint32_t)c->bytes;
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_HEADER, NONE);
    two_draws(c);
    assert(osvgpu_draw_batch_validate(NULL, c->bytes, list, ALLOCATIONS, COLOR_WRITES,
        &layout, &reason) == OSVGPU_DRAW_INVALID);
    assert(osvgpu_draw_batch_validate(data(c) + 4, c->bytes, list, ALLOCATIONS,
        COLOR_WRITES, &layout, &reason) == OSVGPU_DRAW_INVALID);
    assert(osvgpu_draw_batch_validate(c->storage, c->bytes, list, ALLOCATIONS,
        COLOR_WRITES, NULL, &reason) == OSVGPU_DRAW_INVALID);

    /* A record past the end: the second one is cut short. */
    two_draws(c);
    c->bytes -= 8;
    header(c)->size = (uint32_t)c->bytes;
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_RECORD_BOUNDS, 1);
    /* A count that promises a record that is not there. */
    two_draws(c);
    header(c)->count = 3;
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_RECORD_BOUNDS, 2);
    /* Sizes that do not add up to the command. */
    two_draws(c);
    c->bytes += 8;
    header(c)->size = (uint32_t)c->bytes;
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_SIZE, NONE);
    two_draws(c);
    header(c)->count = 1;
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_SIZE, NONE);

#define RECORD_CASE(field, value) do { two_draws(c); \
    ((struct osvgpu_wddm_draw *)(void *)(data(c) + sizeof(struct osvgpu_wddm_draw_batch) + \
        sizeof(struct osvgpu_wddm_draw)))->field = (value); \
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_RECORD_HEADER, 1); } while (0)
    RECORD_CASE(magic, 0);
    RECORD_CASE(version, 2);
    RECORD_CASE(size, 0);
    RECORD_CASE(size, sizeof(struct osvgpu_wddm_draw) + 8);
    RECORD_CASE(size, UINT32_MAX);
    /* Operations that are not draws of this set: clear, geometry, copy, nested
     * batch, unknown; and a known one with the wrong size. */
    RECORD_CASE(operation, OSVGPU_WDDM_COMMAND_CLEAR_TARGET);
    RECORD_CASE(operation, OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW);
    RECORD_CASE(operation, OSVGPU_WDDM_COMMAND_COPY_COLOR);
    RECORD_CASE(operation, OSVGPU_WDDM_COMMAND_DRAW_BATCH);
    RECORD_CASE(operation, 0x7fffffff);
    RECORD_CASE(operation, OSVGPU_WDDM_COMMAND_TEXTURED_DRAW);
#undef RECORD_CASE
}

/* The record under test is the second of two. */
#define SECOND(c, value) do { const struct osvgpu_wddm_draw first_ = plain(); \
    begin(c); ADD(c, first_); ADD(c, value); } while (0)

static void test_records(struct command *c)
{
    struct osvgpu_draw_batch_layout layout;
    uint32_t reason;
    /* An allocation index outside the shared list, in each kind of reference. */
    struct osvgpu_wddm_draw d = plain();
    d.target = ALLOCATIONS;
    SECOND(c, d);
    REFUSED(c, 2, 1);
    d = plain(); d.vs = ALLOCATIONS;
    SECOND(c, d);
    REFUSED(c, 2, 1);
    d = plain(); d.buffers[0].allocation = ALLOCATIONS;
    SECOND(c, d);
    REFUSED(c, 5, 1);
    struct osvgpu_wddm_textured_draw t = textured();
    t.textures.allocations[1][0] = ALLOCATIONS;
    SECOND(c, t);
    REFUSED(c, 11, 1);
    struct osvgpu_wddm_indexed_draw i = indexed();
    i.index_allocation = ALLOCATIONS;
    SECOND(c, i);
    REFUSED(c, 1, 1);
    struct osvgpu_wddm_indexed_mrt_draw im = indexed_mrt();
    im.index.allocation = ALLOCATIONS;
    SECOND(c, im);
    REFUSED(c, 1, 1);
    struct osvgpu_wddm_mrt_draw m = mrt();
    m.additional_targets[0] = ALLOCATIONS;
    SECOND(c, m);
    REFUSED(c, OSVGPU_DRAW_BATCH_REASON_RECORD, 1);
    /* The list is the caller's: with fewer entries the same record is refused. */
    two_draws(c);
    assert(validate_n(c, c->bytes, VB, UINT64_C(1) << RT, &layout, &reason) ==
        OSVGPU_DRAW_INVALID && layout.failed_record == 0);
    /* The list itself. */
    two_draws(c);
    assert(validate_n(c, c->bytes, 0, 0, &layout, &reason) == OSVGPU_DRAW_INVALID &&
        reason == OSVGPU_DRAW_BATCH_REASON_ALLOCATIONS);
    two_draws(c);
    assert(validate_n(c, c->bytes, OSVGPU_DRAW_MAX_ALLOCATIONS + 1, 1, &layout, &reason) ==
        OSVGPU_DRAW_INVALID && reason == OSVGPU_DRAW_BATCH_REASON_ALLOCATIONS);
    two_draws(c);
    expect(c, COLOR_WRITES | (UINT64_C(1) << ALLOCATIONS), OSVGPU_DRAW_INVALID,
        OSVGPU_DRAW_BATCH_REASON_ALLOCATIONS, NONE, __LINE__);
    assert(osvgpu_draw_batch_validate(c->storage, c->bytes, NULL, ALLOCATIONS,
        COLOR_WRITES, &layout, &reason) == OSVGPU_DRAW_INVALID &&
        reason == OSVGPU_DRAW_BATCH_REASON_ALLOCATIONS);

    /* A record its single-draw validator refuses keeps that reason and status. */
    d = plain(); d.count = 0;
    SECOND(c, d);
    REFUSED(c, 1, 1);
    d = plain(); d.topology = 9;
    SECOND(c, d);
    expect(c, COLOR_WRITES, OSVGPU_DRAW_UNSUPPORTED, 1, 1, __LINE__);

    /* Flags that only the single-draw path knows. */
    const uint32_t flags[] = {OSVGPU_DRAW_BATCHED_BACKING, 1u << OSVGPU_DRAW_RT_LAYER_SHIFT,
        3u << OSVGPU_DRAW_RT_LAYER_SHIFT, OSVGPU_DRAW_VULKAN_INPUT_VIEWPORT};
    for (unsigned f = 0; f < sizeof(flags) / sizeof(flags[0]); ++f) {
        d = plain(); d.flags = flags[f];
        SECOND(c, d);
        expect(c, COLOR_WRITES, OSVGPU_DRAW_UNSUPPORTED,
            OSVGPU_DRAW_BATCH_REASON_RECORD_FLAGS, 1, __LINE__);
    }
}

static void test_write_access(struct command *c)
{
    const uint64_t rt = UINT64_C(1) << RT, rt2 = UINT64_C(1) << RT2,
        zs = UINT64_C(1) << ZS;
    /* Nothing marked: the first record is the first refused. */
    two_draws(c);
    expect(c, 0, OSVGPU_DRAW_INVALID, OSVGPU_DRAW_BATCH_REASON_WRITE, 0, __LINE__);
    expect(c, rt, 0, 0, NONE, __LINE__);
    /* Only the second record writes the second target. */
    struct osvgpu_wddm_draw other = plain();
    other.target = RT2; other.format = list[RT2].format;
    SECOND(c, other);
    expect(c, rt, OSVGPU_DRAW_INVALID, OSVGPU_DRAW_BATCH_REASON_WRITE, 1, __LINE__);
    expect(c, rt | rt2, 0, 0, NONE, __LINE__);
    /* Depth writes; a depth-only record needs no colour mark of its own. */
    const struct osvgpu_wddm_draw z = depth_only();
    begin(c);
    ADD(c, z);
    expect(c, zs, 0, 0, NONE, __LINE__);
    expect(c, rt, OSVGPU_DRAW_INVALID, OSVGPU_DRAW_BATCH_REASON_WRITE, 0, __LINE__);
    SECOND(c, z);
    expect(c, rt, OSVGPU_DRAW_INVALID, OSVGPU_DRAW_BATCH_REASON_WRITE, 1, __LINE__);
    /* Each form with additional targets. */
    const struct osvgpu_wddm_mrt_draw m = mrt();
    const struct osvgpu_wddm_indexed_mrt_draw im = indexed_mrt();
    const struct osvgpu_wddm_textured_mrt_draw tm = textured_mrt();
#define EXTRA_TARGET(value) do { SECOND(c, value); \
    expect(c, rt, OSVGPU_DRAW_INVALID, OSVGPU_DRAW_BATCH_REASON_WRITE, 1, __LINE__); \
    expect(c, rt | rt2, 0, 0, NONE, __LINE__); } while (0)
    EXTRA_TARGET(m);
    EXTRA_TARGET(im);
    EXTRA_TARGET(tm);
#undef EXTRA_TARGET
}

/* Every shorter length of a full batch, and random damage: no accept of a cut
 * command, and (under a sanitizer) no read outside it. */
static void test_hostile(struct command *c)
{
    const struct osvgpu_wddm_draw a = plain();
    const struct osvgpu_wddm_textured_mrt_draw tm = textured_mrt();
    const struct osvgpu_wddm_indexed_draw i = indexed();
    struct osvgpu_draw_batch_layout layout;
    uint32_t reason;
    begin(c);
    ADD(c, a); ADD(c, tm); ADD(c, i);
    OK(c);
    for (size_t bytes = 0; bytes < c->bytes; ++bytes) {
        /* With the header's size as sent, and rewritten to match. */
        assert(validate_n(c, bytes, ALLOCATIONS, COLOR_WRITES, &layout, &reason));
        if (bytes >= sizeof(struct osvgpu_wddm_draw_batch)) {
            const uint32_t full = header(c)->size;
            header(c)->size = (uint32_t)bytes;
            assert(validate_n(c, bytes, ALLOCATIONS, COLOR_WRITES, &layout, &reason));
            header(c)->size = full;
        }
    }
    uint64_t seed = 0x9e3779b97f4a7c15ull;
    static struct command damaged;
    unsigned accepted = 0;
    for (unsigned round = 0; round < 20000; ++round) {
        memcpy(&damaged, c, sizeof(damaged));
        for (unsigned change = 0; change < 1 + round % 4; ++change) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            const size_t at = (size_t)(seed >> 16) % (damaged.bytes / 4);
            uint32_t value = (uint32_t)(seed >> 32);
            if (seed & 1)
                value %= 70; /* small values reach indices, counts and operations */
            memcpy(data(&damaged) + at * 4, &value, 4);
        }
        if (!validate_n(&damaged, damaged.bytes, ALLOCATIONS, COLOR_WRITES, &layout,
                &reason)) {
            ++accepted;
            assert(layout.count && layout.count <= OSVGPU_DRAW_BATCH_MAX_DRAWS);
            size_t end = sizeof(struct osvgpu_wddm_draw_batch);
            for (uint32_t r = 0; r < layout.count; ++r) {
                assert(layout.records[r].offset == end);
                end += layout.records[r].bytes;
            }
            assert(end == damaged.bytes);
        }
    }
    /* Damage to fields no rule reads is accepted; the rest must have refused. */
    assert(accepted < 20000);
}

int main(void)
{
    static struct command c;
    struct osvgpu_mip_level level;
    assert(!osvgpu_depth_layout_make(OSVGPU_DXGI_FORMAT_D16_UNORM, 32, 16, &level));
    list[ZS].pitch = level.row_bytes;
    list[ZS].bytes = (level.bytes + 4095u) & ~4095u;
    test_every_record_kind(&c);
    test_container(&c);
    test_records(&c);
    test_write_access(&c);
    test_hostile(&c);
    puts("draw batch format and validator: PASS");
    return 0;
}
