/* Offline view-base and mapped-byte oracle. No GPU execution is claimed. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu/spirv_compute.h"

int main(void)
{
    uint8_t code_byte[16] = {0};
    struct osvgpu_spirv_compute compute = {
        .program = {.size = sizeof(compute.program), .abi = OSVGPU_COMPILER_ABI,
            .stage = OSVGPU_SHADER_COMPUTE, .sm = 89, .code = (uint32_t *)code_byte,
            .code_bytes = sizeof(code_byte), .gprs = 1, .cb_mask = 1},
        .local_size = {1, 1, 1}, .dispatch_groups = {1, 1, 1},
        .storage_offset = 12, .storage_min_bytes = 16,
    };
    const struct osvgpu_compute_mapping code = {7, 0x2000, sizeof(code_byte), 0};
    const struct osvgpu_compute_mapping allocation = {
        9, UINT64_C(0x123456780), 64, 1};
    uint8_t cb0[8] = {0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5, 0xa5};
    assert(!osvgpu_prepare_spirv_compute_uav_cb0(
        &compute, &code, &allocation, 9, 8, 4, 4, cb0));
    const uint8_t expected[8] = {0xa0, 0x67, 0x45, 0x23, 0x01, 0, 0, 0};
    assert(!memcmp(cb0, expected, sizeof(cb0)));
    uint64_t base = 0;
    for (unsigned i = 0; i < 8; ++i) base |= (uint64_t)cb0[i] << (8 * i);
    assert(base == allocation.gpu_va + 32 && base >> 32 == 1);
    const uint64_t write_offset = base - allocation.gpu_va + compute.storage_offset;
    assert(write_offset == 44);
    uint8_t mapped[64];
    memset(mapped, 0xa5, sizeof(mapped));
    const uint32_t value = UINT32_C(0xdeadbeef);
    memcpy(mapped + write_offset, &value, sizeof(value)); /* CPU oracle only. */
    for (unsigned i = 0; i < sizeof(mapped); ++i)
        assert(mapped[i] == (i >= 44 && i < 48 ? ((const uint8_t *)&value)[i - 44] : 0xa5));
    uint8_t rejected[8];
    memcpy(rejected, cb0, sizeof(rejected));
    assert(osvgpu_prepare_spirv_compute_uav_cb0(
        &compute, &code, &allocation, 9, 8, 3, 4, cb0) == OSVGPU_ERR_RANGE);
    assert(!memcmp(cb0, rejected, sizeof(cb0)));
    assert(osvgpu_prepare_spirv_compute_uav_cb0(
        &compute, &code, &allocation, 8, 8, 4, 4, cb0) == OSVGPU_ERR_RANGE);
    assert(osvgpu_prepare_spirv_compute_uav_cb0(
        &compute, &code, &allocation, 9, 16, 4, 4, cb0) == OSVGPU_ERR_RANGE);
    struct osvgpu_compute_mapping invalid_allocation = allocation;
    invalid_allocation.gpu_va = 0;
    invalid_allocation.bytes = 256;
    assert(osvgpu_prepare_spirv_compute_uav_cb0(
        &compute, &code, &invalid_allocation, 9, 8, 4, 4, cb0) == OSVGPU_ERR_RANGE);
    assert(!memcmp(cb0, rejected, sizeof(cb0)));
    invalid_allocation.gpu_va = OSVGPU_GPFIFO_GPU_VA_LIMIT - 128;
    invalid_allocation.bytes = 256;
    assert(osvgpu_prepare_spirv_compute_uav_cb0(
        &compute, &code, &invalid_allocation, 9, 8, 4, 4, cb0) == OSVGPU_ERR_RANGE);
    assert(!memcmp(cb0, rejected, sizeof(cb0)));
    puts("PASS offline UAV CB0 high-word, view range and mapped-byte oracle; no GPU write");
    return 0;
}
