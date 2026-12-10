/* SPDX-License-Identifier: MIT */
static HRESULT copy_lock_error = E_OUTOFMEMORY;
static BYTE copy_src[192], copy_dst[256];
static unsigned copy_locks, copy_unlocks, copy_outstanding, copy_fail_lock, copy_null_lock;
static BOOL copy_fail_unlock, copy_render_seen, copy_expect_nowait;
static D3DKMT_HANDLE copy_locked[2];
static HRESULT APIENTRY copy_test_render(HANDLE h, D3DDDICB_RENDER *r)
{
    (void)h; (void)r; assert(!copy_locks); copy_render_seen=TRUE;
    for(unsigned i=0;i<sizeof(copy_src);i++)copy_src[i]=(BYTE)(i+7);
    return S_OK;
}
static HRESULT APIENTRY copy_test_lock(HANDLE h, D3DDDICB_LOCK *r)
{
    (void)h; copy_locks++; assert(r->Flags.LockEntire);
    assert(r->Flags.DonotWait == copy_expect_nowait);
    if(copy_locks==copy_fail_lock)return copy_lock_error;
    assert(r->hAllocation==101 || r->hAllocation==102);
    if(r->hAllocation==101 || copy_expect_nowait)
        assert(r->Flags.ReadOnly && !r->Flags.WriteOnly);
    else assert(r->Flags.WriteOnly && !r->Flags.ReadOnly);
    r->pData=copy_locks==copy_null_lock?NULL:r->hAllocation==101?copy_src:copy_dst;
    assert(copy_outstanding < ARRAYSIZE(copy_locked));
    copy_locked[copy_outstanding++] = r->hAllocation;
    return S_OK;
}
static HRESULT APIENTRY copy_test_unlock(HANDLE h, const D3DDDICB_UNLOCK *r)
{
    (void)h; assert(r->NumAllocations==copy_outstanding);
    for(UINT i=0;i<r->NumAllocations;i++)
        assert(r->phAllocations[i]==copy_locked[i]);
    copy_outstanding=0;copy_unlocks++;return copy_fail_unlock?E_FAIL:S_OK;
}
static void copy_reset(void)
{
    copy_lock_error=E_OUTOFMEMORY;
    copy_locks=copy_unlocks=copy_outstanding=copy_fail_lock=copy_null_lock=0;
    copy_fail_unlock=copy_render_seen=copy_expect_nowait=FALSE;
    for(unsigned i=0;i<sizeof(copy_src);i++)copy_src[i]=(BYTE)i;
    memset(copy_dst,0xa5,sizeof(copy_dst));
}
static BYTE copy_command[4096];
static D3DDDI_ALLOCATIONLIST copy_allocations[8];
static D3DDDI_PATCHLOCATIONLIST copy_patches[8];
static UINT64 copy_fence;
static HRESULT APIENTRY copy_create_context(HANDLE h,D3DDDICB_CREATECONTEXT *a)
{ (void)h; a->hContext=(HANDLE)1; a->pCommandBuffer=copy_command; a->CommandBufferSize=sizeof(copy_command); a->pAllocationList=copy_allocations; a->AllocationListSize=ARRAYSIZE(copy_allocations); a->pPatchLocationList=copy_patches; a->PatchLocationListSize=ARRAYSIZE(copy_patches); return S_OK; }
static HRESULT APIENTRY copy_destroy_context(HANDLE h,const D3DDDICB_DESTROYCONTEXT *a)
{ (void)h; (void)a; return S_OK; }
static HRESULT APIENTRY copy_create_queue(HANDLE h,D3DDDICB_CREATEPAGINGQUEUE *a)
{ (void)h; a->hPagingQueue=1; a->hSyncObject=2; a->FenceValueCPUVirtualAddress=&copy_fence; return S_OK; }
static HRESULT APIENTRY copy_destroy_queue(HANDLE h,const D3DDDI_DESTROYPAGINGQUEUE *a)
{ (void)h; (void)a; return S_OK; }
static HRESULT APIENTRY copy_unused_callback(HANDLE h,void *a)
{ (void)h; (void)a; assert(!"unexpected callback"); return E_FAIL; }
static void APIENTRY copy_set_error(D3D10DDI_HRTCORELAYER h,HRESULT error)
{ (void)h; (void)error; }
static void test_resource_copies(void)
{
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE h={&d};
    D3DDDI_DEVICECALLBACKS cb={0};cb.pfnLockCb=copy_test_lock;
    cb.pfnUnlockCb=copy_test_unlock;cb.pfnRenderCb=copy_test_render;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;
    osvgpu_umd_resource src={0},dst={0};
    src.magic=dst.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    src.device=dst.device=&d;src.allocated=dst.allocated=TRUE;
    src.allocation=101;dst.allocation=102;src.usage=D3D10_DDI_USAGE_STAGING;
    dst.usage=D3D10_DDI_USAGE_DEFAULT;
    src.desc.width=dst.desc.width=4;src.desc.height=dst.desc.height=3;
    src.desc.pitch=32;dst.desc.pitch=40;src.desc.allocation_bytes=96;dst.desc.allocation_bytes=120;
    src.desc.format=dst.desc.format=DXGI_FORMAT_B8G8R8A8_UNORM;
    D3D10DDI_HRESOURCE sh={&src},dh={&dst};
    PFND3D10DDI_RESOURCECOPYREGION region=osvgpu_copy_region;
    D3D10_DDI_BOX box={1,1,0,3,3,1};
    copy_reset();region(h,dh,0,2,0,0,sh,0,&box);
    assert(d.last_error==S_OK && copy_locks==2 && copy_unlocks==1 && !copy_outstanding);
    for(unsigned i=0;i<sizeof(copy_dst);i++){
        unsigned row=i/40,col=i%40;
        assert(copy_dst[i]==(row<2 && col>=8 && col<16?copy_src[(row+1)*32+col-4]:0xa5));
    }
    src.desc.format=dst.desc.format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    copy_reset();
    region(h,dh,0,2,0,0,sh,0,&box);
    assert(d.last_error==S_OK && copy_locks==2 && copy_unlocks==1 && !copy_outstanding);
    for(unsigned i=0;i<sizeof(copy_dst);i++){
        const unsigned row=i/40,col=i%40;
        assert(copy_dst[i]==(row<2 && col>=16 && col<32?copy_src[(row+1)*32+col-8]:0xa5));
    }
    src.desc.format=dst.desc.format=DXGI_FORMAT_B8G8R8A8_UNORM;
    /* Deferred-to-Map copies would wrongly observe this subsequent source write. */
    copy_reset();osvgpu_copy_resource(h,dh,sh);assert(d.last_error==S_OK);
    memset(copy_src,0x42,sizeof(copy_src));
    for(unsigned row=0;row<3;row++)for(unsigned col=0;col<16;col++)
        assert(copy_dst[row*40+col]==row*32+col);
    src.desc.format=dst.desc.format=DXGI_FORMAT_R10G10B10A2_UNORM;
    copy_reset();
    const uint32_t packed=0x6ff20100u;
    memcpy(copy_src+32+4,&packed,sizeof(packed));
    region(h,dh,0,2,0,0,sh,0,&box);
    assert(d.last_error==S_OK && copy_locks==2 && copy_unlocks==1);
    assert(!memcmp(copy_dst+8,&packed,sizeof(packed)));
    assert(copy_dst[7]==0xa5 && copy_dst[16]==0xa5);
    osvgpu_umd_adapter adapter={0};
    osvgpu_umd_device published_device;
    D3D10DDI_DEVICEFUNCS published_table={0};
    D3D10DDI_CORELAYER_DEVICECALLBACKS published_core={0};
    D3DDDI_DEVICECALLBACKS callbacks={0};
    published_core.pfnSetErrorCb=copy_set_error;
    callbacks.pfnAllocateCb=(void *)copy_unused_callback;
    callbacks.pfnDeallocateCb=(void *)copy_unused_callback;
    callbacks.pfnEscapeCb=(void *)copy_unused_callback;
    callbacks.pfnRenderCb=copy_test_render;
    callbacks.pfnLockCb=copy_test_lock;
    callbacks.pfnUnlockCb=copy_test_unlock;
    callbacks.pfnCreateContextCb=copy_create_context;
    callbacks.pfnDestroyContextCb=copy_destroy_context;
    callbacks.pfnCreatePagingQueueCb=copy_create_queue;
    callbacks.pfnDestroyPagingQueueCb=copy_destroy_queue;
    callbacks.pfnMakeResidentCb=(void *)copy_unused_callback;
    callbacks.pfnEvictCb=(void *)copy_unused_callback;
    callbacks.pfnWaitForSynchronizationObjectFromCpuCb=(void *)copy_unused_callback;
    D3D10DDIARG_CREATEDEVICE create={0};
    create.hDrvDevice.pDrvPrivate=&published_device;
    create.hRTDevice.handle=(HANDLE)1;
    create.Interface=D3D10_0_7_DDI_INTERFACE_VERSION;
    create.pKTCallbacks=&callbacks;
    create.pUMCallbacks=&published_core;
    create.pDeviceFuncs=&published_table;
    D3D10DDI_HADAPTER ah={&adapter};
    assert(osvgpu_create_device(ah,&create)==S_OK);
    const D3D10DDI_DEVICEFUNCS *published=&published_table;
    D3D10DDI_HDEVICE published_handle={&published_device};
    src.device=dst.device=&published_device;
    assert(published->pfnResourceCopy && published->pfnResourceCopyRegion);
    const DXGI_FORMAT rgba[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB};
    const DXGI_FORMAT bgra[]={DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM_SRGB};
    const DXGI_FORMAT *families[]={rgba,bgra};
    const D3D10_DDI_BOX color_box={1,1,0,3,3,1};
    for(unsigned family=0;family<2;family++)for(unsigned direction=0;direction<2;direction++)
    for(unsigned usage=0;usage<3;usage++)for(unsigned boxed=0;boxed<2;boxed++){
        src.format=families[family][direction];
        dst.format=families[family][1-direction];
        src.desc.format=osvgpu_rgba8_storage_format(src.format);
        dst.desc.format=osvgpu_rgba8_storage_format(dst.format);
        assert(src.desc.format==dst.desc.format);
        src.usage=usage==1?D3D10_DDI_USAGE_STAGING:D3D10_DDI_USAGE_DEFAULT;
        dst.usage=usage==0?D3D10_DDI_USAGE_STAGING:D3D10_DDI_USAGE_DEFAULT;
        copy_reset();
        if(boxed)published->pfnResourceCopyRegion(published_handle,dh,0,2,0,0,sh,0,&color_box);
        else published->pfnResourceCopy(published_handle,dh,sh);
        if(published_device.last_error!=S_OK || copy_locks!=2 || copy_unlocks!=1 || copy_outstanding)
            fprintf(stderr,"copy family=%u direction=%u usage=%u boxed=%u hr=%lx locks=%u unlocks=%u outstanding=%u\n",family,direction,usage,boxed,(unsigned long)published_device.last_error,copy_locks,copy_unlocks,copy_outstanding);
        assert(published_device.last_error==S_OK && copy_locks==2 && copy_unlocks==1 && !copy_outstanding);
        for(unsigned i=0;i<sizeof(copy_dst);i++){
            unsigned row=i/40,col=i%40;
            BYTE expected=0xa5;
            if(boxed && row<2 && col>=8 && col<16)
                expected=copy_src[(row+1)*32+col-4];
            if(!boxed && row<3 && col<16)
                expected=copy_src[row*32+col];
            assert(copy_dst[i]==expected);
        }
        dst.format=families[1-family][1-direction];
        dst.desc.format=osvgpu_rgba8_storage_format(dst.format);
        assert(src.desc.format!=dst.desc.format);
        copy_reset();
        if(boxed)published->pfnResourceCopyRegion(published_handle,dh,0,2,0,0,sh,0,&color_box);
        else published->pfnResourceCopy(published_handle,dh,sh);
        assert(published_device.last_error==E_INVALIDARG && !copy_locks && !copy_unlocks);
    }
    src.device=dst.device=&d;
    src.usage=D3D10_DDI_USAGE_STAGING;
    dst.usage=D3D10_DDI_USAGE_DEFAULT;
    src.desc.format=dst.desc.format=DXGI_FORMAT_B8G8R8A8_UNORM;
    BYTE command[4];D3DDDI_ALLOCATIONLIST refs[1];
    d.context_created=TRUE;d.context=(HANDLE)1;d.command_buffer=command;d.command_buffer_size=4;
    d.allocation_list=refs;d.allocation_list_size=1;d.pending_allocations=1;d.pending_command_bytes=4;
    copy_reset();d.render_pending=TRUE;osvgpu_copy_resource(h,dh,sh);
    assert(d.last_error==S_OK && copy_render_seen && !d.render_pending);
    assert(copy_dst[0]==7 && copy_dst[40]==39);
    copy_reset();region(h,dh,0,UINT_MAX,0,0,sh,0,&box);assert(FAILED(d.last_error));
    region(h,dh,1,0,0,0,sh,0,&box);assert(FAILED(d.last_error));
    box.left=-1;region(h,dh,0,0,0,0,sh,0,&box);assert(FAILED(d.last_error));box.left=1;
    box.right=5;region(h,dh,0,0,0,0,sh,0,&box);assert(FAILED(d.last_error));box.right=3;
    src.desc.allocation_bytes=95;region(h,dh,0,0,0,0,sh,0,&box);assert(FAILED(d.last_error));src.desc.allocation_bytes=96;
    src.mapped=TRUE;region(h,dh,0,0,0,0,sh,0,&box);assert(FAILED(d.last_error));src.mapped=FALSE;
    dst.usage=D3D10_DDI_USAGE_IMMUTABLE;region(h,dh,0,0,0,0,sh,0,&box);assert(FAILED(d.last_error));dst.usage=D3D10_DDI_USAGE_DEFAULT;
    region(h,sh,0,0,0,0,sh,0,&box);assert(FAILED(d.last_error));
    assert(!copy_locks && !copy_unlocks && copy_dst[0]==0xa5);
    box.right=box.left;region(h,dh,0,0,0,0,sh,0,&box);assert(d.last_error==S_OK && !copy_locks);
    box.right=0;region(h,dh,0,0,0,0,sh,0,&box);assert(d.last_error==S_OK && !copy_locks);
    box=(D3D10_DDI_BOX){0,0,1,1,1,1};region(h,dh,0,0,0,0,sh,0,&box);assert(d.last_error==S_OK && !copy_locks);
    for(unsigned fail=1;fail<=2;fail++){
        copy_reset();copy_fail_lock=fail;osvgpu_copy_resource(h,dh,sh);
        assert(d.last_error==E_OUTOFMEMORY && !copy_outstanding && copy_unlocks==fail-1);
        copy_reset();copy_null_lock=fail;osvgpu_copy_resource(h,dh,sh);
        assert(d.last_error==E_FAIL && !copy_outstanding && copy_unlocks==1);
    }
    copy_reset();copy_fail_lock=2;copy_fail_unlock=TRUE;osvgpu_copy_resource(h,dh,sh);
    assert(d.last_error==E_OUTOFMEMORY && !copy_outstanding);
    copy_reset();copy_fail_unlock=TRUE;osvgpu_copy_resource(h,dh,sh);
    assert(d.last_error==E_FAIL && !copy_outstanding);
    src.desc.flags=dst.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;
    src.desc.width=dst.desc.width=32;src.desc.height=dst.desc.height=1;
    src.desc.format=dst.desc.format=0;
    box=(D3D10_DDI_BOX){4,0,0,12,1,1};
    copy_reset();region(h,dh,0,16,0,0,sh,0,&box);
    assert(d.last_error==S_OK && !memcmp(copy_dst+16,copy_src+4,8));
    assert(copy_dst[15]==0xa5 && copy_dst[24]==0xa5);
    /* The staging texture upload used by DirectComposition must admit WRITE. */
    D3DDDI_DEVICECALLBACKS map_cb={0};map_cb.pfnLockCb=update_lock;map_cb.pfnUnlockCb=update_unlock;
    d.callbacks=&map_cb;src.allocation=777;src.desc.flags=0;src.map_flags=D3D10_DDI_CPU_ACCESS_WRITE;
    D3D10DDI_MAPPED_SUBRESOURCE mapped={0};
    unsigned before=update_locks;
    osvgpu_resource_map(h,sh,0,D3D10_DDI_MAP_WRITE,0,&mapped);
    assert(d.last_error==S_OK && src.mapped && mapped.pData==update_memory);
    osvgpu_resource_unmap(h,sh,0);assert(!src.mapped && update_locks==before+1);
    osvgpu_resource_map(h,sh,0,D3D10_DDI_MAP_READ,0,&mapped);
    assert(FAILED(d.last_error) && !mapped.pData && update_locks==before+1);
    d.callbacks=&cb;src.allocation=101;src.map_flags=D3D10_DDI_CPU_ACCESS_READ;
    copy_reset();copy_null_lock=1;copy_expect_nowait=TRUE;
    osvgpu_resource_map(h,sh,0,D3D10_DDI_MAP_READ,D3D10_DDI_MAP_FLAG_DONOTWAIT,&mapped);
    assert(d.last_error==E_FAIL && !src.mapped && !mapped.pData && !copy_outstanding && copy_unlocks==1);
    /* Runtime lock contention must remain a retryable D3D10 Map result. */
    D3D10DDI_CORELAYER_DEVICECALLBACKS core={0};
    core.pfnSetErrorCb=present_error_test;d.core_callbacks=&core;
    copy_reset();copy_fail_lock=1;copy_lock_error=D3DDDIERR_WASSTILLDRAWING;
    copy_expect_nowait=TRUE;present_allocation_error=S_OK;
    osvgpu_resource_map(h,sh,0,D3D10_DDI_MAP_READ,D3D10_DDI_MAP_FLAG_DONOTWAIT,&mapped);
    assert(d.last_error==DXGI_DDI_ERR_WASSTILLDRAWING);
    assert(present_allocation_error==DXGI_DDI_ERR_WASSTILLDRAWING);
    assert(!src.mapped && !mapped.pData && !copy_outstanding && !copy_unlocks);

    /* An offscreen clear's queued work must be submitted before the CPU copy.
     * Flush then has nothing left to submit. A busy Map must leave the staging
     * texture eligible for a second nonblocking attempt. */
    src.usage = D3D10_DDI_USAGE_DEFAULT;
    dst.usage = D3D10_DDI_USAGE_STAGING;
    dst.map_flags = D3D10_DDI_CPU_ACCESS_READ;
    src.desc.flags = dst.desc.flags = 0;
    src.desc.width = dst.desc.width = 4;
    src.desc.height = dst.desc.height = 3;
    src.desc.format = dst.desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    copy_reset();
    d.render_pending = TRUE;
    osvgpu_copy_resource(h, dh, sh);
    assert(d.last_error == S_OK && copy_render_seen && !d.render_pending);
    assert(copy_locks == 2 && copy_unlocks == 1 && !copy_outstanding);
    osvgpu_flush(h);
    assert(!d.render_pending && copy_locks == 2 && copy_unlocks == 1);

    copy_expect_nowait = TRUE;
    copy_fail_lock = 3;
    copy_lock_error = D3DDDIERR_WASSTILLDRAWING;
    present_allocation_error = S_OK;
    osvgpu_resource_map(h, dh, 0, D3D10_DDI_MAP_READ, D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
    assert(d.last_error == DXGI_DDI_ERR_WASSTILLDRAWING);
    assert(present_allocation_error == DXGI_DDI_ERR_WASSTILLDRAWING);
    assert(!dst.mapped && !mapped.pData && !mapped.RowPitch && !mapped.DepthPitch);
    assert(copy_locks == 3 && copy_unlocks == 1 && !copy_outstanding);

    present_allocation_error = S_OK;
    osvgpu_resource_map(h, dh, 0, D3D10_DDI_MAP_READ, D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
    assert(d.last_error == S_OK && present_allocation_error == S_OK && dst.mapped);
    assert(mapped.pData == copy_dst && mapped.RowPitch == 40 && mapped.DepthPitch == 120);
    for (unsigned row = 0; row < 3; ++row)
        for (unsigned col = 0; col < 16; ++col)
            assert(((BYTE *)mapped.pData)[row * mapped.RowPitch + col] == row * 32 + col + 7);
    osvgpu_resource_unmap(h, dh, 0);
    assert(d.last_error == S_OK && !dst.mapped && !copy_outstanding);
    assert(copy_locks == 4 && copy_unlocks == 2);
    puts("Staging copy, Flush, busy Map, and nonblocking retry passed");
}

struct staging_busy_runtime {
    HRESULT lock_status, unlock_status, core_error;
    BOOL map_call, null_data, locked;
    unsigned locks, unlocks, errors;
    D3DKMT_HANDLE locked_handle;
    BYTE bytes[16];
};

static HRESULT APIENTRY staging_busy_lock(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct staging_busy_runtime *runtime = handle;
    D3DDDICB_LOCKFLAGS flags = {0};
    flags.LockEntire = flags.DonotWait = TRUE;
    flags.ReadOnly = runtime->map_call;
    assert(lock->Flags.Value == flags.Value && lock->hAllocation == 101);
    assert(!lock->pData && !runtime->locked);
    ++runtime->locks;
    if (FAILED(runtime->lock_status))
        return runtime->lock_status;
    lock->hAllocation = runtime->map_call ? 101 : 102;
    lock->pData = runtime->null_data ? NULL : runtime->bytes;
    runtime->locked_handle = lock->hAllocation;
    runtime->locked = TRUE;
    return S_OK;
}

static HRESULT APIENTRY staging_busy_unlock(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    struct staging_busy_runtime *runtime = handle;
    assert(runtime->locked && unlock->NumAllocations == 1);
    assert(unlock->phAllocations[0] == runtime->locked_handle);
    ++runtime->unlocks;
    if (SUCCEEDED(runtime->unlock_status))
        runtime->locked = FALSE;
    return runtime->unlock_status;
}

static HRESULT APIENTRY staging_busy_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    (void)handle;
    (void)render;
    assert(!"Staging busy query submitted work");
    return E_FAIL;
}

static void APIENTRY staging_busy_error(D3D10DDI_HRTCORELAYER core, HRESULT status)
{
    struct staging_busy_runtime *runtime = core.handle;
    runtime->core_error = status;
    ++runtime->errors;
}

static void test_staging_busy(const D3D10DDI_DEVICEFUNCS *funcs)
{
    const PFND3D10DDI_RESOURCEISSTAGINGBUSY busy = funcs->pfnResourceIsStagingBusy;
    assert(busy);
    struct staging_busy_runtime runtime = {0};
    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnRenderCb = staging_busy_render,
        .pfnLockCb = staging_busy_lock,
        .pfnUnlockCb = staging_busy_unlock,
    };
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = staging_busy_error};
    D3DDDI_ALLOCATIONLIST references[] = {{.hAllocation = 200}, {.hAllocation = 101}};
    BYTE command[4] = {0};
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .callbacks = &callbacks, .core_callbacks = &core,
        .runtime_device = {&runtime}, .runtime_core = {&runtime},
        .context_created = TRUE, .context = (HANDLE)1,
        .command_buffer = command, .command_buffer_size = sizeof(command),
        .allocation_list = references, .allocation_list_size = ARRAYSIZE(references),
        .pending_command_bytes = sizeof(command), .pending_allocations = ARRAYSIZE(references),
        .render_pending = TRUE,
    };
    osvgpu_umd_resource resource = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device,
        .allocation = 101, .allocated = TRUE, .usage = D3D10_DDI_USAGE_STAGING,
        .map_flags = D3D10_DDI_CPU_ACCESS_WRITE,
        .desc = {.pitch = 16, .allocation_bytes = sizeof(runtime.bytes)},
    };
    const D3D10DDI_HDEVICE h = {&device};
    const D3D10DDI_HRESOURCE r = {&resource};

    assert(busy(h, r) && !runtime.locks && !runtime.unlocks && !runtime.errors);
    assert(device.render_pending && device.pending_allocations == ARRAYSIZE(references));
    references[1].hAllocation = 201;
    assert(!busy(h, r) && runtime.locks == 1 && runtime.unlocks == 1);
    assert(device.render_pending && !resource.mapped && !runtime.locked);
    assert(resource.allocation == 101 && !runtime.errors);
    device.render_pending = FALSE;

    runtime.lock_status = D3DDDIERR_WASSTILLDRAWING;
    assert(busy(h, r) && runtime.locks == 2 && runtime.unlocks == 1);
    assert(!runtime.locked && !runtime.errors && device.last_error == S_OK);

    runtime.lock_status = S_OK;
    runtime.map_call = TRUE;
    resource.map_flags = D3D10_DDI_CPU_ACCESS_READ;
    D3D10DDI_MAPPED_SUBRESOURCE mapping = {0};
    funcs->pfnStagingResourceMap(h, r, 0, D3D10_DDI_MAP_READ,
        D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapping);
    assert(mapping.pData == runtime.bytes && mapping.RowPitch == 16 && mapping.DepthPitch == 16);
    assert(!busy(h, r) && runtime.locks == 3 && runtime.unlocks == 1);
    assert(resource.mapped && runtime.locked && !runtime.errors);
    funcs->pfnStagingResourceUnmap(h, r, 0);
    assert(!resource.mapped && !runtime.locked && runtime.unlocks == 2);
    runtime.map_call = FALSE;
    assert(!busy(h, r) && runtime.locks == 4 && runtime.unlocks == 3);

    runtime.lock_status = E_FAIL;
    assert(busy(h, r) && runtime.locks == 5 && runtime.unlocks == 3);
    assert(runtime.errors == 1 && runtime.core_error == D3DDDIERR_DEVICEREMOVED && !runtime.locked);
    runtime.lock_status = S_OK;
    runtime.null_data = TRUE;
    assert(busy(h, r) && runtime.locks == 6 && runtime.unlocks == 4);
    assert(runtime.errors == 2 && !runtime.locked && !resource.mapped);
    runtime.null_data = FALSE;

    resource.allocated = FALSE;
    assert(busy(h, r) && runtime.errors == 3 && runtime.locks == 6);
    resource.allocated = TRUE;
    runtime.unlock_status = E_FAIL;
    assert(busy(h, r) && runtime.locks == 7 && runtime.unlocks == 5);
    assert(runtime.errors == 4 && device.last_error == D3DDDIERR_DEVICEREMOVED);
    assert(!resource.mapped && runtime.locked && resource.allocation == 101);
    puts("Staging busy DDI: queued, idle, in-flight, mapped, invalid and failure cases passed");
}

struct copy_only_runtime {
    BYTE *backing[3];
    BOOL locked[3];
    unsigned allocations, releases;
};

static HRESULT APIENTRY allocate_copy_only(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    struct copy_only_runtime *runtime = handle;
    const ULONG_PTR slot = (ULONG_PTR)args->hResource - 1u;
    assert(slot < ARRAYSIZE(runtime->backing) && !runtime->backing[slot]);
    assert(args->NumAllocations == 1 && args->pAllocationInfo2->pSystemMem);
    const osvgpu_umd_resource_desc *desc = args->pAllocationInfo2->pPrivateDriverData;
    assert(!desc->flags && desc->width == 9 && desc->height == 5 &&
           desc->pitch == OSVGPU_UMD_ROW_ALIGNMENT && desc->allocation_bytes == 4096);
    runtime->backing[slot] = (BYTE *)args->pAllocationInfo2->pSystemMem;
    args->pAllocationInfo2->hAllocation = (D3DKMT_HANDLE)(slot + 1);
    ++runtime->allocations;
    return S_OK;
}

static HRESULT APIENTRY deallocate_copy_only(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{
    struct copy_only_runtime *runtime = handle;
    const ULONG_PTR slot = (ULONG_PTR)args->hResource - 1u;
    assert(slot < ARRAYSIZE(runtime->backing) && runtime->backing[slot] && !runtime->locked[slot]);
    runtime->backing[slot] = NULL;
    ++runtime->releases;
    return S_OK;
}

static HRESULT APIENTRY lock_copy_only(HANDLE handle, D3DDDICB_LOCK *args)
{
    struct copy_only_runtime *runtime = handle;
    const UINT slot = args->hAllocation - 1u;
    assert(slot < ARRAYSIZE(runtime->backing) && runtime->backing[slot] && !runtime->locked[slot]);
    runtime->locked[slot] = TRUE;
    args->pData = runtime->backing[slot];
    return S_OK;
}

static HRESULT APIENTRY unlock_copy_only(HANDLE handle, const D3DDDICB_UNLOCK *args)
{
    struct copy_only_runtime *runtime = handle;
    for (UINT i = 0; i < args->NumAllocations; ++i) {
        const UINT slot = args->phAllocations[i] - 1u;
        assert(slot < ARRAYSIZE(runtime->backing) && runtime->locked[slot]);
        runtime->locked[slot] = FALSE;
    }
    return S_OK;
}

static void test_copy_only_textures(void)
{
    static const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_copy_only, .pfnDeallocateCb = deallocate_copy_only,
        .pfnLockCb = lock_copy_only, .pfnUnlockCb = unlock_copy_only,
    };
    const DXGI_FORMAT formats[] = {
        DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
        DXGI_FORMAT_B8G8R8A8_TYPELESS, DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_TYPELESS,
    };
    const D3D10DDI_MIPINFO mip = {9,5,1,9,5,1};
    for (UINT f = 0; f < ARRAYSIZE(formats); ++f) {
        struct copy_only_runtime runtime = {0};
        osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
            .callbacks = &callbacks, .runtime_device = {&runtime}};
        const D3D10DDI_HDEVICE h = {&device};
        osvgpu_umd_resource resources[3] = {0};
        const D3D10DDI_HRESOURCE src = {&resources[0]}, dst = {&resources[1]}, staging = {&resources[2]};
        UINT pixels[5][9];
        for (UINT y = 0; y < 5; ++y)
            for (UINT x = 0; x < 9; ++x)
                pixels[y][x] = 0xab000000u | (y << 16) | (x << 8) | (x ^ y);
        const D3D10_DDIARG_SUBRESOURCE_UP initial = {.pSysMem = pixels, .SysMemPitch = sizeof(pixels[0])};
        D3D10DDIARG_CREATERESOURCE desc = {
            .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
            .Usage = D3D10_DDI_USAGE_DEFAULT, .Format = formats[f],
            .SampleDesc.Count = 1, .MipLevels = 1, .ArraySize = 1,
        };
        assert(osvgpu_calc_private_resource_size(h, &desc) == sizeof(resources[0]));
        desc.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
        assert(osvgpu_calc_private_resource_size(h, &desc) == (SIZE_T)-1);
        desc.MapFlags = 0;
        desc.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
        assert(osvgpu_calc_private_resource_size(h, &desc) == (SIZE_T)-1);
        desc.MiscFlags = 0;
        desc.SampleDesc.Count = 2;
        assert(osvgpu_calc_private_resource_size(h, &desc) == (SIZE_T)-1);
        desc.SampleDesc.Count = 1;
        const D3D10DDI_MIPINFO invalid = {0,5,1,0,5,1};
        desc.pMipInfoList = &invalid;
        assert(osvgpu_calc_private_resource_size(h, &desc) == (SIZE_T)-1);
        desc.pMipInfoList = &mip;
        desc.pInitialDataUP = &initial;
        osvgpu_create_resource(h, &desc, src, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
        desc.pInitialDataUP = NULL;
        osvgpu_create_resource(h, &desc, dst, (D3D10DDI_HRTRESOURCE){(HANDLE)2});
        desc.Usage = D3D10_DDI_USAGE_STAGING;
        desc.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
        osvgpu_create_resource(h, &desc, staging, (D3D10DDI_HRTRESOURCE){(HANDLE)3});
        assert(runtime.allocations == 3 && resources[0].format == formats[f] &&
               resources[1].format == formats[f] && !resources[1].bind_flags);
        for (UINT i = 0; i < 3; ++i)
            assert(resources[i].format == formats[f] &&
                   resources[i].desc.format == osvgpu_rgba8_storage_format(formats[f]));
        const DXGI_FORMAT view_format = f == 2 || f == 5 ?
            osvgpu_rgba8_storage_format(formats[f]) : formats[f];
        const D3D10DDIARG_CREATERENDERTARGETVIEW ra = {
            .hDrvResource = dst, .Format = view_format,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D.ArraySize = 1,
        };
        const D3D10DDIARG_CREATESHADERRESOURCEVIEW sa = {
            .hDrvResource = dst, .Format = view_format, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
            .Tex2D = {.MipLevels = 1, .ArraySize = 1},
        };
        assert(osvgpu_calc_private_rtv_size(h, &ra) == (SIZE_T)-1);
        assert(osvgpu_calc_srv(h, &sa) == (SIZE_T)-1);

        const D3D10_DDI_BOX box = {1, 2, 0, 4, 4, 1};
        for (UINT region = 0; region < 2; ++region) {
            memset(runtime.backing[1], 0xa5, 4096);
            if (region)
                osvgpu_copy_region(h, dst, 0, 4, 1, 0, src, 0, &box);
            else
                osvgpu_copy_resource(h, dst, src);
            assert(device.last_error == S_OK);
            osvgpu_copy_resource(h, staging, dst);
            assert(device.last_error == S_OK);
            D3D10DDI_MAPPED_SUBRESOURCE map = {0};
            osvgpu_resource_map(h, staging, 0, D3D10_DDI_MAP_READ, 0, &map);
            assert(device.last_error == S_OK && map.pData == runtime.backing[2]);
            for (UINT y = 0; y < 5; ++y) {
                for (UINT x = 0; x < 9; ++x) {
                    const UINT expected = !region ? pixels[y][x] :
                        y >= 1 && y < 3 && x >= 4 && x < 7 ? pixels[y + 1][x - 3] : 0xa5a5a5a5u;
                    UINT actual;
                    memcpy(&actual, (BYTE *)map.pData + y * map.RowPitch + x * 4, 4);
                    assert(actual == expected);
                }
                for (UINT off = 36; off < resources[1].desc.pitch; ++off)
                    assert(runtime.backing[1][y * resources[1].desc.pitch + off] == 0xa5);
            }
            osvgpu_resource_unmap(h, staging, 0);
            assert(device.last_error == S_OK);
        }
        osvgpu_destroy_resource(h, dst);
        osvgpu_destroy_resource(h, staging);
        osvgpu_destroy_resource(h, src);
        assert(runtime.releases == 3 && !runtime.backing[0] && !runtime.backing[1] && !runtime.backing[2]);
    }
    puts("Copy-only RGBA8/BGRA8 variants: create, whole/region copy, staging and lifetime pass");
}

#if OSVGPU_INTERNAL_DESKTOP_DUPLICATION
static BOOL desktop_copy_refused;
static unsigned desktop_copy_renders;

static HRESULT APIENTRY copy_desktop_frame_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    (void)handle;
    osvgpu_wddm_color_copy command;
    assert(render->CommandLength == sizeof(command) && render->NumAllocations == 2);
    assert(copy_allocations[0].hAllocation == 101 && !copy_allocations[0].WriteOperation &&
        copy_allocations[1].hAllocation == 102 && copy_allocations[1].WriteOperation);
    memcpy(&command, copy_command, sizeof(command));
    assert(command.operation == OSVGPU_WDDM_COMMAND_COPY_COLOR);
    assert(!command.source_y && !command.destination_y && command.height == 1);
    assert(command.source_x + command.width <= 8 && command.destination_x + command.width <= 8);
    assert(!copy_locks && !copy_unlocks);
    ++desktop_copy_renders;
    if (desktop_copy_refused)
        return DXGI_ERROR_UNSUPPORTED;
    memcpy(copy_dst + command.destination_x * 4u, copy_src + command.source_x * 4u,
        command.width * 4u);
    return S_OK;
}

static HRESULT APIENTRY copy_fp16_lock(HANDLE handle, D3DDDICB_LOCK *lock)
{
    if (lock->hAllocation == 102 && lock->Flags.ReadOnly) {
        assert(lock->Flags.LockEntire && !lock->Flags.DonotWait && !copy_outstanding);
        lock->pData = copy_dst;
        copy_locked[copy_outstanding++] = lock->hAllocation;
        ++copy_locks;
        return S_OK;
    }
    return copy_test_lock(handle, lock);
}

static void test_desktop_fp16_open_copy(void)
{
    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnRenderCb = copy_test_render, .pfnLockCb = copy_fp16_lock,
        .pfnUnlockCb = copy_test_unlock,
    };
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .callbacks = &callbacks,
        .gpu_color_copy = TRUE, .context_created = TRUE,
    };
    const D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource source;
    const D3D10DDI_HRESOURCE src = {&source};
    osvgpu_umd_standard_desc primary = {
        .magic = OSVGPU_WDDM_PRIMARY_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(primary), .width = 4, .height = 3, .pitch = 48,
        .format = DXGI_FORMAT_R16G16B16A16_FLOAT, .allocation_bytes = 4096,
    };
    D3DDDI_OPENALLOCATIONINFO info = {
        .hAllocation = 101, .pPrivateDriverData = &primary, .PrivateDriverDataSize = sizeof(primary),
    };
    const D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &info};
    primary.pitch = 16;
    osvgpu_open_resource(handle, &open, src, (D3D10DDI_HRTRESOURCE){0});
    assert(!source.allocated && device.last_error == D3DDDIERR_DEVICEREMOVED);
    device.last_error = S_OK;
    primary.pitch = 48;
    osvgpu_open_resource(handle, &open, src, (D3D10DDI_HRTRESOURCE){0});
    assert(source.allocated && device.last_error == S_OK &&
        source.pitch_origin == OSVGPU_PITCH_OPEN_PRIMARY &&
        source.format == DXGI_FORMAT_R16G16B16A16_FLOAT && !source.pixels);

    osvgpu_umd_resource staging = source;
    staging.pitch_origin = OSVGPU_PITCH_CREATE;
    staging.allocation = 102;
    staging.usage = D3D10_DDI_USAGE_STAGING;
    staging.bind_flags = 0;
    staging.map_flags = D3D10_DDI_CPU_ACCESS_READ;
    staging.desc.pitch = 64;
    const D3D10DDI_HRESOURCE dst = {&staging};
    const UINT16 texels[4][4] = {
        {0x3c00, 0x4000, 0x4200, 0x3c00}, {0xbc00, 0x0001, 0x0000, 0x3c00},
        {0x4820, 0x5000, 0x5234, 0x3c00}, {0x3555, 0x3800, 0x3c00, 0x3c00},
    };
    copy_reset();
    for (UINT y = 0; y < 3; ++y)
        for (UINT x = 0; x < 4; ++x)
            memcpy(copy_src + y * primary.pitch + x * 8, texels[(y+x)%4], 8);
    osvgpu_copy_resource(handle, dst, src);
    assert(device.last_error == S_OK && copy_locks == 2 && copy_unlocks == 1);
    for (UINT y = 0; y < 3; ++y)
        assert(!memcmp(copy_dst + y * staging.desc.pitch, copy_src + y * primary.pitch, 32));
    memset(copy_dst, 0xa5, sizeof(copy_dst));

    DXGI_DDI_ARG_RESOLVESHAREDRESOURCE resolve = {
        .hDevice = (DXGI_DDI_HDEVICE)&device, .hResource = (DXGI_DDI_HRESOURCE)&source,
    };
    assert(osvgpu_dxgi_resolve(&resolve) == S_OK);
    DXGI_DDI_ARG_BLT blt = {
        .hDevice = resolve.hDevice, .hSrcResource = resolve.hResource,
        .hDstResource = (DXGI_DDI_HRESOURCE)&staging, .DstRight = 4, .DstBottom = 3,
        .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY,
    };
    assert(osvgpu_dxgi_blt(&blt) == S_OK && copy_locks == 4 && copy_unlocks == 3);
    blt.DstRight = 3;
    blt.Flags.Stretch = 1;
    assert(osvgpu_dxgi_blt(&blt) == DXGI_ERROR_UNSUPPORTED && copy_locks == 4);
    memset(copy_src, 0, sizeof(copy_src)); /* Capture allocation may be reused after release. */
    D3D10DDI_MAPPED_SUBRESOURCE map = {0};
    osvgpu_resource_map(handle, dst, 0, D3D10_DDI_MAP_READ, 0, &map);
    assert(device.last_error == S_OK && map.pData == copy_dst && map.RowPitch == 64);
    for (UINT y = 0; y < 3; ++y) {
        const BYTE *row = (const BYTE *)map.pData + y * map.RowPitch;
        for (UINT x = 0; x < 4; ++x)
            assert(!memcmp(row + x * 8, texels[(y+x)%4], 8));
        for (UINT i = 32; i < map.RowPitch; ++i)
            assert(row[i] == 0xa5);
    }
    osvgpu_resource_unmap(handle, dst, 0);
    assert(device.last_error == S_OK && !copy_outstanding && copy_unlocks == 4);
    puts("Desktop FP16: UMD open, resolve, copy, blit and map preserved half floats and padding");
}

static void test_desktop_frame_copy(void)
{
    osvgpu_umd_adapter adapter = {0};
    adapter.adapter_info.features3 = OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY;
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnRenderCb = copy_desktop_frame_render, .pfnLockCb = copy_test_lock,
        .pfnUnlockCb = copy_test_unlock,
    };
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .callbacks = &callbacks,
        .adapter = &adapter, .gpu_color_copy = TRUE, .context_created = TRUE,
        .context = (HANDLE)1, .command_buffer = copy_command,
        .command_buffer_size = sizeof(copy_command), .allocation_list = copy_allocations,
        .allocation_list_size = ARRAYSIZE(copy_allocations),
    };
    const D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource source = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device, .allocated = TRUE,
        .resident = TRUE, .pitch_origin = OSVGPU_PITCH_OPEN_PRIMARY,
        .allocation = 101, .usage = D3D10_DDI_USAGE_DEFAULT,
        .desc = {.width = 8, .height = 1, .pitch = 128, .allocation_bytes = 128,
                 .format = DXGI_FORMAT_B8G8R8A8_UNORM},
    };
    osvgpu_umd_resource destination = source;
    destination.allocation = 102;
    destination.pitch_origin = OSVGPU_PITCH_CREATE;
    destination.pixels = copy_dst;
    destination.desc.pitch = destination.desc.allocation_bytes = sizeof(copy_dst);
    const D3D10DDI_HRESOURCE src = {&source}, dst = {&destination};
    const D3D10_DDI_BOX box = {1, 0, 0, 4, 1, 1};

    for (unsigned trial = 0; trial < 4; ++trial) {
        copy_reset();
        desktop_copy_renders = 0;
        desktop_copy_refused = trial == 2;
        if (trial == 3)
            adapter.adapter_info.features3 = 0;
        if (trial)
            osvgpu_copy_region(handle, dst, 0, 2, 0, 0, src, 0, &box);
        else
            osvgpu_copy_resource(handle, dst, src);
        assert(device.last_error == S_OK && !device.render_pending);
        assert(desktop_copy_renders == (trial != 3));
        assert(copy_locks == (trial < 2 ? 0u : 2u));
        for (unsigned byte = 0; byte < sizeof(copy_dst); ++byte) {
            const BYTE expected = trial ?
                (byte >= 8 && byte < 20 ? copy_src[byte - 4] : 0xa5) :
                (byte < 32 ? copy_src[byte] : 0xa5);
            assert(copy_dst[byte] == expected);
        }
    }
    puts("Desktop texture: whole and boxed GPU copies, padding, refusal and capability fallback passed");
}
#endif
