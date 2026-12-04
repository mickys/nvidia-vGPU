/* SPDX-License-Identifier: MIT */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#include "ctest.h"

static void test_flip_contract(void)
{
    static osvgpu_wddm_adapter adapter;
    static osvgpu_wddm_dma_private private_data;
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC, .device = &device};
    DXGK_DRIVERCAPS caps;
    DXGKARG_QUERYADAPTERINFO query = {
        .Type = DXGKQAITYPE_DRIVERCAPS, .pOutputData = &caps, .OutputDataSize = sizeof(caps),
    };
    CHECK(osvgpu_wddm_query_adapter_info(&adapter, &query) == STATUS_SUCCESS);

    ULONG dma[1] = {0};
    DXGK_ALLOCATIONLIST allocations[2] = {0};
    DXGKARG_PRESENT request = {
        .pAllocationList = allocations, .pDmaBufferPrivateData = &private_data,
        .DmaBufferPrivateDataSize = sizeof(private_data), .NumSrcAllocations = 1,
    };
    request.Flags.Flip = 1;
    const NTSTATUS mmio = osvgpu_wddm_present(&context, &request);
    CHECK(!caps.FlipCaps.FlipOnVSyncMmIo || mmio == STATUS_SUCCESS);

    request.pDmaBuffer = dma;
    CHECK(osvgpu_wddm_present(&context, &request) == STATUS_NOT_SUPPORTED);
    request.Flags.Value = 0;
    request.Flags.RedirectedFlip = 1;
    CHECK(osvgpu_wddm_present(&context, &request) == STATUS_NOT_SUPPORTED);

    request.Flags.Value = 0;
    request.Flags.Blt = 1;
    request.NumDstAllocations = 1;
    MDL backing = {0};
    osvgpu_wddm_allocation source = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_mdl = &backing,
        .gpu_virtual_address = 0x1000,
        .desc = {
            .allocation_bytes = OSVGPU_TWOD_PITCH_ALIGNMENT,
            .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
            .pitch = OSVGPU_TWOD_PITCH_ALIGNMENT, .width = 1, .height = 1,
        },
    };
    osvgpu_wddm_allocation destination = source;
    destination.gpu_virtual_address = 0x2000;
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &source;
    allocations[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = &destination;
    request.SrcRect = request.DstRect = (RECT){.right = 1, .bottom = 1};
    request.DmaSize = sizeof(dma);
    /* Both surfaces must resolve before the undersized DMA buffer is rejected. */
    CHECK(osvgpu_wddm_present(&context, &request) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    request.pDmaBuffer = NULL;
    CHECK(osvgpu_wddm_present(&context, &request) == STATUS_INVALID_PARAMETER);

    osvgpu_umd_adapter_info info;
    query.Type = DXGKQAITYPE_UMDRIVERPRIVATE;
    query.pOutputData = &info;
    query.OutputDataSize = sizeof(info);
    CHECK(osvgpu_wddm_query_adapter_info(&adapter, &query) == STATUS_SUCCESS);
    const ULONG required = OSVGPU_UMD_FEATURE_COPY_PAGE | OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR;
    CHECK((info.features & required) == required);
    CHECK(caps.PresentationCaps.AlignmentShift < 16);
    CHECK((1u << caps.PresentationCaps.AlignmentShift) == OSVGPU_TWOD_PITCH_ALIGNMENT);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {{"test_flip_contract", test_flip_contract, 0}};
    return ctest_main("test_flip_contract", cases, RTL_NUMBER_OF(cases), argc, argv);
}
