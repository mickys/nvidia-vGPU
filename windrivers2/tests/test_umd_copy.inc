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
