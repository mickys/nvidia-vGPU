/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_WDDM_GPUMMU_INC
#define OSVGPU_WDDM_GPUMMU_INC

/* What the miniport answers when it claims GPU-MMU (OSVGPU_INTERNAL_GPUMMU,
 * D3D12 step 1, card #26). VidMm keeps its page tables in system memory and no
 * hardware reads them: an update records the entries here, and
 * osvgpu_wddm_gpuva.inc turns the leaf updates into host mappings (the model
 * chosen in notes/d3d12-gpuva-host-interface-20261129.md). */
#define OSVGPU_GPUMMU_LEVELS 3u

/* 40-bit addresses of 4 KiB pages: leaf, middle and root index widths. */
static const UINT osvgpu_gpummu_index_bits[OSVGPU_GPUMMU_LEVELS] = {9, 9, 10};

static VOID osvgpu_gpummu_caps(DXGK_GPUMMUCAPS *caps)
{
    RtlZeroMemory(caps, sizeof(*caps));
    /* The CPU writes page tables; no engine is needed to update them. */
    caps->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
    caps->VirtualAddressBitCount = 40;
    caps->PageTableLevelCount = OSVGPU_GPUMMU_LEVELS;
    /* The mapping layer cannot change an entry in place: the host's unmap
     * takes a whole mapping, so pages that stay valid are unmapped for a
     * moment. VidMm suspends the space's contexts around its updates. */
    caps->PageTableUpdateRequireAddressSpaceIdle = 1;
    /* The layer keeps its own record of the entries, so VidMm must make each
     * one invalid before it frees a table; by default it may free a table
     * that still has valid entries. */
    caps->ExplicitPageTableInvalidation = 1;
}

static NTSTATUS osvgpu_gpummu_level(UINT level, UINT segment,
    DXGK_PAGE_TABLE_LEVEL_DESC *desc)
{
    if (level >= OSVGPU_GPUMMU_LEVELS)
        return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(desc, sizeof(*desc));
    desc->PageTableIndexBitCount = osvgpu_gpummu_index_bits[level];
    desc->PageTableSegmentId = segment;
    desc->PagingProcessPageTableSegmentId = segment;
    desc->PageTableSizeInBytes =
        (1u << osvgpu_gpummu_index_bits[level]) * (UINT)sizeof(DXGK_PTE);
    return STATUS_SUCCESS;
}

static SIZE_T osvgpu_gpummu_root_bytes(UINT entries)
{
    return ((SIZE_T)entries * sizeof(DXGK_PTE) + PAGE_SIZE - 1) &
           ~(SIZE_T)(PAGE_SIZE - 1);
}

static NTSTATUS osvgpu_gpummu_update(
    const DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *update)
{
    DXGK_PTE *table;
    UINT limit, i;

    if (update->PageTableLevel >= OSVGPU_GPUMMU_LEVELS ||
        update->UpdateMode != DXGK_PAGETABLEUPDATE_CPU_VIRTUAL ||
        update->PageTableAddress.CpuVirtual == NULL ||
        update->pPageTableEntries == NULL)
        return STATUS_INVALID_PARAMETER;
    limit = 1u << osvgpu_gpummu_index_bits[update->PageTableLevel];
    if (update->StartIndex > limit ||
        update->NumPageTableEntries > limit - update->StartIndex)
        return STATUS_INVALID_PARAMETER;
    table = (DXGK_PTE *)update->PageTableAddress.CpuVirtual + update->StartIndex;
    for (i = 0; i < update->NumPageTableEntries; ++i)
        table[i] = update->pPageTableEntries[update->Flags.Repeat ? 0 : i];
    return STATUS_SUCCESS;
}

#endif
