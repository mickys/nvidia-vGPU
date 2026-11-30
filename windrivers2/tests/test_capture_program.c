/* SPDX-License-Identifier: MIT */
/* The screen stream's colour pass (card #133), checked without a GPU: a small
 * interpreter runs the exact SPIR-V the generator writes, every invocation of
 * the dispatch, and the picture must equal nvenc_in_tile_bgra's byte for byte,
 * the bytes outside the two planes' pixels included. The interpreter knows only
 * the instructions the programs use and fails on any other, on an access out of
 * bounds, on a value used before it exists, on a write to the source and on two
 * invocations writing one word. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/capture_program.h"
#include "blocklinear.h"

#define CHECK(test) do { \
    if (!(test)) { \
        fprintf(stderr, "line %d: %s failed\n", __LINE__, #test); \
        exit(1); \
    } \
} while (0)

#define MAX_IDS 1024u

enum kind { UNDEFINED, TYPE, CONSTANT, VARIABLE, POINTER, SCALAR, VECTOR };
/* A pointer's space is its buffer's binding. */
enum space { SPACE_SOURCE, SPACE_PICTURE, SPACE_PARAMETERS };

struct id {
    enum kind kind;
    uint32_t value[3]; /* a constant, a value, or a pointer's space and word */
    uint32_t storage;  /* a variable's storage class */
    uint32_t binding;
    uint32_t builtin;
    int has_binding, has_builtin;
};

struct buffers {
    const uint32_t *source;
    size_t source_words;
    uint32_t *picture;
    uint8_t *written; /* one per picture word */
    size_t picture_words;
    const uint32_t *parameters; /* struct osvgpu_capture_parameters */
};

struct program {
    const uint32_t *code;
    size_t words, body, end;
    uint32_t bound, local[3];
    struct id ids[MAX_IDS];
};

/* The declarations before the function; `body` is the first instruction in the
 * block. */
static void read_module(struct program *p, const uint32_t *code, size_t words)
{
    memset(p, 0, sizeof(*p));
    p->code = code;
    p->words = words;
    CHECK(words > 5 && code[0] == 0x07230203u && code[1] == 0x00010300u && !code[4]);
    p->bound = code[3];
    CHECK(p->bound <= MAX_IDS);
    for (size_t at = 5; at < words;) {
        const uint32_t *w = code + at;
        const uint32_t n = w[0] >> 16, op = w[0] & 0xffffu;
        CHECK(n && n <= words - at);
        switch (op) {
        case 17: case 14: case 15: break; /* capability, memory model, entry point */
        case 16: /* execution mode LocalSize */
            CHECK(n == 6 && w[2] == 17);
            memcpy(p->local, w + 3, sizeof(p->local));
            break;
        case 71: /* decorate */
            CHECK(n >= 3 && w[1] < p->bound);
            if (w[2] == 33) { p->ids[w[1]].binding = w[3]; p->ids[w[1]].has_binding = 1; }
            if (w[2] == 11) { p->ids[w[1]].builtin = w[3]; p->ids[w[1]].has_builtin = 1; }
            break;
        case 72: /* member decorate: Offset */
            CHECK(n == 5 && w[3] == 35);
            break;
        case 19: case 21: case 23: case 29: case 32: case 33:
            CHECK(w[1] < p->bound && p->ids[w[1]].kind == UNDEFINED);
            p->ids[w[1]].kind = TYPE;
            break;
        case 30:
            CHECK(n == 3 && w[1] < p->bound);
            p->ids[w[1]].kind = TYPE;
            break;
        case 43:
            CHECK(n == 4 && w[2] < p->bound && p->ids[w[2]].kind == UNDEFINED);
            p->ids[w[2]].kind = CONSTANT;
            p->ids[w[2]].value[0] = w[3];
            break;
        case 59:
            CHECK(n == 4 && w[2] < p->bound);
            p->ids[w[2]].kind = VARIABLE;
            p->ids[w[2]].storage = w[3];
            break;
        case 54: break; /* function */
        case 248: /* the one block */
            p->body = at + n;
            break;
        default:
            if (!p->body) { fprintf(stderr, "declaration opcode %u\n", op); exit(1); }
        }
        if (op == 56) p->end = at;
        at += n;
    }
    CHECK(p->body && p->end > p->body && p->local[0]);
}

static uint32_t value_of(const struct id *values, const struct program *p, uint32_t id)
{
    CHECK(id < p->bound);
    if (p->ids[id].kind == CONSTANT) return p->ids[id].value[0];
    CHECK(values[id].kind == SCALAR);
    return values[id].value[0];
}

static void define(struct id *values, const struct program *p, uint32_t id, enum kind kind,
                   uint32_t a, uint32_t b, uint32_t c)
{
    CHECK(id < p->bound && p->ids[id].kind == UNDEFINED && values[id].kind == UNDEFINED);
    values[id] = (struct id){.kind = kind, .value = {a, b, c}};
}

static void invoke(const struct program *p, const struct buffers *memory,
                   const uint32_t invocation[3])
{
    static struct id values[MAX_IDS];
    memset(values, 0, p->bound * sizeof(values[0]));
    size_t at = p->body;
    for (; at < p->end;) {
        const uint32_t *w = p->code + at;
        const uint32_t n = w[0] >> 16, op = w[0] & 0xffffu;
        at += n;
        if (op == 253) break; /* return */
        switch (op) {
        case 61: { /* load */
            CHECK(n == 4 && w[3] < p->bound);
            const struct id *from = &p->ids[w[3]];
            if (from->kind == VARIABLE) {
                CHECK(from->storage == 1 && from->has_builtin && from->builtin == 28);
                define(values, p, w[2], VECTOR, invocation[0], invocation[1], invocation[2]);
                break;
            }
            const struct id *pointer = &values[w[3]];
            CHECK(pointer->kind == POINTER);
            uint32_t loaded;
            if (pointer->value[0] == SPACE_SOURCE) {
                CHECK(pointer->value[1] < memory->source_words);
                loaded = memory->source[pointer->value[1]];
            } else {
                CHECK(pointer->value[0] == SPACE_PARAMETERS && pointer->value[1] < 3);
                loaded = memory->parameters[pointer->value[1]];
            }
            define(values, p, w[2], SCALAR, loaded, 0, 0);
            break;
        }
        case 65: { /* access chain */
            CHECK(n >= 5 && w[3] < p->bound && p->ids[w[3]].kind == VARIABLE);
            const struct id *base = &p->ids[w[3]];
            /* A storage buffer: member 0, then the word. */
            CHECK(base->storage == 12 && n == 6 && value_of(values, p, w[4]) == 0 &&
                  base->has_binding && base->binding <= SPACE_PARAMETERS);
            define(values, p, w[2], POINTER, base->binding, value_of(values, p, w[5]), 0);
            break;
        }
        case 81: { /* composite extract */
            CHECK(n == 5 && w[3] < p->bound && values[w[3]].kind == VECTOR && w[4] < 3);
            define(values, p, w[2], SCALAR, values[w[3]].value[w[4]], 0, 0);
            break;
        }
        case 128: case 130: case 132: case 194: case 199: {
            CHECK(n == 5);
            const uint32_t a = value_of(values, p, w[3]), b = value_of(values, p, w[4]);
            if (op == 194) CHECK(b < 32);
            define(values, p, w[2], SCALAR,
                   op == 128 ? a + b : op == 130 ? a - b : op == 132 ? a * b :
                   op == 194 ? a >> b : a & b, 0, 0);
            break;
        }
        case 62: { /* store */
            CHECK(n == 3 && w[1] < p->bound && values[w[1]].kind == POINTER);
            const uint32_t word = values[w[1]].value[1];
            CHECK(values[w[1]].value[0] == SPACE_PICTURE && word < memory->picture_words);
            CHECK(!memory->written[word]);
            memory->written[word] = 1;
            memory->picture[word] = value_of(values, p, w[2]);
            break;
        }
        default:
            fprintf(stderr, "body opcode %u\n", op);
            exit(1);
        }
    }
    CHECK((p->code[at - 1] & 0xffffu) == 253);
}

static void dispatch(const struct program *p, const struct buffers *memory,
                     const uint32_t groups[3])
{
    for (uint32_t gz = 0; gz < groups[2]; ++gz)
        for (uint32_t gy = 0; gy < groups[1]; ++gy)
            for (uint32_t gx = 0; gx < groups[0]; ++gx)
                for (uint32_t local = 0; local < p->local[0]; ++local) {
                    const uint32_t invocation[3] = {gx * p->local[0] + local,
                                                    gy * p->local[1], gz * p->local[2]};
                    invoke(p, memory, invocation);
                }
}

static uint32_t random_state = 0x9e3779b9u;
static uint32_t next_random(void)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

/* Random pixels, with 8x8 blocks of the corner colours, where a rounding or
 * range error shows. The X byte is random too: neither side may read it. */
static void fill_source(uint32_t *source, size_t pitch_words, uint32_t width, uint32_t rows)
{
    static const uint32_t corners[] = {0x000000, 0xffffff, 0xff0000, 0x00ff00, 0x0000ff,
                                       0x00ffff, 0xff00ff, 0xffff00};
    for (uint32_t y = 0; y < rows; ++y)
        for (uint32_t x = 0; x < pitch_words; ++x) {
            uint32_t pixel = next_random();
            if (x < width && ((x / 8u + y / 8u) % 3u) == 0)
                pixel = (pixel & 0xff000000u) | corners[(x / 8u + 5u * (y / 8u)) % 8u];
            source[y * pitch_words + x] = pixel;
        }
}

static struct program programs[2];

static void compare_size(uint32_t width, uint32_t rows)
{
    const size_t source_pitch = width + 5u; /* the surface's pitch need not be the width */
    const size_t pitch = (width + 63u) & ~63u;
    const size_t luma = nvenc_in_plane_size(pitch, rows);
    const size_t bytes = luma + nvenc_in_plane_size(pitch, rows / 2u);
    uint32_t *source = malloc(source_pitch * rows * 4u);
    uint32_t *picture = malloc(bytes);
    uint8_t *reference = malloc(bytes), *written = calloc(bytes / 4u, 1);
    CHECK(source && picture && reference && written && !(luma % 4u));
    fill_source(source, source_pitch, width, rows);
    memset(picture, 0xa5, bytes);
    memset(reference, 0xa5, bytes);
    nvenc_in_tile_bgra(reference, reference + luma, (const uint8_t *)source,
                       source_pitch * 4u, width, rows, pitch);
    const struct osvgpu_capture_parameters parameters = {
        .source_pitch_words = (uint32_t)source_pitch, .picture_pitch = (uint32_t)pitch,
        .chroma_word = (uint32_t)(luma / 4u),
    };
    const struct buffers memory = {
        .source = source, .source_words = source_pitch * rows, .picture = picture,
        .written = written, .picture_words = bytes / 4u,
        .parameters = &parameters.source_pitch_words,
    };
    for (int plane = 0; plane < 2; ++plane) {
        uint32_t groups[3];
        CHECK(osvgpu_capture_groups((enum osvgpu_capture_plane)plane, width, rows, groups));
        dispatch(&programs[plane], &memory, groups);
    }
    size_t wrong = 0, first = 0;
    for (size_t i = 0; i < bytes; ++i)
        if (((const uint8_t *)picture)[i] != reference[i]) {
            if (!wrong) first = i;
            ++wrong;
        }
    if (wrong) {
        fprintf(stderr, "%ux%u: %zu of %zu bytes differ, first at %zu: %02x, want %02x\n",
                width, rows, wrong, bytes, first, ((const uint8_t *)picture)[first],
                reference[first]);
        exit(1);
    }
    printf("%ux%u pitch %zu: %zu picture bytes equal nvenc_in_tile_bgra\n", width, rows,
           pitch, bytes);
    free(source);
    free(picture);
    free(reference);
    free(written);
}

int main(void)
{
    static uint32_t modules[2][OSVGPU_CAPTURE_SPIRV_WORDS];
    uint32_t small[16];
    CHECK(!osvgpu_capture_spirv(OSVGPU_CAPTURE_LUMA, small, 16));
    CHECK(!osvgpu_capture_spirv((enum osvgpu_capture_plane)2, modules[0],
                                OSVGPU_CAPTURE_SPIRV_WORDS));
    for (int plane = 0; plane < 2; ++plane) {
        const size_t words = osvgpu_capture_spirv((enum osvgpu_capture_plane)plane,
            modules[plane], OSVGPU_CAPTURE_SPIRV_WORDS);
        CHECK(words);
        /* One word short is refused. */
        static uint32_t copy[OSVGPU_CAPTURE_SPIRV_WORDS];
        CHECK(!osvgpu_capture_spirv((enum osvgpu_capture_plane)plane, copy, words - 1));
        read_module(&programs[plane], modules[plane], words);
        CHECK(programs[plane].local[0] == OSVGPU_CAPTURE_LOCAL_SIZE &&
              programs[plane].local[1] == 1 && programs[plane].local[2] == 1);
        printf("%s module: %zu words\n", plane ? "chroma" : "luma", words);
    }

    uint32_t groups[3] = {7, 7, 7};
    static const uint32_t refused[][2] = {{0, 2}, {16, 0}, {16, 3}, {24, 2}, {1366, 768},
        {3840, 2160}, {16400, 2}, {16, 16386}};
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i)
        CHECK(!osvgpu_capture_groups(OSVGPU_CAPTURE_LUMA, refused[i][0], refused[i][1],
                                     groups) &&
              !osvgpu_capture_groups(OSVGPU_CAPTURE_CHROMA, refused[i][0], refused[i][1],
                                     groups));
    CHECK(groups[0] == 7);
    CHECK(osvgpu_capture_groups(OSVGPU_CAPTURE_LUMA, 1920, 1080, groups) &&
          groups[0] == 120 && groups[1] == 1080 && groups[2] == 1);
    CHECK(osvgpu_capture_groups(OSVGPU_CAPTURE_CHROMA, 1920, 1080, groups) &&
          groups[0] == 120 && groups[1] == 540);

    /* Sizes on and off every tile boundary, and the two screen modes the card
     * measures. */
    static const uint32_t sizes[][2] = {{16, 2}, {64, 16}, {80, 34}, {144, 18}, {128, 64},
        {800, 600}, {1280, 800}, {1920, 1080}};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i)
        compare_size(sizes[i][0], sizes[i][1]);
    puts("capture colour pass: PASS");
    return 0;
}
