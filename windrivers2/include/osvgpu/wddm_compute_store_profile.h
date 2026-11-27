/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_STORE_PROFILE_H
#define OSVGPU_WDDM_COMPUTE_STORE_PROFILE_H

#include "osvgpu/spirv_compute.h"

#define OSVGPU_COMPUTE_STORE_GPRS 24u
#define OSVGPU_COMPUTE_STORE_OFFSET 12u

/* Single-entry SM89 allow-list: writeResult from tests/spirv/compute.spvasm,
 * SHA-256 17105169d3dc1383e9a4261f43ededc230fa3f75b8c6120e5dceb739649fa4c3.
 * The first instruction is at byte zero. The miniport always executes
 * this immutable copy, including when the input backing is writable. */
static const uint8_t osvgpu_compute_store_fixture[] = {
    0xb9, 0x7a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x02, 0x0e, 0x00,
    0x02, 0x78, 0x00, 0x00, 0x3c, 0x00, 0x00, 0x00, 0x00, 0x0f, 0x00, 0x00, 0x00, 0xc6, 0x0f, 0x00,
    0xb9, 0x7a, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00, 0x44, 0x0e, 0x00,
    0x86, 0x79, 0x00, 0xff, 0x00, 0x0c, 0x00, 0x00, 0x00, 0xe9, 0x10, 0x08, 0x00, 0xc4, 0x31, 0x00,
    0x4d, 0x79, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x03, 0x00, 0xc2, 0x1f, 0x00,
};

static inline int osvgpu_wddm_compute_store_code_matches(
    const uint8_t *code, size_t bytes)
{
    if (!code || bytes != sizeof(osvgpu_compute_store_fixture))
        return 0;
    for (size_t i = 0; i < sizeof(osvgpu_compute_store_fixture); ++i)
        if (code[i] != osvgpu_compute_store_fixture[i])
            return 0;
    return 1;
}

/* The caller must also validate the packet envelope and allocation ranges. */
static inline int osvgpu_wddm_compute_store_shape(
    uint32_t code_bytes, uint32_t gprs, uint32_t storage_offset)
{
    return code_bytes == sizeof(osvgpu_compute_store_fixture) &&
        gprs == OSVGPU_COMPUTE_STORE_GPRS &&
        storage_offset == OSVGPU_COMPUTE_STORE_OFFSET;
}

static inline int osvgpu_wddm_compute_store_matches(
    const struct osvgpu_spirv_compute *compute)
{
    if (osvgpu_validate_spirv_compute_metadata(compute) ||
        !osvgpu_wddm_compute_store_shape(compute->program.code_bytes,
            compute->program.gprs, compute->storage_offset))
        return 0;

    return osvgpu_wddm_compute_store_code_matches(
        (const uint8_t *)compute->program.code, compute->program.code_bytes);
}

#endif
