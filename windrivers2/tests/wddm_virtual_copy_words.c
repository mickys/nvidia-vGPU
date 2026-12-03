/* SPDX-License-Identifier: MIT */
/* C side of test_wddm_virtual_native --copy (card #264): the FERMI_TWOD_A byte
 * copy words, from the encoder the D3D12 user-mode driver uses, the release
 * the D3D12 queue uses, and the two looks at the copied bytes. */
#include <string.h>
#include "osvgpu/wire.h"
#include "wddm_virtual_copy_words.h"

int osvgpu_native_copy_push(const struct osvgpu_native_copy_layout *layout,
    uint32_t *push, size_t capacity, size_t *written)
{
    const osvgpu_twod_buffer source = {layout->source_va, layout->buffer_bytes};
    const osvgpu_twod_buffer destination = {layout->target_va, layout->buffer_bytes};
    size_t n = 0;
    if (capacity < OSVGPU_TWOD_COPY_DWORDS + OSVGPU_HOST_SEMA_DWORDS ||
        osvgpu_encode_twod_bytes(&source, &destination, layout->source_offset,
            layout->destination_offset, layout->bytes, push,
            capacity - OSVGPU_HOST_SEMA_DWORDS, &n) != OSVGPU_OK ||
        n != OSVGPU_TWOD_COPY_DWORDS)
        return -1;
    push[n++] = OSVGPU_HOST_SEMA_HDR;
    push[n++] = (uint32_t)(layout->target_va >> 32);
    push[n++] = (uint32_t)layout->target_va;
    push[n++] = layout->payload;
    push[n++] = OSVGPU_HOST_SEMA_D & ~(1u << 20);
    *written = n;
    return 0;
}

static void copy_look(const struct osvgpu_native_copy_layout *layout,
    const unsigned char *source, const volatile unsigned char *target,
    struct osvgpu_native_copy_look *look)
{
    look->release = *(const volatile uint32_t *)target;
    look->wrong = 0;
    look->first_wrong = layout->bytes;
    for (uint32_t i = 0; i < layout->bytes; ++i)
        if (target[layout->destination_offset + i] != source[layout->source_offset + i] &&
            !look->wrong++)
            look->first_wrong = i;
    look->guards = target[layout->destination_offset - 1u] == 0xa5u &&
        target[layout->destination_offset + layout->bytes] == 0xa5u;
}

int osvgpu_native_copy_run(const struct osvgpu_native_copy_io *io,
    const struct osvgpu_native_copy_layout *layout, unsigned char *source,
    volatile unsigned char *target, struct osvgpu_native_copy_result *result)
{
    uint32_t push[OSVGPU_TWOD_COPY_DWORDS + OSVGPU_HOST_SEMA_DWORDS];
    size_t n = 0;
    memset(result, 0, sizeof(*result));
    if (!layout->bytes || layout->destination_offset < 4u ||
        layout->source_offset < sizeof(push) ||
        layout->source_offset + (uint64_t)layout->bytes > layout->buffer_bytes ||
        layout->destination_offset + (uint64_t)layout->bytes >= layout->buffer_bytes ||
        osvgpu_native_copy_push(layout, push, sizeof(push) / sizeof(*push), &n))
        return 2;
    for (uint64_t i = 0; i < layout->buffer_bytes; ++i)
        target[i] = 0xa5u;
    for (uint32_t i = 0; i < layout->bytes; ++i)
        source[layout->source_offset + i] = (unsigned char)(i * 7u + 3u);
    memcpy(source, push, n * sizeof(*push));
    result->submitted = io->submit(io->context, (uint32_t)(n * sizeof(*push)));

    /* 1. When the release lands: its payload, then the bytes at once. */
    const volatile uint32_t *release = (const volatile uint32_t *)target;
    const uint64_t start = io->now_ms(io->context);
    while (result->submitted && !(result->release_seen = *release == layout->payload) &&
           io->now_ms(io->context) - start < layout->wait_ms)
        io->pause(io->context);
    result->release_ms = io->now_ms(io->context) - start;
    copy_look(layout, source, target, &result->at_release);

    /* 2. After the miniport's fence, on the same channel. */
    result->fenced = result->submitted && io->fence(io->context);
    copy_look(layout, source, target, &result->after_fence);
    result->active = io->active(io->context);

    result->at_release_pass = result->release_seen && !result->at_release.wrong &&
        result->at_release.guards;
    result->after_fence_pass = result->fenced &&
        result->after_fence.release == layout->payload && !result->after_fence.wrong &&
        result->after_fence.guards && result->active;
    return result->at_release_pass && result->after_fence_pass ? 0 : 1;
}
