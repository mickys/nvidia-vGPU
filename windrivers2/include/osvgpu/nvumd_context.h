/* SPDX-License-Identifier: MIT */
/* The private data NVIDIA's 539.72 nvcuda64.dll passes to
 * D3DKMTCreateContextVirtual for a CUDA context (cards #598, #603): a 0xDC1-byte
 * blob with the request header of nvumd_record.h ("NVDA", version 0x00010004,
 * size, "NV**") and type 5 at 0x10.
 *
 * At 0x30 it lists the context's other CUDA connections, one u64 each, ended by
 * a zero u64. Measured with CUDA_DEVICE_MAX_CONNECTIONS = 1, 2 and the default
 * 8: 0, 1 and 7 entries, each 0x0100FF00_00000400, and zeros from the end of
 * the list to 0x128 (the next field the library writes). The meaning of the
 * entry's fields is not known, so only that value is accepted.
 *
 * The library also sends a 0xC68-byte variant (hardware queues, version
 * 0x00010000) with no such list; it and any other NVDA size have no other
 * connections. */
#ifndef OSVGPU_NVUMD_CONTEXT_H
#define OSVGPU_NVUMD_CONTEXT_H

#include <stddef.h>
#include <stdint.h>
#include "osvgpu/nvumd_record.h"

#define OSVGPU_NVUMD_CONTEXT_BYTES 0xdc1u
#define OSVGPU_NVUMD_CONTEXT_VERSION 0x00010004u
#define OSVGPU_NVUMD_CONTEXT_OFF_TYPE 0x10u
#define OSVGPU_NVUMD_CONTEXT_TYPE_CUDA 5u
#define OSVGPU_NVUMD_CONTEXT_OFF_LIST 0x30u
#define OSVGPU_NVUMD_CONTEXT_OFF_LIST_END 0x128u
#define OSVGPU_NVUMD_CONTEXT_ENTRY_LOW 0x00000400u
#define OSVGPU_NVUMD_CONTEXT_ENTRY_HIGH 0x0100ff00u
/* Other connections a context may list: the submit path takes at most 8
 * GPFIFO entries, one per connection. */
#define OSVGPU_NVUMD_CONTEXT_MAX_OTHERS 7u

enum {
    OSVGPU_NVUMD_CONTEXT_NONE = 0, /* not a 0xDC1 NVDA blob: no list */
    OSVGPU_NVUMD_CONTEXT_OK,       /* *others is the list's length */
    OSVGPU_NVUMD_CONTEXT_BAD,      /* a 0xDC1 blob that does not check */
};

static inline uint32_t osvgpu_nvumd_context_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

/* Reads only bytes [0, size). *others is 0 unless the result is OK. */
static inline int osvgpu_nvumd_context_parse(const void *blob, size_t size,
    uint32_t *others)
{
    const uint8_t *data = blob;
    uint32_t count = 0, offset;

    if (others == NULL)
        return OSVGPU_NVUMD_CONTEXT_BAD;
    *others = 0;
    if (blob == NULL || size < 4 ||
        osvgpu_nvumd_context_u32(data) != OSVGPU_NVUMD_MAGIC ||
        size != OSVGPU_NVUMD_CONTEXT_BYTES)
        return OSVGPU_NVUMD_CONTEXT_NONE;
    if (osvgpu_nvumd_context_u32(data + OSVGPU_NVUMD_OFF_VERSION) !=
            OSVGPU_NVUMD_CONTEXT_VERSION ||
        osvgpu_nvumd_context_u32(data + OSVGPU_NVUMD_OFF_SIZE) != size ||
        osvgpu_nvumd_context_u32(data + OSVGPU_NVUMD_OFF_TAG) !=
            OSVGPU_NVUMD_REQUEST_TAG ||
        osvgpu_nvumd_context_u32(data + OSVGPU_NVUMD_CONTEXT_OFF_TYPE) !=
            OSVGPU_NVUMD_CONTEXT_TYPE_CUDA)
        return OSVGPU_NVUMD_CONTEXT_BAD;
    /* The list and its terminator: at most MAX_OTHERS + 1 slots. */
    for (offset = OSVGPU_NVUMD_CONTEXT_OFF_LIST;; offset += 8u, ++count) {
        if (count > OSVGPU_NVUMD_CONTEXT_MAX_OTHERS)
            return OSVGPU_NVUMD_CONTEXT_BAD;
        const uint32_t low = osvgpu_nvumd_context_u32(data + offset);
        const uint32_t high = osvgpu_nvumd_context_u32(data + offset + 4u);
        if (low == 0 && high == 0)
            break;
        if (low != OSVGPU_NVUMD_CONTEXT_ENTRY_LOW ||
            high != OSVGPU_NVUMD_CONTEXT_ENTRY_HIGH)
            return OSVGPU_NVUMD_CONTEXT_BAD;
    }
    /* Nothing after the terminator up to the next field. */
    for (offset += 8u; offset < OSVGPU_NVUMD_CONTEXT_OFF_LIST_END; ++offset)
        if (data[offset] != 0)
            return OSVGPU_NVUMD_CONTEXT_BAD;
    *others = count;
    return OSVGPU_NVUMD_CONTEXT_OK;
}

#endif
