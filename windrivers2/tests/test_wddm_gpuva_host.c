/* SPDX-License-Identifier: MIT */
/* The miniport's side of the mapping layer (osvgpu_wddm_gpuva_host.inc) with
 * the real wire encoders. A stand-in adapter takes the place of wddm.c's, and a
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

typedef struct { ULONG next; BOOLEAN used[64]; } stand_in_handles;
typedef struct osvgpu_wddm_process { HANDLE dxgk_process; } osvgpu_wddm_process;
typedef struct osvgpu_wddm_adapter {
    BOOLEAN rpc_poisoned;
    PVOID message_page;
    KSPIN_LOCK aperture_lock;
    PFN_NUMBER aperture_pfns[OSVGPU_APERTURE_PAGE_COUNT];
    stand_in_handles resource_handles;
    FAST_MUTEX escape_mutex;
    osvgpu_gpuva_space gpuva;
    HANDLE gpuva_owner;
    HANDLE gpuva_system[2];
    ULONG gpuva_vas;
    ULONG gpuva_refused_function, gpuva_refused_result;
    ULONG compute_sequence;
} osvgpu_wddm_adapter;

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
#undef KeAcquireSpinLock
#undef KeReleaseSpinLock
#define KeAcquireSpinLock(lock, irql) \
    do { CHECK(!spin_held++); *(irql) = PASSIVE_LEVEL; } while (0)
#define KeReleaseSpinLock(lock, irql) \
    do { CHECK(spin_held-- == 1); (void)(irql); } while (0)

static unsigned pool_live;
static osvgpu_gpuva_region pool[4];
static BOOLEAN pool_used[4];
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
static BOOLEAN wrong_address; /* the host places a reservation elsewhere */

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
    CHECK(message[12] == (UCHAR)function && sent_count < RTL_NUMBER_OF(sent));
    sent[sent_count].function = function;
    if (function == OSVGPU_FN_ALLOC_OBJECT) {
        sent[sent_count].parent = word(0x04);
        sent[sent_count].object = word(0x08);
        sent[sent_count].other = word(0x0c); /* class */
    } else if (function == OSVGPU_FN_ALLOC_VIRTMEM) {
        sent[sent_count].parent = word(0x08); /* address space */
        sent[sent_count].object = word(0x0c);
        sent[sent_count].bytes = quad(0x30);
        sent[sent_count].address = quad(0x40);
        if (wrong_address)
            *(ULONGLONG *)(message + OSVGPU_RPC_HEADER_BYTES + 0x40) += 0x10000;
    } else if (function == OSVGPU_FN_ALLOC_MEMORY) {
        sent[sent_count].object = word(0x08);
        sent[sent_count].bytes = quad(0x20);
        sent[sent_count].frame =
            *(const ULONGLONG *)(message + OSVGPU_ALLOC_MEMORY_MESSAGE);
    } else if (function == OSVGPU_FN_MAP_MEMORY_DMA) {
        sent[sent_count].parent = word(0x08); /* the reservation */
        sent[sent_count].object = word(0x0c);
        sent[sent_count].bytes = quad(0x18);
        sent[sent_count].address = quad(0x28);
    } else {
        CHECK(function == OSVGPU_FN_UNMAP_MEMORY_DMA);
        sent[sent_count].parent = word(0x08);
        sent[sent_count].object = word(0x0c);
        sent[sent_count].address = quad(0x18);
    }
    ++sent_count;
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

static osvgpu_wddm_process paging = {(HANDLE)0x51}, first = {(HANDLE)0x61},
    second = {(HANDLE)0x71};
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
static void pages(UINT segment, ULONGLONG page, UINT count)
{
    RtlZeroMemory(entries, sizeof(entries));
    for (UINT i = 0; i < count; ++i) {
        entries[i].Valid = 1;
        entries[i].Segment = segment;
        entries[i].PageAddress = page + i;
    }
}
static void fresh(void)
{
    RtlZeroMemory(&adapter, sizeof(adapter));
    adapter.message_page = message;
    for (ULONG i = 0; i < OSVGPU_APERTURE_PAGE_COUNT; ++i)
        adapter.aperture_pfns[i] = 0x7000 + i;
    osvgpu_wddm_gpuva_system(&adapter, &paging);
}

void mainCRTStartup(void)
{
    fresh();
    CHECK(adapter.gpuva_system[0] == (HANDLE)&paging &&
          adapter.gpuva_system[1] == paging.dxgk_process && !mutex_held);

    /* The paging process, by either handle, and an update that maps nothing
     * ask the host for nothing. */
    pages(0, 0x1234, 4);
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update = leaf((HANDLE)&paging,
        0x200000, 4);
    send(&update);
    update = leaf(paging.dxgk_process, 0x200000, 4);
    send(&update);
    CHECK(!sent_count && !trace_count && !adapter.gpuva_owner);
    pages(0, 0, 0);
    update = leaf((HANDLE)&first, 0x200000, 4);
    send(&update);
    CHECK(!sent_count && !trace_count && !adapter.gpuva_owner);

    /* The first mapping: an address space, a reservation in it, an object over
     * the frames and one map. Every trace is written after the mutex. */
    pages(0, 0x1234, 4);
    update = leaf((HANDLE)&first, 0x201000, 4);
    send(&update);
    CHECK(sent_count == 4);
    const ULONG vas = sent[0].object;
    CHECK(sent[0].function == OSVGPU_FN_ALLOC_OBJECT &&
          sent[0].other == OSVGPU_FERMI_VASPACE_A &&
          (vas & 0xffff0000u) == OSVGPU_COMPUTE_PROCESS_HANDLE_BASE);
    CHECK(sent[1].function == OSVGPU_FN_ALLOC_VIRTMEM &&
          sent[1].parent == vas && sent[1].address == 0x200000 &&
          sent[1].bytes == 0x200000 &&
          (sent[1].object & 0xffff0000u) == 0xc1d90000u);
    CHECK(sent[2].function == OSVGPU_FN_ALLOC_MEMORY &&
          (sent[2].object & 0xffff0000u) == 0xc1d30000u &&
          sent[2].bytes == 0x4000 && sent[2].frame == 0x1234);
    CHECK(sent[3].function == OSVGPU_FN_MAP_MEMORY_DMA &&
          sent[3].parent == sent[1].object &&
          sent[3].object == sent[2].object &&
          sent[3].address == 0x201000 && sent[3].bytes == 0x4000);
    const ULONG reservation = sent[1].object, memory = sent[2].object;
    CHECK(traced(L"GpuVaSpaceStatusTrace", 0) &&
          traced(L"GpuVaMapCountTrace", 1) &&
          traced(L"GpuVaUnmapCountTrace", 0) &&
          traced(L"GpuVaStatusTrace", 0) &&
          traced(L"GpuVaAddressTrace", 0x201000) &&
          traced(L"GpuVaStartIndexTrace", 1) &&
          traced(L"GpuVaEntriesTrace", 4) &&
          traced(L"GpuVaFirstPteFlagsTrace", entries[0].Flags) &&
          traced(L"GpuVaFirstPtePageTrace", 0x1234));
    /* A new space clears what an earlier one may have left behind. */
    CHECK(traced(L"GpuVaRefusedFunctionTrace", 0) &&
          traced(L"GpuVaHostResultTrace", 0));
    CHECK(held_suffixes() == 2 && pool_live == 1);

    /* Another process is not followed. */
    update = leaf((HANDLE)&second, 0x400000, 4);
    send(&update);
    CHECK(!sent_count && !trace_count);

    /* An aperture entry is resolved to the page mapped there. */
    pages(OSVGPU_APERTURE_SEGMENT_ID, 5, 1);
    update = leaf((HANDLE)&first, 0x210000, 1);
    send(&update);
    CHECK(sent_count == 2 && sent[0].function == OSVGPU_FN_ALLOC_MEMORY &&
          sent[0].frame == 0x7005 && sent[1].address == 0x210000);
    CHECK(traced(L"GpuVaMapCountTrace", 2) && absent(L"GpuVaAddressTrace") &&
          absent(L"GpuVaSpaceStatusTrace"));

    /* The followed process goes: its mappings, its reservation and its space. */
    sent_count = trace_count = 0;
    osvgpu_wddm_gpuva_process_gone(&adapter, &second);
    CHECK(!sent_count && !trace_count && adapter.gpuva_owner);
    osvgpu_wddm_gpuva_process_gone(&adapter, &first);
    CHECK(sent_count == 6);
    CHECK(sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[0].parent == reservation && sent[0].object == memory &&
          sent[0].address == 0x201000);
    CHECK(sent[1].function == OSVGPU_FN_FREE && sent[1].object == memory);
    CHECK(sent[2].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[3].function == OSVGPU_FN_FREE);
    CHECK(sent[4].function == OSVGPU_FN_FREE && sent[4].object == reservation);
    CHECK(sent[5].function == OSVGPU_FN_FREE && sent[5].object == vas);
    CHECK(traced(L"GpuVaDestroyStatusTrace", 0) && !adapter.gpuva_owner &&
          !adapter.gpuva_vas && !held_suffixes() && !pool_live);

    /* A refused address space leaves nobody followed, and is recorded. */
    refuse_function = OSVGPU_FN_ALLOC_OBJECT;
    pages(0, 0x1234, 1);
    update = leaf((HANDLE)&second, 0x200000, 1);
    send(&update);
    CHECK(sent_count == 1 && !adapter.gpuva_owner &&
          traced(L"GpuVaSpaceStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          absent(L"GpuVaStatusTrace"));
    CHECK(traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_ALLOC_OBJECT) &&
          traced(L"GpuVaHostResultTrace", 0x56));

    /* A refused map is recorded with what the update was given. */
    fresh();
    refuse_function = OSVGPU_FN_MAP_MEMORY_DMA;
    send(&update);
    CHECK(sent_count == 5 && sent[4].function == OSVGPU_FN_FREE);
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          traced(L"GpuVaAddressTrace", 0x200000) &&
          traced(L"GpuVaMapCountTrace", 0) && held_suffixes() == 1);
    /* Which call the host refused, and what it answered. */
    CHECK(traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_MAP_MEMORY_DMA) &&
          traced(L"GpuVaHostResultTrace", 0x56));
    send(&update); /* the failed space asks for nothing more */
    CHECK(!sent_count);
    osvgpu_wddm_gpuva_process_gone(&adapter, &second);
    CHECK(!held_suffixes() && !pool_live);

    /* A reservation placed elsewhere is freed and refused. */
    fresh();
    wrong_address = TRUE;
    send(&update);
    wrong_address = FALSE;
    CHECK(sent_count == 3 && sent[2].function == OSVGPU_FN_FREE &&
          sent[2].object == sent[1].object);
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_CONFLICTING_ADDRESSES) &&
          !held_suffixes());
    osvgpu_wddm_gpuva_process_gone(&adapter, &second);
    CHECK(!pool_live);

    /* An aperture page outside the segment is refused before any mapping. */
    fresh();
    pages(OSVGPU_APERTURE_SEGMENT_ID, OSVGPU_APERTURE_PAGE_COUNT, 1);
    send(&update);
    CHECK(sent_count == 1 &&
          traced(L"GpuVaStatusTrace", (ULONG)STATUS_NOT_SUPPORTED) &&
          traced(L"GpuVaFirstPtePageTrace", OSVGPU_APERTURE_PAGE_COUNT));
    osvgpu_wddm_gpuva_process_gone(&adapter, &second);
    CHECK(!pool_live && !held_suffixes());

    /* A free the host refuses during an update is recorded as one. */
    fresh();
    pages(0, 0x1234, 4);
    update = leaf((HANDLE)&first, 0x200000, 4);
    send(&update);
    CHECK(sent_count == 4 && traced(L"GpuVaStatusTrace", 0));
    RtlZeroMemory(entries, sizeof(entries));
    refuse_function = OSVGPU_FN_FREE; /* the invalidated run's memory object */
    send(&update);
    CHECK(sent_count == 2 && sent[0].function == OSVGPU_FN_UNMAP_MEMORY_DMA &&
          sent[1].function == OSVGPU_FN_FREE && !refuse_function);
    CHECK(traced(L"GpuVaStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_FREE) &&
          traced(L"GpuVaHostResultTrace", 0x57));
    osvgpu_wddm_gpuva_process_gone(&adapter, &first);

    /* And one refused while the space is destroyed. */
    fresh();
    pages(0, 0x1234, 4);
    send(&update);
    sent_count = trace_count = 0;
    refuse_function = OSVGPU_FN_FREE;
    osvgpu_wddm_gpuva_process_gone(&adapter, &first);
    CHECK(!refuse_function &&
          traced(L"GpuVaDestroyStatusTrace", (ULONG)STATUS_UNSUCCESSFUL) &&
          traced(L"GpuVaRefusedFunctionTrace", OSVGPU_FN_FREE) &&
          traced(L"GpuVaHostResultTrace", 0x57));
    pool_live = 0;
    RtlZeroMemory(pool_used, sizeof(pool_used));

    /* A stopping device forgets the record without a host call. */
    fresh();
    pages(0, 0x1234, 4);
    update = leaf((HANDLE)&first, 0x200000, 4);
    send(&update);
    CHECK(sent_count == 4 && pool_live == 1);
    sent_count = 0;
    osvgpu_wddm_gpuva_forget(&adapter);
    CHECK(!sent_count && !pool_live && !adapter.gpuva_owner &&
          !adapter.gpuva_vas);

    /* Nothing is sent on a channel that is gone. */
    fresh();
    adapter.rpc_poisoned = TRUE;
    send(&update);
    CHECK(!sent_count && !trace_count);

    puts("GPU VA miniport side: host messages, aperture resolution, refusals, teardown, and traces written outside the locks passed");
    ExitProcess(0);
}
