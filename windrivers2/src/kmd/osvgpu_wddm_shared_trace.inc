/* SPDX-License-Identifier: MIT */
/* Card #96, diagnostic only (OSVGPU_INTERNAL_SHARED_MAP_TRACE): where the
 * aperture mapping of section-backed and standard surfaces stands when Render
 * and Patch see them, with a count of SubmitCommand calls. In the one guest run
 * Patch ran for about one submission in ten, so the Patch counters and the
 * pending check at unmap see only those: a zero there does not show that no
 * queued packet named the surface. Included twice by wddm.c: the counters
 * before the adapter structure, the hooks before the present helpers. The
 * counters are written to the SharedMapTrace registry value, as one binary block
 * of 32-bit words in the order below, at PASSIVE_LEVEL. A new boot overwrites
 * the value at its first publish. */
#ifndef OSVGPU_WDDM_SHARED_TRACE_TYPES
#define OSVGPU_WDDM_SHARED_TRACE_TYPES
#define OSVGPU_SHARED_TRACE_VERSION 1u
#define OSVGPU_SHARED_TRACE_LIST_MAX 4096u
/* A Patch call publishes the counters this often, so a run without an unmap
 * still leaves them. */
#define OSVGPU_SHARED_TRACE_PUBLISH_PATCHES 64u
typedef struct osvgpu_wddm_shared_trace {
    ULONG version, words;
    /* DxgkDdiRender: calls, allocation-list entries that name such a surface,
     * those without backing or GPU address (their segment id too), and calls
     * with such an entry that returned STATUS_INVALID_PARAMETER. */
    volatile LONG render_calls, render_refs, render_unmapped,
        render_unmapped_segment_zero, render_refused_with_unmapped;
    /* DxgkDdiPatch: the same entries, those the driver has no mapping for, and
     * those VidMm gives segment id 0 (not resident). */
    volatile LONG patch_calls, patch_refs, patch_unmapped, patch_segment_zero;
    volatile LONG submit_calls;
    /* Aperture maps and unmaps of such surfaces; a later map that gets the
     * same or another GPU address; and unmaps while a submission that Patch saw
     * naming the surface had not completed. */
    volatile LONG maps, unmaps, remaps_same_address, remaps_new_address,
        unmaps_with_submission_pending;
    /* Of the last such unmap: the submission's fence and the completed one. */
    volatile LONG pending_fence, completed_fence;
} osvgpu_wddm_shared_trace;
#else
static BOOLEAN osvgpu_shared_trace_surface(const osvgpu_wddm_allocation *allocation)
{
    return allocation && allocation->magic == OSVGPU_WDDM_ALLOCATION_MAGIC &&
        (allocation->is_standard || allocation->section_backed);
}

static BOOLEAN osvgpu_shared_trace_mapped(const osvgpu_wddm_allocation *allocation)
{
    return allocation->backing_mdl != NULL && allocation->gpu_virtual_address != 0;
}

static void osvgpu_shared_trace_publish(osvgpu_wddm_adapter *adapter)
{
    osvgpu_wddm_shared_trace copy = adapter->shared_trace;
    copy.version = OSVGPU_SHARED_TRACE_VERSION;
    copy.words = sizeof(copy) / sizeof(ULONG);
    osvgpu_wddm_record_value(L"SharedMapTrace", REG_BINARY, &copy, sizeof(copy));
}

static NTSTATUS APIENTRY osvgpu_wddm_render_traced(
    HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    osvgpu_wddm_context *context = context_handle;
    osvgpu_wddm_adapter *adapter =
        context && context->magic == OSVGPU_WDDM_CONTEXT_MAGIC && context->device &&
        context->device->magic == OSVGPU_WDDM_DEVICE_MAGIC ?
        context->device->adapter : NULL;
    BOOLEAN unmapped = FALSE;
    if (adapter && args) {
        InterlockedIncrement(&adapter->shared_trace.render_calls);
        for (UINT i = 0; args->pAllocationList && i < args->AllocationListSize &&
                 i < OSVGPU_SHARED_TRACE_LIST_MAX; ++i) {
            const DXGK_ALLOCATIONLIST *entry = &args->pAllocationList[i];
            const osvgpu_wddm_allocation *allocation = entry->hDeviceSpecificAllocation;
            if (!osvgpu_shared_trace_surface(allocation))
                continue;
            InterlockedIncrement(&adapter->shared_trace.render_refs);
            if (!osvgpu_shared_trace_mapped(allocation)) {
                unmapped = TRUE;
                InterlockedIncrement(&adapter->shared_trace.render_unmapped);
                if (!entry->SegmentId)
                    InterlockedIncrement(&adapter->shared_trace.render_unmapped_segment_zero);
            }
        }
    }
    const NTSTATUS status = osvgpu_wddm_render_clear(context_handle, args);
    if (unmapped && status == STATUS_INVALID_PARAMETER) {
        InterlockedIncrement(&adapter->shared_trace.render_refused_with_unmapped);
        if (KeGetCurrentIrql() == PASSIVE_LEVEL)
            osvgpu_shared_trace_publish(adapter);
    }
    return status;
}

static void osvgpu_shared_trace_patch(osvgpu_wddm_adapter *adapter,
    IN_CONST_PDXGKARG_PATCH args)
{
    const LONG calls = InterlockedIncrement(&adapter->shared_trace.patch_calls);
    for (UINT i = 0; args->pAllocationList && i < args->AllocationListSize &&
             i < OSVGPU_SHARED_TRACE_LIST_MAX; ++i) {
        const DXGK_ALLOCATIONLIST *entry = &args->pAllocationList[i];
        osvgpu_wddm_allocation *allocation = entry->hDeviceSpecificAllocation;
        if (!osvgpu_shared_trace_surface(allocation))
            continue;
        InterlockedIncrement(&adapter->shared_trace.patch_refs);
        if (!osvgpu_shared_trace_mapped(allocation))
            InterlockedIncrement(&adapter->shared_trace.patch_unmapped);
        if (!entry->SegmentId)
            InterlockedIncrement(&adapter->shared_trace.patch_segment_zero);
        else
            InterlockedExchange(&allocation->trace_patched_fence,
                (LONG)args->SubmissionFenceId);
    }
    if (!(calls % OSVGPU_SHARED_TRACE_PUBLISH_PATCHES) &&
        KeGetCurrentIrql() == PASSIVE_LEVEL)
        osvgpu_shared_trace_publish(adapter);
}

/* After the aperture map has bound the surface. */
static void osvgpu_shared_trace_map(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    InterlockedIncrement(&adapter->shared_trace.maps);
    if (allocation->trace_last_address) {
        if (allocation->trace_last_address == allocation->gpu_virtual_address)
            InterlockedIncrement(&adapter->shared_trace.remaps_same_address);
        else
            InterlockedIncrement(&adapter->shared_trace.remaps_new_address);
    }
    allocation->trace_last_address = allocation->gpu_virtual_address;
    osvgpu_shared_trace_publish(adapter);
}

/* Before the aperture unmap frees the address. Fence ids wrap. */
static void osvgpu_shared_trace_unmap(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    InterlockedIncrement(&adapter->shared_trace.unmaps);
    const ULONG patched = (ULONG)InterlockedCompareExchange(
        &allocation->trace_patched_fence, 0, 0);
    const ULONG completed = (ULONG)InterlockedCompareExchange64(
        &adapter->graphics_completed_fence_id, 0, 0);
    if (patched && (LONG)(patched - completed) > 0) {
        InterlockedIncrement(&adapter->shared_trace.unmaps_with_submission_pending);
        InterlockedExchange(&adapter->shared_trace.pending_fence, (LONG)patched);
        InterlockedExchange(&adapter->shared_trace.completed_fence, (LONG)completed);
    }
    osvgpu_shared_trace_publish(adapter);
}
#endif
