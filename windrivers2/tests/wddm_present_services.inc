/* SPDX-License-Identifier: MIT */

static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *,
    osvgpu_wddm_allocation *);
static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *,
    osvgpu_wddm_allocation *);
static void osvgpu_wddm_release_pfn_tables(osvgpu_wddm_allocation *);

static unsigned acquired, released, unlocked, mdl_frees, allocation_frees, resource_frees;
static osvgpu_wddm_allocation *retiring;
static unsigned owned_unmaps, owned_page_frees, owned_mdl_frees;
static unsigned freed_backings;
static BOOLEAN fail_free_backing_once;
static unsigned vsync_lock_depth;
static int fast_mutex_depth;
static ULONGLONG reported_primary_address;
/* All runtime callbacks in this fixture run in one simulated caller. */
#undef PsGetCurrentProcess
#define PsGetCurrentProcess() ((PEPROCESS)(ULONG_PTR)17)
#define PsGetCurrentProcessId() ((HANDLE)(ULONG_PTR)17)
#define PsGetCurrentThreadId() ((HANDLE)(ULONG_PTR)23)
static unsigned setup_calls, owned_calls, external_calls, published;
static ULONG setup_status;
static ULONGLONG present_status_trace;
static ULONGLONG va_free_queued_count_trace;
static unsigned va_free_queued_count_writes, va_free_queued_record_writes;
static ULONGLONG va_drain_wait_trace, va_drain_gave_up_trace;
static osvgpu_wddm_va_record va_free_queued_record_trace;
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
static osvgpu_va_drain_tags va_tags_trace, va_tags_stop_trace;
static unsigned va_tags_writes, va_tags_stop_writes;
#endif

/* VaHistoryTrace: the copy the export allocates, and what it writes. */
static osvgpu_wddm_va_history va_export_copy, va_export_written;
static BOOLEAN va_export_allocation_fails;
static unsigned va_export_writes, timeout_record_writes;

static void osvgpu_wddm_record_binary(PWSTR name, const void *data, ULONG bytes)
{
    if (!wcscmp(name, L"WddmAsyncTerminalTimeoutTrace"))
        ++timeout_record_writes;
    if (!wcscmp(name, L"VaHistoryTrace")) {
        /* 88 bytes of header and last record, then 256 records of 56. */
        CHECK(bytes == 14424u && bytes == sizeof(va_export_written));
        CHECK(timeout_record_writes == va_export_writes + 1);
        memcpy(&va_export_written, data, bytes);
        ++va_export_writes;
    }
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    if (!wcscmp(name, L"VaDrainTagTrace") || !wcscmp(name, L"VaDrainTagStopTrace")) {
        /* No spin lock or fast mutex may be held for a registry write. */
        CHECK(!vsync_lock_depth && !fast_mutex_depth && bytes == sizeof(va_tags_trace));
        const BOOLEAN stop = !wcscmp(name, L"VaDrainTagStopTrace");
        memcpy(stop ? &va_tags_stop_trace : &va_tags_trace, data, bytes);
        ++*(stop ? &va_tags_stop_writes : &va_tags_writes);
    }
#endif
    if (!wcscmp(name, L"VaLastFreeWhileQueuedTrace")) {
        CHECK(bytes == sizeof(va_free_queued_record_trace));
        memcpy(&va_free_queued_record_trace, data, bytes);
        ++va_free_queued_record_writes;
    }
}

static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG data)
{
    const WCHAR expected[] = L"PresentStatusTrace";
    if (!wcscmp(name, expected))
        present_status_trace = data;
    if (!wcscmp(name, L"VaDrainWaitCountTrace"))
        va_drain_wait_trace = data;
    if (!wcscmp(name, L"VaDrainGaveUpCountTrace"))
        va_drain_gave_up_trace = data;
    if (!wcscmp(name, L"VaFreeWhileQueuedCountTrace")) {
        va_free_queued_count_trace = data;
        ++va_free_queued_count_writes;
    }
}

static void osvgpu_wddm_record_qai(ULONG sequence, PCWSTR field, ULONGLONG value)
{
    (void)sequence;
    (void)field;
    (void)value;
}

static void present_system_time(PLARGE_INTEGER time)
{
    time->QuadPart = 0;
}

#define KeQuerySystemTimePrecise present_system_time

static LARGE_INTEGER present_clock(PLARGE_INTEGER frequency)
{
    static LONGLONG tick;
    CHECK(!frequency);
    return (LARGE_INTEGER){.QuadPart = ++tick};
}

#define KeQueryPerformanceCounter present_clock

static NTSTATUS osvgpu_wddm_mode_result(ULONG operation, NTSTATUS status)
{
    (void)operation;
    return status;
}

static void osvgpu_wddm_record_allocation_rpc(NTSTATUS status,
    ULONG *header, ULONGLONG indices, BOOLEAN poisoned)
{
    CHECK(status == STATUS_SUCCESS && header && !indices && !poisoned);
}

static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter);
    ++setup_calls;
    return (NTSTATUS)setup_status;
}

static MDL mdls[40];
static unsigned mdl_count;
static UCHAR owned_storage[110 * PAGE_SIZE];
static UCHAR rebind_storage[13][469 * PAGE_SIZE];
static unsigned rebind_backings;
static BOOLEAN testing_rebind;
static DECLSPEC_ALIGN(PAGE_SIZE) UCHAR external_storage[3072 * PAGE_SIZE];
static PVOID producer_view, pinned_view;
static unsigned probe_calls;

static PVOID external_system_view(void)
{
    return pinned_view ? pinned_view : external_storage;
}

static PMDL new_mdl(PVOID address, ULONG bytes)
{
    CHECK(mdl_count < RTL_NUMBER_OF(mdls));
    PMDL mdl = &mdls[mdl_count++];
    mdl->MappedSystemVa = address;
    mdl->ByteCount = bytes;
    return mdl;
}

static PMDL allocate_owned(ULONG bytes)
{
    ++owned_calls;
    if (testing_rebind) {
        CHECK(rebind_backings < RTL_NUMBER_OF(rebind_storage) && bytes <= sizeof(rebind_storage[0]));
        return new_mdl(rebind_storage[rebind_backings++], bytes);
    }
    CHECK(bytes <= sizeof(owned_storage));
    return new_mdl(owned_storage, bytes);
}

static PMDL allocate_external(PVOID address, ULONG bytes)
{
    CHECK(address == (producer_view ? producer_view : external_storage));
    CHECK(bytes <= (producer_view ? PAGE_SIZE : sizeof(external_storage)));
    ++external_calls;
    return new_mdl(external_system_view(), bytes);
}

static void probe_external(PMDL mdl, KPROCESSOR_MODE mode, LOCK_OPERATION operation)
{
    CHECK(mode == UserMode && operation == IoModifyAccess);
    CHECK(mdl->MappedSystemVa == external_system_view());
    ++probe_calls;
}

static ULONGLONG pool[44][128];
static unsigned pool_count;

#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
/* These diagnostic exports share one scratch buffer, one copy at a time. */
static union {
    osvgpu_mapping_history mappings;
    osvgpu_binding_history bindings;
    osvgpu_submit_history submits;
} trace_copy;
#define is_trace_copy(pointer) ((const void *)(pointer) == (const void *)&trace_copy)
#else
#define is_trace_copy(pointer) FALSE
#endif

static PVOID allocate_pool(SIZE_T bytes)
{
    if (bytes == sizeof(va_export_copy))
        return va_export_allocation_fails ? NULL : &va_export_copy;
#if OSVGPU_INTERNAL_GPUMMU && OSVGPU_INTERNAL_NVUMD_SUBMIT
    if (bytes == sizeof(trace_copy.mappings) || bytes == sizeof(trace_copy.bindings) ||
        bytes == sizeof(trace_copy.submits))
        return &trace_copy;
#endif
    CHECK(pool_count < RTL_NUMBER_OF(pool) && bytes <= sizeof(pool[0]));
    return pool[pool_count++];
}

/* The fixture has no kernel or SEH. Guard against unexpected cleanup paths. */
#define __try if (1)
#define __except(filter) else
#undef GetExceptionCode
#define GetExceptionCode() STATUS_UNSUCCESSFUL
#define MmAllocatePagesForMdl(low, high, skip, bytes) allocate_owned(bytes)
static MEMORY_CACHING_TYPE last_alias_cache;
static PVOID map_locked_pages(PMDL mdl, MEMORY_CACHING_TYPE cache)
{
    last_alias_cache = cache;
    return mdl->MappedSystemVa;
}
#define MmMapLockedPagesSpecifyCache(mdl, mode, cache, ...) map_locked_pages(mdl, cache)
#undef MmGetSystemAddressForMdlSafe
#define MmGetSystemAddressForMdlSafe(mdl, priority) ((mdl)->MappedSystemVa)
#define IoAllocateMdl(address, bytes, ...) allocate_external(address, bytes)
#define MmProbeAndLockPages(mdl, mode, operation) probe_external(mdl, mode, operation)
#define ExAllocatePool2(flags, bytes, tag) allocate_pool(bytes)
#undef ExAcquireFastMutex
#define ExAcquireFastMutex(mutex) ((void)(mutex), ++fast_mutex_depth)
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock, irql) do { (void)(lock); CHECK(vsync_lock_depth++ == 0); *(irql) = PASSIVE_LEVEL; } while (0)
#define KeReleaseSpinLock(lock, irql) do { (void)(lock); (void)(irql); CHECK(vsync_lock_depth-- == 1); } while (0)

static VOID APIENTRY notify_primary_vsync(HANDLE device, DXGKARGCB_NOTIFY_INTERRUPT_DATA *data)
{
    CHECK(device && data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC &&
        data->CrtcVsync.VidPnTargetId == 0);
    reported_primary_address = data->CrtcVsync.PhysicalAddress.QuadPart;
}

#undef ExReleaseFastMutex
#define ExReleaseFastMutex(mutex) ((void)(mutex), --fast_mutex_depth)
/* wddm.c's release, which also writes a waiting failure record
 * (tests/host/test_wddm_rpc_failure.c runs that). */
static void osvgpu_wddm_escape_unlock(osvgpu_wddm_adapter *adapter)
{
    ExReleaseFastMutex(&adapter->escape_mutex);
}
#define MmIsAddressValid(address) ((address) != NULL)
static void unmap_owned(PVOID address, PMDL mdl);
static void free_owned_pages(PMDL mdl);
static void free_owned_mdl(PMDL mdl);
#define MmUnmapLockedPages(address, mdl) unmap_owned(address, mdl)
#define MmFreePagesFromMdl(mdl) free_owned_pages(mdl)
#define MmUnlockPages(mdl) do { CHECK((mdl)->MappedSystemVa == external_system_view()); ++unlocked; } while (0)
#define IoFreeMdl(mdl) do { CHECK((mdl)->MappedSystemVa == external_system_view()); ++mdl_frees; } while (0)
#undef ExFreePool
#define ExFreePool(mdl) free_owned_mdl(mdl)
#define ExFreePoolWithTag(pointer, tag) do { \
    CHECK(pointer); \
    if (is_trace_copy(pointer)) break; \
    if ((tag) == OSVGPU_WDDM_ALLOCATION_TAG) ++allocation_frees; \
    else { CHECK((tag) == OSVGPU_WDDM_RESOURCE_TAG); ++resource_frees; } \
} while (0)

static KIRQL test_irql;
#undef KeGetCurrentIrql
#define KeGetCurrentIrql() (test_irql)

static BOOLEAN identity_system_thread;
static unsigned identity_queries;
static const WCHAR identity_fixture_pnp[] = L"PCI\\VEN_10DE&DEV_26B1\\EXACT_INSTANCE";
static ULONG identity_property_bytes;
static NTSTATUS mock_instance_property(PDEVICE_OBJECT pdo, const DEVPROPKEY *key,
    LCID locale, ULONG flags, ULONG size, PVOID buffer, PULONG bytes, DEVPROPTYPE *type)
{
    CHECK(pdo && key->fmtid.Data1 == 0x78c34fc8 && key->pid == 256 &&
          locale == LOCALE_NEUTRAL && !flags && size == 400);
    ++identity_queries;
    memcpy(buffer, identity_fixture_pnp, sizeof(identity_fixture_pnp));
    *type = DEVPROP_TYPE_STRING;
    *bytes = identity_property_bytes;
    return STATUS_SUCCESS;
}
#define PsIsSystemThread(thread) (identity_system_thread)
#define IoGetDevicePropertyData mock_instance_property

static ULONG isolated_free_handles[3], isolated_free_count;
static BOOLEAN isolated_fail_alias;

static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter && isolated_free_count < RTL_NUMBER_OF(isolated_free_handles));
    return isolated_free_count + 1;
}

static NTSTATUS osvgpu_wddm_rpc_exchange(osvgpu_wddm_adapter *adapter,
    ULONG function, ULONG bytes, ULONG sequence)
{
    CHECK(function == OSVGPU_FN_FREE && bytes == OSVGPU_FREE_MESSAGE &&
          sequence == isolated_free_count + 1);
    ULONG handle;
    memcpy(&handle, (const BYTE *)adapter->message_page + OSVGPU_RPC_HEADER_BYTES + 8,
        sizeof(handle));
    isolated_free_handles[isolated_free_count++] = handle;
    return isolated_fail_alias ? STATUS_DEVICE_BUSY : STATUS_SUCCESS;
}

/* The drain sleeps between looks at the queue. Each sleep here moves the clock
 * 1 ms on and, when asked to, retires the head packet, as the completion timer
 * would. No lock or fast mutex may be held across it. */
static unsigned drain_delays, drain_retire_every;
static osvgpu_wddm_adapter *drain_adapter;
static NTSTATUS drain_delay(LONGLONG interval);
#undef KeDelayExecutionThread
#define KeDelayExecutionThread(mode, alertable, delay) drain_delay((delay)->QuadPart)
/* Render itself is replaced: it writes two DMA private records, moves the
 * pointer past them and says that it ran out of DMA buffer. */
static NTSTATUS osvgpu_wddm_render_clear(HANDLE context_handle, INOUT_PDXGKARG_RENDER args);

static void osvgpu_wddm_release_resource_handle(
    osvgpu_wddm_resource_handles *handles, ULONG suffix)
{
    (void)handles;
    CHECK(!(suffix));
}
