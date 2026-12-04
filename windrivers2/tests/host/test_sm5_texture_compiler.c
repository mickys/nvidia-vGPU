/* SPDX-License-Identifier: MIT */
#include "shader-windows-test.h"

#define TEXTURE "--texture-t3-s5"
#define REJECT "--expect-bound-texture-unsupported"
#define DISABLED "--expect-unsupported"

typedef struct {
    char input[4096], code[4096], sph[4096];
} shader_files;

static void paths(shader_files *files, const char *dir, const char *name)
{
    shader_path(files->input, dir, name, "dxbc");
    shader_path(files->code, dir, name, "code");
    shader_path(files->sph, dir, name, "sph");
}

static void fxc(const char *profile, const char *entry, const char *output)
{
    char source[4096], target[4096];
    windows_path(source, ctest_path("tests/shaders/textured-draw.hlsl"));
    windows_path(target, output);
    const char *args[] = {required_env("SHADER_FXC"),
                          "/nologo", "/T", profile, "/E", entry, "/Fo", target, source, NULL};
    CHECKF(windows_command(args) == 0, "%s %s", profile, entry);
}

static void probe(shader_files *files, const char *option)
{
    probe_windows(required_env("SHADER_WINDOWS_LIBRARY"), files->input,
                  files->code, files->sph, option);
    if (strcmp(option, TEXTURE)) {
        CHECK(access(files->code, F_OK) == -1 && errno == ENOENT);
        CHECK(access(files->sph, F_OK) == -1 && errno == ENOENT);
    }
}

static void remove_shader(shader_files *files, int native)
{
    CHECK(unlink(files->input) == 0);
    if (native)
        CHECK(unlink(files->code) == 0 && unlink(files->sph) == 0);
}

static void compare(shader_files *a, shader_files *b)
{
    match_files(a->code, b->code);
    match_files(a->sph, b->sph);
}

static void baseline(const char *dir, shader_files *files, int supported)
{
    const char *dll = getenv("SHADER_BASELINE_LIBRARY");
    if (!dll || !*dll)
        return;
    shader_files reference;
    paths(&reference, dir, "baseline");
    probe_windows(dll, files->input, reference.code, reference.sph, supported ? TEXTURE : REJECT);
    if (supported) {
        compare(files, &reference);
        CHECK(unlink(reference.code) == 0 && unlink(reference.sph) == 0);
    }
}

static void disabled(const char *dir, shader_files *files)
{
    shader_files rejected;
    paths(&rejected, dir, "disabled");
    probe_windows(required_env("SHADER_WINDOWS_LIBRARY"), files->input,
                  rejected.code, rejected.sph, DISABLED);
}

static void implicit_sample(void)
{
    char dir[4096];
    scratch(dir);
    shader_files sm4, sm5;
    paths(&sm4, dir, "ps_4_0");
    paths(&sm5, dir, "ps_5_0");
    fxc("ps_4_0", "ps_main", sm4.input);
    fxc("ps_5_0", "ps_main", sm5.input);
    probe(&sm4, TEXTURE);
    probe(&sm5, TEXTURE);
    compare(&sm4, &sm5);
    baseline(dir, &sm5, 1);
    disabled(dir, &sm5);
    remove_shader(&sm4, 1);
    remove_shader(&sm5, 1);
    CHECK(rmdir(dir) == 0);
}

static void explicit_lod(const char *name, int constant, int zero, int check_disabled)
{
    char dir[4096];
    scratch(dir);
    shader_files files;
    paths(&files, dir, name);
    fxc("ps_5_0", name, files.input);
    probe(&files, TEXTURE);
    baseline(dir, &files, 1);
    size_t bytes;
    char *code = ctest_read_file(files.code, &bytes);
    CHECK(bytes % 16 == 0);
    unsigned samples = 0;
    int handle = 0, lod = 0;
    for (size_t i = 0; i < bytes; i += 16) {
        uint32_t op = shader_word(code + i) & 0xfff;
        uint32_t b = shader_word(code + i + 4), c = shader_word(code + i + 8);
        if (op == 0x361) {
            unsigned mode = (c >> 23) & 7;
            CHECK(b >> 27 == 5 && (mode == 3 || (zero && mode == 1)));
            ++samples;
        }
        if (op == 0x802) {
            handle |= b == 0x01500083;
            lod |= b == 0x3fc00000;
        }
    }
    CHECK(samples == 1 && handle && (!constant || lod));
    free(code);
    if (check_disabled)
        disabled(dir, &files);
    remove_shader(&files, 1);
    CHECK(rmdir(dir) == 0);
}

static void ps_lod_constant(void) { explicit_lod("ps_lod_constant", 1, 0, 0); }
static void ps_lod_input(void) { explicit_lod("ps_lod_input", 0, 0, 1); }
static void ps_lod_temp(void) { explicit_lod("ps_lod_temp", 0, 0, 0); }
static void ps_lod_zero(void) { explicit_lod("ps_lod_zero", 0, 1, 0); }

static void unsupported(const char *entry)
{
    char dir[4096];
    scratch(dir);
    shader_files files;
    paths(&files, dir, entry);
    fxc("ps_5_0", entry, files.input);
    probe(&files, REJECT);
    remove_shader(&files, 0);
    CHECK(rmdir(dir) == 0);
}

#define REJECT_CASE(name) static void name(void) { unsupported(#name); }
REJECT_CASE(ps_lod_offset)
REJECT_CASE(ps_lod_array)
REJECT_CASE(ps_bias)
REJECT_CASE(ps_load)
REJECT_CASE(ps_cmp)
REJECT_CASE(ps_grad_offset)
REJECT_CASE(ps_grad_array)

enum value_kind { UNKNOWN, IMMEDIATE, INPUT, SCALED_INPUT };
typedef struct {
    enum value_kind kind;
    uint32_t value, scale;
} register_value;

static void explicit_gradients(const char *entry, const register_value expected[4],
                               int check_disabled)
{
    char dir[4096];
    scratch(dir);
    shader_files files;
    paths(&files, dir, entry);
    fxc("ps_5_0", entry, files.input);
    probe(&files, TEXTURE);
    size_t bytes;
    char *code = ctest_read_file(files.code, &bytes);
    CHECK(bytes % 16 == 0);
    register_value registers[256] = {0};
    unsigned samples = 0;
    for (size_t i = 0; i < bytes; i += 16) {
        uint32_t a = shader_word(code + i), b = shader_word(code + i + 4),
                 c = shader_word(code + i + 8);
        unsigned dst = (a >> 16) & 255, src = a >> 24;
        switch (a & 0xfff) {
        case 0x802: registers[dst] = (register_value){IMMEDIATE, b, 0}; break;
        case 0x202: registers[dst] = registers[b & 255]; break;
        case 0x220:
            if ((c & 255) == 255)
                registers[dst] = registers[src].kind == IMMEDIATE
                    ? (register_value){INPUT, registers[src].value, 0} : (register_value){0};
            break;
        case 0x326: registers[dst] = (register_value){IMMEDIATE, c & 255, 0}; break;
        case 0x820:
            registers[dst] = registers[src].kind == INPUT
                ? (register_value){SCALED_INPUT, registers[src].value, b} : (register_value){0};
            break;
        case 0x36d: {
            unsigned grad = b & 255;
            CHECK(b >> 27 == 5 && !(c & (1u << 12)));
            CHECK(registers[src].kind == IMMEDIATE && registers[src].value == 0x01500083);
            CHECK(grad <= 252);
            for (unsigned j = 0; j < 4; ++j) {
                register_value actual = registers[grad + j];
                CHECKF(actual.kind == expected[j].kind && actual.value == expected[j].value &&
                       actual.scale == expected[j].scale, "%s TXD source %u", entry, j);
            }
            ++samples;
            break;
        }
        }
    }
    CHECK(samples == 1);
    free(code);
    baseline(dir, &files, 0);
    if (check_disabled)
        disabled(dir, &files);
    remove_shader(&files, 1);
    CHECK(rmdir(dir) == 0);
}

#define IMM(v) {IMMEDIATE, v, 0}
#define IN(v) {INPUT, v, 0}
#define MUL(v) {SCALED_INPUT, v, 0x40000000}

static void ps_grad(void)
{
    explicit_gradients("ps_grad", (register_value[]){IMM(0x3e000000), IMM(0x3f000000),
                                                    IMM(0x3e800000), IMM(0x3f400000)}, 0);
}
static void ps_grad_input(void)
{
    explicit_gradients("ps_grad_input", (register_value[]){IN(0x25), IN(0x27), IN(0x24), IN(0x26)}, 1);
}
static void ps_grad_mixed(void)
{
    explicit_gradients("ps_grad_mixed", (register_value[]){MUL(0x22), IMM(0x3f000000),
                                                          MUL(0x23), IMM(0x3f400000)}, 0);
}
static void ps_grad_mixed_reverse(void)
{
    explicit_gradients("ps_grad_mixed_reverse", (register_value[]){IMM(0x3e000000), IN(0x22),
                                                                  IMM(0x3e800000), IN(0x23)}, 0);
}

static void mutate(const char *entry, unsigned opcode, unsigned length, unsigned token, uint32_t mask)
{
    char dir[4096];
    scratch(dir);
    shader_files files;
    paths(&files, dir, entry);
    fxc("ps_5_0", entry, files.input);
    shader_blob blob = read_dxbc(files.input);
    shader_blob program = find_section(blob, "SHEX", NULL);
    CHECK(program.bytes % 4 == 0 && program.bytes >= 8);
    CHECK(shader_word(program.data + 4) <= program.bytes / 4);
    int found = 0;
    for (size_t i = 2, count = shader_word(program.data + 4); i < count;) {
        unsigned char *p = program.data + 4 * i;
        uint32_t instruction = shader_word(p);
        unsigned words = (instruction >> 24) & 127;
        if ((instruction & 0x7ff) == 0x35) {
            CHECK(count - i >= 2);
            words = shader_word(p + 4);
        }
        CHECK(words && words <= count - i);
        if ((instruction & 0x7ff) == opcode) {
            CHECK((instruction >> 31) && words == length && token < words);
            for (unsigned j = 0; j < 4; ++j)
                p[token * 4 + j] ^= (unsigned char)(mask >> (8 * j));
            found = 1;
            break;
        }
        i += words;
    }
    CHECK(found);
    save_blob(files.input, blob.data, blob.bytes);
    free(blob.data);
    probe(&files, REJECT);
    remove_shader(&files, 0);
    CHECK(rmdir(dir) == 0);
}

#define MUTATIONS(X) \
    X(sample_control, "sample-control", "ps_main", 0x45, 11, 0, 1u << 13) \
    X(sample_dimension, "sample-dimension", "ps_main", 0x45, 11, 1, 1u << 6) \
    X(sample_sampler_index, "sample-sampler-index", "ps_main", 0x45, 11, 9, 1u << 22) \
    X(lod_control, "lod-control", "ps_lod_input", 0x48, 13, 0, 1u << 13) \
    X(lod_dimension, "lod-dimension", "ps_lod_input", 0x48, 13, 1, 1u << 6) \
    X(lod_sampler_index, "lod-sampler-index", "ps_lod_input", 0x48, 13, 9, 1u << 22) \
    X(lod_relative_index, "lod-relative-index", "ps_lod_input", 0x48, 13, 11, 1u << 22) \
    X(lod_operand_modifier, "lod-operand-modifier", "ps_lod_input", 0x48, 13, 11, 1u << 31) \
    X(lod_swizzle, "lod-swizzle", "ps_lod_input", 0x48, 13, 11, 1u << 2) \
    X(grad_control, "grad-control", "ps_grad", 0x49, 21, 0, 1u << 13) \
    X(grad_dimension, "grad-dimension", "ps_grad", 0x49, 21, 1, 1u << 6) \
    X(grad_relative, "grad-relative", "ps_grad_input", 0x49, 15, 11, 1u << 22) \
    X(grad_modifier, "grad-modifier", "ps_grad_input", 0x49, 15, 13, 1u << 31) \
    X(grad_select_one, "grad-select-one", "ps_grad_input", 0x49, 15, 11, 3u << 2) \
    X(grad_resource_operand, "grad-resource-operand", "ps_grad_input", 0x49, 15, 13, 6u << 12) \
    X(grad_truncated_immediate, "grad-truncated-immediate", "ps_grad_input", 0x49, 15, 13, 0x00101fb6 ^ 0x00004002) \
    X(grad_scalar_immediate, "grad-scalar-immediate", "ps_grad", 0x49, 21, 16, 3) \
    X(grad_extra_words, "grad-extra-words", "ps_grad", 0x49, 21, 16, 0x00004002 ^ 0x00100006)

#define DEFINE_MUTANT(fn, name, entry, opcode, length, token, mask) \
    static void fn(void) { mutate(entry, opcode, length, token, mask); }
MUTATIONS(DEFINE_MUTANT)
#define MUTANT_CASE(fn, name, ...) {name, fn, 0},

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        CASE(implicit_sample), CASE(ps_lod_constant), CASE(ps_lod_input),
        CASE(ps_lod_temp), CASE(ps_lod_zero), CASE(ps_lod_offset), CASE(ps_lod_array),
        CASE(ps_bias), CASE(ps_load), CASE(ps_cmp), CASE(ps_grad_offset), CASE(ps_grad_array),
        CASE(ps_grad), CASE(ps_grad_input), CASE(ps_grad_mixed), CASE(ps_grad_mixed_reverse),
        MUTATIONS(MUTANT_CASE)
    };
    return windows_suite("check_sm5_texture_compiler", cases, COUNT(cases), argc, argv);
}
