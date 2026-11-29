/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_COMPUTE_LAUNCH_H
#define OSVGPU_WDDM_COMPUTE_LAUNCH_H
#include <stddef.h>

#include "osvgpu/compute_qmd.h"
#include "osvgpu/wddm_compute_tiled_profile.h"

struct osvgpu_wddm_compute_range {
    uint64_t va, bytes;
};

static inline int osvgpu_wddm_compute_range_valid(
    struct osvgpu_wddm_compute_range range, uint64_t alignment)
{
    return alignment && range.va && range.bytes && range.va % alignment == 0 &&
        range.va < OSVGPU_GPFIFO_GPU_VA_LIMIT &&
        range.bytes <= OSVGPU_GPFIFO_GPU_VA_LIMIT - range.va;
}

static inline int osvgpu_wddm_compute_ranges_overlap(
    struct osvgpu_wddm_compute_range a, struct osvgpu_wddm_compute_range b)
{
    return a.va < b.va + b.bytes && b.va < a.va + a.bytes;
}

/* Compare offsets after checking the VA envelope of both ranges. */
static inline int osvgpu_wddm_compute_range_contains(
    struct osvgpu_wddm_compute_range allocation,
    struct osvgpu_wddm_compute_range view, uint64_t alignment)
{
    if (!osvgpu_wddm_compute_range_valid(allocation, 1) ||
        !osvgpu_wddm_compute_range_valid(view, alignment) ||
        view.va < allocation.va)
        return 0;
    const uint64_t offset = view.va - allocation.va;
    return offset < allocation.bytes && view.bytes <= allocation.bytes - offset;
}

/* Only call with a validated packet and scheduler-resolved allocation ranges. */
static inline int osvgpu_wddm_compute_validate_backing(
    const struct osvgpu_wddm_compute_prepare *packet,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage)
{
    if (!osvgpu_wddm_compute_range_valid(storage, 4) ||
        !osvgpu_wddm_compute_range_contains(code,
            (struct osvgpu_wddm_compute_range){code.va, packet->code_bytes}, 16))
        return 0;
    const uint64_t storage_offset = (uint64_t)packet->first_element * 4u;
    if (storage_offset >= storage.bytes)
        return 0;
    const struct osvgpu_wddm_compute_range storage_view = {
        storage.va + storage_offset, (uint64_t)packet->element_count * 4u};
    return osvgpu_wddm_compute_range_contains(storage, storage_view, 4) &&
        !osvgpu_wddm_compute_ranges_overlap(code, storage);
}

/* One kernel-owned, 256-byte-aligned GPU mapping holds these three regions.
 * Push words are staged separately for publication to the compute GPFIFO.
 * The caller owns mapping lifetime, cache visibility, and fence retirement. */
struct osvgpu_wddm_compute_control {
    uint32_t qmd[64];
    uint8_t cb0[OSVGPU_SPIRV_COMPUTE_TILED_CB0_BYTES];
    uint32_t completion;
};

struct osvgpu_wddm_compute_launch {
    struct osvgpu_wddm_compute_control control;
    uint32_t push[OSVGPU_ADA_WINDOW_DISPATCH_DWORDS];
    size_t push_dwords;
    uint32_t grid_image, tiled_image;
    uint32_t store_value, storage_offset;
};

static inline int osvgpu_wddm_build_compute_launch_image(
    const struct osvgpu_wddm_compute_prepare *packet,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage,
    struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, int grid,
    const struct osvgpu_wddm_compute_tile *tile, struct osvgpu_wddm_compute_launch *output)
{
    int status;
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
        .cb0_bytes = tile ? sizeof(launch.control.cb0) : 16u,
        .gprs = packet->gprs,
        .completion_gpu_va = control.va +
            offsetof(struct osvgpu_wddm_compute_control, completion),
        .completion_payload = completion_payload,
    };

    launch.grid_image = grid != 0;
    const uint32_t subgroup_local_x = tile ? osvgpu_compute_subgroup_local_x(packet->code_bytes) : 0;
    launch.tiled_image = tile ? (subgroup_local_x == OSVGPU_COMPUTE_SUBGROUP_BASIC_LOCAL_X ?
        3 : subgroup_local_x ? 2 : 1) : 0;
    launch.storage_offset = packet->storage_offset;
    status = osvgpu_encode_ada_compute_qmd_grid(&qmd, packet->group_count,
        subgroup_local_x ? subgroup_local_x :
        launch.grid_image ? OSVGPU_COMPUTE_GRID_LOCAL_X : 1, launch.control.qmd);
    if (status != OSVGPU_OK) return status;
    status = osvgpu_encode_ada_compute_dispatch(control.va, launch.push,
        sizeof(launch.push) / sizeof(launch.push[0]), &launch.push_dwords);
    if (status != OSVGPU_OK) return status;

    /* The instruction adds the compiled member offset to the view base. */
    const uint64_t storage_base = storage.va + (uint64_t)packet->first_element * 4u;
    for (unsigned i = 0; i < 8; ++i)
        launch.control.cb0[i] = (uint8_t)(storage_base >> (8 * i));

    if (tile) {
        /* The scheduler reuses the program and CB0 addresses for each tile.
         * QMDV03_00 bits 189–191 invalidate data, instruction and constant caches. */
        osvgpu_qmd_set_bits(launch.control.qmd, 189, 3, 7);
        status = osvgpu_encode_compute_tile_cb0(launch.control.cb0,
            sizeof(launch.control.cb0), tile->logical_count, tile->base, packet->group_count);
        if (status != OSVGPU_OK) return status;
        for (unsigned axis = 0; axis < 3; ++axis) {
            const uint32_t origin = tile->base[axis] + tile->dispatch_base[axis];
            for (unsigned byte = 0; byte < 4; ++byte)
                launch.control.cb0[OSVGPU_SPIRV_COMPUTE_GROUP_BASE_OFFSET + 4 * axis + byte] =
                    (uint8_t)(origin >> (8 * byte));
        }
    }
    *output = launch;
    return OSVGPU_OK;
}

static inline int osvgpu_wddm_build_compute_launch_profile(
    const struct osvgpu_wddm_compute_prepare *packet,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage,
    struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, int grid, struct osvgpu_wddm_compute_launch *output)
{
    const int status = osvgpu_validate_wddm_compute_prepare_profile(packet, sizeof(*packet), grid);
    if (status != OSVGPU_OK) return status;
    return osvgpu_wddm_build_compute_launch_image(packet, code, storage, control,
        completion_payload, grid, NULL, output);
}

static inline int osvgpu_wddm_build_compute_tile(
    const struct osvgpu_wddm_compute_tile *tile,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage,
    struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, struct osvgpu_wddm_compute_launch *output)
{
    const int status = osvgpu_validate_wddm_compute_tile(tile);
    if (status != OSVGPU_OK) return status;
    return osvgpu_wddm_build_compute_launch_image(&tile->physical, code, storage,
        control, completion_payload, 0, tile, output);
}

static inline int osvgpu_wddm_build_compute_launch(
    const struct osvgpu_wddm_compute_prepare *packet,
    struct osvgpu_wddm_compute_range code,
    struct osvgpu_wddm_compute_range storage,
    struct osvgpu_wddm_compute_range control,
    uint32_t completion_payload, struct osvgpu_wddm_compute_launch *output)
{
    return osvgpu_wddm_build_compute_launch_profile(packet, code, storage,
        control, completion_payload, 0, output);
}

#endif
