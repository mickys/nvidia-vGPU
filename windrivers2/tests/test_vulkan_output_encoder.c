/* MIT. Host test of the miniport's validation and encoding of
 * OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW. Built three times: with the output
 * state switch on, with only the raster switch on and with both off. In the
 * last two the miniport must treat the packet as unknown. */
#include <stdio.h>
#include <string.h>

#include "osvgpu/spirv_graphics.h"

static int checks, failures;
#define CHECK(test) do { ++checks; if (!(test)) { ++failures; \
    printf("FAIL line %d: %s\n", __LINE__, #test); } } while (0)

enum { WORDS = OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS, REFS = 7 };

struct request {
    struct osvgpu_wddm_spirv_output_draw packet;
    struct osvgpu_draw_allocation alloc[REFS];
    size_t bytes, count;
    uint64_t write_mask;
};
struct encoded { uint32_t push[WORDS]; size_t words; int status; };

static struct osvgpu_wddm_spirv_draw *draw_of(struct request *r)
{
    return &r->packet.draw.draw.work.pass.draw;
}

static uint32_t float_bits(float value)
{
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

/* A 64x64 target, two shader images, a 4096-byte vertex buffer. */
static struct request base_request(void)
{
    struct request r;
    memset(&r, 0, sizeof(r));
    for (unsigned i = 0; i < REFS; ++i)
        r.alloc[i] = (struct osvgpu_draw_allocation){
            .gpu_va = UINT64_C(0x100000000) + i * 0x100000u, .bytes = 4096,
            .flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 4096, .height = 1, .pitch = 4096};
    r.alloc[0] = (struct osvgpu_draw_allocation){.gpu_va = UINT64_C(0x100000000),
        .bytes = 16384, .width = 64, .height = 64, .pitch = 256,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM};
    r.alloc[1].width = r.alloc[1].pitch = 256;
    r.alloc[2].width = r.alloc[2].pitch = 256;
    struct osvgpu_wddm_spirv_draw *draw = draw_of(&r);
    draw->magic = OSVGPU_WDDM_COMMAND_MAGIC;
    draw->version = OSVGPU_WDDM_COMMAND_VERSION;
    draw->operation = OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW;
    draw->vertex_bytes = draw->fragment_bytes = 128;
    draw->vertex_gprs = draw->fragment_gprs = 8;
    draw->vertex_inputs = draw->vertex_outputs = draw->fragment_inputs = 1;
    draw->state.scale[0] = draw->state.scale[1] = float_bits(32);
    draw->state.scale[2] = float_bits(1);
    draw->state.offset[0] = draw->state.offset[1] = float_bits(32);
    draw->state.scissor[2] = draw->state.scissor[3] = 64;
    draw->state.vertex_count = 3;
    draw->state.stride = 16;
    r.packet.draw.draw.work.pass.instances = 1;
    r.packet.draw.draw.draw_refs = 4;
    r.packet.draw.raster.depth_max = float_bits(1);
    r.packet.output.blend.write_mask = 15;
    r.bytes = sizeof(r.packet);
    draw->size = sizeof(r.packet);
    r.count = 4;
    r.write_mask = 1;
    return r;
}

static struct encoded encode(struct request *r)
{
    struct encoded e;
    memset(&e, 0, sizeof(e));
    e.status = osvgpu_encode_c997_spirv_submission(draw_of(r), r->bytes, r->alloc, r->count,
        r->write_mask, e.push, WORDS, &e.words);
    return e;
}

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

#if OSVGPU_SPIRV_OUTPUT_STATE_ENABLED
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

static struct request indexed_request(uint32_t element_bytes)
{
    struct request r = base_request();
    r.packet.draw.draw.work.index = (struct osvgpu_spirv_index_binding){
        .offset = 0, .element_bytes = element_bytes, .index_bytes = 64, .vertex_bytes = 4096};
    r.count = 5;
    r.packet.draw.draw.draw_refs = 5;
    return r;
}

/* The same draw as a raster packet, which carries no output state. */
static struct request raster_packet(struct request r)
{
    r.bytes = sizeof(struct osvgpu_wddm_spirv_raster_draw);
    draw_of(&r)->size = (uint32_t)r.bytes;
    draw_of(&r)->operation = OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW;
    return r;
}


/* The values written to a method, in order. */
static unsigned method(const struct encoded *e, uint32_t wanted, uint32_t values[8])
{
    unsigned seen = 0;
    for (size_t i = 0; i < e->words;) {
        const uint32_t header = e->push[i++], kind = header >> 29;
        const uint32_t address = (header & 0x1fffu) << 2, count = (header >> 16) & 0x1fffu;
        if (kind == 4) {
            if (address == wanted && seen < 8) values[seen++] = count;
            continue;
        }
        for (uint32_t n = 0; n < count && i < e->words; ++n, ++i)
            if (address + (kind == 1 ? n * 4 : 0) == wanted && seen < 8)
                values[seen++] = e->push[i];
    }
    return seen;
}

static uint32_t value_of(const struct encoded *e, uint32_t wanted)
{
    uint32_t values[8] = {0xdeadbeefu};
    CHECK(method(e, wanted, values) == 1);
    return values[0];
}

static struct osvgpu_draw_blend enabled_blend(void)
{
    return (struct osvgpu_draw_blend){.enable = 1, .write_mask = 15, .color_op = 1,
        .color_src = 5, .color_dst = 6, .alpha_op = 2, .alpha_src = 2, .alpha_dst = 1};
}

static void test_encoding(void)
{
    /* Default output state encodes exactly as the raster packet. */
    for (uint32_t element = 0; element <= 4; element += 2) {
        struct request r = element ? indexed_request(element) : base_request();
        struct request plain = raster_packet(r);
        const struct encoded a = encode(&r), b = encode(&plain);
        CHECK(a.status == OSVGPU_OK && b.status == OSVGPU_OK);
        CHECK(a.words == b.words && !memcmp(a.push, b.push, a.words * 4));
    }
    /* Primitive restart, with the index type's all-ones value. */
    for (uint32_t element = 2; element <= 4; element += 2) {
        for (uint32_t restart = 0; restart < 2; ++restart) {
            for (uint32_t topology = 1; topology < 3; ++topology) {
                struct request r = indexed_request(element);
                r.packet.draw.raster.topology = topology;
                r.packet.output.flags = restart;
                const struct encoded e = encode(&r);
                CHECK(e.status == OSVGPU_OK);
                CHECK(value_of(&e, 0x1644) == restart);
                CHECK(value_of(&e, 0x1648) == (element == 2 ? 0xffffu : 0xffffffffu));
            }
        }
    }
    /* Polygon mode for both faces; point mode sets the one-pixel point size. */
    static const uint32_t mode[3] = {0x1b02, 0x1b01, 0x1b00};
    for (uint32_t polygon = 0; polygon < 3; ++polygon) {
        struct request r = base_request();
        r.packet.output.polygon_mode = polygon;
        const struct encoded e = encode(&r);
        uint32_t values[8];
        CHECK(e.status == OSVGPU_OK);
        CHECK(value_of(&e, 0x0dac) == mode[polygon]);
        CHECK(value_of(&e, 0x0db0) == mode[polygon]);
        CHECK(method(&e, 0x1518, values) == (polygon == 2 ? 1u : 0u));
        if (polygon == 2) CHECK(values[0] == 0x3f800000u);
    }
    /* Every colour write mask reaches the target's channel enables. */
    for (uint32_t mask = 0; mask < 16; ++mask) {
        struct request r = base_request();
        r.packet.output.blend.write_mask = mask;
        const struct encoded e = encode(&r);
        CHECK(e.status == OSVGPU_OK);
        CHECK(value_of(&e, 0x1a00) == ((mask & 1) | (mask & 2) << 3 | (mask & 4) << 6 |
            (mask & 8) << 9));
        CHECK(value_of(&e, 0x1360) == 0);
    }
    /* Blend enable, equation and constants. */
    struct request r = base_request();
    r.packet.output.blend = enabled_blend();
    r.packet.output.blend.color_src = 20;
    r.packet.output.blend.color_dst = 21;
    for (unsigned i = 0; i < 4; ++i) r.packet.output.blend.constant[i] = float_bits(0.25f * i);
    const struct encoded e = encode(&r);
    uint32_t values[8];
    CHECK(e.status == OSVGPU_OK);
    CHECK(value_of(&e, 0x1360) == 1);
    static const uint32_t equation[7] = {1, 1, 0xc003, 0xc004, 2, 2, 1};
    for (unsigned i = 0; i < 7; ++i) CHECK(value_of(&e, 0x1e00 + i * 4) == equation[i]);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(value_of(&e, 0x131c + i * 4) == float_bits(0.25f * i));
    CHECK(method(&e, 0x1e00, values) == 1);
}

static void test_validation(void)
{
    struct request r = base_request();
    ACCEPTED(r);
    r.packet.output.flags = 2; REJECTED(r);
    r = base_request(); r.packet.output.flags = 0x80000000u; REJECTED(r);
    r = base_request(); r.packet.output.reserved = 1; REJECTED(r);
    r = base_request(); r.packet.output.polygon_mode = 3; REJECTED(r);
    r = base_request(); r.packet.output.polygon_mode = UINT32_MAX; REJECTED(r);
    /* Restart needs an indexed strip or fan. */
    r = base_request(); r.packet.output.flags = 1; r.packet.draw.raster.topology = 1;
    REJECTED(r);
    r = indexed_request(2); r.packet.output.flags = 1; REJECTED(r);
    r = indexed_request(2); r.packet.output.flags = 1; r.packet.draw.raster.topology = 1;
    ACCEPTED(r);
    /* The blend block must be canonical. */
    r = base_request(); r.packet.output.blend.write_mask = 16; REJECTED(r);
    r = base_request(); r.packet.output.blend.enable = 2; REJECTED(r);
    uint32_t *words;
    for (unsigned i = 2; i < 12; ++i) { /* disabled: operations and constants are zero */
        r = base_request();
        words = (uint32_t *)&r.packet.output.blend;
        words[i] = 1;
        REJECTED(r);
    }
    r = base_request(); r.packet.output.blend = enabled_blend(); ACCEPTED(r);
    static const uint32_t bad_factor[] = {0, 12, 13, 16, 17, 18, 19, 22, UINT32_MAX};
    for (unsigned i = 0; i < sizeof(bad_factor) / sizeof(bad_factor[0]); ++i) {
        for (unsigned field = 0; field < 4; ++field) {
            static const unsigned at[4] = {3, 4, 6, 7};
            r = base_request(); r.packet.output.blend = enabled_blend();
            words = (uint32_t *)&r.packet.output.blend;
            words[at[field]] = bad_factor[i];
            REJECTED(r);
        }
    }
    for (unsigned field = 0; field < 2; ++field) {
        static const uint32_t bad_op[] = {0, 6, UINT32_MAX};
        for (unsigned i = 0; i < 3; ++i) {
            r = base_request(); r.packet.output.blend = enabled_blend();
            words = (uint32_t *)&r.packet.output.blend;
            words[field ? 5 : 2] = bad_op[i];
            REJECTED(r);
        }
    }
    for (unsigned i = 0; i < 4; ++i) { /* constants lie in [0,1] */
        r = base_request(); r.packet.output.blend = enabled_blend();
        r.packet.output.blend.constant[i] = float_bits(1.0001f); REJECTED(r);
        r.packet.output.blend.constant[i] = float_bits(-1.0f); REJECTED(r);
        r.packet.output.blend.constant[i] = 0x7fc00000u; REJECTED(r);
        r.packet.output.blend.constant[i] = float_bits(1.0f); ACCEPTED(r);
    }
    /* The raster rules apply unchanged inside an output packet. */
    r = base_request(); r.packet.draw.raster.flags = 3; REJECTED(r);
    r = base_request(); r.packet.draw.raster.flags = 8; REJECTED(r);
    r = base_request(); r.packet.draw.raster.topology = 3; REJECTED(r);
    r = base_request(); r.packet.draw.raster.reserved = 1; REJECTED(r);
    r = base_request(); r.packet.draw.raster.vertex_offset = 2; REJECTED(r);
    r = base_request(); r.packet.draw.raster.vertex_offset = 4052; REJECTED(r);
    r = base_request(); draw_of(&r)->state.vertex_count = 0; REJECTED(r);
    r = base_request(); draw_of(&r)->vertex_inputs = 0; REJECTED(r);
    r = base_request(); r.packet.draw.draw.draw_refs = 5; REJECTED(r);
    r = base_request(); r.packet.draw.draw.uniform[0].slot = 1; REJECTED(r);
    /* Wire size. */
    r = base_request(); r.bytes -= 4; draw_of(&r)->size -= 4; REJECTED(r);
    r = base_request(); r.bytes += 4; draw_of(&r)->size += 4; REJECTED(r);
    r = base_request(); draw_of(&r)->size -= 4; REJECTED(r);
    r = base_request(); r.bytes = sizeof(struct osvgpu_wddm_spirv_raster_draw);
    draw_of(&r)->size = (uint32_t)r.bytes; REJECTED(r);
    r = base_request(); draw_of(&r)->operation = OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW;
    REJECTED(r);
    r = base_request(); r.write_mask = 0; REJECTED(r);
    r = base_request(); r.alloc[3].gpu_va = r.alloc[0].gpu_va; REJECTED(r);
    /* A uniform buffer travels with output state. */
    r = base_request(); r.count = 5; r.alloc[4].width = r.alloc[4].pitch = 256;
    r.packet.draw.draw.uniform[1] = (struct osvgpu_spirv_uniform_binding){4, 0, 0, 256};
    r.packet.output.blend = enabled_blend();
    const struct encoded u = encode(&r);
    CHECK(u.status == OSVGPU_OK && value_of(&u, 0x2380) == 256 && value_of(&u, 0x1360) == 1);
}
#endif

int main(void)
{
    struct request r = base_request();
#if OSVGPU_SPIRV_OUTPUT_STATE_ENABLED
    CHECK(sizeof(struct osvgpu_spirv_output_state) == 60);
    CHECK(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW) == sizeof(r.packet));
    test_encoding();
    test_validation();
#else
    CHECK(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW) == 0);
    REJECTED(r);
    /* The longer packet's bytes cannot be passed off as an older operation. */
    draw_of(&r)->operation = OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW;
    REJECTED(r);
    draw_of(&r)->operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    REJECTED(r);
#endif
    printf("output encoder switch=%d raster=%d: checks=%d failures=%d\n",
        OSVGPU_SPIRV_OUTPUT_STATE_ENABLED, OSVGPU_SPIRV_RASTER_STATE_ENABLED, checks, failures);
    return failures ? 1 : 0;
}
