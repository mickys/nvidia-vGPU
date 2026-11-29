/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_GENERAL_H
#define OSVGPU_WDDM_COMPUTE_GENERAL_H

#include "osvgpu/wddm_compute_general_protocol.h"
#include "osvgpu/wddm_compute_launch.h"

static inline int osvgpu_validate_wddm_compute_general(
    const struct osvgpu_wddm_compute_general *packet, size_t bytes)
{
    if (!packet || bytes != sizeof(*packet))
        return OSVGPU_ERR_ARGUMENT;
    if (packet->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet->version != OSVGPU_WDDM_COMMAND_VERSION ||
        packet->size != bytes || packet->operation != OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL)
        return OSVGPU_ERR_FORMAT;
    if (!packet->code_bytes || (packet->code_bytes & 15u) ||
        packet->code_bytes > OSVGPU_COMPUTE_GENERAL_MAX_CODE_BYTES ||
        !packet->gprs || packet->gprs > 255 ||
        packet->shared_bytes > OSVGPU_COMPUTE_GENERAL_MAX_SHARED_BYTES ||
        packet->local_bytes || /* This profile has no local scratch backing. */
        packet->barriers > 16 ||
        packet->bindings > OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS)
        return OSVGPU_ERR_RANGE;

    const uint32_t local_limit[] = {1024, 1024, 64};
    uint64_t groups = 1, threads = 1;
    for (unsigned i = 0; i < 3; ++i) {
        if (!packet->grid[i] || packet->grid[i] > OSVGPU_COMPUTE_GROUP_COUNT_LIMIT ||
            !packet->local[i] || packet->local[i] > local_limit[i])
            return OSVGPU_ERR_RANGE;
        groups *= packet->grid[i];
        threads *= packet->local[i];
    }
    if (groups > OSVGPU_COMPUTE_GENERAL_MAX_GROUPS || threads > 1024 ||
        packet->gprs * threads > 65536 ||
        groups * threads > OSVGPU_COMPUTE_GENERAL_MAX_INVOCATIONS)
        return OSVGPU_ERR_RANGE;
    for (uint32_t i = 0; i < packet->bindings; ++i) {
        const struct osvgpu_wddm_compute_binding *view = &packet->buffer[i];
        if (!view->bytes || ((view->offset | view->bytes) & 3u) ||
            !view->access || (view->access & ~(OSVGPU_SPIRV_COMPUTE_READ | OSVGPU_SPIRV_COMPUTE_WRITE)))
            return OSVGPU_ERR_RANGE;
    }
    return OSVGPU_OK;
}

static inline int osvgpu_build_wddm_compute_general(
    const struct osvgpu_wddm_compute_general *packet,
    const struct osvgpu_wddm_compute_range *allocations, size_t allocation_count,
    struct osvgpu_wddm_compute_range program, struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, struct osvgpu_wddm_compute_launch *output)
{
    int status = osvgpu_validate_wddm_compute_general(packet, sizeof(*packet));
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
        for (unsigned byte = 0; byte < 8; ++byte)
            launch.control.cb0[i * 8 + byte] = (uint8_t)(view.va >> (byte * 8));
    }
    for (unsigned axis = 0; axis < 3; ++axis)
        for (unsigned byte = 0; byte < 4; ++byte)
            launch.control.cb0[OSVGPU_SPIRV_COMPUTE_GROUP_COUNT_OFFSET + axis * 4 + byte] =
                (uint8_t)(packet->grid[axis] >> (byte * 8));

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

#endif
