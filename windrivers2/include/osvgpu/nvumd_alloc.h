/* SPDX-License-Identifier: MIT */
/* The allocation descriptor NVIDIA's 539.72 user-mode CUDA library passes as
 * the private data of D3DKMTCreateAllocation (card #596). Layout measured with
 * the library running on osvgpu.sys (tmp/runs/spike594/596/FINDINGS.md); no
 * NVIDIA header or binary is copied here. The structure is packed, so fields are
 * read at byte offsets.
 *
 *   0x00 u32  signature "NVDA"          0x04 u32 version 0x00010004
 *   0x08 u32  descriptor size 0x24E     0x0C u32 "NV**" (request)
 *   0x10 u32  kind: 0x800 = no caller memory, 0x01000000 = the caller passes
 *             pSystemMem and the GPU must map exactly those pages
 *   0xA6 u64  read back by the library after the call (kept as sent)
 *   0xC6 u64  size in bytes (also u32 at 0xC8 in 64 KiB units)
 */
#ifndef OSVGPU_NVUMD_ALLOC_H
#define OSVGPU_NVUMD_ALLOC_H

#define OSVGPU_NVUMD_ALLOC_DESC_BYTES 0x24Eu
#define OSVGPU_NVUMD_SIGNATURE 0x4E564441u        /* "NVDA" */
#define OSVGPU_NVUMD_ALLOC_VERSION 0x00010004u
#define OSVGPU_NVUMD_REQUEST_TAG 0x4e562a2au   /* "NV**"; same spelling as nvumd_record.h */
#define OSVGPU_NVUMD_ALLOC_KIND_OFFSET 0x10u
#define OSVGPU_NVUMD_ALLOC_SIZE_OFFSET 0xC6u
#define OSVGPU_NVUMD_ALLOC_KIND_DEVICE 0x00000800u
#define OSVGPU_NVUMD_ALLOC_KIND_SYSTEM 0x01000000u

/* 0 and the byte size, or nonzero if the descriptor is not one of the two
 * measured kinds. Page alignment and the page limit are the caller's checks. */
static __inline int osvgpu_nvumd_alloc_parse(const unsigned char *desc, unsigned int bytes,
                                             unsigned int *kind, unsigned long long *size)
{
    unsigned int header[4];
    unsigned long long value = 0;
    unsigned int i;
    if (desc == 0 || bytes != OSVGPU_NVUMD_ALLOC_DESC_BYTES)
        return 1;
    for (i = 0; i < 4; ++i)
        header[i] = (unsigned int)desc[i * 4] | (unsigned int)desc[i * 4 + 1] << 8 |
                    (unsigned int)desc[i * 4 + 2] << 16 | (unsigned int)desc[i * 4 + 3] << 24;
    if (header[0] != OSVGPU_NVUMD_SIGNATURE || header[1] != OSVGPU_NVUMD_ALLOC_VERSION ||
        header[2] != OSVGPU_NVUMD_ALLOC_DESC_BYTES || header[3] != OSVGPU_NVUMD_REQUEST_TAG)
        return 1;
    *kind = (unsigned int)desc[OSVGPU_NVUMD_ALLOC_KIND_OFFSET] |
            (unsigned int)desc[OSVGPU_NVUMD_ALLOC_KIND_OFFSET + 1] << 8 |
            (unsigned int)desc[OSVGPU_NVUMD_ALLOC_KIND_OFFSET + 2] << 16 |
            (unsigned int)desc[OSVGPU_NVUMD_ALLOC_KIND_OFFSET + 3] << 24;
    if (*kind != OSVGPU_NVUMD_ALLOC_KIND_DEVICE && *kind != OSVGPU_NVUMD_ALLOC_KIND_SYSTEM)
        return 1;
    for (i = 8; i-- > 0;)
        value = value << 8 | desc[OSVGPU_NVUMD_ALLOC_SIZE_OFFSET + i];
    if (value == 0)
        return 1;
    *size = value;
    return 0;
}

#endif
