/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_SPIRV_COMPUTE_H
#define OSVGPU_SPIRV_COMPUTE_H

#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#include "osvgpu/wire.h"
#include "osvgpu/umd_protocol.h"

/* Resolved by the caller from live GPU mappings in the same address space.
 * identity is the allocation identity, not a GPU address or descriptor slot.
 * gpu_va and bytes describe the resolved view, including any binding offset. */
struct osvgpu_compute_mapping {
    uint64_t identity, gpu_va, bytes;
    int writable;
};

/* Private qualification packet. The scheduler does not yet consume it.
 * Allocation ordinals are code=0 and writable storage=1; no GPU VA enters
 * the UMD command buffer. */
#define OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE 20u
struct osvgpu_wddm_compute_prepare {
    uint32_t magic, version, size, operation;
    uint32_t code_bytes, gprs, storage_offset, storage_min_bytes;
    uint32_t first_element, element_count, format, group_count[3];
};

#define OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT 42u
#define OSVGPU_COMPUTE_GROUP_COUNT_LIMIT 65535u

/* Validate the pointer-free UMD-to-KMD envelope before looking up WDDM
 * allocation references. This is validation only; KMD still needs an Ada
 * compute-class channel and QMD launch/completion path before accepting work. */
static inline int osvgpu_validate_wddm_compute_prepare(
    const struct osvgpu_wddm_compute_prepare *packet, size_t bytes)
{
    if (!packet) return OSVGPU_ERR_ARGUMENT;
    if (bytes != sizeof(*packet) || packet->size != sizeof(*packet))
        return OSVGPU_ERR_RANGE;
    if (packet->magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet->version != OSVGPU_WDDM_COMMAND_VERSION ||
        packet->operation != OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE)
        return OSVGPU_ERR_FORMAT;
    for (unsigned i = 0; i < 3; ++i)
        if (!packet->group_count[i] ||
            packet->group_count[i] > OSVGPU_COMPUTE_GROUP_COUNT_LIMIT)
            return OSVGPU_ERR_RANGE;
    if (!packet->code_bytes || packet->code_bytes % 16 ||
        !packet->gprs || packet->gprs > 255 ||
        packet->storage_offset > 252 || packet->storage_offset % 4 ||
        packet->storage_min_bytes != packet->storage_offset + 4 ||
        !packet->element_count ||
        packet->format != OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT ||
        (uint64_t)packet->first_element + packet->element_count >
            UINT32_MAX / 4u ||
        packet->storage_min_bytes > (uint64_t)packet->element_count * 4u)
        return OSVGPU_ERR_RANGE;
    return OSVGPU_OK;
}

/* Shared bounded one-store metadata contract for CB0 and typed dispatch. */
static inline int osvgpu_validate_spirv_compute_metadata(
    const struct osvgpu_spirv_compute *compute)
{
    if (!compute) return OSVGPU_ERR_ARGUMENT;
    const struct osvgpu_compiled_program *program = &compute->program;
    if (program->size != sizeof(*program) || program->abi != OSVGPU_COMPILER_ABI ||
        program->sm != 89 || program->stage != OSVGPU_SHADER_COMPUTE ||
        !program->code || !program->code_bytes || program->code_bytes % 16 ||
        !program->gprs || program->gprs > 255 || program->local_bytes ||
        program->cb_mask != 1 || program->sampler_mask ||
        compute->shared_bytes || compute->call_stack_bytes_per_warp ||
        compute->control_barriers || compute->address_cb || compute->address_cb_offset ||
        compute->storage_set || compute->storage_binding ||
        compute->storage_offset > 252 || compute->storage_offset % 4 ||
        compute->storage_min_bytes != compute->storage_offset + 4)
        return OSVGPU_ERR_RANGE;
    for (unsigned i = 0; i < 3; ++i)
        if (compute->local_size[i] != 1 || compute->dispatch_groups[i] != 1)
            return OSVGPU_ERR_RANGE;
    for (unsigned i = 0; i < 4; ++i)
        if (program->srv_mask[i] || program->buffer_mask[i])
            return OSVGPU_ERR_RANGE;

    return 0;
}

/* Prepare CB0 bytes 0–7 for the bounded one-store compiler profile.
 * code describes the uploaded instruction range. The caller owns upload,
 * mapping lifetime and visibility. Failure leaves cb0 untouched. */
static inline int osvgpu_prepare_spirv_compute_cb0(
    const struct osvgpu_spirv_compute *compute,
    const struct osvgpu_compute_mapping *code,
    const struct osvgpu_compute_mapping *storage,
    uint64_t storage_identity, uint8_t cb0[8])
{
    if (!compute || !code || !storage || !cb0)
        return OSVGPU_ERR_ARGUMENT;

    if (osvgpu_validate_spirv_compute_metadata(compute))
        return OSVGPU_ERR_RANGE;
    const struct osvgpu_compiled_program *program = &compute->program;
    if (!code->identity || !storage_identity || storage->identity != storage_identity ||
        code->identity == storage->identity || !storage->writable ||
        !code->gpu_va || code->gpu_va % 16 ||
        code->gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        code->bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - code->gpu_va ||
        program->code_bytes > code->bytes ||
        !storage->gpu_va || storage->gpu_va % 4 ||
        storage->gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        storage->bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - storage->gpu_va ||
        compute->storage_min_bytes > storage->bytes)
        return OSVGPU_ERR_RANGE;

    if (code->gpu_va < storage->gpu_va + storage->bytes &&
        storage->gpu_va < code->gpu_va + code->bytes)
        return OSVGPU_ERR_RANGE;

    for (unsigned i = 0; i < 8; ++i)
        cb0[i] = (uint8_t)(storage->gpu_va >> (8 * i));
    return 0;
}

/* Resolve a typed UAV window before preparing the shader's storage base.
 * The compiled member offset is relative to this view, not the allocation. */
static inline int osvgpu_prepare_spirv_compute_uav_cb0(
    const struct osvgpu_spirv_compute *compute,
    const struct osvgpu_compute_mapping *code,
    const struct osvgpu_compute_mapping *allocation,
    uint64_t allocation_identity, uint32_t first_element,
    uint32_t element_count, uint32_t element_bytes, uint8_t cb0[8])
{
    if (!compute || !allocation || !element_count || !element_bytes)
        return OSVGPU_ERR_ARGUMENT;
    if (!allocation->gpu_va ||
        allocation->gpu_va >= OSVGPU_GPFIFO_GPU_VA_LIMIT ||
        allocation->bytes > OSVGPU_GPFIFO_GPU_VA_LIMIT - allocation->gpu_va)
        return OSVGPU_ERR_RANGE;
    uint64_t first = (uint64_t)first_element * element_bytes;
    uint64_t bytes = (uint64_t)element_count * element_bytes;
    if (first >= allocation->bytes || bytes > allocation->bytes - first ||
        allocation->gpu_va > UINT64_MAX - first ||
        compute->storage_min_bytes > bytes)
        return OSVGPU_ERR_RANGE;
    struct osvgpu_compute_mapping view = *allocation;
    view.gpu_va += first;
    view.bytes = bytes;
    return osvgpu_prepare_spirv_compute_cb0(compute, code, &view,
        allocation_identity, cb0);
}
#endif
