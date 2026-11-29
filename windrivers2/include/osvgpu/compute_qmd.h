/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_COMPUTE_QMD_H
#define OSVGPU_COMPUTE_QMD_H

#include <stdint.h>
#include <string.h>
#include "osvgpu/wire.h"

/* Ada QMDV03_00 with CB0.
 * Addresses are GPU virtual addresses in the same channel address space. */
struct osvgpu_compute_qmd_input {
    uint64_t qmd_gpu_va, program_gpu_va, cb0_gpu_va;
    uint32_t program_bytes, cb0_bytes, gprs;
    uint16_t smem_min_kb, smem_target_kb, smem_max_kb;
    /* Zero address disables release; otherwise write one 32-bit payload. */
    uint64_t completion_gpu_va;
    uint32_t completion_payload;
    uint32_t shared_bytes, barriers, local_bytes;
};

static inline int osvgpu_ada_smem_carveout(uint16_t size_kb)
{
    static const uint16_t supported[] = {0, 8, 16, 32, 64, 100};
    for (unsigned i = 0; i < sizeof(supported) / sizeof(supported[0]); ++i)
        if (size_kb == supported[i]) return 1;
    return 0;
}

static inline void osvgpu_qmd_set_bits(uint32_t *words, unsigned start,
    unsigned width, uint64_t value)
{
    for (unsigned i = 0; i < width; ++i)
        if ((value >> i) & 1u)
            words[(start + i) / 32] |= UINT32_C(1) << ((start + i) % 32);
}

static inline int osvgpu_encode_ada_compute_qmd_workgroup(
    const struct osvgpu_compute_qmd_input *input, const uint32_t groups[3],
    const uint32_t local[3], uint32_t output[64])
{
    const uint64_t limit = OSVGPU_GPFIFO_GPU_VA_LIMIT;
    if (!input || !output || !groups || !local) return OSVGPU_ERR_ARGUMENT;
    if (!groups[0] || !groups[1] || !groups[2] ||
        groups[1] > UINT16_MAX || groups[2] > UINT16_MAX ||
        !local[0] || local[0] > 1024 ||
        !local[1] || local[1] > 1024 ||
        !local[2] || local[2] > 64 ||
        local[0] * local[1] * local[2] > 1024)
        return OSVGPU_ERR_RANGE;
    if (!input->qmd_gpu_va || (input->qmd_gpu_va & 255u) ||
        input->qmd_gpu_va >= limit || 256 > limit - input->qmd_gpu_va ||
        !input->program_gpu_va || (input->program_gpu_va & 15u) ||
        input->program_gpu_va >= limit || !input->program_bytes ||
        (input->program_bytes & 15u) ||
        input->program_bytes > limit - input->program_gpu_va ||
        !input->cb0_gpu_va || (input->cb0_gpu_va & 15u) ||
        input->cb0_gpu_va >= limit || input->cb0_bytes < 16 ||
        (input->cb0_bytes & 15u) || input->cb0_bytes > 8191u * 16u ||
        input->cb0_bytes > limit - input->cb0_gpu_va ||
        !input->gprs || input->gprs > 255 ||
        input->shared_bytes > (uint32_t)input->smem_min_kb * 1024u ||
        (input->shared_bytes & 255u) || input->barriers > 16 ||
        input->local_bytes > 0xffffffu || (input->local_bytes & 15u) ||
        input->smem_min_kb > input->smem_target_kb ||
        input->smem_target_kb > input->smem_max_kb ||
        !osvgpu_ada_smem_carveout(input->smem_min_kb) ||
        !osvgpu_ada_smem_carveout(input->smem_target_kb) ||
        !osvgpu_ada_smem_carveout(input->smem_max_kb))
        return OSVGPU_ERR_RANGE;
    if ((input->qmd_gpu_va < input->program_gpu_va + input->program_bytes &&
         input->program_gpu_va < input->qmd_gpu_va + 256u) ||
        (input->qmd_gpu_va < input->cb0_gpu_va + input->cb0_bytes &&
         input->cb0_gpu_va < input->qmd_gpu_va + 256u) ||
        (input->program_gpu_va < input->cb0_gpu_va + input->cb0_bytes &&
         input->cb0_gpu_va < input->program_gpu_va + input->program_bytes))
        return OSVGPU_ERR_RANGE;

    if (input->completion_gpu_va &&
        ((input->completion_gpu_va & 3u) ||
         input->completion_gpu_va >= limit ||
         4u > limit - input->completion_gpu_va ||
         (input->completion_gpu_va < input->qmd_gpu_va + 256u &&
          input->qmd_gpu_va < input->completion_gpu_va + 4u) ||
         (input->completion_gpu_va < input->program_gpu_va + input->program_bytes &&
          input->program_gpu_va < input->completion_gpu_va + 4u) ||
         (input->completion_gpu_va < input->cb0_gpu_va + input->cb0_bytes &&
          input->cb0_gpu_va < input->completion_gpu_va + 4u)))
        return OSVGPU_ERR_RANGE;

    uint32_t words[64] = {0};
    if (input->completion_gpu_va) {
        osvgpu_qmd_set_bits(words, 768, 40, input->completion_gpu_va);
        osvgpu_qmd_set_bits(words, 819, 1, 1); /* FE_SYSMEMBAR */
        osvgpu_qmd_set_bits(words, 823, 1, 1); /* release enable */
        osvgpu_qmd_set_bits(words, 830, 2, 1); /* one word */
        osvgpu_qmd_set_bits(words, 832, 32, input->completion_payload);
    }
    osvgpu_qmd_set_bits(words, 580, 4, 3); /* QMDV03_00 */
    osvgpu_qmd_set_bits(words, 378, 1, 1); /* no API-visible call limit */
    osvgpu_qmd_set_bits(words, 134, 1, 1); /* global caching */
    /* Every launch reuses the CB0 address with new contents. Without this the
     * GPU keeps the previous launch's constants when no other work intervenes. */
    osvgpu_qmd_set_bits(words, 191, 1, 1); /* invalidate shader constant cache */
    osvgpu_qmd_set_bits(words, 384, 32, groups[0]); /* CTA raster width */
    osvgpu_qmd_set_bits(words, 416, 16, groups[1]); /* CTA raster height */
    osvgpu_qmd_set_bits(words, 448, 16, groups[2]); /* CTA raster depth */
    osvgpu_qmd_set_bits(words, 592, 16, local[0]);
    osvgpu_qmd_set_bits(words, 608, 16, local[1]);
    osvgpu_qmd_set_bits(words, 624, 16, local[2]);
    osvgpu_qmd_set_bits(words, 648, 9, input->gprs);
    osvgpu_qmd_set_bits(words, 544, 18, input->shared_bytes);
    osvgpu_qmd_set_bits(words, 736, 24, input->local_bytes); /* local low size in bytes */
    osvgpu_qmd_set_bits(words, 763, 5, input->barriers);
    osvgpu_qmd_set_bits(words, 562, 6, input->smem_min_kb / 4u + 1u);
    osvgpu_qmd_set_bits(words, 569, 6, input->smem_max_kb / 4u + 1u);
    osvgpu_qmd_set_bits(words, 657, 6, input->smem_target_kb / 4u + 1u);
    osvgpu_qmd_set_bits(words, 640, 1, 1); /* CB0 valid */
    osvgpu_qmd_set_bits(words, 1024, 32, input->cb0_gpu_va);
    osvgpu_qmd_set_bits(words, 1056, 17, input->cb0_gpu_va >> 32);
    osvgpu_qmd_set_bits(words, 1075, 13, input->cb0_bytes >> 4);
    osvgpu_qmd_set_bits(words, 1536, 32, input->program_gpu_va);
    osvgpu_qmd_set_bits(words, 1568, 17, input->program_gpu_va >> 32);
    memcpy(output, words, sizeof(words));
    return OSVGPU_OK;
}

static inline int osvgpu_encode_ada_compute_qmd_grid(
    const struct osvgpu_compute_qmd_input *input, const uint32_t groups[3],
    uint32_t local_x, uint32_t output[64])
{
    const uint32_t local[] = {local_x, 1, 1};
    return osvgpu_encode_ada_compute_qmd_workgroup(input, groups, local, output);
}

static inline int osvgpu_encode_ada_compute_qmd(
    const struct osvgpu_compute_qmd_input *input, uint32_t output[64])
{
    const uint32_t groups[] = {1, 1, 1};
    return osvgpu_encode_ada_compute_qmd_grid(input, groups, 1, output);
}

static inline int osvgpu_encode_ada_compute_grid_qmd(
    const struct osvgpu_compute_qmd_input *input, uint32_t x, uint16_t y, uint16_t z,
    uint32_t output[64])
{
    const uint32_t groups[] = {x, y, z};
    return osvgpu_encode_ada_compute_qmd_grid(input, groups, 1, output);
}

/* Emit SET_OBJECT on the compute subchannel, QMD submission, and the Ada
 * invalidate/copy/schedule signal. This constructs GPU commands only; a KMD
 * caller must still own the channel, QMD/CB0 mappings and completion fence. */
static inline int osvgpu_encode_ada_compute_dispatch(uint64_t qmd_gpu_va,
    uint32_t *push, size_t capacity, size_t *written_dwords)
{
    enum { COMPUTE_SUBCHANNEL = 1, PUSH_DWORDS = 6 };
    uint32_t words[PUSH_DWORDS];
    if (!push || !written_dwords) return OSVGPU_ERR_ARGUMENT;
    if (!qmd_gpu_va || (qmd_gpu_va & 255u) ||
        qmd_gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        (qmd_gpu_va >> 8) > UINT32_MAX)
        return OSVGPU_ERR_RANGE;
    if (capacity < PUSH_DWORDS) return OSVGPU_ERR_RANGE;
    words[0] = 0x20010000u | (COMPUTE_SUBCHANNEL << 13); /* SET_OBJECT */
    words[1] = OSVGPU_ADA_COMPUTE_A;
    words[2] = 0x20010000u | (COMPUTE_SUBCHANNEL << 13) | (0x02b4u >> 2);
    words[3] = (uint32_t)(qmd_gpu_va >> 8); /* SEND_PCAS_A */
    words[4] = 0x20010000u | (COMPUTE_SUBCHANNEL << 13) | (0x02c0u >> 2);
    words[5] = 3u; /* SEND_SIGNALING_PCAS2_B: invalidate, copy, schedule */
    memcpy(push, words, sizeof(words));
    *written_dwords = PUSH_DWORDS;
    return OSVGPU_OK;
}

/* SM89 generic shared and local address windows, each 16 MiB. Keep the
 * entire interval out of the process VAS mappings. */
#define OSVGPU_ADA_SHARED_WINDOW_BASE UINT64_C(0xfe000000)
#define OSVGPU_ADA_LOCAL_WINDOW_BASE UINT64_C(0xff000000)
#define OSVGPU_ADA_WINDOW_BYTES UINT64_C(0x01000000)
#define OSVGPU_ADA_WINDOW_DISPATCH_DWORDS 12u
#define OSVGPU_ADA_IMAGE_DISPATCH_DWORDS 18u

static inline int osvgpu_ada_compute_windows_exclude(uint64_t va, uint64_t bytes)
{
    return va >= OSVGPU_ADA_LOCAL_WINDOW_BASE + OSVGPU_ADA_WINDOW_BYTES ||
        (va < OSVGPU_ADA_SHARED_WINDOW_BASE && bytes <= OSVGPU_ADA_SHARED_WINDOW_BASE - va);
}

static inline int osvgpu_encode_ada_compute_window_dispatch(uint64_t qmd_gpu_va,
    uint32_t *push, size_t capacity, size_t *written_dwords)
{
    if (!push || !written_dwords) return OSVGPU_ERR_ARGUMENT;
    if (capacity < OSVGPU_ADA_WINDOW_DISPATCH_DWORDS) return OSVGPU_ERR_RANGE;

    uint32_t words[OSVGPU_ADA_WINDOW_DISPATCH_DWORDS];
    size_t dispatch_dwords;
    const int status = osvgpu_encode_ada_compute_dispatch(qmd_gpu_va, words,
        OSVGPU_ADA_WINDOW_DISPATCH_DWORDS, &dispatch_dwords);
    if (status != OSVGPU_OK) return status;

    /* Program the two A/B method pairs after SET_OBJECT and before PCAS. */
    memmove(words + 8, words + 2, (dispatch_dwords - 2) * sizeof(*words));
    words[2] = 0x20022000u | (0x02a0u >> 2); /* SET_SHADER_SHARED_MEMORY_WINDOW_A/B */
    words[3] = (uint32_t)(OSVGPU_ADA_SHARED_WINDOW_BASE >> 32);
    words[4] = (uint32_t)OSVGPU_ADA_SHARED_WINDOW_BASE;
    words[5] = 0x20022000u | (0x07b0u >> 2); /* SET_SHADER_LOCAL_MEMORY_WINDOW_A/B */
    words[6] = (uint32_t)(OSVGPU_ADA_LOCAL_WINDOW_BASE >> 32);
    words[7] = (uint32_t)OSVGPU_ADA_LOCAL_WINDOW_BASE;
    memcpy(push, words, sizeof(words));
    *written_dwords = OSVGPU_ADA_WINDOW_DISPATCH_DWORDS;
    return OSVGPU_OK;
}

#endif
