/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_GENERAL_H
#define OSVGPU_WDDM_COMPUTE_GENERAL_H

#include "osvgpu/wddm_compute_general_protocol.h"
#include "osvgpu/wddm_compute_launch.h"
#include "osvgpu/wddm_compute_storage_image.h"

static inline int osvgpu_build_wddm_compute_general(
    const struct osvgpu_wddm_compute_general *packet,
    const struct osvgpu_wddm_compute_range *allocations, size_t allocation_count,
    struct osvgpu_wddm_compute_range program, struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, struct osvgpu_wddm_compute_launch *output)
{
    int status = osvgpu_validate_wddm_compute_general(packet, packet ? packet->size : 0);
    if (status != OSVGPU_OK)
        return status;
    if (!output || allocation_count != (size_t)packet->bindings ||
        (allocation_count && !allocations))
        return OSVGPU_ERR_ARGUMENT;
    if (!completion_payload || !osvgpu_wddm_compute_range_valid(program, 16) ||
        program.bytes < packet->code_bytes || !osvgpu_wddm_compute_range_valid(control, 256) ||
        control.bytes < sizeof(struct osvgpu_wddm_compute_control) ||
        osvgpu_wddm_compute_ranges_overlap(control, program) ||
        !osvgpu_ada_compute_windows_exclude(control.va, control.bytes) ||
        !osvgpu_ada_compute_windows_exclude(program.va, program.bytes))
        return OSVGPU_ERR_RANGE;

    struct osvgpu_wddm_compute_launch launch = {0};
    for (uint32_t i = 0; i < packet->bindings; ++i) {
        const struct osvgpu_wddm_compute_binding *binding = &packet->buffer[i];
        const struct osvgpu_wddm_compute_range *allocation = &allocations[i];
        if (!osvgpu_wddm_compute_range_valid(*allocation, 1) || binding->offset >= allocation->bytes ||
            !osvgpu_ada_compute_windows_exclude(allocation->va, allocation->bytes))
            return OSVGPU_ERR_RANGE;
        const struct osvgpu_wddm_compute_range view = {
            allocation->va + binding->offset, binding->bytes,
        };
        if (!osvgpu_wddm_compute_range_contains(*allocation, view, 4) ||
            osvgpu_wddm_compute_ranges_overlap(view, control) ||
            osvgpu_wddm_compute_ranges_overlap(view, program))
            return OSVGPU_ERR_RANGE;
        if (binding->access & OSVGPU_SPIRV_COMPUTE_IMAGE) {
            if (!(binding->access & OSVGPU_COMPUTE_IMAGE_TEXEL_BUFFER) &&
                view.bytes != allocation->bytes)
                return OSVGPU_ERR_RANGE;
        } else {
            for (unsigned byte = 0; byte < 8; ++byte)
                launch.control.cb0[i * 8 + byte] = (uint8_t)(view.va >> (byte * 8));
        }
    }

    for (unsigned axis = 0; axis < 3; ++axis) {
        const uint32_t base = packet->size == sizeof(*packet) ? packet->base[axis] : 0;
        for (unsigned byte = 0; byte < 4; ++byte) {
            launch.control.cb0[OSVGPU_SPIRV_COMPUTE_GROUP_COUNT_OFFSET + axis * 4 + byte] =
                (uint8_t)(packet->grid[axis] >> (byte * 8));
            launch.control.cb0[OSVGPU_SPIRV_COMPUTE_GROUP_BASE_OFFSET + axis * 4 + byte] =
                (uint8_t)(base >> (byte * 8));
        }
    }

    const uint32_t shared_bytes = (packet->shared_bytes + 255u) & ~255u;
    const uint16_t carveout = shared_bytes <= 16u * 1024u ? 16 :
        shared_bytes <= 32u * 1024u ? 32 : 64;
    const struct osvgpu_compute_qmd_input qmd = {
        .qmd_gpu_va = control.va, .program_gpu_va = program.va,
        .cb0_gpu_va = control.va + offsetof(struct osvgpu_wddm_compute_control, cb0),
        .program_bytes = packet->code_bytes, .cb0_bytes = sizeof(launch.control.cb0),
        .gprs = packet->gprs, .shared_bytes = shared_bytes, .barriers = packet->barriers,
        .local_bytes = packet->local_bytes,
        .smem_min_kb = carveout, .smem_target_kb = carveout, .smem_max_kb = 100,
        .completion_gpu_va = control.va + offsetof(struct osvgpu_wddm_compute_control, completion),
        .completion_payload = completion_payload,
    };
    status = osvgpu_encode_ada_compute_qmd_workgroup(&qmd, packet->grid, packet->local,
        launch.control.qmd);
    if (status != OSVGPU_OK)
        return status;
    /* The channel reuses the private program and CB0 VAs on each launch. */
    osvgpu_qmd_set_bits(launch.control.qmd, 189, 3, 7);
    status = osvgpu_encode_ada_compute_window_dispatch(control.va, launch.push,
        sizeof(launch.push) / sizeof(launch.push[0]), &launch.push_dwords);
    if (status != OSVGPU_OK)
        return status;
    *output = launch;
    return OSVGPU_OK;
}

static inline void osvgpu_wddm_compute_image_pool(struct osvgpu_wddm_compute_launch *launch,
    uint64_t pool_va, uint32_t max_index)
{
    uint32_t *words = launch->push;
    /* Preserve the existing window programming and move PCAS after the TIC
     * pool setup. Reused slots require header cache invalidation. */
    memmove(words + 14, words + 8, 4 * sizeof(*words));
    words[8] = 0x20032000u | (0x1574u >> 2); /* SET_TEX_HEADER_POOL_A/B/C */
    words[9] = (uint32_t)(pool_va >> 32);
    words[10] = (uint32_t)pool_va;
    words[11] = max_index;
    words[12] = 0x20012000u | (0x1334u >> 2); /* INVALIDATE_TEXTURE_HEADER_CACHE */
    words[13] = 0;
    launch->push_dwords = OSVGPU_ADA_IMAGE_DISPATCH_DWORDS;
}

#endif
