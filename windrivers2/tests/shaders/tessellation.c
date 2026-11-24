/* SPDX-License-Identifier: MIT */
/* Offline test against the private test-only DLL export. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "vkd3d_shader.h"
#include "osvgpu_tessellation.h"
#ifdef OSVGPU_TESSELLATION_DRAW_REPLAY
#include "tessellation-draw.inc"
#endif

typedef int (*compile_pair_fn)(const void *, size_t, const void *, size_t,
    struct osvgpu_tessellation_pair *, char *, uint32_t);
typedef void (*free_program_fn)(struct osvgpu_compiled_program *);

static struct vkd3d_shader_code read_shader(const char *name, unsigned char *bytes, size_t capacity)
{
    FILE *file = fopen(name, "rb");
    assert(file);
    size_t size = fread(bytes, 1, capacity, file);
    assert(size && size < capacity && !ferror(file) && feof(file));
    fclose(file);
    return (struct vkd3d_shader_code){bytes, size};
}

static struct osvgpu_tessellation_pair compile(compile_pair_fn fn,
    struct vkd3d_shader_code hs, struct vkd3d_shader_code ds, int expected)
{
    struct osvgpu_tessellation_pair pair = {
        .hull = {.size = sizeof(pair.hull), .abi = OSVGPU_COMPILER_ABI},
        .domain = {.size = sizeof(pair.domain), .abi = OSVGPU_COMPILER_ABI},
    };
    char error[256];
    int result = fn(hs.code, hs.size, ds.code, ds.size, &pair, error, sizeof(error));
    if (result != expected) fprintf(stderr, "expected %d, got %d: %s\n", expected, result, error);
    assert(result == expected);
    if (result) {
        assert(error[0] && !pair.hull.code && !pair.domain.code && !pair.input_control_points);
    } else {
        assert(!error[0] && pair.hull.code && pair.domain.code);
        assert(pair.hull.stage == OSVGPU_TESS_HULL && pair.domain.stage == OSVGPU_TESS_DOMAIN);
        assert(pair.hull.sm == 89 && pair.domain.sm == 89);
        assert(pair.hull.code_bytes && pair.domain.code_bytes &&
            !(pair.hull.code_bytes % 16) && !(pair.domain.code_bytes % 16));
        assert(!pair.hull.local_bytes && !pair.domain.local_bytes && !pair.hull.cb_mask && !pair.domain.cb_mask);
        /* NAK SPH: shader type, hardware patch slots and hull threads. */
        assert(((pair.hull.sph[0] >> 10) & 15) == 2);
        assert(((pair.domain.sph[0] >> 10) & 15) == 3);
        assert((pair.hull.sph[1] >> 24) == 6);
        assert((pair.hull.sph[2] >> 24) == 3);
        assert(pair.input_control_points == 3 && pair.output_control_points == 3);
        assert(pair.control_point_register == 0 && pair.control_point_mask == 15);
        assert(pair.outer_factor_count == 3 && pair.inner_factor_count == 1);
        assert(pair.tessellator_domain == 2 &&
            pair.partitioning == VKD3D_SHADER_TESSELLATOR_PARTITIONING_INTEGER &&
            pair.output_primitive == VKD3D_SHADER_TESSELLATOR_OUTPUT_TRIANGLE_CW);
    }
    return pair;
}

static struct vkd3d_shader_code mutate(struct vkd3d_shader_code original, unsigned tag,
    size_t offset, uint32_t replacement)
{
    struct vkd3d_shader_dxbc_desc desc;
    struct vkd3d_shader_code result = {0};
    unsigned char copy[512];
    assert(!vkd3d_shader_parse_dxbc(&original, 0, &desc, NULL));
    for (size_t i = 0; i < desc.section_count; ++i) {
        if (desc.sections[i].tag != tag) continue;
        const struct vkd3d_shader_code *section = &desc.sections[i].data;
        assert(section->size <= sizeof(copy) && offset + 4 <= section->size);
        memcpy(copy, section->code, section->size);
        memcpy(copy + offset, &replacement, sizeof(replacement));
        struct vkd3d_shader_dxbc_section_desc sections[8];
        assert(desc.section_count <= sizeof(sections) / sizeof(sections[0]));
        memcpy(sections, desc.sections, desc.section_count * sizeof(*sections));
        sections[i].data.code = copy;
        assert(!vkd3d_shader_serialize_dxbc(desc.section_count, sections, &result, NULL));
        break;
    }
    vkd3d_shader_free_dxbc(&desc);
    assert(result.code);
    return result;
}

static void same_program(const struct osvgpu_compiled_program *a,
    const struct osvgpu_compiled_program *b)
{
    assert(a->code_bytes == b->code_bytes && a->gprs == b->gprs);
    assert(!memcmp(a->sph, b->sph, sizeof(a->sph)));
    assert(!memcmp(a->code, b->code, a->code_bytes));
}

static void dump_program(const char *name, const struct osvgpu_compiled_program *program)
{
    char filename[64];
    snprintf(filename, sizeof(filename), "%s.code", name);
    FILE *file = fopen(filename, "wb");
    assert(file && fwrite(program->code, program->code_bytes, 1, file) == 1);
    assert(!fclose(file));
    snprintf(filename, sizeof(filename), "%s.sph", name);
    file = fopen(filename, "wb");
    assert(file && fwrite(program->sph, sizeof(program->sph), 1, file) == 1);
    assert(!fclose(file));
    printf("%s: %u bytes, %u GPRs\n", name, program->code_bytes, program->gprs);
}

int main(void)
{
    unsigned char hull[4096], domain[4096], variant[4096], vertex[4096];
    struct vkd3d_shader_code hs = read_shader("hull.dxbc", hull, sizeof(hull));
    struct vkd3d_shader_code ds = read_shader("domain.dxbc", domain, sizeof(domain));
    struct vkd3d_shader_code hs_variant = read_shader("hull-variant.dxbc", variant, sizeof(variant));
    struct vkd3d_shader_code vs = read_shader("VSQuadmain.dxbc", vertex, sizeof(vertex));
    HMODULE dll = LoadLibraryA("osvgpu-shader-compiler.dll");
    assert(dll);
    compile_pair_fn fn = (compile_pair_fn)(void *)GetProcAddress(dll, "osvgpu_compile_tessellation_pair");
    free_program_fn free_program = (free_program_fn)(void *)GetProcAddress(dll, "osvgpu_compiler_free");
    assert(fn && free_program);

    struct osvgpu_tessellation_pair first = compile(fn, hs, ds, 0);
    struct osvgpu_tessellation_pair repeat = compile(fn, hs, ds, 0);
    struct osvgpu_tessellation_pair changed = compile(fn, hs_variant, ds, 0);
#ifdef OSVGPU_TESSELLATION_DRAW_REPLAY
    check_tessellation_draw(&first);
    check_tessellation_draw(&changed);
#endif
    same_program(&first.hull, &repeat.hull);
    same_program(&first.domain, &repeat.domain);
    same_program(&first.domain, &changed.domain);
    assert(first.hull.code_bytes != changed.hull.code_bytes ||
        memcmp(first.hull.code, changed.hull.code, first.hull.code_bytes));
    dump_program("hull", &first.hull);
    dump_program("domain", &first.domain);
    dump_program("hull-variant", &changed.hull);

    compile(fn, ds, hs, OSVGPU_COMPILE_UNSUPPORTED);
    /* The VS fixture uses SHDR instead of the required SHEX. */
    compile(fn, hs, vs, OSVGPU_COMPILE_UNSUPPORTED);
    compile(fn, (struct vkd3d_shader_code){hs.code, hs.size - 1}, ds, OSVGPU_COMPILE_INVALID);
    const struct {
        bool hull;
        unsigned tag;
        size_t word;
        uint32_t replacement;
        int status;
        const char *name;
    } mutations[] = {
        {true, 0x58454853, 2, 0x00000071, OSVGPU_COMPILE_INVALID, "zero instruction length"},
        {true, 0x58454853, 1, 53, OSVGPU_COMPILE_INVALID, "wrong token count"},
        {true, 0x58454853, 5, 0x01001895, OSVGPU_COMPILE_UNSUPPORTED, "quad hull"},
        {true, 0x58454853, 6, 0x01001896, OSVGPU_COMPILE_UNSUPPORTED, "fractional partitioning"},
        {true, 0x58454853, 7, 0x01002097, OSVGPU_COMPILE_UNSUPPORTED, "counterclockwise hull"},
        {true, 0x58454853, 41, 0x7fc00000, OSVGPU_COMPILE_UNSUPPORTED, "NaN factor"},
        {false, 0x58454853, 2, 0x01002093, OSVGPU_COMPILE_UNSUPPORTED, "four domain points"},
        {false, 0x58454853, 22, 3, OSVGPU_COMPILE_UNSUPPORTED, "out-of-range control-point operand"},
        {false, 0x4e475349, 7, 0x0707, OSVGPU_COMPILE_INVALID, "linkage mask"},
        {false, 0x4e475349, 8, 0x49534f43, OSVGPU_COMPILE_UNSUPPORTED, "different control-point semantic"},
        {true, 0x47534350, 6, 1, OSVGPU_COMPILE_INVALID, "duplicate factor linkage register"},
        {false, 0x4e475349, 2, 0xffffffff, OSVGPU_COMPILE_INVALID, "malformed semantic offset"},
    };
    for (unsigned i = 0; i < sizeof(mutations) / sizeof(mutations[0]); ++i) {
        struct vkd3d_shader_code bad = mutate(mutations[i].hull ? hs : ds,
            mutations[i].tag, mutations[i].word * 4, mutations[i].replacement);
        printf("reject %s\n", mutations[i].name);
        compile(fn, mutations[i].hull ? bad : hs, mutations[i].hull ? ds : bad,
            mutations[i].status);
        vkd3d_shader_free_shader_code(&bad);
    }

    free_program(&first.hull);
    free_program(&first.domain);
    free_program(&repeat.hull);
    free_program(&repeat.domain);
    free_program(&changed.hull);
    free_program(&changed.domain);
    FreeLibrary(dll);
    puts("tessellation pair passed");
    return 0;
}
