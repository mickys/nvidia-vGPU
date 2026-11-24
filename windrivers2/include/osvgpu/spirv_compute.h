/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_SPIRV_COMPUTE_H
#define OSVGPU_SPIRV_COMPUTE_H

#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"
#include "osvgpu/wire.h"

/* Resolved by the caller from live GPU mappings in the same address space.
 * identity is the allocation identity, not a GPU address or descriptor slot.
 * gpu_va and bytes describe the resolved view, including any binding offset. */
struct osvgpu_compute_mapping {
    uint64_t identity, gpu_va, bytes;
    int writable;
};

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
#endif
