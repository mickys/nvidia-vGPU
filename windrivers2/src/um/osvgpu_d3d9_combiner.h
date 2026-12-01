/* SPDX-License-Identifier: MIT
 * One Direct3D 9 fixed-function texture stage (stage 0) as Shader Model 4
 * tokens. The numbers are the D3DTEXTUREOP and D3DTA_* values, spelled out so
 * the host test can include this without the Windows headers.
 *
 * Pixel shader inputs: v1 the diffuse colour, v2.xy the texture coordinate, v3
 * the texture factor (flat), then, where the specular colour is added or read as
 * D3DTA_SPECULAR, v4 that colour, and last, with the alpha test, its reference
 * and pass mask (flat, in v4 or v5). v0 is the position. */
#ifndef OSVGPU_D3D9_COMBINER_H
#define OSVGPU_D3D9_COMBINER_H
#include <stdint.h>
#include <string.h>

#define OSVGPU_D3D9_TOP_DISABLE 1u
#define OSVGPU_D3D9_TOP_SELECTARG1 2u
#define OSVGPU_D3D9_TOP_SELECTARG2 3u
#define OSVGPU_D3D9_TOP_MODULATE 4u
#define OSVGPU_D3D9_TOP_MODULATE2X 5u
#define OSVGPU_D3D9_TOP_MODULATE4X 6u
#define OSVGPU_D3D9_TOP_ADD 7u
#define OSVGPU_D3D9_TOP_ADDSIGNED 8u
#define OSVGPU_D3D9_TOP_ADDSIGNED2X 9u
#define OSVGPU_D3D9_TOP_SUBTRACT 10u
#define OSVGPU_D3D9_TOP_ADDSMOOTH 11u
#define OSVGPU_D3D9_TOP_BLENDDIFFUSEALPHA 12u
#define OSVGPU_D3D9_TOP_BLENDTEXTUREALPHA 13u
#define OSVGPU_D3D9_TOP_BLENDFACTORALPHA 14u
#define OSVGPU_D3D9_TOP_BLENDTEXTUREALPHAPM 15u
#define OSVGPU_D3D9_TOP_BLENDCURRENTALPHA 16u
#define OSVGPU_D3D9_TOP_MODULATEALPHA_ADDCOLOR 18u
#define OSVGPU_D3D9_TOP_MODULATECOLOR_ADDALPHA 19u
#define OSVGPU_D3D9_TOP_MODULATEINVALPHA_ADDCOLOR 20u
#define OSVGPU_D3D9_TOP_MODULATEINVCOLOR_ADDALPHA 21u
#define OSVGPU_D3D9_TOP_DOTPRODUCT3 24u
#define OSVGPU_D3D9_TOP_MULTIPLYADD 25u
#define OSVGPU_D3D9_TOP_LERP 26u

#define OSVGPU_D3D9_TA_SELECT 0x0fu
#define OSVGPU_D3D9_TA_DIFFUSE 0u
#define OSVGPU_D3D9_TA_CURRENT 1u /* at stage 0, the diffuse colour */
#define OSVGPU_D3D9_TA_TEXTURE 2u
#define OSVGPU_D3D9_TA_TFACTOR 3u
#define OSVGPU_D3D9_TA_SPECULAR 4u
#define OSVGPU_D3D9_TA_COMPLEMENT 0x10u
#define OSVGPU_D3D9_TA_ALPHAREPLICATE 0x20u

/* What a shader is built from. The arguments are D3DTSS_COLORARG0, 1 and 2
 * and the alpha ones, in that order. specular, which is not a stage state, adds
 * the vertex's specular colour to the stage's colour. All fields are bytes
 * without padding, so two keys compare with memcmp. */
typedef struct osvgpu_d3d9_combiner {
    uint8_t color_op, alpha_op;
    uint8_t color_arg[3], alpha_arg[3];
    uint8_t specular;
} osvgpu_d3d9_combiner;

/* Bit n set: the operation reads argument n. */
static inline unsigned osvgpu_d3d9_op_arguments(uint32_t op)
{
    if (op == OSVGPU_D3D9_TOP_SELECTARG1) return 2u;
    if (op == OSVGPU_D3D9_TOP_SELECTARG2) return 4u;
    if (op == OSVGPU_D3D9_TOP_MULTIPLYADD || op == OSVGPU_D3D9_TOP_LERP) return 7u;
    return 6u;
}

/* The source whose alpha the operation blends by, besides its arguments. */
static inline int osvgpu_d3d9_op_weight(uint32_t op)
{
    if (op == OSVGPU_D3D9_TOP_BLENDDIFFUSEALPHA) return OSVGPU_D3D9_TA_DIFFUSE;
    if (op == OSVGPU_D3D9_TOP_BLENDCURRENTALPHA) return OSVGPU_D3D9_TA_CURRENT;
    if (op == OSVGPU_D3D9_TOP_BLENDTEXTUREALPHA ||
        op == OSVGPU_D3D9_TOP_BLENDTEXTUREALPHAPM) return OSVGPU_D3D9_TA_TEXTURE;
    if (op == OSVGPU_D3D9_TOP_BLENDFACTORALPHA) return OSVGPU_D3D9_TA_TFACTOR;
    return -1;
}

static inline int osvgpu_d3d9_op_covered(uint32_t op, int alpha_channel)
{
    if (op >= OSVGPU_D3D9_TOP_SELECTARG1 && op <= OSVGPU_D3D9_TOP_BLENDCURRENTALPHA)
        return 1;
    if (op == OSVGPU_D3D9_TOP_MULTIPLYADD || op == OSVGPU_D3D9_TOP_LERP) return 1;
    /* The rest are colour operations only. */
    return !alpha_channel &&
        ((op >= OSVGPU_D3D9_TOP_MODULATEALPHA_ADDCOLOR &&
          op <= OSVGPU_D3D9_TOP_MODULATEINVCOLOR_ADDALPHA) ||
         op == OSVGPU_D3D9_TOP_DOTPRODUCT3);
}

/* Fills *out from the states of an enabled stage 0, with the arguments no
 * operation reads left zero. Returns 0 for what is not covered. A disabled
 * alpha operation keeps the current alpha. A DOTPRODUCT3 colour operation
 * writes alpha too, so the alpha operation is not read. */
static inline int osvgpu_d3d9_combiner_make_from(uint32_t color_op,
    const uint32_t color_arg[3], uint32_t alpha_op, const uint32_t alpha_arg[3],
    uint32_t last_source, osvgpu_d3d9_combiner *out)
{
    memset(out, 0, sizeof(*out));
    if (!osvgpu_d3d9_op_covered(color_op, 0)) return 0;
    if (color_op == OSVGPU_D3D9_TOP_DOTPRODUCT3)
        alpha_op = OSVGPU_D3D9_TOP_DISABLE;
    else if (alpha_op != OSVGPU_D3D9_TOP_DISABLE && !osvgpu_d3d9_op_covered(alpha_op, 1))
        return 0;
    out->color_op = (uint8_t)color_op;
    out->alpha_op = (uint8_t)alpha_op;
    for (unsigned channel = 0; channel < 2; ++channel) {
        const uint32_t op = channel ? alpha_op : color_op;
        if (op == OSVGPU_D3D9_TOP_DISABLE) continue;
        const uint32_t *from = channel ? alpha_arg : color_arg;
        uint8_t *to = channel ? out->alpha_arg : out->color_arg;
        for (unsigned i = 0; i < 3; ++i) {
            if (!(osvgpu_d3d9_op_arguments(op) & (1u << i))) continue;
            if ((from[i] & ~(OSVGPU_D3D9_TA_SELECT | OSVGPU_D3D9_TA_COMPLEMENT |
                             OSVGPU_D3D9_TA_ALPHAREPLICATE)) ||
                (from[i] & OSVGPU_D3D9_TA_SELECT) > last_source)
                return 0; /* temp, the stage constant and what the caller left out */
            to[i] = (uint8_t)from[i];
        }
    }
    return 1;
}

/* The same with the sources every draw has: the specular colour, which only some
 * vertices carry, is not covered. A caller that can supply it passes
 * OSVGPU_D3D9_TA_SPECULAR to osvgpu_d3d9_combiner_make_from. */
static inline int osvgpu_d3d9_combiner_make(uint32_t color_op, const uint32_t color_arg[3],
    uint32_t alpha_op, const uint32_t alpha_arg[3], osvgpu_d3d9_combiner *out)
{
    return osvgpu_d3d9_combiner_make_from(color_op, color_arg, alpha_op, alpha_arg,
        OSVGPU_D3D9_TA_TFACTOR, out);
}

/* Whether the stage reads a D3DTA_* source anywhere. */
static inline int osvgpu_d3d9_combiner_reads(const osvgpu_d3d9_combiner *key, uint32_t source)
{
    for (unsigned channel = 0; channel < 2; ++channel) {
        const uint32_t op = channel ? key->alpha_op : key->color_op;
        if (op == OSVGPU_D3D9_TOP_DISABLE) continue;
        if (osvgpu_d3d9_op_weight(op) == (int)source) return 1;
        const uint8_t *arg = channel ? key->alpha_arg : key->color_arg;
        for (unsigned i = 0; i < 3; ++i)
            if ((osvgpu_d3d9_op_arguments(op) & (1u << i)) &&
                (arg[i] & OSVGPU_D3D9_TA_SELECT) == source)
                return 1;
    }
    return 0;
}

/* Whether the shader of a key has the specular colour as an input: it adds it,
 * or the stage reads it. */
static inline int osvgpu_d3d9_combiner_takes_specular(const osvgpu_d3d9_combiner *key)
{
    return key->specular ||
        osvgpu_d3d9_combiner_reads(key, OSVGPU_D3D9_TA_SPECULAR);
}

/* Makes *key the key of a draw that adds the specular colour. general: the
 * stage takes the combiner path by itself and *key already holds it. Otherwise,
 * sampled: the stage is a plain product that samples the bound texture, and it
 * keeps its own operations, taken from the states (every product is covered);
 * without it the colour under the specular one is the diffuse colour. */
static inline void osvgpu_d3d9_specular_combiner(int general, int sampled,
    uint32_t color_op, const uint32_t color_arg[3], uint32_t alpha_op,
    const uint32_t alpha_arg[3], osvgpu_d3d9_combiner *key)
{
    if (!general) {
        const uint32_t diffuse[3] = {0, OSVGPU_D3D9_TA_DIFFUSE, OSVGPU_D3D9_TA_DIFFUSE};
        if (sampled)
            (void)osvgpu_d3d9_combiner_make(color_op, color_arg, alpha_op, alpha_arg, key);
        else
            (void)osvgpu_d3d9_combiner_make(OSVGPU_D3D9_TOP_SELECTARG1, diffuse,
                OSVGPU_D3D9_TOP_SELECTARG1, diffuse, key);
    }
    key->specular = 1;
}

/* Enough for the longest shader below. */
#define OSVGPU_D3D9_COMBINER_TOKENS 512u

typedef struct osvgpu_d3d9_operand {
    uint32_t token, index;
    float immediate;
} osvgpu_d3d9_operand;

typedef struct osvgpu_d3d9_tokens {
    uint32_t *code;
    unsigned count;
} osvgpu_d3d9_tokens;

/* Operand tokens: a temporary as destination (with its write mask) or as source
 * (xyzw or wwww), an input as source, and one value four times. */
#define OSVGPU_D3D9_DEST(mask) (0x00100002u | ((uint32_t)(mask) << 4))
#define OSVGPU_D3D9_TEMP 0x00100e46u
#define OSVGPU_D3D9_TEMP_WWWW 0x00100ff6u
#define OSVGPU_D3D9_INPUT 0x00101e46u
#define OSVGPU_D3D9_INPUT_WWWW 0x00101ff6u
#define OSVGPU_D3D9_IMMEDIATE 0x00004002u

#define OSVGPU_D3D9_OP_ADD 0x00u
#define OSVGPU_D3D9_OP_DP3 0x10u
#define OSVGPU_D3D9_OP_MAD 0x32u
#define OSVGPU_D3D9_OP_MOV 0x36u
#define OSVGPU_D3D9_OP_MUL 0x38u
#define OSVGPU_D3D9_SATURATE 0x2000u

static inline osvgpu_d3d9_operand osvgpu_d3d9_temp(uint32_t index)
{
    const osvgpu_d3d9_operand operand = {OSVGPU_D3D9_TEMP, index, 0};
    return operand;
}
static inline osvgpu_d3d9_operand osvgpu_d3d9_constant(float value)
{
    const osvgpu_d3d9_operand operand = {OSVGPU_D3D9_IMMEDIATE, 0, value};
    return operand;
}

static inline void osvgpu_d3d9_emit(osvgpu_d3d9_tokens *out, uint32_t opcode, uint32_t dest,
    uint32_t dest_index, const osvgpu_d3d9_operand *sources, unsigned count)
{
    const unsigned start = out->count;
    out->count += 1;
    out->code[out->count++] = dest;
    out->code[out->count++] = dest_index;
    for (unsigned i = 0; i < count; ++i) {
        out->code[out->count++] = sources[i].token;
        if (sources[i].token == OSVGPU_D3D9_IMMEDIATE) {
            uint32_t bits;
            memcpy(&bits, &sources[i].immediate, sizeof(bits));
            for (unsigned c = 0; c < 4; ++c) out->code[out->count++] = bits;
        } else {
            out->code[out->count++] = sources[i].index;
        }
    }
    out->code[start] = opcode | ((out->count - start) << 24);
}
static inline void osvgpu_d3d9_op1(osvgpu_d3d9_tokens *out, uint32_t opcode, uint32_t dest,
    uint32_t index, osvgpu_d3d9_operand a)
{
    osvgpu_d3d9_emit(out, opcode, dest, index, &a, 1);
}
static inline void osvgpu_d3d9_op2(osvgpu_d3d9_tokens *out, uint32_t opcode, uint32_t index,
    osvgpu_d3d9_operand a, osvgpu_d3d9_operand b)
{
    const osvgpu_d3d9_operand sources[2] = {a, b};
    osvgpu_d3d9_emit(out, opcode, OSVGPU_D3D9_DEST(0xf), index, sources, 2);
}
static inline void osvgpu_d3d9_mad(osvgpu_d3d9_tokens *out, uint32_t index,
    osvgpu_d3d9_operand a, osvgpu_d3d9_operand b, osvgpu_d3d9_operand c)
{
    const osvgpu_d3d9_operand sources[3] = {a, b, c};
    osvgpu_d3d9_emit(out, OSVGPU_D3D9_OP_MAD, OSVGPU_D3D9_DEST(0xf), index, sources, 3);
}

/* The registers: r0 the texel, r1 to r3 the arguments, r4 the colour result,
 * r5 the alpha result, r6 and r7 scratch. */
static inline osvgpu_d3d9_operand osvgpu_d3d9_source(uint32_t source, int alpha_replicate)
{
    osvgpu_d3d9_operand operand = {0, 0, 0};
    if (source == OSVGPU_D3D9_TA_TEXTURE) {
        operand.token = alpha_replicate ? OSVGPU_D3D9_TEMP_WWWW : OSVGPU_D3D9_TEMP;
    } else {
        operand.token = alpha_replicate ? OSVGPU_D3D9_INPUT_WWWW : OSVGPU_D3D9_INPUT;
        operand.index = source == OSVGPU_D3D9_TA_TFACTOR ? 3u :
            source == OSVGPU_D3D9_TA_SPECULAR ? 4u : 1u;
    }
    return operand;
}

/* One operation on all four channels of r1 (argument 0), r2 and r3, into
 * r[dest]. The caller takes the channels it wants and saturates. */
static inline void osvgpu_d3d9_operation(osvgpu_d3d9_tokens *out, uint32_t op, uint32_t dest)
{
    const osvgpu_d3d9_operand z = osvgpu_d3d9_temp(1), x = osvgpu_d3d9_temp(2),
        y = osvgpu_d3d9_temp(3), result = osvgpu_d3d9_temp(dest),
        scratch = osvgpu_d3d9_temp(6), other = osvgpu_d3d9_temp(7);
    const osvgpu_d3d9_operand one = osvgpu_d3d9_constant(1.0f),
        minus_one = osvgpu_d3d9_constant(-1.0f), half = osvgpu_d3d9_constant(-0.5f);
    const osvgpu_d3d9_operand x_alpha = {OSVGPU_D3D9_TEMP_WWWW, 2, 0};
    const uint32_t all = OSVGPU_D3D9_DEST(0xf);
    const int weight = osvgpu_d3d9_op_weight(op);
    if (weight >= 0) {
        /* r7 = the weight in all channels. */
        osvgpu_d3d9_op1(out, OSVGPU_D3D9_OP_MOV, all, 7,
            osvgpu_d3d9_source((uint32_t)weight, 1));
        if (op == OSVGPU_D3D9_TOP_BLENDTEXTUREALPHAPM) {
            /* x + y * (1 - a) */
            osvgpu_d3d9_mad(out, 6, other, minus_one, one);
            osvgpu_d3d9_mad(out, dest, y, scratch, x);
        } else {
            /* (x - y) * a + y */
            osvgpu_d3d9_mad(out, 6, y, minus_one, x);
            osvgpu_d3d9_mad(out, dest, scratch, other, y);
        }
        return;
    }
    switch (op) {
    case OSVGPU_D3D9_TOP_SELECTARG1:
        osvgpu_d3d9_op1(out, OSVGPU_D3D9_OP_MOV, all, dest, x);
        break;
    case OSVGPU_D3D9_TOP_SELECTARG2:
        osvgpu_d3d9_op1(out, OSVGPU_D3D9_OP_MOV, all, dest, y);
        break;
    case OSVGPU_D3D9_TOP_MODULATE:
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_MUL, dest, x, y);
        break;
    case OSVGPU_D3D9_TOP_MODULATE2X:
    case OSVGPU_D3D9_TOP_MODULATE4X:
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_MUL, dest, x, y);
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_MUL, dest, result,
            osvgpu_d3d9_constant(op == OSVGPU_D3D9_TOP_MODULATE2X ? 2.0f : 4.0f));
        break;
    case OSVGPU_D3D9_TOP_ADD:
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_ADD, dest, x, y);
        break;
    case OSVGPU_D3D9_TOP_ADDSIGNED:
    case OSVGPU_D3D9_TOP_ADDSIGNED2X:
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_ADD, dest, x, y);
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_ADD, dest, result, half);
        if (op == OSVGPU_D3D9_TOP_ADDSIGNED2X)
            osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_ADD, dest, result, result);
        break;
    case OSVGPU_D3D9_TOP_SUBTRACT:
        osvgpu_d3d9_mad(out, dest, y, minus_one, x);
        break;
    case OSVGPU_D3D9_TOP_ADDSMOOTH: /* x + y * (1 - x) */
        osvgpu_d3d9_mad(out, 6, x, minus_one, one);
        osvgpu_d3d9_mad(out, dest, y, scratch, x);
        break;
    case OSVGPU_D3D9_TOP_MODULATEALPHA_ADDCOLOR: /* x + x.a * y */
        osvgpu_d3d9_mad(out, dest, x_alpha, y, x);
        break;
    case OSVGPU_D3D9_TOP_MODULATECOLOR_ADDALPHA: /* x * y + x.a */
        osvgpu_d3d9_mad(out, dest, x, y, x_alpha);
        break;
    case OSVGPU_D3D9_TOP_MODULATEINVALPHA_ADDCOLOR: /* (1 - x.a) * y + x */
        osvgpu_d3d9_mad(out, 6, x_alpha, minus_one, one);
        osvgpu_d3d9_mad(out, dest, scratch, y, x);
        break;
    case OSVGPU_D3D9_TOP_MODULATEINVCOLOR_ADDALPHA: /* (1 - x) * y + x.a */
        osvgpu_d3d9_mad(out, 6, x, minus_one, one);
        osvgpu_d3d9_mad(out, dest, scratch, y, x_alpha);
        break;
    case OSVGPU_D3D9_TOP_DOTPRODUCT3: /* 4 * dot(x - 0.5, y - 0.5) */
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_ADD, 6, x, half);
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_ADD, 7, y, half);
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_DP3, dest, scratch, other);
        osvgpu_d3d9_op2(out, OSVGPU_D3D9_OP_MUL, dest, result,
            osvgpu_d3d9_constant(4.0f));
        break;
    case OSVGPU_D3D9_TOP_MULTIPLYADD: /* z + x * y */
        osvgpu_d3d9_mad(out, dest, x, y, z);
        break;
    default: /* OSVGPU_D3D9_TOP_LERP: (x - y) * z + y */
        osvgpu_d3d9_mad(out, 6, y, minus_one, x);
        osvgpu_d3d9_mad(out, dest, scratch, z, y);
        break;
    }
}

/* Loads the arguments of one operation into r1 to r3 and runs it. */
static inline void osvgpu_d3d9_channel(osvgpu_d3d9_tokens *out, uint32_t op,
    const uint8_t arg[3], uint32_t dest)
{
    for (unsigned i = 0; i < 3; ++i) {
        if (!(osvgpu_d3d9_op_arguments(op) & (1u << i))) continue;
        osvgpu_d3d9_op1(out, OSVGPU_D3D9_OP_MOV, OSVGPU_D3D9_DEST(0xf), 1u + i,
            osvgpu_d3d9_source(arg[i] & OSVGPU_D3D9_TA_SELECT,
                               (arg[i] & OSVGPU_D3D9_TA_ALPHAREPLICATE) != 0));
        if (arg[i] & OSVGPU_D3D9_TA_COMPLEMENT)
            osvgpu_d3d9_mad(out, 1u + i, osvgpu_d3d9_temp(1u + i),
                osvgpu_d3d9_constant(-1.0f), osvgpu_d3d9_constant(1.0f));
    }
    osvgpu_d3d9_operation(out, op, dest);
}

/* The alpha test, on r0 with the flat input vN: x is the reference, 0 to 255,
 * and y, z and w say whether a smaller, an equal and a greater alpha pass. The
 * alpha is compared as the 8-bit value it would be stored as.
 *   mul r1.x, r0.w, l(255); round_ne r1.x, r1.x
 *   lt r1.y, r1.x, vN.x; eq r1.z, r1.x, vN.x; lt r1.w, vN.x, r1.x
 *   and r1.y, r1.y, vN.y; and r1.z, r1.z, vN.z; and r1.w, r1.w, vN.w
 *   or r1.y, r1.y, r1.z; or r1.y, r1.y, r1.w; discard_z r1.y */
#define OSVGPU_D3D9_ALPHA_TEST(N) \
    0x07000038u, 0x00100012u, 1u, 0x0010003au, 0u, 0x00004001u, 0x437f0000u, \
    0x05000040u, 0x00100012u, 1u, 0x0010000au, 1u, \
    0x07000031u, 0x00100022u, 1u, 0x0010000au, 1u, 0x0010100au, (N), \
    0x07000018u, 0x00100042u, 1u, 0x0010000au, 1u, 0x0010100au, (N), \
    0x07000031u, 0x00100082u, 1u, 0x0010100au, (N), 0x0010000au, 1u, \
    0x07000001u, 0x00100022u, 1u, 0x0010001au, 1u, 0x0010101au, (N), \
    0x07000001u, 0x00100042u, 1u, 0x0010002au, 1u, 0x0010102au, (N), \
    0x07000001u, 0x00100082u, 1u, 0x0010003au, 1u, 0x0010103au, (N), \
    0x0700003cu, 0x00100022u, 1u, 0x0010001au, 1u, 0x0010002au, 1u, \
    0x0700003cu, 0x00100022u, 1u, 0x0010001au, 1u, 0x0010003au, 1u, \
    0x0300000du, 0x0010001au, 1u

/* The alpha test as a combiner shader appends it: it reads the shader's last
 * input, which the specular colour moves from v4 to v5. */
static inline const uint32_t *osvgpu_d3d9_combiner_alpha_test(
    const osvgpu_d3d9_combiner *key, unsigned *dwords)
{
    static const uint32_t after_factor[] = {OSVGPU_D3D9_ALPHA_TEST(4u)};
    static const uint32_t after_specular[] = {OSVGPU_D3D9_ALPHA_TEST(5u)};
    *dwords = sizeof(after_factor) / sizeof(after_factor[0]);
    return osvgpu_d3d9_combiner_takes_specular(key) ? after_specular : after_factor;
}

/* The pixel shader of a covered key. texture_alpha_one: the texture's alpha
 * bytes are not read (X8R8G8B8). alpha_test: the OSVGPU_D3D9_TEST_DWORDS
 * instructions at test, which read r0 and the shader's last input (v4, or v5
 * with the specular colour) and use r1, are appended. code holds
 * OSVGPU_D3D9_COMBINER_TOKENS. Returns the length in dwords. */
static inline unsigned osvgpu_d3d9_combiner_ps(const osvgpu_d3d9_combiner *key,
    int texture_alpha_one, const uint32_t *alpha_test, unsigned alpha_test_dwords,
    uint32_t *code)
{
    const int samples = osvgpu_d3d9_combiner_reads(key, OSVGPU_D3D9_TA_TEXTURE);
    const int takes_specular = osvgpu_d3d9_combiner_takes_specular(key);
    const unsigned inputs = 3u + (takes_specular ? 1u : 0u) + (alpha_test ? 1u : 0u);
    osvgpu_d3d9_tokens out = {code, 0};
    code[out.count++] = 0x00000040u; /* ps_4_0 */
    out.count++;
    if (samples) {
        static const uint32_t declarations[] = {
            0x0300005au, 0x00106000u, 0u,              /* dcl_sampler s0 */
            0x04001858u, 0x00107000u, 0u, 0x00005555u, /* dcl_resource_texture2d t0 */
        };
        memcpy(code + out.count, declarations, sizeof(declarations));
        out.count += sizeof(declarations) / sizeof(declarations[0]);
    }
    for (unsigned reg = 1; reg <= inputs; ++reg) {
        const int linear = reg < 3u || (reg == 4u && takes_specular);
        code[out.count++] = linear ? 0x03001062u : 0x03000862u; /* linear or flat */
        code[out.count++] = 0x001010f2u;
        code[out.count++] = reg;
    }
    code[out.count++] = 0x03000065u; /* dcl_output o0.xyzw */
    code[out.count++] = 0x001020f2u;
    code[out.count++] = 0u;
    code[out.count++] = 0x02000068u; /* dcl_temps 8 */
    code[out.count++] = 8u;
    if (samples) {
        static const uint32_t sample[] = { /* sample r0, v2.xyxx, t0, s0 */
            0x09000045u, 0x001000f2u, 0u, 0x00101046u, 2u, 0x00107e46u, 0u,
            0x00106000u, 0u,
        };
        memcpy(code + out.count, sample, sizeof(sample));
        out.count += sizeof(sample) / sizeof(sample[0]);
        if (texture_alpha_one)
            osvgpu_d3d9_op1(&out, OSVGPU_D3D9_OP_MOV, OSVGPU_D3D9_DEST(0x8), 0,
                osvgpu_d3d9_constant(1.0f));
    }
    osvgpu_d3d9_channel(&out, key->color_op, key->color_arg, 4);
    /* A disabled alpha operation keeps the diffuse alpha; DOTPRODUCT3 has
     * written the colour result's. */
    uint32_t alpha = 4;
    if (key->alpha_op != OSVGPU_D3D9_TOP_DISABLE) {
        osvgpu_d3d9_channel(&out, key->alpha_op, key->alpha_arg, 5);
        alpha = 5;
    } else if (key->color_op != OSVGPU_D3D9_TOP_DOTPRODUCT3) {
        osvgpu_d3d9_op1(&out, OSVGPU_D3D9_OP_MOV, OSVGPU_D3D9_DEST(0xf), 5,
            osvgpu_d3d9_source(OSVGPU_D3D9_TA_DIFFUSE, 0));
        alpha = 5;
    }
    osvgpu_d3d9_op1(&out, OSVGPU_D3D9_OP_MOV | OSVGPU_D3D9_SATURATE,
        OSVGPU_D3D9_DEST(0x7), 0, osvgpu_d3d9_temp(4));
    osvgpu_d3d9_op1(&out, OSVGPU_D3D9_OP_MOV | OSVGPU_D3D9_SATURATE,
        OSVGPU_D3D9_DEST(0x8), 0, osvgpu_d3d9_temp(alpha));
    if (key->specular) {
        /* After the stage, whose result is clamped first; alpha is left. */
        const osvgpu_d3d9_operand sum[2] = {osvgpu_d3d9_temp(0),
            {OSVGPU_D3D9_INPUT, 4, 0}};
        osvgpu_d3d9_emit(&out, OSVGPU_D3D9_OP_ADD | OSVGPU_D3D9_SATURATE,
            OSVGPU_D3D9_DEST(0x7), 0, sum, 2);
    }
    if (alpha_test) {
        memcpy(code + out.count, alpha_test, alpha_test_dwords * sizeof(*code));
        out.count += alpha_test_dwords;
    }
    code[out.count++] = 0x05000036u; /* mov o0, r0 */
    code[out.count++] = 0x001020f2u;
    code[out.count++] = 0u;
    code[out.count++] = OSVGPU_D3D9_TEMP;
    code[out.count++] = 0u;
    code[out.count++] = 0x0100003eu; /* ret */
    code[1] = out.count;
    return out.count;
}

/* A vertex shader that passes `attributes` four-float attributes through, the
 * first as the position. Returns the length in dwords. */
static inline unsigned osvgpu_d3d9_passthrough_vs(unsigned attributes, uint32_t *code)
{
    unsigned count = 0;
    code[count++] = 0x00010040u; /* vs_4_0 */
    count++;
    for (uint32_t reg = 0; reg < attributes; ++reg) {
        code[count++] = 0x0300005fu; /* dcl_input v#.xyzw */
        code[count++] = 0x001010f2u;
        code[count++] = reg;
    }
    code[count++] = 0x04000067u; /* dcl_output_siv o0, position */
    code[count++] = 0x001020f2u;
    code[count++] = 0u;
    code[count++] = 1u;
    for (uint32_t reg = 1; reg < attributes; ++reg) {
        code[count++] = 0x03000065u;
        code[count++] = 0x001020f2u;
        code[count++] = reg;
    }
    for (uint32_t reg = 0; reg < attributes; ++reg) {
        code[count++] = 0x05000036u;
        code[count++] = 0x001020f2u;
        code[count++] = reg;
        code[count++] = OSVGPU_D3D9_INPUT;
        code[count++] = reg;
    }
    code[count++] = 0x0100003eu;
    code[1] = count;
    return count;
}
#endif
