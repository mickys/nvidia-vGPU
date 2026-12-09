/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_NVUMD_SUBMIT_H
#define OSVGPU_NVUMD_SUBMIT_H

#include "osvgpu/wire.h"

#define OSVGPU_NVUMD_SUBMIT_MAGIC 0x4e564441u
#define OSVGPU_NVUMD_SUBMIT_VERSION 0x00010004u

typedef struct osvgpu_nvumd_submit_entry {
    uint64_t address;
    uint32_t bytes;
    uint32_t high_flags;
} osvgpu_nvumd_submit_entry;

static inline uint32_t osvgpu_nvumd_submit_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int osvgpu_nvumd_submit_has_magic(const void *blob, size_t size)
{
    return blob != NULL && size >= 4 &&
        osvgpu_nvumd_submit_u32(blob) == OSVGPU_NVUMD_SUBMIT_MAGIC;
}

/* The private data NVIDIA's 539.72 nvcuda64.dll passes to D3DKMTSubmitCommand
 * (card #597): "NVDA", version 0x00010004, a zero, then at 0x0C the byte offset
 * of a GPFIFO entry list that runs to the end of the blob.
 *
 * At 0x178 a u32 counts the other CUDA connections (channels) the packet
 * waits for; that many {u32 1, u32 8 * k} pairs follow at 0x17C, k = 1..count.
 * Measured with CUDA_DEVICE_MAX_CONNECTIONS = 1, 2 and the default 8: count
 * 0, 1, 7 and 1, 2, 8 GPFIFO entries, one per connection in order; entry 0
 * carries the semaphore waits. The pair values are not checked here.
 *
 * Entry bit layout: NVIDIA open-gpu-kernel-modules 535.113.01,
 * src/common/sdk/nvidia/inc/class/clc56f.h (NVC56F_GP_ENTRY*):
 *   ENTRY0 FETCH 0:0 (1 = conditional), GET 31:2 (address bits 31:2);
 *   ENTRY1 GET_HI 7:0 (address bits 39:32), bit 8 undefined, LEVEL 9:9
 *   (1 = subroutine), LENGTH 30:10 (dwords), SYNC 31:31 (1 = wait).
 * Conditional fetch and bit 8 are refused; LEVEL and SYNC are kept in
 * high_flags. */
#define OSVGPU_NVUMD_GP_ENTRY1_FLAGS 0x80000200u /* SYNC | LEVEL */
#define OSVGPU_NVUMD_GP_ENTRY1_UNDEFINED 0x00000100u
#define OSVGPU_NVUMD_GP_ENTRY1_LENGTH_MASK 0x001fffffu /* after the shift */
#define OSVGPU_NVUMD_SUBMIT_WAITS_OFF 0x178u
#define OSVGPU_NVUMD_SUBMIT_WAIT_PAIRS_OFF 0x17cu

/* Returns the number of entries written to entries[], or zero if the blob is
 * not a well-formed list (the caller then ignores entries[]). Every entry is
 * dword-aligned, 1..OSVGPU_GPFIFO_MAX_DWORDS dwords long and ends at or below
 * gpuva_limit; entry i belongs to connection i. *connections is the count at
 * 0x178 plus one, which must equal the entry count and the wait table must
 * end at or before the list. */
static inline size_t osvgpu_nvumd_submit_parse(const void *blob, size_t size,
    uint64_t gpuva_limit, osvgpu_nvumd_submit_entry *entries, size_t capacity,
    uint32_t *connections)
{
    const uint8_t *data = blob;
    if (connections != NULL)
        *connections = 0;
    if (blob == NULL || entries == NULL || connections == NULL || size < 16 ||
        osvgpu_nvumd_submit_u32(data) != OSVGPU_NVUMD_SUBMIT_MAGIC ||
        osvgpu_nvumd_submit_u32(data + 4) != OSVGPU_NVUMD_SUBMIT_VERSION)
        return 0;

    const size_t offset = osvgpu_nvumd_submit_u32(data + 12);
    if (offset < 16 || offset >= size || (offset & 3u) != 0 ||
        ((size - offset) & 7u) != 0)
        return 0;
    const size_t count = (size - offset) / 8u;
    if (count == 0 || count > capacity)
        return 0;
    if (offset < OSVGPU_NVUMD_SUBMIT_WAIT_PAIRS_OFF)
        return 0;
    const uint32_t waits = osvgpu_nvumd_submit_u32(data +
        OSVGPU_NVUMD_SUBMIT_WAITS_OFF);
    if (waits != count - 1u ||
        (uint64_t)waits * 8u > offset - OSVGPU_NVUMD_SUBMIT_WAIT_PAIRS_OFF)
        return 0;

    const uint8_t *entry = data + offset;
    for (size_t i = 0; i < count; ++i, entry += 8) {
        const uint32_t low = osvgpu_nvumd_submit_u32(entry);
        const uint32_t high = osvgpu_nvumd_submit_u32(entry + 4);
        const uint32_t words = (high >> OSVGPU_GPFIFO_LENGTH_SHIFT) &
            OSVGPU_NVUMD_GP_ENTRY1_LENGTH_MASK;
        const uint64_t address = ((uint64_t)(high & 0xffu) << 32) | low;
        if ((low & 3u) != 0 || (high & OSVGPU_NVUMD_GP_ENTRY1_UNDEFINED) != 0 ||
            words == 0 || words > OSVGPU_GPFIFO_MAX_DWORDS ||
            address >= gpuva_limit ||
            (uint64_t)words * 4u > gpuva_limit - address)
            return 0;
        entries[i].address = address;
        entries[i].bytes = words * 4u; /* at most 0x3ffffc */
        entries[i].high_flags = high & OSVGPU_NVUMD_GP_ENTRY1_FLAGS;
    }
    *connections = waits + 1u;
    return count;
}

#endif
