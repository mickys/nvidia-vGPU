/* SPDX-License-Identifier: MIT */
/* CPU-only execution of the actual MPO3 callback with official WDK types. */
#include <ntddk.h>
#include <dispmprt.h>
#include "../src/kmd/osvgpu_wddm_primary.inc"
typedef struct {
    osvgpu_wddm_primary_binding primary_binding;
    osvgpu_wddm_flip_latch flip_latch;
} osvgpu_wddm_adapter;
/* Stand-in for the source-address path; test_wddm_stop.c runs the real one. */
static DXGKARG_SETVIDPNSOURCEADDRESS bound;
static unsigned bind_calls;
static NTSTATUS bind_status;
static NTSTATUS APIENTRY osvgpu_wddm_set_vidpn_source_address(
    IN_CONST_HANDLE adapter_handle, IN_CONST_PDXGKARG_SETVIDPNSOURCEADDRESS args)
{
    (void)adapter_handle;
    bound = *args;
    ++bind_calls;
    return bind_status;
}
#include "../src/kmd/osvgpu_wddm_mpo.inc"
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
#define CHECK(x) do { if (!(x)) ExitProcess(__LINE__); } while (0)
void mainCRTStartup(void)
{
    osvgpu_wddm_adapter adapter = {0};
    osvgpu_wddm_primary_publish(&adapter.primary_binding, (PVOID)0x1234, 0x5678);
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
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == (PVOID)0x1234);
    CHECK(osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x5678);
    CHECK(args.OutputFlags.Value == 0xffffffff);
    CHECK(plane.OutputFlags.Value == 0xffffffff);
    plane.InputFlags.Enabled = 0; args.InputFlags.FlipStereo = 1;
    CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER);
    args.InputFlags.Value = 0; args.PlaneCount = 0;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == (PVOID)0x1234);
    args.PlaneCount = 1;
    CHECK(osvgpu_wddm_mpo3_enabled_rejections == 1);
    /* Disabling the plane also drops a flip that has not latched. */
    osvgpu_wddm_flip_arm(&adapter.flip_latch, &adapter.primary_binding,
                         (PVOID)0x4321, 0x8765, FALSE);
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS);
    CHECK(!osvgpu_wddm_flip_latch_vblank(&adapter.flip_latch,
                                         &adapter.primary_binding));
    CHECK(osvgpu_wddm_primary_allocation(&adapter.primary_binding) == NULL);
    CHECK(osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0);
    CHECK(args.OutputFlags.Value == 0 && plane.OutputFlags.Value == 0);
    args.InputFlags.RetryAtLowerIrql = 1;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_mpo3_disables == 2);

    /* An enabled plane zero is a flip: its allocation, segment and address go
     * to the source-address path as a next-vsync or immediate MMIO flip. */
    DXGK_PRIMARYCONTEXTDATA context = {0};
    DXGK_PRIMARYCONTEXTDATA *contexts[] = {&context};
    context.hAllocation = (HANDLE)0xc000;
    context.SegmentId = 1;
    context.SegmentAddress.QuadPart = 0xc03ca000;
    args.InputFlags.Value = 0;
    RtlZeroMemory(&plane, sizeof(plane));
    plane.InputFlags.Enabled = 1;
    plane.ContextCount = 1;
    plane.ppContextData = contexts;
    plane.PlaneAttributes.SrcRect.right = plane.PlaneAttributes.DstRect.right = 800;
    plane.PlaneAttributes.SrcRect.bottom = plane.PlaneAttributes.DstRect.bottom = 600;
    plane.OutputFlags.Value = args.OutputFlags.Value = 0xffffffff;
    bind_calls = 0;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS && bind_calls == 1);
    CHECK(bound.hAllocation == (HANDLE)0xc000 && bound.PrimarySegment == 1 &&
          bound.PrimaryAddress.QuadPart == 0xc03ca000 && bound.VidPnSourceId == 0);
    CHECK(bound.ContextCount == 1 && bound.Flags.FlipOnNextVSync &&
          !bound.Flags.FlipImmediate && !bound.Flags.ModeChange);
    CHECK(args.OutputFlags.Value == 0 && plane.OutputFlags.Value == 0);
    plane.InputFlags.FlipImmediate = 1;
    CHECK(callback(&adapter, &args) == STATUS_SUCCESS && bind_calls == 2);
    CHECK(bound.Flags.FlipImmediate && !bound.Flags.FlipOnNextVSync);
    plane.InputFlags.FlipImmediate = 0;

    /* A refusal from that path is the callback's result and is counted. */
    const LONG rejected = osvgpu_wddm_mpo3_enabled_rejections;
    bind_status = STATUS_NOT_SUPPORTED;
    plane.OutputFlags.Value = args.OutputFlags.Value = 0xffffffff;
    CHECK(callback(&adapter, &args) == STATUS_NOT_SUPPORTED && bind_calls == 3);
    CHECK(args.OutputFlags.Value == 0xffffffff && plane.OutputFlags.Value == 0xffffffff);
    CHECK(osvgpu_wddm_mpo3_enabled_rejections == rejected + 1);
    bind_status = STATUS_SUCCESS;

    /* Incomplete, scaled, cropped or non-zero-layer planes are not passed on. */
#define REFUSED() CHECK(callback(&adapter, &args) == STATUS_INVALID_PARAMETER && bind_calls == 3)
    plane.ContextCount = 0; REFUSED(); plane.ContextCount = 1;
    plane.ppContextData = NULL; REFUSED(); plane.ppContextData = contexts;
    contexts[0] = NULL; REFUSED(); contexts[0] = &context;
    context.hAllocation = NULL; REFUSED(); context.hAllocation = (HANDLE)0xc000;
    plane.PlaneAttributes.DstRect.right = 400; REFUSED();
    plane.PlaneAttributes.DstRect.right = 800;
    plane.PlaneAttributes.SrcRect.left = 1; REFUSED();
    plane.PlaneAttributes.SrcRect.left = 0;
    plane.LayerIndex = 1; REFUSED(); plane.LayerIndex = 0;
#undef REFUSED
    CHECK(osvgpu_wddm_mpo3_enabled_rejections == rejected + 8);
    CHECK(osvgpu_wddm_mpo3_disables == 2);
    args.InputFlags.Value = 0;
    RtlZeroMemory(&plane, sizeof(plane));

    /* Flip latch: a next-vsync flip is scanned only from the vblank. */
    osvgpu_wddm_flip_latch latch = {0};
    osvgpu_wddm_primary_binding *scanned = &adapter.primary_binding;
    osvgpu_wddm_primary_publish(scanned, (PVOID)0xa000, 0x1000);
    CHECK(!osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    CHECK(osvgpu_wddm_primary_offset(scanned) == 0x1000);
    osvgpu_wddm_flip_arm(&latch, scanned, (PVOID)0xb000, 0x2000, FALSE);
    CHECK(osvgpu_wddm_primary_allocation(scanned) == (PVOID)0xa000);
    CHECK(osvgpu_wddm_primary_offset(scanned) == 0x1000);
    /* A second flip before the vblank replaces the first. */
    osvgpu_wddm_flip_arm(&latch, scanned, (PVOID)0xc000, 0x3000, FALSE);
    CHECK(osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    CHECK(osvgpu_wddm_primary_allocation(scanned) == (PVOID)0xc000);
    CHECK(osvgpu_wddm_primary_offset(scanned) == 0x3000);
    CHECK(!osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    /* An immediate flip is scanned at once and supersedes an armed one. */
    osvgpu_wddm_flip_arm(&latch, scanned, (PVOID)0xb000, 0x2000, FALSE);
    osvgpu_wddm_flip_arm(&latch, scanned, (PVOID)0xa000, 0x1000, TRUE);
    CHECK(osvgpu_wddm_primary_offset(scanned) == 0x1000);
    CHECK(!osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    CHECK(osvgpu_wddm_primary_allocation(scanned) == (PVOID)0xa000);
    /* Destroying the pending allocation cancels only that flip. */
    osvgpu_wddm_flip_arm(&latch, scanned, (PVOID)0xb000, 0x2000, FALSE);
    osvgpu_wddm_flip_retire(&latch, (PVOID)0xc000);
    CHECK(latch.armed == 1);
    osvgpu_wddm_flip_retire(&latch, (PVOID)0xb000);
    CHECK(!osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    CHECK(osvgpu_wddm_primary_allocation(scanned) == (PVOID)0xa000);
    /* A cancel that interleaves with an arm can leave the flag raised
     * over an empty slot; that never blanks the scanned binding. */
    osvgpu_wddm_primary_publish(&latch.pending, NULL, 0);
    latch.armed = 1;
    CHECK(!osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    CHECK(osvgpu_wddm_primary_allocation(scanned) == (PVOID)0xa000 && !latch.armed);
    /* A mode change cancels an armed flip. */
    osvgpu_wddm_flip_arm(&latch, scanned, (PVOID)0xb000, 0x2000, FALSE);
    osvgpu_wddm_flip_cancel(&latch);
    CHECK(!osvgpu_wddm_flip_latch_vblank(&latch, scanned));
    CHECK(osvgpu_wddm_primary_offset(scanned) == 0x1000);
    ExitProcess(0);
}
