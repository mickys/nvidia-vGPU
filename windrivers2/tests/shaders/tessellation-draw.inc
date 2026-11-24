/* SPDX-License-Identifier: MIT */
#include "../../src/osvgpu_tessellation_draw.h"
#include "osvgpu/shader.h"

static void check_tessellation_draw(const struct osvgpu_tessellation_pair *pair)
{
    struct osvgpu_wddm_draw draw = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(draw), .operation = OSVGPU_WDDM_COMMAND_DRAW,
        .target = 0, .vs = 1, .ps = 2, .vs_bytes = 112, .ps_bytes = 256,
        .vs_gprs = 24, .ps_gprs = 24, .width = 32, .height = 16, .pitch = 128,
        .format = 28, .topology = OSVGPU_TESS_PATCH_LIST_3, .count = 3, .instances = 1,
        .buffer_count = 1, .attribute_count = 1,
        .viewport_scale = {0x41800000, 0xc1000000, 0x3f800000},
        .viewport_offset = {0x41800000, 0x41000000, 0},
        .depth_max = 0x3f800000, .blend = {.write_mask = 15},
        .buffers = {{.allocation = 3, .stride = 16}},
        .attributes = {{.format = 2}},
    };
    struct osvgpu_draw_allocation alloc[] = {
        {0x100000, 4096, 0, 32, 16, 128, 28},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
        {0x130000, 4096, 1, 48, 1, 48, 0},
        {0x1ab140000, 4096, 1, 0, 1, 0, 0},
        {0x2cd150000, 4096, 1, 0, 1, 0, 0},
    };
    const struct osvgpu_compiled_program *stages[] = {&pair->hull, &pair->domain};
    for (unsigned i = 0; i < 2; ++i) {
        unsigned char image[4096];
        size_t used;
        const struct osvgpu_compiled_program *p = stages[i];
        assert(!osvgpu_shader_image_pack(p->sph, p->code, p->code_bytes, image, sizeof(image), &used));
        assert(used == sizeof(p->sph) + p->code_bytes);
        assert(!memcmp(image, p->sph, sizeof(p->sph)));
        assert(!memcmp(image + sizeof(p->sph), p->code, p->code_bytes));
        alloc[i + 4].width = alloc[i + 4].pitch = sizeof(p->sph) + p->code_bytes;
    }

    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS + 1];
    memset(push, 0xa5, sizeof(push));
    size_t written;
    assert(osvgpu_draw_validate(&draw, alloc, 6, NULL) == OSVGPU_DRAW_UNSUPPORTED);
    assert(!osvgpu_encode_c997_tessellation_draw(&draw, pair, 4, 5, alloc, 6, 1,
        push, OSVGPU_C997_DRAW_MAX_DWORDS, &written));
    assert(written < sizeof(push) / sizeof(push[0]) && push[written] == 0xa5a5a5a5);

    uint32_t state[0x2500 / 4] = {0}, writes[0x2500 / 4] = {0}, unbind[2] = {0};
    for (size_t pos = 0; pos < written;) {
        uint32_t h = push[pos++], method = (h & 0xfff) * 4;
        uint32_t count = (h >> 16) & 0x1fff;
        if (h >> 29 == 4) {
            if (method == 0x2430 || method == 0x2450) {
                unsigned group = (method - 0x2430) / 32;
                assert(count == unbind[group] * 16);
                ++unbind[group];
            }
            continue;
        }
        assert(h >> 29 == 1 && count && pos + count <= written);
        if (method == 0x0270) {
            assert(pos + count == written);
            assert(state[0x0260 / 4] == 0x20e && state[0x0264 / 4] == 1);
            assert(state[0x0320 / 4] == 0x201 && state[0x0dcc / 4] == 3);
            assert(state[0x2100 / 4] == 0x40 && count == 2 && push[pos] == 0 && push[pos + 1] == 3);
            for (unsigned i = 0; i < 2; ++i) {
                unsigned base = (0x2080 + 64 * i) / 4;
                uint64_t va = alloc[4 + i].gpu_va;
                assert(writes[base] == 2 && state[base] == (0x21 + (i << 4)));
                assert(state[base + 3] == stages[i]->gprs && state[base + 4] == i + 1);
                assert(state[base + 5] == va >> 32 && state[base + 6] == (uint32_t)va);
                assert(state[base + 7] == (alloc[4 + i].width + 255) / 256);
                assert(unbind[i] == OSVGPU_DRAW_CBUF_SLOTS);
            }
        }
        for (unsigned i = 0; i < count; ++i) {
            unsigned reg = method / 4 + i;
            assert(reg < sizeof(state) / sizeof(state[0]));
            state[reg] = push[pos++];
            ++writes[reg];
        }
    }
    assert(writes[0x0270 / 4] == 1);
    printf("C997 tessellation draw: %zu dwords, HS %u bytes, DS %u bytes\n",
        written, pair->hull.code_bytes, pair->domain.code_bytes);

    memset(push, 0xa5, sizeof(push));
#define REJECT(hs, ds, mask, cap) do { \
    written = 111; \
    assert(osvgpu_encode_c997_tessellation_draw(&draw, &bad, hs, ds, alloc, 6, mask, push, cap, &written)); \
    assert(!written); \
    for (size_t i = 0; i < sizeof(push) / sizeof(push[0]); ++i) assert(push[i] == 0xa5a5a5a5); \
} while (0)
#define BAD(member, value) do { \
    bad = *pair; bad.member = (value); \
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS); \
} while (0)
    struct osvgpu_tessellation_pair bad;
    BAD(input_control_points, 4);
    BAD(output_control_points, 4);
    BAD(control_point_register, 1);
    BAD(control_point_mask, 7);
    BAD(outer_factor_count, 4);
    BAD(inner_factor_count, 0);
    BAD(tessellator_domain, 3);
    BAD(partitioning, 2);
    BAD(output_primitive, 4);
    BAD(hull.stage, OSVGPU_TESS_DOMAIN);
    BAD(hull.abi, 0);
    BAD(hull.gprs, 256);
    BAD(hull.sph[1], 4u << 24);
    BAD(hull.sph[2], 4u << 24);
    BAD(domain.sph[0], pair->hull.sph[0]);
    BAD(domain.sph[0], pair->domain.sph[0] ^ 0x20);
    BAD(domain.sph[0], pair->domain.sph[0] | 0x10000);
    BAD(domain.sph[3], 1);
    BAD(domain.sm, 86);
    BAD(domain.code, NULL);
    BAD(domain.code_bytes, pair->domain.code_bytes + 1);
    BAD(domain.cb_mask, 1);
    BAD(domain.srv_mask[3], 1);
    bad = *pair;
    REJECT(4, 6, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    REJECT(5, 4, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    REJECT(4, 4, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    REJECT(4, 5, 3, OSVGPU_C997_DRAW_MAX_DWORDS);
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS - 1);
    ++alloc[4].gpu_va;
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    alloc[4].gpu_va = alloc[1].gpu_va;
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    alloc[4].gpu_va = UINT64_C(0x1ab140000);
    --alloc[5].width;
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    ++alloc[5].width;
    alloc[5].flags = 0;
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    alloc[5].flags = 1;
    draw.topology = 4;
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
    draw.topology = OSVGPU_TESS_PATCH_LIST_3;
    draw.count = 2;
    REJECT(4, 5, 1, OSVGPU_C997_DRAW_MAX_DWORDS);
#undef BAD
#undef REJECT
    puts("C997 malformed tessellation draws rejected before emission");
}
