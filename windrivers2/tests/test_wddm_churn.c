/* SPDX-License-Identifier: MIT */
/* Model the memory manager's section pages; use the actual KMD allocation,
 * registration, VA update, context and destruction callbacks. */
#include <ntifs.h>
#include <dispmprt.h>
__declspec(dllimport) void __stdcall ExitProcess(unsigned);
#define OSVGPU_TEST_CHURN 1
static struct { MDL mdl; PFN_NUMBER frames[256]; } section;
static BOOLEAN section_held, section_mapped;
static PMDL section_alloc(SIZE_T bytes);
static PVOID section_map(PMDL mdl);
static void section_unmap(PVOID address, PMDL mdl);
static void section_free(PMDL mdl);
#define PsGetCurrentThreadId() ((HANDLE)1)
#define MmAllocatePagesForMdl(low, high, skip, bytes) section_alloc(bytes)
#define MmMapLockedPagesSpecifyCache(mdl, ...) section_map(mdl)
#define MmUnmapLockedPages(address, mdl) section_unmap(address, mdl)
#define MmFreePagesFromMdl(mdl) section_free(mdl)
#undef ExFreePool
#define ExFreePool(p) do { if ((PVOID)(p) != &section.mdl || section_held) ExitProcess(3); } while (0)
#define IoAllocateMdl(...) (ExitProcess(3), (PMDL)0)
#define MmProbeAndLockPages(...) ExitProcess(3)
#define MmUnlockPages(...) ExitProcess(3)
#define IoFreeMdl(...) ExitProcess(3)
#define mainCRTStartup unused_c6_entry
#include "test_wddm_c6_callbacks.c"
#undef mainCRTStartup

static PMDL section_alloc(SIZE_T bytes)
{
    CHECK(!section_held && bytes == sizeof(host_ram));
    section_held = TRUE;
    section.mdl.ByteCount = (ULONG)bytes;
    for (ULONG i = 0; i < HOST_RAM_PAGES; ++i)
        section.frames[i] = HOST_RAM_FRAME + i;
    return &section.mdl;
}
static PVOID section_map(PMDL mdl)
{
    CHECK(mdl == &section.mdl && section_held && !section_mapped);
    section_mapped = TRUE;
    return host_ram;
}
static void section_unmap(PVOID address, PMDL mdl)
{
    CHECK(mdl == &section.mdl && address == host_ram && section_mapped);
    section_mapped = FALSE;
}
static void section_free(PMDL mdl)
{
    CHECK(mdl == &section.mdl && section_held && !section_mapped);
    section_held = FALSE;
}

static void encoder_allocation(osvgpu_wddm_process *p)
{
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = (PVOID)run9_descriptor,
        .PrivateDriverDataSize = sizeof(run9_descriptor)};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    create.Flags.Resource = 1;
    CHECK(osvgpu_wddm_create_allocation(&adapter, &create) == STATUS_SUCCESS);
    osvgpu_wddm_allocation *a = info.hAllocation;
    CHECK(a->nvumd && a->section_backed && a->page_count == HOST_RAM_PAGES &&
          a->memory_registered && section_mapped);
    static DXGK_PTE ptes[HOST_RAM_PAGES];
    for (ULONG i = 0; i < HOST_RAM_PAGES; ++i) {
        ptes[i].Valid = 1;
        ptes[i].PageAddress = MmGetMdlPfnArray(a->backing_mdl)[i];
    }
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update = {0};
    update.hProcess = p;
    update.FirstPteVirtualAddress = 0x100000000ull;
    update.NumPageTableEntries = HOST_RAM_PAGES;
    update.pPageTableEntries = ptes;
    osvgpu_wddm_gpuva_leaf(&adapter, &update);
    CHECK(!p->gpuva.failure && p->gpuva.runs == 16);
    for (ULONG i = 0; i < HOST_RAM_PAGES; ++i)
        CHECK(host_translate(p->virtual_channel.vas_handle,
            update.FirstPteVirtualAddress + i * PAGE_SIZE) == host_ram[i]);
    memset(ptes, 0, sizeof(ptes));
    osvgpu_wddm_gpuva_leaf(&adapter, &update);
    CHECK(!p->gpuva.failure && !p->gpuva.runs && !p->gpuva.regions);
    DXGKARG_DESTROYALLOCATION destroy = {.hResource = create.hResource,
        .NumAllocations = 1, .pAllocationList = &info.hAllocation};
    destroy.Flags.DestroyResource = 1;
    CHECK(osvgpu_wddm_destroy_allocation(&adapter, &destroy) == STATUS_SUCCESS);
    CHECK(!section_held && !section_mapped && IsListEmpty(&adapter.allocations));
}

void mainCRTStartup(void)
{
    virtual_adapter();
    host_overlap_rules = TRUE;
    host_next_va = 0x100000000ull;
    static ULONG send_page[PAGE_SIZE / sizeof(ULONG)];
    adapter.send_page = send_page;
    /* The adapter's shared VAS predates every process and allocation. */
    host_add(HOST_VAS, OSVGPU_VAS_H_OBJECT, 0);
    osvgpu_wddm_process *p = new_process(0x630, FALSE);
    osvgpu_wddm_device *d = new_device(p);
    for (ULONG cycle = 1; cycle <= 50; ++cycle) {
        const ULONG alloc_start = allocations, free_start = frees;
        osvgpu_wddm_context *cuda, *encoder;
        connections_blob(0);
        CHECK(open_connections_context(d, &cuda) == STATUS_SUCCESS);
        connections_blob(1);
        CHECK(open_connections_context(d, &encoder) == STATUS_SUCCESS);
        CHECK(host_count(HOST_CHANNEL) == 2);
        osvgpu_wddm_compute_channel *extra = other_channel(encoder, 0);
        CHECK(extra->push_gpu_va == osvgpu_nvumd_fixed_alias_va(extra->push_virtual_handle));
        CHECK(p->virtual_channel.gpfifo_gpu_va ==
              osvgpu_nvumd_fixed_alias_va(p->virtual_channel.gpfifo_virtual_handle));
        CHECK(extra->gpfifo_gpu_va == osvgpu_nvumd_fixed_alias_va(extra->gpfifo_virtual_handle));
        CHECK(p->virtual_channel.push_gpu_va ==
              osvgpu_nvumd_fixed_alias_va(p->virtual_channel.push_virtual_handle));
        replay_run9_nvenc(d);
        encoder_allocation(p);
        CHECK(osvgpu_wddm_destroy_context(encoder) == STATUS_SUCCESS);
        CHECK(osvgpu_wddm_destroy_context(cuda) == STATUS_SUCCESS);
        CHECK(!p->virtual_contexts && !p->gpuva.ops && !p->gpuva.runs &&
              !p->gpuva.regions && !p->gpuva_virtual && !p->gpuva_4g_reservation &&
              !p->virtual_channel.stage && !p->virtual_channel.object_stage &&
              IsListEmpty(&adapter.gpuva_records) && IsListEmpty(&p->nvumd_connections));
        CHECK(!adapter.gpuva_handles && !adapter.graphics_queue_count && !locks && !mutex_depth);
        for (ULONG i = 0; i < HOST_MAPS; ++i) CHECK(!host_maps[i].live);
        for (ULONG i = 0; i < HOST_PAGES; ++i) CHECK(!host_page_used[i]);
        for (ULONG i = 0; i < HOST_OBJECTS; ++i)
            CHECK(!host_objects[i].kind || host_objects[i].handle == OSVGPU_VAS_H_OBJECT);
        for (ULONG i = 0; i < RTL_NUMBER_OF(adapter.resource_handles.used); ++i)
            CHECK(!adapter.resource_handles.used[i]);
        CHECK(allocations - alloc_start == frees - free_start);
#if OSVGPU_INTERNAL_COMPUTE_HANDLE_REUSE
        CHECK(!adapter.compute_handle_sequence);
        for (ULONG i = 0; i < RTL_NUMBER_OF(adapter.compute_handle_bits); ++i)
            CHECK(!adapter.compute_handle_bits[i]);
#else
        CHECK(adapter.compute_handle_sequence == 22u * cycle);
#endif
        printf("cycle %lu: compute suffixes consumed=%lu; allocation, VA, fixed aliases, host objects and channels at baseline\n",
               cycle, adapter.compute_handle_sequence);
        /* Recycle only test log/pool storage after checking every live owner. */
        allocations = alloc_start;
        frees = free_start;
        host_calls = 0;
    }
    osvgpu_wddm_release_process(p);
    CHECK(osvgpu_wddm_destroy_process(&adapter, p) == STATUS_SUCCESS);
    puts("50 session lifetimes completed");
    ExitProcess(0);
}
