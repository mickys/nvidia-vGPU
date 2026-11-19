static osvgpu_umd_resource msaa_source, msaa_destination;
static unsigned msaa_allocations, msaa_deallocations, msaa_clears, msaa_draws;
static unsigned msaa_locks, msaa_unlocks;
static unsigned msaa_resident;
static UINT64 msaa_fence;
static uint8_t msaa_mappings[2][4096];
static struct osvgpu_wddm_draw msaa_command;
static D3DDDI_ALLOCATIONLIST msaa_refs[3];
static D3DDDI_PATCHLOCATIONLIST msaa_patch;
static unsigned msaa_locked;
static HANDLE msaa_resources[2];
static osvgpu_umd_resource_desc msaa_descs[2];

static HRESULT APIENTRY query_msaa(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *args)
{
    assert(handle == (HANDLE)1 && args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info));
    *(osvgpu_umd_adapter_info *)args->pPrivateDriverData = (osvgpu_umd_adapter_info){
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC, .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(osvgpu_umd_adapter_info), .device_id = 0x26b1,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR,
    };
    return S_OK;
}

static HRESULT APIENTRY create_msaa_context(HANDLE handle, D3DDDICB_CREATECONTEXT *args)
{
    assert(handle == (HANDLE)2);
    args->hContext = (HANDLE)3;
    args->pCommandBuffer = &msaa_command;
    args->CommandBufferSize = sizeof(msaa_command);
    args->pAllocationList = msaa_refs;
    args->AllocationListSize = ARRAYSIZE(msaa_refs);
    args->pPatchLocationList = &msaa_patch;
    args->PatchLocationListSize = 1;
    return S_OK;
}

static HRESULT APIENTRY destroy_msaa_context(HANDLE handle, const D3DDDICB_DESTROYCONTEXT *args)
{
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    return S_OK;
}

static HRESULT APIENTRY create_msaa_queue(HANDLE handle, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    assert(handle == (HANDLE)2);
    args->hPagingQueue = 4;
    args->hSyncObject = 5;
    args->FenceValueCPUVirtualAddress = &msaa_fence;
    return S_OK;
}

static HRESULT APIENTRY destroy_msaa_queue(HANDLE handle, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(handle == (HANDLE)2 && args->hPagingQueue == 4);
    return S_OK;
}

static HRESULT APIENTRY resident_msaa(HANDLE handle, D3DDDI_MAKERESIDENT *args)
{
    assert(handle == (HANDLE)2 && args->hPagingQueue == 4 && args->NumAllocations == 1);
    assert(*args->AllocationList == 501 && msaa_resident == 0);
    msaa_resident = 1;
    return S_OK;
}

static HRESULT APIENTRY evict_msaa(HANDLE handle, D3DDDICB_EVICT *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations == 1);
    assert(*args->AllocationList == 501 && msaa_resident == 1);
    msaa_resident = 0;
    return S_OK;
}

static HRESULT APIENTRY unexpected_msaa_escape(HANDLE handle, const D3DDDICB_ESCAPE *args)
{
    (void)handle;
    (void)args;
    assert(!"unexpected escape");
    return E_FAIL;
}

static HRESULT APIENTRY unexpected_msaa_wait(HANDLE handle,
    const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
    (void)handle;
    (void)args;
    assert(!"unexpected paging fence");
    return E_FAIL;
}

/* Independent fixture writer for this fixed 128-byte sample pitch.
 * Each GOB has eight rows and four 16-byte runs per row. */
static void write_msaa_sample(unsigned x, unsigned y, unsigned sample, const uint8_t color[4])
{
    unsigned sx = 2 * x + sample % 2;
    unsigned sy = 2 * y + sample / 2;
    unsigned gob = 2 * (sy / 8) + sx / 16;
    unsigned run = (sx / 4) % 4;
    unsigned row = sy % 8;
    unsigned offset = 512 * gob + 256 * (run / 2) + 128 * (row / 4) +
        64 * (run % 2) + 16 * (row % 4) + 4 * (sx % 4);
    memcpy(msaa_mappings[0] + offset, color, 4);
}
static BOOL msaa_fail_write;

static HRESULT APIENTRY allocate_msaa(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    assert(handle == (HANDLE)2 && msaa_allocations < 2);
    assert(args->NumAllocations == 1 && args->hResource);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(info->PrivateDriverDataSize == sizeof(*desc) && !info->Flags.Primary);
    assert(desc->width == 9 && desc->height == 5 &&
        desc->pitch == (msaa_allocations ? OSVGPU_UMD_ROW_ALIGNMENT : 128));
    assert(desc->flags == (msaa_allocations ? 0 : OSVGPU_UMD_RESOURCE_RGBA8_4X));
    assert(desc->allocation_bytes == 4096);
    assert(desc->user_address == (ULONG_PTR)info->pSystemMem &&
           !(desc->user_address & 4095));
    msaa_resources[msaa_allocations] = args->hResource;
    msaa_descs[msaa_allocations] = *desc;
    memset(msaa_mappings[msaa_allocations], 0xcd, desc->allocation_bytes);
    info->hAllocation = 501 + msaa_allocations++;
    return S_OK;
}

static HRESULT APIENTRY deallocate_msaa(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{
    assert(handle == (HANDLE)2 && msaa_deallocations < 2);
    assert(args->hResource == msaa_resources[msaa_deallocations] && !msaa_locked);
    ++msaa_deallocations;
    return S_OK;
}

static HRESULT APIENTRY clear_msaa(HANDLE handle, D3DDDICB_RENDER *args)
{
    const osvgpu_wddm_command *command = (const void *)&msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3 && msaa_resident);
    assert(args->CommandLength == sizeof(*command) && args->NumAllocations == 1);
    assert(command->operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET &&
        command->allocation_index == 0 && command->width == 9 &&
        command->height == 5 && command->pitch == 128 && command->format == 28);
    assert(msaa_refs[0].hAllocation == 501 &&
        msaa_refs[0].WriteOperation);
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_rgba8_4x_clear(0x100000, command->pitch,
        command->width, command->height, msaa_descs[0].allocation_bytes, command->rgba,
        push, ARRAYSIZE(push), &words) && words);
    const uint32_t expected[] = {0x3f800000, 0, 0x3f800000, 0x3f800000};
    assert(!memcmp(command->rgba, expected, sizeof(expected)));
    uint8_t color[4];
    for (unsigned channel = 0; channel < 4; ++channel)
        color[channel] = command->rgba[channel] ? 255 : 0;
    for (unsigned y = 0; y < command->height; ++y)
        for (unsigned x = 0; x < command->width; ++x)
            for (unsigned sample = 0; sample < 4; ++sample)
                write_msaa_sample(x, y, sample, color);
    ++msaa_clears;
    return S_OK;
}

static HRESULT APIENTRY draw_msaa(HANDLE handle, D3DDDICB_RENDER *args)
{
    const struct osvgpu_wddm_draw *draw = &msaa_command;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3 && msaa_resident);
    assert(args->CommandLength == sizeof(*draw) && args->NumAllocations == 3);
    assert(draw->operation == OSVGPU_WDDM_COMMAND_DRAW && draw->target == 0 &&
        draw->width == 9 && draw->height == 5 && draw->pitch == 128);
    assert(msaa_refs[0].hAllocation == 501 &&
        msaa_refs[0].WriteOperation);
    const osvgpu_umd_resource_desc *target = &msaa_descs[0];
    const struct osvgpu_draw_allocation allocations[] = {
        {0x100000,target->allocation_bytes,target->flags,target->width,target->height,
         target->pitch,target->format},
        {0x110000,4096,OSVGPU_UMD_RESOURCE_BUFFER,240,1,240,0},
        {0x120000,4096,OSVGPU_UMD_RESOURCE_BUFFER,384,1,384,0},
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words;
    assert(!osvgpu_encode_c997_draw(draw, allocations, 3, push,
        OSVGPU_C997_DRAW_MAX_DWORDS, &words));
    assert(words && draw->first == 0 && draw->count == 3 && draw->instances == 1);
    assert(draw->vs < args->NumAllocations && draw->ps < args->NumAllocations);
    assert(msaa_refs[draw->vs].hAllocation == 503 && !msaa_refs[draw->vs].WriteOperation);
    assert(msaa_refs[draw->ps].hAllocation == 504 && !msaa_refs[draw->ps].WriteOperation);
    /* Model the fixture triangle's vertical edge at x=4.5. At x=4 the
     * programmed sample positions select samples 0 and 2. */
    const uint8_t color[] = {0, 255, 0, 255};
    for (unsigned y = 0; y < draw->height; ++y)
        for (unsigned x = 0; x <= 4; ++x)
            for (unsigned sample = 0; sample < 4; ++sample)
                if (x < 4 || sample % 2 == 0)
                    write_msaa_sample(x, y, sample, color);
    ++msaa_draws;
    return S_OK;
}

static HRESULT APIENTRY render_msaa(HANDLE handle, D3DDDICB_RENDER *args)
{
    assert(!args->CommandOffset && !args->NumPatchLocations && !msaa_locked);
    if (msaa_command.operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET) {
        assert(msaa_clears == 0 && msaa_draws == 0);
        return clear_msaa(handle, args);
    }
    assert(msaa_clears == 1 && msaa_draws == 0 && msaa_unlocks == 1);
    return draw_msaa(handle, args);
}

static HRESULT APIENTRY lock_msaa(HANDLE handle, D3DDDICB_LOCK *args)
{
    assert(handle == (HANDLE)2);
    ++msaa_locks;
    assert(msaa_clears == 1 &&
        args->Flags.LockEntire && !args->Flags.DonotWait);
    if (args->hAllocation == 501) {
        assert(args->Flags.ReadOnly && !args->Flags.WriteOnly);
        assert(!msaa_locked);
        msaa_locked = 1;
        args->pData = msaa_mappings[0];
    } else {
        assert(args->hAllocation == 502 && args->Flags.WriteOnly && !args->Flags.ReadOnly);
        if (msaa_fail_write) return E_FAIL;
        assert(msaa_locked == 1);
        msaa_locked = 2;
        args->pData = msaa_mappings[1];
    }
    return S_OK;
}

static HRESULT APIENTRY unlock_msaa(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    assert(handle == (HANDLE)2 && args->NumAllocations == msaa_locked);
    assert(args->phAllocations[0] == 501);
    if (!msaa_fail_write) assert(args->phAllocations[1] == 502);
    msaa_locked = 0;
    ++msaa_unlocks;
    return S_OK;
}

static void check_msaa_resolve(BOOL drawn)
{
    const uint8_t clear[] = {255, 0, 255, 255};
    const uint8_t mixed[] = {128, 128, 128, 255};
    const uint8_t draw[] = {0, 255, 0, 255};
    for (unsigned i = 0; i < sizeof(msaa_mappings[1]); ++i) {
        unsigned y = i / OSVGPU_UMD_ROW_ALIGNMENT;
        unsigned x = (i % OSVGPU_UMD_ROW_ALIGNMENT) / 4;
        const uint8_t *color = drawn && x < 4 ? draw : drawn && x == 4 ? mixed : clear;
        assert(msaa_mappings[1][i] == (y < 5 && x < 9 ? color[i % 4] : 0xcd));
    }
}

static void test_internal_rgba8_4x(PFND3D10DDI_OPENADAPTER open_adapter, BOOL enabled)
{
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_msaa, .pfnDeallocateCb = deallocate_msaa,
        .pfnRenderCb = render_msaa, .pfnLockCb = lock_msaa, .pfnUnlockCb = unlock_msaa,
    };
    callbacks.pfnCreateContextCb = create_msaa_context;
    callbacks.pfnDestroyContextCb = destroy_msaa_context;
    callbacks.pfnCreatePagingQueueCb = create_msaa_queue;
    callbacks.pfnDestroyPagingQueueCb = destroy_msaa_queue;
    callbacks.pfnMakeResidentCb = resident_msaa;
    callbacks.pfnEvictCb = evict_msaa;
    callbacks.pfnEscapeCb = unexpected_msaa_escape;
    callbacks.pfnWaitForSynchronizationObjectFromCpuCb = unexpected_msaa_wait;
    const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_msaa};
    D3D10DDI_ADAPTERFUNCS adapter_funcs;
    D3D10DDIARG_OPENADAPTER open = {
        .hRTAdapter = {(HANDLE)1}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
    };
    assert(open_adapter(&open) == S_OK);
    osvgpu_umd_device device;
    const D3D10DDI_HDEVICE handle = {&device};
    D3D10DDI_DEVICEFUNCS funcs;
    D3D10DDIARG_CREATEDEVICE create = {
        .hRTDevice = {(HANDLE)2}, .Interface = open.Interface, .hDrvDevice = handle,
        .pKTCallbacks = &callbacks, .pDeviceFuncs = &funcs,
    };
    assert(adapter_funcs.pfnCalcPrivateDeviceSize(open.hAdapter, NULL) == sizeof(device));
    assert(adapter_funcs.pfnCreateDevice(open.hAdapter, &create) == S_OK);
    UINT quality = UINT_MAX;
    funcs.pfnCheckMultisampleQualityLevels(handle, DXGI_FORMAT_R8G8B8A8_UNORM, 4, &quality);
    assert(quality == 0);
    const D3D10DDI_HRESOURCE src = {&msaa_source}, dst = {&msaa_destination};
    D3D10DDI_MIPINFO mip = {.TexelWidth = 9, .TexelHeight = 5, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {4, 0},
    };
    UINT support = UINT_MAX;
    funcs.pfnCheckFormatSupport(handle, args.Format, &support);
    assert(support == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
    if (!enabled) {
        assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
        assert(!msaa_allocations);
        funcs.pfnDestroyDevice(handle);
        assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
        puts("RGBA8 4x callback fixture: default build rejected private 4x; public 4x gated");
        return;
    }
    args.SampleDesc.Quality = 1;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    args.SampleDesc.Quality = 0;
    args.BindFlags |= D3D10_DDI_BIND_SHADER_RESOURCE;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    mip.TexelWidth = 4096;
    mip.TexelHeight = 257;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == (SIZE_T)-1);
    mip.TexelHeight = 256;
    assert(funcs.pfnCalcPrivateResourceSize(handle, &args) == sizeof(msaa_source));
    mip.TexelWidth = 9;
    mip.TexelHeight = 5;
    funcs.pfnCreateResource(handle, &args, src, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
    args.SampleDesc.Count = 1;
    args.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    funcs.pfnCreateResource(handle, &args, dst, (D3D10DDI_HRTRESOURCE){(HANDLE)2});
    assert(msaa_allocations == 2);

    osvgpu_umd_rtv view, unbound;
    D3D10DDI_HRENDERTARGETVIEW views[] = {{&view}, {&unbound}};
    const D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = src, .Format = args.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D.ArraySize = 1,
    };
    const D3D10DDI_HDEPTHSTENCILVIEW no_depth = {0};
    funcs.pfnCreateRenderTargetView(handle, &rtv, views[0], (D3D10DDI_HRTRENDERTARGETVIEW){0});
    funcs.pfnCreateRenderTargetView(handle, &rtv, views[1], (D3D10DDI_HRTRENDERTARGETVIEW){0});
    funcs.pfnSetRenderTargets(handle, views, 1, 0, no_depth);
    assert(device.render_targets[0] == &view && device.render_target_count == 1);
    funcs.pfnSetRenderTargets(handle, views, 2, 0, no_depth);
    assert(FAILED(device.last_error) && device.render_target_count == 1);
    funcs.pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 4);
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    funcs.pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, 0);
    assert(osvgpu_build_draw(&device, 3, 0) == S_OK);
    assert(osvgpu_copy_region_now(&device, &msaa_destination, 0, 0, 0, 0,
        &msaa_source, 0, NULL) == E_INVALIDARG);

    funcs.pfnClearRenderTargetView(handle, views[0], (FLOAT[]){1, 0, 1, 1});
    assert(msaa_clears == 1 && device.last_error == S_OK);
    funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
    assert(device.last_error == S_OK && msaa_locks == 2 && msaa_unlocks == 1);
    check_msaa_resolve(FALSE);
    /* Model uploaded programs. The fixture runs the render packet encoder
     * and a software coverage model, so no native instructions run. */
    osvgpu_umd_shader vs = {
        .magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = &device, .stage = OSVGPU_SHADER_VERTEX,
    };
    osvgpu_umd_shader ps = {
        .magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = &device, .stage = OSVGPU_SHADER_PIXEL,
    };
    vs.program_resource = ps.program_resource = (osvgpu_umd_resource){
        .allocated = TRUE, .resident = TRUE, .device = &device,
    };
    vs.program_resource.allocation = 503;
    ps.program_resource.allocation = 504;
    vs.program.code_bytes = 112;
    ps.program.code_bytes = 256;
    vs.program.gprs = ps.program.gprs = 24;
    funcs.pfnVsSetShader(handle, (D3D10DDI_HSHADER){&vs});
    funcs.pfnPsSetShader(handle, (D3D10DDI_HSHADER){&ps});
    funcs.pfnIaSetTopology(handle, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D10_DDI_VIEWPORT viewport = {.Width = 9, .Height = 5, .MaxDepth = 1};
    funcs.pfnSetViewports(handle, 1, 0, &viewport);
    funcs.pfnSetBlendState(handle, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    funcs.pfnDraw(handle, 3, 0);
    assert(msaa_draws == 1 && device.last_error == S_OK);
    msaa_fail_write = TRUE;
    funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
    assert(device.last_error == E_FAIL && msaa_locks == 4 && msaa_unlocks == 2);
    check_msaa_resolve(FALSE);
    msaa_fail_write = FALSE;
    funcs.pfnResourceResolveSubresource(handle, dst, 0, src, 0, args.Format);
    assert(device.last_error == S_OK && msaa_locks == 6 && msaa_unlocks == 3);
    check_msaa_resolve(TRUE);
    assert(((uint8_t *)msaa_destination.pixels)[0] == 0);

    funcs.pfnDestroyResource(handle, src);
    assert(!view.resource && !unbound.resource && !device.render_targets[0]);
    funcs.pfnClearRenderTargetView(handle, views[0], (FLOAT[]){0, 0, 0, 0});
    assert(msaa_clears == 1);
    funcs.pfnDestroyRenderTargetView(handle, views[0]);
    funcs.pfnDestroyRenderTargetView(handle, views[1]);
    funcs.pfnDestroyResource(handle, dst);
    assert(!device.rtv_list && msaa_deallocations == 2 && !msaa_resident && !msaa_locked);
    funcs.pfnDestroyDevice(handle);
    assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
    puts("RGBA8 4x callback fixture: clear and draw each matched 45 pixels and padding; failed lock preserved clear");
}
