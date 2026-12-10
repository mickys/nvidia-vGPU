/* SPDX-License-Identifier: MIT */
#define _POSIX_C_SOURCE 200809L
#include <time.h>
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

static unsigned notifications;
static LONGLONG scanout_address;

static VOID APIENTRY record_vblank(HANDLE device, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    (void)device;
    CHECK(data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC);
    CHECK(data->CrtcVsync.VidPnTargetId == 0);
    scanout_address = data->CrtcVsync.PhysicalAddress.QuadPart;
    ++notifications;
}

static void test_flip_delivery(void)
{
    static osvgpu_wddm_adapter adapter;
    static const LONGLONG bytes = 1920 * 1080 * 4;
    osvgpu_wddm_allocation primary = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC, .backing_system_address = &primary,
        .desc = { .width = 1920, .height = 1080, .pitch = 1920 * 4,
                  .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
                  .allocation_bytes = bytes },
    };
    DXGKARG_SETVIDPNSOURCEADDRESS address = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID, .hAllocation = &primary,
    };
    address.Flags.FlipOnNextVSync = 1;
    adapter.vsync_enabled = adapter.display_mode_active = TRUE;
    adapter.dxgk.DxgkCbNotifyInterrupt = record_vblank;

    /* Time just the miniport's flip arm and notification with a fake
     * Dxgkrnl callback. There is deliberately no display clock wait. */
    enum { flips = 101 };
    struct timespec begin, end;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &begin) == 0);
    for (unsigned i = 0; i < flips; ++i) {
        address.PrimaryAddress.QuadPart = i & 1 ? 2 * bytes : 0;
        CHECK(osvgpu_wddm_set_vidpn_source_address(&adapter, &address) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_report_vsync(&adapter));
        CHECK(scanout_address == address.PrimaryAddress.QuadPart);
    }
    CHECK(clock_gettime(CLOCK_MONOTONIC, &end) == 0);
    CHECK(notifications == flips && adapter.flip_latch_count == flips);
    double elapsed_us = (end.tv_sec - begin.tv_sec) * 1e6 +
        (end.tv_nsec - begin.tv_nsec) / 1e3;
    printf("TIMING 1080p KMD flip_arm_and_report n=%d mean_us=%.4f\n",
           flips, elapsed_us / flips);
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        {"test_flip_contract", test_flip_contract, 0},
        {"test_flip_delivery", test_flip_delivery, 0},
    };
    return ctest_main("test_flip_contract", cases, RTL_NUMBER_OF(cases), argc, argv);
}
