/* SPDX-License-Identifier: MIT */
/* DxgKrnl calls MPO3 to disable plane zero while destroying a primary even
 * when no overlay capabilities are advertised. This adapter has one primary
 * and no overlay planes. Do not accept an enabled plane as a completed flip.
 * The callback can run above DISPATCH_LEVEL: no waits, allocation or RPC. */
static volatile LONG osvgpu_wddm_mpo3_calls;
static volatile LONG osvgpu_wddm_mpo3_disables;
static volatile LONG osvgpu_wddm_mpo3_enabled_rejections;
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
    if (args->PlaneCount == 0) {
        args->OutputFlags.Value = 0;
        return STATUS_SUCCESS;
    }
    if (args->ppPlanes == NULL || args->ppPlanes[0] == NULL)
        return STATUS_INVALID_PARAMETER;
    plane = args->ppPlanes[0];
    if (plane->LayerIndex != 0 || plane->InputFlags.Enabled) {
        if (plane->InputFlags.Enabled)
            InterlockedIncrement(&osvgpu_wddm_mpo3_enabled_rejections);
        return STATUS_INVALID_PARAMETER;
    }

    /* Disabled planes need no allocation/context data. In particular the
     * cleanup call in the .270 dump supplies ContextCount=0 and NULL data. */
    osvgpu_wddm_flip_cancel(&adapter->flip_latch);
    osvgpu_wddm_primary_publish(&adapter->primary_binding, NULL, 0);
    plane->OutputFlags.Value = 0;
    args->OutputFlags.Value = 0;
    InterlockedIncrement(&osvgpu_wddm_mpo3_disables);
    return STATUS_SUCCESS;
}
