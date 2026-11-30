/* SPDX-License-Identifier: MIT */
/* The colour pass's SPIR-V, assembled by hand: no GLSL or HLSL to SPIR-V
 * compiler is part of the toolchain. The module keeps to what the compiler's
 * general compute profile admits: 32-bit unsigned integers, no branches, and no
 * 8-bit storage. */
#include "osvgpu/capture_program.h"

enum {
    OP_MEMORY_MODEL = 14, OP_ENTRY_POINT = 15, OP_EXECUTION_MODE = 16, OP_CAPABILITY = 17,
    OP_TYPE_VOID = 19, OP_TYPE_INT = 21, OP_TYPE_VECTOR = 23, OP_TYPE_RUNTIME_ARRAY = 29,
    OP_TYPE_STRUCT = 30, OP_TYPE_POINTER = 32, OP_TYPE_FUNCTION = 33, OP_CONSTANT = 43,
    OP_FUNCTION = 54, OP_FUNCTION_END = 56, OP_VARIABLE = 59, OP_LOAD = 61, OP_STORE = 62,
    OP_ACCESS_CHAIN = 65, OP_DECORATE = 71, OP_MEMBER_DECORATE = 72,
    OP_COMPOSITE_EXTRACT = 81, OP_IADD = 128, OP_ISUB = 130, OP_IMUL = 132,
    OP_SHIFT_RIGHT_LOGICAL = 194, OP_BITWISE_AND = 199, OP_LABEL = 248, OP_RETURN = 253,
};
enum {
    DECORATION_BLOCK = 2, DECORATION_ARRAY_STRIDE = 6, DECORATION_BUILTIN = 11,
    DECORATION_BINDING = 33, DECORATION_DESCRIPTOR_SET = 34, DECORATION_OFFSET = 35,
};
enum { STORAGE_INPUT = 1, STORAGE_BUFFER = 12 };
enum { BUILTIN_GLOBAL_INVOCATION_ID = 28 };
/* The fixed ids; constants and values follow ID_FIRST_FREE. */
enum {
    ID_VOID = 1, ID_FUNCTION_TYPE, ID_UINT, ID_UVEC3, ID_POINTER_INPUT, ID_INVOCATION,
    ID_ARRAY, ID_BUFFER_BLOCK, ID_POINTER_BUFFER, ID_SOURCE, ID_PICTURE,
    ID_PARAMETERS, ID_POINTER_BUFFER_WORD, ID_MAIN, ID_LABEL, ID_FIRST_FREE,
};

#define MAX_CONSTANTS 32u
#define MAX_BODY_WORDS 768u

struct module {
    uint32_t next;
    uint32_t constant_values[MAX_CONSTANTS], constant_ids[MAX_CONSTANTS];
    uint32_t constants;
    uint32_t body[MAX_BODY_WORDS];
    size_t body_words;
    int failed;
};

static void put(struct module *module, uint32_t op, const uint32_t *operands, uint32_t count)
{
    if (module->body_words + count + 1u > MAX_BODY_WORDS) {
        module->failed = 1;
        return;
    }
    module->body[module->body_words++] = ((count + 1u) << 16) | op;
    for (uint32_t i = 0; i < count; ++i)
        module->body[module->body_words++] = operands[i];
}

static uint32_t constant(struct module *module, uint32_t value)
{
    for (uint32_t i = 0; i < module->constants; ++i)
        if (module->constant_values[i] == value)
            return module->constant_ids[i];
    if (module->constants == MAX_CONSTANTS) {
        module->failed = 1;
        return 0;
    }
    module->constant_values[module->constants] = value;
    return module->constant_ids[module->constants++] = module->next++;
}

static uint32_t binary(struct module *module, uint32_t op, uint32_t a, uint32_t b)
{
    const uint32_t result = module->next++;
    const uint32_t operands[] = {ID_UINT, result, a, b};
    put(module, op, operands, 4);
    return result;
}

static uint32_t add(struct module *m, uint32_t a, uint32_t b) { return binary(m, OP_IADD, a, b); }
static uint32_t sub(struct module *m, uint32_t a, uint32_t b) { return binary(m, OP_ISUB, a, b); }
static uint32_t add_k(struct module *m, uint32_t a, uint32_t k) { return add(m, a, constant(m, k)); }
static uint32_t mul_k(struct module *m, uint32_t a, uint32_t k)
{
    return binary(m, OP_IMUL, a, constant(m, k));
}
static uint32_t shift(struct module *m, uint32_t a, uint32_t bits)
{
    return binary(m, OP_SHIFT_RIGHT_LOGICAL, a, constant(m, bits));
}
static uint32_t mask(struct module *m, uint32_t a, uint32_t k)
{
    return binary(m, OP_BITWISE_AND, a, constant(m, k));
}

static uint32_t load(struct module *m, uint32_t type, uint32_t pointer)
{
    const uint32_t result = m->next++;
    const uint32_t operands[] = {type, result, pointer};
    put(m, OP_LOAD, operands, 3);
    return result;
}

/* A pointer to word `index` of a storage buffer. */
static uint32_t element(struct module *m, uint32_t buffer, uint32_t index)
{
    const uint32_t pointer = m->next++;
    const uint32_t operands[] = {ID_POINTER_BUFFER_WORD, pointer, buffer, constant(m, 0), index};
    put(m, OP_ACCESS_CHAIN, operands, 5);
    return pointer;
}

/* Word `index` of struct osvgpu_capture_parameters. */
static uint32_t parameter(struct module *m, uint32_t index)
{
    return load(m, ID_UINT, element(m, ID_PARAMETERS, constant(m, index)));
}

static uint32_t extract(struct module *m, uint32_t vector, uint32_t component)
{
    const uint32_t result = m->next++;
    const uint32_t operands[] = {ID_UINT, result, vector, component};
    put(m, OP_COMPOSITE_EXTRACT, operands, 4);
    return result;
}

/* The word of invocation (x, y) in a plane in NVENC's input layout: 64x16 tiles
 * of 1 KiB, as nvenc_in_offset(4 * x, y, pitch) / 4. */
static uint32_t tiled_word(struct module *m, uint32_t x, uint32_t y, uint32_t pitch)
{
    /* A row of tiles is 16 rows of `pitch` bytes. */
    uint32_t word = binary(m, OP_IMUL, shift(m, y, 4), mul_k(m, pitch, 4));
    word = add(m, word, mul_k(m, shift(m, x, 4), 256));
    word = add(m, word, mask(m, x, 3));
    word = add(m, word, mul_k(m, mask(m, y, 3), 4));
    word = add(m, word, mul_k(m, mask(m, shift(m, x, 2), 1), 16));
    word = add(m, word, mul_k(m, mask(m, shift(m, y, 2), 1), 32));
    word = add(m, word, mul_k(m, mask(m, shift(m, x, 3), 1), 64));
    return add(m, word, mul_k(m, mask(m, shift(m, y, 3), 1), 128));
}

/* Y = 16 + (47R + 157G + 16B + 128) / 256 for four B, G, R, X pixels. */
static uint32_t luma_word(struct module *m, uint32_t first_pixel)
{
    uint32_t word = 0;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t pixel = load(m, ID_UINT,
            element(m, ID_SOURCE, i ? add_k(m, first_pixel, i) : first_pixel));
        uint32_t sum = mul_k(m, mask(m, shift(m, pixel, 16), 255), 47);
        sum = add(m, sum, mul_k(m, mask(m, shift(m, pixel, 8), 255), 157));
        sum = add(m, sum, mul_k(m, mask(m, pixel, 255), 16));
        /* The 16 added after the shift is 16 * 256 added before it. */
        const uint32_t y = shift(m, add_k(m, sum, 128 + 16 * 256), 8);
        word = i ? add(m, word, mul_k(m, y, 1u << (8u * i))) : y;
    }
    return word;
}

/* U and V of two 2x2 blocks: bytes U0, V0, U1, V1. The sums of blue and red fit
 * the two 16-bit halves of one word (4 * 255 < 65536). 128 + (c + 512) / 1024
 * with a floor division is (c + 512 + 128 * 1024) >> 10, never negative here, so
 * the unsigned shift and wrapping subtraction give the reference's bytes. */
static uint32_t chroma_word(struct module *m, uint32_t first_pixel, uint32_t source_pitch)
{
    const uint32_t below = add(m, first_pixel, source_pitch);
    uint32_t word = 0;
    for (uint32_t block = 0; block < 2; ++block) {
        uint32_t blue_red = 0, green = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t row = i < 2 ? first_pixel : below;
            const uint32_t column = 2u * block + (i & 1u);
            const uint32_t pixel = load(m, ID_UINT,
                element(m, ID_SOURCE, column ? add_k(m, row, column) : row));
            const uint32_t pair = mask(m, pixel, 0x00ff00ffu);
            const uint32_t g = mask(m, shift(m, pixel, 8), 255);
            blue_red = i ? add(m, blue_red, pair) : pair;
            green = i ? add(m, green, g) : g;
        }
        const uint32_t b = mask(m, blue_red, 0xffffu), r = shift(m, blue_red, 16);
        const uint32_t bias = constant(m, 512 + 128 * 1024);
        const uint32_t u = shift(m, sub(m, sub(m, add(m, bias, mul_k(m, b, 112)),
            mul_k(m, r, 26)), mul_k(m, green, 87)), 10);
        const uint32_t v = shift(m, sub(m, sub(m, add(m, bias, mul_k(m, r, 112)),
            mul_k(m, green, 102)), mul_k(m, b, 10)), 10);
        word = block ? add(m, word, mul_k(m, u, 1u << 16)) : u;
        word = add(m, word, mul_k(m, v, block ? 1u << 24 : 1u << 8));
    }
    return word;
}

struct stream {
    uint32_t *words;
    size_t capacity, used;
};

static void emit(struct stream *out, const uint32_t *words, size_t count)
{
    for (size_t i = 0; i < count; ++i, ++out->used)
        if (out->used < out->capacity)
            out->words[out->used] = words[i];
}

#define INSTRUCTION(out, op, ...) do { \
    const uint32_t operands_[] = {__VA_ARGS__}; \
    const uint32_t first_ = (uint32_t)((sizeof(operands_) / 4u + 1u) << 16) | (op); \
    emit(out, &first_, 1); \
    emit(out, operands_, sizeof(operands_) / 4u); \
} while (0)

size_t osvgpu_capture_spirv(enum osvgpu_capture_plane plane, uint32_t *words,
                            size_t capacity)
{
    if (!words || (plane != OSVGPU_CAPTURE_LUMA && plane != OSVGPU_CAPTURE_CHROMA))
        return 0;
    struct module m;
    m.next = ID_FIRST_FREE;
    m.constants = 0;
    m.body_words = 0;
    m.failed = 0;

    /* The body first: it decides which constants the module declares. */
    const uint32_t invocation = load(&m, ID_UVEC3, ID_INVOCATION);
    const uint32_t x = extract(&m, invocation, 0), y = extract(&m, invocation, 1);
    const uint32_t source_pitch = parameter(&m, 0);
    const uint32_t picture_pitch = parameter(&m, 1);
    /* The first source pixel: four columns to a word. A chroma row covers two
     * source rows. */
    const uint32_t source_row = plane == OSVGPU_CAPTURE_LUMA ? y : mul_k(&m, y, 2);
    const uint32_t first_pixel = add(&m, binary(&m, OP_IMUL, source_row, source_pitch),
                                     mul_k(&m, x, 4));
    const uint32_t value = plane == OSVGPU_CAPTURE_LUMA ?
        luma_word(&m, first_pixel) : chroma_word(&m, first_pixel, source_pitch);
    uint32_t destination = tiled_word(&m, x, y, picture_pitch);
    if (plane == OSVGPU_CAPTURE_CHROMA)
        destination = add(&m, destination, parameter(&m, 2));
    const uint32_t target = element(&m, ID_PICTURE, destination);
    const uint32_t store[] = {target, value};
    put(&m, OP_STORE, store, 2);
    if (m.failed)
        return 0;

    struct stream out = {words, capacity, 0};
    const uint32_t header[] = {0x07230203u, 0x00010300u, 0, m.next, 0};
    emit(&out, header, 5);
    INSTRUCTION(&out, OP_CAPABILITY, 1 /* Shader */);
    INSTRUCTION(&out, OP_MEMORY_MODEL, 0 /* Logical */, 1 /* GLSL450 */);
    INSTRUCTION(&out, OP_ENTRY_POINT, 5 /* GLCompute */, ID_MAIN,
                0x6e69616du /* "main" */, 0, ID_INVOCATION);
    INSTRUCTION(&out, OP_EXECUTION_MODE, ID_MAIN, 17 /* LocalSize */,
                OSVGPU_CAPTURE_LOCAL_SIZE, 1, 1);
    INSTRUCTION(&out, OP_DECORATE, ID_INVOCATION, DECORATION_BUILTIN,
                BUILTIN_GLOBAL_INVOCATION_ID);
    INSTRUCTION(&out, OP_DECORATE, ID_ARRAY, DECORATION_ARRAY_STRIDE, 4);
    INSTRUCTION(&out, OP_DECORATE, ID_BUFFER_BLOCK, DECORATION_BLOCK);
    INSTRUCTION(&out, OP_MEMBER_DECORATE, ID_BUFFER_BLOCK, 0, DECORATION_OFFSET, 0);
    INSTRUCTION(&out, OP_DECORATE, ID_SOURCE, DECORATION_DESCRIPTOR_SET, 0);
    INSTRUCTION(&out, OP_DECORATE, ID_SOURCE, DECORATION_BINDING, 0);
    INSTRUCTION(&out, OP_DECORATE, ID_PICTURE, DECORATION_DESCRIPTOR_SET, 0);
    INSTRUCTION(&out, OP_DECORATE, ID_PICTURE, DECORATION_BINDING, 1);
    INSTRUCTION(&out, OP_DECORATE, ID_PARAMETERS, DECORATION_DESCRIPTOR_SET, 0);
    INSTRUCTION(&out, OP_DECORATE, ID_PARAMETERS, DECORATION_BINDING, 2);

    INSTRUCTION(&out, OP_TYPE_VOID, ID_VOID);
    INSTRUCTION(&out, OP_TYPE_FUNCTION, ID_FUNCTION_TYPE, ID_VOID);
    INSTRUCTION(&out, OP_TYPE_INT, ID_UINT, 32, 0);
    INSTRUCTION(&out, OP_TYPE_VECTOR, ID_UVEC3, ID_UINT, 3);
    INSTRUCTION(&out, OP_TYPE_POINTER, ID_POINTER_INPUT, STORAGE_INPUT, ID_UVEC3);
    INSTRUCTION(&out, OP_TYPE_RUNTIME_ARRAY, ID_ARRAY, ID_UINT);
    INSTRUCTION(&out, OP_TYPE_STRUCT, ID_BUFFER_BLOCK, ID_ARRAY);
    INSTRUCTION(&out, OP_TYPE_POINTER, ID_POINTER_BUFFER, STORAGE_BUFFER, ID_BUFFER_BLOCK);
    INSTRUCTION(&out, OP_TYPE_POINTER, ID_POINTER_BUFFER_WORD, STORAGE_BUFFER, ID_UINT);
    for (uint32_t i = 0; i < m.constants; ++i)
        INSTRUCTION(&out, OP_CONSTANT, ID_UINT, m.constant_ids[i], m.constant_values[i]);
    INSTRUCTION(&out, OP_VARIABLE, ID_POINTER_INPUT, ID_INVOCATION, STORAGE_INPUT);
    INSTRUCTION(&out, OP_VARIABLE, ID_POINTER_BUFFER, ID_SOURCE, STORAGE_BUFFER);
    INSTRUCTION(&out, OP_VARIABLE, ID_POINTER_BUFFER, ID_PICTURE, STORAGE_BUFFER);
    INSTRUCTION(&out, OP_VARIABLE, ID_POINTER_BUFFER, ID_PARAMETERS, STORAGE_BUFFER);

    INSTRUCTION(&out, OP_FUNCTION, ID_VOID, ID_MAIN, 0, ID_FUNCTION_TYPE);
    INSTRUCTION(&out, OP_LABEL, ID_LABEL);
    emit(&out, m.body, m.body_words);
    const uint32_t finish[] = {(1u << 16) | OP_RETURN, (1u << 16) | OP_FUNCTION_END};
    emit(&out, finish, 2);
    return out.used <= capacity ? out.used : 0;
}

int osvgpu_capture_groups(enum osvgpu_capture_plane plane, uint32_t width, uint32_t rows,
                          uint32_t groups[3])
{
    if (!groups || (plane != OSVGPU_CAPTURE_LUMA && plane != OSVGPU_CAPTURE_CHROMA) ||
        !width || width % (4u * OSVGPU_CAPTURE_LOCAL_SIZE) || !rows || rows % 2u ||
        width > 16384u || rows > 16384u)
        return 0;
    const uint32_t columns = width / (4u * OSVGPU_CAPTURE_LOCAL_SIZE);
    /* The luma dispatch is the larger one: both planes must fit. */
    if ((uint64_t)columns * rows > 256u * 1024u)
        return 0;
    groups[0] = columns;
    groups[1] = plane == OSVGPU_CAPTURE_LUMA ? rows : rows / 2u;
    groups[2] = 1;
    return 1;
}
