/* SPDX-License-Identifier: MIT */
/* CPU-only execution of the actual MPO3 callback with official WDK types. */
#include <ntddk.h>
#include <dispmprt.h>
typedef struct {
    PVOID volatile display_primary_allocation;
    volatile ULONGLONG display_primary_address;
} osvgpu_wddm_adapter;
#include "../src/kmd/osvgpu_wddm_mpo.inc"
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
#define CHECK(x) do { if (!(x)) ExitProcess(__LINE__); } while (0)
void mainCRTStartup(void)
{
    osvgpu_wddm_adapter adapter = {(PVOID)0x1234, 0x5678};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane = {0};
    DXGK_MULTIPLANE_OVERLAY_PLANE3 *planes[] = {&plane};
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 args = {0};
    PDXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 callback =
        osvgpu_wddm_set_source_address_mpo3;
    args.PlaneCount = 1; args.ppPlanes = planes;
    args.OutputFlags.Value = plane.OutputFlags.Value = 0xffffffff;
    CHECK(callback(NULL, &args) == STATUS_INVALID_PARAMETER);
    CHECK(callback(&adapter, NULL) == STATUS_INVALID_PARAMETER);
    args.VidPnSourceId = 1;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    args.VidPnSourceId = 0; args.PlaneCount = 2;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    args.PlaneCount = 1; args.ppPlanes = NULL;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    args.ppPlanes = planes; planes[0] = NULL;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    planes[0] = &plane; plane.LayerIndex = 1;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    plane.LayerIndex = 0; plane.InputFlags.Enabled = 1;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(adapter.display_primary_allocation == (PVOID)0x1234);
    CHECK(adapter.display_primary_address == 0x5678);
    CHECK(args.OutputFlags.Value == 0xffffffff);
    CHECK(plane.OutputFlags.Value == 0xffffffff);
    plane.InputFlags.Enabled = 0; args.InputFlags.FlipStereo = 1;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    args.InputFlags.Value = 0; args.PlaneCount = 0;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter.display_primary_allocation == (PVOID)0x1234);
    args.PlaneCount = 1;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter.display_primary_allocation == NULL);
    CHECK(adapter.display_primary_address == 0);
    CHECK(args.OutputFlags.Value == 0 && plane.OutputFlags.Value == 0);
    args.InputFlags.RetryAtLowerIrql = 1;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_mpo3_disables == 2);
    ExitProcess(0);
}
