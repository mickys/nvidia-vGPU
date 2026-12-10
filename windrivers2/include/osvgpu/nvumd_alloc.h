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

#include "osvgpu/nvumd_record.h" /* OSVGPU_NVUMD_REQUEST_TAG */

#define OSVGPU_NVUMD_ALLOC_DESC_BYTES 0x24Eu
#define OSVGPU_NVUMD_SIGNATURE 0x4E564441u        /* "NVDA" */
#define OSVGPU_NVUMD_ALLOC_VERSION 0x00010004u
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

/* Card #609, PROVISIONAL and behaviour-derived; used only in the discovery
 * build (OSVGPU_DIAGNOSTIC_NVESC_DISCOVER). c02 run 9 call #216
 * (partd-v2-run9-nvenc): inside nvEncOpenEncodeSessionEx the library asked
 * for one allocation with CreateResource, no pSystemMem, and a 0x24E
 * descriptor of kind 0x80. That is the only kind-0x80 descriptor in our
 * evidence, and it does not follow the measured rules of the two kinds
 * above (#596 FINDINGS):
 * - both size fields are 0: u64 0xC6 and u64 0x10E;
 * - 0x28 = 0x72 (else 0x42); 0xB2 = 3 (else 2); 0xC4, 0x108 and 0x1D0 = 0
 *   (else 0x20);
 * - u64 0x96 / 0x9E hold a range, 0x1_0000_0000 .. 0xFF_7FF0_0000 inclusive,
 *   where the fixed-VA buffers carry start and end;
 * - the one byte count present is the u32 at 0x30 = 0x1000, which is 0 in
 *   every accepted descriptor (the u32 at 0x34 = 0x10).
 * So the size is a GUESS: the u32 at 0x30. It is admitted only in exactly
 * that shape: kind 0x80, both measured size fields 0, a nonzero u32 at 0x30
 * of at most 64 KiB. Its pages are the driver's, as for kind 0x800. */
#define OSVGPU_NVUMD_ALLOC_KIND_PROVISIONAL_80 0x00000080u
#define OSVGPU_NVUMD_ALLOC_KIND80_SIZE_OFFSET 0x30u
#define OSVGPU_NVUMD_ALLOC_SIZE2_OFFSET 0x10Eu
#define OSVGPU_NVUMD_ALLOC_KIND80_MAX_BYTES 0x10000u
/* 609/3: the miniport backs an admitted kind-0x80 object with this many
 * driver pages (zero-filled), not the u32 at 0x30. Run 10 locked it (#241)
 * and the caller faulted after its last kernel call; the u32 at 0x30 (0x1000)
 * equals the descriptor's page-size fields 0xC2/0x106 (0x200000 in all 27
 * other run-10 descriptors), so it may not be a size at all. 1 MiB is a
 * GENEROUS GUESS to see whether a larger buffer gets the caller further. */
#define OSVGPU_NVUMD_ALLOC_KIND80_BACKING_BYTES 0x100000u
#ifndef OSVGPU_NVUMD_ALLOC_KIND80_609
#define OSVGPU_NVUMD_ALLOC_KIND80_609 1 /* 0 only in the revert control */
#endif

static __inline int osvgpu_nvumd_alloc_parse_kind80(const unsigned char *desc, unsigned int bytes,
                                                    unsigned long long *size)
{
    unsigned int kind = 0, i;
    unsigned long long ignored = 0, value = 0;

    /* The common check fails on the kind, by design; it sets the kind only
     * once the header (signature, version, size, tag) has passed. */
    if (osvgpu_nvumd_alloc_parse(desc, bytes, &kind, &ignored) == 0 ||
        kind != OSVGPU_NVUMD_ALLOC_KIND_PROVISIONAL_80)
        return 1;
    for (i = 0; i < 8; ++i)
        if (desc[OSVGPU_NVUMD_ALLOC_SIZE_OFFSET + i] || desc[OSVGPU_NVUMD_ALLOC_SIZE2_OFFSET + i])
            return 1;
    for (i = 4; i-- > 0;)
        value = value << 8 | desc[OSVGPU_NVUMD_ALLOC_KIND80_SIZE_OFFSET + i];
    if (value == 0 || value > OSVGPU_NVUMD_ALLOC_KIND80_MAX_BYTES)
        return 1;
    *size = value;
    return 0;
}

/* 609/4, discovery build only (OSVGPU_DIAGNOSTIC_NVESC_DISCOVER): where a
 * per-process space's own channel pages (GPFIFO, push) go. Left to the host,
 * the first one lands at 0x1_0000_0000 (card #175), which VidMm, not knowing
 * it, hands to the library: c02 runs 10 and 11b map the kind-0x80 object there
 * (Map #217 / #212, min 0x1_0000_0000) and the host refuses the map with
 * NV_ERR_NO_MEMORY (0x51), after which the space is dropped and the next submit
 * is refused. Instead each alias is reserved at a fixed address in the top
 * 2 GiB below 1 TiB, which the library's own range (max 0xFF_7FF0_0000) leaves
 * out: one 256 KiB slot per alias handle (card #150: the host takes 256 KiB
 * aligned starts). Two aliases of one space whose handles differ by a
 * multiple of 0x2000 would collide; the host then refuses the second. */
#define OSVGPU_NVUMD_FIXED_ALIAS_BASE 0xFF80000000ull
#define OSVGPU_NVUMD_FIXED_ALIAS_SLOT 0x40000ull
#define OSVGPU_NVUMD_FIXED_ALIAS_SLOTS 0x2000u
#ifndef OSVGPU_NVUMD_FIXED_ALIAS_609
#define OSVGPU_NVUMD_FIXED_ALIAS_609 1 /* 0 only in the revert control */
#endif

static __inline unsigned long long osvgpu_nvumd_fixed_alias_va(unsigned int handle)
{
    return OSVGPU_NVUMD_FIXED_ALIAS_BASE +
           (unsigned long long)(handle % OSVGPU_NVUMD_FIXED_ALIAS_SLOTS) *
               OSVGPU_NVUMD_FIXED_ALIAS_SLOT;
}

#endif
