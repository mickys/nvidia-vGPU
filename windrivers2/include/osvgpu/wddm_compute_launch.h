/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_LAUNCH_H
#define OSVGPU_WDDM_COMPUTE_LAUNCH_H
#include <stddef.h>

#include "osvgpu/compute_qmd.h"
#include "osvgpu/spirv_compute.h"

struct osvgpu_wddm_compute_range {
    uint64_t va, bytes;
};

static inline int osvgpu_wddm_compute_range_valid(
    struct osvgpu_wddm_compute_range range, uint64_t alignment)
{
    return range.va && range.bytes && range.va % alignment == 0 &&
        range.va < OSVGPU_GPFIFO_GPU_VA_LIMIT &&
        range.bytes <= OSVGPU_GPFIFO_GPU_VA_LIMIT - range.va;
}

static inline int osvgpu_wddm_compute_ranges_overlap(
    struct osvgpu_wddm_compute_range a, struct osvgpu_wddm_compute_range b)
{
    return a.va < b.va + b.bytes && b.va < a.va + a.bytes;
}

/* Only call with a validated packet and scheduler-resolved allocation ranges. */
static inline int osvgpu_wddm_compute_validate_backing(
    const struct osvgpu_wddm_compute_prepare *packet,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage)
{
    return osvgpu_wddm_compute_range_valid(code, 16) &&
        osvgpu_wddm_compute_range_valid(storage, 4) &&
        packet->code_bytes <= code.bytes &&
        ((uint64_t)packet->first_element + packet->element_count) * 4u <= storage.bytes &&
        !osvgpu_wddm_compute_ranges_overlap(code, storage);
}

/* One kernel-owned, 256-byte-aligned GPU mapping holds these three regions.
 * Push words are staged separately for publication to the compute GPFIFO.
 * The caller owns mapping lifetime, cache visibility, and fence retirement. */
struct osvgpu_wddm_compute_control {
    uint32_t qmd[64];
    uint8_t cb0[16];
    uint32_t completion;
};

struct osvgpu_wddm_compute_launch {
    struct osvgpu_wddm_compute_control control;
    uint32_t push[6];
    size_t push_dwords;
};

static inline int osvgpu_wddm_build_compute_launch(
    const struct osvgpu_wddm_compute_prepare *packet,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage,
    struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, struct osvgpu_wddm_compute_launch *output)
{
    int status = osvgpu_validate_wddm_compute_prepare(packet, sizeof(*packet));
    if (status != OSVGPU_OK) return status;
    if (!output) return OSVGPU_ERR_ARGUMENT;
    if (!completion_payload ||
        !osvgpu_wddm_compute_validate_backing(packet, code, storage) ||
        !osvgpu_wddm_compute_range_valid(control, 256) ||
        control.bytes < sizeof(struct osvgpu_wddm_compute_control) ||
        osvgpu_wddm_compute_ranges_overlap(control, code) ||
        osvgpu_wddm_compute_ranges_overlap(control, storage))
        return OSVGPU_ERR_RANGE;

    struct osvgpu_wddm_compute_launch launch = {0};
    const struct osvgpu_compute_qmd_input qmd = {
        .qmd_gpu_va = control.va,
        .program_gpu_va = code.va,
        .cb0_gpu_va = control.va + offsetof(struct osvgpu_wddm_compute_control, cb0),
        .program_bytes = packet->code_bytes,
        .cb0_bytes = sizeof(launch.control.cb0),
        .gprs = packet->gprs,
        .completion_gpu_va = control.va +
            offsetof(struct osvgpu_wddm_compute_control, completion),
        .completion_payload = completion_payload,
    };

    status = osvgpu_encode_ada_compute_grid_qmd(&qmd, packet->group_count[0],
        (uint16_t)packet->group_count[1], (uint16_t)packet->group_count[2], launch.control.qmd);
    if (status != OSVGPU_OK) return status;
    status = osvgpu_encode_ada_compute_dispatch(control.va, launch.push,
        sizeof(launch.push) / sizeof(launch.push[0]), &launch.push_dwords);
    if (status != OSVGPU_OK) return status;

    /* The instruction adds the compiled member offset to the view base. */
    const uint64_t storage_base = storage.va + (uint64_t)packet->first_element * 4u;
    for (unsigned i = 0; i < 8; ++i)
        launch.control.cb0[i] = (uint8_t)(storage_base >> (8 * i));

    *output = launch;
    return OSVGPU_OK;
}

#endif
