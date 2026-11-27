/* MIT. Exercise the resource-aware SM89 compiler export through the DLL. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "osvgpu/compiler.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #test); exit(1); \
} } while (0)

typedef int (*compile_fn)(const struct osvgpu_spirv_request *,
    const struct osvgpu_spirv_request *, struct osvgpu_spirv_graphics_resources *,
    char *, uint32_t);

static compile_fn compile;
static osvgpu_compiler_free_fn release_program;
static uint32_t vs[4096], fs[4096];

static struct osvgpu_spirv_request load(const char *path, uint32_t *words,
    uint32_t stage, const char *entry)
{
    FILE *file = fopen(path, "rb");
    CHECK(file);
    size_t count = fread(words, sizeof(*words), 4096, file);
    CHECK(count >= 5 && !ferror(file) && feof(file));
    fclose(file);
    return (struct osvgpu_spirv_request){
        sizeof(struct osvgpu_spirv_request), OSVGPU_SPIRV_ABI, stage, 89,
        (uint32_t)count, (uint32_t)strlen(entry), words, entry,
    };
}

static struct osvgpu_spirv_graphics_resources run(const struct osvgpu_spirv_request *vertex,
    const struct osvgpu_spirv_request *fragment, int expected)
{
    struct osvgpu_spirv_graphics_resources out = {.graphics = {
        .vertex = {.size = sizeof(out.graphics.vertex), .abi = OSVGPU_COMPILER_ABI},
        .fragment = {.size = sizeof(out.graphics.fragment), .abi = OSVGPU_COMPILER_ABI},
    }};
    char error[256] = {0};
    int status = compile(vertex, fragment, &out, error, sizeof(error));
    printf("graphics resource compiler status=%d %s\n", status, error);
    CHECK(status == expected);
    if (status) {
        CHECK(error[0] && !out.graphics.vertex.code && !out.graphics.fragment.code);
    } else {
        CHECK(!error[0] && out.graphics.vertex.code && out.graphics.fragment.code);
        CHECK(out.graphics.vertex.sm == 89 && out.graphics.fragment.sm == 89);
        CHECK(!out.graphics.vertex.local_bytes && !out.graphics.fragment.local_bytes);
        CHECK(out.graphics.fragment_inputs == 0);
    }
    return out;
}

static void check_range(const struct osvgpu_spirv_cbuf *slot,
    unsigned set, unsigned binding, unsigned offset, unsigned bytes, unsigned push)
{
    CHECK(slot->set == set && slot->binding == binding && slot->offset == offset &&
        slot->bytes == bytes && slot->push_constant == push);
}

static uint32_t *instruction(struct osvgpu_spirv_request req, unsigned op, unsigned ordinal)
{
    uint32_t *words = (uint32_t *)req.code;
    for (unsigned i = 5; i < req.dwords; i += words[i] >> 16)
        if ((words[i] & 65535) == op && !ordinal--) return words + i;
    CHECK(0);
    return NULL;
}

#include "duplicate-type.h"

static void reject(const struct osvgpu_spirv_request *vertex,
    const struct osvgpu_spirv_request *fragment, uint32_t *field, uint32_t value, int expected)
{
    uint32_t saved = *field;
    *field = value;
    run(vertex, fragment, expected);
    *field = saved;
}

static void check_loads(const struct osvgpu_compiled_program *program,
    const uint64_t expected[OSVGPU_SPIRV_GRAPHICS_CBUFS])
{
    uint64_t offsets[OSVGPU_SPIRV_GRAPHICS_CBUFS] = {0};
    const uint32_t *code = program->code;
    CHECK(program->code_bytes && program->code_bytes % 16 == 0);
    for (unsigned i = 0; i < program->code_bytes / 4; i += 4) {
        const unsigned opcode = code[i] & 0xfff;
        const unsigned operation = opcode & 0x1ff, form = opcode >> 9;
        /* CBUF reads may fold into the second/third operand of an ALU op. */
        if (opcode != 0xb82 && opcode != 0xab9 &&
            !((form == 3 || form == 5) && (operation == 0x021 || operation == 0x020 ||
                operation == 0x023 || operation == 0x010 || operation == 0x002)))
            continue;
        const unsigned slot = (code[i + 1] >> 22) & 31;
        const unsigned offset = (code[i + 1] >> 6) & 0xffff;
        CHECK(slot < OSVGPU_SPIRV_GRAPHICS_CBUFS && offset < 256 && offset % 4 == 0);
        CHECK(!(code[i + 2] & (1u << 27))); /* Bound, not bindless. */
        offsets[slot] |= UINT64_C(1) << (offset / 4);
        printf("bound read slot=%u offset=%u\n", slot, offset);
    }
    CHECK(!memcmp(offsets, expected, sizeof(offsets)));
}

static void check_inputs(const struct osvgpu_compiled_program *program)
{
    unsigned masks[16] = {0}, draw_ids = 0;
    const uint32_t *code = program->code;
    CHECK(program->code_bytes && program->code_bytes % 16 == 0);
    for (unsigned i = 0; i < program->code_bytes / 4; i += 4) {
        if ((code[i] & 0xfff) != 0x321) continue; /* ALD */
        const unsigned addr = (code[i + 1] >> 8) & 0x3ff;
        const unsigned components = ((code[i + 2] >> 10) & 3) + 1;
        printf("attribute read address=%x components=%u\n", addr, components);
        if (addr == 0x2fc || addr == 0x2f8) {
            CHECK(components == 1);
            draw_ids |= addr == 0x2fc ? OSVGPU_SPIRV_VERTEX_INDEX : OSVGPU_SPIRV_INSTANCE_INDEX;
        } else {
            CHECK(addr >= 0x080 && addr < 0x180 && addr % 4 == 0);
            unsigned slot = (addr - 0x080) / 16, component = addr % 16 / 4;
            masks[slot] |= ((1u << components) - 1) << component;
        }
    }
    CHECK(draw_ids == (OSVGPU_SPIRV_VERTEX_INDEX | OSVGPU_SPIRV_INSTANCE_INDEX));
    CHECK(!memcmp(masks, (unsigned[16]){3, 7, 15, 1, 15}, sizeof(masks)));
}

int main(void)
{
    HMODULE module = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(module);
    FARPROC export = GetProcAddress(module, "osvgpu_compiler_compile_spirv_graphics_resources");
    CHECK(export && export == GetProcAddress(module, MAKEINTRESOURCEA(9)));
    memcpy(&compile, &export, sizeof(compile));
    export = GetProcAddress(module, "osvgpu_compiler_free");
    memcpy(&release_program, &export, sizeof(release_program));
    CHECK(compile && release_program);

    struct osvgpu_spirv_request vertex = load("vertex.spv", vs, OSVGPU_SPIRV_VERTEX, "copyPosition");
    struct osvgpu_spirv_request fragment = load("uniform.spv", fs, OSVGPU_SPIRV_FRAGMENT, "shade");
    struct osvgpu_spirv_graphics_resources out = run(&vertex, &fragment, 0);
    CHECK(out.graphics.fragment.cb_mask == 1);
    check_range(&out.fragment.slot[0], 0, 0, 0, 16, 0);
    CHECK(!out.graphics.vertex.cb_mask && out.graphics.vertex_inputs == 1);
    check_loads(&out.graphics.fragment, (uint64_t[14]){15});
    release_program(&out.graphics.vertex);
    release_program(&out.graphics.fragment);

    fragment = load("graphics-resources.spv", fs, OSVGPU_SPIRV_FRAGMENT, "shade");
    out = run(&vertex, &fragment, 0);
    CHECK(out.graphics.fragment.cb_mask == 7);
    check_range(&out.fragment.slot[0], 3, 29, 16, 84, 0);
    check_range(&out.fragment.slot[1], 2, 29, 64, 16, 0);
    check_range(&out.fragment.slot[2], 0, 0, 112, 16, 1);
    CHECK(!out.fragment.slot[3].bytes && !out.vertex.slot[0].bytes);
    check_loads(&out.graphics.fragment,
        (uint64_t[14]){UINT64_C(0x1fffff) << 4, UINT64_C(15) << 16, UINT64_C(15) << 28});
    release_program(&out.graphics.vertex);
    release_program(&out.graphics.fragment);

    struct osvgpu_spirv_request push_only = fragment;
    push_only.entry = "pushOnly";
    push_only.entry_bytes = (uint32_t)strlen(push_only.entry);
    out = run(&vertex, &push_only, 0);
    CHECK(out.graphics.fragment.cb_mask == 1 && !out.fragment.slot[1].bytes);
    check_range(&out.fragment.slot[0], 0, 0, 112, 16, 1);
    check_loads(&out.graphics.fragment, (uint64_t[14]){UINT64_C(15) << 28});
    release_program(&out.graphics.vertex);
    release_program(&out.graphics.fragment);

    enum { TYPE_STRUCT = 30, CONSTANT = 43, ACCESS_CHAIN = 65,
        MEMBER_DECORATE = 72, ARRAY = 28, OFFSET = 35, ROW_MAJOR = 4 };
    const int invalid = OSVGPU_COMPILE_INVALID;
    enum { TYPE_MATRIX = 24, TYPE_VECTOR = 23 };
    uint32_t malformed[4096];
    struct osvgpu_spirv_request duplicate = duplicate_type(fragment, TYPE_MATRIX, 0,
        malformed, sizeof(malformed) / sizeof(malformed[0]));
    run(&vertex, &duplicate, invalid);
    uint32_t *member = instruction(fragment, MEMBER_DECORATE, 0);
    CHECK(member[3] == OFFSET);
    reject(&vertex, &fragment, &member[1], fs[3], invalid);
    reject(&vertex, &fragment, &member[2], UINT32_MAX, invalid);
    reject(&vertex, &fragment, &member[4], UINT32_MAX - 15, invalid);
    reject(&vertex, &fragment, &member[4], 20, invalid);
    reject(&vertex, &fragment, &member[4], 32, invalid);
    reject(&vertex, &fragment, &instruction(fragment, MEMBER_DECORATE, 2)[3],
        ROW_MAJOR, OSVGPU_COMPILE_UNSUPPORTED);
    reject(&vertex, &fragment, &instruction(fragment, MEMBER_DECORATE, 3)[4], 4, invalid);
    reject(&vertex, &fragment, &instruction(fragment, MEMBER_DECORATE, 5)[4], 256, invalid);
    reject(&vertex, &fragment, &instruction(fragment, CONSTANT, 2)[3], UINT32_MAX, invalid);
    reject(&vertex, &fragment, &instruction(fragment, ACCESS_CHAIN, 0)[4], fs[3], invalid);
    uint32_t *block = instruction(fragment, TYPE_STRUCT, 0);
    reject(&vertex, &fragment, block, (*block & ~65535u) | ARRAY, OSVGPU_COMPILE_UNSUPPORTED);
    vertex = load("graphics-inputs.spv", vs, OSVGPU_SPIRV_VERTEX, "draw");
    fragment = load("uniform.spv", fs, OSVGPU_SPIRV_FRAGMENT, "shade");
    out = run(&vertex, &fragment, 0);
    CHECK(out.graphics.vertex_inputs == 31 && !out.graphics.vertex_outputs);
    CHECK(out.graphics.vertex.cb_mask == (1u << OSVGPU_SPIRV_DRAW_CBUF));
    CHECK(out.vertex.draw_ids == (OSVGPU_SPIRV_VERTEX_INDEX | OSVGPU_SPIRV_INSTANCE_INDEX));
    CHECK(!out.vertex.slot[OSVGPU_SPIRV_DRAW_CBUF].bytes);
    CHECK(!memcmp(out.vertex.inputs, (struct osvgpu_spirv_input[16]){
        {2, OSVGPU_SPIRV_INPUT_FLOAT}, {3, OSVGPU_SPIRV_INPUT_FLOAT},
        {4, OSVGPU_SPIRV_INPUT_FLOAT}, {1, OSVGPU_SPIRV_INPUT_SINT},
        {4, OSVGPU_SPIRV_INPUT_UINT},
    }, sizeof(out.vertex.inputs)));
    check_loads(&out.graphics.vertex, (uint64_t[14]){[OSVGPU_SPIRV_DRAW_CBUF] = 3});
    check_inputs(&out.graphics.vertex);
    release_program(&out.graphics.vertex);
    release_program(&out.graphics.fragment);
    enum { DECORATE = 71, TYPE_INT = 21, COMPOSITE_EXTRACT = 81 };
    reject(&vertex, &fragment, &instruction(vertex, DECORATE, 5)[3],
        5 /* VertexId */, OSVGPU_COMPILE_UNSUPPORTED);
    for (unsigned i = 0; i < 2; i++) {
        duplicate = duplicate_type(vertex, TYPE_INT, i,
            malformed, sizeof(malformed) / sizeof(malformed[0]));
        run(&duplicate, &fragment, invalid);
    }
    for (unsigned i = 0; i < 4; i++) {
        duplicate = duplicate_type(vertex, TYPE_VECTOR, i,
            malformed, sizeof(malformed) / sizeof(malformed[0]));
        run(&duplicate, &fragment, invalid);
    }
    reject(&vertex, &fragment, &instruction(vertex, DECORATE, 1)[3], 0, invalid);
    reject(&vertex, &fragment, &instruction(vertex, TYPE_INT, 0)[2], 64,
        OSVGPU_COMPILE_UNSUPPORTED);
    reject(&vertex, &fragment, &instruction(vertex, COMPOSITE_EXTRACT, 0)[4], 2, invalid);
    return 0;
}
