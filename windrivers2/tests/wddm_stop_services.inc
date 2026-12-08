/* SPDX-License-Identifier: MIT */

static NTSTATUS osvgpu_wddm_preempt_export(osvgpu_wddm_adapter *, PCWSTR);
static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *, osvgpu_wddm_allocation *);
static void osvgpu_wddm_release_allocation_backing(osvgpu_wddm_allocation *);

static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *adapter)
{
    ExReleaseFastMutex(&adapter->escape_mutex);
}

#if OSVGPU_INTERNAL_GPUMMU
static void osvgpu_wddm_gpuva_forget(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
}
#endif

#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
static void osvgpu_wddm_va_tags_save(osvgpu_wddm_adapter *adapter, ULONG reason)
{
    (void)adapter;
    ++va_tags_saves;
    va_tags_save_reason = reason;
}
#endif

#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT
static void osvgpu_wddm_record_adopt_state(osvgpu_wddm_adapter *adapter)
{
    (void)adapter;
    ++adopt_state_records;
}
#endif

/* Any unexpected allocation or mapping fails the CPU-only stop replay. */
#define MmAllocatePagesForMdl(...) (ExitProcess(1), (PMDL)0)
#define MmMapLockedPagesSpecifyCache(...) (ExitProcess(1), (PVOID)0)
