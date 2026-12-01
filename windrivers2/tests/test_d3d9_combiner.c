// SPDX-License-Identifier: MIT
// The Shader Model 4 tokens of the Direct3D 9 stage 0 combiner
// (src/um/osvgpu_d3d9_combiner.h). Each shader is run by a small interpreter of
// the few instructions it uses and compared with the operations' published
// formulas, written out again here: every operation, every covered argument and
// modifier in each place, with random colours.
//
// On Windows, with the shader compiler DLL named on the command line, every
// pixel shader of that walk and the pass-through vertex shaders are compiled
// too.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../src/um/osvgpu_d3d9_combiner.h"
#ifdef _WIN32
#include <windows.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#endif

typedef struct vec4 {
    float c[4];
} vec4;

struct inputs {
    vec4 diffuse, coord, factor, texel, specular;
};

static unsigned failures;

/* ---- the interpreter ---- */

static vec4 read_operand(const uint32_t **at, const vec4 *temps, const vec4 *input)
{
    const uint32_t token = *(*at)++;
    vec4 out;
    if (token == OSVGPU_D3D9_IMMEDIATE) {
        memcpy(out.c, *at, sizeof(out.c));
        *at += 4;
        return out;
    }
    const uint32_t index = *(*at)++;
    const unsigned type = (token >> 12) & 0xffu, mode = (token >> 2) & 3u;
    const vec4 *from = type == 0 ? temps + index : input + index;
    if (mode != 1 || (type != 0 && type != 1)) {
        printf("unexpected source operand %08x\n", token);
        exit(1);
    }
    for (unsigned i = 0; i < 4; ++i)
        out.c[i] = from->c[(token >> (4 + 2 * i)) & 3u];
    return out;
}

static vec4 run_shader(const uint32_t *code, unsigned dwords, const struct inputs *in)
{
    vec4 temps[8], input[6], output = {{-1, -1, -1, -1}};
    memset(temps, 0x7f, sizeof(temps)); /* a read before a write shows up */
    memset(input, 0, sizeof(input));
    input[1] = in->diffuse;
    input[2] = in->coord;
    input[3] = in->factor;
    input[4] = in->specular;
    if (dwords < 2 || code[1] != dwords || code[0] != 0x40u) {
        printf("bad header\n");
        exit(1);
    }
    unsigned at = 2;
    while (at < dwords) {
        const uint32_t token = code[at];
        const unsigned opcode = token & 0x7ffu, length = (token >> 24) & 0x7fu;
        const int saturate = (token & OSVGPU_D3D9_SATURATE) != 0;
        if (!length || at + length > dwords) {
            printf("bad instruction length at %u\n", at);
            exit(1);
        }
        const uint32_t *operand = code + at + 1, *end = code + at + length;
        at += length;
        if (opcode == 0x3e) break; /* ret */
        if (opcode == 0x5a || opcode == 0x58 || opcode == 0x62 || opcode == 0x65 ||
            opcode == 0x68)
            continue; /* declarations */
        const uint32_t dest = *operand++, dest_index = *operand++;
        const unsigned dest_type = (dest >> 12) & 0xffu, mask = (dest >> 4) & 0xfu;
        vec4 result;
        if (opcode == 0x45) { /* sample */
            result = in->texel;
        } else {
            const vec4 a = read_operand(&operand, temps, input);
            vec4 b = {{0}}, c = {{0}};
            if (opcode != OSVGPU_D3D9_OP_MOV)
                b = read_operand(&operand, temps, input);
            if (opcode == OSVGPU_D3D9_OP_MAD)
                c = read_operand(&operand, temps, input);
            if (operand != end) {
                printf("operands do not fill the instruction, opcode %x\n", opcode);
                exit(1);
            }
            for (unsigned i = 0; i < 4; ++i) {
                if (opcode == OSVGPU_D3D9_OP_MOV) result.c[i] = a.c[i];
                else if (opcode == OSVGPU_D3D9_OP_ADD) result.c[i] = a.c[i] + b.c[i];
                else if (opcode == OSVGPU_D3D9_OP_MUL) result.c[i] = a.c[i] * b.c[i];
                else if (opcode == OSVGPU_D3D9_OP_MAD)
                    result.c[i] = a.c[i] * b.c[i] + c.c[i];
                else if (opcode == OSVGPU_D3D9_OP_DP3)
                    result.c[i] = a.c[0] * b.c[0] + a.c[1] * b.c[1] + a.c[2] * b.c[2];
                else {
                    printf("unexpected opcode %x\n", opcode);
                    exit(1);
                }
            }
        }
        vec4 *to = dest_type == 0 ? temps + dest_index : &output;
        for (unsigned i = 0; i < 4; ++i)
            if (mask & (1u << i)) {
                float value = result.c[i];
                if (saturate) value = value < 0 ? 0 : value > 1 ? 1 : value;
                to->c[i] = value;
            }
    }
    return output;
}

/* ---- the formulas, again ---- */

static vec4 argument(uint8_t arg, const struct inputs *in, int alpha_one)
{
    vec4 value;
    switch (arg & 0xf) {
    case 2:
        value = in->texel;
        if (alpha_one) value.c[3] = 1;
        break;
    case 3: value = in->factor; break;
    case 4: value = in->specular; break; /* D3DTA_SPECULAR (card #268) */
    default: value = in->diffuse; break; /* diffuse, and current at stage 0 */
    }
    if (arg & 0x20) { /* alpha replicate */
        const float a = value.c[3];
        for (unsigned i = 0; i < 4; ++i) value.c[i] = a;
    }
    if (arg & 0x10) /* complement */
        for (unsigned i = 0; i < 4; ++i) value.c[i] = 1 - value.c[i];
    return value;
}

static float operation(unsigned op, unsigned i, vec4 a0, vec4 a1, vec4 a2,
                       const struct inputs *in, int alpha_one)
{
    const float x = a1.c[i], y = a2.c[i], z = a0.c[i];
    const float diffuse = in->diffuse.c[3], factor = in->factor.c[3];
    const float texture = alpha_one ? 1 : in->texel.c[3];
    switch (op) {
    case 2: return x;
    case 3: return y;
    case 4: return x * y;
    case 5: return 2 * x * y;
    case 6: return 4 * x * y;
    case 7: return x + y;
    case 8: return x + y - 0.5f;
    case 9: return 2 * (x + y - 0.5f);
    case 10: return x - y;
    case 11: return x + y - x * y;
    case 12: return x * diffuse + y * (1 - diffuse);
    case 13: return x * texture + y * (1 - texture);
    case 14: return x * factor + y * (1 - factor);
    case 15: return x + y * (1 - texture);
    case 16: return x * diffuse + y * (1 - diffuse); /* current */
    case 18: return x + a1.c[3] * y;
    case 19: return x * y + a1.c[3];
    case 20: return (1 - a1.c[3]) * y + x;
    case 21: return (1 - x) * y + a1.c[3];
    case 24:
        return 4 * ((a1.c[0] - 0.5f) * (a2.c[0] - 0.5f) +
                    (a1.c[1] - 0.5f) * (a2.c[1] - 0.5f) +
                    (a1.c[2] - 0.5f) * (a2.c[2] - 0.5f));
    case 25: return z + x * y;
    case 26: return z * x + (1 - z) * y;
    default:
        printf("no formula for %u\n", op);
        exit(1);
    }
}

static vec4 expected(const osvgpu_d3d9_combiner *key, const struct inputs *in, int alpha_one)
{
    vec4 out;
    const vec4 c0 = argument(key->color_arg[0], in, alpha_one);
    const vec4 c1 = argument(key->color_arg[1], in, alpha_one);
    const vec4 c2 = argument(key->color_arg[2], in, alpha_one);
    for (unsigned i = 0; i < 3; ++i)
        out.c[i] = operation(key->color_op, i, c0, c1, c2, in, alpha_one);
    if (key->color_op == 24) {
        out.c[3] = out.c[0];
    } else if (key->alpha_op == 1) {
        out.c[3] = in->diffuse.c[3];
    } else {
        out.c[3] = operation(key->alpha_op, 3, argument(key->alpha_arg[0], in, alpha_one),
            argument(key->alpha_arg[1], in, alpha_one),
            argument(key->alpha_arg[2], in, alpha_one), in, alpha_one);
    }
    for (unsigned i = 0; i < 4; ++i)
        out.c[i] = out.c[i] < 0 ? 0 : out.c[i] > 1 ? 1 : out.c[i];
    return out;
}

/* ---- the inputs ---- */

/* The diffuse colour, the coordinate and the specular colour are interpolated;
 * the texture factor and the alpha test's values are flat. The alpha test reads
 * the last declared input. */
static void check_inputs(const osvgpu_d3d9_combiner *key)
{
    uint32_t code[OSVGPU_D3D9_COMBINER_TOKENS];
    unsigned test_dwords;
    const uint32_t *test = osvgpu_d3d9_combiner_alpha_test(key, &test_dwords);
    /* v4 is declared where the shader adds the specular colour or reads it:
     * worked out here from the key, not asked of the header. */
    unsigned second = key->specular;
    for (unsigned i = 0; i < 3; ++i)
        second |= ((osvgpu_d3d9_op_arguments(key->color_op) & (1u << i)) &&
                   (key->color_arg[i] & 0xfu) == 4u) ||
                  (key->alpha_op != 1 &&
                   (osvgpu_d3d9_op_arguments(key->alpha_op) & (1u << i)) &&
                   (key->alpha_arg[i] & 0xfu) == 4u);
    for (unsigned tested = 0; tested < 2; ++tested) {
        const unsigned dwords = osvgpu_d3d9_combiner_ps(key, 0,
            tested ? test : NULL, tested ? test_dwords : 0, code);
        unsigned declared = 0;
        for (unsigned at = 2; at < dwords; at += (code[at] >> 24) & 0x7fu) {
            if ((code[at] & 0x7ffu) != 0x62u) continue;
            const unsigned reg = code[at + 2], mode = (code[at] >> 11) & 0xfu;
            const unsigned linear = reg < 3u || (reg == 4u && second);
            if (reg != ++declared || mode != (linear ? 2u : 1u)) {
                printf("input %u declared %u with mode %u (specular %u)\n", reg,
                       declared, mode, second);
                ++failures;
            }
        }
        const unsigned want = 3u + second + tested;
        if (declared != want) {
            printf("%u inputs declared, want %u\n", declared, want);
            ++failures;
        }
    }
    unsigned reads = 0;
    for (unsigned i = 0; i + 1 < test_dwords; ++i) {
        /* An input as source, one component selected. */
        if ((test[i] & 0xffffffcfu) != 0x0010100au) continue;
        ++reads;
        if (test[i + 1] != 4u + second) {
            printf("the alpha test reads v%u (specular %u)\n", test[i + 1],
                   second);
            ++failures;
        }
    }
    if (reads < 4) {
        printf("the alpha test's inputs were not found\n");
        ++failures;
    }
}

/* ---- the walk ---- */

static float random_unit(void)
{
    static uint32_t state = 12345;
    state = state * 1103515245u + 12345u;
    return ((state >> 8) & 255u) / 255.0f;
}
static vec4 random_color(void)
{
    vec4 v;
    for (unsigned i = 0; i < 4; ++i) v.c[i] = random_unit();
    return v;
}

#ifdef _WIN32
static osvgpu_compiler_compile_fn compile;
static osvgpu_compiler_free_fn free_program;
static unsigned compiled_count, dropped_samples;

static void compile_shader(UINT stage, const uint32_t *code, unsigned dwords,
                           UINT inputs, UINT outputs, UINT samplers)
{
    static const struct osvgpu_compiler_signature
        attributes[] = {{0, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf},
                        {0, 5, 0xf}},
        vs_out[] = {{1, 0, 0xf}, {0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf},
                    {0, 5, 0xf}},
        ps_in[] = {{0, 1, 0xf}, {0, 2, 0xf}, {0, 3, 0xf}, {0, 4, 0xf}, {0, 5, 0xf}},
        ps_out[] = {{0, 0, 0xf}};
    const int vertex = stage == OSVGPU_SHADER_VERTEX;
    const struct osvgpu_compile_request request = {
        .size = sizeof(request), .abi = OSVGPU_COMPILER_ABI, .stage = stage, .sm = 89,
        .dwords = dwords, .code = code,
        .inputs = vertex ? attributes : ps_in, .input_count = inputs,
        .outputs = vertex ? vs_out : ps_out, .output_count = outputs,
        .flags = OSVGPU_COMPILE_BOUND_CBUFS | OSVGPU_COMPILE_BOUND_TEXTURES |
            OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID | OSVGPU_COMPILE_BUFFER_LOADS,
    };
    struct osvgpu_compiled_program program = {
        .size = sizeof(program), .abi = OSVGPU_COMPILER_ABI};
    char error[256] = {0};
    const int result = compile(&request, &program, error, sizeof(error));
    /* What the driver accepts: the sample is dropped where the result does not
     * depend on the texel, and nothing else may be bound. */
    if (result || !program.code || !program.gprs || program.gprs > 255 ||
        program.local_bytes || program.cb_mask || (program.sampler_mask & ~samplers) ||
        (program.srv_mask[0] & ~samplers) || program.srv_mask[1] ||
        program.srv_mask[2] || program.srv_mask[3]) {
        printf("compile failed: %d %s (samplers %u, mask %u %u)\n", result, error,
               samplers, program.sampler_mask, program.srv_mask[0]);
        ++failures;
    } else {
        ++compiled_count;
        if (program.sampler_mask != samplers) ++dropped_samples;
    }
    free_program(&program);
}
#endif

static unsigned checked;

static void check_one(const osvgpu_d3d9_combiner *key)
{
    for (int alpha_one = 0; alpha_one < 2; ++alpha_one) {
        uint32_t code[OSVGPU_D3D9_COMBINER_TOKENS + 1];
        code[OSVGPU_D3D9_COMBINER_TOKENS] = 0xfeedfaceu;
        const unsigned dwords =
            osvgpu_d3d9_combiner_ps(key, alpha_one, NULL, 0, code);
        if (dwords > OSVGPU_D3D9_COMBINER_TOKENS ||
            code[OSVGPU_D3D9_COMBINER_TOKENS] != 0xfeedfaceu) {
            printf("shader too long\n");
            exit(1);
        }
        for (unsigned round = 0; round < 8; ++round) {
            const struct inputs in = {random_color(), random_color(), random_color(),
                                      random_color(), random_color()};
            const vec4 got = run_shader(code, dwords, &in);
            vec4 want = expected(key, &in, alpha_one);
            /* The specular colour is added to the stage's clamped colour. */
            for (unsigned i = 0; key->specular && i < 3; ++i)
                want.c[i] = fminf(want.c[i] + in.specular.c[i], 1.0f);
            for (unsigned i = 0; i < 4; ++i)
                if (!(fabsf(got.c[i] - want.c[i]) < 1.0f / 1024)) {
                    printf("op %u/%u args %02x %02x %02x / %02x %02x %02x one %d "
                           "specular %u channel %u got %f want %f\n", key->color_op,
                           key->alpha_op, key->color_arg[0], key->color_arg[1],
                           key->color_arg[2], key->alpha_arg[0], key->alpha_arg[1],
                           key->alpha_arg[2], alpha_one, key->specular, i, got.c[i],
                           want.c[i]);
                    ++failures;
                    return;
                }
        }
        ++checked;
#ifdef _WIN32
        if (compile) {
            unsigned test_dwords;
            const uint32_t *test = osvgpu_d3d9_combiner_alpha_test(key, &test_dwords);
            const UINT samplers = osvgpu_d3d9_combiner_reads(key, OSVGPU_D3D9_TA_TEXTURE);
            const unsigned second = osvgpu_d3d9_combiner_takes_specular(key);
            compile_shader(OSVGPU_SHADER_PIXEL, code, dwords, 3u + second, 1,
                           samplers);
            /* And as the driver builds it for a draw with the alpha test. */
            const unsigned tested = osvgpu_d3d9_combiner_ps(key, alpha_one, test,
                test_dwords, code);
            compile_shader(OSVGPU_SHADER_PIXEL, code, tested, 4u + second, 1,
                           samplers);
        }
#endif
        if (!osvgpu_d3d9_combiner_reads(key, OSVGPU_D3D9_TA_TEXTURE)) break;
    }
}

/* Every shader of the walk, without and with the specular colour. */
static void check(const osvgpu_d3d9_combiner *key)
{
    check_one(key);
    check_inputs(key);
    osvgpu_d3d9_combiner added = *key;
    added.specular = 1;
    check_one(&added);
    check_inputs(&added);
}

#define EXPECT(condition) do { if (!(condition)) { \
    printf("line %d: %s\n", __LINE__, #condition); ++failures; } } while (0)

static void check_make(void)
{
    const uint32_t plain[3] = {1, 2, 0}, specular[3] = {1, 4, 0}, temp[3] = {1, 5, 0};
    const uint32_t constant[3] = {1, 6, 0}, high[3] = {1, 0x40, 0};
    const uint32_t unread_specular[3] = {4, 2, 4};
    osvgpu_d3d9_combiner key, other;
    EXPECT(osvgpu_d3d9_combiner_make(7, plain, 4, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(1, plain, 4, plain, &key)); /* disabled */
    EXPECT(!osvgpu_d3d9_combiner_make(17, plain, 4, plain, &key)); /* premodulate */
    EXPECT(!osvgpu_d3d9_combiner_make(22, plain, 4, plain, &key)); /* bump */
    EXPECT(!osvgpu_d3d9_combiner_make(23, plain, 4, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(27, plain, 4, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, plain, 24, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, plain, 18, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, plain, 0, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, specular, 4, plain, &key));
    /* D3DTA_SPECULAR is covered only where the caller says the draw has it
     * (card #268); the temporary and the stage constant stay out. */
    EXPECT(osvgpu_d3d9_combiner_make_from(7, specular, 4, plain, 4, &key));
    EXPECT(osvgpu_d3d9_combiner_reads(&key, OSVGPU_D3D9_TA_SPECULAR) &&
           osvgpu_d3d9_combiner_takes_specular(&key) && !key.specular);
    /* SELECTARG2 does not read argument 1, where specular is named. */
    EXPECT(osvgpu_d3d9_combiner_make_from(4, plain, 3, specular, 4, &key));
    EXPECT(!osvgpu_d3d9_combiner_takes_specular(&key));
    EXPECT(!osvgpu_d3d9_combiner_make_from(7, temp, 4, plain, 4, &key));
    EXPECT(!osvgpu_d3d9_combiner_make_from(7, constant, 4, plain, 4, &key));
    EXPECT(!osvgpu_d3d9_combiner_make_from(7, specular, 4, plain, 3, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, temp, 4, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, constant, 4, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, high, 4, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_make(7, plain, 4, specular, &key));
    /* What no operation reads does not matter, and does not split the key. */
    EXPECT(osvgpu_d3d9_combiner_make(2, unread_specular, 1, specular, &key));
    const uint32_t only_first[3] = {0, 2, 0};
    EXPECT(osvgpu_d3d9_combiner_make(2, only_first, 1, plain, &other));
    EXPECT(!memcmp(&key, &other, sizeof(key)));
    EXPECT(key.color_arg[0] == 0 && key.color_arg[1] == 2 && key.color_arg[2] == 0 &&
           key.alpha_op == 1 && key.alpha_arg[1] == 0);
    /* DOTPRODUCT3 writes alpha: the alpha operation is not read. */
    EXPECT(osvgpu_d3d9_combiner_make(24, plain, 24, specular, &key));
    EXPECT(key.alpha_op == 1);
    /* What a stage reads. */
    const uint32_t factor[3] = {1, 3, 3};
    EXPECT(osvgpu_d3d9_combiner_make(4, factor, 1, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_reads(&key, 2) && osvgpu_d3d9_combiner_reads(&key, 3));
    EXPECT(osvgpu_d3d9_combiner_make(13, factor, 1, plain, &key));
    EXPECT(osvgpu_d3d9_combiner_reads(&key, 2));
    EXPECT(osvgpu_d3d9_combiner_make(4, factor, 15, factor, &key));
    EXPECT(osvgpu_d3d9_combiner_reads(&key, 2));
    EXPECT(osvgpu_d3d9_combiner_make(4, factor, 1, plain, &key));
    EXPECT(!osvgpu_d3d9_combiner_reads(&key, 2));
}

/* ---- the key of a draw that adds the specular colour ---- */

static unsigned specular_choices;

/* The shader of the key made for these states, against one pixel: the product
 * of what taken names (bit 0 the diffuse, bit 1 the texel), colour and alpha
 * each, with the specular colour added to the colour. */
static void check_choice(int sampled, uint32_t color_op, const uint32_t color[3],
    uint32_t alpha_op, const uint32_t alpha[3], unsigned color_taken,
    unsigned alpha_taken)
{
    osvgpu_d3d9_combiner key;
    memset(&key, 0x5a, sizeof(key)); /* a stage off the combiner path has none */
    osvgpu_d3d9_specular_combiner(0, sampled, color_op, color, alpha_op, alpha, &key);
    uint32_t code[OSVGPU_D3D9_COMBINER_TOKENS];
    const unsigned dwords = osvgpu_d3d9_combiner_ps(&key, 0, NULL, 0, code);
    EXPECT(osvgpu_d3d9_combiner_reads(&key, OSVGPU_D3D9_TA_TEXTURE) == sampled);
    for (unsigned round = 0; round < 8; ++round) {
        const struct inputs in = {random_color(), random_color(), random_color(),
                                  random_color(), random_color()};
        const vec4 got = run_shader(code, dwords, &in);
        for (unsigned i = 0; i < 4; ++i) {
            const unsigned taken = i < 3 ? color_taken : alpha_taken;
            float want = ((taken & 1u) ? in.diffuse.c[i] : 1.0f) *
                         ((taken & 2u) ? in.texel.c[i] : 1.0f);
            if (i < 3) want = fminf(want + in.specular.c[i], 1.0f);
            if (!(fabsf(got.c[i] - want) < 1.0f / 1024)) {
                printf("specular on %u(%u %u)/%u(%u %u) sampled %d channel %u got %f "
                       "want %f\n", color_op, color[1], color[2], alpha_op, alpha[1],
                       alpha[2], sampled, i, got.c[i], want);
                ++failures;
                return;
            }
        }
    }
    ++specular_choices;
}

static void check_specular_choice(void)
{
    /* D3DTA_DIFFUSE, CURRENT and TEXTURE, and what each takes. */
    static const unsigned takes[3] = {1, 1, 2};
    struct product {
        uint32_t op, arg[3];
        unsigned taken;
    } products[32];
    unsigned count = 0;
    for (uint32_t a = 0; a < 3; ++a) {
        /* The argument that is not read holds another source. */
        products[count++] = (struct product){2, {0, a, (a + 1) % 3}, takes[a]};
        products[count++] = (struct product){3, {0, (a + 1) % 3, a}, takes[a]};
        for (uint32_t b = 0; b < 3; ++b)
            if (takes[a] != takes[b]) /* a square is not a product */
                products[count++] = (struct product){4, {0, a, b},
                                                     takes[a] | takes[b]};
    }
    for (unsigned c = 0; c < count; ++c) {
        const struct product *color = &products[c];
        /* With the alpha operation disabled the diffuse alpha stays. */
        check_choice((color->taken & 2u) != 0, color->op, color->arg, 1,
                     color->arg, color->taken, 1);
        for (unsigned a = 0; a < count; ++a) {
            const struct product *alpha = &products[a];
            check_choice(((color->taken | alpha->taken) & 2u) != 0, color->op,
                         color->arg, alpha->op, alpha->arg, color->taken,
                         alpha->taken);
        }
    }
    /* What samples nothing here though its states ask for more: a disabled
     * stage, a product of a texture that is not bound, a covered combiner that
     * reads one and a stage that is not covered. The diffuse colour is under
     * the specular one. */
    static const uint32_t texture[3] = {0, 2, 0}, factor[3] = {0, 3, 3},
        specular[3] = {0, 4, 4};
    check_choice(0, 1, texture, 1, texture, 1, 1);
    check_choice(0, 1, factor, 4, factor, 1, 1);
    check_choice(0, 4, texture, 4, texture, 1, 1);
    check_choice(0, 7, texture, 2, factor, 1, 1);
    check_choice(0, 2, specular, 2, specular, 1, 1);
    /* A stage on the combiner path keeps its key, whatever the states say. */
    osvgpu_d3d9_combiner made, key;
    EXPECT(osvgpu_d3d9_combiner_make(7, factor, 1, factor, &made));
    key = made;
    osvgpu_d3d9_specular_combiner(1, 0, 4, texture, 4, texture, &key);
    made.specular = 1;
    EXPECT(!memcmp(&key, &made, sizeof(key)));
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    if (argc == 2) {
        HMODULE module = LoadLibraryA(argv[1]);
        if (!module) {
            printf("cannot load %s: %lu\n", argv[1], GetLastError());
            return 2;
        }
        FARPROC a = GetProcAddress(module, "osvgpu_compiler_compile");
        FARPROC b = GetProcAddress(module, "osvgpu_compiler_free");
        if (!a || !b) return 2;
        memcpy(&compile, &a, sizeof(compile));
        memcpy(&free_program, &b, sizeof(free_program));
        for (UINT attributes = 4; attributes <= 6; ++attributes) {
            uint32_t code[OSVGPU_D3D9_COMBINER_TOKENS];
            const unsigned dwords = osvgpu_d3d9_passthrough_vs(attributes, code);
            compile_shader(OSVGPU_SHADER_VERTEX, code, dwords, attributes, attributes, 0);
        }
    }
#else
    (void)argc;
    (void)argv;
#endif
    check_make();
    /* The arguments: five sources, alone, complemented, alpha-replicated, both. */
    uint8_t arguments[20];
    for (unsigned i = 0; i < 20; ++i)
        arguments[i] = (uint8_t)((i % 5u) | ((i / 5u) << 4));
    for (unsigned op = 2; op <= 26; ++op) {
        if (!osvgpu_d3d9_op_covered(op, 0)) continue;
        const unsigned read = osvgpu_d3d9_op_arguments(op);
        for (unsigned place = 0; place < 3; ++place) {
            if (!(read & (1u << place))) continue;
            for (unsigned i = 0; i < 20; ++i) {
                uint32_t color[3] = {1, 2, 0};
                const uint32_t alpha[3] = {3, 2, 1};
                color[place] = arguments[i];
                osvgpu_d3d9_combiner key;
                EXPECT(osvgpu_d3d9_combiner_make_from(op, color, 4, alpha, 4, &key));
                check(&key);
            }
        }
        /* As an alpha operation, and with the alpha operation disabled. */
        const uint32_t color[3] = {0, 2, 3};
        osvgpu_d3d9_combiner key;
        EXPECT(osvgpu_d3d9_combiner_make(op, color, 1, color, &key));
        check(&key);
        if (!osvgpu_d3d9_op_covered(op, 1)) continue;
        for (unsigned place = 0; place < 3; ++place) {
            if (!(read & (1u << place))) continue;
            for (unsigned i = 0; i < 20; ++i) {
                uint32_t alpha[3] = {3, 2, 0};
                alpha[place] = arguments[i];
                EXPECT(osvgpu_d3d9_combiner_make_from(7, color, op, alpha, 4, &key));
                check(&key);
            }
        }
    }
    check_specular_choice();
    printf("test_d3d9_combiner: %u shaders run, %u specular choices", checked,
           specular_choices);
#ifdef _WIN32
    if (compile)
        printf(", %u compiled (%u without their sample)", compiled_count, dropped_samples);
#endif
    printf(", %u failures\n", failures);
    return failures != 0;
}
