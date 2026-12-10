/* SPDX-License-Identifier: MIT */
/* The miniport's side of the mapping layer (osvgpu_wddm_gpuva_host.inc), one
 * address space per process, with the real wire encoders. A stand-in adapter takes the place of wddm.c's, and a
 * stand-in host reads each message the miniport would send. The trace writer
 * keeps the miniport's rule: nothing is written under a fast mutex or a spin
 * lock. No kernel service or GPU is used. */
#include <ntddk.h>
#include <dispmprt.h>
#include "osvgpu/wire.h"
#include "../src/kmd/osvgpu_wddm_gpuva.inc"
#include <stdio.h>
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); \
    ExitProcess(1); } } while (0)

#define OSVGPU_APERTURE_SEGMENT_ID 1u
#define OSVGPU_APERTURE_PAGE_COUNT 64u
#define OSVGPU_WDDM_TAG '2gvO'
/* Small, so that a test can run a space into it. */
static ULONG handle_budget = 8;
#define OSVGPU_WDDM_GPUVA_HANDLE_BUDGET handle_budget

typedef struct { ULONG next; BOOLEAN used[257]; } stand_in_handles;
typedef struct osvgpu_wddm_adapter {
    BOOLEAN rpc_poisoned;
    PVOID message_page;
    KSPIN_LOCK aperture_lock, graphics_submit_lock;
    PFN_NUMBER aperture_pfns[OSVGPU_APERTURE_PAGE_COUNT];
    stand_in_handles resource_handles;
    FAST_MUTEX escape_mutex;
    LIST_ENTRY gpuva_processes, gpuva_records;
    ULONG gpuva_handles, gpuva_spaces;
    ULONGLONG gpuva_maps, gpuva_unmaps;
    NTSTATUS gpuva_failure;
    ULONG gpuva_refused_function, gpuva_refused_result;
    ULONG compute_sequence;
} osvgpu_wddm_adapter;
typedef struct { ULONG vas_handle, object_stage; } osvgpu_wddm_compute_channel;
typedef struct osvgpu_wddm_process {
    HANDLE dxgk_process;
    osvgpu_wddm_adapter *adapter;
    LIST_ENTRY gpuva_link, gpuva_record_link;
    BOOLEAN gpuva_listed, gpuva_refused;
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    BOOLEAN nvumd_mapping_changing;
#endif
    osvgpu_gpuva_space gpuva;
    osvgpu_wddm_compute_channel virtual_channel;
    ULONG gpuva_virtual;
} osvgpu_wddm_process;

static osvgpu_wddm_adapter adapter;
static DECLSPEC_ALIGN(4096) UCHAR message[4096];
static unsigned mutex_held, spin_held;

static void take_mutex(PFAST_MUTEX mutex)
{
    CHECK(mutex == &adapter.escape_mutex && !mutex_held && !spin_held);
    mutex_held = 1;
}
static void drop_mutex(PFAST_MUTEX mutex)
{
    CHECK(mutex == &adapter.escape_mutex && mutex_held == 1);
    mutex_held = 0;
}
#undef ExAcquireFastMutex
#undef ExReleaseFastMutex
#define ExAcquireFastMutex(mutex) take_mutex(mutex)
#define ExReleaseFastMutex(mutex) drop_mutex(mutex)
/* wddm.c's release, which also writes a waiting failure record
 * (tests/host/test_wddm_rpc_failure.c runs that). */
#define osvgpu_wddm_escape_unlock(adapter) \
    ExReleaseFastMutex(&(adapter)->escape_mutex)
/* SubmitCommandVirtual reads a record under graphics_submit_lock, so each time
 * it is taken stands for one wait for such a reader. */
static unsigned reader_waits;
static const void *submit_lock; /* the stand-in adapter's */
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock, irql) \
    do { CHECK(!spin_held++); *(irql) = PASSIVE_LEVEL; \
         reader_waits += (const void *)(lock) == submit_lock; } while (0)
#define KeReleaseSpinLock(lock, irql) \
    do { CHECK(spin_held-- == 1); (void)(irql); } while (0)

static unsigned pool_live, pool_drops;
static osvgpu_gpuva_region pool[8];
static BOOLEAN pool_used[8];
static PVOID take_pool(ULONG64 flags, SIZE_T bytes, ULONG tag)
{
    CHECK(flags == POOL_FLAG_NON_PAGED && tag == OSVGPU_WDDM_TAG &&
          bytes == sizeof(pool[0]));
    for (ULONG i = 0; i < RTL_NUMBER_OF(pool); ++i)
        if (!pool_used[i]) {
            pool_used[i] = TRUE;
            ++pool_live;
            RtlZeroMemory(&pool[i], sizeof(pool[i]));
            return &pool[i];
        }
    return NULL;
}
static void drop_pool(PVOID memory, ULONG tag)
{
    const ULONG i = (ULONG)((osvgpu_gpuva_region *)memory - pool);
    CHECK(tag == OSVGPU_WDDM_TAG && i < RTL_NUMBER_OF(pool) && pool_used[i]);
    /* A region is freed only after waiting for a reader. */
    CHECK(reader_waits > pool_drops++);
    RtlFillMemory(&pool[i], sizeof(pool[i]), 0xa5);
    pool_used[i] = FALSE;
    --pool_live;
}
#undef ExAllocatePool2
#define ExAllocatePool2 take_pool
#define ExFreePoolWithTag drop_pool

/* The registry traces, as last written. */
static struct { const wchar_t *name; ULONGLONG value; } traces[32];
static ULONG trace_count;
static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG value)
{
    /* osvgpu_wddm_record_value drops a write above PASSIVE_LEVEL, which a
     * fast mutex and a spin lock both are. */
    CHECK(!mutex_held && !spin_held);
    for (ULONG i = 0; i < trace_count; ++i)
        if (!wcscmp(traces[i].name, name)) {
            traces[i].value = value;
            return;
        }
    CHECK(trace_count < RTL_NUMBER_OF(traces));
    traces[trace_count].name = name;
    traces[trace_count++].value = value;
}
static BOOLEAN traced(const wchar_t *name, ULONGLONG value)
{
    for (ULONG i = 0; i < trace_count; ++i)
        if (!wcscmp(traces[i].name, name))
            return traces[i].value == value;
    return FALSE;
}
static BOOLEAN absent(const wchar_t *name)
{
    for (ULONG i = 0; i < trace_count; ++i)
        if (!wcscmp(traces[i].name, name))
            return FALSE;
    return TRUE;
}

static struct {
    ULONG function;
    ULONG parent, object, other; /* handles */
    ULONGLONG address, bytes, frame;
} sent[64];
static ULONG sent_count;
static ULONG refuse_function; /* the host refuses this one, once */
static BOOLEAN wrong_address; /* the host places a mapping elsewhere */
static BOOLEAN lost_reply;    /* the reply never comes (wddm.c's fail: path) */
static ULONG refuse_class;    /* the host refuses an object of this class, once */

#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
/* Set only while testing a leaf teardown. Both wire calls must run inside
 * the mapping-change interval checked by submit admission and queue start. */
static const BOOLEAN *watched_mapping_change;
#endif

static ULONG word(ULONG at)
{
    return *(const ULONG *)(message + OSVGPU_RPC_HEADER_BYTES + at);
}
static ULONGLONG quad(ULONG at)
{
    return *(const ULONGLONG *)(message + OSVGPU_RPC_HEADER_BYTES + at);
}

static ULONG osvgpu_wddm_next_rpc_sequence(osvgpu_wddm_adapter *a)
{
    static ULONG sequence;
    CHECK(a == &adapter && mutex_held);
    return ++sequence;
}

static NTSTATUS osvgpu_wddm_rpc_exchange(osvgpu_wddm_adapter *a,
    ULONG function, ULONG length, ULONG sequence)
{
    CHECK(a == &adapter && mutex_held && !spin_held && length && sequence);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    if (watched_mapping_change)
        CHECK(*watched_mapping_change);
#endif
    CHECK(message[12] == (UCHAR)function && sent_count < RTL_NUMBER_OF(sent));
    sent[sent_count].function = function;
    if (function == OSVGPU_FN_ALLOC_OBJECT) {
        sent[sent_count].parent = word(0x04);
        sent[sent_count].object = word(0x08);
        sent[sent_count].other = word(0x0c); /* class */
        if (word(0x0c) == OSVGPU_FERMI_VASPACE_A)
            sent[sent_count].address = quad(0x30); /* the space's base */
        else
            sent[sent_count].frame = word(0x28); /* the space it covers */
        if (refuse_class == word(0x0c)) {
            refuse_class = 0;
            refuse_function = OSVGPU_FN_ALLOC_OBJECT;
        }
    } else if (function == OSVGPU_FN_ALLOC_VIRTMEM) {
        sent[sent_count].parent = word(0x08); /* address space */
        sent[sent_count].object = word(0x0c);
        sent[sent_count].bytes = quad(0x30);
        sent[sent_count].address = quad(0x40);
    } else if (function == OSVGPU_FN_ALLOC_MEMORY) {
        sent[sent_count].object = word(0x08);
        sent[sent_count].bytes = quad(0x20);
        sent[sent_count].frame =
            *(const ULONGLONG *)(message + OSVGPU_ALLOC_MEMORY_MESSAGE);
    } else if (function == OSVGPU_FN_MAP_MEMORY_DMA) {
        sent[sent_count].parent = word(0x08); /* what it is mapped through */
        sent[sent_count].object = word(0x0c);
        sent[sent_count].bytes = quad(0x18);
        sent[sent_count].address = quad(0x28);
        if (wrong_address)
            *(ULONGLONG *)(message + OSVGPU_RPC_HEADER_BYTES + 0x28) += 0x10000;
    } else {
        CHECK(function == OSVGPU_FN_UNMAP_MEMORY_DMA);
        sent[sent_count].parent = word(0x08);
        sent[sent_count].object = word(0x0c);
        sent[sent_count].address = quad(0x18);
    }
    ++sent_count;
    if (lost_reply && function == OSVGPU_FN_MAP_MEMORY_DMA) {
        lost_reply = FALSE;
        adapter.rpc_poisoned = TRUE;
        return STATUS_DEVICE_PROTOCOL_ERROR;
    }
    if (refuse_function == function) {
        refuse_function = 0;
        ((ULONG *)message)[4] = 0x56; /* the reply header's result */
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_free_rm_object(osvgpu_wddm_adapter *a,
    ULONG parent, ULONG handle)
{
    CHECK(a == &adapter && mutex_held && parent == 0xc1d10001u && handle &&
          sent_count < RTL_NUMBER_OF(sent));
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    if (watched_mapping_change)
        CHECK(*watched_mapping_change);
#endif
    if (a->rpc_poisoned || a->message_page == NULL)
        return STATUS_DEVICE_NOT_READY;
    sent[sent_count].function = OSVGPU_FN_FREE;
    sent[sent_count++].object = handle;
    if (refuse_function == OSVGPU_FN_FREE) {
        refuse_function = 0;
        ((ULONG *)message)[4] = 0x57;
        return STATUS_UNSUCCESSFUL;
    }
    return STATUS_SUCCESS;
}

static ULONG osvgpu_wddm_compute_handle(osvgpu_wddm_adapter *a)
{
    return OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | ++a->compute_sequence;
}

/* This mapping fixture issues monotonic IDs. The churn replay drives the
 * real reusable allocator and verifies its live bitmap after each session. */
static void osvgpu_wddm_put_compute_handle(osvgpu_wddm_adapter *a, ULONG handle)
{
    CHECK(a == &adapter && mutex_held);
    CHECK((handle & 0xffff0000u) == OSVGPU_COMPUTE_PROCESS_HANDLE_BASE);
    CHECK((handle & 0xffffu) && (handle & 0xffffu) <= a->compute_sequence);
}

static ULONG osvgpu_wddm_reserve_resource_handle(stand_in_handles *handles)
{
    for (ULONG i = 1; i < RTL_NUMBER_OF(handles->used); ++i)
        if (!handles->used[i]) {
            handles->used[i] = TRUE;
            return 0x100u + i;
        }
    return 0;
}
static VOID osvgpu_wddm_release_resource_handle(stand_in_handles *handles,
    ULONG suffix)
{
    CHECK(suffix > 0x100u &&
          suffix < 0x100u + RTL_NUMBER_OF(handles->used) &&
          handles->used[suffix - 0x100u]);
    handles->used[suffix - 0x100u] = FALSE;
}
static ULONG held_suffixes(void)
{
    ULONG held = 0;
    for (ULONG i = 0; i < RTL_NUMBER_OF(adapter.resource_handles.used); ++i)
        held += adapter.resource_handles.used[i];
    return held;
}

#include "../src/kmd/osvgpu_wddm_gpuva_host.inc"

static osvgpu_wddm_process paging, first, second, third;
static DXGK_PTE entries[16];

static DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE leaf(HANDLE process,
    ULONGLONG address, UINT count)
{
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update;
    RtlZeroMemory(&update, sizeof(update));
    update.hProcess = process;
    update.FirstPteVirtualAddress = address;
    update.pPageTableEntries = entries;
    update.StartIndex = (UINT)(address >> 12) & 511u;
    update.NumPageTableEntries = count;
    return update;
}
static void send(const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    sent_count = trace_count = 0;
    osvgpu_wddm_gpuva_leaf(&adapter, update);
    CHECK(!mutex_held && !spin_held);
}
static void map(osvgpu_wddm_process *process, ULONGLONG address,
    ULONGLONG frame, UINT count)
{
    RtlZeroMemory(entries, sizeof(entries));
    for (UINT i = 0; i < count; ++i) {
        entries[i].Valid = 1;
        entries[i].PageAddress = frame + i;
    }
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update =
        leaf((HANDLE)process, address, count);
    send(&update);
}
static NTSTATUS close_space(osvgpu_wddm_process *process)
{
    sent_count = trace_count = 0;
    take_mutex(&adapter.escape_mutex);
    const NTSTATUS status = osvgpu_wddm_gpuva_close(process);
    drop_mutex(&adapter.escape_mutex);
    return status;
}
static void new_process(osvgpu_wddm_process *process, ULONG_PTR dxgk)
{
    RtlZeroMemory(process, sizeof(*process));
    process->adapter = &adapter;
    process->dxgk_process = (HANDLE)dxgk;
}
static void fresh(void)
{
    RtlZeroMemory(&adapter, sizeof(adapter));
    submit_lock = &adapter.graphics_submit_lock;
    RtlZeroMemory(pool_used, sizeof(pool_used));
    pool_live = 0;
    adapter.message_page = message;
    InitializeListHead(&adapter.gpuva_processes);
    InitializeListHead(&adapter.gpuva_records);
    for (ULONG i = 0; i < OSVGPU_APERTURE_PAGE_COUNT; ++i)
        adapter.aperture_pfns[i] = 0x7000 + i;
    new_process(&paging, 0x51);
    new_process(&first, 0x61);
    new_process(&second, 0x71);
    new_process(&third, 0x81);
    /* CreateProcess lists every process but the paging one. */
    osvgpu_wddm_gpuva_list(&adapter, &first);
    osvgpu_wddm_gpuva_list(&adapter, &second);
    osvgpu_wddm_gpuva_list(&adapter, &third);
    CHECK(!mutex_held);
}

static void check_routing(void)
{
    fresh();
    /* An unlisted process (the paging one, by either handle), no handle, and
     * an update that maps nothing ask the host for nothing. */
    map(&paging, 0x200000, 0x1234, 4);
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update =
        leaf(paging.dxgk_process, 0x200000, 4);
    send(&update);
    update.hProcess = NULL;
    send(&update);
    CHECK(!sent_count && !trace_count);
    map(&first, 0x200000, 0, 0);
    update = leaf((HANDLE)&first, 0x200000, 4);
    RtlZeroMemory(entries, sizeof(entries));
    send(&update);
    CHECK(!sent_count && !trace_count && !first.virtual_channel.object_stage);

    /* The first mapping: an address space whose base is 64 KiB, its virtual
     * memory object, an object over the frames and one map through the former.
     * Every trace is written after the mutex. */
    map(&first, 0x201000, 0x1234, 4);
    CHECK(sent_count == 4);
    const ULONG vas = sent[0].object;
    CHECK(sent[0].function == OSVGPU_FN_ALLOC_OBJECT &&
          sent[0].other == OSVGPU_FERMI_VASPACE_A &&
          sent[0].address == OSVGPU_VAS_BASE_64K &&
          (vas & 0xffff0000u) == OSVGPU_COMPUTE_PROCESS_HANDLE_BASE);
    /* It is the first object of the process's virtual channel. */
    CHECK(first.virtual_channel.vas_handle == vas &&
          first.virtual_channel.object_stage == 1);
    CHECK(sent[1].function == OSVGPU_FN_ALLOC_OBJECT &&
          sent[1].other == OSVGPU_NV01_MEMORY_VIRTUAL && sent[1].frame == vas &&
          sent[1].object == first.gpuva_virtual &&
          (sent[1].object & 0xffff0000u) == OSVGPU_COMPUTE_PROCESS_HANDLE_BASE);
    CHECK(sent[2].function == OSVGPU_FN_ALLOC_MEMORY &&
          (sent[2].object & 0xffff0000u) == 0xc1d30000u &&
          sent[2].bytes == 0x4000 && sent[2].frame == 0x1234);
    CHECK(sent[3].function == OSVGPU_FN_MAP_MEMORY_DMA &&
          sent[3].parent == sent[1].object &&
          sent[3].object == sent[2].object &&
          sent[3].address == 0x201000 && sent[3].bytes == 0x4000);
    CHECK(traced(L"GpuVaSpaceStatusTrace", 0) &&
          traced(L"GpuVaMapCountTrace", 1) &&
          traced(L"GpuVaUnmapCountTrace", 0) &&
          traced(L"GpuVaStatusTrace", 0) &&
          traced(L"GpuVaAddressTrace", 0x201000) &&
          traced(L"GpuVaStartIndexTrace", 1) &&
          traced(L"GpuVaEntriesTrace", 4) &&
          traced(L"GpuVaFirstPteFlagsTrace", entries[0].Flags) &&
          traced(L"GpuVaFirstPtePageTrace", 0x1234));
    /* A new space clears what an earlier boot may have left behind. */
    CHECK(traced(L"GpuVaRefusedFunctionTrace", 0) &&
          traced(L"GpuVaHostResultTrace", 0));
    CHECK(held_suffixes() == 1 && pool_live == 1 && adapter.gpuva_handles == 1);

    /* A second process gets a space of its own, with the same address free in
     * it, also when VidMm names it by its DxgKrnl handle. */
    map(&second, 0x201000, 0x5678, 4);
    CHECK(sent_count == 4 && sent[0].other == OSVGPU_FERMI_VASPACE_A &&
          sent[0].object != vas && sent[1].other == OSVGPU_NV01_MEMORY_VIRTUAL &&
          sent[1].frame == sent[0].object &&
          sent[1].object != first.gpuva_virtual && sent[2].frame == 0x5678);
    CHECK(second.virtual_channel.vas_handle == sent[0].object &&
          adapter.gpuva_spaces == 2 && traced(L"GpuVaMapCountTrace", 2) &&
          absent(L"GpuVaAddressTrace"));
    update = leaf(second.dxgk_process, 0x210000, 4);
    send(&update);
    CHECK(sent_count == 2 && second.gpuva.runs == 2 && first.gpuva.runs == 1);
    CHECK(osvgpu_gpuva_is_mapped(&first.gpuva, 0x201000, 0x4000) &&
          !osvgpu_gpuva_is_mapped(&first.gpuva, 0x210000, 0x1000) &&
          osvgpu_gpuva_is_mapped(&second.gpuva, 0x210000, 0x4000));

    /* An aperture entry is resolved to the page mapped there. */
    RtlZeroMemory(entries, sizeof(entries));
    entries[0].Valid = 1;
    entries[0].Segment = OSVGPU_APERTURE_SEGMENT_ID;
    entries[0].PageAddress = 5;
    update = leaf((HANDLE)&first, 0x210000, 1);
    send(&update);
    CHECK(sent_count == 2 && sent[0].function == OSVGPU_FN_ALLOC_MEMORY &&
          sent[0].frame == 0x7005 && sent[1].address == 0x210000);

    /* After DestroyProcess no update is the process's. */
    take_mutex(&adapter.escape_mutex);
    osvgpu_wddm_gpuva_unlist(&first);
    osvgpu_wddm_gpuva_unlist(&first); /* twice does no harm */
    drop_mutex(&adapter.escape_mutex);
    map(&first, 0x220000, 0x9000, 1);
    CHECK(!sent_count && !trace_count);

    /* Its space is emptied when it is released; the other's is untouched. */
    const ULONG held = held_suffixes();
    CHECK(close_space(&first) == STATUS_SUCCESS);
    CHECK(sent_count == 5 && sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[0].address == 0x201000);
    CHECK(held_suffixes() == held - 2 && pool_live == 1 &&
          second.gpuva.runs == 2 && adapter.gpuva_handles == 2);
    CHECK(close_space(&second) == STATUS_SUCCESS && !held_suffixes() &&
          !pool_live && !adapter.gpuva_handles &&
          adapter.gpuva_unmaps == adapter.gpuva_maps);
    CHECK(close_space(&third) == STATUS_SUCCESS && !sent_count);
}

/* VidMm's first mapping is at 64 KiB. Every span of a space is mapped through
 * its one virtual memory object, which only the space's close frees. */
static void check_low_pages(void)
{
    fresh();
    map(&first, 0x10000, 0x100, 2);
    CHECK(sent_count == 4 && sent[3].function == OSVGPU_FN_MAP_MEMORY_DMA &&
          sent[3].address == 0x10000 && sent[3].parent == first.gpuva_virtual &&
          traced(L"GpuVaStatusTrace", 0) && traced(L"GpuVaMapCountTrace", 1) &&
          traced(L"GpuVaAddressTrace", 0x10000));
    map(&first, 0x400000, 0x200, 1);
    CHECK(sent_count == 2 && sent[1].parent == first.gpuva_virtual);
    /* The last page of a span goes: its object is freed, the virtual memory
     * object stays for the next. */
    RtlZeroMemory(entries, sizeof(entries));
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE gone =
        leaf((HANDLE)&first, 0x400000, 1);
    send(&gone);
    CHECK(sent_count == 2 && sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[0].parent == first.gpuva_virtual &&
          sent[1].function == OSVGPU_FN_FREE &&
          sent[1].object != first.gpuva_virtual && first.gpuva_virtual);
    const ULONG range = first.gpuva_virtual;
    CHECK(close_space(&first) == STATUS_SUCCESS && sent_count == 3 &&
          sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[2].function == OSVGPU_FN_FREE && sent[2].object == range &&
          !first.gpuva_virtual && !held_suffixes() && !pool_live);

    /* A host that refuses the virtual memory object fails the space. */
    fresh();
    refuse_class = OSVGPU_NV01_MEMORY_VIRTUAL;
    map(&first, 0x10000, 0x100, 1);
    CHECK(sent_count == 2 && first.gpuva.failure == STATUS_UNSUCCESSFUL &&
          !first.gpuva_virtual && !held_suffixes() && !pool_live &&
          traced(L"GpuVaStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_ALLOC_OBJECT));
    CHECK(close_space(&first) == STATUS_SUCCESS && !sent_count);

    /* A refused free of the object keeps it, and the close says so. */
    fresh();
    map(&first, 0x10000, 0x100, 1);
    RtlZeroMemory(entries, sizeof(entries));
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE empty =
        leaf((HANDLE)&first, 0x10000, 1);
    send(&empty);
    refuse_function = OSVGPU_FN_FREE;
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && sent_count == 1 &&
          first.gpuva_virtual);

    /* An unmap refused while the close destroys the space: the object is not
     * freed under the mapping and its handle is kept (card #223). */
    fresh();
    map(&first, 0x10000, 0x100, 1);
    const ULONG kept = first.gpuva_virtual;
    refuse_function = OSVGPU_FN_UNMAP_MEMORY_DMA;
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && sent_count == 1 &&
          sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[0].parent == kept && first.gpuva_virtual == kept);
    /* The failed destroy dropped its records, so a retried close has nothing
     * to unmap. The mapping is still on the host: the object stays, and each
     * retry fails as the first close did (card #247). */
    for (ULONG retry = 0; retry < 2; ++retry)
        CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && !sent_count &&
              first.gpuva_virtual == kept && held_suffixes() == 1);

    /* The same when the destroy is the one a failed update makes: the unmap
     * is refused there, and the process's close, the first, must not free the
     * object (card #247). The update fails without a host call of its own. */
    fresh();
    map(&first, 0x10000, 0x100, 1);
    const ULONG under = first.gpuva_virtual;
    RtlZeroMemory(entries, sizeof(entries));
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE large =
        leaf((HANDLE)&first, 0x10000, 1);
    large.Flags.Use64KBPages = 1;
    refuse_function = OSVGPU_FN_UNMAP_MEMORY_DMA;
    send(&large);
    CHECK(sent_count == 1 && sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          !refuse_function && first.gpuva.failure == STATUS_NOT_SUPPORTED);
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && !sent_count &&
          first.gpuva_virtual == under && held_suffixes() == 1);
    CHECK(IsListEmpty(&first.gpuva_record_link));

    /* A refused free of a run's memory object, after its unmap, with another
     * run still mapped: the object stays on a retry too. */
    fresh();
    map(&first, 0x10000, 0x100, 1);
    map(&first, 0x20000, 0x200, 1);
    const ULONG other = first.gpuva_virtual;
    refuse_function = OSVGPU_FN_FREE;
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && sent_count == 2 &&
          sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[1].function == OSVGPU_FN_FREE && sent[1].object != other);
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && !sent_count &&
          first.gpuva_virtual == other);

    /* With that run the only one, nothing is left mapped, and a retried close
     * frees the virtual memory object. The refused memory object stays. */
    fresh();
    map(&first, 0x10000, 0x100, 1);
    const ULONG alone = first.gpuva_virtual;
    refuse_function = OSVGPU_FN_FREE;
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && sent_count == 2 &&
          sent[1].object != alone && first.gpuva_virtual == alone);
    CHECK(close_space(&first) == STATUS_SUCCESS && sent_count == 1 &&
          sent[0].function == OSVGPU_FN_FREE && sent[0].object == alone &&
          !first.gpuva_virtual && held_suffixes() == 1);
}

/* A space the host no longer follows drops everything it holds: VidMm may give
 * the pages to someone else. The other spaces go on. */
static void check_failures(void)
{
    fresh();
    map(&first, 0x200000, 0x100, 4);
    map(&second, 0x200000, 0x200, 4);
    refuse_function = OSVGPU_FN_MAP_MEMORY_DMA;
    map(&second, 0x400000, 0x300, 1);
    /* Register, the refused map, the object freed again; then the earlier
     * mapping is dropped. The new span needs no call of its own. */
    CHECK(sent[1].function == OSVGPU_FN_MAP_MEMORY_DMA &&
          sent[2].function == OSVGPU_FN_FREE && sent_count == 5);
    ULONG unmapped = 0;
    for (ULONG i = 3; i < sent_count; ++i)
        if (sent[i].function == OSVGPU_FN_UNMAP_MEMORY_DMA) {
            CHECK(sent[i].address == 0x200000);
            ++unmapped;
        }
    CHECK(unmapped == 1 && held_suffixes() == 1 && pool_live == 1);
    CHECK(second.gpuva.failure == STATUS_UNSUCCESSFUL &&
          !second.gpuva.regions &&
          !osvgpu_gpuva_is_mapped(&second.gpuva, 0x200000, 0x1000));
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          traced(L"GpuVaAddressTrace", 0x400000) &&
          traced(L"GpuVaUnmapCountTrace", 1));
    /* Which call the host refused, and what it answered. */
    CHECK(traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_MAP_MEMORY_DMA) &&
          traced(L"GpuVaHostResultTrace", 0x56));
    map(&second, 0x600000, 0x400, 1); /* a failed space asks for nothing */
    CHECK(!sent_count && !trace_count);
    /* The first failure stays in the trace while others still map. */
    map(&first, 0x210000, 0x500, 1);
    CHECK(sent_count == 2 &&
          traced(L"GpuVaStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          absent(L"GpuVaAddressTrace"));

    /* A refused address space is asked for once, so it costs one handle. */
    fresh();
    refuse_function = OSVGPU_FN_ALLOC_OBJECT;
    map(&third, 0x200000, 0x100, 1);
    CHECK(sent_count == 1 && third.gpuva_refused &&
          !third.virtual_channel.object_stage &&
          !third.virtual_channel.vas_handle && !third.gpuva.ops &&
          traced(L"GpuVaSpaceStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          absent(L"GpuVaStatusTrace"));
    CHECK(traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_ALLOC_OBJECT) &&
          traced(L"GpuVaHostResultTrace", 0x56));
    const ULONG handles = adapter.compute_sequence;
    map(&third, 0x200000, 0x100, 1);
    map(&third, 0x400000, 0x200, 1);
    CHECK(!sent_count && !trace_count && adapter.compute_sequence == handles);

    /* A mapping the host places elsewhere is refused, and its memory object
     * freed. That the free takes the mapping with it is the stand-in's
     * assumption, not shown on any host. */
    fresh();
    wrong_address = TRUE;
    map(&first, 0x200000, 0x100, 1);
    wrong_address = FALSE;
    CHECK(sent_count == 5 && sent[3].function == OSVGPU_FN_MAP_MEMORY_DMA &&
          sent[4].function == OSVGPU_FN_FREE &&
          sent[4].object == sent[2].object);
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_DEVICE_PROTOCOL_ERROR) &&
          !held_suffixes() && !pool_live && !adapter.gpuva_handles);

    /* What cannot be recorded can never be unmapped, so the close keeps the
     * virtual memory object, as for a run left mapped (card #274). */
    const ULONG stray = first.gpuva_virtual;
    CHECK(first.gpuva.failure == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(close_space(&first) == STATUS_DEVICE_PROTOCOL_ERROR && !sent_count &&
          first.gpuva_virtual == stray);
    for (ULONG retry = 0; retry < 2; ++retry)
        CHECK(close_space(&first) == STATUS_DEVICE_PROTOCOL_ERROR &&
              !sent_count && first.gpuva_virtual == stray);

    /* A lost reply on the map gives the same refusal: the answer cannot be
     * told apart from a changed address (card #274). */
    fresh();
    lost_reply = TRUE;
    map(&first, 0x200000, 0x100, 1);
    /* The channel is poisoned, so the run's memory object cannot be freed
     * either: it stays, like the kept objects of card #247. */
    CHECK(adapter.rpc_poisoned && sent_count == 4 &&
          sent[3].function == OSVGPU_FN_MAP_MEMORY_DMA &&
          adapter.gpuva_handles == 1 && held_suffixes() == 1);
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_DEVICE_PROTOCOL_ERROR));
    const ULONG astray = first.gpuva_virtual;
    CHECK(first.gpuva.failure == STATUS_DEVICE_PROTOCOL_ERROR);
    CHECK(close_space(&first) == STATUS_DEVICE_PROTOCOL_ERROR && !sent_count &&
          first.gpuva_virtual == astray);
    for (ULONG retry = 0; retry < 2; ++retry)
        CHECK(close_space(&first) == STATUS_DEVICE_PROTOCOL_ERROR &&
              !sent_count && first.gpuva_virtual == astray);

    /* An aperture page outside the segment is refused before any mapping. */
    fresh();
    RtlZeroMemory(entries, sizeof(entries));
    entries[0].Valid = 1;
    entries[0].Segment = OSVGPU_APERTURE_SEGMENT_ID;
    entries[0].PageAddress = OSVGPU_APERTURE_PAGE_COUNT;
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update =
        leaf((HANDLE)&first, 0x200000, 1);
    send(&update);
    CHECK(sent_count == 1 &&
          traced(L"GpuVaStatusTrace", (ULONG)STATUS_NOT_SUPPORTED) &&
          traced(L"GpuVaFirstPtePageTrace", OSVGPU_APERTURE_PAGE_COUNT) &&
          !pool_live && !held_suffixes());

    /* 64 KiB entries are not claimed, so an update with them fails the space
     * and drops what it held. */
    fresh();
    map(&first, 0x200000, 0x100, 4);
    update = leaf((HANDLE)&first, 0x210000, 1);
    update.Flags.Use64KBPages = 1;
    send(&update);
    CHECK(first.gpuva.failure == STATUS_NOT_SUPPORTED && sent_count == 2 &&
          sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          !held_suffixes() && !pool_live);

    /* All spaces together stop at the handle budget; a space that reaches it
     * gives back what it holds. */
    fresh();
    for (ULONG i = 0; i < 6; ++i)
        map(&first, 0x200000 + i * 0x10000, 0x100 + i * 16, 1);
    map(&first, 0x260000, 0x200, 1);
    map(&first, 0x270000, 0x300, 1);
    CHECK(NT_SUCCESS(first.gpuva.failure) && adapter.gpuva_handles == 8);
    /* The space and its virtual memory object are asked for; the memory object
     * for the pages is over the budget. */
    map(&second, 0x200000, 0x900, 1);
    CHECK(second.gpuva.failure == STATUS_INSUFFICIENT_RESOURCES &&
          sent_count == 2 && adapter.gpuva_handles == 8 &&
          held_suffixes() == 8);
    map(&first, 0x280000, 0x400, 1);
    CHECK(first.gpuva.failure == STATUS_INSUFFICIENT_RESOURCES &&
          !adapter.gpuva_handles && !held_suffixes() && !pool_live);
    map(&third, 0x200000, 0xa00, 1);
    CHECK(NT_SUCCESS(third.gpuva.failure) && adapter.gpuva_handles == 1);
}

/* A dense leaf teardown sends one UNMAP and one FREE per registered run.
 * Count at the transport boundary; the shared reservation release is local. */
static void check_free_messages(UINT pages)
{
    const ULONGLONG base = 0x200000;
    const UINT unit = OSVGPU_GPUVA_UNIT_PAGES;
    ULONG messages = 0;
    fresh();
    handle_budget = 256;
    for (UINT i = 0; i < pages; i += unit)
        map(&first, base + i * 0x1000ull, 0x100 + i, unit);
    CHECK(first.gpuva.runs == pages / unit);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    watched_mapping_change = &first.nvumd_mapping_changing;
#endif
    RtlZeroMemory(entries, sizeof(entries));
    for (UINT i = 0; i < pages; i += OSVGPU_GPUVA_REGION_PAGES) {
        UINT count = pages - i;
        if (count > OSVGPU_GPUVA_REGION_PAGES)
            count = OSVGPU_GPUVA_REGION_PAGES;
        DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE clear =
            leaf((HANDLE)&first, base + i * 0x1000ull, count);
        clear.Flags.Repeat = 1;
        send(&clear);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
        CHECK(!first.nvumd_mapping_changing);
#endif
        CHECK(sent_count == 2 * count / unit);
        for (ULONG j = 0; j < sent_count; j += 2) {
            CHECK(sent[j].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
                  sent[j + 1].function == OSVGPU_FN_FREE &&
                  sent[j].object == sent[j + 1].object &&
                  sent[j].address == base + (i + j / 2 * unit) * 0x1000ull);
        }
        messages += sent_count;
        send(&clear);
        CHECK(sent_count == 0);
    }
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    watched_mapping_change = NULL;
#endif
    CHECK(messages == 2 * pages / unit && !first.gpuva.runs &&
          !pool_live && !held_suffixes());
    CHECK(close_space(&first) == STATUS_SUCCESS);
    handle_budget = 8;
}

static void check_refused_frees(void)
{
    /* A free the host refuses during an update is recorded as one. */
    fresh();
    map(&first, 0x200000, 0x100, 16);
    CHECK(sent_count == 4 && traced(L"GpuVaStatusTrace", 0));
    RtlZeroMemory(entries, sizeof(entries));
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update =
        leaf((HANDLE)&first, 0x200000, 16);
    update.Flags.Repeat = 1;
    refuse_function = OSVGPU_FN_FREE; /* the invalidated run's memory object */
    send(&update);
    /* The unmap and the refused free; the rest of the space is then dropped. */
    CHECK(sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[1].function == OSVGPU_FN_FREE && sent_count == 2 &&
          !refuse_function);
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_FREE) &&
          traced(L"GpuVaHostResultTrace", 0x57));

    /* One refused while a space is closed is kept for the teardown's trace,
     * and a later refusal does not replace the first. */
    fresh();
    map(&first, 0x200000, 0x100, 4);
    refuse_function = OSVGPU_FN_FREE;
    CHECK(close_space(&first) == STATUS_UNSUCCESSFUL && !refuse_function &&
          adapter.gpuva_refused_function == OSVGPU_FN_FREE &&
          adapter.gpuva_refused_result == 0x57 && !pool_live);
    refuse_function = OSVGPU_FN_MAP_MEMORY_DMA;
    map(&second, 0x200000, 0x200, 1);
    CHECK(traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_FREE) &&
          traced(L"GpuVaHostResultTrace", 0x57));
}

static void check_lost_channel(void)
{
    /* A stopping device forgets every record without a host call. */
    fresh();
    map(&first, 0x200000, 0x100, 4);
    map(&second, 0x200000, 0x200, 4);
    CHECK(pool_live == 2);
    sent_count = 0;
    osvgpu_wddm_gpuva_forget(&adapter);
    CHECK(!sent_count && !pool_live && !adapter.gpuva_handles &&
          !first.gpuva_virtual && !second.gpuva_virtual &&
          !NT_SUCCESS(first.gpuva.failure) &&
          !osvgpu_gpuva_is_mapped(&second.gpuva, 0x200000, 0x1000));
    map(&first, 0x400000, 0x300, 1);
    CHECK(!sent_count);

    /* A process that has had DestroyProcess while a device still holds it is
     * not followed, and Stop forgets its record too: its teardown, which comes
     * after, calls the host for nothing the record held. */
    fresh();
    map(&first, 0x200000, 0x100, 4);
    map(&second, 0x200000, 0x200, 4);
    take_mutex(&adapter.escape_mutex);
    osvgpu_wddm_gpuva_unlist(&second);
    drop_mutex(&adapter.escape_mutex);
    sent_count = 0;
    osvgpu_wddm_gpuva_forget(&adapter);
    CHECK(!sent_count && !pool_live &&
          !NT_SUCCESS(second.gpuva.failure) &&
          !osvgpu_gpuva_is_mapped(&second.gpuva, 0x200000, 0x1000));
    CHECK(close_space(&second) == STATUS_SUCCESS && !sent_count);

    /* A closed record is no longer among them, so its process may be freed.
     * A retried teardown closes it again. */
    fresh();
    map(&first, 0x200000, 0x100, 4);
    map(&second, 0x200000, 0x200, 4);
    CHECK(close_space(&first) == STATUS_SUCCESS && sent_count);
    CHECK(close_space(&first) == STATUS_SUCCESS && !sent_count);
    CHECK(adapter.gpuva_records.Flink == &second.gpuva_record_link &&
          adapter.gpuva_records.Blink == &second.gpuva_record_link);
    CHECK(close_space(&second) == STATUS_SUCCESS && !pool_live);
    CHECK(IsListEmpty(&adapter.gpuva_records));

    /* After a lost reply nothing is written into the message page, which the
     * host may still read: not by an update, and not by a process's exit. */
    fresh();
    map(&first, 0x200000, 0x100, 4);
    adapter.rpc_poisoned = TRUE;
    static UCHAR kept[sizeof(message)];
    RtlFillMemory(message, sizeof(message), 0x5a);
    RtlCopyMemory(kept, message, sizeof(message));
    map(&first, 0x210000, 0x300, 1);
    CHECK(!sent_count && !trace_count);
    map(&second, 0x200000, 0x400, 1);
    CHECK(!sent_count && !second.virtual_channel.object_stage);
    CHECK(close_space(&first) == STATUS_DEVICE_NOT_READY && !sent_count &&
          !pool_live);
    CHECK(RtlCompareMemory(message, kept, sizeof(message)) ==
          sizeof(message));
}

void mainCRTStartup(void)
{
    check_free_messages(16);
    check_free_messages(4096);
    check_routing();
    check_low_pages();
    check_failures();
    check_refused_frees();
    check_lost_channel();
    puts("GPU VA miniport side: a space per process, host messages, aperture resolution, refusals that drop a space, the handle budget, a lost channel, and traces written outside the locks passed");
    ExitProcess(0);
}
