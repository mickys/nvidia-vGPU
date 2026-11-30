/* SPDX-License-Identifier: MIT */
/* The miniport's GPU-MMU answers and page-table updates, with official WDK
 * types. No kernel service or GPU is used. */
#include <ntddk.h>
#include <dispmprt.h>
#include "../src/kmd/osvgpu_wddm_gpummu.inc"
__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
#define CHECK(x) do { if (!(x)) ExitProcess(__LINE__); } while (0)

static DXGK_PTE table[1024];

static void fill(DXGK_PTE *entries, UINT count)
{
    for (UINT i = 0; i < count; ++i) {
        entries[i].Flags = 1;
        entries[i].PageAddress = 0x1000 + i;
    }
}

void mainCRTStartup(void)
{
    DXGK_GPUMMUCAPS caps;
    RtlFillMemory(&caps, sizeof(caps), 0xa5);
    osvgpu_gpummu_caps(&caps);
    /* Exactly the two bits the mapping layer needs (card #100): the space is
     * idle while its entries change, and entries are made invalid before their
     * table is freed. */
    CHECK(caps.PageTableUpdateRequireAddressSpaceIdle == 1);
    CHECK(caps.ExplicitPageTableInvalidation == 1);
    caps.PageTableUpdateRequireAddressSpaceIdle = 0;
    caps.ExplicitPageTableInvalidation = 0;
    CHECK(caps.Value == 0 && caps.PageTableUpdateMode == DXGK_PAGETABLEUPDATE_CPU_VIRTUAL);
    CHECK(caps.PageTableLevelCount == 3 && caps.VirtualAddressBitCount == 40 &&
          caps.LeafPageTableSizeFor64KPagesInBytes == 0);

    /* The level index widths and the page offset must add up to the address. */
    UINT bits = 12;
    for (UINT level = 0; level < 3; ++level) {
        DXGK_PAGE_TABLE_LEVEL_DESC desc;
        CHECK(osvgpu_gpummu_level(level, 1, &desc) == STATUS_SUCCESS);
        CHECK(desc.PageTableSegmentId == 1 && desc.PagingProcessPageTableSegmentId == 1);
        CHECK(desc.PageTableSizeInBytes ==
              (1u << desc.PageTableIndexBitCount) * sizeof(DXGK_PTE));
        CHECK(desc.PageTableSizeInBytes % PAGE_SIZE == 0);
        bits += desc.PageTableIndexBitCount;
    }
    CHECK(bits == caps.VirtualAddressBitCount);
    DXGK_PAGE_TABLE_LEVEL_DESC unused;
    CHECK(osvgpu_gpummu_level(3, 1, &unused) == STATUS_INVALID_PARAMETER);

    CHECK(osvgpu_gpummu_root_bytes(1) == PAGE_SIZE);
    CHECK(osvgpu_gpummu_root_bytes(256) == PAGE_SIZE);
    CHECK(osvgpu_gpummu_root_bytes(257) == 2 * PAGE_SIZE);
    CHECK(osvgpu_gpummu_root_bytes(1024) == 4 * PAGE_SIZE);

    DXGK_PTE entries[4];
    fill(entries, 4);
    DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE update = {0};
    update.UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    update.PageTableAddress.CpuVirtual = table;
    update.pPageTableEntries = entries;
    update.StartIndex = 508;
    update.NumPageTableEntries = 4;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_SUCCESS);
    for (UINT i = 0; i < 4; ++i)
        CHECK(table[508 + i].PageAddress == 0x1000 + i && table[508 + i].Flags == 1);
    CHECK(table[507].Flags == 0 && table[512].Flags == 0);

    /* Repeat writes the first entry everywhere, e.g. to invalidate a range. */
    entries[0].Flags = 0;
    update.StartIndex = 509;
    update.NumPageTableEntries = 3;
    update.Flags.Repeat = 1;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_SUCCESS);
    CHECK(table[508].Flags == 1);
    for (UINT i = 509; i < 512; ++i)
        CHECK(table[i].Flags == 0 && table[i].PageAddress == 0x1000);

    /* Nothing is written past a level's table, or for a bad request. */
    update.Flags.Repeat = 0;
    fill(entries, 4);
    update.StartIndex = 509;
    update.NumPageTableEntries = 4;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_INVALID_PARAMETER);
    CHECK(table[509].Flags == 0 && table[512].Flags == 0);
    update.StartIndex = 513;
    update.NumPageTableEntries = 0;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_INVALID_PARAMETER);
    update.PageTableLevel = 2; /* the root table is twice as long */
    update.StartIndex = 1020;
    update.NumPageTableEntries = 4;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_SUCCESS);
    CHECK(table[1023].PageAddress == 0x1003);
    update.PageTableLevel = 3;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_INVALID_PARAMETER);
    update.PageTableLevel = 0;
    update.StartIndex = 0;
    update.UpdateMode = DXGK_PAGETABLEUPDATE_GPU_PHYSICAL;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_INVALID_PARAMETER);
    update.UpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    update.PageTableAddress.CpuVirtual = NULL;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_INVALID_PARAMETER);
    update.PageTableAddress.CpuVirtual = table;
    update.pPageTableEntries = NULL;
    CHECK(osvgpu_gpummu_update(&update) == STATUS_INVALID_PARAMETER);
    CHECK(table[0].Flags == 0);
    ExitProcess(0);
}
