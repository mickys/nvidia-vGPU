/* SPDX-License-Identifier: MIT */
/* Reuse the adapter/context setup, but exercise only resources created by
 * the loaded DDI. The fixture owns kernel allocation and scheduler state. */
struct staging_mip_allocation {
    HANDLE resource;
    osvgpu_umd_resource_desc desc;
    BYTE *data;
    BOOL locked, resident, outstanding;
};

static struct staging_mip_allocation staging_mip_allocations[4];
static unsigned staging_mip_count, staging_mip_frees, staging_mip_renders;
static unsigned staging_mip_nonblocking_exclusive_locks;
static BOOL staging_mip_reject_render;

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
    assert(info->PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc));
    struct staging_mip_allocation *allocation = &staging_mip_allocations[staging_mip_count];
    allocation->resource = args->hResource;
    allocation->desc = *(const osvgpu_umd_resource_desc *)info->pPrivateDriverData;
    allocation->data = (BYTE *)info->pSystemMem;
    assert(allocation->data && allocation->desc.user_address == (ULONG_PTR)allocation->data);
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
    assert(allocation && allocation->data && !allocation->locked &&
        !allocation->resident && !allocation->outstanding);
    allocation->data = NULL;
    ++staging_mip_frees;
    return S_OK;
}

static HRESULT APIENTRY resident_staging_mip(HANDLE handle, D3DDDI_MAKERESIDENT *args)
{
    assert(handle == (HANDLE)2 && args->hPagingQueue == 4 && args->NumAllocations == 1);
    struct staging_mip_allocation *allocation = staging_mip_allocation(*args->AllocationList);
    assert(!allocation->resident && !allocation->resource);
    allocation->resident = TRUE;
    return S_OK;
}

static HRESULT APIENTRY evict_staging_mip(HANDLE handle, D3DDDICB_EVICT *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations == 1);
    struct staging_mip_allocation *allocation = staging_mip_allocation(*args->AllocationList);
    assert(allocation->resident && !allocation->outstanding);
    allocation->resident = FALSE;
    return S_OK;
}

static HRESULT APIENTRY render_staging_mip(HANDLE handle, D3DDDICB_RENDER *args)
{
    osvgpu_wddm_command command;
    memcpy(&command, &msaa_command, sizeof(command));
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    assert(args->CommandLength == sizeof(command) && args->NumAllocations == 1);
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
    if (args->Flags.DonotWait && !args->Flags.ReadOnly && !args->Flags.WriteOnly) {
        assert(args->hAllocation == 2 || args->hAllocation == 4);
        ++staging_mip_nonblocking_exclusive_locks;
    }
    if (allocation->outstanding && args->Flags.DonotWait)
        return D3DDDIERR_WASSTILLDRAWING;
    allocation->outstanding = FALSE;
    allocation->locked = TRUE;
    args->pData = allocation->data;
    return S_OK;
}

static HRESULT APIENTRY unlock_staging_mip(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations >= 1 && args->NumAllocations <= 2);
    for (unsigned i = 0; i < args->NumAllocations; ++i) {
        struct staging_mip_allocation *allocation = staging_mip_allocation(args->phAllocations[i]);
        assert(allocation->locked);
        allocation->locked = FALSE;
    }
    return S_OK;
}

static void test_staging_subresources(D3D10DDI_HDEVICE device,
    const D3D10DDI_DEVICEFUNCS *funcs, const struct staging_busy_runtime *core)
{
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
    args.ArraySize = 2;
    for (UINT levels = 1; levels <= 2; ++levels) {
        args.MipLevels = levels;
        assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
        funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
        assert(staging_mip_count == 1);
    }
    args.ArraySize = 1;
    args.Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
    assert(staging_mip_count == 1);
    args.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == sizeof(msaa_destination));
    funcs->pfnCreateResource(device, &args, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)12});
    assert(staging_mip_count == 2);

    const D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = texture, .Format = args.Format,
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
    --initial[2].SysMemPitch;
    assert(funcs->pfnCalcPrivateResourceSize(device, &args) == (SIZE_T)-1);
    ++initial[2].SysMemPitch;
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
    puts("Staging subresources: linear layout, copies, maps, busy isolation and teardown passed");
}
