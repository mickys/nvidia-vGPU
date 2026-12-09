/* SPDX-License-Identifier: MIT */
/* Paging fixture with modeled host ownership and per-PFN lock accounting. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "ctest.h"
#pragma GCC diagnostic pop
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ULONG, UINT, BOOLEAN;
typedef uint64_t ULONGLONG;
typedef uintptr_t ULONG_PTR;
typedef unsigned char KIRQL, *PUCHAR;
typedef size_t SIZE_T;
typedef void *PVOID, *HANDLE;
typedef int32_t NTSTATUS, LONG;
typedef uintptr_t PFN_NUMBER;
#define APIENTRY
#define VOID void
#define TRUE 1
#define FALSE 0
#define PAGE_SIZE 4096u
#define PAGE_SHIFT 12
#define NT_SUCCESS(status) ((status) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_INSUFFICIENT_RESOURCES (-2)
#define STATUS_NOT_SUPPORTED (-4)
#define HOST_REFUSED (-5)
#define EXCEPTION_EXECUTE_HANDLER 1
#define GetExceptionCode() (-3)
#define __try if (1)
#define __except(filter) else
enum { KernelMode, IoModifyAccess, NormalPagePriority = 8, MdlMappingNoExecute = 16 };
enum { DXGK_OPERATION_MAP_APERTURE_SEGMENT = 1, DXGK_OPERATION_UNMAP_APERTURE_SEGMENT };
#define OSVGPU_APERTURE_SEGMENT_ID 1u
#define OSVGPU_APERTURE_PAGE_COUNT 64u
#define OSVGPU_WDDM_ALLOCATION_MAGIC 0x414c4c4fu
#define PAGES 4u
#define FRAMES 4096u

typedef struct { ULONG ByteCount, ByteOffset; PFN_NUMBER pfns[PAGES]; } MDL, *PMDL;

/* held: how many live owners (a page lock or the driver's own allocation) keep
 * a frame. gpu: the frames the host GPU can reach through the allocation. */
static int held[FRAMES], gpu[FRAMES];
static unsigned rpcs;
static BOOLEAN refuse_free, refuse_register;

static void gpu_reaches_only_held_pages(void)
{
    for (unsigned i = 0; i < FRAMES; ++i) CHECK(!gpu[i] || held[i] > 0);
}
static PMDL describe(PFN_NUMBER first)
{
    PMDL mdl = calloc(1, sizeof(*mdl));
    CHECK(mdl);
    mdl->ByteCount = PAGES * PAGE_SIZE;
    for (unsigned i = 0; i < PAGES; ++i) mdl->pfns[i] = first + i;
    return mdl;
}
static void drop(PMDL mdl)
{
    for (unsigned i = 0; i < PAGES; ++i) {
        CHECK(held[mdl->pfns[i]] > 0);
        --held[mdl->pfns[i]];
    }
    gpu_reaches_only_held_pages();
}
#define MmGetMdlPfnArray(mdl) ((mdl)->pfns)
#define MmGetSystemAddressForMdlSafe(mdl, flags) ((PVOID)((mdl)->pfns[0] * PAGE_SIZE))
static PMDL IoAllocateMdl(PVOID address, ULONG bytes, int secondary, int quota, PVOID irp)
{
    (void)secondary; (void)quota; (void)irp;
    CHECK(bytes == PAGES * PAGE_SIZE);
    return describe((PFN_NUMBER)address / PAGE_SIZE);
}
static void MmProbeAndLockPages(PMDL mdl, int mode, int access)
{
    (void)mode; (void)access;
    for (unsigned i = 0; i < PAGES; ++i) ++held[mdl->pfns[i]];
}
#define MmUnlockPages(mdl) drop(mdl)
#define MmFreePagesFromMdl(mdl) drop(mdl)
#define MmUnmapLockedPages(address, mdl) ((void)(mdl))
#define ExFreePool(mdl) free(mdl)
#define IoFreeMdl(mdl) free(mdl)

typedef struct {
    int escape_mutex, aperture_lock;
    PFN_NUMBER aperture_pfns[OSVGPU_APERTURE_PAGE_COUNT];
    int aperture_map_calls, aperture_unmap_calls;
    LONG aperture_mapped_pages, aperture_mapped_peak;
    struct { int mutex; } post;
} osvgpu_wddm_adapter;
/* The boot framebuffer copy reads the primary's pages under post.mutex, so the
 * paging paths must hold it whenever they release an allocation's backing. */
static int post_mutex_held;
/* Before it frees a GPU address, a paging path waits for the queued packets that
 * may list the allocation (card #201), without escape_mutex, which an engine
 * reset takes. test_wddm_present_pitch.c runs the wait itself. */
static int escape_mutex_held, drained;
#define LAST_USE 42
typedef struct {
    ULONG magic;
    BOOLEAN is_standard, section_backed, owns_backing_pages, memory_registered;
    PMDL backing_mdl;
    PVOID backing_system_address;
    ULONGLONG gpu_virtual_address;
    long long last_dma_epoch;
    SIZE_T page_count;
    struct { ULONG allocation_bytes; ULONGLONG user_address, gpu_virtual_address; } desc;
} osvgpu_wddm_allocation;
typedef struct {
    int Operation;
    struct { UINT SegmentId; SIZE_T OffsetInPages, NumberOfPages; PMDL pMdl;
             ULONG MdlOffset; HANDLE hAllocation; } MapApertureSegment;
    struct { UINT SegmentId; SIZE_T OffsetInPages, NumberOfPages;
             struct { long long QuadPart; } DummyPage; HANDLE hAllocation; } UnmapApertureSegment;
} DXGKARG_BUILDPAGINGBUFFER, *IN_PDXGKARG_BUILDPAGINGBUFFER;

static osvgpu_wddm_adapter *paging_adapter;
static void lock(int *mutex)
{
    if (paging_adapter && mutex == &paging_adapter->escape_mutex)
        CHECK(escape_mutex_held++ == 0);
    if (paging_adapter && mutex == &paging_adapter->post.mutex)
        CHECK(post_mutex_held++ == 0);
}
static void unlock(int *mutex)
{
    if (paging_adapter && mutex == &paging_adapter->escape_mutex)
        CHECK(escape_mutex_held-- == 1);
    if (paging_adapter && mutex == &paging_adapter->post.mutex)
        CHECK(post_mutex_held-- == 1);
}
#define ExAcquireFastMutex(mutex) lock(mutex)
#define ExReleaseFastMutex(mutex) unlock(mutex)
/* wddm.c's release, which also writes a waiting failure record. */
#define osvgpu_wddm_escape_unlock(adapter) unlock(&(adapter)->escape_mutex)
#define KeAcquireSpinLock(lock, old) ((void)(lock), *(old) = 0)
#define KeReleaseSpinLock(lock, old) ((void)(lock), (void)(old))
#define InterlockedIncrement(value) (++*(value))
#define InterlockedCompareExchange64(value, exchange, comparand) (*(value))
/* The aperture's mapped-pages trace (card #607). */
#define InterlockedAdd(value, delta) (*(value) += (delta))
#define InterlockedCompareExchange(value, exchange, comparand) (*(value))
#define InterlockedExchange(value, exchange) (*(value) = (exchange))
static void osvgpu_wddm_drain_va_users(osvgpu_wddm_adapter *adapter, ULONGLONG last_use)
{
    (void)adapter;
    CHECK(!escape_mutex_held && !post_mutex_held && last_use == LAST_USE);
    drained = 1;
}
#define osvgpu_wddm_record_qword(name, value) ((void)(value))
/* The GPU address history is checked in test_wddm_present_pitch.c. */
#define osvgpu_wddm_export_va_free_queued(adapter) ((void)(adapter))
#define osvgpu_wddm_mode_result(operation, status) (status)
static void osvgpu_wddm_release_pfn_tables(osvgpu_wddm_allocation *a)
{
    (void)a;
    CHECK(!paging_adapter || post_mutex_held == 1);
}

/* The host: registration lets the GPU reach the backing pages; a free that it
 * refuses leaves them reachable. */
static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *a)
{
    (void)adapter;
    ++rpcs;
    CHECK(drained);
    drained = 0;
    if (refuse_free) return HOST_REFUSED;
    memset(gpu, 0, sizeof(gpu));
    a->memory_registered = FALSE;
    a->gpu_virtual_address = 0;
    return STATUS_SUCCESS;
}
static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *a)
{
    (void)adapter;
    ++rpcs;
    for (unsigned i = 0; i < PAGES; ++i) gpu[a->backing_mdl->pfns[i]] = 1;
    a->memory_registered = TRUE;
    a->gpu_virtual_address = 0x200000;
    /* A failed reply leaves it unknown whether the host took the pages. */
    return refuse_register ? HOST_REFUSED : STATUS_SUCCESS;
}

#include "allocation-paging.inc"

enum { PLACEHOLDER = 100, VIDMM = 500, DUMMY = 9 };

/* As CreateAllocation leaves it: the driver's own pages, published. */
static osvgpu_wddm_allocation created(BOOLEAN standard, BOOLEAN section)
{
    osvgpu_wddm_allocation a = {.magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .is_standard = standard, .section_backed = section, .owns_backing_pages = TRUE,
        .page_count = PAGES, .last_dma_epoch = LAST_USE,
        .desc = {.allocation_bytes = PAGES * PAGE_SIZE}};
    drained = 0;
    memset(held, 0, sizeof(held));
    memset(gpu, 0, sizeof(gpu));
    refuse_free = refuse_register = FALSE;
    rpcs = 0;
    a.backing_mdl = describe(PLACEHOLDER);
    a.backing_system_address = (PVOID)1;
    for (unsigned i = 0; i < PAGES; ++i) held[PLACEHOLDER + i] = gpu[PLACEHOLDER + i] = 1;
    a.memory_registered = TRUE;
    return a;
}
static NTSTATUS page(osvgpu_wddm_adapter *adapter, osvgpu_wddm_allocation *a, PMDL vidmm)
{
    DXGKARG_BUILDPAGINGBUFFER args = {0};
    if (vidmm) {
        args.Operation = DXGK_OPERATION_MAP_APERTURE_SEGMENT;
        args.MapApertureSegment.SegmentId = OSVGPU_APERTURE_SEGMENT_ID;
        args.MapApertureSegment.NumberOfPages = PAGES;
        args.MapApertureSegment.pMdl = vidmm;
        args.MapApertureSegment.hAllocation = a;
    } else {
        args.Operation = DXGK_OPERATION_UNMAP_APERTURE_SEGMENT;
        args.UnmapApertureSegment.SegmentId = OSVGPU_APERTURE_SEGMENT_ID;
        args.UnmapApertureSegment.NumberOfPages = PAGES;
        args.UnmapApertureSegment.DummyPage.QuadPart = (long long)DUMMY << PAGE_SHIFT;
        args.UnmapApertureSegment.hAllocation = a;
    }
    const NTSTATUS status = osvgpu_wddm_build_paging_buffer(adapter, &args);
    gpu_reaches_only_held_pages();
    return status;
}
static int count(const int *frames, unsigned first)
{
    int total = 0;
    for (unsigned i = 0; i < PAGES; ++i) total += frames[first + i];
    return total;
}

void test_paging(void)
{
    static osvgpu_wddm_adapter adapter;
    PMDL vidmm = describe(VIDMM);
    paging_adapter = &adapter;

    for (int standard = 0; standard <= 1; ++standard) {
        /* Map: the GPU moves to VidMm's pages under the driver's own lock,
         * and the placeholder is released only after the host let go of it. */
        osvgpu_wddm_allocation a = created(standard, !standard);
        CHECK(page(&adapter, &a, vidmm) == STATUS_SUCCESS);
        CHECK(!a.owns_backing_pages && a.backing_mdl->pfns[0] == VIDMM);
        CHECK(count(gpu, VIDMM) == PAGES && count(held, VIDMM) == PAGES);
        CHECK(!count(gpu, PLACEHOLDER) && !count(held, PLACEHOLDER));
        CHECK(adapter.aperture_pfns[0] == VIDMM);
        const unsigned before = rpcs;
        CHECK(page(&adapter, &a, vidmm) == STATUS_SUCCESS && rpcs == before);

        /* Unmap: nothing stays reachable or locked. */
        CHECK(page(&adapter, &a, NULL) == STATUS_SUCCESS);
        CHECK(!count(gpu, VIDMM) && !count(held, VIDMM) && !a.backing_mdl);
        CHECK(!a.gpu_virtual_address && adapter.aperture_pfns[0] == DUMMY);

        /* The host refuses to free: whatever it can still reach stays held. */
        a = created(standard, !standard);
        refuse_free = TRUE;
        CHECK(page(&adapter, &a, vidmm) == HOST_REFUSED);
        CHECK(a.owns_backing_pages && a.backing_mdl->pfns[0] == PLACEHOLDER);
        CHECK(count(held, PLACEHOLDER) == PAGES && !count(held, VIDMM));
        free(a.backing_mdl); /* Discard the modeled host and its retained lock. */

        a = created(standard, !standard);
        CHECK(page(&adapter, &a, vidmm) == STATUS_SUCCESS);
        refuse_free = TRUE;
        CHECK(page(&adapter, &a, NULL) == HOST_REFUSED);
        CHECK(count(gpu, VIDMM) == PAGES && count(held, VIDMM) == PAGES && a.backing_mdl);
        free(a.backing_mdl); /* Discard the modeled host and its retained lock. */

        /* An unknown registration result keeps the new lock. */
        a = created(standard, !standard);
        refuse_register = TRUE;
        CHECK(page(&adapter, &a, vidmm) == HOST_REFUSED);
        CHECK(count(held, VIDMM) == PAGES && a.backing_mdl->pfns[0] == VIDMM);
        free(a.backing_mdl); /* Discard the modeled host and its retained lock. */
    }

    /* Control: any other allocation keeps its backing; only the aperture
     * table changes. */
    osvgpu_wddm_allocation ordinary = created(FALSE, FALSE);
    CHECK(page(&adapter, &ordinary, vidmm) == STATUS_SUCCESS);
    CHECK(!rpcs && ordinary.backing_mdl->pfns[0] == PLACEHOLDER && !count(held, VIDMM));
    CHECK(page(&adapter, &ordinary, NULL) == STATUS_SUCCESS && !rpcs && ordinary.backing_mdl);
    CHECK(!post_mutex_held);
    free(ordinary.backing_mdl);
    free(vidmm);
    paging_adapter = NULL;
}
