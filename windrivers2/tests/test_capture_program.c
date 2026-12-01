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
#include "osvgpu/escape.h"
#include "osvgpu/wddm_compute_general.h"
#include "../src/kmd/osvgpu_wddm_capture_native.inc"
#include "../src/kmd/osvgpu_wddm_capture_launch.inc"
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

/* The surface and the picture as the miniport would describe them, at made-up
 * GPU addresses: the interpreter works on the host buffers. */
static osvgpu_capture_surface capture_surface(uint32_t width, uint32_t rows, uint32_t pitch)
{
    return (osvgpu_capture_surface){0x100000000ULL, (uint64_t)pitch * rows, width, rows, pitch,
                                    OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, 0};
}

/* pitch_align: what the picture's pitch is rounded to. gap: bytes between the
 * end of the luma plane and the chroma plane. */
static void compare_size(uint32_t width, uint32_t rows, size_t pitch_align, size_t gap)
{
    const size_t source_pitch = width + 5u; /* the surface's pitch need not be the width */
    const size_t pitch = (width + pitch_align - 1u) / pitch_align * pitch_align;
    const size_t luma = nvenc_in_plane_size(pitch, rows) + gap;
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
    /* The parameters and sizes are the miniport's check's (card #305). */
    const osvgpu_capture_surface surface =
        capture_surface(width, rows, (uint32_t)source_pitch * 4u);
    const osvgpu_capture_picture target = {0x200000000ULL, bytes, luma, (uint32_t)pitch};
    osvgpu_capture_checked checked;
    CHECK(osvgpu_capture_check(&surface, &target, &checked) == OSVGPU_OK);
    CHECK(checked.picture.bytes == bytes && checked.source.bytes == source_pitch * rows * 4u);
    CHECK(osvgpu_capture_plane_bytes((uint32_t)pitch, rows) == nvenc_in_plane_size(pitch, rows));
    const struct osvgpu_capture_parameters parameters = checked.parameters;
    const struct buffers memory = {
        .source = source, .source_words = source_pitch * rows, .picture = picture,
        .written = written, .picture_words = checked.picture.bytes / 4u,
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

/* Card #305: what the miniport's capture check takes and refuses. */
static void capture_checks(void)
{
    const osvgpu_capture_surface surface = capture_surface(1280, 800, 5120);
    const uint64_t luma = 1280u * 800u, chroma = 1280u * 400u;
    const osvgpu_capture_picture target = {0x200000000ULL, luma + chroma, luma, 1280};
    osvgpu_capture_checked checked;
    CHECK(osvgpu_capture_check(&surface, &target, &checked) == OSVGPU_OK);
    CHECK(checked.parameters.source_pitch_words == 1280 &&
          checked.parameters.picture_pitch == 1280 &&
          checked.parameters.chroma_word == luma / 4u &&
          checked.source.va == surface.gpu_va && checked.source.bytes == 5120u * 800u &&
          checked.picture.va == target.gpu_va && checked.picture.bytes == luma + chroma);
    /* BGRX is taken as BGRA is. */
    osvgpu_capture_surface s = surface;
    s.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    CHECK(osvgpu_capture_check(&s, &target, &checked) == OSVGPU_OK);
    unsigned refusals = 0;
    const osvgpu_capture_checked untouched = checked;
    /* A picture with room to spare, so that one bad value is refused for itself
     * and not for running into the luma plane or past the buffer. */
    const osvgpu_capture_picture roomy = {0x200000000ULL, 8 * luma, 2 * luma, 1280};
    {
        osvgpu_capture_checked taken;
        CHECK(osvgpu_capture_check(&surface, &roomy, &taken) == OSVGPU_OK);
    }
#define REFUSED(base, surface_member, surface_value, picture_member, picture_value, expected) do { \
        osvgpu_capture_surface a = surface; \
        osvgpu_capture_picture b = base; \
        a.surface_member = (surface_value); \
        b.picture_member = (picture_value); \
        CHECK(osvgpu_capture_check(&a, &b, &checked) == (expected)); \
        CHECK(!memcmp(&checked, &untouched, sizeof(checked))); \
        ++refusals; \
    } while (0)
#define BAD_SURFACE(member, value, expected) \
    REFUSED(roomy, member, value, pitch, roomy.pitch, expected)
#define BAD_PICTURE(member, value) REFUSED(roomy, flags, 0, member, value, OSVGPU_ERR_RANGE)
#define BAD_TIGHT(member, value) REFUSED(target, flags, 0, member, value, OSVGPU_ERR_RANGE)
    BAD_SURFACE(flags, 1, OSVGPU_ERR_FORMAT);
    BAD_SURFACE(format, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, OSVGPU_ERR_FORMAT);
    BAD_SURFACE(format, 0, OSVGPU_ERR_FORMAT);
    BAD_SURFACE(width, 0, OSVGPU_ERR_RANGE);
    BAD_SURFACE(width, 1272, OSVGPU_ERR_RANGE);
    BAD_SURFACE(width, 16400, OSVGPU_ERR_RANGE);
    BAD_SURFACE(height, 0, OSVGPU_ERR_RANGE);
    BAD_SURFACE(height, 799, OSVGPU_ERR_RANGE);
    BAD_SURFACE(height, 802, OSVGPU_ERR_RANGE);      /* past the surface's bytes */
    BAD_SURFACE(pitch, 5116, OSVGPU_ERR_RANGE);      /* shorter than a row */
    { /* not a multiple of 4, in bytes large enough for it */
        osvgpu_capture_surface a = surface;
        a.pitch = 5122;
        a.bytes = 5122u * 800u;
        CHECK(osvgpu_capture_check(&a, &target, &checked) == OSVGPU_ERR_RANGE);
        ++refusals;
    }
    BAD_SURFACE(pitch, 0xfffffffcu, OSVGPU_ERR_RANGE);
    BAD_SURFACE(bytes, 5120u * 800u - 4u, OSVGPU_ERR_RANGE);
    BAD_SURFACE(gpu_va, 0, OSVGPU_ERR_RANGE);
    BAD_SURFACE(gpu_va, 0x100000002ULL, OSVGPU_ERR_RANGE);
    BAD_SURFACE(gpu_va, UINT64_MAX - 4095u, OSVGPU_ERR_RANGE);
    BAD_SURFACE(gpu_va, roomy.gpu_va + 4096u, OSVGPU_ERR_RANGE); /* on the picture */
    BAD_PICTURE(pitch, 0);
    BAD_PICTURE(pitch, 1216);                          /* narrower than the surface */
    BAD_PICTURE(pitch, 1312);                          /* not a multiple of 64 */
    BAD_PICTURE(pitch, 0xffffffc0u);
    BAD_PICTURE(chroma_offset, 0);
    BAD_PICTURE(chroma_offset, luma - 1024u);          /* into the luma plane */
    BAD_PICTURE(chroma_offset, 2 * luma + 512u);       /* not on a tile */
    BAD_PICTURE(chroma_offset, UINT64_MAX - 1023u);
    BAD_TIGHT(chroma_offset, luma + 1024u);            /* past the buffer */
    BAD_TIGHT(bytes, luma + chroma - 1u);
    BAD_PICTURE(gpu_va, 0);
    BAD_PICTURE(gpu_va, 0x200000010ULL);
    BAD_PICTURE(gpu_va, UINT64_MAX - 255u);
    BAD_PICTURE(gpu_va, surface.gpu_va + 256u);        /* on the surface */
    /* A pitch over the bound, in a layout that is good otherwise. */
    {
        const osvgpu_capture_picture wide = {0x200000000ULL, UINT64_C(1) << 29,
            65600u * 800u, 65600};
        CHECK(osvgpu_capture_check(&surface, &wide, &checked) == OSVGPU_ERR_RANGE);
        ++refusals;
    }
    /* The byte bound, with a buffer large enough to say yes otherwise. */
    {
        osvgpu_capture_picture b = {0x200000000ULL, UINT64_C(1) << 40,
            OSVGPU_CAPTURE_MAX_BYTES - 1024u, 1280};
        CHECK(osvgpu_capture_check(&surface, &b, &checked) == OSVGPU_ERR_RANGE);
        b.chroma_offset = OSVGPU_CAPTURE_MAX_BYTES + 1024u;
        CHECK(osvgpu_capture_check(&surface, &b, &checked) == OSVGPU_ERR_RANGE);
        osvgpu_capture_surface a = surface;
        a.pitch = ((uint32_t)(OSVGPU_CAPTURE_MAX_BYTES / 800u) + 4u) & ~3u;
        a.bytes = (uint64_t)a.pitch * 800u;
        CHECK(a.bytes > OSVGPU_CAPTURE_MAX_BYTES &&
              osvgpu_capture_check(&a, &target, &checked) == OSVGPU_ERR_RANGE);
        refusals += 3;
    }
    CHECK(osvgpu_capture_check(NULL, &target, &checked) == OSVGPU_ERR_ARGUMENT);
    CHECK(osvgpu_capture_check(&surface, NULL, &checked) == OSVGPU_ERR_ARGUMENT);
    CHECK(osvgpu_capture_check(&surface, &target, NULL) == OSVGPU_ERR_ARGUMENT);
#undef REFUSED
#undef BAD_SURFACE
#undef BAD_PICTURE
#undef BAD_TIGHT
    printf("capture check: BGRA and BGRX taken, %u surfaces and pictures refused\n", refusals);
}

static uint64_t cb0_u64(const struct osvgpu_wddm_compute_launch *launch, unsigned offset,
                        unsigned bytes)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i)
        value |= (uint64_t)launch->control.cb0[offset + i] << (8u * i);
    return value;
}

/* The two launches: constant buffer 0 holds each buffer's address in the slot
 * the carried program expects it in, and the grid is the plane's. */
static void capture_launches(void)
{
    const osvgpu_capture_surface surface = capture_surface(1920, 1080, 7680);
    const uint64_t luma = nvenc_in_plane_size(1920, 1080);
    const osvgpu_capture_picture target = {0x200000000ULL,
        luma + nvenc_in_plane_size(1920, 540), luma, 1920};
    const struct osvgpu_wddm_compute_range program = {0x300000000ULL, 4096},
        parameters = {0x300001000ULL, 4096}, control = {0x300002000ULL, 4096};
    const uint64_t addresses[3] = {surface.gpu_va, target.gpu_va, parameters.va};
    for (int plane = 0; plane < 2; ++plane) {
        struct osvgpu_wddm_compute_launch launch;
        osvgpu_capture_checked checked;
        CHECK(osvgpu_capture_build_launch((enum osvgpu_capture_plane)plane, &surface, &target,
            program, parameters, control, 7u, &checked, &launch) == OSVGPU_OK);
        const osvgpu_capture_native_program *carried = &osvgpu_capture_native_programs[plane];
        for (unsigned slot = 0; slot < 3; ++slot)
            CHECK(cb0_u64(&launch, slot * 8u, 8) == addresses[carried->slot_binding[slot]]);
        uint32_t groups[3];
        CHECK(osvgpu_capture_groups((enum osvgpu_capture_plane)plane, 1920, 1080, groups));
        for (unsigned axis = 0; axis < 3; ++axis)
            CHECK(cb0_u64(&launch, OSVGPU_SPIRV_COMPUTE_GROUP_COUNT_OFFSET + axis * 4u, 4) ==
                  groups[axis]);
        CHECK(launch.push_dwords && checked.picture.bytes == target.bytes);
        /* The launch is the general builder's for the same packet, written out
         * here by hand from the carried values. */
        struct osvgpu_wddm_compute_general packet = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
            .code_bytes = plane ? 1952u : 1520u, .gprs = 24,
            .grid = {120, plane ? 540u : 1080u, 1}, .local = {4, 1, 1}, .bindings = 3,
            /* Slots 0, 1 and 2 are bindings 2, 0 and 1. */
            .buffer = {{0, 12, OSVGPU_SPIRV_COMPUTE_READ},
                       {0, 7680u * 1080u, OSVGPU_SPIRV_COMPUTE_READ},
                       {0, (uint32_t)target.bytes, OSVGPU_SPIRV_COMPUTE_WRITE}},
        };
        const struct osvgpu_wddm_compute_range views[3] = {
            {parameters.va, 12}, {surface.gpu_va, 7680u * 1080u}, {target.gpu_va, target.bytes}};
        struct osvgpu_wddm_compute_launch expected;
        CHECK(osvgpu_build_wddm_compute_general(&packet, views, 3, program, control, 7u,
            &expected) == OSVGPU_OK);
        CHECK(!memcmp(&launch, &expected, sizeof(launch)));
    }
    /* Refusals of the launch's own: nothing is written. */
    static struct osvgpu_wddm_compute_launch launch, blank;
    osvgpu_capture_checked checked, untouched;
    memset(&checked, 0x5a, sizeof(checked));
    memset(&untouched, 0x5a, sizeof(untouched));
    unsigned refusals = 0;
#define NO_LAUNCH(plane, surface_value, program_value, parameters_value, control_value, payload) do { \
        CHECK(osvgpu_capture_build_launch((enum osvgpu_capture_plane)(plane), &(surface_value), \
            &target, (program_value), (parameters_value), (control_value), (payload), &checked, \
            &launch) != OSVGPU_OK); \
        CHECK(!memcmp(&launch, &blank, sizeof(launch)) && \
              !memcmp(&checked, &untouched, sizeof(checked))); \
        ++refusals; \
    } while (0)
    osvgpu_capture_surface bad = surface;
    bad.flags = 1;
    NO_LAUNCH(0, bad, program, parameters, control, 7u);
    NO_LAUNCH(2, surface, program, parameters, control, 7u);
    const struct osvgpu_wddm_compute_range
        none = {0, 0}, short_parameters = {0x300001000ULL, 8},
        on_picture = {target.gpu_va + 4096u, 4096}, on_control = {control.va, 4096},
        short_program = {0x300000000ULL, 1504}, unaligned = {0x300000008ULL, 4096};
    NO_LAUNCH(0, surface, none, parameters, control, 7u);
    NO_LAUNCH(0, surface, short_program, parameters, control, 7u);
    NO_LAUNCH(0, surface, unaligned, parameters, control, 7u);
    NO_LAUNCH(0, surface, on_picture, parameters, control, 7u);
    NO_LAUNCH(0, surface, on_control, parameters, control, 7u);
    NO_LAUNCH(0, surface, program, none, control, 7u);
    NO_LAUNCH(0, surface, program, short_parameters, control, 7u);
    NO_LAUNCH(0, surface, program, on_picture, control, 7u);
    NO_LAUNCH(0, surface, program, on_control, control, 7u);
    NO_LAUNCH(0, surface, program, parameters, on_picture, 7u);
    NO_LAUNCH(0, surface, program, parameters, none, 7u);
    NO_LAUNCH(0, surface, program, parameters, control, 0u);
#undef NO_LAUNCH
    printf("capture launches: both planes put each buffer in its carried slot; %u launches "
           "refused\n", refusals);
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
        compare_size(sizes[i][0], sizes[i][1], 64, 0);
    /* A caller's own layout: a wider pitch and a chroma plane further on. */
    compare_size(80, 34, 256, 4096);
    compare_size(1280, 800, 512, 1024);
    capture_checks();
    capture_launches();
    puts("capture colour pass: PASS");
    return 0;
}
