/* MIT. Host test of the miniport's validation and encoding of
 * OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW. Built twice: with the raster switch on,
 * and off, where the miniport must treat the packet as unknown. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "osvgpu/spirv_graphics.h"

static int checks, failures;
#define CHECK(test) do { ++checks; if (!(test)) { ++failures; \
    printf("FAIL line %d: %s\n", __LINE__, #test); } } while (0)

enum { WORDS = OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS, REFS = 7 };

struct request {
    struct osvgpu_wddm_spirv_raster_draw packet;
    struct osvgpu_draw_allocation alloc[REFS];
    size_t bytes, count;
    uint64_t write_mask;
};
struct encoded { uint32_t push[WORDS]; size_t words; int status; };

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
    struct osvgpu_wddm_spirv_draw *draw = &r.packet.draw.work.pass.draw;
    draw->magic = OSVGPU_WDDM_COMMAND_MAGIC;
    draw->version = OSVGPU_WDDM_COMMAND_VERSION;
    draw->operation = OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW;
    draw->vertex_bytes = draw->fragment_bytes = 128;
    draw->vertex_gprs = draw->fragment_gprs = 8;
    draw->vertex_inputs = draw->vertex_outputs = draw->fragment_inputs = 1;
    draw->state.scale[0] = draw->state.scale[1] = float_bits(32);
    draw->state.scale[2] = float_bits(1);
    draw->state.offset[0] = draw->state.offset[1] = float_bits(32);
    draw->state.scissor[2] = draw->state.scissor[3] = 64;
    draw->state.vertex_count = 3;
    draw->state.stride = 16;
    r.packet.draw.work.pass.instances = 1;
    r.packet.draw.draw_refs = 4;
    r.packet.raster.depth_max = float_bits(1);
    r.bytes = sizeof(r.packet);
    draw->size = sizeof(r.packet);
    r.count = 4;
    r.write_mask = 1;
    return r;
}

static struct encoded encode(const struct request *r)
{
    struct encoded e;
    memset(&e, 0, sizeof(e));
    e.status = osvgpu_encode_c997_spirv_submission(&r->packet.draw.work.pass.draw, r->bytes,
        r->alloc, r->count, r->write_mask, e.push, WORDS, &e.words);
    return e;
}

/* The same draw as an attachment-work packet, which carries no raster state. */
static struct request attachment_work(struct request r)
{
    r.bytes = sizeof(struct osvgpu_wddm_spirv_indexed_pass);
    r.packet.draw.work.pass.draw.size = (uint32_t)r.bytes;
    r.packet.draw.work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    return r;
}

#if OSVGPU_SPIRV_RASTER_STATE_ENABLED
/* The last value written to a method, and how often it was written. */
static unsigned method(const struct encoded *e, uint32_t wanted, uint32_t *value)
{
    unsigned seen = 0;
    for (size_t i = 0; i < e->words;) {
        const uint32_t header = e->push[i++], kind = header >> 29;
        const uint32_t address = (header & 0x1fffu) << 2, count = (header >> 16) & 0x1fffu;
        if (kind == 4) {
            if (address == wanted) { *value = count; ++seen; }
            continue;
        }
        for (uint32_t n = 0; n < count && i < e->words; ++n, ++i)
            if (address + (kind == 1 ? n * 4 : 0) == wanted) { *value = e->push[i]; ++seen; }
    }
    return seen;
}

static uint32_t value_of(const struct encoded *e, uint32_t wanted)
{
    uint32_t value = 0xdeadbeefu;
    CHECK(method(e, wanted, &value) == 1);
    return value;
}
#endif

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

#if OSVGPU_SPIRV_RASTER_STATE_ENABLED
static struct request indexed_request(int shared)
{
    struct request r = base_request();
    r.packet.draw.work.index = (struct osvgpu_spirv_index_binding){
        .offset = 0, .element_bytes = 2, .index_bytes = shared ? 4096u : 64u,
        .vertex_bytes = 4096};
    r.count = shared ? 4 : 5;
    r.packet.draw.draw_refs = (uint32_t)r.count;
    return r;
}

static struct request uniform_request(void)
{
    struct request r = base_request();
    r.count = 5;
    r.alloc[4].width = r.alloc[4].pitch = 256;
    r.packet.draw.uniform[1] = (struct osvgpu_spirv_uniform_binding){4, 0, 0, 256};
    return r;
}

static void test_encoding(void)
{
    /* Default raster state encodes exactly as the attachment-work packet. */
    for (int indexed = 0; indexed < 2; ++indexed) {
        const struct request r = indexed ? indexed_request(0) : base_request();
        const struct request plain = attachment_work(r);
        const struct encoded a = encode(&r), b = encode(&plain);
        CHECK(a.status == OSVGPU_OK && b.status == OSVGPU_OK);
        CHECK(a.words == b.words && !memcmp(a.push, b.push, a.words * 4));
    }
    /* Cull enable, front face and culled face for every flag combination. */
    for (uint32_t flags = 0; flags < 8; ++flags) {
        struct request r = base_request();
        r.packet.raster.flags = flags;
        if ((flags & 3) == 3) { REJECTED(r); continue; }
        const struct encoded e = encode(&r);
        CHECK(e.status == OSVGPU_OK);
        CHECK(value_of(&e, 0x1918) == ((flags & 3) ? 1u : 0u));
        CHECK(value_of(&e, 0x191c) == ((flags & 4) ? 0x901u : 0x900u));
        CHECK(value_of(&e, 0x1920) == ((flags & 1) ? 0x404u : 0x405u));
    }
    /* Hardware primitive, and no primitive restart for any topology. */
    static const uint32_t primitive[3] = {4, 5, 6};
    for (uint32_t topology = 0; topology < 3; ++topology) {
        for (int indexed = 0; indexed < 3; ++indexed) {
            struct request r = indexed ? indexed_request(indexed == 2) : base_request();
            r.packet.raster.topology = topology;
            r.packet.draw.work.pass.draw.state.vertex_count = 5;
            const struct encoded e = encode(&r);
            CHECK(e.status == OSVGPU_OK);
            uint32_t begin = 0;
            CHECK(method(&e, 0x0260, &begin) == 1);
            CHECK((begin & 0xffu) == primitive[topology]);
            CHECK(value_of(&e, 0x1644) == 0);
        }
    }
    /* The vertex stream starts at the offset and ends with the buffer. */
    static const uint32_t offsets[] = {0, 4, 48, 228, 4048};
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        struct request r = base_request();
        r.packet.raster.vertex_offset = offsets[i];
        const struct encoded e = encode(&r);
        CHECK(e.status == OSVGPU_OK);
        CHECK(value_of(&e, 0x1c04) == 1);
        CHECK(value_of(&e, 0x1c08) == (uint32_t)(r.alloc[3].gpu_va + offsets[i]));
        CHECK(value_of(&e, 0x0604) == 4096 - offsets[i]); /* stream size, low word */
    }
    /* An indexed draw's stream limit comes from the packet's vertex bytes. */
    struct request bounded = indexed_request(0);
    bounded.packet.draw.work.index.vertex_bytes = 96;
    bounded.packet.raster.vertex_offset = 48;
    const struct encoded e = encode(&bounded);
    CHECK(e.status == OSVGPU_OK && value_of(&e, 0x0604) == 48);
    /* Uniform buffers travel with raster state. */
    struct request uniform = uniform_request();
    uniform.packet.raster.flags = OSVGPU_SPIRV_RASTER_CULL_BACK;
    const struct encoded u = encode(&uniform);
    CHECK(u.status == OSVGPU_OK && value_of(&u, 0x1918) == 1);
    CHECK(value_of(&u, 0x2380) == 256);
}

static void test_validation(void)
{
    struct request r = base_request();
    ACCEPTED(r);
    r.packet.raster.flags = 8; REJECTED(r);
    r = base_request(); r.packet.raster.flags = 0x80000000u; REJECTED(r);
    r = base_request(); r.packet.raster.flags = 3; REJECTED(r);
    r = base_request(); r.packet.raster.flags = 7; REJECTED(r);
    r = base_request(); r.packet.raster.topology = 3; REJECTED(r);
    r = base_request(); r.packet.raster.topology = UINT32_MAX; REJECTED(r);
    r = base_request(); r.packet.raster.reserved = 1; REJECTED(r);
    r = base_request(); r.packet.raster.vertex_offset = 2; REJECTED(r);
    r = base_request(); r.packet.raster.vertex_offset = 4096; REJECTED(r);
    r = base_request(); r.packet.raster.vertex_offset = UINT32_MAX - 3; REJECTED(r);
    /* Three vertices of 16 bytes must end inside the buffer. */
    r = base_request(); r.packet.raster.vertex_offset = 4052; REJECTED(r);
    r = base_request(); r.packet.raster.vertex_offset = 4092; REJECTED(r);
    /* The same bound for strips and fans, with first_vertex. */
    for (uint32_t topology = 1; topology < 3; ++topology) {
        r = base_request();
        r.packet.raster.topology = topology;
        r.packet.draw.work.pass.draw.state.first_vertex = 252;
        r.packet.draw.work.pass.draw.state.vertex_count = 4;
        ACCEPTED(r);
        r.packet.raster.vertex_offset = 4;
        REJECTED(r);
        r.packet.raster.vertex_offset = 0;
        r.packet.draw.work.pass.draw.state.vertex_count = 5;
        REJECTED(r);
    }
    r = base_request(); r.packet.draw.work.pass.draw.state.vertex_count = 0; REJECTED(r);
    r = base_request(); r.packet.draw.work.pass.instances = 0; REJECTED(r);
    r = base_request(); r.packet.draw.work.pass.draw.vertex_inputs = 0; REJECTED(r);
    r = base_request(); r.packet.draw.work.pass.draw.vertex_inputs = 0; r.count = 3;
    r.packet.draw.draw_refs = 3; REJECTED(r);
    /* Wire size: shorter, longer, and a size field that disagrees. */
    r = base_request(); r.bytes -= 4; r.packet.draw.work.pass.draw.size -= 4; REJECTED(r);
    r = base_request(); r.bytes += 4; r.packet.draw.work.pass.draw.size += 4; REJECTED(r);
    r = base_request(); r.packet.draw.work.pass.draw.size -= 4; REJECTED(r);
    r = base_request(); r.bytes = sizeof(struct osvgpu_wddm_spirv_uniform_draw);
    r.packet.draw.work.pass.draw.size = (uint32_t)r.bytes; REJECTED(r);
    /* Without uniforms the list ends at draw_refs and the bindings are zero. */
    r = base_request(); r.packet.draw.draw_refs = 3; REJECTED(r);
    r = base_request(); r.packet.draw.draw_refs = 5; REJECTED(r);
    r = base_request(); r.count = 5; REJECTED(r);
    r = base_request(); r.count = 3; r.packet.draw.draw_refs = 3; REJECTED(r);
    r = base_request(); r.count = 6; r.packet.draw.draw_refs = 6; REJECTED(r);
    r = base_request(); r.count = 7; r.packet.draw.draw_refs = 7; REJECTED(r);
    r = base_request(); r.count = REFS + 1; r.packet.draw.draw_refs = REFS + 1; REJECTED(r);
    r = base_request(); r.count = 0; r.packet.draw.draw_refs = 0; REJECTED(r);
    for (unsigned stage = 0; stage < 2; ++stage) {
        r = base_request(); r.packet.draw.uniform[stage].allocation = 3; REJECTED(r);
        r = base_request(); r.packet.draw.uniform[stage].slot = 1; REJECTED(r);
        r = base_request(); r.packet.draw.uniform[stage].offset = 256; REJECTED(r);
    }
    /* The uniform rules still apply inside a raster packet. */
    r = uniform_request(); ACCEPTED(r);
    r.packet.draw.uniform[1].allocation = 3; REJECTED(r);
    r = uniform_request(); r.packet.draw.uniform[1].allocation = 5; REJECTED(r);
    r = uniform_request(); r.packet.draw.uniform[1].slot = OSVGPU_DRAW_CBUF_SLOTS; REJECTED(r);
    r = uniform_request(); r.packet.draw.uniform[1].offset = 256; REJECTED(r);
    r = uniform_request(); r.packet.draw.uniform[1].range = 257; REJECTED(r);
    r = uniform_request(); r.packet.draw.uniform[0].slot = 1; REJECTED(r);
    r = uniform_request(); r.packet.draw.draw_refs = 5; REJECTED(r);
    r = uniform_request(); r.packet.raster.reserved = 1; REJECTED(r);
    /* Indexed draws: the offset must lie inside the packet's vertex bytes. */
    r = indexed_request(0); ACCEPTED(r);
    r.packet.draw.work.index.vertex_bytes = 48; r.packet.raster.vertex_offset = 48; REJECTED(r);
    r = indexed_request(0); r.packet.draw.work.index.vertex_bytes = 4100; REJECTED(r);
    r = indexed_request(1); ACCEPTED(r);
    /* Separate bounds for one allocation need the raster packet. */
    r.packet.draw.work.index.vertex_bytes = 2048; ACCEPTED(r);
    r.packet.draw.work.index.vertex_bytes = 4096; r.packet.draw.work.index.index_bytes = 2048;
    ACCEPTED(r); REJECTED(attachment_work(r));
    r = indexed_request(0); r.packet.draw.work.index.element_bytes = 1; REJECTED(r);
    /* Only the color attachment is writable, and allocations stay disjoint. */
    r = base_request(); r.write_mask = 0; REJECTED(r);
    r = base_request(); r.write_mask = 9; REJECTED(r);
    r = base_request(); r.alloc[3].gpu_va = r.alloc[0].gpu_va; REJECTED(r);
    r = base_request(); r.alloc[3].flags = 0; REJECTED(r);
}
#endif

#if OSVGPU_SPIRV_RASTER_STATE_ENABLED
static void test_viewport(void)
{
    /* A negative height and any depth range, including a reversed one. */
    static const struct { float scale_y, offset_y, near_depth, far_depth; } cases[] = {
        {32, 32, 0, 1}, {-32, 32, 0, 1}, {32, 32, 0.25f, 0.75f}, {-32, 32, 1, 0.25f},
        {32, 32, 0.5f, 0.5f}, {32, 32, 1, 0}, {32, 32, 0, 0}, {-16, 48, 1, 1}};
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const float near_depth = cases[i].near_depth, far_depth = cases[i].far_depth;
        const uint32_t transform[6] = {float_bits(32), float_bits(cases[i].scale_y),
            float_bits(far_depth - near_depth), float_bits(32),
            float_bits(cases[i].offset_y), float_bits(near_depth)};
        struct request r = base_request();
        struct osvgpu_spirv_draw *state = &r.packet.draw.work.pass.draw.state;
        memcpy(state->scale, transform, 12);
        memcpy(state->offset, transform + 3, 12);
        const uint32_t low = float_bits(near_depth < far_depth ? near_depth : far_depth);
        const uint32_t high = float_bits(near_depth < far_depth ? far_depth : near_depth);
        r.packet.raster.depth_min = low;
        r.packet.raster.depth_max = high;
        const struct encoded e = encode(&r);
        CHECK(e.status == OSVGPU_OK);
        for (unsigned word = 0; word < 6; ++word)
            CHECK(value_of(&e, 0x0a00 + word * 4) == transform[word]);
        CHECK(value_of(&e, 0x0c08) == low);
        CHECK(value_of(&e, 0x0c0c) == high);
    }
    struct request r = base_request();
    struct osvgpu_spirv_draw *state = &r.packet.draw.work.pass.draw.state;
    state->scale[1] = 0; REJECTED(r);
    state->scale[1] = 0x80000000u; REJECTED(r);
    state->scale[1] = 0x7fc00000u; REJECTED(r);
    state->scale[1] = float_bits(-100000); REJECTED(r);
    r = base_request(); state->scale[0] = float_bits(-32); REJECTED(r);
    r = base_request(); state->scale[0] = 0; REJECTED(r);
    static const uint32_t outside[] = {0x3f800001u, 0xbf800001u, 0x7f800000u, 0xff800000u,
        0x7fc00000u};
    for (unsigned i = 0; i < sizeof(outside) / sizeof(outside[0]); ++i) {
        r = base_request(); state->scale[2] = outside[i]; REJECTED(r);
        r = base_request(); state->offset[2] = outside[i]; REJECTED(r);
        r = base_request(); r.packet.raster.depth_max = outside[i]; REJECTED(r);
        r = base_request(); r.packet.raster.depth_min = outside[i]; REJECTED(r);
    }
    r = base_request(); state->offset[2] = float_bits(-0.5f); REJECTED(r);
    r = base_request(); r.packet.raster.depth_min = float_bits(-0.5f); REJECTED(r);
    r = base_request(); r.packet.raster.depth_min = float_bits(0.75f);
    r.packet.raster.depth_max = float_bits(0.5f); REJECTED(r);
    /* The older operations keep their fixed transform. */
    for (int field = 0; field < 3; ++field) {
        struct request old = base_request();
        struct osvgpu_spirv_draw *fixed = &old.packet.draw.work.pass.draw.state;
        if (field == 0) fixed->scale[1] = float_bits(-32);
        if (field == 1) fixed->scale[2] = float_bits(0.5f);
        if (field == 2) fixed->offset[2] = float_bits(0.25f);
        ACCEPTED(old);
        REJECTED(attachment_work(old));
    }
}

/* One allocation holds vertices [0,96) and sixteen-bit indices from 96 to 128. */
static struct request shared_request(void)
{
    struct request r = indexed_request(1);
    r.packet.draw.work.index.offset = 96;
    r.packet.draw.work.index.vertex_bytes = 96;
    r.packet.draw.work.index.index_bytes = 128;
    return r;
}

static void test_shared_views(void)
{
    struct request r = shared_request();
    const struct encoded e = encode(&r);
    CHECK(e.status == OSVGPU_OK);
    /* Each stream is programmed with its own end. */
    CHECK(value_of(&e, 0x0604) == 96);
    CHECK(value_of(&e, 0x023c) == 128 - 96);
    r.packet.raster.vertex_offset = 48;
    const struct encoded moved = encode(&r);
    CHECK(moved.status == OSVGPU_OK && value_of(&moved, 0x0604) == 48);
    /* The vertex offset lies inside the vertex view, not just the buffer. */
    r.packet.raster.vertex_offset = 96; REJECTED(r);
    r = shared_request(); r.packet.draw.work.index.index_bytes = 4096;
    const struct encoded whole = encode(&r);
    CHECK(whole.status == OSVGPU_OK && value_of(&whole, 0x0604) == 96 &&
        value_of(&whole, 0x023c) == 4000);
    /* The fetched indices lie inside the index view. */
    r = shared_request(); r.packet.draw.work.index.index_bytes = 100; REJECTED(r);
    r = shared_request(); r.packet.draw.work.index.index_bytes = 102; ACCEPTED(r);
    r = shared_request(); r.packet.draw.work.index.index_bytes = 4097; REJECTED(r);
    r = shared_request(); r.packet.draw.work.index.vertex_bytes = 4097; REJECTED(r);
    r = shared_request(); r.packet.draw.work.index.vertex_bytes = 0; REJECTED(r);
    r = shared_request(); r.packet.draw.work.index.index_bytes = 0; REJECTED(r);
    /* The older operations cannot express two bounds for one allocation. */
    r = shared_request(); REJECTED(attachment_work(r));
    r.packet.draw.work.index.index_bytes = 96; r.packet.draw.work.index.offset = 0;
    ACCEPTED(attachment_work(r));
}
#endif

int main(void)
{
    struct request r = base_request();
    const struct request plain = attachment_work(r);
    ACCEPTED(plain);
#if OSVGPU_SPIRV_RASTER_STATE_ENABLED
    CHECK(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW) == sizeof(r.packet));
    test_encoding();
    test_validation();
    test_viewport();
    test_shared_views();
#else
    CHECK(osvgpu_spirv_packet_size(OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW) == 0);
    REJECTED(r);
    r.packet.raster.flags = OSVGPU_SPIRV_RASTER_CULL_BACK;
    REJECTED(r);
    /* The longer packet's bytes cannot be passed off as an older operation. */
    r.packet.draw.work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
    REJECTED(r);
#endif
    printf("raster encoder switch=%d: checks=%d failures=%d\n",
        OSVGPU_SPIRV_RASTER_STATE_ENABLED, checks, failures);
    return failures ? 1 : 0;
}
