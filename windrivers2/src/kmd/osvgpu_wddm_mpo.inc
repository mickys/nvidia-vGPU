/* SPDX-License-Identifier: MIT */
/* DxgKrnl uses MPO3 although no overlay capabilities are advertised: to
 * disable plane zero while destroying a primary, and for every flip, as one
 * enabled plane zero. A rejected flip is resubmitted at each vblank and never
 * completes. This adapter has one primary and no overlay planes.
 * The callback can run above DISPATCH_LEVEL: no waits, allocation or RPC. */
static volatile LONG osvgpu_wddm_mpo3_calls;
static volatile LONG osvgpu_wddm_mpo3_disables;
static volatile LONG osvgpu_wddm_mpo3_enabled_rejections;
/* A flip is the unscaled plane's allocation at its segment address. Give it to
 * the source-address path, which checks both and arms the flip latch; the vblank
 * then reports the new address, as for any MMIO flip. */
static NTSTATUS osvgpu_wddm_mpo3_flip(IN_CONST_HANDLE adapter_handle,
    const DXGK_MULTIPLANE_OVERLAY_PLANE3 *plane)
{
    const RECT *source = &plane->PlaneAttributes.SrcRect;
    const RECT *target = &plane->PlaneAttributes.DstRect;
    const DXGK_PRIMARYCONTEXTDATA *primary;
    DXGKARG_SETVIDPNSOURCEADDRESS flip;

    if (plane->ContextCount == 0 || plane->ppContextData == NULL ||
        (primary = plane->ppContextData[0]) == NULL || primary->hAllocation == NULL)
        return STATUS_INVALID_PARAMETER;
    if (source->left != 0 || source->top != 0 || target->left != 0 || target->top != 0 ||
        source->right != target->right || source->bottom != target->bottom)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(&flip, sizeof(flip));
    flip.hAllocation = primary->hAllocation;
    flip.PrimarySegment = primary->SegmentId;
    flip.PrimaryAddress = primary->SegmentAddress;
    flip.ContextCount = 1;
    if (plane->InputFlags.FlipImmediate)
        flip.Flags.FlipImmediate = 1;
    else
        flip.Flags.FlipOnNextVSync = 1;
    flip.Flags.SharedPrimaryTransition = plane->InputFlags.SharedPrimaryTransition;
    flip.Flags.IndependentFlipExclusive = plane->InputFlags.IndependentFlipExclusive;
    return osvgpu_wddm_set_vidpn_source_address(adapter_handle, &flip);
}

static NTSTATUS APIENTRY osvgpu_wddm_set_source_address_mpo3(
    IN_CONST_HANDLE adapter_handle,
    IN_OUT_PDXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 args)
{
    osvgpu_wddm_adapter *adapter = (osvgpu_wddm_adapter *)adapter_handle;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 *plane;

    InterlockedIncrement(&osvgpu_wddm_mpo3_calls);
    if (adapter == NULL || args == NULL || args->VidPnSourceId != 0 ||
        (args->InputFlags.Value & ~8u) != 0 || args->PlaneCount > 1)
        return STATUS_INVALID_PARAMETER;
#if OSVGPU_INTERNAL_HDR_SCANOUT
    /* A null metadata pointer leaves the virtual target's last packet intact.
     * The OS owns the payload only for this call, so retain it by value. */
    const DXGK_HDR_METADATA *metadata = args->pHDRMetaData;
    if (metadata != NULL) {
        if (metadata->Type != D3DDDI_HDR_METADATA_TYPE_NONE &&
            metadata->Type != D3DDDI_HDR_METADATA_TYPE_HDR10)
            return STATUS_NOT_SUPPORTED;
        if (metadata->Type == D3DDDI_HDR_METADATA_TYPE_HDR10 &&
            (metadata->Size != sizeof(adapter->hdr10_metadata) || metadata->pMetaData == NULL))
            return STATUS_INVALID_PARAMETER;
    }
#endif
    if (args->PlaneCount == 0) {
#if OSVGPU_INTERNAL_HDR_SCANOUT
        adapter->hdr10_metadata_valid = FALSE;
#endif
        args->OutputFlags.Value = 0;
        return STATUS_SUCCESS;
    }
    if (args->ppPlanes == NULL || args->ppPlanes[0] == NULL)
        return STATUS_INVALID_PARAMETER;
    plane = args->ppPlanes[0];
    if (plane->InputFlags.Enabled) {
        const NTSTATUS status = plane->LayerIndex == 0 ?
            osvgpu_wddm_mpo3_flip(adapter_handle, plane) : STATUS_INVALID_PARAMETER;
        if (!NT_SUCCESS(status)) {
            InterlockedIncrement(&osvgpu_wddm_mpo3_enabled_rejections);
            return status;
        }
#if OSVGPU_INTERNAL_HDR_SCANOUT
        if (metadata != NULL) {
            adapter->hdr10_metadata_valid = metadata->Type == D3DDDI_HDR_METADATA_TYPE_HDR10;
            if (adapter->hdr10_metadata_valid)
                RtlCopyMemory(&adapter->hdr10_metadata, metadata->pMetaData,
                              sizeof(adapter->hdr10_metadata));
        }
#endif
        plane->OutputFlags.Value = 0;
        args->OutputFlags.Value = 0;
        return STATUS_SUCCESS;
    }
    if (plane->LayerIndex != 0)
        return STATUS_INVALID_PARAMETER;

    /* Disabled planes need no allocation/context data. In particular the
     * cleanup call in the .270 dump supplies ContextCount=0 and NULL data. */
    osvgpu_wddm_flip_cancel(&adapter->flip_latch);
    osvgpu_wddm_primary_publish(&adapter->primary_binding, NULL, 0);
    plane->OutputFlags.Value = 0;
    args->OutputFlags.Value = 0;
#if OSVGPU_INTERNAL_HDR_SCANOUT
    adapter->hdr10_metadata_valid = FALSE;
#endif
    InterlockedIncrement(&osvgpu_wddm_mpo3_disables);
    return STATUS_SUCCESS;
}
