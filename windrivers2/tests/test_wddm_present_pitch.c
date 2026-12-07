/* SPDX-License-Identifier: MIT */
/* Real WDDM callbacks with WDK types, simulated MDLs and GPU publication. */
#include <ntddk.h>
#include <dispmprt.h>
#if OSVGPU_INTERNAL_GPUMMU
#include "../src/kmd/osvgpu_wddm_gpuva.inc"
#include "../src/kmd/osvgpu_wddm_gpummu.inc"
#endif
#include "../src/kmd/osvgpu_wddm_primary.inc"
#include "../src/kmd/osvgpu_wddm_va_history.inc"
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
#include "../src/kmd/osvgpu_wddm_va_tags.inc"
#endif
/* The address history's clock: a counter, so that records can be told apart. */
static ULONGLONG va_history_clock;
#define KeQueryInterruptTimePrecise(qpc) (*(qpc) = 0, ++va_history_clock)
/* No kernel here: the fixture is single threaded. */
#define ExAcquireFastMutex(mutex) ((void)(mutex))
#define ExReleaseFastMutex(mutex) ((void)(mutex))
#include "../src/kmd/osvgpu_wddm_post.inc"
#include "../src/kmd/osvgpu_wddm_stretch.c"
#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#include "osvgpu/texture.h"
#include "osvgpu/wddm_compute_general.h"
#include "osvgpu/spirv_graphics.h"

__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
__declspec(dllimport) HANDLE WINAPI CreateFileMappingW(
    HANDLE, PVOID, DWORD, DWORD, DWORD, PCWSTR);
__declspec(dllimport) PVOID WINAPI MapViewOfFile(
    HANDLE, DWORD, DWORD, DWORD, SIZE_T);
__declspec(dllimport) BOOL WINAPI UnmapViewOfFile(const VOID *);
__declspec(dllimport) BOOL WINAPI CloseHandle(HANDLE);

#define TEST_FILE_MAP_WRITE 0x0002u
int __cdecl printf(const char *, ...);
int __cdecl puts(const char *);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ExitProcess(1); } } while (0)

/* Keep the null message-page check in the extracted CreateAllocation. */
typedef struct {
    PDEVICE_OBJECT physical_device;
    ULONG source_address_trace_id;
    ULONG source_identity_chars;
    WCHAR source_identity_instance[200];
    DECLSPEC_ALIGN(8) volatile LONG64 source_identity_start;
    LIST_ENTRY allocations;
    FAST_MUTEX escape_mutex;
    KSPIN_LOCK vsync_lock;

    volatile BOOLEAN display_source_visible;
    KSPIN_LOCK graphics_submit_lock;
    struct osvgpu_wddm_allocation *d16_active_source, *d16_active_destination;
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    LIST_ENTRY clear_reference_allocations;
    ULONGLONG clear_reference_sequence;
#endif
    volatile LONG vsync_report_count;
    DXGKRNL_INTERFACE dxgk;
    ULONG *message_page, *send_page;
    BOOLEAN rpc_poisoned;
    osvgpu_wddm_primary_binding primary_binding;
    osvgpu_wddm_flip_latch flip_latch;
    volatile LONG vsync_enabled, display_mode_active;
    volatile LONG flip_arm_count, flip_latch_count;
    ULONG resource_handles;
    osvgpu_wddm_post_display post;
    /* What DestroyAllocation looks through for queued references. */
    struct { osvgpu_wddm_post_frame frame; ULONG fence_id; ULONGLONG dma_epoch; }
        graphics_queue[128];
    ULONG graphics_queue_head, graphics_queue_count;
    /* The wait before a GPU address is freed (card #201). */
    int graphics_completion_state;
    DECLSPEC_ALIGN(8) volatile LONG64 dma_epoch;
    volatile LONG va_drain_waits, va_drain_gave_up;
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    osvgpu_va_drain_tags va_tags;
    ULONGLONG va_tags_saved_100ns;
#endif
    osvgpu_wddm_va_history va_history;
    /* What the terminal timeout worker also writes and clears. */
    ULONGLONG graphics_timeout_snapshot[2];
    volatile LONG graphics_timeout_work_pending;
    ULONGLONG va_frees_while_queued_exported;
} osvgpu_wddm_adapter;

/* These cases publish no host handles, so the extracted free path never
 * holds a suffix to release. test_wddm_resource_handles.py covers that. */
#define osvgpu_wddm_release_resource_handle(handles, suffix) CHECK(!(suffix))

typedef struct osvgpu_wddm_allocation osvgpu_wddm_allocation;
static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *,
    osvgpu_wddm_allocation *);
static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *,
    osvgpu_wddm_allocation *);
static void osvgpu_wddm_release_pfn_tables(osvgpu_wddm_allocation *);

static volatile LONG osvgpu_wddm_standard_allocation_call_count;
static volatile LONG osvgpu_wddm_create_allocation_call_count;
static volatile LONG osvgpu_wddm_open_allocation_call_count;
static volatile LONG osvgpu_wddm_destroy_allocation_call_count;
static LONG osvgpu_wddm_mpo3_calls, osvgpu_wddm_mpo3_disables,
    osvgpu_wddm_mpo3_enabled_rejections;
static unsigned acquired, released, unlocked, mdl_frees, allocation_frees, resource_frees;
static osvgpu_wddm_allocation *retiring;
static unsigned owned_unmaps, owned_page_frees, owned_mdl_frees;
static unsigned freed_backings;
static BOOLEAN fail_free_backing_once;
static unsigned vsync_lock_depth;
static int fast_mutex_depth;
static ULONGLONG reported_primary_address;
static volatile LONG osvgpu_wddm_allocation_callback_sequence;
static volatile LONG osvgpu_wddm_present_call_count;
static volatile LONG osvgpu_wddm_informational_etw_enabled;
static DECLSPEC_ALIGN(8) volatile LONG64 osvgpu_wddm_allocation_trace_sequence;
#define PsGetCurrentProcessId() ((HANDLE)(ULONG_PTR)17)
#define PsGetCurrentThreadId() ((HANDLE)(ULONG_PTR)23)
static volatile LONG osvgpu_wddm_qai_sequence;
static volatile LONG osvgpu_wddm_source_address_count;
static DECLSPEC_ALIGN(8) volatile LONG64 osvgpu_wddm_identity_start_sequence;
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

static void query_time(PLARGE_INTEGER time)
{
    time->QuadPart = 0;
}

#define KeQuerySystemTimePrecise query_time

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

static PVOID allocate_pool(SIZE_T bytes)
{
    if (bytes == sizeof(va_export_copy))
        return va_export_allocation_fails ? NULL : &va_export_copy;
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
#define osvgpu_wddm_escape_unlock(adapter) \
    ExReleaseFastMutex(&(adapter)->escape_mutex)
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
#include "present_callbacks.inc"

static NTSTATUS drain_delay(LONGLONG interval)
{
    CHECK(interval == -10000 && !vsync_lock_depth && !fast_mutex_depth && drain_adapter);
    ++drain_delays;
    va_history_clock += 10000;
    if (drain_retire_every && !(drain_delays % drain_retire_every) &&
        drain_adapter->graphics_queue_count) {
        drain_adapter->graphics_queue_head =
            (drain_adapter->graphics_queue_head + 1) % OSVGPU_WDDM_SUBMIT_QUEUE_SIZE;
        --drain_adapter->graphics_queue_count;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_render_clear(HANDLE context_handle, INOUT_PDXGKARG_RENDER args)
{
    CHECK(context_handle && args->DmaBufferPrivateDataSize >= 3 * sizeof(osvgpu_wddm_dma_private));
    osvgpu_wddm_dma_private *record = args->pDmaBufferPrivateData;
    const UCHAR *bytes = args->pDmaBufferPrivateData;
    for (UINT i = 0; i < args->DmaBufferPrivateDataSize; ++i)
        CHECK(!bytes[i]); /* nothing stale is left to be read as a number */
    for (unsigned i = 0; i < 2; ++i) {
        record[i].magic = OSVGPU_WDDM_DMA_PRIVATE_MAGIC;
        record[i].size = sizeof(record[i]);
    }
    args->pDmaBufferPrivateData = record + 2;
    args->DmaBufferPrivateDataSize -= 2 * sizeof(*record);
    return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

static osvgpu_present_route_v1 route_event;
static unsigned route_events;
static osvgpu_wddm_present_event present_event;
static unsigned present_events;
static unsigned present_rejections;
static osvgpu_wddm_present_rejection present_rejection;

static VOID APIENTRY capture_present_event(const GUID *guid, UCHAR type,
    USHORT bytes, PVOID data)
{
    if (!memcmp(guid, &osvgpu_present_route_guid, sizeof(*guid))) {
        CHECK(type == 1 && bytes == sizeof(route_event));
        memcpy(&route_event, data, bytes);
        CHECK(route_event.version == 1 && route_event.bytes == bytes);
        CHECK(route_event.begin_qpc < route_event.end_qpc);
        CHECK(route_event.pid == 17 && route_event.tid == 23);
        CHECK(route_event.sequence == (ULONG)osvgpu_wddm_present_call_count);
        ++route_events;
        printf("PRESENT-ROUTE-V1 %lld ", route_event.end_qpc);
        for (USHORT i = 0; i < bytes; ++i)
            printf("%02x", ((const UCHAR *)data)[i]);
        puts("");
        return;
    }
    if (!memcmp(guid, &osvgpu_wddm_present_rejection_guid, sizeof(*guid))) {
        CHECK(type == 1 && bytes == sizeof(present_rejection));
        memcpy(&present_rejection, data, bytes);
        CHECK(present_rejection.sequence == present_event.sequence &&
              present_rejection.status == present_event.status);
        ++present_rejections;
        return;
    }
    CHECK(!memcmp(guid, &osvgpu_wddm_present_event_guid, sizeof(*guid)));
    CHECK(type == 1 && bytes == sizeof(present_event));
    memcpy(&present_event, data, bytes);
    CHECK(present_event.begin_qpc < present_event.end_qpc);
    CHECK(present_event.sequence == (ULONG)osvgpu_wddm_present_call_count);
    ++present_events;
    /* Fixture stream uses the same header/payload envelope as the ETL exporter.
     * The mocked kernel clock and synthetic PID/TID are fixture-local. */
    printf("PRESENT-KMD 1 1 %lld ", present_event.end_qpc);
    for (USHORT i = 0; i < bytes; ++i)
        printf("%02x", ((const UCHAR *)data)[i]);
    puts("");
}

static void unmap_owned(PVOID address, PMDL mdl)
{
    CHECK(retiring && retiring->owns_backing_pages && !retiring->gpu_virtual_address);
    CHECK(retiring->backing_mdl == mdl && mdl->MappedSystemVa == address);
    CHECK(owned_unmaps == owned_page_frees && owned_page_frees == owned_mdl_frees);
    ++owned_unmaps;
}

static void free_owned_pages(PMDL mdl)
{
    CHECK(retiring && retiring->backing_mdl == mdl && retiring->owns_backing_pages);
    CHECK(owned_unmaps == owned_page_frees + 1 && owned_page_frees == owned_mdl_frees);
    CHECK(mdl->ByteCount == retiring->desc.allocation_bytes);
    RtlFillMemory(mdl->MappedSystemVa, mdl->ByteCount, 0xdd);
    ++owned_page_frees;
}

static void free_owned_mdl(PMDL mdl)
{
    CHECK(retiring && retiring->backing_mdl == mdl && retiring->owns_backing_pages);
    CHECK(owned_unmaps == owned_page_frees && owned_page_frees == owned_mdl_frees + 1);
    ++owned_mdl_frees;
}

static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    CHECK(adapter && allocation->page_count == allocation->desc.allocation_bytes / PAGE_SIZE);
    allocation->gpu_virtual_address = 0x100000ull * ++published;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    CHECK(adapter && allocation == retiring && allocation->gpu_virtual_address && !vsync_lock_depth);
    /* Whatever callback got here has waited for the packets that could name it. */
    CHECK(!allocation->last_dma_epoch || !osvgpu_wddm_dma_may_be_queued(adapter,
        (ULONGLONG)allocation->last_dma_epoch));
    if (fail_free_backing_once) {
        fail_free_backing_once = FALSE;
        return STATUS_UNSUCCESSFUL;
    }
    if (allocation->compute_owner) {
        const NTSTATUS status = test_isolated_free_gpu_backing(adapter, allocation);
        if (!NT_SUCCESS(status)) return status;
    } else {
        allocation->gpu_virtual_address = 0;
    }
    ++freed_backings;
    return STATUS_SUCCESS;
}

static void osvgpu_wddm_release_pfn_tables(osvgpu_wddm_allocation *allocation)
{
    CHECK(allocation == retiring && !allocation->gpu_virtual_address);
}

static osvgpu_wddm_allocation *opening;
static D3DKMT_HANDLE duplicate_open_handle;
static unsigned handle_process, opening_process;

static PVOID APIENTRY acquire_data(const DXGKARGCB_GETHANDLEDATA *args,
    DXGKARG_RELEASE_HANDLE *release)
{
    CHECK(args->Type == DXGK_HANDLE_ALLOCATION);
    if (handle_process != opening_process ||
        (args->hObject != published &&
         (!duplicate_open_handle || args->hObject != duplicate_open_handle)))
        return NULL;
    ++acquired;
    *release = opening;
    return opening;
}

static VOID APIENTRY release_data(DXGKARGCB_RELEASEHANDLEDATA args)
{
    CHECK(args.ReleaseHandle == opening && args.Type == DXGK_HANDLE_ALLOCATION);
    ++released;
}

static osvgpu_wddm_allocation *create_and_open(osvgpu_wddm_device *device,
    void *description, ULONG size, ULONG pitch, BOOLEAN owned)
{
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = description,
        .PrivateDriverDataSize = size};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    const unsigned old_owned = owned_calls, old_external = external_calls;
    CHECK(osvgpu_wddm_create_allocation(device->adapter, &create) == STATUS_SUCCESS);
    osvgpu_wddm_allocation *allocation = info.hAllocation;
    CHECK(allocation && allocation->desc.pitch == pitch);
    CHECK(info.Size == ((pitch * allocation->desc.height + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u)));
    CHECK(info.Size == allocation->desc.allocation_bytes && !info.PitchAlignedSize);
    CHECK(allocation->owns_backing_pages == owned);
    CHECK(info.FlagsWddm2.CpuVisible);
    CHECK(info.FlagsWddm2.ExistingSysMem == !owned);
    CHECK(info.FlagsWddm2.Cached == !owned);
    /* A GPU-MMU build has to ask for the aperture mapping that a default build
     * gets without asking (card #270). */
    CHECK(info.FlagsWddm2.AccessedPhysically == OSVGPU_INTERNAL_GPUMMU);
    CHECK(info.PreferredSegment.SegmentId0 == OSVGPU_APERTURE_SEGMENT_ID);
    CHECK(info.SupportedReadSegmentSet == 1u << (OSVGPU_APERTURE_SEGMENT_ID - 1u));
    CHECK(info.SupportedWriteSegmentSet == info.SupportedReadSegmentSet);
    CHECK(!info.EvictionSegmentSet);
    CHECK(owned_calls == old_owned + owned && external_calls == old_external + !owned);

    opening = allocation;
    DXGK_OPENALLOCATIONINFO open_info = {.hAllocation = published,
        .pPrivateDriverData = description, .PrivateDriverDataSize = size};
    DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &open_info};
    open.Flags.Create = TRUE;
    CHECK(osvgpu_wddm_open_allocation(device, &open) == STATUS_SUCCESS);
    CHECK(open_info.hDeviceSpecificAllocation == allocation);
    CHECK(allocation->desc.pitch == pitch);
    if (owned) {
        osvgpu_wddm_primary_desc *desc = description;
        CHECK(desc->pitch == pitch && desc->gpu_virtual_address == allocation->gpu_virtual_address);
    } else {
        osvgpu_umd_resource_desc *desc = description;
        CHECK(desc->pitch == pitch && desc->gpu_virtual_address == allocation->gpu_virtual_address);
    }
    /* A consumer's non-create open resolves the published backing. Its private
     * blob is input on this path, and may also be absent at the KMD callback. */
    osvgpu_wddm_device consumer = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = device->adapter};
    BYTE saved[sizeof(osvgpu_umd_resource_desc)];
    CHECK(size <= sizeof(saved));
    memcpy(saved, description, size);
    const PMDL mdl = allocation->backing_mdl;
    const PVOID backing = allocation->backing_system_address;
    const ULONGLONG gpu_va = allocation->gpu_virtual_address;
    CHECK(mdl && backing && gpu_va);
    open.Flags.Create = FALSE;
    open_info.hDeviceSpecificAllocation = NULL;
    CHECK(osvgpu_wddm_open_allocation(&consumer, &open) == STATUS_SUCCESS);
    CHECK(open_info.hDeviceSpecificAllocation == allocation);
    CHECK(!memcmp(saved, description, size));
    open_info.pPrivateDriverData = NULL;
    open_info.PrivateDriverDataSize = 0;
    open_info.hDeviceSpecificAllocation = NULL;
    CHECK(osvgpu_wddm_open_allocation(&consumer, &open) == STATUS_SUCCESS);
    CHECK(open_info.hDeviceSpecificAllocation == allocation);
    CHECK(allocation->backing_mdl == mdl && allocation->backing_system_address == backing);
    CHECK(allocation->gpu_virtual_address == gpu_va && allocation->desc.pitch == pitch);
    return allocation;
}

static osvgpu_wddm_dma_private private_data;

static void present(osvgpu_wddm_context *context, osvgpu_wddm_allocation *source,
    osvgpu_wddm_allocation *destination, NTSTATUS expected)
{
    ULONG dma[OSVGPU_TWOD_RECT_DWORDS] = {0};
    DXGK_ALLOCATIONLIST allocations[DXGK_PRESENT_DESTINATION_INDEX + 1] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = source;
    allocations[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = destination;
    D3DDDI_PATCHLOCATIONLIST patches[2] = {0};
    DXGKARG_PRESENT args = {.pDmaBuffer = dma, .DmaSize = sizeof(dma),
        .pDmaBufferPrivateData = &private_data, .DmaBufferPrivateDataSize = sizeof(private_data),
        .pAllocationList = allocations, .pPatchLocationListOut = patches,
        .NumSrcAllocations = 1, .NumDstAllocations = destination != NULL,
        .PatchLocationListOutSize = RTL_NUMBER_OF(patches),
        .SrcRect = {0, 0, min(300u, source->desc.width), min(300u, source->desc.height)},
        .DstRect = {0, 0, min(300u, source->desc.width), min(300u, source->desc.height)}};
    args.Flags.Blt = 1;
    RtlZeroMemory(&private_data, sizeof(private_data));
    const unsigned old_setup = setup_calls;
    NTSTATUS status = osvgpu_wddm_present(context, &args);
    printf("Present src=%u dst=%u status=%08lx DMA=%lu\n",
        source->desc.pitch, destination ? destination->desc.pitch : 0,
        (ULONG)status, private_data.dma_bytes);
    CHECK(status == expected);
    CHECK(present_status_trace == (ULONG)expected);
    if (expected == STATUS_SUCCESS) {
        CHECK(setup_calls == old_setup + 1);
        CHECK(private_data.dma_bytes == 49 * sizeof(ULONG) && args.MultipassOffset == 1);
        CHECK(args.pDmaBuffer == dma + 49 && args.pPatchLocationListOut == patches + 2);
        CHECK(dma[patches[0].PatchOffset / sizeof(ULONG) - 3] == destination->desc.pitch);
        CHECK(dma[patches[1].PatchOffset / sizeof(ULONG) - 3] == source->desc.pitch);
        CHECK(patches[0].SlotId == DXGK_PRESENT_DESTINATION_INDEX);
        CHECK(patches[1].SlotId == DXGK_PRESENT_SOURCE_INDEX);
        DXGKARG_PATCH patch = {
            .hDevice = context->device, .pDmaBuffer = dma, .DmaBufferSize = sizeof(dma),
            .pAllocationList = allocations, .AllocationListSize = RTL_NUMBER_OF(allocations),
            .pPatchLocationList = patches, .PatchLocationListSize = RTL_NUMBER_OF(patches),
            .PatchLocationListSubmissionLength = 2, .DmaBufferSubmissionEndOffset = sizeof(dma),
        };
        ULONG dst_address = patches[0].PatchOffset / sizeof(ULONG);
        ULONG src_address = patches[1].PatchOffset / sizeof(ULONG);
        dma[dst_address + 1] = dma[src_address + 1] = 0;
        CHECK(osvgpu_wddm_patch_dma_buffer(context->device->adapter, &patch) == STATUS_SUCCESS);
        CHECK(dma[dst_address + 1] == (ULONG)destination->gpu_virtual_address);
        CHECK(dma[src_address + 1] == (ULONG)source->gpu_virtual_address);
    } else {
        CHECK(setup_calls == old_setup);
        CHECK(!private_data.dma_bytes && !args.MultipassOffset);
        CHECK(args.pDmaBuffer == dma && args.pPatchLocationListOut == patches);
        CHECK(dma[0] == 0 && patches[0].PatchOffset == 0);
        args.DmaSize = 0;
        CHECK(osvgpu_wddm_present(context, &args) == expected);
        CHECK(setup_calls == old_setup);
    }
}

/* Interpret the linear, point-sampled copy packet emitted by Present. */
static void replay_present_copy(const ULONG *dma, const ULONG *source, ULONG *destination)
{
    CHECK(dma[2] == 0x200a6080 && dma[21] == 0x2004608c);
    CHECK(dma[3] == 0xcf && dma[4] == 1 && dma[22] == 0xcf && dma[23] == 1);
    CHECK(dma[13] == 0x200160a4 && dma[14] == 0 && dma[19] == 0x200160ab && dma[20] == 3);
    CHECK(dma[26] == 0x20056091 && dma[32] == 0x20016222);
    CHECK(dma[33] == 1 && dma[34] == 0x20016223 && dma[35] == 1 && dma[36] == 0x200c622c);
    const ULONG *copy = dma + 37;
    CHECK(copy[4] == 0 && copy[5] == 1 && copy[6] == 0 && copy[7] == 1);
    CHECK(copy[8] == 0 && copy[10] == 0);
    CHECK(dma[8] == 256 && dma[27] == 128);
    CHECK(dma[9] == 23 && dma[10] == 9 && dma[28] == 19 && dma[29] == 8);
    CHECK(copy[0] < 23 && copy[1] < 9 && copy[9] < 19 && copy[11] < 8);
    CHECK(copy[2] > 0 && copy[2] <= min(23 - copy[0], 19 - copy[9]));
    CHECK(copy[3] > 0 && copy[3] <= min(9 - copy[1], 8 - copy[11]));
    for (ULONG y = 0; y < copy[3]; ++y)
        for (ULONG x = 0; x < copy[2]; ++x)
            destination[(copy[1] + y) * (dma[8] / 4) + copy[0] + x] =
                source[(copy[11] + y) * (dma[27] / 4) + copy[9] + x];
}

/* A Present blit reads a BGRX8 surface as X8R8G8B8 and never writes one. */
static void check_bgrx_present(osvgpu_wddm_context *context)
{
    MDL source_mdl = {0}, destination_mdl = {0};
    osvgpu_wddm_allocation source = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .gpu_virtual_address = 0x100000, .backing_mdl = &source_mdl,
        .desc = {.width = 64, .height = 64, .pitch = 256, .allocation_bytes = 16384,
            .format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM}};
    osvgpu_wddm_allocation destination = source;
    destination.gpu_virtual_address = 0x200000;
    destination.backing_mdl = &destination_mdl;
    const struct { ULONG format, word; } targets[] = {
        {OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, 0xcf},
        {OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, 0xd5},
    };
    DXGK_ALLOCATIONLIST allocations[DXGK_PRESENT_DESTINATION_INDEX + 1] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &source;
    allocations[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = &destination;
    for (ULONG i = 0; i < RTL_NUMBER_OF(targets); ++i) {
        destination.desc.format = targets[i].format;
        present(context, &source, &destination, STATUS_SUCCESS);
        ULONG dma[OSVGPU_TWOD_RECT_DWORDS] = {0};
        D3DDDI_PATCHLOCATIONLIST patches[2] = {0};
        DXGKARG_PRESENT args = {.pDmaBuffer = dma, .DmaSize = sizeof(dma),
            .pDmaBufferPrivateData = &private_data,
            .DmaBufferPrivateDataSize = sizeof(private_data),
            .pAllocationList = allocations, .pPatchLocationListOut = patches,
            .PatchLocationListOutSize = RTL_NUMBER_OF(patches),
            .SrcRect = {0, 0, 64, 64}, .DstRect = {0, 0, 64, 64}};
        args.Flags.Blt = 1;
        memset(&private_data, 0xcd, sizeof(private_data));
        CHECK(osvgpu_wddm_present_tracked(context, &args) == STATUS_SUCCESS);
        CHECK(dma[3] == targets[i].word && dma[22] == 0xe6);
        /* The copy's DMA buffer and both its surfaces carry one number. */
        CHECK(private_data.dma_epoch &&
              (ULONGLONG)source.last_dma_epoch == private_data.dma_epoch &&
              (ULONGLONG)destination.last_dma_epoch == private_data.dma_epoch);
    }
    destination.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_UNORM;
    present(context, &source, &destination, STATUS_INVALID_HANDLE);
    destination.desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    source.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    present(context, &source, &destination, STATUS_INVALID_HANDLE);
    source.desc.flags = 0;
    source.desc.format = OSVGPU_DXGI_FORMAT_BGRX8_SRGB;
    present(context, &source, &destination, STATUS_INVALID_HANDLE);
    puts("KMD BGRX8 Present: read as X8R8G8B8; refused as destination, tiled or sRGB");
}

/* What a Present packet tells the framebuffer copy (card #120). */
static void check_present_frames(osvgpu_wddm_context *context)
{
    MDL source_mdl = {0}, destination_mdl = {0};
    osvgpu_wddm_allocation source = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .gpu_virtual_address = 0x100000, .backing_mdl = &source_mdl,
        .desc = {.width = 64, .height = 64, .pitch = 256, .allocation_bytes = 16384,
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM}};
    osvgpu_wddm_allocation destination = source;
    destination.gpu_virtual_address = 0x200000;
    destination.backing_mdl = &destination_mdl;
    destination.is_primary = destination.is_standard = TRUE;
    DXGK_ALLOCATIONLIST allocations[DXGK_PRESENT_DESTINATION_INDEX + 1] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &source;
    allocations[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = &destination;
    ULONG dma[2 * OSVGPU_TWOD_RECT_DWORDS];
    D3DDDI_PATCHLOCATIONLIST patches[4];
    DXGKARG_PRESENT args;
    RECT regions[2];

#define FRAME_PRESENT(setup, wanted_source, wanted_destination) do { \
    RtlZeroMemory(&args, sizeof(args)); \
    args.pDmaBuffer = dma; args.DmaSize = sizeof(dma); \
    args.pDmaBufferPrivateData = &private_data; \
    args.DmaBufferPrivateDataSize = sizeof(private_data); \
    args.pAllocationList = allocations; args.pPatchLocationListOut = patches; \
    args.PatchLocationListOutSize = RTL_NUMBER_OF(patches); \
    args.SrcRect = (RECT){0, 0, 64, 64}; args.DstRect = (RECT){0, 0, 64, 64}; \
    args.Flags.Blt = 1; \
    setup; \
    memset(&private_data.present, 0xa5, sizeof(private_data.present)); \
    CHECK(osvgpu_wddm_present(context, &args) == STATUS_SUCCESS); \
    CHECK(private_data.reserved == 1 && \
          private_data.present.source == (PVOID)(wanted_source) && \
          private_data.present.destination == (PVOID)(wanted_destination)); \
} while (0)

    /* All of a caller's own surface over all of a primary, with no
     * sub-rectangle or with one that is the whole of it. */
    FRAME_PRESENT((void)0, &source, &destination);
    regions[0] = (RECT){0, 0, 64, 64};
    FRAME_PRESENT((args.SubRectCnt = 1, args.pDstSubRects = regions), &source, &destination);
    /* Part of it: only the primary has the picture. */
    regions[0] = (RECT){8, 8, 24, 24};
    FRAME_PRESENT((args.SubRectCnt = 1, args.pDstSubRects = regions), NULL, &destination);
    regions[0] = (RECT){0, 0, 64, 32};
    regions[1] = (RECT){0, 32, 64, 64};
    FRAME_PRESENT((args.SubRectCnt = 2, args.pDstSubRects = regions), NULL, &destination);
    /* The second pass of a Present split over two DMA buffers. */
    FRAME_PRESENT((args.SubRectCnt = 2, args.pDstSubRects = regions,
                   args.MultipassOffset = 1), NULL, &destination);
    /* Part of the source stretched over the whole primary. */
    FRAME_PRESENT(args.SrcRect = ((RECT){0, 0, 32, 32}), NULL, &destination);
    /* A fill has no source. */
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = NULL;
    FRAME_PRESENT((args.Flags.Blt = 0, args.Flags.ColorFill = 1), NULL, &destination);
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &source;
    /* Sources that VidMm backs, or that may become so, are not cached. */
    source.is_standard = TRUE;
    FRAME_PRESENT((void)0, NULL, &destination);
    source.is_standard = FALSE;
    source.section_backed = TRUE;
    FRAME_PRESENT((void)0, NULL, &destination);
    source.section_backed = FALSE;
    source.owns_backing_pages = TRUE;
    FRAME_PRESENT((void)0, NULL, &destination);
    source.owns_backing_pages = FALSE;
    /* A source of another size. */
    source.desc.height = 32;
    FRAME_PRESENT((args.SrcRect = (RECT){0, 0, 64, 32}, args.DstRect = args.SrcRect),
                  NULL, &destination);
    source.desc.height = 64;
    /* A Present to anything but a primary tells the copy nothing. */
    destination.is_primary = FALSE;
    FRAME_PRESENT((void)0, NULL, NULL);
#undef FRAME_PRESENT
    puts("KMD Present: records a cached source only for a whole copy onto a primary");
}

static void check_partial_present(osvgpu_wddm_context *context)
{
    context->device->adapter->dxgk.DxgkCbLogEtwEvent = capture_present_event;
    ULONG source_pixels[8 * 32], destination_pixels[9 * 64];
    MDL source_mdl = {0}, destination_mdl = {0};
    osvgpu_wddm_allocation source = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .gpu_virtual_address = 0x100000, .backing_mdl = &source_mdl,
        .desc = {.width = 19, .height = 8, .pitch = 128,
            .allocation_bytes = sizeof(source_pixels),
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM}};
    osvgpu_wddm_allocation destination = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .is_primary = TRUE, .gpu_virtual_address = 0x200000, .backing_mdl = &destination_mdl,
        .desc = {.width = 23, .height = 9, .pitch = 256,
            .allocation_bytes = sizeof(destination_pixels),
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM}};
    DXGK_ALLOCATIONLIST allocations[DXGK_PRESENT_DESTINATION_INDEX + 1] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &source;
    allocations[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = &destination;
    RECT regions[] = {{10, 5, 13, 7}, {22, 8, 23, 9}};
    ULONG dma[OSVGPU_TWOD_RECT_DWORDS];
    D3DDDI_PATCHLOCATIONLIST patches[2];
    DXGKARG_PRESENT args = {.DmaSize = sizeof(dma),
        .pDmaBufferPrivateData = &private_data, .DmaBufferPrivateDataSize = sizeof(private_data),
        .pAllocationList = allocations, .PatchLocationListOutSize = RTL_NUMBER_OF(patches),
        .SrcRect = {2, 3, 17, 8}, .DstRect = {8, 4, 23, 9},
        .SubRectCnt = RTL_NUMBER_OF(regions), .pDstSubRects = regions};
    args.Flags.Blt = 1;
    for (ULONG i = 0; i < RTL_NUMBER_OF(source_pixels); ++i)
        source_pixels[i] = 0xff010000u + i;
    for (ULONG i = 0; i < RTL_NUMBER_OF(destination_pixels); ++i)
        destination_pixels[i] = 0x12340000u + i;

    /* 192 is a multiple of 64 but not of 128: the 2D engine faults on it. */
    destination.desc.pitch = 192;
    args.pDmaBuffer = dma;
    args.pPatchLocationListOut = patches;
    CHECK(osvgpu_wddm_present(context, &args) == STATUS_INVALID_PARAMETER);
    CHECK(!args.MultipassOffset && args.pDmaBuffer == dma && args.pPatchLocationListOut == patches);
    destination.desc.pitch = 256;

    args.DmaSize = 49 * sizeof(ULONG);
    osvgpu_wddm_control_etw_logging(TRUE, 0, 0);
    for (ULONG pass = 0; pass < RTL_NUMBER_OF(regions); ++pass) {
        args.pDmaBuffer = dma;
        args.pPatchLocationListOut = patches;
        const unsigned old_events = present_events, old_rejections = present_rejections;
        const NTSTATUS status = pass == 0 ? STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER : STATUS_SUCCESS;
        CHECK(osvgpu_wddm_present(context, &args) == status);
        CHECK(present_events == old_events + 1 && present_event.status == (ULONG)status &&
              present_rejections == old_rejections);
        CHECK(args.MultipassOffset == pass + 1 && private_data.dma_bytes == 49 * sizeof(ULONG));
        CHECK(args.pDmaBuffer == dma + 49 &&
            args.pPatchLocationListOut == patches + RTL_NUMBER_OF(patches));
        CHECK(dma[11] == 0 && dma[12] == 0x200000 && dma[30] == 0 && dma[31] == 0x100000);
        CHECK(present_event.first == pass && present_event.subrect_count == 2);
        CHECK(present_event.emitted == 1 &&
              !memcmp(&present_event.first_emitted_rect, &regions[pass], sizeof(RECT)));
        CHECK(!memcmp(&present_event.src_rect, &args.SrcRect, sizeof(RECT)) &&
              !memcmp(&present_event.dst_rect, &args.DstRect, sizeof(RECT)));
        replay_present_copy(dma, source_pixels, destination_pixels);
    }
    osvgpu_wddm_control_etw_logging(FALSE, 0, 0);
    puts("Present ETW: both continuation passes produced no rejection companions");
    /* Destination-indexed oracle, independent of DMA decoding and DDI rect arithmetic. */
    for (ULONG y = 0; y < 9; ++y)
        for (ULONG x = 0; x < 64; ++x) {
            ULONG expected = 0x12340000u + y * 64 + x;
            if (x >= 10 && x < 13 && y >= 5 && y < 7)
                expected = 0xff010000u + (y - 1) * 32 + (x - 6);
            if (x == 22 && y == 8)
                expected = 0xff010000u + 7 * 32 + 16;
            if (destination_pixels[y * 64 + x] != expected)
                printf("pixel (%lu,%lu): %08lx expected %08lx\n", x, y, destination_pixels[y * 64 + x], expected);
            CHECK(destination_pixels[y * 64 + x] == expected);
        }

    /* Rectangles of different sizes are stretched: the launch's steps and
     * source start (DMA words 41..48), for a dirty part. A stretch the encoder
     * does not take is refused as before. */
    {
        const RECT source_rect = args.SrcRect, destination_rect = args.DstRect;
        const struct {
            RECT from, to, part;
            ULONG du, du_whole, x0, x0_whole, y0, y0_whole;
        } stretches[] = {
            /* 10x4 shown 20x8. */
            {{2, 3, 12, 7}, {2, 0, 22, 8}, {5, 1, 9, 3},
             0x80000000u, 0, 0xc0000000u, 3, 0xc0000000u, 3},
            /* 16x8 shown 8x4. */
            {{0, 0, 16, 8}, {8, 4, 16, 8}, {9, 5, 11, 7},
             0, 2, 0, 3, 0, 3},
        };
        for (ULONG i = 0; i < RTL_NUMBER_OF(stretches); ++i) {
            args.SrcRect = stretches[i].from;
            args.DstRect = stretches[i].to;
            regions[0] = stretches[i].part;
            args.SubRectCnt = 1;
            args.MultipassOffset = 0;
            args.pDmaBuffer = dma;
            args.pPatchLocationListOut = patches;
            CHECK(osvgpu_wddm_present(context, &args) == STATUS_SUCCESS);
            CHECK(args.pDmaBuffer == dma + 49 && private_data.dma_bytes == 49 * sizeof(ULONG));
            CHECK(dma[37] == (ULONG)regions[0].left && dma[38] == (ULONG)regions[0].top &&
                  dma[39] == (ULONG)(regions[0].right - regions[0].left) &&
                  dma[40] == (ULONG)(regions[0].bottom - regions[0].top));
            CHECK(dma[41] == stretches[i].du && dma[42] == stretches[i].du_whole &&
                  dma[43] == stretches[i].du && dma[44] == stretches[i].du_whole);
            CHECK(dma[45] == stretches[i].x0 && dma[46] == stretches[i].x0_whole &&
                  dma[47] == stretches[i].y0 && dma[48] == stretches[i].y0_whole);
            CHECK(dma[11] == 0 && dma[12] == 0x200000 && dma[30] == 0 && dma[31] == 0x100000);
        }
        /* Seventeen columns into one shrinks past the limit. */
        args.SrcRect = (RECT){0, 0, 17, 2};
        args.DstRect = (RECT){0, 0, 1, 2};
        regions[0] = args.DstRect;
        args.MultipassOffset = 0;
        args.pDmaBuffer = dma;
        args.pPatchLocationListOut = patches;
        CHECK(osvgpu_wddm_present(context, &args) == STATUS_NOT_SUPPORTED);
        CHECK(!args.MultipassOffset && args.pDmaBuffer == dma &&
              args.pPatchLocationListOut == patches);
        args.SrcRect = source_rect;
        args.DstRect = destination_rect;
        puts("Present stretch: enlarged and reduced parts program their steps; 17x refused");
    }

    args.SubRectCnt = 1;
    args.MultipassOffset = 0;
    args.pDmaBuffer = dma;
    args.pPatchLocationListOut = patches;
    regions[0] = (RECT){22, 8, 24, 9};
    CHECK(osvgpu_wddm_present(context, &args) == STATUS_INVALID_PARAMETER);
    regions[0] = (RECT){7, 4, 8, 5};
    CHECK(osvgpu_wddm_present(context, &args) == STATUS_INVALID_PARAMETER);
    CHECK(!args.MultipassOffset && args.pDmaBuffer == dma && args.pPatchLocationListOut == patches);
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = NULL;
    args.Flags = (DXGK_PRESENTFLAGS){.ColorFill = 1};
    args.Color = 0xff4080bfu;
    args.SubRectCnt = 0;
    args.DmaSize = 31 * sizeof(ULONG) - 1;
    args.PatchLocationListOutSize = 1;
    CHECK(osvgpu_wddm_present(context, &args) == STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    CHECK(!args.MultipassOffset && args.pDmaBuffer == dma && args.pPatchLocationListOut == patches);
    args.DmaSize = 31 * sizeof(ULONG);
    dma[31] = 0xdeadbeef;
    CHECK(osvgpu_wddm_present(context, &args) == STATUS_SUCCESS);
    CHECK(args.MultipassOffset == 1 && private_data.dma_bytes == 31 * sizeof(ULONG));
    CHECK(args.pDmaBuffer == dma + 31 && args.pPatchLocationListOut == patches + 1);
    CHECK(patches[0].AllocationIndex == DXGK_PRESENT_DESTINATION_INDEX);
    CHECK(dma[22] == args.Color && dma[31] == 0xdeadbeef);
    puts("KMD color-fill Present: short DMA rejected, exact DMA accepted");

    printf("KMD partial Present: two offset rectangles, edge pixel, multipass, padding and bounds passed\n");
}

static void check_flip_present(osvgpu_wddm_context *context)
{
    PDXGKDDI_PRESENT present_cb = osvgpu_wddm_present;
    osvgpu_wddm_adapter *adapter = context->device->adapter;
    const DXGKCB_LOG_ETW_EVENT saved_sink = adapter->dxgk.DxgkCbLogEtwEvent;
    /* Unreadable but nonnull operands. The rejected branches must never
     * inspect their contents or write a DMA cursor. */
    DXGKARG_PRESENT args = {
        .pDmaBuffer = (PVOID)(ULONG_PTR)1, .DmaSize = sizeof(ULONG),
        .pDmaBufferPrivateData = (PVOID)(ULONG_PTR)1,
        .DmaBufferPrivateDataSize = sizeof(private_data),
        .pAllocationList = (PVOID)(ULONG_PTR)1,
        .NumSrcAllocations = 1,
    };
    const DXGK_PRESENTFLAGS flags[] = {
        {.Flip = 1}, {.Flip = 1, .FlipWithNoWait = 1},
        {.RedirectedFlip = 1}, {.FlipWithMultiPlaneOverlay = 1},
    };
    const unsigned old_setup = setup_calls, old_events = present_events;
    const unsigned old_routes = route_events, old_rejections = present_rejections;
    unsigned expected_routes = old_routes, expected_events = old_events;
    adapter->dxgk.DxgkCbLogEtwEvent = capture_present_event;
    args.Flags = flags[0];
    CHECK(present_cb(context, &args) == STATUS_NOT_SUPPORTED);
    CHECK(route_events == old_routes && present_events == old_events);

    osvgpu_wddm_control_etw_logging(TRUE, 0, 4);
    CHECK(present_cb(NULL, &args) == STATUS_INVALID_PARAMETER);
    CHECK(present_cb(context, NULL) == STATUS_INVALID_PARAMETER);
    CHECK(route_events == old_routes && present_events == old_events);
    adapter->dxgk.DxgkCbLogEtwEvent = NULL;
    CHECK(present_cb(context, &args) == STATUS_NOT_SUPPORTED);
    CHECK(route_events == old_routes && present_events == old_events);
    adapter->dxgk.DxgkCbLogEtwEvent = capture_present_event;

    for (unsigned i = 0; i < RTL_NUMBER_OF(flags); ++i) {
        args.Flags = flags[i];
        args.pDmaBuffer = (PVOID)(ULONG_PTR)1;
        CHECK(present_cb(context, &args) == STATUS_NOT_SUPPORTED);
        CHECK(route_events == ++expected_routes && present_events == ++expected_events);
        CHECK(route_event.flags == flags[i].Value && !route_event.guard_mask &&
              route_event.path == OSVGPU_ROUTE_FLIP_FLAGS && route_event.status == (ULONG)STATUS_NOT_SUPPORTED);
        CHECK(present_event.sequence == route_event.sequence && present_event.flags == route_event.flags &&
              present_event.status == route_event.status && present_event.begin_qpc >= route_event.begin_qpc &&
              present_event.end_qpc <= route_event.end_qpc &&
              !present_event.src.gpu_va && !present_event.dst.gpu_va);
        CHECK(args.pDmaBuffer == (PVOID)(ULONG_PTR)1 && !args.MultipassOffset);

        args.pDmaBuffer = NULL;
        if (flags[i].Flip) {
            /* MMIO flip: no DMA. Only the named source is validated; a
             * no-op flip names none. Nothing is written. */
            osvgpu_wddm_allocation good = {
                .magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
                .desc.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
                .backing_system_address = &good,
            };
            osvgpu_wddm_allocation bad = good;
            DXGK_ALLOCATIONLIST list[DXGK_PRESENT_SOURCE_INDEX + 1] = {0};
            const NTSTATUS expected_status[] = {
                STATUS_SUCCESS, STATUS_INVALID_HANDLE, STATUS_SUCCESS,
            };
            bad.backing_system_address = NULL;
            args.pAllocationList = list;
            for (unsigned source = 0; source < 3; ++source) {
                list[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation =
                    source == 0 ? &good : source == 1 ? &bad : NULL;
                CHECK(present_cb(context, &args) == expected_status[source]);
                CHECK(route_events == ++expected_routes && present_events == expected_events);
                CHECK(route_event.flags == flags[i].Value &&
                      route_event.guard_mask == OSVGPU_ROUTE_NO_DMA &&
                      route_event.path == OSVGPU_ROUTE_MMIO_FLIP &&
                      route_event.status == (ULONG)expected_status[source]);
                CHECK(present_status_trace == (ULONG)expected_status[source] &&
                      args.pDmaBuffer == NULL && !args.MultipassOffset);
            }
            args.pAllocationList = (PVOID)(ULONG_PTR)1;
            continue;
        }
        CHECK(present_cb(context, &args) == STATUS_INVALID_PARAMETER);
        CHECK(route_events == ++expected_routes && present_events == expected_events);
        CHECK(route_event.flags == flags[i].Value && route_event.guard_mask == OSVGPU_ROUTE_NO_DMA &&
              route_event.path == OSVGPU_ROUTE_ENTRY_GUARD && route_event.status == (ULONG)STATUS_INVALID_PARAMETER);
        CHECK(present_status_trace == (ULONG)STATUS_INVALID_PARAMETER &&
              args.pDmaBuffer == NULL && !args.MultipassOffset);
    }

    args.pAllocationList = NULL;
    args.pDmaBufferPrivateData = NULL;
    args.DmaBufferPrivateDataSize = 0;
    CHECK(present_cb(context, &args) == STATUS_INVALID_PARAMETER);
    CHECK(route_events == ++expected_routes && route_event.guard_mask == 15);
    args.pDmaBuffer = (PVOID)(ULONG_PTR)1;
    CHECK(present_cb(context, &args) == STATUS_INVALID_PARAMETER);
    CHECK(route_events == ++expected_routes && route_event.guard_mask == 14);
    args.Flags = (DXGK_PRESENTFLAGS){.Blt = 1};
    CHECK(present_cb(context, &args) == STATUS_INVALID_PARAMETER);
    CHECK(route_events == expected_routes && present_events == expected_events);
    CHECK(present_rejections == old_rejections && setup_calls == old_setup);
    osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
    adapter->dxgk.DxgkCbLogEtwEvent = saved_sink;
    puts("Present route rejection controls passed");
}

static void check_flip_caps(osvgpu_wddm_adapter *adapter)
{
    PDXGKDDI_QUERYADAPTERINFO query_caps = osvgpu_wddm_query_adapter_info;
    DXGK_DRIVERCAPS caps;
    const ULONG sizes[] = {OSVGPU_DXGK_DRIVERCAPS_WDDM1_2_BYTES, sizeof(caps)};
    DXGKARG_QUERYADAPTERINFO query = {
        .Type = DXGKQAITYPE_DRIVERCAPS, .pOutputData = &caps,
    };
    const DXGK_PRESENTATIONCAPS expected = {
        .AlignmentShift = OSVGPU_TWOD_PITCH_SHIFT, .SupportSoftwareDeviceBitmaps = 1,
    };
    CHECK(sizes[0] <= sizes[1]);
    for (unsigned i = 0; i < RTL_NUMBER_OF(sizes); ++i) {
        RtlFillMemory(&caps, sizeof(caps), 0xa5);
        query.OutputDataSize = sizes[i];
        CHECK(query_caps(adapter, &query) == STATUS_SUCCESS);
        CHECK(caps.WDDMVersion == DXGKDDI_WDDMv2_9);
        const DXGK_FLIPCAPS mmio_flip = {.FlipOnVSyncMmIo = 1};
        CHECK(caps.FlipCaps.Value == mmio_flip.Value && !caps.MaxQueuedFlipOnVSync);
        CHECK(!caps.SupportDirectFlip && !caps.SupportMultiPlaneOverlay && !caps.MaxOverlays);
        CHECK(caps.PresentationCaps.Value == expected.Value);
        CHECK(caps.MemoryManagementCaps.SectionBackedPrimary);
        CHECK(caps.MaxAllocationListSlotId == DXGK_PRESENT_MAX_INDEX);
        /* Only a driver holding a POST framebuffer reports it can hand it back. */
        CHECK(!caps.SupportNonVGA);
        adapter->post.info.Width = 800;
        adapter->post.info.Height = 600;
        adapter->post.info.Pitch = 3200;
        adapter->post.info.ColorFormat = D3DDDIFMT_X8R8G8B8;
        adapter->post.info.PhysicAddress.QuadPart = 0x7b826000;
        CHECK(query_caps(adapter, &query) == STATUS_SUCCESS && caps.SupportNonVGA);
        RtlZeroMemory(&adapter->post.info, sizeof(adapter->post.info));
        CHECK(query_caps(adapter, &query) == STATUS_SUCCESS && !caps.SupportNonVGA);
        for (ULONG offset = sizes[i]; offset < sizeof(caps); ++offset)
            CHECK(((const UCHAR *)&caps)[offset] == 0xa5);
    }
    CHECK(!caps.MiscCaps.SupportContextlessPresent && !caps.MaxOverlayPlanes &&
          !caps.SupportMultiPlaneOverlayImmediateFlip && !caps.MaxQueuedMultiPlaneOverlayFlipVSync &&
          !caps.MaxHwQueuedFlips && !caps.HwQueuedFlipCaps.Value);
    printf("DRIVERCAPS sizes=%lu/%lu FlipCaps=%#x PresentationCaps=%#x DirectFlip=%u MPO=%u slots=%u\n",
        sizes[0], sizes[1], caps.FlipCaps.Value, caps.PresentationCaps.Value,
        caps.SupportDirectFlip, caps.SupportMultiPlaneOverlay, caps.MaxAllocationListSlotId);

    DXGK_WDDMDEVICECAPSIN device_input = {0};
    DXGK_WDDMDEVICECAPS device_caps;
    RtlFillMemory(&device_caps, sizeof(device_caps), 0xa5);
    query = (DXGKARG_QUERYADAPTERINFO){
        .Type = DXGKQAITYPE_WDDMDEVICECAPS, .pInputData = &device_input,
        .InputDataSize = sizeof(device_input), .pOutputData = &device_caps,
        .OutputDataSize = sizeof(device_caps),
    };
    CHECK(query_caps(adapter, &query) == STATUS_SUCCESS);
    const DXGK_WDDMDEVICECAPS expected_device = {.WDDMVersion = DXGKDDI_WDDMv2_9};
    CHECK(!memcmp(&device_caps, &expected_device, sizeof(device_caps)));

    DXGK_DISPLAY_DRIVERCAPS_EXTENSION display;
    RtlFillMemory(&display, sizeof(display), 0xa5);
    query = (DXGKARG_QUERYADAPTERINFO){
        .Type = DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION,
        .pOutputData = &display, .OutputDataSize = sizeof(display),
    };
    CHECK(query_caps(adapter, &query) == STATUS_SUCCESS);
    for (ULONG offset = 0; offset < sizeof(display); ++offset)
        CHECK(((const UCHAR *)&display)[offset] == 0);

    DXGK_QUERYSEGMENTIN4 segment_in = {0};
    DXGK_QUERYSEGMENTOUT4 segment_out = {0};
    DXGK_SEGMENTDESCRIPTOR4 segments[2];
    RtlFillMemory(segments, sizeof(segments), 0xa5);
    query = (DXGKARG_QUERYADAPTERINFO){
        .Type = DXGKQAITYPE_QUERYSEGMENT4, .pInputData = &segment_in,
        .InputDataSize = sizeof(segment_in), .pOutputData = &segment_out,
        .OutputDataSize = sizeof(segment_out),
    };
    CHECK(query_caps(adapter, &query) == STATUS_SUCCESS);
    CHECK(segment_out.NbSegment == RTL_NUMBER_OF(segments));
    CHECK(segment_out.SegmentDescriptorStride == sizeof(segments[0]));
    segment_out.pSegmentDescriptor = (BYTE *)segments;
    CHECK(query_caps(adapter, &query) == STATUS_SUCCESS);
    CHECK(segments[0].Flags.Aperture && !segments[0].Flags.DirectFlip);
    CHECK(!segments[1].Flags.Aperture && !segments[1].Flags.DirectFlip);
    printf("WDDM device=%#x, display extensions zero, Segment4 flags=%#x/%#x\n",
        device_caps.WDDMVersion, segments[0].Flags.Value, segments[1].Flags.Value);

    osvgpu_umd_adapter_info info;
    query = (DXGKARG_QUERYADAPTERINFO){
        .Type = DXGKQAITYPE_UMDRIVERPRIVATE,
        .pOutputData = &info, .OutputDataSize = sizeof(info),
    };
    CHECK(query_caps(adapter, &query) == STATUS_SUCCESS);
    CHECK(info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC &&
          info.version == OSVGPU_UMD_ADAPTER_INFO_VERSION &&
          info.size == sizeof(info) && info.device_id == OSVGPU_PCI_DEVICE_W11_04);
    CHECK(info.features == (OSVGPU_UMD_FEATURE_RG32_FLOAT |
          OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE |
          (OSVGPU_INTERNAL_BC3_SRGB_DRAW ? OSVGPU_UMD_FEATURE_BC3_SRGB_DRAW : 0) |
          (OSVGPU_INTERNAL_FP16_CUBE_STORAGE ? OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE : 0) |
          (OSVGPU_INTERNAL_RG32_ARRAY_STORAGE ? OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE : 0) |
          (OSVGPU_RG32_HORIZONTAL_BLUR_BUILD ? OSVGPU_UMD_FEATURE_RG32_HORIZONTAL_BLUR : 0) |
          (OSVGPU_BC3_SCENE_DRAW_BUILD ? OSVGPU_UMD_FEATURE_BC3_SCENE_DRAW : 0) |
          (OSVGPU_RG32_SCENE_DRAW_BUILD ? OSVGPU_UMD_FEATURE_RG32_SCENE_DRAW : 0) |
          (OSVGPU_RG32_VERTICAL_BLUR_BUILD ? OSVGPU_UMD_FEATURE_RG32_VERTICAL_BLUR : 0) |
          OSVGPU_UMD_FEATURE_COPY_PAGE | OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR |
          OSVGPU_UMD_FEATURE_TILED_ARRAY | OSVGPU_UMD_FEATURE_ARRAY_SAMPLE |
          OSVGPU_UMD_FEATURE_PITCH_2D_ANISO_16 | OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO |
          OSVGPU_UMD_FEATURE_TILED_BC3 | OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE |
          (OSVGPU_BC1_MIP_SAMPLE_BUILD ? OSVGPU_UMD_FEATURE_TILED_BC1_SRGB : 0) |
          (OSVGPU_BC1_PITCH_ANISO_BUILD ? OSVGPU_UMD_FEATURE_BC1_PITCH_ANISO : 0) |
          (OSVGPU_BGRA_SRGB_ARRAY_SAMPLE_BUILD ? OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY_SAMPLE : 0) |
          (OSVGPU_INTERNAL_ALPHA_COVERAGE_1X ? OSVGPU_UMD_FEATURE_ALPHA_COVERAGE_1X : 0) |
          (OSVGPU_INTERNAL_BGRA_SRGB_ARRAY ? OSVGPU_UMD_FEATURE_BGRA_SRGB_ARRAY : 0) |
          (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE ? OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE : 0) |
          ((OSVGPU_INTERNAL_BC1_SRGB_SAMPLE && OSVGPU_INTERNAL_RG32_ARRAY_STORAGE) ?
              OSVGPU_UMD_FEATURE_SCENE_SAMPLER : 0) |
          (OSVGPU_INTERNAL_BC3_MIP_SAMPLE ? OSVGPU_UMD_FEATURE_BC3_MIP_SAMPLE : 0) |
          (OSVGPU_INTERNAL_BC3_SAMPLE ? OSVGPU_UMD_FEATURE_BC3_SAMPLE : 0) |
          (OSVGPU_INTERNAL_VULKAN_BUFFER_COPY ? OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY : 0)));
    printf("UMDRIVERPRIVATE features=%#x\n", info.features);
}

static void check_bc3_srgb_draw_gate(void)
{
    static struct osvgpu_draw_textures textures = {0};
    struct osvgpu_wddm_draw draw = {
        .operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW,
        .instances = 1,
    };
    textures.srv_mask[1][0] = 1;
    textures.sampler_mask[1] = 1;
    textures.allocations[1][0] = 1;
    textures.views[1][0].format = OSVGPU_DXGI_FORMAT_BC3_UNORM_SRGB;
    CHECK(osvgpu_wddm_bc3_srgb_draw_allowed(&draw, &textures, 1, 2, FALSE) ==
          !!OSVGPU_INTERNAL_BC3_SRGB_DRAW);
    CHECK(!osvgpu_wddm_bc3_srgb_draw_allowed(&draw, &textures, 1, 2, TRUE));
    CHECK(!osvgpu_wddm_bc3_srgb_draw_allowed(&draw, &textures, 0, 2, FALSE));
    draw.operation = OSVGPU_WDDM_COMMAND_TEXTURED_DRAW;
    CHECK(!osvgpu_wddm_bc3_srgb_draw_allowed(&draw, &textures, 1, 2, FALSE));
    draw.operation = OSVGPU_WDDM_COMMAND_INDEXED_DRAW;
    draw.flags = OSVGPU_DRAW_BATCHED_BACKING;
    CHECK(!osvgpu_wddm_bc3_srgb_draw_allowed(&draw, &textures, 1, 2, FALSE));
    draw.flags = 0;
    textures.srv_mask[1][0] |= 1u << 5;
    textures.sampler_mask[1] |= 1u << 5;
    CHECK(!osvgpu_wddm_bc3_srgb_draw_allowed(&draw, &textures, 1, 2, FALSE));
    printf("BC3 sRGB indexed material miniport gate=%u; malformed routes rejected\n",
           (unsigned)!!OSVGPU_INTERNAL_BC3_SRGB_DRAW);
}

static void check_bc1_draw_allocation(void)
{
    MDL mdl = {0};
    mdl.ByteCount = 372736;
    osvgpu_wddm_allocation allocation = {
        .backing_mdl = &mdl,
        .desc = {
            .version = OSVGPU_UMD_RESOURCE_VERSION,
            .format = OSVGPU_DXGI_FORMAT_BC1_UNORM_SRGB,
            .flags = OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB |
                (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            .width = 824, .height = 824, .pitch = 1792, .allocation_bytes = 372736,
        },
    };
    CHECK(osvgpu_wddm_bc1_draw_allocation(&allocation) ==
        (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED));
    if (OSVGPU_INTERNAL_BC1_SRGB_SAMPLE) {
        --mdl.ByteCount;
        CHECK(osvgpu_wddm_bc1_draw_allocation(&allocation) == STATUS_INVALID_PARAMETER);
        ++mdl.ByteCount;
        ++allocation.desc.version;
        CHECK(osvgpu_wddm_bc1_draw_allocation(&allocation) == STATUS_INVALID_PARAMETER);
        --allocation.desc.version;
        allocation.desc.shared_format = allocation.desc.format;
        CHECK(osvgpu_wddm_bc1_draw_allocation(&allocation) == STATUS_INVALID_PARAMETER);
        allocation.desc.shared_format = 0;
        struct osvgpu_mip_layout layout;
        CHECK(!osvgpu_bc_layout_make_storage(allocation.desc.format, 824, 824, 2,
            OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB, &layout));
        mdl.ByteCount = allocation.desc.allocation_bytes = osvgpu_bc3_allocation_bytes(&layout);
        allocation.desc.flags += 1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT;
        CHECK(osvgpu_wddm_bc1_draw_allocation(&allocation) == STATUS_INVALID_PARAMETER);
    }
    allocation.desc.flags = OSVGPU_UMD_RESOURCE_TILED_BC1_SRGB |
        (11u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    allocation.desc.width = allocation.desc.height = 1024;
    allocation.desc.pitch = 2048;
    mdl.ByteCount = allocation.desc.allocation_bytes = 704512;
    CHECK(osvgpu_wddm_bc1_draw_allocation(&allocation) ==
        (OSVGPU_BC1_MIP_SAMPLE_BUILD ? STATUS_SUCCESS : STATUS_NOT_SUPPORTED));
    printf("BC1 draw allocation pitch=%u tiled=%u\n",
        OSVGPU_INTERNAL_BC1_SRGB_SAMPLE, OSVGPU_BC1_MIP_SAMPLE_BUILD);
}

static void check_source_address(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *primary, osvgpu_wddm_allocation *other)
{
    const LONGLONG mode_address = 0x1000;
    DXGKARG_SETVIDPNSOURCEADDRESS args = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
        .hAllocation = primary,
        .Flags.ModeChange = 1,
    };
    const DXGK_SETVIDPNSOURCEADDRESS_FLAGS flip_flags[] = {
        {.FlipImmediate = 1},
        {.FlipOnNextVSync = 1},
        {.FlipStereo = 1},
        {.FlipStereoTemporaryMono = 1},
        {.FlipStereoPreferRight = 1},
        {.IndependentFlipExclusive = 1},
        {.MoveFlip = 1},
    };
    PDXGKDDI_SETVIDPNSOURCEADDRESS callback = osvgpu_wddm_set_vidpn_source_address;
    args.PrimaryAddress.QuadPart = mode_address;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);

    args.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID + 1;
    args.PrimaryAddress.QuadPart = 0x3000;
    args.hAllocation = other;
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    args.PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID;

    args.PrimaryAddress.QuadPart = -1;
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    args.PrimaryAddress.QuadPart = OSVGPU_APERTURE_SIZE;
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    args.PrimaryAddress.QuadPart = OSVGPU_APERTURE_SIZE - primary->desc.allocation_bytes + 1;
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    /* DxgKrnl includes the aperture segment base in PrimaryAddress. */
    args.PrimaryAddress.QuadPart = (LONGLONG)(OSVGPU_APERTURE_BASE + OSVGPU_APERTURE_SIZE);
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    args.PrimaryAddress.QuadPart = (LONGLONG)(OSVGPU_APERTURE_BASE +
        OSVGPU_APERTURE_SIZE - primary->desc.allocation_bytes + 1);
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    args.hAllocation = primary;
    args.PrimaryAddress.QuadPart = (LONGLONG)(OSVGPU_APERTURE_BASE + 0x4000);
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == OSVGPU_APERTURE_BASE + 0x4000);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    args.PrimaryAddress.QuadPart = (LONGLONG)mode_address;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);

    args.PrimaryAddress.QuadPart = 0x2000;
    args.hAllocation = other;
    args.Flags.Value = 0;
    /* A flip with the raster clock running waits for its vblank; the
     * mode-set binding is still scanned. A mode set then supersedes it. */
    const LONG saved_enabled = adapter->vsync_enabled;
    const LONG saved_active = adapter->display_mode_active;
    adapter->vsync_enabled = adapter->display_mode_active = 1;
    args.ContextCount = 1;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->flip_latch.armed == 1);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    args.ContextCount = 0;
    args.Flags.FlipOnNextVSync = 1;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->flip_latch.armed == 1);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    /* An invalid flip target changes neither binding. */
    args.PrimaryAddress.QuadPart = -1;
    CHECK(callback(adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->flip_latch.pending) == other &&
          osvgpu_wddm_primary_offset(&adapter->flip_latch.pending) == 0x2000);
    args.PrimaryAddress.QuadPart = 0x2000;
    args.Flags.Value = 0;
    args.Flags.FlipImmediate = 1;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->flip_latch.armed == 0);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == 0x2000);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == other);
    /* With the clock stopped no vblank will come: the flip is immediate. */
    adapter->vsync_enabled = 0;
    args.Flags.Value = 0;
    args.Flags.FlipOnNextVSync = 1;
    args.hAllocation = primary;
    args.PrimaryAddress.QuadPart = mode_address;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->flip_latch.armed == 0);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    adapter->vsync_enabled = 1;
    args.hAllocation = other;
    args.PrimaryAddress.QuadPart = 0x2000;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->flip_latch.armed == 1);
    adapter->vsync_enabled = saved_enabled;
    adapter->display_mode_active = saved_active;

    for (unsigned i = 2; i < RTL_NUMBER_OF(flip_flags); ++i) {
        args.Flags = flip_flags[i];
        CHECK(callback(adapter, &args) == STATUS_NOT_SUPPORTED);
        CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
        CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == primary);
    }

    args.Flags.Value = 0;
    args.hAllocation = NULL;
    args.PrimaryAddress.QuadPart = (LONGLONG)mode_address;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->flip_latch.armed == 0 &&
          osvgpu_wddm_primary_allocation(&adapter->flip_latch.pending) == NULL);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == mode_address);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == NULL);
    args.PrimaryAddress.QuadPart = 0;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_primary_offset(&adapter->primary_binding) == 0);
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == NULL);
    printf("source address: mode set and clear pass, flips latch, unsupported flips preserve state\n");
}

static osvgpu_wddm_source_address_event address_event;
static unsigned address_events;

static VOID APIENTRY capture_source_address(const GUID *guid, UCHAR type,
    USHORT bytes, PVOID data)
{
    CHECK(!memcmp(guid, &osvgpu_wddm_source_address_event_guid, sizeof(*guid)));
    CHECK(type == 1 && bytes == sizeof(address_event) && !vsync_lock_depth);
    CHECK(test_irql == PASSIVE_LEVEL);
    memcpy(&address_event, data, bytes);
    CHECK(address_event.version == 1 && address_event.bytes == bytes &&
          address_event.sequence == (ULONG)osvgpu_wddm_source_address_count &&
          address_event.adapter_id == 42 && address_event.pid == 17 &&
          address_event.tid == 23 && address_event.begin_qpc < address_event.end_qpc);
    ++address_events;
    printf("SOURCE-ADDRESS-V1 %lld ", address_event.end_qpc);
    for (USHORT i = 0; i < bytes; ++i)
        printf("%02x", ((const UCHAR *)data)[i]);
    puts("");
}

static void check_source_address_trace(osvgpu_wddm_allocation *primary)
{
    osvgpu_wddm_adapter adapter = {.source_address_trace_id = 42};
    DXGKARG_SETVIDPNSOURCEADDRESS args = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
        .PrimaryAddress.QuadPart = 0x1000LL,
        .hAllocation = primary,
        .Flags.ModeChange = 1,
    };
    PDXGKDDI_SETVIDPNSOURCEADDRESS call = osvgpu_wddm_set_vidpn_source_address;
    adapter.dxgk.DxgkCbLogEtwEvent = capture_source_address;
    osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
    CHECK(call(&adapter, &args) == STATUS_SUCCESS && !address_events);
    osvgpu_wddm_control_etw_logging(TRUE, 0, 4);
    CHECK(call(&adapter, &args) == STATUS_SUCCESS && address_events == 1);
    CHECK(address_event.status == STATUS_SUCCESS && address_event.presence == 3 &&
          !address_event.source_id && !address_event.context_count &&
          address_event.segment == args.PrimarySegment &&
          address_event.requested_address == (ULONGLONG)args.PrimaryAddress.QuadPart &&
          address_event.flags == args.Flags.Value &&
          osvgpu_wddm_primary_offset(&adapter.primary_binding) == address_event.requested_address);

    args.Flags.Value = 0;
    args.Flags.FlipOnNextVSync = 1;
    args.Flags.FlipStereo = 1; /* not advertised */
    args.PrimarySegment = 77;
    args.PrimaryAddress.QuadPart = 0x9876543210LL;
    /* This rejected request must never dereference the allocation. */
    args.hAllocation = (HANDLE)(ULONG_PTR)1;
    args.ContextCount = 1;
    CHECK(call(&adapter, &args) == STATUS_NOT_SUPPORTED && address_events == 2);
    CHECK(address_event.status == (ULONG)STATUS_NOT_SUPPORTED &&
          address_event.requested_address == (ULONGLONG)args.PrimaryAddress.QuadPart &&
          address_event.segment == 77 && address_event.flags == args.Flags.Value &&
          address_event.presence == 3 && address_event.context_count == 1);
    CHECK(osvgpu_wddm_primary_offset(&adapter.primary_binding) == 0x1000ULL &&
          osvgpu_wddm_primary_allocation(&adapter.primary_binding) == primary);

    args.VidPnSourceId = 9;
    CHECK(call(&adapter, &args) == STATUS_INVALID_PARAMETER && address_events == 3);
    CHECK(address_event.status == (ULONG)STATUS_INVALID_PARAMETER && address_event.source_id == 9);
    CHECK(call(&adapter, NULL) == STATUS_INVALID_PARAMETER && address_events == 4);
    CHECK(address_event.status == (ULONG)STATUS_INVALID_PARAMETER &&
          !address_event.presence && !address_event.requested_address &&
          !address_event.segment && !address_event.flags);
    CHECK(call(NULL, &args) == STATUS_INVALID_PARAMETER && address_events == 4);

    test_irql = HIGH_LEVEL;
    args.VidPnSourceId = 0;
    CHECK(call(&adapter, &args) == STATUS_NOT_SUPPORTED && address_events == 4);
    test_irql = PASSIVE_LEVEL;
    args.hAllocation = NULL;
    args.ContextCount = 0;
    args.Flags.Value = 0;
    args.PrimaryAddress.QuadPart = 0;
    CHECK(call(&adapter, &args) == STATUS_SUCCESS && address_events == 5);
    CHECK(address_event.presence == 1 && !address_event.requested_address &&
          !osvgpu_wddm_primary_allocation(&adapter.primary_binding));
    adapter.dxgk.DxgkCbLogEtwEvent = NULL;
    CHECK(call(&adapter, &args) == STATUS_SUCCESS && address_events == 5);
    osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
}

static unsigned identity_records;
static BOOLEAN interrupt_identity;
static osvgpu_wddm_adapter *identity_adapter;
static osvgpu_wddm_source_identity_event identity_record;

static VOID APIENTRY capture_source_identity(const GUID *guid, UCHAR type,
    USHORT bytes, PVOID data)
{
    if (!memcmp(guid, &osvgpu_wddm_source_address_event_guid, sizeof(*guid))) {
        capture_source_address(guid, type, bytes, data);
        if (interrupt_identity)
            InterlockedExchange64(&identity_adapter->source_identity_start, 0);
        return;
    }
    CHECK(!memcmp(guid, &osvgpu_wddm_source_identity_event_guid, sizeof(*guid)));
    CHECK(type == 1 && bytes == sizeof(identity_record) && !vsync_lock_depth);
    RtlCopyMemory(&identity_record, data, bytes);
    CHECK(identity_record.begin_qpc == address_event.begin_qpc &&
          identity_record.sequence == address_event.sequence &&
          identity_record.source_id == address_event.source_id);
    CHECK(identity_record.adapter_id == 42 && identity_record.instance_chars > 4 &&
          !identity_record.instance[identity_record.instance_chars]);
    ++identity_records;
    printf("SOURCE-IDENTITY-V1 %lld ", address_event.end_qpc);
    for (USHORT i = 0; i < bytes; ++i)
        printf("%02x", ((const UCHAR *)data)[i]);
    puts("");
}

static void check_source_identity(void)
{
    osvgpu_wddm_adapter target = {.source_address_trace_id = 42};
    target.physical_device = (PDEVICE_OBJECT)&target;
    identity_adapter = &target;
    DXGKARG_SETVIDPNSOURCEADDRESS args = {0};
    target.dxgk.DxgkCbLogEtwEvent = capture_source_identity;
    osvgpu_wddm_cache_source_identity(&target);
    CHECK(!target.source_identity_chars && !identity_queries);
    identity_system_thread = TRUE;
    identity_property_bytes = sizeof(identity_fixture_pnp) - sizeof(WCHAR);
    osvgpu_wddm_cache_source_identity(&target);
    CHECK(!target.source_identity_chars && identity_queries == 1);
    identity_property_bytes = sizeof(identity_fixture_pnp);
    osvgpu_wddm_cache_source_identity(&target);
    CHECK(target.source_identity_chars == RTL_NUMBER_OF(identity_fixture_pnp) - 1 &&
          identity_queries == 2);
    osvgpu_wddm_control_etw_logging(TRUE, 0, 4);

    osvgpu_wddm_open_source_identity(&target, (PDEVICE_OBJECT)&args);
    CHECK(osvgpu_wddm_set_vidpn_source_address(&target, &args) == STATUS_SUCCESS && !identity_records);
    osvgpu_wddm_open_source_identity(&target, target.physical_device);
    CHECK(osvgpu_wddm_set_vidpn_source_address(&target, &args) == STATUS_SUCCESS && identity_records == 1);
    const ULONGLONG first = identity_record.start_id;
    CHECK(first && !wcscmp(identity_record.instance, identity_fixture_pnp));

    interrupt_identity = TRUE;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&target, &args) == STATUS_SUCCESS && identity_records == 1);
    interrupt_identity = FALSE;
    CHECK(osvgpu_wddm_set_vidpn_source_address(&target, &args) == STATUS_SUCCESS && identity_records == 1);
    osvgpu_wddm_open_source_identity(&target, target.physical_device);
    CHECK(osvgpu_wddm_set_vidpn_source_address(&target, &args) == STATUS_SUCCESS && identity_records == 2);
    CHECK(first != identity_record.start_id && !wcscmp(identity_record.instance, identity_fixture_pnp));
    osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
}

static void check_system_display_offset(void)
{
    static ULONG backing[192][192];
    static ULONG expected[192][192];
    const ULONG pixels[3][4] = {{1, 2, 3, 99}, {4, 5, 6, 99}, {7, 8, 9, 99}};
    osvgpu_wddm_allocation target = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .backing_system_address = backing,
        .desc = {
            .width = 184, .height = 192, .pitch = sizeof(backing[0]),
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
            .allocation_bytes = sizeof(backing),
        },
    };
    osvgpu_wddm_adapter adapter = {0};
    osvgpu_wddm_primary_publish(&adapter.primary_binding, &target, 0);

    RtlFillMemory(backing, sizeof(backing), 0xa5);
    RtlFillMemory(expected, sizeof(expected), 0xa5);
    expected[190][182] = 1;
    expected[190][183] = 2;
    expected[191][182] = 4;
    expected[191][183] = 5;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 182, 190);
    CHECK(!memcmp(backing, expected, sizeof(backing)));

    /* Clip a small source on both edges and retain the destination padding. */
    expected[191][183] = 1;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 3, 3,
        sizeof(pixels[0]), 183, 191);
    CHECK(!memcmp(backing, expected, sizeof(backing)));

    static const UINT rejected[][5] = {
        /* Width, height, stride, destination X and Y. */
        {2, 2, 16, 184, 190},
        {2, 2, 16, 182, 192},
        {2, 2, 16, MAXULONG, 190},
        {2, 2, 16, 182, MAXULONG},
        {0, 2, 16, 0, 0},
        {2, 0, 16, 0, 0},
        {3, 2, 8, 182, 190},
        {MAXULONG / 4u + 1u, 2, MAXULONG, 0, 0},
    };
    for (UINT i = 0; i < RTL_NUMBER_OF(rejected); ++i) {
        osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, rejected[i][0],
            rejected[i][1], rejected[i][2], rejected[i][3], rejected[i][4]);
        CHECK(!memcmp(backing, expected, sizeof(backing)));
    }
    target.desc.allocation_bytes -= 4;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 182, 190);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    target.desc.allocation_bytes = sizeof(backing);
    target.desc.width = MAXULONG / 4u + 1u;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 0, 0);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    target.desc.width = 184;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)(MAXULONG_PTR - 7u), 2, 2,
        sizeof(pixels[0]), 0, 0);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    target.backing_system_address = (PVOID)(MAXULONG_PTR - 7u);
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 182, 190);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    printf("System-display destination offsets, clipping, padding and invalid bounds pass\n");
}

static void check_shared_primary(osvgpu_wddm_context *context,
    osvgpu_wddm_allocation *ordinary)
{
    const ULONG width = ordinary->desc.width;
    osvgpu_wddm_device *device = context->device;
    osvgpu_wddm_adapter *adapter = device->adapter;
    D3DKMDT_SHAREDPRIMARYSURFACEDATA primary = {width, 192, D3DDDIFMT_A8R8G8B8};
    osvgpu_wddm_primary_desc desc = {0};
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args = {
        .StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE,
        .pCreateSharedPrimarySurfaceData = &primary,
    };
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &args) == STATUS_SUCCESS);
    CHECK(args.AllocationPrivateDriverDataSize == sizeof(desc));
    CHECK(args.ResourcePrivateDriverDataSize == 0);
    args.pAllocationPrivateDriverData = &desc;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &args) == STATUS_SUCCESS);
    CHECK(desc.magic == OSVGPU_WDDM_PRIMARY_MAGIC);
    CHECK(desc.width == width && desc.height == 192);
    CHECK(desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
    CHECK(desc.pitch == width * 4u && desc.allocation_bytes == (width == 184 ? 143360 : 147456));
    osvgpu_wddm_allocation *target = create_and_open(device, &desc, sizeof(desc), width * 4u, TRUE);
    CHECK(target->is_primary);
    CHECK(target->desc.allocation_bytes == desc.allocation_bytes);

    D3DKMDT_SHADOWSURFACEDATA shadow = {width, 192, D3DDDIFMT_A8R8G8B8};
    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE;
    args.pCreateShadowSurfaceData = &shadow;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &args) == STATUS_SUCCESS);
    CHECK(shadow.Pitch == 768 && desc.pitch == 768);
    osvgpu_wddm_allocation *source = create_and_open(device, &desc, sizeof(desc), 768, TRUE);
    const NTSTATUS expected = width == 184 ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
    const unsigned old_events = present_events;
    const unsigned old_rejections = present_rejections;
    adapter->dxgk.DxgkCbLogEtwEvent = capture_present_event;
    CHECK(!osvgpu_wddm_informational_etw_enabled);
    present(context, source, target, expected);
    CHECK(present_events == old_events && present_rejections == old_rejections);
    osvgpu_wddm_control_etw_logging(TRUE, 0, 3);
    present(context, source, target, expected);
    CHECK(present_events == old_events && present_rejections == old_rejections);
    osvgpu_wddm_control_etw_logging(TRUE, 0, 4);
    present(context, source, target, expected);
    /* The helper repeats rejections with zero DMA space to check precedence. */
    const unsigned expected_events = old_events + (expected == STATUS_SUCCESS ? 1 : 2);
    CHECK(present_events == expected_events && present_event.status == (ULONG)expected);
    const unsigned expected_rejections = old_rejections + (expected == STATUS_SUCCESS ? 0 : 2);
    CHECK(present_rejections == expected_rejections);
    CHECK(present_event.src.gpu_va == source->gpu_virtual_address &&
          present_event.dst.gpu_va == target->gpu_virtual_address);
    CHECK(present_event.src.width == width && present_event.dst.width == width &&
          present_event.src.pitch == 768 && present_event.dst.pitch == width * 4 &&
          present_event.dst.bytes == target->desc.allocation_bytes);
    CHECK(present_event.emitted == (expected == STATUS_SUCCESS));
    present(context, source, NULL, STATUS_INVALID_HANDLE);
    CHECK(present_events == expected_events + 2 && present_event.dst_count == 0 &&
          present_event.src.gpu_va == source->gpu_virtual_address &&
          !present_event.dst.gpu_va && !present_event.dst.pitch && !present_event.emitted);
    present(context, ordinary, source, STATUS_SUCCESS);
    CHECK(present_events == expected_events + 3 && present_event.emitted == 1 &&
          present_event.src.gpu_va == ordinary->gpu_virtual_address &&
          present_event.dst.gpu_va == source->gpu_virtual_address &&
          present_event.src.width == width && present_event.dst.width == width &&
          present_event.src.pitch == 768 && present_event.dst.pitch == 768);
    osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
    present(context, source, target, expected);
    CHECK(present_events == expected_events + 3 && present_rejections == expected_rejections);

    /* The system-display callback uses independent row strides. Test clipped
     * right and bottom edges and verify the following backing byte is untouched. */
    DXGKARG_SETVIDPNSOURCEADDRESS address = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
        .hAllocation = target,
        .PrimaryAddress.QuadPart = 0x1000,
        .Flags.ModeChange = 1,
    };
    CHECK(osvgpu_wddm_set_vidpn_source_address(adapter, &address) == STATUS_SUCCESS);
    static ULONG pixels[192][196] = {{1, 2, 3}, {4, 5, 6}};
    ULONG *backing = target->backing_system_address;
    const ULONG end = width * 192;
    backing[end - width - 3] = backing[end - 3] = backing[end] = 0;
    osvgpu_wddm_system_display_write(adapter, pixels, width, 192, sizeof(pixels[0]),
        width - 2, 190);
    CHECK(backing[end - width - 3] == 0 && backing[end - width - 2] == 1);
    CHECK(backing[end - width - 1] == 2 && backing[end - 3] == 0);
    CHECK(backing[end - 2] == 4 && backing[end - 1] == 5 && backing[end] == 0);
    printf("Shared primary width=%lu: producer, open, Present and system-display bounds pass\n", width);
}

static osvgpu_wddm_allocation_event allocation_events[32];
static unsigned allocation_event_count;

static VOID APIENTRY capture_allocation_event(const GUID *guid, UCHAR type,
    USHORT bytes, PVOID data)
{
    CHECK(!memcmp(guid, &osvgpu_wddm_allocation_event_guid, sizeof(*guid)));
    CHECK(type == 1 && bytes == sizeof(allocation_events[0]));
    CHECK(allocation_event_count < RTL_NUMBER_OF(allocation_events));
    osvgpu_wddm_allocation_event event = *(const osvgpu_wddm_allocation_event *)data;
    CHECK(event.version == 2 && event.call_id && event.pid == 17 &&
        event.tid == 23 && event.adapter_id == 77);
    allocation_events[allocation_event_count++] = event;
}

static void check_shared_lifetime(int producer_first, ULONG shared_format)
{
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    InitializeListHead(&adapter.allocations);
    adapter.source_address_trace_id = 77;
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    InitializeListHead(&adapter.clear_reference_allocations);
#endif
    adapter.dxgk.DxgkCbAcquireHandleData = acquire_data;
    adapter.dxgk.DxgkCbReleaseHandleData = release_data;
    osvgpu_wddm_device devices[2] = {
        {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter},
        {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter},
    };
    /* Two views of one section stand in for the producer VA and MDL system
     * mapping. Wine keeps the section alive through the second view. */
    HANDLE section = CreateFileMappingW((HANDLE)(LONG_PTR)-1, NULL,
        PAGE_READWRITE, 0, PAGE_SIZE, NULL);
    CHECK(section != NULL);
    producer_view = MapViewOfFile(section, TEST_FILE_MAP_WRITE, 0, 0, PAGE_SIZE);
    pinned_view = MapViewOfFile(section, TEST_FILE_MAP_WRITE, 0, 0, PAGE_SIZE);
    CHECK(producer_view && pinned_view && producer_view != pinned_view);
    CHECK(CloseHandle(section));
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = shared_format ?
            OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION : OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = 32, .height = 16, .pitch = 128,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = PAGE_SIZE,
        .user_address = (ULONG_PTR)producer_view, .shared_format = shared_format,
    };
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    create.Flags.Resource = 1;
    const BOOLEAN trace = producer_first && !shared_format;
    allocation_event_count = 0;
    adapter.dxgk.DxgkCbLogEtwEvent = capture_allocation_event;
    devices[0].trace_id = 101;
    devices[1].trace_id = 102;
    osvgpu_wddm_control_etw_logging(TRUE, 0, trace ? 4 : 3);
    if (trace) {
        desc.magic = 0;
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
        desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    }
    const unsigned old_mdls = external_calls, old_probes = probe_calls;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS);
    osvgpu_wddm_allocation *shared = info.hAllocation;
    CHECK(shared->resource == create.hResource && shared->backing_mdl);
    CHECK(!shared->owns_backing_pages && shared->backing_system_address == pinned_view);
    CHECK(external_calls == old_mdls + 1 && probe_calls == old_probes + 1);
    const unsigned start_acquired = acquired, start_released = released;
    const unsigned start_unlocked = unlocked, start_mdl_frees = mdl_frees;
    const unsigned start_allocation_frees = allocation_frees, start_resource_frees = resource_frees;
    opening = shared;
    DXGK_OPENALLOCATIONINFO aliases[2] = {
        {.hAllocation = published, .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)},
        {.hAllocation = published},
    };
    DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &aliases[0]};
    open.Flags.Create = 1;
    CHECK(osvgpu_wddm_open_allocation(&devices[0], &open) == STATUS_SUCCESS);
    CHECK(desc.gpu_virtual_address == shared->gpu_virtual_address);
    CHECK(shared->desc.version == desc.version && shared->desc.shared_format == shared_format);
    CHECK(desc.shared_format == shared_format);
    open.pOpenAllocation = &aliases[1];
    CHECK(osvgpu_wddm_open_allocation(&devices[1], &open) == STATUS_INVALID_PARAMETER);
    CHECK(!aliases[1].hDeviceSpecificAllocation);
    open.Flags.Create = 0;
    aliases[1].hAllocation = 0;
    CHECK(osvgpu_wddm_open_allocation(&devices[1], &open) == STATUS_INVALID_HANDLE);
    CHECK(!aliases[1].hDeviceSpecificAllocation);
    aliases[1].hAllocation = published;
    CHECK(osvgpu_wddm_open_allocation(&devices[1], &open) == STATUS_SUCCESS);
    CHECK(acquired == start_acquired + 3 && released == start_released + 3);
    CHECK(aliases[0].hDeviceSpecificAllocation == shared && aliases[1].hDeviceSpecificAllocation == shared);
    const unsigned first = producer_first ? 0 : 1, survivor = 1 - first;
    DXGKARG_CLOSEALLOCATION close = {.NumAllocations = 1,
        .pOpenHandleList = &aliases[first].hDeviceSpecificAllocation};
    const ULONGLONG address = shared->gpu_virtual_address;
    *(UCHAR *)producer_view = 0x51;
    CHECK(*(UCHAR *)pinned_view == 0x51);
    CHECK(osvgpu_wddm_close_allocation(&devices[first], &close) == STATUS_SUCCESS);
    if (producer_first) {
        CHECK(UnmapViewOfFile(producer_view));
        producer_view = NULL;
    }
    close.pOpenHandleList = &aliases[survivor].hDeviceSpecificAllocation;
    osvgpu_wddm_allocation *remaining = aliases[survivor].hDeviceSpecificAllocation;
    CHECK(remaining->backing_mdl && remaining->gpu_virtual_address == address);
    CHECK(remaining->resource->magic == OSVGPU_WDDM_RESOURCE_MAGIC);
    CHECK(*(UCHAR *)remaining->backing_system_address == 0x51);
    *(UCHAR *)remaining->backing_system_address = 0x75;
    CHECK(*(UCHAR *)pinned_view == 0x75);
    if (!producer_first)
        CHECK(*(UCHAR *)producer_view == 0x75);
    CHECK(osvgpu_wddm_close_allocation(&devices[survivor], &close) == STATUS_SUCCESS);
    if (!producer_first) {
        CHECK(UnmapViewOfFile(producer_view));
        producer_view = NULL;
    }
    if (trace) {
        const osvgpu_wddm_allocation_event *e = allocation_events;
        CHECK(allocation_event_count == 14);
        CHECK(e[0].operation == OSVGPU_ALLOCATION_CREATE &&
              e[0].status == (ULONG)STATUS_INVALID_PARAMETER && !e[0].allocation_id);
        CHECK(e[1].operation == OSVGPU_ALLOCATION_CREATE && e[1].status == STATUS_SUCCESS);
        const ULONGLONG id = e[1].allocation_id;
        DXGK_ALLOCATIONINFO expected = {0};
        expected.FlagsWddm2.Value = 0x15;
        expected.FlagsWddm2.AccessedPhysically = OSVGPU_INTERNAL_GPUMMU;
        CHECK(id == shared->trace_id && id != 0 &&
              e[1].allocation_flags == expected.FlagsWddm2.Value &&
              e[1].input_flags == 1 && e[1].backing_class == 1 && e[1].private_bytes == sizeof(desc));
        for (unsigned i = 2; i < allocation_event_count; i += 2) {
            CHECK(e[i].call_id == e[i+1].call_id && e[i].call_id > e[i-1].call_id);
            CHECK(e[i].device_id == e[i+1].device_id && e[i].count == 1 &&
                  e[i].index == 0 && !e[i+1].allocation_id);
            CHECK(e[i].allocation_id == (i == 6 ? 0 : id));
            CHECK(e[i].status == e[i+1].status);
        }
        CHECK(e[2].operation == OSVGPU_ALLOCATION_OPEN_ENTRY && e[2].input_flags == 1);
        CHECK(e[3].operation == OSVGPU_ALLOCATION_OPEN_RESULT && e[3].status == STATUS_SUCCESS);
        CHECK(e[5].status == (ULONG)STATUS_INVALID_PARAMETER && e[5].index == 0);
        CHECK(e[7].status == (ULONG)STATUS_INVALID_HANDLE && e[7].index == 0);
        CHECK(e[9].status == STATUS_SUCCESS && !e[8].input_flags && e[8].device_id == 102);
        CHECK(e[10].operation == OSVGPU_ALLOCATION_CLOSE_ENTRY && e[10].device_id == 101);
        CHECK(e[11].operation == OSVGPU_ALLOCATION_CLOSE_RESULT);
        CHECK(e[12].operation == OSVGPU_ALLOCATION_CLOSE_ENTRY && e[12].device_id == 102);
        CHECK(e[13].operation == OSVGPU_ALLOCATION_CLOSE_RESULT);
        /* Distinct runtime inputs can yield the same device-specific output
         * on the same device. Keep both opens live during a partial open. */
        duplicate_open_handle = published + 1;
        DXGK_OPENALLOCATIONINFO duplicate[2] = {
            {.hAllocation = published}, {.hAllocation = duplicate_open_handle},
        };
        open.NumAllocations = 1;
        for (unsigned j = 0; j < RTL_NUMBER_OF(duplicate); ++j) {
            open.pOpenAllocation = &duplicate[j];
            CHECK(osvgpu_wddm_open_allocation(&devices[1], &open) == STATUS_SUCCESS);
            CHECK(duplicate[j].hDeviceSpecificAllocation == shared);
        }
        CHECK(e[14].call_id != e[16].call_id && e[14].device_id == e[16].device_id &&
              e[14].allocation_id == id && e[16].allocation_id == id &&
              e[15].status == STATUS_SUCCESS && e[17].status == STATUS_SUCCESS);
        duplicate_open_handle = 0;

        DXGK_OPENALLOCATIONINFO partial[2] = {{.hAllocation = published}, {0}};
        open.NumAllocations = 2;
        open.pOpenAllocation = partial;
        CHECK(osvgpu_wddm_open_allocation(&devices[1], &open) == STATUS_INVALID_HANDLE);
        CHECK(acquired == start_acquired + 6 && released == start_released + 6);
        CHECK(e[18].call_id == e[19].call_id && e[19].call_id == e[20].call_id);
        CHECK(e[18].status == STATUS_SUCCESS && e[18].allocation_id == id);
        CHECK(e[19].index == 1 && !e[19].allocation_id);
        CHECK(e[20].operation == OSVGPU_ALLOCATION_OPEN_RESULT &&
              e[20].status == (ULONG)STATUS_INVALID_HANDLE && e[20].index == 1 && e[20].count == 2);
        HANDLE cleanup[] = {partial[0].hDeviceSpecificAllocation, NULL};
        close.NumAllocations = 2;
        close.pOpenHandleList = cleanup;
        CHECK(osvgpu_wddm_close_allocation(&devices[1], &close) == STATUS_INVALID_PARAMETER);
        CHECK(e[21].operation == OSVGPU_ALLOCATION_CLOSE_RESULT &&
              e[21].status == (ULONG)STATUS_INVALID_PARAMETER && e[21].index == 1);
        close.NumAllocations = 1;
        const HANDLE *close_inputs[] = {cleanup, &duplicate[1].hDeviceSpecificAllocation,
                                       &duplicate[0].hDeviceSpecificAllocation};
        for (unsigned j = 0; j < RTL_NUMBER_OF(close_inputs); ++j) {
            close.pOpenHandleList = close_inputs[j];
            CHECK(close.pOpenHandleList[0] == shared);
            CHECK(osvgpu_wddm_close_allocation(&devices[1], &close) == STATUS_SUCCESS);
            const unsigned k = 22 + 2 * j;
            CHECK(e[k].operation == OSVGPU_ALLOCATION_CLOSE_ENTRY &&
                  e[k].allocation_id == id && e[k].device_id == 102 &&
                  e[k].call_id == e[k+1].call_id && e[k+1].status == STATUS_SUCCESS);
            if (j)
                CHECK(e[k].call_id > e[k-2].call_id && e[k].index == e[k-2].index &&
                      e[k].input_flags == e[k-2].input_flags);
        }
        CHECK(allocation_event_count == 28);
        puts("Allocation ETW: exact create/open/close results, overlapping duplicate opens and partial cleanup pass");
    } else {
        CHECK(allocation_event_count == 0);
    }
    osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
    CHECK(external_calls == old_mdls + 1 && probe_calls == old_probes + 1);
    CHECK(unlocked == start_unlocked && mdl_frees == start_mdl_frees);
    CHECK(allocation_frees == start_allocation_frees && resource_frees == start_resource_frees);
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation,
        .hResource = create.hResource};
    destroy.Flags.DestroyResource = 1;
    retiring = shared;
    CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
    CHECK(IsListEmpty(&adapter.allocations) && !shared->magic && !shared->backing_mdl);
    CHECK(unlocked == start_unlocked + 1 && mdl_frees == start_mdl_frees + 1);
    CHECK(allocation_frees == start_allocation_frees + 1 && resource_frees == start_resource_frees + 1);
    CHECK(UnmapViewOfFile(pinned_view));
    pinned_view = NULL;
    printf("KMD shared lifetime descriptor v%lu, %s first: %s and final pin release pass\n",
        desc.version, producer_first ? "producer" : "consumer",
        producer_first ? "consumer access after producer unmap" : "producer access after consumer close");
}

static void check_width_boundary(osvgpu_wddm_context *context, ULONG width)
{
    const ULONG client = width - 6;
    osvgpu_wddm_device *device = context->device;
    osvgpu_wddm_adapter *adapter = device->adapter;
    osvgpu_umd_resource_desc external = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(external), .width = client, .height = 451,
        .format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .pitch = 3072,
        .allocation_bytes = 1388544,
        .user_address = (ULONG_PTR)external_storage,
    };
    osvgpu_wddm_allocation *source = create_and_open(device, &external, sizeof(external), 3072, FALSE);
    D3DKMDT_SHADOWSURFACEDATA shadow = {width, 480, D3DDDIFMT_A8R8G8B8};
    D3DKMDT_STAGINGSURFACEDATA staging = {width, 480};
    D3DKMDT_GDISURFACEDATA gdi = {width, 480, D3DDDIFMT_A8R8G8B8, D3DKMDT_GDISURFACE_TEXTURE};
    D3DKMDT_SHAREDPRIMARYSURFACEDATA primary = {width, 480, D3DDDIFMT_A8R8G8B8};
    testing_rebind = TRUE;
    adapter->dxgk.DxgkCbLogEtwEvent = capture_present_event;
    for (ULONG type = 1; type <= 4; ++type) {
        osvgpu_wddm_primary_desc desc = {0};
        DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA standard = {
            .StandardAllocationType = type, .pAllocationPrivateDriverData = &desc};
        switch (type) {
        case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
            standard.pCreateSharedPrimarySurfaceData = &primary; break;
        case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
            standard.pCreateShadowSurfaceData = &shadow; break;
        case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
            standard.pCreateStagingSurfaceData = &staging; break;
        default:
            standard.pCreateGdiSurfaceData = &gdi; break;
        }
        CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &standard) == STATUS_SUCCESS);
        const BOOLEAN tight = type == D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE;
        const ULONG pitch = tight ? width * 4 : width == 737 ? 3072 : 2944;
        CHECK(desc.pitch == pitch && desc.width == width && desc.height == 480);
        CHECK(desc.allocation_bytes == ((pitch * 480 + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u)));
        if (type == D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE) CHECK(shadow.Pitch == pitch);
        if (type == D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE) CHECK(staging.Pitch == pitch);
        if (type == D3DKMDT_STANDARDALLOCATION_GDISURFACE) CHECK(gdi.Pitch == pitch);
        osvgpu_wddm_allocation *dest = create_and_open(device, &desc, sizeof(desc), pitch, TRUE);
        const NTSTATUS expected = tight && width == 737 ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
        const ULONG trials = width == 736 && type == D3DKMDT_STANDARDALLOCATION_GDISURFACE ? 10 : 4;
        for (ULONG dirty = 0; dirty < trials; ++dirty) {
            ULONG dma[2 * OSVGPU_TWOD_RECT_DWORDS] = {0};
            D3DDDI_PATCHLOCATIONLIST patches[4] = {0};
            DXGK_ALLOCATIONLIST list[DXGK_PRESENT_DESTINATION_INDEX + 1] = {0};
            list[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = source;
            list[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = dest;
            RECT rects[] = {{5,31,35,52}, {(LONG)client-7,467,(LONG)client+3,477}};
            DXGKARG_PRESENT args = {.DmaSize = sizeof(dma), .pDmaBuffer = dma,
                .pDmaBufferPrivateData = &private_data,
                .DmaBufferPrivateDataSize = sizeof(private_data),
                .pAllocationList = list, .pPatchLocationListOut = patches,
                .PatchLocationListOutSize = RTL_NUMBER_OF(patches),
                .SrcRect = {0,0,(LONG)client,451}, .DstRect = {3,26,(LONG)client+3,477}};
            args.NumSrcAllocations = args.NumDstAllocations = 1;
            args.Flags.Blt = 1;
            if (dirty) {
                args.SubRectCnt = 2;
                args.pDstSubRects = rects;
                if (dirty == 2) ++rects[1].right;
                if (dirty == 3) args.pDstSubRects = NULL;
            } else {
                args.SubRectCnt = 1;
                args.pDstSubRects = &args.DstRect;
            }
            RtlZeroMemory(&private_data, sizeof(private_data));
            const ULONGLONG va = source->gpu_virtual_address;
            if (dirty == 4) source->gpu_virtual_address += 4; /* encoder alignment */
            if (dirty == 5) setup_status = STATUS_INVALID_PARAMETER;
            if (dirty == 6) args.pPatchLocationListOut = NULL;
            if (dirty == 7) args.DstRect.right = (LONG)width + 1;
            if (dirty == 8) rects[0].left = 2; /* reject before encoding any rect */
            if (dirty == 9) args.MultipassOffset = args.SubRectCnt;
            const unsigned setup = setup_calls;
            const unsigned diagnostic_count = present_rejections;
            osvgpu_wddm_control_etw_logging(TRUE, 0, 4);
            const NTSTATUS status = osvgpu_wddm_present(context, &args);
            osvgpu_wddm_control_etw_logging(FALSE, 0, 4);
            source->gpu_virtual_address = va;
            setup_status = STATUS_SUCCESS;
            CHECK(status == (dirty >= 2 ? STATUS_INVALID_PARAMETER : expected));
            CHECK(present_rejections == diagnostic_count + (status == STATUS_INVALID_PARAMETER));
            if (status == STATUS_INVALID_PARAMETER) {
                const ULONG reasons[] = {0,0,OSVGPU_PRESENT_REJECT_DIRTY_RECT,
                    OSVGPU_PRESENT_REJECT_DIRTY_LIST, OSVGPU_PRESENT_REJECT_ENCODER,
                    OSVGPU_PRESENT_REJECT_SETUP, OSVGPU_PRESENT_REJECT_PATCH_LIST,
                    OSVGPU_PRESENT_REJECT_DEST_RECT, OSVGPU_PRESENT_REJECT_DIRTY_RECT,
                    OSVGPU_PRESENT_REJECT_DIRTY_LIST};
                const ULONG reason = expected != STATUS_SUCCESS ?
                    OSVGPU_PRESENT_REJECT_PITCH : reasons[dirty];
                CHECK(present_rejection.reason == reason && present_rejection.src_kind == 1 &&
                      present_rejection.dst_kind == (tight ? 3u : 2u) &&
                      present_rejection.src_pitch == 3072 && present_rejection.dst_pitch == pitch);
                RECT reported_rect = {0};
                if (dirty == 2 && reason == OSVGPU_PRESENT_REJECT_DIRTY_RECT)
                    reported_rect = (RECT){(LONG)client - 7, 467, (LONG)client + 4, 477};
                if (dirty == 4)
                    reported_rect = (RECT){5, 31, 35, 52};
                if (dirty == 8)
                    reported_rect = (RECT){2, 31, 35, 52};
                CHECK(!memcmp(&present_rejection.dirty_rect, &reported_rect, sizeof(reported_rect)));
                CHECK(present_rejection.encoder_result == (dirty == 4 ? OSVGPU_ERR_RANGE : 0));
                printf("Present rejection reason=%lu encoder=%ld\n", reason, present_rejection.encoder_result);
            }
            if (NT_SUCCESS(status)) {
                CHECK(args.MultipassOffset == (dirty ? 2 : 1));
                CHECK(private_data.dma_bytes == (dirty ? 392 : 196));
                CHECK(dma[8] == pitch && dma[27] == 3072);
                if (dirty) {
                    CHECK(dma[37] == 5 && dma[38] == 31 && dma[46] == 2 && dma[48] == 5);
                    CHECK(dma[49+37] == (ULONG)client-7 && dma[49+38] == 467 &&
                          dma[49+46] == (ULONG)client-10 && dma[49+48] == 441);
                }
            } else {
                CHECK(!private_data.dma_bytes && args.pDmaBuffer == dma);
                CHECK(args.MultipassOffset == (dirty == 9 ? args.SubRectCnt : 0));
                CHECK(setup_calls == setup + (expected == STATUS_SUCCESS &&
                    (dirty == 2 || dirty == 4 || dirty == 5 || dirty == 8) ? 1 : 0));
            }
            printf("Width boundary client=%lu standard=%lu type=%lu pitch=%lu bytes=%lu dirty=%lu status=%08lx dma=%lu\n",
                client, width, type, pitch, desc.allocation_bytes, dirty, (ULONG)status, private_data.dma_bytes);
        }
    }
    testing_rebind = FALSE;
}

static void check_primary_rebind(osvgpu_wddm_device *device,
    const ULONG *widths, unsigned count, ULONG height)
{
    osvgpu_wddm_adapter *adapter = device->adapter;
    static ULONG pixels[600][804];
    const unsigned initial_frees = freed_backings;
    const unsigned initial_owned_frees = owned_page_frees;
    const unsigned initial_objects = allocation_frees;
    const unsigned initial_unlocked = unlocked, initial_mdl_frees = mdl_frees;
    osvgpu_wddm_allocation *previous = NULL;
    ULONG *previous_pixels = NULL;
    ULONGLONG previous_id = 0;
    DXGKARG_SETVIDPNSOURCEADDRESS address = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
        .Flags.ModeChange = 1,
    };
    testing_rebind = TRUE;
    const BOOLEAN saved_visibility = adapter->display_source_visible;
    adapter->display_source_visible = TRUE;
    const DXGKRNL_INTERFACE saved = adapter->dxgk;
    adapter->dxgk.DeviceHandle = adapter;
    adapter->dxgk.DxgkCbNotifyInterrupt = notify_primary_vsync;
    CHECK(count > 0);
    for (unsigned i = 0; i < count; ++i) {
        const ULONG width = widths[i];
        D3DKMDT_SHAREDPRIMARYSURFACEDATA surface = {width, height, D3DDDIFMT_A8R8G8B8};
        osvgpu_wddm_primary_desc desc = {0};
        DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA standard = {
            .StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE,
            .pCreateSharedPrimarySurfaceData = &surface,
            .pAllocationPrivateDriverData = &desc,
        };
        CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &standard) == STATUS_SUCCESS);
        osvgpu_wddm_allocation *current = create_and_open(device, &desc, sizeof(desc), width * 4, TRUE);
        ULONG *backing = current->backing_system_address;
        CHECK(backing != previous_pixels && current != previous &&
            current->gpu_virtual_address != previous_id);
        osvgpu_wddm_primary_desc retained = desc;
        DXGK_OPENALLOCATIONINFO alias = {.hAllocation = published, .pPrivateDriverData = &desc,
            .PrivateDriverDataSize = sizeof(desc)};
        DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &alias};
        osvgpu_wddm_device consumer = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = adapter};
        CHECK(osvgpu_wddm_open_allocation(&consumer, &open) == STATUS_SUCCESS);
        CHECK(alias.hDeviceSpecificAllocation == current && !memcmp(&retained, &desc, sizeof(desc)));
        HANDLE alias_handle = alias.hDeviceSpecificAllocation;
        DXGKARG_CLOSEALLOCATION close = {.NumAllocations = 1, .pOpenHandleList = &alias_handle};
        CHECK(osvgpu_wddm_close_allocation(&consumer, &close) == STATUS_SUCCESS);
        const unsigned previously_retired = i ? i - 1 : 0;
        CHECK(freed_backings == initial_frees + previously_retired);
        alias.hDeviceSpecificAllocation = NULL;
        CHECK(osvgpu_wddm_open_allocation(&consumer, &open) == STATUS_SUCCESS);
        CHECK(alias.hDeviceSpecificAllocation == current && !memcmp(&retained, &desc, sizeof(desc)));
        CHECK(osvgpu_wddm_close_allocation(&consumer, &close) == STATUS_SUCCESS);
        CHECK(freed_backings == initial_frees + previously_retired && current->backing_mdl &&
            current->backing_system_address == backing && current->gpu_virtual_address == desc.gpu_virtual_address);

        address.hAllocation = current;
        address.PrimaryAddress.QuadPart = (i + 1) * PAGE_SIZE;
        CHECK(osvgpu_wddm_set_vidpn_source_address(adapter, &address) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == current &&
            osvgpu_wddm_primary_offset(&adapter->primary_binding) == (i + 1) * PAGE_SIZE);
        CHECK(osvgpu_wddm_report_vsync(adapter) && reported_primary_address == (i + 1) * PAGE_SIZE);
        RtlFillMemory(backing, desc.allocation_bytes, 0xa5);
        for (ULONG y = 0; y < height; ++y)
            for (ULONG x = 0; x < RTL_NUMBER_OF(pixels[0]); ++x)
                pixels[y][x] = ((i + 1) << 24) | (y << 12) | x;
        osvgpu_wddm_system_display_write(adapter, pixels, widths[0], height, sizeof(pixels[0]), 0, 0);
        for (ULONG y = 0; y < height; ++y)
            for (ULONG x = 0; x < width; ++x)
                CHECK(backing[y * width + x] == pixels[y][x]);
        for (ULONG x = width * height; x < desc.allocation_bytes / 4; ++x)
            CHECK(backing[x] == 0xa5a5a5a5);

        if (previous) {
            if (width == widths[i - 1]) {
                DXGKARG_SETVIDPNSOURCEADDRESS alternate = address;
                alternate.hAllocation = previous;
                alternate.PrimaryAddress.QuadPart = i * PAGE_SIZE;
                CHECK(osvgpu_wddm_set_vidpn_source_address(adapter, &alternate) == STATUS_SUCCESS);
                CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == previous &&
                    osvgpu_wddm_report_vsync(adapter) && reported_primary_address == i * PAGE_SIZE);
                const ULONG format = current->desc.format;
                current->desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
                CHECK(osvgpu_wddm_set_vidpn_source_address(adapter, &address) == STATUS_INVALID_PARAMETER);
                CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == previous &&
                    osvgpu_wddm_report_vsync(adapter) && reported_primary_address == i * PAGE_SIZE);
                current->desc.format = format;
                CHECK(osvgpu_wddm_set_vidpn_source_address(adapter, &address) == STATUS_SUCCESS);
                CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == current &&
                    osvgpu_wddm_report_vsync(adapter) && reported_primary_address == (i + 1) * PAGE_SIZE);
                puts("800x600 primary A/B/A/B mode publication, invalid format refusal and retry pass");
            }
            for (ULONG y = 0; y < height; ++y)
                for (ULONG x = 0; x < widths[i - 1]; ++x)
                    CHECK(previous_pixels[y * widths[i - 1] + x] == ((i << 24) | (y << 12) | x));
            HANDLE handle = previous;
            DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &handle};
            retiring = previous;
            CHECK(osvgpu_wddm_destroy_allocation(adapter, &destroy) == STATUS_SUCCESS);
            CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == current &&
                freed_backings == initial_frees + i && owned_page_frees == initial_owned_frees + i &&
                allocation_frees == initial_objects + i);
            CHECK(osvgpu_wddm_report_vsync(adapter) && reported_primary_address == (i + 1) * PAGE_SIZE);
            CHECK(!previous->magic && !previous->backing_mdl && !previous->backing_system_address);
            CHECK(previous_pixels[0] == 0xdddddddd);
        }
        previous = current;
        previous_pixels = backing;
        previous_id = current->gpu_virtual_address;
    }
    HANDLE handle = previous;
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &handle};
    retiring = previous;
    /* A queued packet that may list it: DestroyAllocation waits for it before
     * the backing is freed, which the fake free checks. */
    adapter->graphics_queue_head = 0;
    adapter->graphics_queue_count = 1;
    adapter->graphics_queue[0].dma_epoch = 3;
    previous->last_dma_epoch = 7;
    drain_adapter = adapter;
    drain_delays = 0;
    drain_retire_every = 2;
    fail_free_backing_once = TRUE;
    CHECK(osvgpu_wddm_destroy_allocation(adapter, &destroy) == STATUS_UNSUCCESSFUL);
    CHECK(drain_delays == 2 && !adapter->graphics_queue_count);
    drain_retire_every = 0;
    CHECK(previous->magic && previous->backing_mdl && previous->backing_system_address && !fail_free_backing_once);
    CHECK(freed_backings == initial_frees + count - 1 && !osvgpu_wddm_primary_allocation(&adapter->primary_binding));
    CHECK(osvgpu_wddm_report_vsync(adapter) && reported_primary_address == 0);
    CHECK(osvgpu_wddm_destroy_allocation(adapter, &destroy) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_report_vsync(adapter) && reported_primary_address == 0);
    puts("Selected retirement clears vblank offset, failed backing free retains pages, retry releases once");
    CHECK(osvgpu_wddm_primary_allocation(&adapter->primary_binding) == NULL &&
        freed_backings == initial_frees + count && owned_page_frees == initial_owned_frees + count &&
        allocation_frees == initial_objects + count);
    osvgpu_wddm_system_display_write(adapter, pixels, widths[0], height, sizeof(pixels[0]), 0, 0);
    CHECK(previous_pixels[0] == 0xdddddddd);
    CHECK(unlocked == initial_unlocked && mdl_frees == initial_mdl_frees);
    CHECK(!previous->magic && !previous->backing_mdl && !previous->backing_system_address);
    CHECK(owned_unmaps == owned_page_frees && owned_page_frees == owned_mdl_frees);
    adapter->dxgk = saved;
    adapter->display_source_visible = saved_visibility;
    testing_rebind = FALSE;
    printf("Standard primary %lux%lu, %u bindings: pixels, alias reopen and owned retirement pass\n",
        widths[0], height, count);
}

/* Exercise the Vulkan buffer descriptor through the extracted KMD callbacks. */
static void check_buffer_va_copyback(void)
{
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    adapter.dxgk.DxgkCbAcquireHandleData = acquire_data;
    adapter.dxgk.DxgkCbReleaseHandleData = release_data;
    InitializeListHead(&adapter.allocations);
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = PAGE_SIZE, .height = 1, .pitch = PAGE_SIZE,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = PAGE_SIZE,
        .user_address = (ULONG_PTR)external_storage,
    };
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS);
    osvgpu_wddm_allocation *allocation = info.hAllocation;
    const ULONGLONG mapped = 0x100000ull * published;
    CHECK(allocation && mapped && allocation->gpu_virtual_address == mapped);
    CHECK(desc.gpu_virtual_address == mapped && allocation->desc.gpu_virtual_address == mapped);
    CHECK(!allocation->owns_backing_pages && info.FlagsWddm2.ExistingSysMem);
    opening = allocation;
    osvgpu_umd_resource_desc opened = desc;
    opened.gpu_virtual_address = 0;
    DXGK_OPENALLOCATIONINFO open_info = {.hAllocation = published,
        .pPrivateDriverData = &opened, .PrivateDriverDataSize = sizeof(opened)};
    DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &open_info};
    open.Flags.Create = TRUE;
    const unsigned before_acquired = acquired, before_released = released;
    CHECK(osvgpu_wddm_open_allocation(&device, &open) == STATUS_SUCCESS);
    CHECK(opened.gpu_virtual_address == mapped && open_info.hDeviceSpecificAllocation == allocation);
    CHECK(acquired == before_acquired + 1 && released == before_released + 1);
    opened.gpu_virtual_address = 0;
    open_info.PrivateDriverDataSize--;
    CHECK(osvgpu_wddm_open_allocation(&device, &open) == STATUS_INVALID_PARAMETER);
    CHECK(!opened.gpu_virtual_address && released == before_released + 2);
    retiring = allocation;
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation};
    CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
    CHECK(IsListEmpty(&adapter.allocations));
    desc.gpu_virtual_address = 0;
    desc.pitch = 0; /* Rejection must not invent a returned address or handle. */
    info.hAllocation = NULL;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
    CHECK(!desc.gpu_virtual_address && !info.hAllocation && IsListEmpty(&adapter.allocations));
    puts("Vulkan buffer callback VA copy-back and rejection pass");
}

static void check_write_combined_buffer(void)
{
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    adapter.dxgk.DxgkCbAcquireHandleData = acquire_data;
    adapter.dxgk.DxgkCbReleaseHandleData = release_data;
    InitializeListHead(&adapter.allocations);
    const osvgpu_umd_resource_desc stock = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = OSVGPU_UMD_RESOURCE_WRITE_COMBINE_VERSION,
        .size = sizeof(stock), .width = PAGE_SIZE, .height = 1, .pitch = PAGE_SIZE,
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .allocation_bytes = PAGE_SIZE,
        .user_address = (ULONG_PTR)external_storage,
    };
    osvgpu_umd_resource_desc desc = stock;
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    const unsigned before_probes = probe_calls, before_external = external_calls;
    const unsigned before_owned = owned_calls;

#define REJECT_WC(label, change) do { \
        puts("write-combined buffer rejects " label); \
        desc = stock; \
        change; \
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER); \
        CHECK(!info.hAllocation && IsListEmpty(&adapter.allocations)); \
        CHECK(probe_calls == before_probes && external_calls == before_external && \
            owned_calls == before_owned); \
    } while (0)
    if (!OSVGPU_INTERNAL_D3D12) {
        REJECT_WC("tag with D3D12 disabled", (void)0);
        return;
    }
    REJECT_WC("short descriptor", desc.size--);
    REJECT_WC("oversized descriptor", desc.size++);
    REJECT_WC("short width", desc.width--);
    REJECT_WC("oversized width", desc.width++);
    REJECT_WC("oversized pitch with room in backing",
        desc.width = PAGE_SIZE / 2; desc.pitch = PAGE_SIZE / 2 + 1);
    REJECT_WC("short pitch", desc.pitch--);
    REJECT_WC("oversized pitch", desc.pitch++);
    REJECT_WC("extra row", desc.height++);
    REJECT_WC("non-buffer format", desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM);
    REJECT_WC("non-buffer flags", desc.flags = 0);
    REJECT_WC("missing user address", desc.user_address = 0);
    REJECT_WC("unaligned user address", desc.user_address++);
    REJECT_WC("wrapping user range", desc.user_address = MAXULONGLONG - PAGE_SIZE + 1);
    REJECT_WC("supplied GPU VA", desc.gpu_virtual_address = PAGE_SIZE);
    REJECT_WC("zero backing", desc.width = desc.pitch = desc.allocation_bytes = 0);
    REJECT_WC("unaligned backing", desc.width = desc.pitch = --desc.allocation_bytes);
    REJECT_WC("backing over page cap", desc.width = desc.pitch =
        desc.allocation_bytes = MAXULONG & ~(PAGE_SIZE - 1u));
#undef REJECT_WC

    desc = stock;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS);
    CHECK(info.hAllocation && info.Size == PAGE_SIZE && info.FlagsWddm2.ExistingSysMem);
    CHECK(!info.FlagsWddm2.Cached);
    CHECK(last_alias_cache == MmWriteCombined);
    CHECK(probe_calls == before_probes + 1);
    opening = info.hAllocation;
    osvgpu_umd_resource_desc opened = stock;
    DXGK_OPENALLOCATIONINFO open_info = {.hAllocation = published,
        .pPrivateDriverData = &opened, .PrivateDriverDataSize = sizeof(opened)};
    DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &open_info};
    open.Flags.Create = TRUE;
    CHECK(osvgpu_wddm_open_allocation(&device, &open) == STATUS_SUCCESS);
    CHECK(open_info.hDeviceSpecificAllocation == opening && opened.gpu_virtual_address);
    open_info.hDeviceSpecificAllocation = NULL;
    opened = stock;
    open_info.hAllocation = MAXULONG;
    CHECK(osvgpu_wddm_open_allocation(&device, &open) == STATUS_INVALID_HANDLE);
    open_info.hAllocation = published;
    /* Model VidMm's process-local handle lookup, with the same numeric handle. */
    opening_process = 1;
    CHECK(osvgpu_wddm_open_allocation(&device, &open) == STATUS_INVALID_HANDLE);
    opening_process = 0;
    CHECK(!open_info.hDeviceSpecificAllocation && !opened.gpu_virtual_address);
    retiring = opening;
    DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation};
    CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
    CHECK(IsListEmpty(&adapter.allocations));
    puts("write-combined buffer cache flags and private handle checks pass");
}

static void check_fp16_cube_allocation(void)
{
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    InitializeListHead(&adapter.allocations);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    InitializeListHead(&adapter.clear_reference_allocations);
#endif
    const osvgpu_umd_resource_desc stock = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION,
        .size = sizeof(stock), .width = 512, .height = 512, .pitch = 4096,
        .format = OSVGPU_DXGI_FORMAT_RGBA16_FLOAT, .allocation_bytes = 12582912,
        .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | OSVGPU_UMD_RESOURCE_TILED_ARRAY |
            (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT),
        .user_address = (ULONG_PTR)external_storage,
    };
    osvgpu_umd_resource_desc desc = stock;
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    const unsigned initial_probes = probe_calls;
    desc.pitch += 64;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
    desc = stock;
    desc.allocation_bytes -= PAGE_SIZE;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
    desc = stock;
    desc.flags ^= 1u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
    desc = stock;
    desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
    CHECK(probe_calls == initial_probes && IsListEmpty(&adapter.allocations));
    desc = stock;
    if (OSVGPU_INTERNAL_FP16_CUBE_STORAGE) {
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS);
        retiring = info.hAllocation;
        CHECK(retiring && !retiring->owns_backing_pages &&
            info.Size == stock.allocation_bytes && retiring->page_count == 3072);
        CHECK(probe_calls == initial_probes + 1);
        DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &info.hAllocation};
        CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
    } else {
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
        CHECK(probe_calls == initial_probes);
    }
    CHECK(IsListEmpty(&adapter.allocations));
    printf("KMD FP16 cube gate=%u, malformed descriptors rejected before pinning\n",
        OSVGPU_INTERNAL_FP16_CUBE_STORAGE);
}

/* A8 and R8 mip chains through the extracted CreateAllocation (card #248): the
 * block-linear chain the user-mode driver describes is taken; a descriptor that
 * is not that layout is refused before any page is pinned. */
static void check_byte_chain_allocation(void)
{
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    InitializeListHead(&adapter.allocations);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    InitializeListHead(&adapter.clear_reference_allocations);
#endif
    const uint32_t formats[] = {OSVGPU_ESCAPE_FORMAT_A8_UNORM, OSVGPU_ESCAPE_FORMAT_R8_UNORM};
    for (unsigned f = 0; f < 2; ++f) {
        struct osvgpu_mip_layout layout;
        CHECK(!osvgpu_resource_mip_layout_make(formats[f], 64, 64, 7, &layout));
        const ULONG bytes = (layout.bytes + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
        const osvgpu_umd_resource_desc stock = {
            .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
            .size = sizeof(stock), .width = 64, .height = 64,
            .pitch = layout.levels[0].row_bytes, .format = formats[f],
            .allocation_bytes = bytes,
            .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (7u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            .user_address = (ULONG_PTR)external_storage,
        };
        osvgpu_umd_resource_desc desc = stock;
        DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = &desc,
            .PrivateDriverDataSize = sizeof(desc)};
        DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
        const unsigned initial_probes = probe_calls;
        for (unsigned bad = 0; bad < 5; ++bad) {
            desc = stock;
            if (bad == 0) desc.pitch += 64;
            if (bad == 1) desc.allocation_bytes = bytes - PAGE_SIZE;
            if (bad == 2) desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
                (8u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
            if (bad == 3) desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS;
            if (bad == 4) desc.width = 128;
            CHECK(bytes - PAGE_SIZE < layout.bytes);
            CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_INVALID_PARAMETER);
        }
        CHECK(probe_calls == initial_probes && IsListEmpty(&adapter.allocations));
        desc = stock;
        CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS);
        retiring = info.hAllocation;
        CHECK(retiring && !retiring->owns_backing_pages && info.Size == bytes);
        CHECK(probe_calls == initial_probes + 1);
        DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1,
            .pAllocationList = &info.hAllocation};
        CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
        CHECK(IsListEmpty(&adapter.allocations));
    }
    puts("KMD A8 and R8 mip chains: the layout is taken, other descriptors refused before pinning");
}

static void check_compute_allocation_ownership(void)
{
    if (!OSVGPU_INTERNAL_PROCESS_COMPUTE) return;
    ULONG message[PAGE_SIZE / sizeof(ULONG)] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    InitializeListHead(&adapter.allocations);
    adapter.dxgk.DxgkCbAcquireHandleData = acquire_data;
    adapter.dxgk.DxgkCbReleaseHandleData = release_data;
    osvgpu_wddm_process owner = {0}, foreign = {0};
    InitializeListHead(&owner.compute_aliases);
    InitializeListHead(&foreign.compute_aliases);
    osvgpu_wddm_device creator = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter,
        .process = &owner, .compute_binding = OSVGPU_COMPUTE_BINDING_BOUND};
    osvgpu_wddm_device consumer = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter,
        .process = &foreign, .compute_binding = OSVGPU_COMPUTE_BINDING_BOUND};
    const ULONG flags[] = {OSVGPU_UMD_RESOURCE_BUFFER, 0,
        OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)};
    const char *kinds[] = {"buffer", "linear-image", "optimal-image"};
    for (unsigned i = 0; i < RTL_NUMBER_OF(flags); ++i) {
        if (i == 2 && !OSVGPU_INTERNAL_VULKAN_OPTIMAL_COLOR) continue;
        osvgpu_umd_resource_desc desc = {
            .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
            .size = sizeof(desc), .width = i ? 16 : PAGE_SIZE, .height = i ? 8 : 1,
            .pitch = i ? 64 : PAGE_SIZE, .format = i ? OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM : 0,
            .flags = flags[i], .allocation_bytes = PAGE_SIZE,
            .user_address = (ULONG_PTR)external_storage,
        };
        osvgpu_wddm_allocation *allocation = create_and_open(&creator, &desc, sizeof(desc),
            desc.pitch, FALSE);
        CHECK(allocation->compute_owner == &owner && owner.compute_aliases.Flink == &allocation->compute_alias_link);
        DXGK_OPENALLOCATIONINFO info = {.hAllocation = published};
        DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &info};
        CHECK(osvgpu_wddm_open_allocation(&consumer, &open) == STATUS_SUCCESS);
        CHECK(allocation->compute_owner == &owner && IsListEmpty(&foreign.compute_aliases));
        allocation->compute_alias_handle = 0xc1e00001;
        allocation->compute_alias_va = 0x200000000ull;
        allocation->virtual_handle = 0xc1e00002;
        allocation->virtual_reserved = TRUE;
        allocation->memory_handle = 0xc1e00003;
        allocation->memory_registered = TRUE;
        retiring = allocation;
        HANDLE handle = allocation;
        DXGKARG_DESTROYALLOCATION destroy = {.NumAllocations = 1, .pAllocationList = &handle};
        isolated_free_count = 0;
        isolated_fail_alias = TRUE;
        CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_DEVICE_BUSY);
        CHECK(isolated_free_count == 1 && isolated_free_handles[0] == 0xc1e00001);
        CHECK(allocation->backing_mdl && allocation->memory_registered && allocation->virtual_reserved &&
            allocation->compute_owner == &owner);
        isolated_free_count = 0;
        isolated_fail_alias = FALSE;
        CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
        CHECK(isolated_free_count == 3 && isolated_free_handles[0] == 0xc1e00001 &&
            isolated_free_handles[1] == 0xc1e00002 && isolated_free_handles[2] == 0xc1e00003);
        CHECK(IsListEmpty(&owner.compute_aliases) && IsListEmpty(&adapter.allocations));
        printf("COMPUTE_ALLOCATION_OWNERSHIP=PASS %s\n", kinds[i]);
    }
}

/* The GPU address history (card #158), through the real backing free: what is
 * recorded when an address is given up with and without packets queued. The
 * mapping's own call is in AllocateGpuBacking, which this fixture replaces, so
 * the mapped records here are made by calling the recorder. */
static void check_va_history(void)
{
    ULONG message[PAGE_SIZE / sizeof(ULONG)] = {0};
    static osvgpu_wddm_adapter adapter;
    adapter.message_page = message;
    osvgpu_wddm_allocation a = {.is_standard = TRUE, .section_backed = TRUE,
        .serial = 7, .gpu_virtual_address = 0x103f10000ull,
        .desc = {.allocation_bytes = 0x8000},
        .virtual_reserved = TRUE, .virtual_handle = 0xc1d90001,
        .memory_registered = TRUE, .memory_handle = 0xc1d30001};
    const osvgpu_wddm_va_history *history = &adapter.va_history;
    isolated_fail_alias = FALSE;

    osvgpu_wddm_va_event(&adapter, &a, OSVGPU_VA_MAPPED);
    CHECK(history->version == 1 && history->total == 1 &&
          history->capacity == OSVGPU_VA_HISTORY_RECORDS &&
          history->record_bytes == sizeof(osvgpu_wddm_va_record));
    CHECK(history->records[0].operation == OSVGPU_VA_MAPPED &&
          history->records[0].va == 0x103f10000ull &&
          history->records[0].bytes == 0x8000 && history->records[0].serial == 7 &&
          history->records[0].flags == 3 && !history->records[0].queued &&
          !history->records[0].oldest_fence && !history->records[0].newest_fence);
    osvgpu_wddm_export_va_free_queued(&adapter);
    CHECK(!va_free_queued_count_writes && !va_free_queued_record_writes);

    /* Three packets queued across the ring's end. The host refuses the first
     * free: the request is recorded and the address is kept. */
    adapter.graphics_queue_head = OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1;
    adapter.graphics_queue_count = 3;
    adapter.graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1].fence_id = 7799;
    adapter.graphics_queue[0].fence_id = 7800;
    adapter.graphics_queue[1].fence_id = 7801;
    isolated_free_count = 0;
    isolated_fail_alias = TRUE;
    CHECK(test_isolated_free_gpu_backing(&adapter, &a) == STATUS_DEVICE_BUSY);
    CHECK(a.virtual_reserved && a.gpu_virtual_address == 0x103f10000ull);
    CHECK(history->total == 2 && history->frees_while_queued == 1);
    isolated_fail_alias = FALSE;
    isolated_free_count = 0;
    CHECK(test_isolated_free_gpu_backing(&adapter, &a) == STATUS_SUCCESS);
    CHECK(!a.virtual_reserved && !a.gpu_virtual_address && isolated_free_count == 2);
    CHECK(history->total == 3 && history->frees_while_queued == 2);
    const osvgpu_wddm_va_record *r = &history->records[2];
    CHECK(r->operation == OSVGPU_VA_FREE && r->va == 0x103f10000ull &&
          r->bytes == 0x8000 && r->serial == 7 && r->queued == 3 &&
          r->oldest_fence == 7799 && r->newest_fence == 7801 && r->flags == 3 &&
          r->time_100ns > history->records[1].time_100ns);
    CHECK(!memcmp(&history->last_free_while_queued, r, sizeof(*r)));
    osvgpu_wddm_export_va_free_queued(&adapter);
    CHECK(va_free_queued_count_writes == 1 && va_free_queued_count_trace == 2);
    CHECK(va_free_queued_record_writes == 1 &&
          !memcmp(&va_free_queued_record_trace, r, sizeof(*r)));
    osvgpu_wddm_export_va_free_queued(&adapter);
    CHECK(va_free_queued_count_writes == 1 && va_free_queued_record_writes == 1);

    /* Nothing queued: recorded, not counted. No address: nothing to record. */
    adapter.graphics_queue_count = 0;
    a.virtual_reserved = TRUE;
    a.virtual_handle = 0xc1d90001;
    a.gpu_virtual_address = 0x100200000ull;
    isolated_free_count = 0;
    CHECK(test_isolated_free_gpu_backing(&adapter, &a) == STATUS_SUCCESS);
    CHECK(history->total == 4 && history->frees_while_queued == 2 &&
          history->records[3].operation == OSVGPU_VA_FREE &&
          history->records[3].va == 0x100200000ull && !history->records[3].queued);
    a.virtual_reserved = TRUE;
    a.virtual_handle = 0xc1d90001;
    isolated_free_count = 0;
    CHECK(test_isolated_free_gpu_backing(&adapter, &a) == STATUS_SUCCESS);
    CHECK(history->total == 4);

    /* The ring keeps the newest records. */
    a.gpu_virtual_address = 0x100300000ull;
    for (unsigned i = 4; i < OSVGPU_VA_HISTORY_RECORDS + 5; ++i) {
        a.serial = i;
        osvgpu_wddm_va_event(&adapter, &a, OSVGPU_VA_MAPPED);
    }
    CHECK(history->total == OSVGPU_VA_HISTORY_RECORDS + 5);
    CHECK(history->records[4].serial == OSVGPU_VA_HISTORY_RECORDS + 4);
    CHECK(history->records[5].serial == 5);
    CHECK(history->last_free_while_queued.serial == 7);

    /* The terminal timeout worker writes the whole ring, after its own record,
     * and still releases its work item when the copy cannot be allocated. */
    const unsigned frees_before = allocation_frees;
    adapter.graphics_timeout_work_pending = 1;
    osvgpu_wddm_graphics_timeout_worker(NULL, &adapter);
    CHECK(timeout_record_writes == 1 && va_export_writes == 1);
    CHECK(!memcmp(&va_export_written, history, sizeof(*history)));
    CHECK(allocation_frees == frees_before + 1);
    CHECK(!adapter.graphics_timeout_work_pending);
    va_export_allocation_fails = TRUE;
    adapter.graphics_timeout_work_pending = 1;
    osvgpu_wddm_graphics_timeout_worker(NULL, &adapter);
    CHECK(timeout_record_writes == 2 && va_export_writes == 1);
    CHECK(allocation_frees == frees_before + 1);
    CHECK(!adapter.graphics_timeout_work_pending);
    va_export_allocation_fails = FALSE;
    /* The cases after this one count their own frees. */
    allocation_frees = frees_before;
    CHECK(!vsync_lock_depth);
    isolated_free_count = 0;
    puts("GPU_VA_HISTORY=PASS");
}

/* The wait before a GPU address is freed (card #201): what Render notes, and
 * when the wait ends. */
static void check_va_drain(void)
{
    static osvgpu_wddm_adapter adapter;
    static osvgpu_wddm_allocation a = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC};
    static osvgpu_wddm_allocation b = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC};
    static osvgpu_wddm_allocation other;
    static osvgpu_wddm_dma_private records[3];
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC, .device = &device};
    const DXGK_ALLOCATIONLIST list[3] = {
        {.hDeviceSpecificAllocation = &a}, {.hDeviceSpecificAllocation = &b},
        {.hDeviceSpecificAllocation = &other}};

    /* Both records the callback wrote get the number, although it failed with
     * STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER and moved the pointer on. */
    memset(records, 0xcd, sizeof(records));
    DXGKARG_RENDER render = {.pDmaBufferPrivateData = records,
        .DmaBufferPrivateDataSize = sizeof(records),
        .pAllocationList = (DXGK_ALLOCATIONLIST *)list, .AllocationListSize = 3};
    CHECK(osvgpu_wddm_render_tracked(&context, &render) ==
          STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    CHECK(records[0].dma_epoch == 1 && records[1].dma_epoch == 1 &&
          !records[2].magic && !records[2].dma_epoch);
    CHECK(a.last_dma_epoch == 1 && b.last_dma_epoch == 1 && !other.last_dma_epoch);
    render.pDmaBufferPrivateData = records;
    render.DmaBufferPrivateDataSize = sizeof(records);
    render.AllocationListSize = 1;
    CHECK(osvgpu_wddm_render_tracked(&context, &render) ==
          STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER);
    CHECK(records[0].dma_epoch == 2 && a.last_dma_epoch == 2 && b.last_dma_epoch == 1);
    osvgpu_wddm_note_dma_use(&a, 1); /* never goes back */
    CHECK(a.last_dma_epoch == 2);
    memset(records, 0, sizeof(records)); /* nothing written: no number used */
    osvgpu_wddm_track_dma(&adapter, list, 0, 3, records, sizeof(records));
    CHECK(adapter.dma_epoch == 2 && a.last_dma_epoch == 2);

    drain_adapter = &adapter;
    drain_retire_every = 0;
    va_drain_wait_trace = va_drain_gave_up_trace = 0;
    /* Never listed: nothing to wait for, whatever is queued. */
    adapter.graphics_queue_head = OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1;
    adapter.graphics_queue_count = 1;
    adapter.graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1].dma_epoch = 0;
    drain_delays = 0;
    osvgpu_wddm_drain_va_users(&adapter, 0);
    CHECK(!drain_delays);
    /* Only newer buffers are queued (across the ring's end): no wait. */
    adapter.graphics_queue_count = 2;
    adapter.graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1].dma_epoch = 5;
    adapter.graphics_queue[0].dma_epoch = 6;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(!drain_delays && !va_drain_wait_trace);
    /* An older one in front: until it retires, and not until the newer does. */
    adapter.graphics_queue[OSVGPU_WDDM_SUBMIT_QUEUE_SIZE - 1].dma_epoch = 4;
    drain_retire_every = 3;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(drain_delays == 3 && adapter.graphics_queue_count == 1 &&
          !adapter.graphics_queue_head && va_drain_wait_trace == 1 &&
          !va_drain_gave_up_trace);
    /* An older number behind a newer one counts too. */
    adapter.graphics_queue_count = 2;
    adapter.graphics_queue[0].dma_epoch = 9;
    adapter.graphics_queue[1].dma_epoch = 2;
    drain_delays = 0;
    drain_retire_every = 1;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(drain_delays == 2 && !adapter.graphics_queue_count);
    /* A buffer without a number may list anything. */
    adapter.graphics_queue_head = 0;
    adapter.graphics_queue_count = 1;
    adapter.graphics_queue[0].dma_epoch = 0;
    drain_delays = 0;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(drain_delays == 1 && va_drain_wait_trace == 3 && !va_drain_gave_up_trace);
    /* A packet that never retires: 2 s of 1 ms sleeps, then give up. */
    adapter.graphics_queue_head = 0;
    adapter.graphics_queue_count = 1;
    adapter.graphics_queue[0].dma_epoch = 3;
    drain_delays = 0;
    drain_retire_every = 0;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(drain_delays == 2000 && adapter.graphics_queue_count == 1 &&
          va_drain_wait_trace == 4 && va_drain_gave_up_trace == 1);
    /* A queue that can no longer retire is not waited for. */
    adapter.graphics_completion_state = OSVGPU_COMPLETION_TERMINAL;
    drain_delays = 0;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(!drain_delays && va_drain_gave_up_trace == 2);
    adapter.graphics_completion_state = OSVGPU_COMPLETION_RESETTING;
    osvgpu_wddm_drain_va_users(&adapter, 4);
    CHECK(!drain_delays && va_drain_gave_up_trace == 3);
    CHECK(!vsync_lock_depth && !fast_mutex_depth);
    puts("GPU_VA_DRAIN=PASS");
#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG
    /* The calls above: one without a number, then seven with one; the first of
     * the seven met only newer buffers, the other six a possible user. */
    CHECK(adapter.va_tags.calls == 8 && adapter.va_tags.tagged == 7 &&
          adapter.va_tags.tagged_queued == 7 && adapter.va_tags.tagged_possible == 6);
    CHECK(adapter.va_tags.last_use == 4 && adapter.va_tags.issued == 2 &&
          adapter.va_tags.queue_depth == 1 && adapter.va_tags.last_possible);

    /* From nothing, with a clock the test moves. The first call is written, the
     * next one a moment later is not, and one a second later is. */
    memset(&adapter.va_tags, 0, sizeof(adapter.va_tags));
    adapter.va_tags_saved_100ns = 0;
    adapter.graphics_completion_state = OSVGPU_COMPLETION_POLLING;
    adapter.graphics_queue_head = adapter.graphics_queue_count = 0;
    va_tags_writes = va_tags_stop_writes = 0;
    osvgpu_wddm_drain_va_users(&adapter, 0);
    CHECK(va_tags_writes == 1 && va_tags_trace.version == 1 &&
          va_tags_trace.bytes == sizeof(va_tags_trace) &&
          va_tags_trace.reason == OSVGPU_VA_TAGS_WAIT && va_tags_trace.calls == 1 &&
          !va_tags_trace.tagged && !va_tags_trace.last_use);
    osvgpu_wddm_drain_va_users(&adapter, 2); /* nothing queued */
    CHECK(va_tags_writes == 1 && adapter.va_tags.calls == 2 &&
          adapter.va_tags.tagged == 1 && !adapter.va_tags.tagged_queued &&
          !adapter.va_tags.tagged_possible && !adapter.va_tags.queue_depth);
    va_history_clock += 10000000;
    adapter.graphics_queue_count = 1;
    adapter.graphics_queue[0].dma_epoch = 9;
    osvgpu_wddm_drain_va_users(&adapter, 2); /* queued, and no possible user */
    CHECK(va_tags_writes == 2 && va_tags_trace.calls == 3 && va_tags_trace.tagged == 2 &&
          va_tags_trace.tagged_queued == 1 && !va_tags_trace.tagged_possible &&
          va_tags_trace.queue_depth == 1 && !va_tags_trace.last_possible &&
          va_tags_trace.last_use == 2 && va_tags_trace.issued == 2);
    /* A call without a number leaves the newest tagged one as it was. */
    osvgpu_wddm_drain_va_users(&adapter, 0);
    CHECK(adapter.va_tags.calls == 4 && adapter.va_tags.tagged == 2 &&
          adapter.va_tags.last_use == 2 && adapter.va_tags.queue_depth == 1);
    /* The stop's own copy is written whenever it is asked for. */
    osvgpu_wddm_va_tags_save(&adapter, OSVGPU_VA_TAGS_STOP);
    CHECK(va_tags_stop_writes == 1 && va_tags_writes == 2 &&
          va_tags_stop_trace.reason == OSVGPU_VA_TAGS_STOP &&
          va_tags_stop_trace.calls == 4 && va_tags_stop_trace.tagged == 2);
    CHECK(!vsync_lock_depth && !fast_mutex_depth);
    puts("GPU_VA_DRAIN_TAG=PASS");
#endif
}

void mainCRTStartup(void)
{
    check_va_history();
    check_va_drain();
    check_compute_allocation_ownership();
    check_buffer_va_copyback();
    check_write_combined_buffer();
    check_bc1_draw_allocation();
    check_bc3_srgb_draw_gate();
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    InitializeListHead(&adapter.allocations);
#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE
    InitializeListHead(&adapter.clear_reference_allocations);
#endif
    adapter.dxgk.DxgkCbAcquireHandleData = acquire_data;
    adapter.dxgk.DxgkCbReleaseHandleData = release_data;
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC, .device = &device};
    osvgpu_wddm_primary_desc desc = {0};
    D3DKMDT_SHADOWSURFACEDATA shadow = {316, 339, D3DDDIFMT_A8R8G8B8, 1264};
    D3DKMDT_STAGINGSURFACEDATA staging = {316, 339, 1264};
    D3DKMDT_SHAREDPRIMARYSURFACEDATA primary = {316, 339, D3DDDIFMT_A8R8G8B8};
    D3DKMDT_GDISURFACEDATA gdi = {.Width = 316, .Height = 339,
        .Format = D3DDDIFMT_A8R8G8B8, .Pitch = 1264};
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args = {
        .StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE,
        .pCreateShadowSurfaceData = &shadow};
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(shadow.Pitch == 1264 && args.AllocationPrivateDriverDataSize == sizeof(desc));
    args.pAllocationPrivateDriverData = &desc;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(shadow.Pitch == 1280 && desc.pitch == 1280);
    osvgpu_wddm_allocation *aligned = create_and_open(&device, &desc, sizeof(desc), 1280, TRUE);

    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE;
    args.pCreateStagingSurfaceData = &staging;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(staging.Pitch == 1280 && desc.pitch == 1280);
    present(&context, aligned, create_and_open(&device, &desc, sizeof(desc), 1280, TRUE),
        STATUS_SUCCESS);

    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_GDISURFACE;
    args.pCreateGdiSurfaceData = &gdi;
    for (unsigned type = 0; type <= D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER; ++type) {
        gdi.Type = type;
        gdi.Pitch = 1264;
        if (type == D3DKMDT_GDISURFACE_TEXTURE || type == D3DKMDT_GDISURFACE_STAGING ||
            type == D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE ||
            type == D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE) {
            CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
            CHECK(gdi.Pitch == 1280 && desc.pitch == 1280);
            present(&context, aligned, create_and_open(&device, &desc, sizeof(desc), 1280, TRUE),
                STATUS_SUCCESS);
        } else {
            CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_NOT_SUPPORTED);
            CHECK(gdi.Pitch == 1264 && !args.AllocationPrivateDriverDataSize);
        }
    }

    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE;
    args.pCreateSharedPrimarySurfaceData = &primary;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(desc.pitch == 1264);
    osvgpu_wddm_allocation *tight = create_and_open(&device, &desc, sizeof(desc), 1264, TRUE);
    CHECK(tight->is_primary);
    check_flip_caps(&adapter);
    check_flip_present(&context);
    check_source_address(&adapter, tight, aligned);
    check_source_address_trace(tight);
    check_source_identity();
    setup_status = STATUS_DEVICE_NOT_READY;
    present(&context, aligned, tight, STATUS_INVALID_PARAMETER);
    present(&context, tight, aligned, STATUS_INVALID_PARAMETER);
    setup_status = STATUS_SUCCESS;

    osvgpu_umd_resource_desc external = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(external), .width = 316, .height = 339,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
        .user_address = (ULONG_PTR)external_storage,
    };
    for (ULONG pitch = 1264; pitch <= 1280; pitch += 16) {
        external.pitch = pitch;
        external.allocation_bytes = (pitch * external.height + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
        external.gpu_virtual_address = 0;
        osvgpu_wddm_allocation *opened = create_and_open(&device, &external, sizeof(external), pitch, FALSE);
        NTSTATUS expected = pitch == 1280 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        present(&context, aligned, opened, expected);
        present(&context, opened, aligned, expected);
    }
    external.height = 192;
    for (ULONG width = 184; width <= 192; width += 8) {
        external.width = width;
        external.pitch = 768;
        external.allocation_bytes = 147456;
        external.gpu_virtual_address = 0;
        osvgpu_wddm_allocation *ordinary =
            create_and_open(&device, &external, sizeof(external), 768, FALSE);
        CHECK(ordinary->desc.width == width && ordinary->desc.height == 192);
        CHECK(ordinary->desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
        CHECK(ordinary->desc.allocation_bytes == 147456);
        printf("G01 ordinary KMD alias width=%lu pitch=768 bytes=147456 same backing\n", width);
        check_shared_primary(&context, ordinary);
    }
    check_partial_present(&context);
    check_bgrx_present(&context);
    check_present_frames(&context);
    check_system_display_offset();
    const ULONG resize_widths[] = {192, 184, 192};
    const ULONG fixed_widths[] = {800, 800};
    check_primary_rebind(&device, resize_widths, RTL_NUMBER_OF(resize_widths), 192);
    check_primary_rebind(&device, fixed_widths, RTL_NUMBER_OF(fixed_widths), 600);
    const unsigned initial_owned_frees = owned_page_frees;
    check_shared_lifetime(1, 0);
    check_shared_lifetime(0, 0);
    check_shared_lifetime(1, OSVGPU_DXGI_FORMAT_BGRA8_SRGB);
    CHECK(owned_page_frees == initial_owned_frees && owned_mdl_frees == initial_owned_frees);
    check_fp16_cube_allocation();
    check_byte_chain_allocation();
    check_width_boundary(&context, 737);
    check_width_boundary(&context, 736);
    ExitProcess(0);
}
