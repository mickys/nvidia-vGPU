/* SPDX-License-Identifier: MIT */
#include "vulkan_fake_miniport.h"
#include "osvgpu/wire.h"
#include <string.h>

typedef struct copy_surfaces {
    uint64_t source_base, destination_base;
    uint32_t source_pitch, destination_pitch, source_x, destination_x, count;
} copy_surfaces;

/* Register state of one launch, read from the encoder's method stream. */
static int decode_rectangle(const uint32_t *push, copy_surfaces *out)
{
    uint32_t registers[0x900 / 4];
    memset(registers, 0, sizeof(registers));
    for (uint32_t at = 0; at < OSVGPU_TWOD_COPY_DWORDS;) {
        const uint32_t header = push[at++];
        const uint32_t method = header & 0x1fffu, count = (header >> 16) & 0x1fffu;
        if ((header & 0xe0000000u) != 0x20000000u || method + count > 0x900 / 4 ||
            count > OSVGPU_TWOD_COPY_DWORDS - at)
            return 0;
        for (uint32_t i = 0; i < count; ++i) registers[method + i] = push[at++];
    }
    out->source_base = ((uint64_t)registers[0x250 / 4] << 32) | registers[0x254 / 4];
    out->destination_base = ((uint64_t)registers[0x220 / 4] << 32) | registers[0x224 / 4];
    out->source_pitch = registers[0x244 / 4];
    out->destination_pitch = registers[0x214 / 4];
    out->source_x = registers[0x8d4 / 4];
    out->destination_x = registers[0x8b0 / 4];
    out->count = registers[0x8b8 / 4];
    return 1;
}

static copy_surfaces released_surfaces(uint64_t source, uint64_t destination, uint32_t bytes)
{
    copy_surfaces s;
    s.source_x = (uint32_t)(source & 63u);
    s.destination_x = (uint32_t)(destination & 63u);
    s.source_base = source & ~63ull;
    s.destination_base = destination & ~63ull;
    s.source_pitch = (s.source_x + bytes + 63u) & ~63u;
    s.destination_pitch = (s.destination_x + bytes + 63u) & ~63u;
    s.count = bytes;
    return s;
}

static int surface_inside(const osvgpu_fake_buffer *buffer, uint64_t base, uint32_t pitch)
{
    return base >= buffer->gpu_va && pitch <= buffer->bytes &&
        base - buffer->gpu_va <= buffer->bytes - pitch;
}

static int execute(const osvgpu_fake_buffer *source, const osvgpu_fake_buffer *destination,
    const copy_surfaces *s)
{
    if (!surface_inside(source, s->source_base, s->source_pitch) ||
        !surface_inside(destination, s->destination_base, s->destination_pitch) ||
        s->source_x + s->count > s->source_pitch ||
        s->destination_x + s->count > s->destination_pitch)
        return 0;
    memcpy(destination->backing + (s->destination_base - destination->gpu_va) + s->destination_x,
        source->backing + (s->source_base - source->gpu_va) + s->source_x, s->count);
    return 1;
}

int osvgpu_fake_copy(int released, const osvgpu_fake_buffer *source,
    const osvgpu_fake_buffer *destination, uint32_t source_offset,
    uint32_t destination_offset, uint32_t bytes, uint32_t *rectangles)
{
    *rectangles = 0;
    if (!bytes || bytes > OSVGPU_TWOD_BYTE_COPY_MAX || source_offset > source->bytes ||
        bytes > source->bytes - source_offset || destination_offset > destination->bytes ||
        bytes > destination->bytes - destination_offset)
        return OSVGPU_FAKE_COPY_REFUSED;
    const uint64_t from = source->gpu_va + source_offset;
    const uint64_t to = destination->gpu_va + destination_offset;
    if (from < to + bytes && to < from + bytes)
        return OSVGPU_FAKE_COPY_REFUSED;
    if (released) {
        const copy_surfaces s = released_surfaces(from, to, bytes);
        if (((s.source_base | s.destination_base | s.source_pitch |
                s.destination_pitch) & 127u))
            return OSVGPU_FAKE_COPY_FAULT;
        /* The 357 surface of an on-grid packet is inside page-sized backing. */
        if (!execute(source, destination, &s)) return OSVGPU_FAKE_COPY_FAULT;
        *rectangles = 1;
        return OSVGPU_FAKE_COPY_DONE;
    }
    const osvgpu_twod_buffer source_view = {source->gpu_va, source->bytes};
    const osvgpu_twod_buffer destination_view = {destination->gpu_va, destination->bytes};
    uint32_t push[OSVGPU_TWOD_BYTE_COPY_DWORDS];
    size_t words = 0;
    if (osvgpu_encode_twod_bytes(&source_view, &destination_view, source_offset,
            destination_offset, bytes, push, OSVGPU_TWOD_BYTE_COPY_DWORDS, &words) != OSVGPU_OK)
        return OSVGPU_FAKE_COPY_REFUSED;
    for (size_t at = 0; at < words; at += OSVGPU_TWOD_COPY_DWORDS) {
        copy_surfaces s;
        if (!decode_rectangle(push + at, &s) || !execute(source, destination, &s))
            return OSVGPU_FAKE_COPY_FAULT;
        ++*rectangles;
    }
    return OSVGPU_FAKE_COPY_DONE;
}

int osvgpu_fake_same_geometry(uint32_t source_offset, uint32_t destination_offset,
    uint32_t bytes)
{
    const osvgpu_twod_buffer source = {0x3200000000ull, 1u << 24};
    const osvgpu_twod_buffer destination = {0x3300000000ull, 1u << 24};
    uint32_t push[OSVGPU_TWOD_BYTE_COPY_DWORDS];
    size_t words = 0;
    copy_surfaces fixed;
    if (osvgpu_encode_twod_bytes(&source, &destination, source_offset, destination_offset,
            bytes, push, OSVGPU_TWOD_BYTE_COPY_DWORDS, &words) != OSVGPU_OK ||
        words != OSVGPU_TWOD_COPY_DWORDS || !decode_rectangle(push, &fixed))
        return 0;
    const copy_surfaces old = released_surfaces(source.gpu_va + source_offset,
        destination.gpu_va + destination_offset, bytes);
    return old.source_base == fixed.source_base &&
        old.destination_base == fixed.destination_base &&
        old.source_pitch == fixed.source_pitch &&
        old.destination_pitch == fixed.destination_pitch &&
        old.source_x == fixed.source_x && old.destination_x == fixed.destination_x &&
        old.count == fixed.count;
}
