/* SPDX-License-Identifier: MIT */
#undef OSVGPU_INTERNAL_D3D12
#define OSVGPU_INTERNAL_D3D12 1
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop
#include "ctest.h"

static void composed_flip(void)
{
    static osvgpu_wddm_dma_private priv;
    osvgpu_wddm_allocation surface = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .is_standard = TRUE,
        .desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM};
    DXGK_ALLOCATIONLIST allocations[DXGK_PRESENT_SOURCE_INDEX + 1] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &surface;
    ULONG packet[4] = {0};
    DXGKARG_PRESENT request = {.pAllocationList = allocations, .NumSrcAllocations = 1,
        .pDmaBufferPrivateData = &priv, .DmaBufferPrivateDataSize = sizeof(priv),
        .pDmaBuffer = packet, .DmaSize = sizeof(packet)};
    request.Flags.RedirectedFlip = 1;
    request.NumDstAllocations = 1;
    CHECK(osvgpu_wddm_redirected_present(&request) == STATUS_NOT_SUPPORTED);
    request.NumDstAllocations = 0;
    request.DmaSize--;
    CHECK(osvgpu_wddm_redirected_present(&request) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    request.DmaSize++;
    CHECK(osvgpu_wddm_redirected_present(&request) == STATUS_SUCCESS);
    CHECK(request.pDmaBuffer == packet + 4 && request.pDmaBufferPrivateData == &priv + 1);
    CHECK(priv.magic == OSVGPU_WDDM_DMA_PRIVATE_MAGIC && priv.reserved == OSVGPU_WDDM_REDIRECTED_KIND);
    CHECK(priv.dma_bytes == sizeof(packet) && packet[1] == 0xc997);
    DXGKARG_SUBMITCOMMANDVIRTUAL submit = {.pDmaBufferPrivateData = &priv,
        .DmaBufferPrivateDataSize = sizeof(priv), .DmaBufferSize = sizeof(packet)};
    submit.Flags.Flip = 1;
    CHECK(osvgpu_wddm_is_redirected_virtual_submit(&submit));
    submit.DmaBufferUmdPrivateDataSize = sizeof(priv);
    CHECK(!osvgpu_wddm_is_redirected_virtual_submit(&submit));
    submit.DmaBufferUmdPrivateDataSize = 0;
    priv.reserved = 0;
    CHECK(!osvgpu_wddm_is_redirected_virtual_submit(&submit));
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {{"composed_flip", composed_flip, 0}};
    return ctest_main("d3d12_composed_flip", cases, RTL_NUMBER_OF(cases), argc, argv);
}
