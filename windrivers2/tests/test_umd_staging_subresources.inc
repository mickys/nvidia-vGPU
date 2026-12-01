/* SPDX-License-Identifier: MIT */
#include "staging_mip_copy_pattern.h"

enum { PRIMARY_WIDTH = COPY_WIDTH >> 1, PRIMARY_HEIGHT = COPY_HEIGHT >> 1 };
static const uint32_t primary_clear_pixel = 0xffff0000;

static uint32_t mandatory_primary_pixel(UINT x, UINT y)
{
    return 0xda000000u | ((0x85u + y) << 16) | ((0x42u + y) << 8) | (0x21u + x);
}

/* Reuse the adapter/context setup, but exercise only resources created by
 * the loaded DDI. The fixture owns kernel allocation and scheduler state. */
struct staging_mip_allocation {
    HANDLE resource;
    osvgpu_umd_resource_desc desc;
    BYTE *data;
    BOOL locked, resident, outstanding, mandatory_primary;
    BOOL null_lock, read_only, write_only;
    HRESULT lock_error;
    unsigned locks, unlocks, fail_on_lock;
};

static struct staging_mip_allocation staging_mip_allocations[48];
static unsigned staging_mip_count, staging_mip_frees, staging_mip_renders;
static unsigned staging_mip_nonblocking_exclusive_locks, staging_mip_unlock_calls;
static BOOL staging_mip_reject_render;
static unsigned primary_renders, primary_waits;

/* Scoped expectations for copies, so maps and unrelated callbacks use the
 * normal fixture. UnlockCb receives the acquired handles in one batch. */
static struct {
    D3DKMT_HANDLE source, destination;
    unsigned acquired, batches;
    const BYTE *destination_before_lock;
} staging_copy_trace;

static struct staging_mip_allocation *staging_mip_allocation(D3DKMT_HANDLE handle)
{
    assert(handle >= 1 && handle <= staging_mip_count);
    struct staging_mip_allocation *allocation = &staging_mip_allocations[handle - 1];
    assert(allocation->data);
    return allocation;
}

static HRESULT APIENTRY allocate_staging_mip(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations == 1);
    assert(staging_mip_count < ARRAYSIZE(staging_mip_allocations));
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    struct staging_mip_allocation *allocation = &staging_mip_allocations[staging_mip_count];
    allocation->resource = args->hResource;
    if (info->Flags.Primary) {
        osvgpu_umd_standard_desc *desc = info->pPrivateDriverData;
        assert(!info->pSystemMem && info->VidPnSourceId == 0);
        assert(info->PrivateDriverDataSize == sizeof(*desc) &&
            desc->magic == OSVGPU_WDDM_PRIMARY_MAGIC &&
            desc->version == OSVGPU_WDDM_PRIMARY_VERSION && desc->size == sizeof(*desc));
        assert(desc->format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            desc->width == PRIMARY_WIDTH && desc->height == PRIMARY_HEIGHT &&
            desc->pitch == 512 && desc->allocation_bytes == 12288 &&
            !desc->gpu_virtual_address);
        allocation->mandatory_primary = TRUE;
        allocation->desc.width = desc->width;
        allocation->desc.height = desc->height;
        allocation->desc.pitch = desc->pitch;
        allocation->desc.format = desc->format;
        allocation->desc.allocation_bytes = desc->allocation_bytes;
        /* Model VidMm's section-backed pages after the KMD aperture bind. */
        allocation->data = VirtualAlloc(NULL, desc->allocation_bytes,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        assert(allocation->data);
        memset(allocation->data, 0x79, desc->allocation_bytes);
        for (UINT y = 0; y < desc->height; ++y) {
            uint32_t *row = (uint32_t *)(allocation->data + y * desc->pitch);
            for (UINT x = 0; x < desc->width; ++x)
                row[x] = mandatory_primary_pixel(x, y);
        }
        desc->gpu_virtual_address = 0x400000;
    } else {
        assert(info->PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc));
        allocation->desc = *(const osvgpu_umd_resource_desc *)info->pPrivateDriverData;
        allocation->data = (BYTE *)info->pSystemMem;
        if (info->pSystemMem) {
            assert(allocation->desc.user_address == (ULONG_PTR)allocation->data);
        } else {
            /* A shared surface names no memory of its creator: the miniport
             * backs it with VidMm's section pages, which start zeroed. This
             * replay shares only linear BGRA8. The mock is not told whether
             * a resource is shared, so it checks the description. */
            assert(!allocation->desc.user_address && !allocation->desc.flags &&
                !allocation->desc.gpu_virtual_address &&
                allocation->desc.format == DXGI_FORMAT_B8G8R8A8_UNORM &&
                allocation->desc.allocation_bytes);
            allocation->data = VirtualAlloc(NULL, allocation->desc.allocation_bytes,
                MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
            assert(allocation->data);
        }
    }
    info->hAllocation = ++staging_mip_count;
    return S_OK;
}

static HRESULT APIENTRY deallocate_staging_mip(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{
    assert(handle == (HANDLE)2);
    struct staging_mip_allocation *allocation = NULL;
    if (!args->hResource) {
        assert(args->NumAllocations == 1 && args->HandleList);
        allocation = staging_mip_allocation(*args->HandleList);
        assert(!allocation->resource);
    } else {
        assert(!args->NumAllocations);
        for (unsigned i = 0; i < staging_mip_count; ++i)
            if (staging_mip_allocations[i].resource == args->hResource)
                allocation = &staging_mip_allocations[i];
    }
    assert(allocation && allocation->data && !allocation->locked && !allocation->outstanding);
    allocation->resident = FALSE; /* ended by destruction */
    if (allocation->mandatory_primary)
        assert(VirtualFree(allocation->data, 0, MEM_RELEASE));
    allocation->data = NULL;
    ++staging_mip_frees;
    return S_OK;
}

static HRESULT APIENTRY resident_staging_mip(HANDLE handle, D3DDDI_MAKERESIDENT *args)
{
    assert(handle == (HANDLE)2 && args->hPagingQueue == 4 && args->NumAllocations == 1);
    struct staging_mip_allocation *allocation = staging_mip_allocation(*args->AllocationList);
    assert(!allocation->resident && (array_sampling || !allocation->resource || allocation->mandatory_primary));
    allocation->resident = TRUE;
    return S_OK;
}

static HRESULT APIENTRY evict_staging_mip(HANDLE handle, D3DDDICB_EVICT *args)
{
    (void)handle;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

static HRESULT APIENTRY render_staging_mip(HANDLE handle, D3DDDICB_RENDER *args)
{
    osvgpu_wddm_command command;
    memcpy(&command, &msaa_command, sizeof(command));
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    assert(args->CommandLength == sizeof(command) && args->NumAllocations == 1);
    struct staging_mip_allocation *target = staging_mip_allocation(msaa_refs[0].hAllocation);
    if (target->mandatory_primary) {
        const FLOAT color[] = {1, 0, 0, 1};
        assert(target->resident && !target->locked && !target->outstanding);
        assert(command.operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET &&
            command.width == PRIMARY_WIDTH && command.height == PRIMARY_HEIGHT &&
            command.allocation_index == 0 && msaa_refs[0].WriteOperation);
        assert(!memcmp(command.rgba, color, sizeof(color)));
        target->outstanding = TRUE;
        ++primary_renders;
        return S_OK;
    }
    assert(command.operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET &&
        command.width == 2 && command.height == 2 && command.allocation_index == 0);
    assert(msaa_refs[0].hAllocation == 3 && msaa_refs[0].WriteOperation);
    struct staging_mip_allocation *allocation = staging_mip_allocation(3);
    assert(allocation->resident && !allocation->locked && !allocation->outstanding);
    ++staging_mip_renders;
    if (staging_mip_reject_render)
        return E_FAIL;

    /* Model a submitted clear on the mip-1 backing. The bytes are visible
     * after the fixture completes it or a synchronized copy lock waits. */
    const uint32_t red = 0xff0000ff;
    const FLOAT clear_color[] = {1, 0, 0, 1};
    assert(!memcmp(command.rgba, clear_color, sizeof(clear_color)));
    for (unsigned y = 0; y < 2; ++y)
        for (unsigned x = 0; x < 2; ++x)
            memcpy(allocation->data + y * 16 + x * sizeof(red), &red, sizeof(red));
    allocation->outstanding = TRUE;
    return S_OK;
}

static HRESULT APIENTRY lock_staging_mip(HANDLE handle, D3DDDICB_LOCK *args)
{
    assert(handle == (HANDLE)2 && args->Flags.LockEntire);
    struct staging_mip_allocation *allocation = staging_mip_allocation(args->hAllocation);
    assert(!allocation->locked);
    if (staging_copy_trace.source) {
        D3DDDICB_LOCKFLAGS expected = {.LockEntire = TRUE};
        assert(staging_copy_trace.acquired < (staging_copy_trace.destination ? 2u : 1u));
        if (staging_copy_trace.acquired) {
            assert(args->hAllocation == staging_copy_trace.destination);
            expected.WriteOnly = TRUE;
            if (staging_copy_trace.destination_before_lock)
                assert(!memcmp(allocation->data, staging_copy_trace.destination_before_lock,
                    allocation->desc.allocation_bytes));
        } else {
            assert(args->hAllocation == staging_copy_trace.source);
            expected.ReadOnly = staging_copy_trace.destination != 0;
        }
        assert(args->Flags.Value == expected.Value && !args->NumPages && !args->pPages);
        ++staging_copy_trace.acquired;
    }
    ++allocation->locks;
    allocation->read_only = args->Flags.ReadOnly;
    allocation->write_only = args->Flags.WriteOnly;
    if (FAILED(allocation->lock_error) &&
        (!allocation->fail_on_lock || allocation->locks == allocation->fail_on_lock))
        return allocation->lock_error;
    if (args->Flags.DonotWait && !args->Flags.ReadOnly && !args->Flags.WriteOnly) {
        assert(args->hAllocation == 2 || args->hAllocation == 4 ||
            args->hAllocation == 11);
        ++staging_mip_nonblocking_exclusive_locks;
    }
    if (allocation->outstanding && args->Flags.DonotWait)
        return D3DDDIERR_WASSTILLDRAWING;
    if (allocation->mandatory_primary) {
        assert(args->Flags.ReadOnly && !args->Flags.WriteOnly &&
            !args->Flags.DonotWait && !args->Flags.IgnoreSync);
        if (allocation->outstanding) {
            for (UINT y = 0; y < allocation->desc.height; ++y) {
                uint32_t *row = (uint32_t *)(allocation->data + y * allocation->desc.pitch);
                for (UINT x = 0; x < allocation->desc.width; ++x)
                    row[x] = primary_clear_pixel;
            }
            ++primary_waits;
        }
    }
    allocation->outstanding = FALSE;
    allocation->locked = TRUE;
    args->pData = allocation->null_lock ? NULL : allocation->data;
    return S_OK;
}

static HRESULT APIENTRY unlock_staging_mip(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations >= 1 && args->NumAllocations <= 2);
    if (staging_copy_trace.source) {
        assert(args->NumAllocations == (staging_copy_trace.destination ? 2u : 1u));
        assert(args->NumAllocations == staging_copy_trace.acquired);
        assert(args->phAllocations[0] == staging_copy_trace.source);
        if (staging_copy_trace.destination)
            assert(args->phAllocations[1] == staging_copy_trace.destination);
        staging_copy_trace.acquired = 0;
        ++staging_copy_trace.batches;
    }
    ++staging_mip_unlock_calls;
    for (unsigned i = 0; i < args->NumAllocations; ++i) {
        struct staging_mip_allocation *allocation = staging_mip_allocation(args->phAllocations[i]);
        assert(allocation->locked);
        ++allocation->unlocks;
        allocation->locked = FALSE;
    }
    return S_OK;
}

static void expect_staging_map_error(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core,
    D3D10DDI_HRESOURCE staging, UINT mip, D3D10_DDI_MAP type, HRESULT error)
{
    const unsigned errors = core->errors;
    D3D10DDI_MAPPED_SUBRESOURCE result = {(void *)1, 1, 1};
    funcs->pfnStagingResourceMap(device, staging, mip, type, 0, &result);
    assert(core->errors == errors + 1 && core->core_error == error);
    assert(!result.pData && !result.RowPitch && !result.DepthPitch);
}

static void test_staging_map_lifetime(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core,
    D3D10DDIARG_CREATERESOURCE args, D3D10DDI_HRESOURCE staging)
{
    const D3D10DDI_MIPINFO mips[] = {
        {.TexelWidth = 65, .TexelHeight = 7, .TexelDepth = 1},
        {.TexelWidth = 32, .TexelHeight = 3, .TexelDepth = 1},
        {.TexelWidth = 16, .TexelHeight = 1, .TexelDepth = 1},
        {.TexelWidth = 8, .TexelHeight = 1, .TexelDepth = 1},
        {.TexelWidth = 4, .TexelHeight = 1, .TexelDepth = 1},
        {.TexelWidth = 2, .TexelHeight = 1, .TexelDepth = 1},
        {.TexelWidth = 1, .TexelHeight = 1, .TexelDepth = 1},
    };
    const UINT offsets[] = {0, 3584, 4352, 4608, 4864, 5120, 5376};
    const UINT final = ARRAYSIZE(mips) - 1;
    const unsigned errors = core->errors;
    const unsigned renders = staging_mip_renders;
    args.pMipInfoList = mips;
    args.pInitialDataUP = NULL;
    args.MipLevels = ARRAYSIZE(mips);
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)14});
    struct staging_mip_allocation *allocation = staging_mip_allocation(5);

    allocation->lock_error = E_FAIL;
    expect_staging_map_error(device, funcs, core, staging, final, D3D10_DDI_MAP_READ, E_FAIL);
    assert(allocation->locks == 1 && !allocation->unlocks && !allocation->locked);
    allocation->lock_error = S_OK;
    allocation->null_lock = TRUE;
    expect_staging_map_error(device, funcs, core, staging, 0, D3D10_DDI_MAP_READ, E_FAIL);
    assert(allocation->locks == 2 && allocation->unlocks == 1 && !allocation->locked);
    allocation->null_lock = FALSE;

    D3D10DDI_MAPPED_SUBRESOURCE maps[ARRAYSIZE(mips)];
    for (UINT mip = final + 1; mip-- > 0;) {
        funcs->pfnStagingResourceMap(device, staging, mip, D3D10_DDI_MAP_WRITE, 0, &maps[mip]);
        const UINT pitch = mip ? 256 : 512;
        const UINT span = pitch * mips[mip].TexelHeight;
        assert(maps[mip].RowPitch == pitch && maps[mip].DepthPitch == span);
        assert(maps[mip].pData == allocation->data + offsets[mip]);
        assert(offsets[mip] + span <= allocation->desc.allocation_bytes);
        assert(mip == final || offsets[mip] + span == offsets[mip + 1]);
        for (UINT y = 0; y < mips[mip].TexelHeight; ++y) {
            UINT *row = (UINT *)((BYTE *)maps[mip].pData + y * pitch);
            for (UINT x = 0; x < mips[mip].TexelWidth; ++x)
                row[x] = 0xab000000u | mip << 16 | y << 8 | x;
        }
    }
    expect_staging_map_error(device, funcs, core, staging, final, D3D10_DDI_MAP_READ, E_INVALIDARG);
    expect_staging_map_error(device, funcs, core, staging, final + 1, D3D10_DDI_MAP_READ, E_INVALIDARG);
    funcs->pfnStagingResourceUnmap(device, staging, final);
    funcs->pfnStagingResourceUnmap(device, staging, final);
    funcs->pfnStagingResourceUnmap(device, staging, final + 1);
    funcs->pfnStagingResourceMap(device, staging, final, D3D10_DDI_MAP_READ, 0, &maps[final]);
    assert(maps[final].pData == allocation->data + offsets[final]);
    assert(allocation->locks == 3 && allocation->unlocks == 1 && allocation->locked);
    assert(!allocation->read_only && !allocation->write_only);
    for (UINT mip = 0; mip <= final; ++mip) {
        assert(allocation->locked && allocation->unlocks == 1);
        funcs->pfnStagingResourceUnmap(device, staging, mip);
    }
    assert(!allocation->locked && allocation->unlocks == 2);

    for (UINT mip = 0; mip <= final; ++mip) {
        funcs->pfnStagingResourceMap(device, staging, mip, D3D10_DDI_MAP_READ, 0, &maps[mip]);
        assert(maps[mip].pData == allocation->data + offsets[mip]);
        for (UINT y = 0; y < mips[mip].TexelHeight; ++y) {
            const UINT *row = (const UINT *)((const BYTE *)maps[mip].pData + y * maps[mip].RowPitch);
            for (UINT x = 0; x < mips[mip].TexelWidth; ++x)
                assert(row[x] == (0xab000000u | mip << 16 | y << 8 | x));
        }
    }
    for (UINT mip = final + 1; mip-- > 0;)
        funcs->pfnStagingResourceUnmap(device, staging, mip);
    assert(allocation->locks == 4 && allocation->unlocks == 3 && !allocation->locked);
    funcs->pfnDestroyResource(device, staging);

    args.MipLevels = 1;
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)15});
    allocation = staging_mip_allocation(6);
    expect_staging_map_error(device, funcs, core, staging, 1, D3D10_DDI_MAP_READ, E_INVALIDARG);
    assert(!allocation->locks);
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_WRITE, 0, &maps[0]);
    assert(maps[0].pData == allocation->data && maps[0].RowPitch == 512 &&
        maps[0].DepthPitch == 4096 && allocation->write_only && !allocation->read_only);
    ((UINT *)maps[0].pData)[64] = 0xabcdef01;
    expect_staging_map_error(device, funcs, core, staging, 0, D3D10_DDI_MAP_READ, E_INVALIDARG);
    assert(allocation->locks == 1 && !allocation->unlocks && allocation->locked);
    funcs->pfnStagingResourceUnmap(device, staging, 0);
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_READ, 0, &maps[0]);
    assert(maps[0].pData == allocation->data && ((const UINT *)maps[0].pData)[64] == 0xabcdef01);
    assert(allocation->read_only && !allocation->write_only);
    funcs->pfnStagingResourceUnmap(device, staging, 0);
    assert(allocation->locks == 2 && allocation->unlocks == 2 && !allocation->locked);
    funcs->pfnDestroyResource(device, staging);
    assert(staging_mip_frees == 6);
    assert(core->errors == errors + 6 && staging_mip_renders == renders);
    puts("Staging map lifetime: odd full chain, both orders, duplicate and failed maps, reuse and one mip passed");
}

/* BGRA memory order, with independently varying blue and red bytes. */
static uint32_t bgra_staging_pixel(UINT mip, UINT x, UINT y)
{
    return (0xd3u << 24) | ((0xc1u + mip + y) << 16) |
        ((0x42u + y) << 8) | (0x19u + x);
}

static void verify_staging_copy(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HRESOURCE resource,
    UINT slices, const char *phase, const struct staging_copy_region *region, BOOL bgra)
{
    const UINT pitches[] = {768, 512, 256, 256, 256};
    for (UINT sub = 0; sub < slices * COPY_MIPS; ++sub) {
        const UINT mip = sub % COPY_MIPS;
        const UINT width = COPY_WIDTH >> mip, height = COPY_HEIGHT >> mip;
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        funcs->pfnStagingResourceMap(device, resource, sub, D3D10_DDI_MAP_READ, 0, &mapped);
        assert(mapped.pData && mapped.RowPitch >= width * sizeof(uint32_t));
        if (bgra || slices > 1) {
            assert(mapped.RowPitch == pitches[mip]);
            assert(mapped.DepthPitch == pitches[mip] * height);
        }
        for (UINT y = 0; y < height; ++y) {
            const BYTE *row = (const BYTE *)mapped.pData + y * mapped.RowPitch;
            for (UINT x = 0; x < width; ++x) {
                uint32_t actual;
                memcpy(&actual, row + x * sizeof(actual), sizeof(actual));
                uint32_t expected = staging_copy_expected(sub, x, y, region);
                if (bgra) {
                    /* Check the BGRA bytes at the originating coordinate. */
                    expected = bgra_staging_pixel((expected >> 16) & 0xff,
                        expected & 0xff, (expected >> 8) & 0xff);
                }
                if (actual != expected)
                    fprintf(stderr, "%s subresource %u (%u,%u) actual=%08x expected=%08x\n",
                        phase, sub, x, y, actual, expected);
                assert(actual == expected);
            }
        }
        funcs->pfnStagingResourceUnmap(device, resource, sub);
        printf("%s subresource %u %ux%u RowPitch=%u PASS\n", phase, sub, width, height, mapped.RowPitch);
    }
}

static void verify_staging_mip_copy(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, D3D10DDI_HRESOURCE resource,
    const char *phase, const struct staging_copy_region *region, BOOL bgra)
{
    verify_staging_copy(device, funcs, resource, 1, phase, region, bgra);
}

/* Build the expected backing byte-for-byte, retaining every padded row and
 * the page-alignment tail in the original destination snapshot. */
static void expect_staging_copy_prefix(BYTE *expected, UINT mip_count)
{
    const UINT pitches[] = {768, 512, 256, 256, 256};
    UINT offset = 0;
    for (UINT mip = 0; mip < mip_count; ++mip) {
        for (UINT y = 0; y < ((UINT)COPY_HEIGHT >> mip); ++y)
            for (UINT x = 0; x < ((UINT)COPY_WIDTH >> mip); ++x) {
                uint32_t pixel = staging_copy_pixel(mip, x, y);
                memcpy(expected + offset + y * pitches[mip] + x * sizeof(pixel),
                    &pixel, sizeof(pixel));
            }
        offset += pitches[mip] * (COPY_HEIGHT >> mip);
    }
}

static void staging_copy_attempt(D3D10DDI_HDEVICE device, const D3D10DDI_DEVICEFUNCS *funcs,
    D3D10DDI_HRESOURCE destination, D3D10DDI_HRESOURCE source,
    const struct staging_copy_region *region)
{
    if (region) {
        const D3D10_DDI_BOX box = {region->left, region->top, 0,
            region->left + COPY_BOX_WIDTH, region->top + COPY_BOX_HEIGHT, 1};
        funcs->pfnResourceCopyRegion(device, destination, region->dst_subresource, region->dst_x,
            region->dst_y, 0, source, region->src_subresource, &box);
    } else {
        funcs->pfnResourceCopy(device, destination, source);
    }
}

static void test_staging_copy_recovery(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core,
    D3D10DDI_HRESOURCE destination, D3D10DDI_HRESOURCE source,
    const struct staging_copy_region *region)
{
    struct staging_mip_allocation *src = staging_mip_allocation(7);
    struct staging_mip_allocation *dst = staging_mip_allocation(8);
    struct staging_mip_allocation *unrelated = staging_mip_allocation(9);
    struct staging_mip_allocation *allocations[] = {src, dst, unrelated};
    const D3D10DDI_HRESOURCE resources[] = {source, destination};
    const struct staging_mip_allocation before[] = {*src, *dst, *unrelated};
    BYTE *snapshots[ARRAYSIZE(before)];
    const unsigned frees = staging_mip_frees, errors = core->errors;
    const unsigned whole_copy_lock_pairs = 1;
    const unsigned pairs = region ? 1 : whole_copy_lock_pairs;
    const unsigned failed_pair = pairs > 1 ? 3 : 1;
    const HRESULT failure = region ? E_ACCESSDENIED : E_OUTOFMEMORY;
    const char *phase = region ? "ResourceCopyRegion" : "ResourceCopy";
    for (unsigned i = 0; i < ARRAYSIZE(before); ++i) {
        snapshots[i] = malloc(before[i].desc.allocation_bytes);
        assert(snapshots[i]);
        memcpy(snapshots[i], before[i].data, before[i].desc.allocation_bytes);
    }

    unsigned unlock_calls = staging_mip_unlock_calls;
    dst->lock_error = failure;
    dst->fail_on_lock = dst->locks + failed_pair;
    staging_copy_attempt(device, funcs, destination, source, region);
    assert(core->errors == errors + 1 && core->core_error == failure);
    assert(osvgpu_device_from_handle(device)->last_error == failure);
    assert(src->locks == before[0].locks + failed_pair && src->unlocks == before[0].unlocks + failed_pair);
    assert(dst->locks == before[1].locks + failed_pair && dst->unlocks == before[1].unlocks + failed_pair - 1);
    assert(staging_mip_unlock_calls == unlock_calls + failed_pair);
    assert(src->read_only && !src->write_only && dst->write_only && !dst->read_only);
    assert(!src->locked && !dst->locked);
    dst->lock_error = S_OK;
    if (!region)
        expect_staging_copy_prefix(snapshots[1], failed_pair - 1);

    for (unsigned i = 0; i < ARRAYSIZE(before); ++i) {
        struct staging_mip_allocation *allocation = allocations[i];
        assert(allocation->resource == before[i].resource && allocation->data == before[i].data);
        assert(!memcmp(allocation->data, snapshots[i], before[i].desc.allocation_bytes));
    }
    for (unsigned i = 0; i < ARRAYSIZE(resources); ++i) {
        struct staging_mip_allocation *allocation = allocations[i];
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        const unsigned locks = allocation->locks, unlocks = allocation->unlocks;
        funcs->pfnStagingResourceMap(device, resources[i], 0, D3D10_DDI_MAP_READ, 0, &mapped);
        assert(mapped.pData == before[i].data && mapped.RowPitch == before[i].desc.pitch);
        assert(allocation->locked && allocation->locks == locks + 1);
        funcs->pfnStagingResourceUnmap(device, resources[i], 0);
        assert(!allocation->locked && allocation->unlocks == unlocks + 1);
    }
    printf("%s destination lock failure HRESULT=0x%08lx, pair=%u, committed mips=%u, lock calls=%u, unlock calls=%u PASS\n",
        phase, (unsigned long)failure, failed_pair, failed_pair - 1, failed_pair * 2, failed_pair);

    unlock_calls = staging_mip_unlock_calls;
    staging_copy_attempt(device, funcs, destination, source, region);
    assert(src->locks == before[0].locks + failed_pair + 1 + pairs &&
        src->unlocks == before[0].unlocks + failed_pair + 1 + pairs);
    assert(dst->locks == before[1].locks + failed_pair + 1 + pairs &&
        dst->unlocks == before[1].unlocks + failed_pair + pairs);
    assert(staging_mip_unlock_calls == unlock_calls + pairs);
    assert(!src->locked && !dst->locked && core->errors == errors + 1);
    assert(osvgpu_device_from_handle(device)->last_error == S_OK);
    assert(!unrelated->locked && unrelated->locks == before[2].locks &&
        unrelated->unlocks == before[2].unlocks);
    assert(staging_mip_count == 9 && staging_mip_frees == frees);
    if (!region)
        expect_staging_copy_prefix(snapshots[1], COPY_MIPS);
    for (unsigned i = 0; i < ARRAYSIZE(before); ++i) {
        if (i != 1 || !region)
            assert(!memcmp(allocations[i]->data, snapshots[i], before[i].desc.allocation_bytes));
        free(snapshots[i]);
    }
    printf("%s retry: lock calls=%u, unlock calls=%u, source and unrelated allocation unchanged PASS\n",
        phase, pairs * 2, pairs);
}

static void reject_bgra_staging_shapes(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, D3D10DDIARG_CREATERESOURCE valid)
{
    D3D10DDIARG_CREATERESOURCE invalid[11];
    for (UINT i = 0; i < ARRAYSIZE(invalid); ++i)
        invalid[i] = valid;

    DXGI_DDI_PRIMARY_DESC primary = {.Flags = DXGI_DDI_PRIMARY_OPTIONAL};
    D3D10DDI_MIPINFO malformed[COPY_MIPS];
    memcpy(malformed, valid.pMipInfoList, sizeof(malformed));
    ++malformed[2].TexelWidth;
    invalid[0].ArraySize = 12;
    invalid[1].SampleDesc.Count = 4;
    invalid[2].SampleDesc.Quality = 1;
    invalid[3].ResourceDimension = D3D10DDIRESOURCE_TEXTURE3D;
    invalid[4].Format = DXGI_FORMAT_B8G8R8X8_UNORM;
    invalid[5].Format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
    invalid[6].BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    invalid[7].MiscFlags = D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP;
    invalid[8].MapFlags = 0;
    invalid[9].pPrimaryDesc = &primary;
    invalid[10].pMipInfoList = malformed;

    const unsigned before = staging_mip_count;
    osvgpu_umd_resource private_resource = {0};
    D3D10DDI_HRESOURCE resource = {&private_resource};
    for (UINT i = 0; i < ARRAYSIZE(invalid); ++i) {
        assert(funcs->pfnCalcPrivateResourceSize(device, &invalid[i]) == (SIZE_T)-1);
        funcs->pfnCreateResource(device, &invalid[i], resource,
            (D3D10DDI_HRTRESOURCE){(HANDLE)19});
        assert(staging_mip_count == before);
    }
}

static void test_staging_mip_copy(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core,
    BOOL bgra)
{
    const unsigned before = staging_mip_count;
    const unsigned errors = core->errors;
    D3D10DDI_MIPINFO mips[COPY_MIPS] = {0};
    uint32_t pixels[COPY_MIPS][COPY_HEIGHT][COPY_WIDTH + 3] = {0};
    D3D10_DDIARG_SUBRESOURCE_UP initial[COPY_MIPS] = {0};
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        const UINT width = COPY_WIDTH >> mip, height = COPY_HEIGHT >> mip;
        mips[mip].TexelWidth = width;
        mips[mip].TexelHeight = height;
        mips[mip].TexelDepth = 1;
        for (UINT y = 0; y < height; ++y)
            for (UINT x = 0; x < width; ++x)
                pixels[mip][y][x] = bgra ? bgra_staging_pixel(mip, x, y) :
                    staging_copy_pixel(mip, x, y);
        initial[mip].pSysMem = pixels[mip];
        initial[mip].SysMemPitch = sizeof(pixels[mip][0]);
    }
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = mips, .pInitialDataUP = initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_STAGING, .MapFlags = D3D10_DDI_CPU_ACCESS_READ,
        .Format = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM,
        .MipLevels = COPY_MIPS, .ArraySize = 1,
        .SampleDesc = {1, 0},
    };
    D3D10DDI_HRESOURCE source = {&msaa_source}, destination = {&msaa_destination};
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_source));
    if (bgra)
        reject_bgra_staging_shapes(device, funcs, args);
    funcs->pfnCreateResource(device, &args, source, (D3D10DDI_HRTRESOURCE){(HANDLE)16});
    args.pInitialDataUP = NULL;
    funcs->pfnCreateResource(device, &args, destination, (D3D10DDI_HRTRESOURCE){(HANDLE)17});
    assert(staging_mip_count == before + 2);
    if (bgra) {
        struct staging_mip_allocation *allocation = staging_mip_allocation(before + 2);
        assert(allocation->desc.format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            !allocation->desc.flags && allocation->desc.pitch == 768 &&
            allocation->desc.allocation_bytes == 53248);
        allocation->outstanding = TRUE;
        assert(funcs->pfnResourceIsStagingBusy(device, destination));
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {(void *)1, 1, 1};
        funcs->pfnStagingResourceMap(device, destination, 2, D3D10_DDI_MAP_READ,
            D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
        assert(core->errors == errors + 1 && core->core_error == DXGI_DDI_ERR_WASSTILLDRAWING);
        assert(!mapped.pData && !mapped.RowPitch && !mapped.DepthPitch && !allocation->locked);
        allocation->outstanding = FALSE;
        assert(!funcs->pfnResourceIsStagingBusy(device, destination));
        expect_staging_map_error(device, funcs, core, destination, COPY_MIPS,
            D3D10_DDI_MAP_READ, E_INVALIDARG);
    }

    osvgpu_umd_resource unrelated_private;
    const D3D10DDI_HRESOURCE unrelated = {&unrelated_private};
    if (!bgra) {
        D3D10DDIARG_CREATERESOURCE unrelated_args = args;
        unrelated_args.MipLevels = 1;
        funcs->pfnCreateResource(device, &unrelated_args, unrelated,
            (D3D10DDI_HRTRESOURCE){(HANDLE)19});
        assert(staging_mip_count == 9);
        memset(staging_mip_allocation(9)->data, 0x3e, staging_mip_allocation(9)->desc.allocation_bytes);
        memset(staging_mip_allocation(8)->data, 0x6d, staging_mip_allocation(8)->desc.allocation_bytes);
    }
    for (UINT i = 0; i < ARRAYSIZE(staging_copy_regions); ++i) {
        const struct staging_copy_region *region = &staging_copy_regions[i];
        const D3D10_DDI_BOX box = {region->left, region->top, 0,
            region->left + COPY_BOX_WIDTH, region->top + COPY_BOX_HEIGHT, 1};
        printf("ResourceCopyRegion %s\n", region->label);
        if (!bgra && i == 0)
            test_staging_copy_recovery(device, funcs, core, destination, source, NULL);
        else
            funcs->pfnResourceCopy(device, destination, source);
        verify_staging_mip_copy(device, funcs, destination, "ResourceCopy", NULL, bgra);
        if (!bgra && i == 0)
            test_staging_copy_recovery(device, funcs, core, destination, source, region);
        else
            funcs->pfnResourceCopyRegion(device, destination, region->dst_subresource,
                region->dst_x, region->dst_y, 0, source, region->src_subresource, &box);
        verify_staging_mip_copy(device, funcs, destination, "ResourceCopyRegion destination", region, bgra);
        verify_staging_mip_copy(device, funcs, source, "ResourceCopyRegion source", NULL, bgra);
    }
    funcs->pfnDestroyResource(device, source);
    if (!bgra)
        funcs->pfnDestroyResource(device, unrelated);
    if (bgra) {
        /* A single-mip copy-present primary can feed an individual staging mip. */
        DXGI_DDI_PRIMARY_DESC primary = {.Flags = DXGI_DDI_PRIMARY_OPTIONAL};
        D3D10DDIARG_CREATERESOURCE present = args;
        present.Usage = D3D10_DDI_USAGE_DEFAULT;
        present.BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT;
        present.MapFlags = 0;
        present.MipLevels = 1;
        present.pInitialDataUP = initial;
        present.pPrimaryDesc = &primary;
        assert(funcs->pfnCalcPrivateResourceSize(device, &present) == sizeof(msaa_source));
        funcs->pfnCreateResource(device, &present, source, (D3D10DDI_HRTRESOURCE){(HANDLE)18});
        assert(staging_mip_count == before + 3);
        funcs->pfnResourceCopy(device, destination, source);
        assert(core->errors == errors + 3 && core->core_error == E_INVALIDARG);
        const struct staging_copy_region *region = &staging_copy_regions[0];
        const D3D10_DDI_BOX box = {region->left, region->top, 0,
            region->left + COPY_BOX_WIDTH, region->top + COPY_BOX_HEIGHT, 1};
        funcs->pfnResourceCopyRegion(device, destination, region->dst_subresource,
            region->dst_x, region->dst_y, 0, source, 0, &box);
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        funcs->pfnStagingResourceMap(device, destination, region->dst_subresource, D3D10_DDI_MAP_READ,
            0, &mapped);
        assert(mapped.pData && mapped.RowPitch == 256);
        const BYTE *pixel = (const BYTE *)mapped.pData + region->dst_y * mapped.RowPitch +
            region->dst_x * 4;
        assert(pixel[0] == 0x19 + region->left && pixel[1] == 0x42 + region->top &&
            pixel[2] == 0xc1 + region->top && pixel[3] == 0xd3);
        funcs->pfnStagingResourceUnmap(device, destination, region->dst_subresource);
        funcs->pfnDestroyResource(device, source);
    }
    funcs->pfnDestroyResource(device, destination);
    assert(staging_mip_frees == staging_mip_count);
    assert(core->errors == errors + (bgra ? 3 : 2));
}

static void test_mandatory_primary_bgra(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
    const unsigned before = staging_mip_count, errors = core->errors;
    D3D10DDI_MIPINFO mips[COPY_MIPS] = {0};
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        mips[mip].TexelWidth = COPY_WIDTH >> mip;
        mips[mip].TexelHeight = COPY_HEIGHT >> mip;
        mips[mip].TexelDepth = 1;
    }
    DXGI_DDI_PRIMARY_DESC primary = {0};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mips[1], .pPrimaryDesc = &primary,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT,
        .BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {1, 0},
    };
    D3D10DDI_HRESOURCE source = {&msaa_source}, destination = {&msaa_destination};
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_source));
    funcs->pfnCreateResource(device, &args, source, (D3D10DDI_HRTRESOURCE){(HANDLE)20});
    struct staging_mip_allocation *scanout = staging_mip_allocation(before + 1);
    assert(scanout->mandatory_primary && !msaa_source.pixels && !msaa_source.desc.user_address);
    assert(msaa_source.desc.gpu_virtual_address == 0x400000 &&
        !(primary.DriverFlags & DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT));

    args.pMipInfoList = mips;
    args.pPrimaryDesc = NULL;
    args.Usage = D3D10_DDI_USAGE_STAGING;
    args.BindFlags = 0;
    args.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    args.MipLevels = COPY_MIPS;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_destination));
    funcs->pfnCreateResource(device, &args, destination, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    struct staging_mip_allocation *staging = staging_mip_allocation(before + 2);
    assert(staging->data == msaa_destination.pixels);
    memset(staging->data, 0x5b, staging->desc.allocation_bytes);

    funcs->pfnResourceCopy(device, destination, source);
    assert(core->errors == errors + 1 && core->core_error == E_INVALIDARG);
    assert(!scanout->locks && !staging->locks);
    funcs->pfnResourceCopyRegion(device, destination, 1, 0, 0, 0, source, 0, NULL);
    assert(scanout->locks == 1 && scanout->unlocks == 1);
    assert(staging->locks == 1 && staging->unlocks == 1 && staging->write_only);

    const D3D10_DDI_BOX pattern_box = {40, 12, 0, 46, 15, 1};
    funcs->pfnResourceCopyRegion(device, destination, 2, 2, 1, 0, source, 0, &pattern_box);
    assert(scanout->locks == 2 && scanout->unlocks == 2);
    assert(staging->locks == 2 && staging->unlocks == 2 && staging->write_only);

    const D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = source, .Format = args.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.ArraySize = 1},
    };
    osvgpu_umd_rtv private_view;
    const D3D10DDI_HRENDERTARGETVIEW view = {&private_view};
    funcs->pfnCreateRenderTargetView(device, &rtv, view, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    FLOAT red[] = {1, 0, 0, 1};
    funcs->pfnClearRenderTargetView(device, view, red);
    assert(primary_renders == 1 && scanout->outstanding && !primary_waits);
    const D3D10_DDI_BOX box = {37, 9, 0, 50, 13, 1};
    funcs->pfnResourceCopyRegion(device, destination, 2, 7, 5, 0, source, 0, &box);
    assert(!scanout->outstanding && primary_waits == 1 &&
        scanout->locks == 3 && scanout->unlocks == 3);
    assert(staging->locks == 3 && staging->unlocks == 3 && staging->write_only);
    funcs->pfnDestroyRenderTargetView(device, view);
    funcs->pfnDestroyResource(device, source);
    assert(!scanout->data && staging->data);

    const UINT pitches[] = {768, 512, 256, 256, 256};
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        funcs->pfnStagingResourceMap(device, destination, mip, D3D10_DDI_MAP_READ, 0, &mapped);
        assert(mapped.pData && mapped.RowPitch == pitches[mip] &&
            mapped.DepthPitch == pitches[mip] * mips[mip].TexelHeight && staging->read_only);
        for (UINT y = 0; y < mips[mip].TexelHeight; ++y) {
            const uint32_t *row = (const uint32_t *)((const BYTE *)mapped.pData + y * mapped.RowPitch);
            for (UINT x = 0; x < mapped.RowPitch / sizeof(*row); ++x) {
                uint32_t expected = 0x5b5b5b5b;
                if (mip == 1 && x < mips[mip].TexelWidth)
                    expected = mandatory_primary_pixel(x, y);
                if (mip == 2 && x >= 2 && x < 8 && y >= 1 && y < 4)
                    expected = mandatory_primary_pixel(x - 2 + 40, y - 1 + 12);
                if (mip == 2 && x >= 7 && x < 20 && y >= 5 && y < 9)
                    expected = primary_clear_pixel;
                assert(row[x] == expected);
            }
        }
        funcs->pfnStagingResourceUnmap(device, destination, mip);
    }
    assert(staging->locks == 3 + COPY_MIPS && staging->unlocks == staging->locks);
    funcs->pfnDestroyResource(device, destination);
    assert(staging_mip_frees == staging_mip_count && core->errors == errors + 1);
    puts("Mandatory BGRA8 primary: whole mip 1 (512->512), boxed mip 2 (512->256), "
        "BGRA bytes, untouched texels/padding/mips, synchronized lock and ownership PASS");
}

static void test_staging_format_families(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
    const DXGI_FORMAT formats[][2] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB},
        {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB},
    };
    const unsigned before = staging_mip_count;
    const unsigned errors = core->errors;
    osvgpu_umd_resource resources[2][2] = {0};
    D3D10DDI_HRESOURCE handles[2][2];
    D3D10DDI_MIPINFO mips[COPY_MIPS] = {0};
    uint32_t pixels[COPY_MIPS][COPY_HEIGHT][COPY_WIDTH] = {0};
    D3D10_DDIARG_SUBRESOURCE_UP initial[COPY_MIPS] = {0};
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        mips[mip].TexelWidth = COPY_WIDTH >> mip;
        mips[mip].TexelHeight = COPY_HEIGHT >> mip;
        mips[mip].TexelDepth = 1;
        initial[mip].pSysMem = pixels[mip];
        initial[mip].SysMemPitch = sizeof(pixels[mip][0]);
    }
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = mips, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_STAGING, .MapFlags = D3D10_DDI_CPU_ACCESS_READ,
        .MipLevels = COPY_MIPS, .ArraySize = 1, .SampleDesc = {1, 0},
    };
    const struct staging_copy_region *region = &staging_copy_regions[0];
    const D3D10_DDI_BOX box = {region->left, region->top, 0,
        region->left + COPY_BOX_WIDTH, region->top + COPY_BOX_HEIGHT, 1};
    for (UINT family = 0; family < ARRAYSIZE(formats); ++family) {
        for (UINT mip = 0; mip < COPY_MIPS; ++mip)
            for (UINT y = 0; y < mips[mip].TexelHeight; ++y)
                for (UINT x = 0; x < mips[mip].TexelWidth; ++x)
                    pixels[mip][y][x] = family ? bgra_staging_pixel(mip, x, y) :
                        staging_copy_pixel(mip, x, y);
        for (UINT variant = 0; variant < 2; ++variant) {
            args.Format = formats[family][variant];
            args.pInitialDataUP = variant ? initial : NULL;
            handles[family][variant].pDrvPrivate = &resources[family][variant];
            assert(funcs->pfnCalcPrivateResourceSize(device, &args) ==
                sizeof(resources[family][variant]));
            const unsigned allocation = before + 2 * family + variant + 1;
            funcs->pfnCreateResource(device, &args, handles[family][variant],
                (D3D10DDI_HRTRESOURCE){(HANDLE)(ULONG_PTR)(20 + allocation)});
            assert(staging_mip_count == allocation);
            assert(staging_mip_allocation(allocation)->desc.format == formats[family][0]);
        }
        const D3D10DDI_HRESOURCE unorm = handles[family][0], srgb = handles[family][1];
        funcs->pfnResourceCopy(device, unorm, srgb);
        verify_staging_mip_copy(device, funcs, unorm, "sRGB to UNORM byte copy", NULL, family);
        funcs->pfnResourceCopyRegion(device, srgb, region->dst_subresource, region->dst_x,
            region->dst_y, 0, unorm, region->src_subresource, &box);
        verify_staging_mip_copy(device, funcs, srgb, "UNORM to sRGB cross-mip byte copy", region, family);
        assert(core->errors == errors);
    }

    struct staging_mip_allocation *rgba = staging_mip_allocation(before + 2);
    struct staging_mip_allocation *bgra = staging_mip_allocation(before + 3);
    const unsigned rgba_locks = rgba->locks, bgra_locks = bgra->locks;
    funcs->pfnResourceCopy(device, handles[1][0], handles[0][1]);
    assert(core->errors == errors + 1 && core->core_error == E_INVALIDARG);
    funcs->pfnResourceCopyRegion(device, handles[0][1], region->dst_subresource, region->dst_x,
        region->dst_y, 0, handles[1][0], region->src_subresource, &box);
    assert(core->errors == errors + 2 && core->core_error == E_INVALIDARG);
    assert(rgba->locks == rgba_locks && bgra->locks == bgra_locks);
    verify_staging_mip_copy(device, funcs, handles[1][0], "Rejected RGBA to BGRA", NULL, TRUE);
    verify_staging_mip_copy(device, funcs, handles[0][1], "Rejected BGRA to RGBA", region, FALSE);
    for (UINT family = 0; family < ARRAYSIZE(formats); ++family)
        for (UINT variant = 0; variant < 2; ++variant)
            funcs->pfnDestroyResource(device, handles[family][variant]);
    assert(staging_mip_frees == staging_mip_count);
}

static BYTE boundary_pixel(UINT mip, UINT y, UINT byte)
{
    return (BYTE)(37 * mip + 47 * y + 13 * byte + byte / 4);
}

static void test_linear_copy_boundaries(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
    static const struct {
        UINT count;
        D3D10DDI_MIPINFO levels[3];
        UINT pitches[3], offsets[3];
    } cases[] = {
        {1, {{.TexelWidth = 1, .TexelHeight = 1, .TexelDepth = 1}}, {256}, {0}},
        {2, {{.TexelWidth = 1, .TexelHeight = 3, .TexelDepth = 1},
             {.TexelWidth = 1, .TexelHeight = 1, .TexelDepth = 1}}, {256, 256}, {0, 768}},
        {3, {{.TexelWidth = 65, .TexelHeight = 5, .TexelDepth = 1},
             {.TexelWidth = 32, .TexelHeight = 2, .TexelDepth = 1},
             {.TexelWidth = 16, .TexelHeight = 1, .TexelDepth = 1}},
             {512, 256, 256}, {0, 2560, 3072}},
    };
    const unsigned errors = core->errors;
    for (UINT c = 0; c < ARRAYSIZE(cases); ++c) {
        const UINT count = cases[c].count;
        const D3D10DDI_MIPINFO *levels = cases[c].levels;
        D3D10DDIARG_CREATERESOURCE create = {
            .pMipInfoList = levels, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
            .Usage = D3D10_DDI_USAGE_STAGING, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .MipLevels = count, .ArraySize = 1, .SampleDesc = {1, 0},
        };
        osvgpu_umd_resource resources[2];
        const D3D10DDI_HRESOURCE src = {&resources[0]}, dst = {&resources[1]};
        const D3DKMT_HANDLE source = staging_mip_count + 1, destination = source + 1;
        create.MapFlags = D3D10_DDI_CPU_ACCESS_WRITE;
        funcs->pfnCreateResource(device, &create, src, (D3D10DDI_HRTRESOURCE){(HANDLE)61});
        create.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
        funcs->pfnCreateResource(device, &create, dst, (D3D10DDI_HRTRESOURCE){(HANDLE)62});
        struct staging_mip_allocation *from = staging_mip_allocation(source);
        struct staging_mip_allocation *to = staging_mip_allocation(destination);
        BYTE original[4096], expected[4096];
        assert(from->data != to->data && from->desc.allocation_bytes == sizeof(original) &&
            to->desc.allocation_bytes == sizeof(expected));
        memset(original, 0x38, sizeof(original));
        memset(expected, 0xb6, sizeof(expected));
        for (UINT mip = 0; mip < count; ++mip)
            for (UINT y = 0; y < levels[mip].TexelHeight; ++y)
                for (UINT byte = 0; byte < levels[mip].TexelWidth * 4; ++byte) {
                    UINT index = cases[c].offsets[mip] + y * cases[c].pitches[mip] + byte;
                    original[index] = expected[index] = boundary_pixel(mip, y, byte);
                }
        memcpy(from->data, original, sizeof(original));
        staging_copy_trace.source = source;
        staging_copy_trace.destination = destination;
        staging_copy_trace.batches = 0;
        memset(to->data, 0xb6, sizeof(expected));
        funcs->pfnResourceCopy(device, dst, src);
        assert(staging_copy_trace.batches == 1 && !staging_copy_trace.acquired);
        assert(!memcmp(to->data, expected, sizeof(expected)));

        staging_copy_trace.batches = 0;
        memset(to->data, 0xb6, sizeof(expected));
        for (UINT mip = 0; mip < count; ++mip)
            funcs->pfnResourceCopyRegion(device, dst, mip, 0, 0, 0, src, mip, NULL);
        assert(staging_copy_trace.batches == count && !staging_copy_trace.acquired);
        assert(!memcmp(to->data, expected, sizeof(expected)));
        assert(!memcmp(from->data, original, sizeof(original)));
        printf("G02 linear copy %ux%u mips=%u whole=1 region=%u full backing PASS\n",
            levels[0].TexelWidth, levels[0].TexelHeight, count, count);

        if (count == 3) {
            /* Different subresources of the same allocation are legal.
             * Translate a 17x2 box between the 512- and 256-byte rows. */
            const D3D10_DDI_BOX box = {45, 2, 0, 62, 4, 1};
            for (UINT y = 0; y < 2; ++y)
                for (UINT byte = 0; byte < 17 * 4; ++byte)
                    original[2560 + y * 256 + 9 * 4 + byte] =
                        boundary_pixel(0, y + 2, 45 * 4 + byte);
            staging_copy_trace.destination = 0;
            staging_copy_trace.batches = 0;
            funcs->pfnResourceCopyRegion(device, src, 1, 9, 0, 0, src, 0, &box);
            assert(staging_copy_trace.batches == 1 && !staging_copy_trace.acquired);
            assert(!memcmp(from->data, original, sizeof(original)));
            puts("G02 same allocation disjoint mips 512->256 full backing PASS");
        }
        staging_copy_trace.source = 0;
        funcs->pfnDestroyResource(device, dst);
        funcs->pfnDestroyResource(device, src);
    }
    assert(core->errors == errors && staging_mip_frees == staging_mip_count);
}

static void test_linear_copy_import(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
    const unsigned errors = core->errors;
    const D3D10DDI_MIPINFO level = {.TexelWidth = 3, .TexelHeight = 5, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE create = {
        .pMipInfoList = &level, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
    };
    osvgpu_umd_resource resources[3];
    const D3D10DDI_HRESOURCE original = {&resources[0]}, alias = {&resources[1]},
        staging = {&resources[2]};
    const D3DKMT_HANDLE producer = staging_mip_count + 1, opened = producer + 1,
        readback = opened + 1;
    funcs->pfnCreateResource(device, &create, original, (D3D10DDI_HRTRESOURCE){(HANDLE)61});
    struct staging_mip_allocation *backing = staging_mip_allocation(producer);
    assert(backing->desc.pitch == 256 && backing->desc.allocation_bytes == 4096);
    /* Model a runtime alias with its own handle and the creator's backing. */
    const D3D10DDI_HRTRESOURCE alias_runtime = {(HANDLE)62};
    assert(staging_mip_count < ARRAYSIZE(staging_mip_allocations));
    staging_mip_allocations[staging_mip_count++] = (struct staging_mip_allocation){
        .resource = alias_runtime.handle, .desc = backing->desc, .data = backing->data,
    };
    D3DDDI_OPENALLOCATIONINFO info = {
        .hAllocation = opened, .pPrivateDriverData = &backing->desc,
        .PrivateDriverDataSize = sizeof(backing->desc),
    };
    const D3D10DDIARG_OPENRESOURCE open = {
        .NumAllocations = 1, .pOpenAllocationInfo = &info, .hKMResource = {72},
    };
    funcs->pfnOpenResource(device, &open, alias, alias_runtime);
    assert(resources[1].allocation == opened && !resources[1].linear_mip_count &&
        resources[1].usage == D3D10_DDI_USAGE_DEFAULT && !resources[1].pixels);

    create.Usage = D3D10_DDI_USAGE_STAGING;
    create.BindFlags = create.MiscFlags = 0;
    create.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    funcs->pfnCreateResource(device, &create, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)63});
    struct staging_mip_allocation *dst = staging_mip_allocation(readback);
    BYTE expected[4096];
    assert(dst->desc.allocation_bytes == sizeof(expected) && dst->data != backing->data);
    memset(backing->data, 0x4b, sizeof(expected));
    memset(expected, 0xe4, sizeof(expected));
    for (UINT y = 0; y < 5; ++y)
        for (UINT byte = 0; byte < 12; ++byte)
            backing->data[y * 256 + byte] = expected[y * 256 + byte] = boundary_pixel(0, y, byte);
    const D3D10DDI_HRESOURCE sources[] = {original, alias};
    for (UINT i = 0; i < ARRAYSIZE(sources); ++i) {
        memset(dst->data, 0xe4, sizeof(expected));
        staging_copy_trace.source = producer + i;
        staging_copy_trace.destination = readback;
        staging_copy_trace.batches = 0;
        funcs->pfnResourceCopy(device, staging, sources[i]);
        assert(staging_copy_trace.batches == 1 && !staging_copy_trace.acquired);
        assert(!memcmp(dst->data, expected, sizeof(expected)));
    }
    staging_copy_trace.source = 0;
    funcs->pfnDestroyResource(device, staging);
    funcs->pfnDestroyResource(device, alias);
    funcs->pfnDestroyResource(device, original);
    assert(core->errors == errors && staging_mip_frees == staging_mip_count);
    puts("G02 creator and imported single-mip alias to independent staging full backing PASS");
}

static void test_default_array_srv(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const D3D10_1DDI_DEVICEFUNCS *funcs_10_1,
    const struct staging_busy_runtime *core, D3D10DDI_HRESOURCE source)
{
    static const struct {
        D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW range;
        HRESULT status;
    } cases[] = {
        {{.MipLevels = COPY_MIPS, .ArraySize = COPY_SLICES}, DXGI_ERROR_UNSUPPORTED},
        {{.MipLevels = 1, .ArraySize = 1}, DXGI_ERROR_UNSUPPORTED},
        {{.MostDetailedMip = COPY_MIPS - 1, .FirstArraySlice = COPY_SLICES - 1,
            .MipLevels = 1, .ArraySize = 1}, DXGI_ERROR_UNSUPPORTED},
        {{.FirstArraySlice = COPY_SLICES, .MipLevels = 1, .ArraySize = 1}, E_INVALIDARG},
        {{.FirstArraySlice = 1, .MipLevels = 1, .ArraySize = UINT_MAX}, E_INVALIDARG},
        {{.MostDetailedMip = COPY_MIPS, .MipLevels = 1, .ArraySize = 1}, E_INVALIDARG},
        {{.MostDetailedMip = 1, .MipLevels = UINT_MAX, .ArraySize = 1}, E_INVALIDARG},
        {{.MipLevels = 1}, E_INVALIDARG},
        {{.ArraySize = 1}, E_INVALIDARG},
    };
    osvgpu_umd_device *d = osvgpu_device_from_handle(device);
    osvgpu_umd_srv *head = d->srv_list;
    unsigned errors = core->errors;
    const unsigned renders = staging_mip_renders;
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        const D3D10DDIARG_CREATESHADERRESOURCEVIEW args = {
            .hDrvResource = source, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = cases[i].range,
        };
        osvgpu_umd_srv storage = {0};
        const D3D10DDI_HSHADERRESOURCEVIEW view = {&storage};
        const D3D10DDI_HRTSHADERRESOURCEVIEW runtime = {0};
        const SIZE_T expected = cases[i].status == E_INVALIDARG ? (SIZE_T)-1 : sizeof(storage);
        if (funcs_10_1) {
            const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW args_10_1 = {
                .hDrvResource = args.hDrvResource, .Format = args.Format,
                .ResourceDimension = args.ResourceDimension, .Tex2D = args.Tex2D,
            };
            assert(funcs_10_1->pfnCalcPrivateShaderResourceViewSize(device, &args_10_1) == expected);
            assert(core->errors == errors);
            funcs_10_1->pfnCreateShaderResourceView(device, &args_10_1, view, runtime);
        } else {
            assert(funcs->pfnCalcPrivateShaderResourceViewSize(device, &args) == expected);
            assert(core->errors == errors);
            funcs->pfnCreateShaderResourceView(device, &args, view, runtime);
        }
        assert(core->errors == ++errors && core->core_error == cases[i].status);
        assert(d->last_error == cases[i].status && d->srv_list == head && !storage.resource);
        assert(staging_mip_renders == renders);
    }
    printf("D3D10.%u DEFAULT array SRV rejection: %u descriptors PASS\n",
        funcs_10_1 ? 1u : 0u, (unsigned)ARRAYSIZE(cases));
}

static void test_staging_public_array_vector(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const D3D10_1DDI_DEVICEFUNCS *funcs_10_1,
    const struct staging_busy_runtime *core, BOOL default_source)
{
    D3D10DDI_MIPINFO mips[COPY_MIPS] = {0};
    uint32_t pixels[COPY_SLICES * COPY_MIPS][COPY_HEIGHT][COPY_WIDTH + 3] = {0};
    D3D10_DDIARG_SUBRESOURCE_UP initial[ARRAYSIZE(pixels)] = {0};
    for (UINT mip = 0; mip < COPY_MIPS; ++mip) {
        mips[mip].TexelWidth = COPY_WIDTH >> mip;
        mips[mip].TexelHeight = COPY_HEIGHT >> mip;
        mips[mip].TexelDepth = 1;
    }
    for (UINT sub = 0; sub < ARRAYSIZE(initial); ++sub) {
        const D3D10DDI_MIPINFO *mip = &mips[sub % COPY_MIPS];
        for (UINT y = 0; y < mip->TexelHeight; ++y)
            for (UINT x = 0; x < mip->TexelWidth; ++x)
                pixels[sub][y][x] = staging_copy_pixel(sub, x, y);
        initial[sub].pSysMem = pixels[sub];
        initial[sub].SysMemPitch = sizeof(pixels[sub][0]);
    }

    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = mips, .pInitialDataUP = initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_STAGING, .MapFlags = D3D10_DDI_CPU_ACCESS_READ,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .MipLevels = COPY_MIPS, .ArraySize = COPY_SLICES,
    };
    const unsigned before = staging_mip_count, errors = core->errors;
    const D3D10DDI_HRESOURCE source = {&msaa_source}, destination = {&msaa_destination};
    uint32_t stale[COPY_HEIGHT][COPY_WIDTH + 3] = {0};
    if (default_source) {
        args.Usage = D3D10_DDI_USAGE_DEFAULT;
        args.MapFlags = 0;
        args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
        args.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
        initial[COPY_UPDATED_SUBRESOURCE].SysMemPitch = 1; /* any pitch (card #249) */
        assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(osvgpu_umd_resource));
        initial[COPY_UPDATED_SUBRESOURCE].SysMemPitch = sizeof(stale[0]);
        initial[COPY_UPDATED_SUBRESOURCE].pSysMem = stale;
    }
    const char *usage = default_source ? "DEFAULT" : "STAGING";
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_source));
    funcs->pfnCreateResource(device, &args, source, (D3D10DDI_HRTRESOURCE){(HANDLE)44});
    args.Usage = D3D10_DDI_USAGE_STAGING;
    args.BindFlags = 0;
    args.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    args.pInitialDataUP = NULL;
    funcs->pfnCreateResource(device, &args, destination, (D3D10DDI_HRTRESOURCE){(HANDLE)45});
    assert(staging_mip_count == before + 2 && core->errors == errors);
    if (default_source) {
        struct staging_mip_allocation *src = staging_mip_allocation(before + 1);
        struct staging_mip_allocation *dst = staging_mip_allocation(before + 2);
        const BOOL tiled = GetEnvironmentVariableA("OSVGPU_TEST_TILED_ARRAY", NULL, 0) != 0;
        uint32_t raw;
        const UINT raw_offset = 74832; /* NIL layer 1, mip 2, x=4, y=1. */
        assert(dst->desc.allocation_bytes == 106496);
        if (tiled) {
            assert(src->desc.version == OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION &&
                src->desc.flags == (OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
                    (5u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (2u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT)) &&
                src->desc.pitch == 576 && src->desc.allocation_bytes == 81920);
            memcpy(&raw, src->data + raw_offset, sizeof(raw));
            assert(raw == 0);
            memcpy(&raw, src->data + 35328 + 80, sizeof(raw));
            assert(raw == staging_copy_pixel(2, 4, 1));
            const unsigned rejected = core->errors;
            const UINT invalid_subs[] = {COPY_SLICES * COPY_MIPS, UINT_MAX};
            for (UINT i = 0; i < ARRAYSIZE(invalid_subs); ++i) {
                funcs->pfnResourceUpdateSubresourceUP(device, source, invalid_subs[i], NULL,
                    pixels[COPY_UPDATED_SUBRESOURCE], sizeof(stale[0]), 0);
                assert(core->core_error == E_INVALIDARG);
                funcs->pfnResourceCopyRegion(device, destination, 0, 0, 0, 0,
                    source, invalid_subs[i], NULL);
                assert(core->core_error == E_INVALIDARG);
            }
            const D3D10_DDI_BOX outside = {32, 0, 0, 34, 1, 1};
            funcs->pfnResourceUpdateSubresourceUP(device, source, COPY_UPDATED_SUBRESOURCE, &outside,
                pixels[COPY_UPDATED_SUBRESOURCE], sizeof(stale[0]), 0);
            assert(core->core_error == E_INVALIDARG && core->errors == rejected + 5);
            assert(!src->locks && !dst->locks);
        } else {
            assert(src->desc.version == OSVGPU_UMD_RESOURCE_VERSION &&
                !src->desc.flags && src->desc.pitch == 768 &&
                src->desc.allocation_bytes == dst->desc.allocation_bytes);
        }
        funcs->pfnResourceUpdateSubresourceUP(device, source, COPY_UPDATED_SUBRESOURCE, NULL,
            pixels[COPY_UPDATED_SUBRESOURCE], sizeof(stale[0]), 0);
        assert(src->locks == 1 && src->unlocks == 1 && src->write_only && !src->locked);
        if (tiled) {
            memcpy(&raw, src->data + raw_offset, sizeof(raw));
            assert(raw == staging_copy_pixel(COPY_UPDATED_SUBRESOURCE, 4, 1));
            printf("G02 tiled array v3 raw offset %u, slice 1 mip 2, and pre-lock bounds PASS\n", raw_offset);
        }
    }
    const unsigned copy_errors = core->errors;
    for (UINT i = 0; i < ARRAYSIZE(staging_array_copy_regions); ++i) {
        const struct staging_copy_region *region = &staging_array_copy_regions[i];
        printf("%s array ResourceCopyRegion %s (subresources %u -> %u)\n",
            usage, region->label, region->src_subresource, region->dst_subresource);
        staging_copy_trace.source = before + 1;
        staging_copy_trace.destination = before + 2;
        staging_copy_trace.batches = 0;
        staging_copy_attempt(device, funcs, destination, source, NULL);
        assert(staging_copy_trace.batches == 1);
        staging_copy_trace.source = 0;
        verify_staging_copy(device, funcs, destination, COPY_SLICES, "Array ResourceCopy", NULL, FALSE);
        staging_copy_trace.source = before + 1;
        staging_copy_trace.batches = 0;
        staging_copy_attempt(device, funcs, destination, source, region);
        assert(staging_copy_trace.batches == 1);
        staging_copy_trace.source = 0;
        verify_staging_copy(device, funcs, destination, COPY_SLICES,
            "Array ResourceCopyRegion destination", region, FALSE);
        if (default_source)
            staging_copy_attempt(device, funcs, destination, source, NULL);
        verify_staging_copy(device, funcs, default_source ? destination : source, COPY_SLICES,
            "Array source verification", NULL, FALSE);
    }
    assert(core->errors == copy_errors);
    if (default_source)
        test_default_array_srv(device, funcs, funcs_10_1, core, source);
    funcs->pfnDestroyResource(device, destination);
    funcs->pfnDestroyResource(device, source);
    assert(staging_mip_frees == staging_mip_count);
    printf("G02 public %s array readback vector PASS\n", usage);
}

static void test_staging_arrays(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
    static const D3D10DDI_MIPINFO mips[] = {
        {.TexelWidth = 129, .TexelHeight = 5, .TexelDepth = 1},
        {.TexelWidth = 64, .TexelHeight = 2, .TexelDepth = 1},
        {.TexelWidth = 32, .TexelHeight = 1, .TexelDepth = 1},
    };
    const UINT pitches[] = {768, 256, 256};
    const UINT offsets[] = {0, 3840, 4352, 4608, 8448, 8960};
    const DXGI_FORMAT formats[][2] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB},
        {DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB},
    };
    const D3D10_DDI_BOX box = {9, 1, 0, 21, 2, 1};
    for (UINT family = 0; family < ARRAYSIZE(formats); ++family) {
        BYTE pixels[6][5][129 * 4];
        D3D10_DDIARG_SUBRESOURCE_UP initial[6] = {0};
        BYTE expected[12288];
        memset(expected, 0x6d, sizeof(expected));
        for (UINT sub = 0; sub < ARRAYSIZE(initial); ++sub) {
            const UINT mip = sub % ARRAYSIZE(mips);
            initial[sub].pSysMem = pixels[sub];
            initial[sub].SysMemPitch = sizeof(pixels[sub][0]);
            for (UINT y = 0; y < mips[mip].TexelHeight; ++y) {
                for (UINT byte = 0; byte < mips[mip].TexelWidth * 4; ++byte)
                    pixels[sub][y][byte] = (BYTE)(53 * sub + 7 * y + 3 * byte + family);
                memcpy(expected + offsets[sub] + pitches[mip] * y, pixels[sub][y],
                    mips[mip].TexelWidth * 4);
            }
        }
        D3D10DDIARG_CREATERESOURCE args = {
            .pMipInfoList = mips, .pInitialDataUP = initial,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
            .Usage = D3D10_DDI_USAGE_STAGING,
            .MapFlags = D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE,
            .Format = formats[family][1], .MipLevels = 3, .ArraySize = 2,
            .SampleDesc = {1, 0},
        };
        const unsigned before = staging_mip_count, errors = core->errors;
        osvgpu_umd_resource private_resources[3] = {0};
        const D3D10DDI_HRESOURCE src = {&private_resources[0]}, dst = {&private_resources[1]},
            different = {&private_resources[2]};
        /* Subresource 4 is slice 1's 64x2 level: two rows, and a pitch below
         * a row is taken there too (card #249). */
        initial[4].SysMemPitch = 64 * 4 - 1;
        assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(private_resources[0]));
        initial[4].SysMemPitch = sizeof(pixels[4][0]);
        assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(private_resources[0]));
        funcs->pfnCreateResource(device, &args, src, (D3D10DDI_HRTRESOURCE){(HANDLE)40});
        args.Format = formats[family][0];
        args.pInitialDataUP = NULL;
        funcs->pfnCreateResource(device, &args, dst, (D3D10DDI_HRTRESOURCE){(HANDLE)41});
        args.MipLevels = 1;
        args.ArraySize = 6;
        funcs->pfnCreateResource(device, &args, different, (D3D10DDI_HRTRESOURCE){(HANDLE)42});
        assert(staging_mip_count == before + 3 && core->errors == errors);

        struct staging_mip_allocation *source = staging_mip_allocation(before + 1);
        struct staging_mip_allocation *dest = staging_mip_allocation(before + 2);
        struct staging_mip_allocation *other = staging_mip_allocation(before + 3);
        assert(!source->desc.flags && source->desc.format == formats[family][0] &&
            source->desc.width == 129 && source->desc.height == 5 && source->desc.pitch == 768);
        assert(source->desc.allocation_bytes == sizeof(expected) &&
            dest->desc.allocation_bytes == sizeof(expected) && other->desc.allocation_bytes == 24576);
        D3D10DDI_MAPPED_SUBRESOURCE first, last, rejected;
        funcs->pfnStagingResourceMap(device, src, 0, D3D10_DDI_MAP_READ, 0, &first);
        funcs->pfnStagingResourceMap(device, src, 5, D3D10_DDI_MAP_READWRITE, 0, &last);
        assert(first.pData == source->data && first.RowPitch == 768 && first.DepthPitch == 3840);
        assert(last.pData == source->data + offsets[5] && last.RowPitch == 256 &&
            last.DepthPitch == 256 && source->locks == 1);
        for (UINT sub = 0; sub < ARRAYSIZE(initial); ++sub) {
            const UINT mip = sub % ARRAYSIZE(mips);
            for (UINT y = 0; y < mips[mip].TexelHeight; ++y)
                assert(!memcmp(source->data + offsets[sub] + pitches[mip] * y,
                    pixels[sub][y], mips[mip].TexelWidth * 4));
        }
        funcs->pfnStagingResourceMap(device, src, 5, D3D10_DDI_MAP_READ, 0, &rejected);
        assert(!rejected.pData && core->errors == errors + 1 && core->core_error == E_INVALIDARG);
        funcs->pfnResourceCopy(device, dst, src);
        assert(!dest->locks && core->errors == errors + 2 && core->core_error == E_INVALIDARG);
        funcs->pfnStagingResourceUnmap(device, src, 0);
        funcs->pfnStagingResourceUnmap(device, src, 6);
        assert(source->locked);
        ((BYTE *)last.pData)[12] = expected[offsets[5] + 12] = 0x92;
        funcs->pfnStagingResourceUnmap(device, src, 5);
        assert(!source->locked);
        funcs->pfnStagingResourceMap(device, different, 5, D3D10_DDI_MAP_WRITE, 0, &last);
        assert(last.pData == other->data + 5 * 3840 && last.RowPitch == 768);
        funcs->pfnStagingResourceUnmap(device, different, 5);

        BYTE untouched[sizeof(expected)];
        memset(untouched, 0x6d, sizeof(untouched));
        memcpy(dest->data, untouched, sizeof(untouched));
        const unsigned source_locks = source->locks, dest_locks = dest->locks;
        const unsigned source_unlocks = source->unlocks, dest_unlocks = dest->unlocks;
        const unsigned unlock_calls = staging_mip_unlock_calls;
        dest->lock_error = E_ACCESSDENIED;
        funcs->pfnResourceCopy(device, dst, src);
        assert(core->errors == errors + 3 && core->core_error == E_ACCESSDENIED);
        assert(source->locks == source_locks + 1 && dest->locks == dest_locks + 1 &&
            source->unlocks == source_unlocks + 1 && dest->unlocks == dest_unlocks &&
            staging_mip_unlock_calls == unlock_calls + 1 && !source->locked && !dest->locked);
        assert(!memcmp(dest->data, untouched, sizeof(untouched)));
        puts("G02 array whole copy destination lock failure: unchanged backing and source released PASS");

        dest->lock_error = S_OK;
        staging_copy_trace.source = before + 1;
        staging_copy_trace.destination = before + 2;
        staging_copy_trace.destination_before_lock = untouched;
        staging_copy_trace.batches = 0;
        funcs->pfnResourceCopy(device, dst, src);
        assert(staging_copy_trace.batches == 1 && !staging_copy_trace.acquired);
        assert(source->locks == source_locks + 2 && dest->locks == dest_locks + 2);
        assert(!memcmp(dest->data, expected, sizeof(expected)));
        staging_copy_trace.source = 0;
        staging_copy_trace.destination_before_lock = NULL;
        puts("G02 array whole copy retry: one lock pair before writes and full backing PASS");
        funcs->pfnResourceCopyRegion(device, dst, 2, 4, 0, 0, dst, 3, &box);
        memcpy(expected + offsets[2] + 4 * 4, pixels[3][1] + 9 * 4, 12 * 4);
        funcs->pfnResourceCopyRegion(device, dst, 4, 7, 0, 0, src, 0, &box);
        memcpy(expected + offsets[4] + 7 * 4, pixels[0][1] + 9 * 4, 12 * 4);
        assert(!memcmp(dest->data, expected, sizeof(expected)) && core->errors == errors + 3);

        const UINT locks = source->locks + dest->locks + other->locks;
        funcs->pfnResourceCopy(device, different, src);
        assert(core->errors == errors + 4 && core->core_error == E_INVALIDARG);
        funcs->pfnResourceCopyRegion(device, dst, 6, 0, 0, 0, src, 0, &box);
        assert(core->errors == errors + 5 && core->core_error == E_INVALIDARG);
        funcs->pfnResourceCopyRegion(device, dst, 5, 21, 0, 0, src, 3, &box);
        assert(core->errors == errors + 6 && core->core_error == E_INVALIDARG);
        assert(source->locks + dest->locks + other->locks == locks &&
            !memcmp(dest->data, expected, sizeof(expected)));
        funcs->pfnDestroyResource(device, different);
        funcs->pfnDestroyResource(device, dst);
        funcs->pfnDestroyResource(device, src);
        assert(staging_mip_frees == staging_mip_count);
    }

    D3D10DDI_MIPINFO bounds = {.TexelWidth = 2048, .TexelHeight = 1024, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &bounds, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_STAGING, .MapFlags = D3D10_DDI_CPU_ACCESS_READ,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .MipLevels = 1, .ArraySize = 2,
        .SampleDesc = {1, 0},
    };
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(osvgpu_umd_resource));
    osvgpu_umd_resource private_resource = {0};
    const D3D10DDI_HRESOURCE resource = {&private_resource};
    const UINT before = staging_mip_count;
    funcs->pfnCreateResource(device, &args, resource, (D3D10DDI_HRTRESOURCE){(HANDLE)43});
    assert(staging_mip_count == before + 1);
    assert(staging_mip_allocation(before + 1)->desc.allocation_bytes == 16u * 1024 * 1024);
    funcs->pfnDestroyResource(device, resource);
    ++bounds.TexelHeight;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
    bounds.TexelWidth = bounds.TexelHeight = 1;
    args.ArraySize = 32;
    funcs->pfnCreateResource(device, &args, resource, (D3D10DDI_HRTRESOURCE){(HANDLE)43});
    struct staging_mip_allocation *allocation = staging_mip_allocation(staging_mip_count);
    D3D10DDI_MAPPED_SUBRESOURCE mapped;
    funcs->pfnStagingResourceMap(device, resource, 31, D3D10_DDI_MAP_READ, 0, &mapped);
    assert(allocation->desc.allocation_bytes == 8192 && mapped.pData == allocation->data + 7936);
    expect_staging_map_error(device, funcs, core, resource, 32, D3D10_DDI_MAP_READ, E_INVALIDARG);
    funcs->pfnStagingResourceUnmap(device, resource, 31);
    assert(!allocation->locked);
    funcs->pfnDestroyResource(device, resource);
    args.ArraySize = 33;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
    assert(staging_mip_frees == staging_mip_count);
    puts("G02 staging arrays: two slices, odd mips, map lifetime, copy bounds and layout PASS");
}

/* The default path (card #73): the CPU reaches an allocation the GPU was never
 * given through the driver's own pointer, with no LockCb. One the GPU has been
 * given is locked as before. */
static void test_direct_upload(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
    const D3D10DDI_MIPINFO mip = {.TexelWidth = 65, .TexelHeight = 7, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_STAGING,
        .MapFlags = D3D10_DDI_CPU_ACCESS_READ | D3D10_DDI_CPU_ACCESS_WRITE,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {1, 0},
    };
    D3D10DDI_HRESOURCE staging = {&msaa_destination}, texture = {&msaa_source};
    const unsigned errors = core->errors, frees = staging_mip_frees;
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)91});
    struct staging_mip_allocation *upload = staging_mip_allocation(staging_mip_count);
    args.Usage = D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    args.MapFlags = 0;
    funcs->pfnCreateResource(device, &args, texture, (D3D10DDI_HRTRESOURCE){(HANDLE)92});
    struct staging_mip_allocation *target = staging_mip_allocation(staging_mip_count);
    assert(core->errors == errors);

    /* Whatever a lock would report, a write map is not busy and takes none. */
    upload->outstanding = TRUE;
    D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_WRITE,
        D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
    assert(core->errors == errors && mapped.pData == upload->data && mapped.RowPitch == 512);
    for (UINT y = 0; y < 7; ++y)
        for (UINT x = 0; x < 65; ++x)
            ((UINT *)((BYTE *)mapped.pData + y * 512))[x] = 0x5a000000u | y << 8 | x;
    funcs->pfnStagingResourceUnmap(device, staging, 0);
    upload->outstanding = FALSE;
    assert(!upload->locks && !upload->unlocks);

    /* Copy and UpdateSubresource into a texture the GPU was never given. */
    const unsigned unlock_calls = staging_mip_unlock_calls;
    funcs->pfnResourceCopy(device, texture, staging);
    UINT update[7][65] = {{0x11223344}};
    funcs->pfnResourceUpdateSubresourceUP(device, texture, 0, NULL, update,
        sizeof(update[0]), 0);
    assert(core->errors == errors && !upload->locks && !target->locks &&
        staging_mip_unlock_calls == unlock_calls);

    /* A read map still goes through the runtime. */
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_READ, 0, &mapped);
    assert(mapped.pData == upload->data && upload->locks == 1);
    assert(((const UINT *)mapped.pData)[64] == (0x5a000000u | 64));
    funcs->pfnStagingResourceUnmap(device, staging, 0);

    /* Once the GPU has been given the texture, both calls lock it, and only it. */
    osvgpu_resource_from_handle(texture)->gpu_referenced = TRUE;
    funcs->pfnResourceCopy(device, texture, staging);
    assert(core->errors == errors && upload->locks == 1 && target->locks == 1 &&
        target->unlocks == 1 && !target->locked);
    funcs->pfnResourceUpdateSubresourceUP(device, texture, 0, NULL, update,
        sizeof(update[0]), 0);
    assert(core->errors == errors && target->locks == 2 && target->unlocks == 2);

    funcs->pfnDestroyResource(device, texture);
    funcs->pfnDestroyResource(device, staging);
    assert(staging_mip_frees == frees + 2);
    puts("Direct upload: no runtime lock until the GPU is given the allocation PASS");
}

static void test_staging_subresources(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const D3D10_1DDI_DEVICEFUNCS *funcs_10_1,
    const struct staging_busy_runtime *core)
{
    /* What follows checks the lock path, which OSVGPU_DIRECT_UPLOAD=0 selects. */
    osvgpu_umd_device *internal = osvgpu_device_from_handle(device);
    assert(internal->direct_upload);
    internal->direct_upload = FALSE;
    const D3D10DDI_MIPINFO mips[] = {
        {.TexelWidth = 4, .TexelHeight = 4, .TexelDepth = 1},
        {.TexelWidth = 2, .TexelHeight = 2, .TexelDepth = 1},
    };
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = mips, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT,
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET,
        .MiscFlags = D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .MipLevels = 2, .ArraySize = 1,
        .SampleDesc = {1, 0},
    };
    D3D10DDI_HRESOURCE texture = {&msaa_source}, staging = {&msaa_destination};
    args.ArraySize = 2;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
    funcs->pfnCreateResource(device, &args, texture, (D3D10DDI_HRTRESOURCE){(HANDLE)11});
    assert(!staging_mip_count);
    args.ArraySize = 1;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_source));
    funcs->pfnCreateResource(device, &args, texture, (D3D10DDI_HRTRESOURCE){(HANDLE)11});
    assert(staging_mip_count == 1);
    assert((staging_mip_allocation(1)->desc.flags & OSVGPU_UMD_RESOURCE_MIP_MASK)
        >> OSVGPU_UMD_RESOURCE_MIP_SHIFT == 2);

    args.Usage = D3D10_DDI_USAGE_STAGING;
    args.BindFlags = args.MiscFlags = 0;
    args.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    args.ArraySize = 33;
    for (UINT levels = 1; levels <= 2; ++levels) {
        args.MipLevels = levels;
        assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
        funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
        assert(staging_mip_count == 1);
    }
    args.ArraySize = 1;
    args.Format = DXGI_FORMAT_R8G8B8A8_TYPELESS;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
    assert(staging_mip_count == 1);
    args.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_destination));
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
    assert(staging_mip_count == 2);

    const D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = texture, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipSlice = 1, .ArraySize = 1},
    };
    osvgpu_umd_rtv private_view;
    const D3D10DDI_HRENDERTARGETVIEW view = {&private_view};
    assert(funcs->pfnCalcPrivateRenderTargetViewSize(device, &rtv) == sizeof(private_view));
    funcs->pfnCreateRenderTargetView(device, &rtv, view, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    FLOAT red[] = {1, 0, 0, 1};
    staging_mip_reject_render = TRUE;
    funcs->pfnClearRenderTargetView(device, view, red);
    assert(staging_mip_count == 3 && staging_mip_renders == 1);
    const osvgpu_umd_resource_desc *backing = &staging_mip_allocation(3)->desc;
    assert(backing->width == 2 && backing->height == 2 &&
        backing->flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    assert(!funcs->pfnResourceIsStagingBusy(device, staging));
    assert(staging_mip_renders == 1 && staging_mip_nonblocking_exclusive_locks == 1);

    staging_mip_reject_render = FALSE;
    funcs->pfnFlush(device);
    assert(staging_mip_renders == 2 && staging_mip_allocation(3)->outstanding);
    assert(!funcs->pfnResourceIsStagingBusy(device, staging));
    assert(staging_mip_renders == 2 && staging_mip_nonblocking_exclusive_locks == 2 &&
        staging_mip_allocation(3)->outstanding);
    staging_mip_allocation(3)->outstanding = FALSE;

    /* A fresh clear performs the normal backing-to-parent copy. Read both
     * levels through CopyResource and exercise the tiled-to-linear region path. */
    funcs->pfnClearRenderTargetView(device, view, red);
    assert(staging_mip_count == 3 && staging_mip_renders == 3 &&
        !staging_mip_allocation(3)->outstanding);
    funcs->pfnResourceCopy(device, staging, texture);
    const D3D10_DDI_BOX box = {0, 0, 0, 2, 2, 1};
    for (UINT mip = 0; mip < 2; ++mip) {
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        funcs->pfnStagingResourceMap(device, staging, mip, D3D10_DDI_MAP_READ,
            D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
        assert(mapped.pData && mapped.RowPitch == 256 && mapped.DepthPitch == (mip ? 512 : 1024));
        for (unsigned y = 0; y < 2; ++y)
            for (unsigned x = 0; x < 2; ++x) {
                uint32_t pixel;
                memcpy(&pixel, (const BYTE *)mapped.pData + y * mapped.RowPitch + x * 4, 4);
                assert(pixel == (mip ? 0xff0000ffu : 0));
            }
        funcs->pfnStagingResourceUnmap(device, staging, mip);
    }
    funcs->pfnResourceCopyRegion(device, texture, 0, 1, 1, 0, staging, 1, &box);
    const D3D10_DDI_BOX copied_box = {1, 1, 0, 3, 3, 1};
    funcs->pfnResourceCopyRegion(device, staging, 0, 1, 1, 0, texture, 0, &copied_box);
    D3D10DDI_MAPPED_SUBRESOURCE copied;
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_READ, 0, &copied);
    for (UINT y = 0; y < 4; ++y) {
        const UINT *row = (const UINT *)((const BYTE *)copied.pData + y * copied.RowPitch);
        for (UINT x = 0; x < 4; ++x)
            assert(row[x] == (x >= 1 && x < 3 && y >= 1 && y < 3 ? 0xff0000ffu : 0));
    }
    funcs->pfnStagingResourceUnmap(device, staging, 0);
    funcs->pfnDestroyRenderTargetView(device, view);
    funcs->pfnDestroyResource(device, texture);
    assert(staging_mip_frees == 2 && staging_mip_allocation(2)->data);
    funcs->pfnDestroyResource(device, staging);
    assert(staging_mip_frees == 3);
    /* Force different row pitches and a second page required only by the
     * smaller mips. Upload from independently padded source rows. */
    args.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    const D3D10DDI_MIPINFO wide_mips[] = {
        {.TexelWidth = 129, .TexelHeight = 5, .TexelDepth = 1},
        {.TexelWidth = 64, .TexelHeight = 2, .TexelDepth = 1},
        {.TexelWidth = 32, .TexelHeight = 1, .TexelDepth = 1},
    };
    UINT initial0[5][130] = {{0x12345678}};
    UINT initial1[2][65] = {{0x87654321}, {[63] = 0xabcdef01}};
    UINT initial2[32] = {0x11223344};
    D3D10_DDIARG_SUBRESOURCE_UP initial[] = {
        {.pSysMem = initial0, .SysMemPitch = sizeof(initial0[0])},
        {.pSysMem = initial1, .SysMemPitch = sizeof(initial1[0])},
        {.pSysMem = initial2, .SysMemPitch = sizeof(initial2)},
    };
    args.MipLevels = ARRAYSIZE(wide_mips);
    args.pMipInfoList = wide_mips;
    args.pInitialDataUP = initial;
    args.MapFlags |= D3D10_DDI_CPU_ACCESS_WRITE;
    /* Neither the 32x1 level's pitch (card #173) nor a short one on a level
     * with two rows (card #249) is refused. */
    --initial[2].SysMemPitch;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_destination));
    ++initial[2].SysMemPitch;
    initial[1].SysMemPitch = 64 * 4 - 1;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_destination));
    initial[1].SysMemPitch = sizeof(initial1[0]);
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_destination));
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)13});
    assert(staging_mip_count == 4);
    struct staging_mip_allocation *wide = staging_mip_allocation(4);
    assert(!wide->desc.flags && wide->desc.pitch == 768 && wide->desc.allocation_bytes == 8192);

    wide->outstanding = TRUE;
    assert(funcs->pfnResourceIsStagingBusy(device, staging) && !wide->locked);
    D3D10DDI_MAPPED_SUBRESOURCE level0, level1, level2;
    assert(!core->errors);
    funcs->pfnStagingResourceMap(device, staging, 2, D3D10_DDI_MAP_READ,
        D3D10_DDI_MAP_FLAG_DONOTWAIT, &level2);
    assert(!level2.pData && !level2.RowPitch && !level2.DepthPitch && !wide->locked);
    assert(core->errors == 1 && core->core_error == DXGI_DDI_ERR_WASSTILLDRAWING);
    wide->outstanding = FALSE;
    assert(!funcs->pfnResourceIsStagingBusy(device, staging));
    assert(staging_mip_nonblocking_exclusive_locks == 5);

    const D3D10_DDI_BOX pixel_box = {0, 0, 0, 1, 1, 1};
    funcs->pfnResourceCopyRegion(device, staging, 2, 1, 0, 0, staging, 1, &pixel_box);
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_WRITE, 0, &level0);
    funcs->pfnStagingResourceMap(device, staging, 1, D3D10_DDI_MAP_READ, 0, &level1);
    funcs->pfnStagingResourceMap(device, staging, 2, D3D10_DDI_MAP_READ, 0, &level2);
    assert(level0.pData == wide->data && level0.RowPitch == 768 && level0.DepthPitch == 3840);
    assert(level1.pData == wide->data + 3840 && level1.RowPitch == 256 && level1.DepthPitch == 512);
    assert(level2.pData == wide->data + 4352 && level2.RowPitch == 256 && level2.DepthPitch == 256);
    assert(((UINT *)level1.pData)[0] == initial1[0][0]);
    assert(((UINT *)level1.pData)[127] == initial1[1][63]);
    assert(((UINT *)level2.pData)[0] == initial2[0] && ((UINT *)level2.pData)[1] == initial1[0][0]);
    ((UINT *)level0.pData)[1] = 0x43218765;
    funcs->pfnStagingResourceUnmap(device, staging, 0);
    funcs->pfnStagingResourceUnmap(device, staging, 2);
    assert(wide->locked && !funcs->pfnResourceIsStagingBusy(device, staging));
    assert(staging_mip_nonblocking_exclusive_locks == 5);
    funcs->pfnStagingResourceUnmap(device, staging, 1);
    assert(!wide->locked);
    funcs->pfnStagingResourceMap(device, staging, 0, D3D10_DDI_MAP_READ, 0, &level0);
    assert(((UINT *)level0.pData)[0] == initial0[0][0] && ((UINT *)level0.pData)[1] == 0x43218765);
    funcs->pfnDestroyResource(device, staging);
    assert(staging_mip_frees == 4);
    assert(core->errors == 1);
    test_staging_map_lifetime(device, funcs, core, args, staging);
    test_staging_mip_copy(device, funcs, core, FALSE);
    assert(core->errors == 9 && staging_mip_renders == 3 &&
        staging_mip_nonblocking_exclusive_locks == 5);
    puts("BGRA8 staging mip copy and optional primary readback:");
    test_staging_mip_copy(device, funcs, core, TRUE);
    assert(staging_mip_renders == 3 && staging_mip_nonblocking_exclusive_locks == 7);
    test_mandatory_primary_bgra(device, funcs, core);
    test_staging_format_families(device, funcs, core);
    test_linear_copy_boundaries(device, funcs, core);
    test_linear_copy_import(device, funcs, core);
    test_staging_arrays(device, funcs, core);
    test_staging_public_array_vector(device, funcs, funcs_10_1, core, FALSE);
    test_staging_public_array_vector(device, funcs, funcs_10_1, core, TRUE);
    /* Tiled padding crosses 16 MiB, but the original linear layout still fits. */
    D3D10DDI_MIPINFO cap_mip = {.TexelWidth = 305, .TexelHeight = 6553, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE cap_args = {.pMipInfoList = &cap_mip,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_DEFAULT,
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 2};
    osvgpu_umd_resource cap_resource = {0};
    D3D10DDI_HRESOURCE cap_handle = {&cap_resource};
    assert(funcs->pfnCalcPrivateResourceSize(device, &cap_args) == sizeof(cap_resource));
    funcs->pfnCreateResource(device, &cap_args, cap_handle, (D3D10DDI_HRTRESOURCE){(HANDLE)81});
    assert(cap_resource.allocated && cap_resource.desc.version == 1 &&
        cap_resource.linear_array_size == 2 && cap_resource.desc.pitch == 1280 &&
        cap_resource.desc.allocation_bytes == 16u * 1024 * 1024);
    funcs->pfnDestroyResource(device, cap_handle);
    internal->direct_upload = TRUE;
    test_direct_upload(device, funcs, core);
    puts("Staging subresources: linear layout, copies, maps, busy isolation and teardown passed");
}
