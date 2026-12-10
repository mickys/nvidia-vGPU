/* CPU-only test of the actual UMD callbacks. No D3D device or GPU opened. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <evntprov.h>
#include <wchar.h>

static void WINAPI test_debug_line(LPCSTR);
#define OutputDebugStringA test_debug_line
static BOOLEAN WINAPI test_present_provider_enabled(REGHANDLE, UCHAR, ULONGLONG);
static ULONG WINAPI test_present_event(REGHANDLE, UCHAR, ULONGLONG, PCWSTR);
#define EventProviderEnabled test_present_provider_enabled
#define EventWriteString test_present_event
#ifndef OSVGPU_INTERNAL_GEOMETRY_DRAW
#define OSVGPU_INTERNAL_GEOMETRY_DRAW 1
#endif
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
#define OSVGPU_TEST_INLINE_GEOMETRY_PROGRAMS
#endif
#include "../src/um/osvgpu_umd_stub.c"
#undef OutputDebugStringA
#undef EventWriteString
#undef EventProviderEnabled
#include <assert.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
static unsigned submitted;
static BOOL expect_clear,expect_cbuf,expect_zero,expect_texture,expect_empty_view;
static struct osvgpu_texture_sampler last_texture_sampler;
/* The driver's reports of dropped work: debugger lines and ETW events. */
static char report_line[16][200];
static unsigned report_lines, report_events;
static WCHAR report_event[200];
static void WINAPI test_debug_line(LPCSTR text)
{
    if (report_lines < ARRAYSIZE(report_line))
        lstrcpynA(report_line[report_lines], text, sizeof(report_line[0]));
    ++report_lines;
}
static unsigned reported_site(const char *line)
{
    const char *at = strstr(line, "site=osvgpu_umd_draw.inc:");
    return at ? (unsigned)strtoul(at + strlen("site=osvgpu_umd_draw.inc:"), NULL, 10) : 0;
}
static UINT expected_flags;
static BOOL expect_indexed;
static UINT indexed_submitted,expected_index_format;
static INT expected_base_vertex;
static osvgpu_umd_device *test_device;
static BYTE indirect_bytes[64];
static unsigned indirect_locks, indirect_unlocks;
static UINT draw_error_calls;
static HRESULT draw_error_status;
static VOID APIENTRY count_draw_error(D3D10DDI_HRTCORELAYER core, HRESULT status)
{ (void)core; ++draw_error_calls; draw_error_status = status; }
static HRESULT APIENTRY fail_draw_render(HANDLE handle, D3DDDICB_RENDER *render)
{ (void)handle; (void)render; return E_FAIL; }

static HRESULT APIENTRY lock_indirect(HANDLE handle, D3DDDICB_LOCK *lock)
{
    (void)handle;
    assert(lock->hAllocation == 112 && lock->Flags.ReadOnly);
    lock->pData = indirect_bytes;
    ++indirect_locks;
    return S_OK;
}
static HRESULT APIENTRY unlock_indirect(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    (void)handle;
    assert(unlock->NumAllocations == 1 && *unlock->phAllocations == 112);
    ++indirect_unlocks;
    return S_OK;
}
static HRESULT APIENTRY capture_render(HANDLE handle,D3DDDICB_RENDER *render)
{
    (void)handle;
    if(expect_indexed){
        const struct osvgpu_wddm_indexed_draw *p=test_device->command_buffer;
        assert(render->CommandLength==sizeof(*p) && render->NumAllocations==5);
        assert(p->draw.size==sizeof(*p) && p->draw.operation==OSVGPU_WDDM_COMMAND_INDEXED_DRAW);
        assert(p->draw.first==2 && p->draw.count==3 && p->index_allocation==4);
        assert(p->index_offset==4 && p->index_format==expected_index_format && p->base_vertex==expected_base_vertex);
        assert(test_device->allocation_list[4].hAllocation==111 && !test_device->allocation_list[4].WriteOperation);
        const struct osvgpu_draw_allocation views[]={
            {0x100000,8192,0,64,32,256,28},{0x110000,4096,1,240,1,240,0},
            {0x120000,4096,1,384,1,384,0},{0x130000,4096,1,160,1,160,0},
            {0x140000,4096,1,64,1,64,0}};
        uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS],reason;size_t words;
        struct osvgpu_texture_pools pools;
        assert(!osvgpu_indexed_draw_prepare(p,sizeof(*p),views,5,0x200000,&pools,push,
            OSVGPU_C997_DRAW_MAX_DWORDS,&words,&reason));
        assert(words<=OSVGPU_C997_DRAW_MAX_DWORDS && words>0);
        indexed_submitted++;return S_OK;
    }
    if(expect_texture){
        const struct osvgpu_wddm_textured_draw *packet=test_device->command_buffer;
        if(expect_empty_view){
            assert(render->CommandLength==sizeof(*packet) && render->NumAllocations==4);
            assert(!packet->textures.srv_mask[1][0] && !packet->textures.allocations[1][3]);
            assert(packet->textures.sampler_mask[1]==32 && packet->textures.samplers[1][5].min_linear==1);
            submitted++;return S_OK;
        }
        assert(render->CommandLength==sizeof(*packet) && render->NumAllocations==5);
        assert(packet->draw.size==sizeof(*packet) && packet->draw.operation==OSVGPU_WDDM_COMMAND_TEXTURED_DRAW);
        assert(packet->textures.srv_mask[1][0]==8 && packet->textures.allocations[1][3]==4);
        assert(packet->textures.sampler_mask[1]==32 && packet->textures.samplers[1][5].min_linear==1);
        last_texture_sampler = packet->textures.samplers[1][5];
        assert(test_device->allocation_list[4].hAllocation==110 && !test_device->allocation_list[4].WriteOperation);
        submitted++;return S_OK;
    }
    if(expect_clear){
        const osvgpu_wddm_command *clear=test_device->command_buffer;
        assert(render->CommandLength==sizeof(*clear) && render->NumAllocations==1);
        assert(clear->operation==OSVGPU_WDDM_COMMAND_CLEAR_TARGET);
        assert(test_device->allocation_list[0].hAllocation==100);
        assert(test_device->allocation_list[0].WriteOperation);
        submitted++;return S_OK;
    }
    const struct osvgpu_wddm_draw *d=test_device->command_buffer;
    assert(render->CommandLength==sizeof(*d) && render->NumAllocations==(expect_zero?6u:expect_cbuf?5u:4u));
    assert(d->flags==expected_flags && d->depth_control==0);
    if(d->flags & OSVGPU_DRAW_SCISSOR){
        assert(d->scissor[0]==0 && d->scissor[1]==0);
        assert(d->scissor[2]==12 && d->scissor[3]==20);
    }
    assert(d->operation==OSVGPU_WDDM_COMMAND_DRAW && d->first==2 && d->count==3);
    assert(d->target==0 && d->vs==1 && d->ps==2 && d->buffer_count==1);
    assert(d->buffers[0].allocation==3 && d->buffers[0].stride==32);
    assert(d->attribute_count==2 && d->attributes[1].offset==16);
    assert(d->viewport_scale[0]==0x42000000 && d->viewport_scale[1]==0xc1800000);
    assert(d->viewport_offset[0]==0x42000000 && d->viewport_offset[1]==0x41800000);
    assert(d->vs_bytes==112 && d->ps_bytes==256 && d->vs_gprs==24);
    for(unsigned i=0;i<4;i++){
        assert(test_device->allocation_list[i].hAllocation==100+i);
        assert(test_device->allocation_list[i].WriteOperation==(i==0));
    }
    if(expect_cbuf){
        assert(d->cb_mask[0]==8 && d->cb_mask[1]==1);
        assert(d->cbufs[0][3].allocation==4 && d->cbufs[1][0].allocation==(expect_zero?5u:4u));
        assert(d->cbufs[0][3].bytes==256 && d->cbufs[1][0].bytes==(expect_zero?65536u:256u));
        assert(test_device->allocation_list[4].hAllocation==104);
        assert(!test_device->allocation_list[4].WriteOperation);
        if(expect_zero){assert(test_device->allocation_list[5].hAllocation==105);
            assert(!test_device->allocation_list[5].WriteOperation);}
    }
    const struct osvgpu_draw_allocation kernel_views[]={
        {0x100000,8192,0,64,32,256,28},
        {0x110000,4096,1,240,1,240,0},
        {0x120000,4096,1,384,1,384,0},
        {0x130000,4096,1,160,1,160,0},
        {0x140000,4096,1,48,1,48,0},
        {0x150000,65536,1,65536,1,65536,0},
    };
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS],reason=999;size_t words=0;
    assert(osvgpu_draw_validate(d,kernel_views,expect_zero?6:expect_cbuf?5:4,&reason)==0 && reason==0);
    assert(osvgpu_encode_c997_draw(d,kernel_views,expect_zero?6:expect_cbuf?5:4,push,768,&words)==0 && words==(expect_cbuf?614u:606u));
    submitted++;return S_OK;
}
static unsigned zero_allocated,zero_resident,zero_evicted,zero_freed;
static HRESULT APIENTRY allocate_zero(HANDLE handle,D3DDDICB_ALLOCATE *args)
{
    (void)handle;assert(!args->hResource && args->NumAllocations==1);
    D3DDDI_ALLOCATIONINFO2 *info=args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *d=info->pPrivateDriverData;
    assert(d->flags==OSVGPU_UMD_RESOURCE_BUFFER && d->width==65536 && d->height==1);
    assert(d->pitch==65536 && d->allocation_bytes==65536 && d->user_address==(UINT64)(ULONG_PTR)info->pSystemMem);
    for(unsigned i=0;i<65536;i++)assert(((const unsigned char *)info->pSystemMem)[i]==0);
    info->hAllocation=105;zero_allocated++;return S_OK;
}
static HRESULT APIENTRY resident_zero(HANDLE handle,D3DDDI_MAKERESIDENT *args)
{
    (void)handle;assert(args->NumAllocations==1 && args->AllocationList[0]==105);
    zero_resident++;return S_OK;
}
static HRESULT APIENTRY evict_zero(HANDLE handle,D3DDDICB_EVICT *args)
{
    (void)handle;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}
static HRESULT APIENTRY free_zero(HANDLE handle,CONST D3DDDICB_DEALLOCATE *args)
{
    (void)handle;assert(!args->hResource && args->NumAllocations==1 && args->HandleList[0]==105);
    zero_evicted++; /* residency ended by destruction */
    zero_freed++;return S_OK;
}
/* Every texture header of a pool is zero except the ones named. */
static void expect_headers(const struct osvgpu_texture_pools *pools, int bound)
{
    static const uint32_t null_header[8];
    for (int index = 0; index < 256; ++index)
        assert(!memcmp(pools->textures[index], null_header, sizeof(null_header)) ==
            (index != bound));
}

/* An empty shader-resource slot leaves the packet's SRV mask, whatever the
 * shader declares for it, so the pool the miniport builds holds the all-zero
 * (null) header there. Nothing is allocated: the device has no callbacks. */
static void test_empty_texture_slot(void)
{
    static osvgpu_umd_device device;
    device = (osvgpu_umd_device){0};
    static osvgpu_umd_shader ps, vs;
    ps = (osvgpu_umd_shader){.device = &device, .stage = OSVGPU_SHADER_PIXEL};
    vs = (osvgpu_umd_shader){.device = &device, .stage = OSVGPU_SHADER_VERTEX};
    ps.program.srv_mask[0] = 8;          /* t3 */
    ps.program.srv_mask[2] = 1u << 6;    /* t70 */
    ps.program.srv_mask[3] = 1u << 31;   /* t127 */
    ps.program.buffer_mask[2] = 1u << 6; /* a typed or raw buffer */
    ps.array_mask[3] = 1u << 31;         /* a texture array */
    ps.cube_mask[0] = 8;                 /* a cube */
    ps.program.sampler_mask = 1;
    vs.program.srv_mask[0] = 1;
    device.shaders[0] = &ps;
    device.shaders[1] = &vs;
    osvgpu_umd_resource target = {.device = &device, .allocated = TRUE, .allocation = 1};
    osvgpu_umd_resource *resources[OSVGPU_DRAW_MAX_ALLOCATIONS] = {&target};
    static struct osvgpu_draw_textures textures;
    static struct osvgpu_texture_pools pools;
    const struct osvgpu_draw_allocation allocations[] = {
        {0x100000, 4096, 0, 4, 4, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
        {0x200000, 4096, 0, 4, 4, 128, OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM},
    };
    static const struct osvgpu_draw_textures none;
    UINT references = 1;
    BOOL active = FALSE;
#define GATHER() (memset(&textures, 0, sizeof(textures)), references = 1, active = FALSE, \
    osvgpu_draw_textures(&device, &textures, resources, &references, &target, 0, &active))
    /* All empty: still a textured draw, no reference, no view. */
    assert(GATHER() == S_OK && active && references == 1);
    assert(!memcmp(textures.srv_mask, none.srv_mask, sizeof(none.srv_mask)) &&
        !memcmp(textures.allocations, none.allocations, sizeof(none.allocations)) &&
        !memcmp(textures.views, none.views, sizeof(none.views)));
    assert(textures.sampler_mask[1] == 1 &&
        !memcmp(&textures.samplers[1][0], &osvgpu_default_sampler.packet,
            sizeof(textures.samplers[1][0])));
    assert(!osvgpu_texture_pools_build(&textures, allocations, 1, 0, &pools));
    expect_headers(&pools, -1);

    /* An anisotropic sampler with no view in the stage: the filter cannot
     * matter, so the draw is not dropped. A sampler of another device is. */
    static osvgpu_umd_sampler aniso;
    aniso = osvgpu_default_sampler;
    aniso.device = &device;
    aniso.packet_supported = TRUE;
    aniso.packet.mip_filter = OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16;
    device.samplers[1][0] = &aniso;
    assert(GATHER() == S_OK &&
        !memcmp(&textures.samplers[1][0], &osvgpu_default_sampler.packet,
            sizeof(textures.samplers[1][0])));
    assert(!osvgpu_texture_pools_build(&textures, allocations, 1, 0, &pools));
    static osvgpu_umd_device other;
    aniso.device = &other;
    assert(GATHER() == DXGI_ERROR_UNSUPPORTED);
    device.samplers[1][0] = NULL;

    /* One bound view among empty ones keeps only its own bit and header. */
    osvgpu_umd_resource texture = {.device = &device, .allocated = TRUE, .allocation = 2,
        .desc = {.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, .width = 4, .height = 4,
            .pitch = 128, .allocation_bytes = 4096}};
    osvgpu_umd_srv view = {.device = &device, .resource = &texture,
        .format = DXGI_FORMAT_R8G8B8A8_UNORM, .mip_count = 1, .layer_count = 1};
    ps.cube_mask[0] = 0;
    device.shader_resources[1][3] = &view;
    assert(GATHER() == S_OK && references == 2 && resources[1] == &texture);
    assert(textures.srv_mask[1][0] == 8 && !textures.srv_mask[1][1] &&
        !textures.srv_mask[1][2] && !textures.srv_mask[1][3] && !textures.srv_mask[0][0] &&
        textures.allocations[1][3] == 1);
    assert(!osvgpu_texture_pools_build(&textures, allocations, 2, 0, &pools));
    expect_headers(&pools, 128 + 3);

    /* Card #343: a shader's Texture1D reads compile to zero with the slot kept
     * in the SRV mask, so that a 1D view bound there refuses the draw, in the
     * pixel stage and in the vertex stage. */
    texture.texture_1d = TRUE;
    assert(GATHER() == DXGI_ERROR_UNSUPPORTED);
    device.shader_resources[1][3] = NULL;
    assert(GATHER() == S_OK && references == 1 && !textures.srv_mask[1][0]);
    device.shader_resources[0][0] = &view;
    assert(GATHER() == DXGI_ERROR_UNSUPPORTED);
    device.shader_resources[0][0] = NULL;
    texture.texture_1d = FALSE;
    device.shader_resources[1][3] = &view;

    /* Card #302: an anisotropic sampler over one A8 or R8 view is admitted as
     * over an RGBA8 one, 4x and the pitch-linear 16x; a second view in the
     * stage, or a BGRX8 view, drops the draw. */
    aniso = osvgpu_default_sampler;
    aniso.device = &device;
    aniso.packet_supported = TRUE;
    aniso.packet.min_linear = aniso.packet.mag_linear = 1;
    device.samplers[1][0] = &aniso;
    ps.program.srv_mask[0] |= 16; /* t4, a second slot */
    static const struct { UINT storage, bytes_per_texel; HRESULT result; } byte_views[] = {
        {OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM, 4, S_OK},
        {OSVGPU_ESCAPE_FORMAT_A8_UNORM, 1, S_OK},
        {OSVGPU_ESCAPE_FORMAT_R8_UNORM, 1, S_OK},
        {OSVGPU_DXGI_FORMAT_BGRX8_UNORM, 4, DXGI_ERROR_UNSUPPORTED},
    };
    static const UINT modes[] = {OSVGPU_SAMPLER_ANISO_BASE + 2,
        OSVGPU_SAMPLER_MIP_LINEAR_ANISO_16};
    const osvgpu_umd_resource_desc plain = texture.desc;
    for (UINT f = 0; f < ARRAYSIZE(byte_views); ++f) {
        texture.desc.format = byte_views[f].storage;
        texture.desc.pitch = 128 * byte_views[f].bytes_per_texel;
        view.format = (DXGI_FORMAT)byte_views[f].storage;
        for (UINT m = 0; m < ARRAYSIZE(modes); ++m) {
            aniso.packet.mip_filter = modes[m];
            assert(GATHER() == byte_views[f].result);
            if (byte_views[f].result != S_OK) continue;
            assert(references == 2 && textures.srv_mask[1][0] == 8 &&
                textures.samplers[1][0].mip_filter == modes[m] &&
                !textures.views[1][3].format);
            device.shader_resources[1][4] = &view;
            assert(GATHER() == DXGI_ERROR_UNSUPPORTED);
            device.shader_resources[1][4] = NULL;
        }
    }
    texture.desc = plain;
    view.format = DXGI_FORMAT_R8G8B8A8_UNORM;
    ps.program.srv_mask[0] &= ~16u;
    device.samplers[1][0] = NULL;
    device.shader_resources[1][3] = NULL;
#undef GATHER
    puts("UMD empty shader-resource slots of any declared type use the null texture header");
}

/* RenderCb refuses with the scripted statuses in turn; MakeResidentCb records
 * what a retry asks for. */
static HRESULT retry_statuses[3], retry_residency_status;
static unsigned retry_renders, retry_residency_calls, retry_waits;
static D3DKMT_HANDLE retry_handles[4];
static UINT64 retry_fence, retry_waited;
static HRESULT APIENTRY retry_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    (void)handle;
    assert(retry_renders < 3 && render->CommandLength == 64 && render->NumAllocations == 3);
    return retry_statuses[retry_renders++];
}
static HRESULT APIENTRY retry_resident(HANDLE handle, D3DDDI_MAKERESIDENT *args)
{
    (void)handle;
    assert(args->hPagingQueue == 77 && args->NumAllocations == 3);
    memcpy(retry_handles, args->AllocationList, 3 * sizeof(*retry_handles));
    args->PagingFenceValue = retry_fence;
    ++retry_residency_calls;
    return retry_residency_status;
}
static HRESULT APIENTRY retry_wait(HANDLE handle,
    const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *wait)
{
    (void)handle;
    assert(wait->ObjectCount == 1 && wait->ObjectHandleArray[0] == 78);
    assert(retry_renders == 1); /* before the second submission */
    retry_waited = wait->FenceValueArray[0];
    ++retry_waits;
    return S_OK;
}

/* A command the miniport refuses as invalid is submitted once more after its
 * allocations have been requested again; nothing else is retried. */
static void test_refused_render_residency_retry(void)
{
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnRenderCb = retry_render,
        .pfnMakeResidentCb = retry_resident,
        .pfnWaitForSynchronizationObjectFromCpuCb = retry_wait};
    static osvgpu_umd_device device;
    static BYTE buffer[256];
    static D3DDDI_ALLOCATIONLIST list[4];
    static const struct {
        HRESULT first, second, residency;
        UINT64 fence;
        BOOL paging_queue;
        HRESULT result;
        unsigned renders, requests, waits;
    } cases[] = {
        {S_OK, S_OK, S_OK, 0, TRUE, S_OK, 1, 0, 0},
        {E_INVALIDARG, S_OK, E_PENDING, 9, TRUE, S_OK, 2, 1, 1},
        {E_INVALIDARG, S_OK, S_OK, 0, TRUE, S_OK, 2, 1, 0},
        {E_INVALIDARG, E_INVALIDARG, S_OK, 0, TRUE, E_INVALIDARG, 2, 1, 0},
        {E_INVALIDARG, S_OK, E_OUTOFMEMORY, 0, TRUE, E_INVALIDARG, 1, 1, 0},
        {E_INVALIDARG, S_OK, S_OK, 0, FALSE, E_INVALIDARG, 1, 0, 0},
        {E_FAIL, S_OK, S_OK, 0, TRUE, E_FAIL, 1, 0, 0},
    };
    for (unsigned i = 0; i < ARRAYSIZE(cases); ++i) {
        device = (osvgpu_umd_device){.callbacks = &callbacks, .context_created = TRUE,
            .context = &device, .command_buffer = buffer,
            .command_buffer_size = sizeof(buffer), .allocation_list = list,
            .allocation_list_size = ARRAYSIZE(list), .render_pending = TRUE,
            .pending_command_bytes = 64, .pending_allocations = 3,
            .paging_queue_created = cases[i].paging_queue, .paging_queue = 77,
            .paging_sync_object = 78};
        for (UINT a = 0; a < 3; ++a) list[a].hAllocation = 500 + a;
        retry_statuses[0] = cases[i].first; retry_statuses[1] = cases[i].second;
        retry_residency_status = cases[i].residency; retry_fence = cases[i].fence;
        retry_renders = retry_residency_calls = retry_waits = 0; retry_waited = 0;
        assert(osvgpu_submit_pending_render(&device) == cases[i].result);
        assert(retry_renders == cases[i].renders &&
            retry_residency_calls == cases[i].requests && retry_waits == cases[i].waits);
        assert(!retry_waits || retry_waited == cases[i].fence);
        assert(!retry_residency_calls || (retry_handles[0] == 500 &&
            retry_handles[1] == 501 && retry_handles[2] == 502));
        assert(device.render_pending == (cases[i].result != S_OK));
        assert(device.submitted_serial == 1);
    }
    puts("UMD refused render: one retry after requesting residency again");
}

static unsigned failed_zero_attempts;
static void *failed_zero_backing;
static HRESULT APIENTRY fail_zero_allocation(HANDLE handle,D3DDDICB_ALLOCATE *args)
{
    (void)handle;failed_zero_attempts++;
    failed_zero_backing=(void *)args->pAllocationInfo2[0].pSystemMem;return E_FAIL;
}
static unsigned cb_program_freed;
static int compile_requiring_cb(const struct osvgpu_compile_request *request,
    struct osvgpu_compiled_program *out,char *error,uint32_t error_bytes)
{
    (void)error;(void)error_bytes;assert(request->flags==(OSVGPU_COMPILE_BOUND_CBUFS|OSVGPU_COMPILE_BOUND_TEXTURES|OSVGPU_COMPILE_ZERO_BASED_VERTEX_ID|OSVGPU_COMPILE_BUFFER_LOADS|OSVGPU_COMPILE_NULL_MULTISAMPLE|OSVGPU_COMPILE_NULL_VOLUME|
        (request->stage==OSVGPU_SHADER_VERTEX||request->stage==OSVGPU_SHADER_PIXEL?OSVGPU_COMPILE_ZERO_1D:0u)));
    out->size=sizeof(*out);out->abi=OSVGPU_COMPILER_ABI;out->sm=89;
    out->stage=request->stage;out->gprs=24;out->code_bytes=16;
    out->cb_mask=1u<<14;out->code=calloc(1,16);assert(out->code);return 0;
}
static void release_cb_program(struct osvgpu_compiled_program *program)
{
    free(program->code);memset(program,0,sizeof(*program));cb_program_freed++;
}
static BYTE update_memory[1024];
static unsigned update_locks, update_unlocks;
static HRESULT APIENTRY update_lock(HANDLE handle,D3DDDICB_LOCK *args)
{
    (void)handle;assert(args->hAllocation==777 && args->Flags.LockEntire && args->Flags.WriteOnly);
    update_locks++;args->pData=update_memory;return S_OK;
}
static HRESULT APIENTRY update_unlock(HANDLE handle,CONST D3DDDICB_UNLOCK *args)
{
    (void)handle;assert(args->NumAllocations==1 && args->phAllocations[0]==777);
    update_unlocks++;return S_OK;
}
static void test_texture_updates(void)
{
    update_locks = update_unlocks = 0;
    osvgpu_umd_device device={0};D3D10DDI_HDEVICE h={&device};
    D3DDDI_DEVICECALLBACKS callbacks={0};callbacks.pfnLockCb=update_lock;callbacks.pfnUnlockCb=update_unlock;
    device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;device.callbacks=&callbacks;
    osvgpu_umd_resource r={0};D3D10DDI_HRESOURCE rh={&r};
    r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;r.device=&device;r.allocated=TRUE;r.allocation=777;
    r.usage=D3D10_DDI_USAGE_DEFAULT;r.desc.width=4;r.desc.height=3;r.desc.pitch=32;
    r.desc.allocation_bytes=96;r.desc.format=28;
    BYTE source[60];for(unsigned i=0;i<sizeof(source);i++)source[i]=(BYTE)i;
    memset(update_memory,0xa5,sizeof(update_memory));
    osvgpu_update_buffer(h,rh,0,NULL,source,20,0);
    assert(device.last_error==S_OK && update_locks==1 && update_unlocks==1);
    for(unsigned i=0;i<sizeof(update_memory);i++)
        assert(update_memory[i]==(i<96 && i%32<16?source[(i/32)*20+i%32]:0xa5));
    memset(update_memory,0xa5,sizeof(update_memory));
    D3D10_DDI_BOX box={1,1,0,3,3,1};
    osvgpu_update_buffer(h,rh,0,&box,source,12,0);
    assert(device.last_error==S_OK && update_locks==2 && update_unlocks==2);
    for(unsigned i=0;i<sizeof(update_memory);i++){
        unsigned row=i/32,col=i%32;
        assert(update_memory[i]==(row>=1 && row<3 && col>=4 && col<12?source[(row-1)*12+col-4]:0xa5));
    }
    /* A pitch one byte short of the box's 8-byte row, and 0: row y is read y
     * times the pitch after the first (card #276). */
    const UINT short_pitches[]={7,0};
    for(unsigned c=0;c<ARRAYSIZE(short_pitches);++c){
        memset(update_memory,0xa5,sizeof(update_memory));
        osvgpu_update_buffer(h,rh,0,&box,source,short_pitches[c],0);
        assert(device.last_error==S_OK && update_locks==3+c && update_unlocks==3+c);
        for(unsigned i=0;i<sizeof(update_memory);i++){
            unsigned row=i/32,col=i%32;
            assert(update_memory[i]==(row>=1 && row<3 && col>=4 && col<12?
                source[(row-1)*short_pitches[c]+col-4]:0xa5));
        }
    }
    BYTE before[128];memcpy(before,update_memory,sizeof(before));
    box.right=5;osvgpu_update_buffer(h,rh,0,&box,source,20,0);assert(FAILED(device.last_error));
    box.right=3;box.top=-1;osvgpu_update_buffer(h,rh,0,&box,source,20,0);assert(FAILED(device.last_error));
    box.top=1;r.desc.allocation_bytes=95;osvgpu_update_buffer(h,rh,0,&box,source,20,0);assert(FAILED(device.last_error));
    assert(update_locks==4 && update_unlocks==4 && !memcmp(before,update_memory,sizeof(before)));
    r.desc.allocation_bytes=96;box.right=box.left;
    osvgpu_update_buffer(h,rh,0,&box,source,20,0);assert(device.last_error==S_OK && update_locks==4);
    r.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;r.desc.width=r.desc.pitch=32;r.desc.height=1;
    r.desc.format=DXGI_FORMAT_UNKNOWN;
    box=(D3D10_DDI_BOX){4,0,0,12,1,1};
    osvgpu_update_buffer(h,rh,0,&box,source,0,0);
    assert(device.last_error==S_OK && update_locks==5 && update_unlocks==5);
    assert(!memcmp(update_memory+4,source,8));
}
static void test_rotate_present_resources(void)
{
    osvgpu_umd_device device = {0};
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    osvgpu_umd_resource resources[3] = {0};
    DXGI_DDI_HRESOURCE handles[3];
    for (UINT i = 0; i < 3; ++i) {
        resources[i].magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
        resources[i].device = &device;
        resources[i].allocated = TRUE;
        resources[i].allocation = 100 + i;
        resources[i].runtime_resource.handle = (HANDLE)(ULONG_PTR)(200 + i);
        handles[i] = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&resources[i];
    }
    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES args = {0};
    args.hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device;
    args.Resources = 3;
    args.pResources = handles;
    assert(osvgpu_dxgi_rotate(&args) == S_OK);
    for (UINT i = 0; i < 3; ++i) {
        assert(resources[i].allocation == 100 + (i + 1) % 3);
        assert(resources[i].runtime_resource.handle == (HANDLE)(ULONG_PTR)(200 + i));
    }

    resources[2].mapped = TRUE;
    assert(osvgpu_dxgi_rotate(&args) == E_INVALIDARG);
    resources[2].mapped = FALSE;
    handles[2] = handles[0];
    assert(osvgpu_dxgi_rotate(&args) == E_INVALIDARG);
    for (UINT i = 0; i < 3; ++i)
        assert(resources[i].allocation == 100 + (i + 1) % 3);
}

struct rotate_fixture {
    osvgpu_umd_device *device;
    osvgpu_umd_resource *slot;
    DXGI_FORMAT format;
    UINT allocations, submits;
    D3DKMT_HANDLE expected_allocation;
    HRESULT submit_result;
};

static HRESULT APIENTRY allocate_rotate(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    struct rotate_fixture *fixture = handle;
    assert(args->NumAllocations == 1 && args->pAllocationInfo2[0].pSystemMem);
    assert(args->hResource == (HANDLE)(ULONG_PTR)(200 + fixture->allocations));
    args->pAllocationInfo2[0].hAllocation = 100 + fixture->allocations;
    args->hKMResource = 300 + fixture->allocations++;
    return S_OK;
}

static HRESULT APIENTRY render_rotate(HANDLE handle, D3DDDICB_RENDER *args)
{
    struct rotate_fixture *fixture = handle;
    osvgpu_umd_device *device = fixture->device;
    const osvgpu_wddm_command *command = device->command_buffer;
    assert(args->CommandLength == sizeof(*command) && args->NumAllocations == 1);
    assert(command->operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET);
    assert(command->format == (UINT)fixture->format && command->allocation_index == 0);
    assert(command->pitch == fixture->slot->desc.pitch);
    assert(device->allocation_list[0].WriteOperation);
    assert(device->allocation_list[0].hAllocation == fixture->expected_allocation);
    assert(fixture->slot->allocation == fixture->expected_allocation);
    assert(device->render_targets[0]->resource == fixture->slot);
    assert(fixture->slot->runtime_resource.handle == (HANDLE)(ULONG_PTR)200);
    ++fixture->submits;
    printf("rotate format=%u submit=%u RTV slot=0 allocation=%u result=%08lx\n",
        (UINT)fixture->format, fixture->submits, fixture->expected_allocation,
        (unsigned long)fixture->submit_result);
    return fixture->submit_result;
}

static void test_rotate_bound_rtv(DXGI_FORMAT format)
{
    osvgpu_umd_device device = {0};
    osvgpu_umd_resource resources[3] = {0};
    struct rotate_fixture fixture = { .device = &device, .slot = &resources[0], .format = format };
    D3DDDI_DEVICECALLBACKS callbacks = { .pfnAllocateCb = allocate_rotate, .pfnRenderCb = render_rotate };
    osvgpu_wddm_command command;
    D3DDDI_ALLOCATIONLIST allocation;
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks;
    device.runtime_device.handle = &fixture;
    device.context_created = TRUE;
    device.context = (HANDLE)(ULONG_PTR)1;
    device.command_buffer = &command;
    device.command_buffer_size = sizeof(command);
    device.allocation_list = &allocation;
    device.allocation_list_size = 1;
    D3D10DDI_HDEVICE dh = { &device };

    UINT support;
    osvgpu_check_format_support(dh, format, &support);
    assert(support == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
    D3D10DDI_MIPINFO mip = { .TexelWidth = 17, .TexelHeight = 9, .TexelDepth = 1 };
    D3D10DDIARG_CREATERESOURCE create = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = format, .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1
    };
    DXGI_DDI_HRESOURCE handles[3];
    void *pixels[3];
    const BOOL fp16 = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (!fp16)
        create.BindFlags |= D3D10_DDI_BIND_PRESENT;
    for (UINT i = 0; i < ARRAYSIZE(resources); ++i) {
        D3D10DDI_HRTRESOURCE runtime = { (HANDLE)(ULONG_PTR)(200 + i) };
        osvgpu_create_resource(dh, &create, (D3D10DDI_HRESOURCE){ &resources[i] }, runtime);
        assert(resources[i].allocated);
        assert(!!(resources[i].desc.flags & OSVGPU_UMD_RESOURCE_TILED_MIPS) == fp16);
        resources[i].resident = TRUE;
        handles[i] = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&resources[i];
        pixels[i] = resources[i].pixels;
    }
    if (fp16) {
        create.BindFlags |= D3D10_DDI_BIND_PRESENT;
        assert(osvgpu_calc_private_resource_size(dh, &create) == (SIZE_T)-1);
    }

    osvgpu_umd_rtv view = {0};
    D3D10DDI_HRENDERTARGETVIEW vh = { &view };
    D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = { &resources[0] }, .Format = format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D.ArraySize = 1
    };
    osvgpu_create_rtv(dh, &rtv, vh, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    osvgpu_set_render_targets(dh, &vh, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0});
    assert(device.render_targets[0] == &view);

    DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES rotate = {
        .hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device,
        .Resources = ARRAYSIZE(handles), .pResources = handles
    };
    FLOAT color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    fixture.expected_allocation = 100;
    fixture.submit_result = E_FAIL;
    osvgpu_clear_rtv(dh, vh, color);
    assert(device.last_error == E_FAIL && device.render_pending && fixture.submits == 1);

    HRESULT status = osvgpu_dxgi_rotate(&rotate);
    printf("rotate format=%u pending failure result=%08lx submits=%u\n",
        (UINT)format, (unsigned long)status, fixture.submits);
    assert(status == E_FAIL && device.render_pending && fixture.submits == 2);
    for (UINT i = 0; i < ARRAYSIZE(resources); ++i)
        assert(resources[i].allocation == 100 + i && resources[i].pixels == pixels[i]);

    fixture.submit_result = S_OK;
    UINT resident_clears = 0;
    for (UINT step = 1; step <= ARRAYSIZE(resources); ++step) {
        assert(osvgpu_dxgi_rotate(&rotate) == S_OK && !device.render_pending);
        for (UINT i = 0; i < ARRAYSIZE(resources); ++i) {
            UINT backing = (i + step) % ARRAYSIZE(resources);
            assert(resources[i].allocation == 100 + backing);
            assert(resources[i].kernel_resource == 300 + backing);
            assert(resources[i].pixels == pixels[backing]);
            assert(resources[i].desc.user_address == (UINT64)(ULONG_PTR)pixels[backing]);
            assert(resources[i].runtime_resource.handle == (HANDLE)(ULONG_PTR)(200 + i));
        }
        assert(fixture.submits == 2 + step);
        fixture.expected_allocation = resources[0].allocation;
        /* A clear gives the GPU an already resident target again (card #317). */
        const BOOL was_resident = resources[0].resident;
        resources[0].gpu_referenced = FALSE;
        osvgpu_clear_rtv(dh, vh, color);
        assert(device.last_error == S_OK && fixture.submits == 3 + step);
        assert(resources[0].gpu_referenced);
        resident_clears += was_resident;
    }
    /* At least one of those clears was of a target that was resident already. */
    assert(resident_clears);
    osvgpu_destroy_rtv(dh, vh);
    for (UINT i = 0; i < ARRAYSIZE(resources); ++i)
        assert(VirtualFree(pixels[i], 0, MEM_RELEASE));
}

/* A copy packet gives the GPU both of its resources, resident already or not
 * (card #317). The device has no command buffer, so the call stops after that,
 * before it writes a packet. */
static void test_copy_packet_marks_both(void)
{
    osvgpu_umd_device device = {0};
    osvgpu_umd_resource source = {.device = &device, .resident = TRUE};
    osvgpu_umd_resource destination = {.device = &device, .resident = TRUE};
    const osvgpu_wddm_color_copy copy = {0};
    assert(osvgpu_submit_copy_packet(&device, &source, &destination, &copy,
        sizeof(copy)) == DXGI_ERROR_UNSUPPORTED);
    assert(source.gpu_referenced && destination.gpu_referenced);
    puts("Copy packet: an already resident source and destination are marked as the GPU's");
}

struct residency_fixture {
    UINT calls;
    HRESULT second_result;
};

static HRESULT APIENTRY query_residency_test(HANDLE handle, const D3DDDICB_QUERYRESIDENCY *query)
{
    struct residency_fixture *fixture = handle;
    const D3DDDI_RESIDENCYSTATUS results[] = {
        D3DDDI_RESIDENCYSTATUS_RESIDENTINGPUMEMORY,
        D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY,
        D3DDDI_RESIDENCYSTATUS_NOTRESIDENT,
        D3DDDI_RESIDENCYSTATUS_RESIDENTINSHAREDMEMORY
    };
    UINT index = fixture->calls++;
    assert(index < ARRAYSIZE(results));
    assert(query->NumAllocations == 1 && query->HandleList[0] == 100 + index);
    if (index == 1 && FAILED(fixture->second_result))
        return fixture->second_result;
    *query->pResidencyStatus = results[index];
    return S_OK;
}

static void test_dxgi_residency(void)
{
    struct residency_fixture fixture = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {0};
    callbacks.pfnQueryResidencyCb = query_residency_test;
    osvgpu_umd_device device = {0};
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks;
    device.runtime_device.handle = &fixture;

    osvgpu_umd_resource resources[4] = {0};
    DXGI_DDI_HRESOURCE handles[ARRAYSIZE(resources)];
    DXGI_DDI_RESIDENCY statuses[ARRAYSIZE(resources)] = {0};
    for (UINT i = 0; i < ARRAYSIZE(resources); ++i) {
        resources[i].magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
        resources[i].device = &device;
        resources[i].allocated = TRUE;
        resources[i].allocation = 100 + i;
        handles[i] = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&resources[i];
    }

    DXGI_DDI_ARG_QUERYRESOURCERESIDENCY args = {0};
    args.hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device;
    args.pResources = handles;
    args.pStatus = statuses;
    args.Resources = 1;
    assert(osvgpu_dxgi_residency(&args) == S_OK);
    assert(fixture.calls == 1 && statuses[0] == DXGI_DDI_RESIDENCY_FULLY_RESIDENT);

    fixture.calls = 0;
    args.Resources = 2;
    assert(osvgpu_dxgi_residency(&args) == MAKE_HRESULT(0, 0x876, 2166));
    assert(fixture.calls == 2 && statuses[1] == DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY);

    fixture.calls = 0;
    args.Resources = ARRAYSIZE(resources);
    assert(osvgpu_dxgi_residency(&args) == MAKE_HRESULT(0, 0x876, 2165));
    assert(fixture.calls == ARRAYSIZE(resources));
    assert(statuses[2] == DXGI_DDI_RESIDENCY_EVICTED_TO_DISK);
    assert(statuses[3] == DXGI_DDI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY);

    fixture.calls = 0;
    fixture.second_result = E_ACCESSDENIED;
    statuses[1] = 0;
    assert(osvgpu_dxgi_residency(&args) == E_ACCESSDENIED);
    assert(fixture.calls == 2 && statuses[1] == 0);
}

static void test_dxgi_blt_rejects_non_linear_color(void)
{
    osvgpu_umd_device device = {0};
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    osvgpu_umd_resource source = {0};
    source.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    source.device = &device;
    source.allocated = TRUE;
    source.desc.width = source.desc.height = 4;
    source.desc.pitch = 16;
    source.desc.allocation_bytes = 64;
    source.desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    osvgpu_umd_resource destination = source;
    source.allocation = 100;
    destination.allocation = 101;

    DXGI_DDI_ARG_BLT args = {0};
    args.hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device;
    args.hSrcResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source;
    args.hDstResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination;
    args.DstRight = args.DstBottom = 4;
    args.Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY;
    args.Flags.Present = TRUE;

    /* Rejection must happen before any runtime allocation lock. */
    source.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS;
    assert(osvgpu_dxgi_blt(&args) == DXGI_ERROR_UNSUPPORTED);
    source.desc.flags = 0;
    destination.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS;
    assert(osvgpu_dxgi_blt(&args) == DXGI_ERROR_UNSUPPORTED);
    destination.desc.flags = 0;
    destination.desc.format = OSVGPU_DXGI_FORMAT_D16_UNORM;
    assert(osvgpu_dxgi_blt(&args) == DXGI_ERROR_UNSUPPORTED);
}

enum { BLT_WIDTH = 316, BLT_ROWS = 5, BLT_TIGHT = 1264, BLT_PADDED = 1280 };

struct pitch_blt_fixture {
    BYTE source[BLT_ROWS * BLT_PADDED];
    BYTE destination[BLT_ROWS * BLT_PADDED];
    UINT rendered, locks, unlocks;
    D3DKMT_HANDLE held;
    BYTE *shared_source, *shared_destination;
    BOOL null_source, null_destination;
    HRESULT render_status, source_lock_status, destination_lock_status;
    HRESULT source_unlock_status, destination_unlock_status;
};

static HRESULT APIENTRY pitch_blt_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    struct pitch_blt_fixture *f = handle;
    assert(!f->locks && render->NumAllocations == 1);
    ++f->rendered;
    return f->render_status;
}

static HRESULT APIENTRY pitch_blt_lock(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct pitch_blt_fixture *f = handle;
    assert(f->rendered == 1 && lock->Flags.LockEntire &&
        !lock->Flags.DonotWait && !lock->Flags.IgnoreSync && !lock->Flags.Discard);
    assert(!lock->NumPages && !lock->pPages);
    ++f->locks;
    /* Model an exclusive lock keyed by backing, with a bounded failure
     * instead of blocking the test if the second alias is already held. */
    if (f->shared_source && f->held)
        return HRESULT_FROM_WIN32(ERROR_LOCK_VIOLATION);
    assert(!f->held);
    if (lock->hAllocation == 100) {
        assert(f->locks == 1 && lock->Flags.ReadOnly && !lock->Flags.WriteOnly);
        if (FAILED(f->source_lock_status))
            return f->source_lock_status;
        if (!f->null_source)
            lock->pData = f->shared_source ? f->shared_source : f->source;
    } else {
        assert(f->locks == 2 && lock->hAllocation == 101 &&
            lock->Flags.WriteOnly && !lock->Flags.ReadOnly);
        if (FAILED(f->destination_lock_status))
            return f->destination_lock_status;
        if (!f->null_destination)
            lock->pData = f->shared_destination ? f->shared_destination : f->destination;
    }
    f->held = lock->hAllocation;
    return S_OK;
}

static HRESULT APIENTRY pitch_blt_unlock(HANDLE handle, CONST D3DDDICB_UNLOCK *unlock)
{
    struct pitch_blt_fixture *f = handle;
    assert(unlock->NumAllocations == 1 && f->held);
    assert(*unlock->phAllocations == f->held);
    ++f->unlocks;
    HRESULT status = f->held == 100 ? f->source_unlock_status : f->destination_unlock_status;
    if (SUCCEEDED(status))
        f->held = 0;
    return status;
}

static BYTE pitch_blt_pixel(UINT row, UINT byte)
{
    return (BYTE)(row * 37 + byte * 13);
}

static void test_dxgi_blt_shared(void)
{
    struct pitch_blt_fixture f = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnRenderCb = pitch_blt_render,
        .pfnLockCb = pitch_blt_lock, .pfnUnlockCb = pitch_blt_unlock};
    UINT command = 0;
    D3DDDI_ALLOCATIONLIST allocation = {.hAllocation = 100, .WriteOperation = TRUE};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .runtime_device = {&f}, .callbacks = &callbacks, .context_created = TRUE,
        .context = (HANDLE)1, .command_buffer = &command, .command_buffer_size = sizeof(command),
        .allocation_list = &allocation, .allocation_list_size = 1,
        .pending_command_bytes = sizeof(command), .pending_allocations = 1};
    osvgpu_umd_resource source, destination;
    osvgpu_umd_standard_desc desc = {.magic = OSVGPU_WDDM_PRIMARY_MAGIC,
        .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(desc),
        .width = BLT_WIDTH, .height = BLT_ROWS, .pitch = BLT_PADDED,
        .format = DXGI_FORMAT_B8G8R8A8_UNORM, .allocation_bytes = sizeof(f.source),
        .gpu_virtual_address = 0x20000};
    D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = 100,
        .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &info,
        .hKMResource = {200}};
    osvgpu_open_resource((D3D10DDI_HDEVICE){&device}, &open,
        (D3D10DDI_HRESOURCE){&source}, (D3D10DDI_HRTRESOURCE){(HANDLE)300});
    info.hAllocation = 101;
    open.hKMResource.handle = 201;
    osvgpu_open_resource((D3D10DDI_HDEVICE){&device}, &open,
        (D3D10DDI_HRESOURCE){&destination}, (D3D10DDI_HRTRESOURCE){(HANDLE)301});
    assert(source.allocated && destination.allocated && source.allocation != destination.allocation);
    assert(!source.pixels && !destination.pixels);
    DXGI_DDI_ARG_BLT args = {.hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device,
        .hSrcResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source,
        .hDstResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination,
        .DstRight = BLT_WIDTH, .DstBottom = BLT_ROWS, .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
    args.Flags.Present = TRUE;

    const struct {
        HRESULT render, source_lock, source_unlock, destination_lock, destination_unlock;
        BOOL null_source, null_destination;
        HRESULT expected;
        UINT locks, unlocks;
        D3DKMT_HANDLE held;
    } cases[] = {
        { .expected = S_OK, .locks = 2, .unlocks = 2 },
        { .render = E_ABORT, .expected = E_ABORT },
        { .source_lock = E_ACCESSDENIED, .expected = E_ACCESSDENIED, .locks = 1 },
        { .source_unlock = E_HANDLE, .expected = E_HANDLE, .locks = 1, .unlocks = 1, .held = 100 },
        { .null_source = TRUE, .expected = E_FAIL, .locks = 1, .unlocks = 1 },
        { .null_source = TRUE, .source_unlock = E_HANDLE, .expected = E_FAIL,
          .locks = 1, .unlocks = 1, .held = 100 },
        { .destination_lock = E_ACCESSDENIED, .expected = E_ACCESSDENIED, .locks = 2, .unlocks = 1 },
        { .null_destination = TRUE, .expected = E_FAIL, .locks = 2, .unlocks = 2 },
        { .destination_unlock = E_HANDLE, .expected = E_HANDLE, .locks = 2, .unlocks = 2, .held = 101 },
    };
    BYTE original[sizeof(f.source)];
    HANDLE backing = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL,
        PAGE_READWRITE, 0, sizeof(original), NULL);
    assert(backing);
    BYTE *read_view = MapViewOfFile(backing, FILE_MAP_READ, 0, 0, sizeof(original));
    BYTE *write_view = MapViewOfFile(backing, FILE_MAP_WRITE, 0, 0, sizeof(original));
    assert(read_view && write_view && read_view != write_view);
    for (UINT i = 0; i < sizeof(original); ++i)
        original[i] = pitch_blt_pixel(i / BLT_PADDED, i % BLT_PADDED);
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        f = (struct pitch_blt_fixture){.shared_source = read_view, .shared_destination = write_view,
            .render_status = cases[i].render, .source_lock_status = cases[i].source_lock,
            .source_unlock_status = cases[i].source_unlock,
            .destination_lock_status = cases[i].destination_lock,
            .destination_unlock_status = cases[i].destination_unlock,
            .null_source = cases[i].null_source, .null_destination = cases[i].null_destination};
        memcpy(write_view, original, sizeof(original));
        device.render_pending = TRUE;
        HRESULT status = osvgpu_dxgi_blt(&args);
        if (status != cases[i].expected)
            fprintf(stderr, "Shared Blt case %u returned %#lx, expected %#lx\n",
                i, (unsigned long)status, (unsigned long)cases[i].expected);
        assert(status == cases[i].expected);
        assert(f.rendered == 1 && f.locks == cases[i].locks && f.unlocks == cases[i].unlocks);
        assert(f.held == cases[i].held && !memcmp(read_view, original, sizeof(original)));
    }

    args.Rotate = DXGI_DDI_MODE_ROTATION_ROTATE180;
    f = (struct pitch_blt_fixture){.shared_source = read_view, .shared_destination = write_view};
    device.render_pending = TRUE;
    assert(osvgpu_dxgi_blt(&args) == S_OK);
    for (UINT y = 0; y < BLT_ROWS; ++y) {
        for (UINT x = 0; x < BLT_WIDTH; ++x)
            assert(!memcmp(read_view + y * BLT_PADDED + x * 4,
                original + (BLT_ROWS - 1 - y) * BLT_PADDED + (BLT_WIDTH - 1 - x) * 4, 4));
    }
    args.Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY;

    /* A 2x3 source with values 10,20 / 30,40 / 50,60.
     * Each rotated result starts at a nonzero destination offset. */
    source.desc.width = 2;
    source.desc.height = 3;
    args.DstLeft = args.DstTop = 1;
    args.DstRight = 4;
    args.DstBottom = 3;
    const BYTE rotations[][6] = {{20,40,60,10,30,50}, {50,30,10,60,40,20}};
    for (UINT which = 0; which < 3; ++which) {
        f = (struct pitch_blt_fixture){0};
        for (UINT pixel = 0; pixel < 6; ++pixel)
            memset(f.source + (pixel / 2) * BLT_PADDED + (pixel % 2) * 4, 10 * (pixel + 1), 4);
        args.Rotate = which == 1 ? DXGI_DDI_MODE_ROTATION_ROTATE270 : DXGI_DDI_MODE_ROTATION_ROTATE90;
        if (which == 2) {
            args.Flags.Stretch = TRUE;
            args.DstRight = args.DstBottom = 2;
        }
        device.render_pending = TRUE;
        assert(osvgpu_dxgi_blt(&args) == S_OK);
        for (UINT y = 0; y < args.DstBottom - 1; ++y)
            for (UINT x = 0; x < args.DstRight - 1; ++x)
                for (UINT channel = 0; channel < 4; ++channel)
                    assert(f.destination[(1 + y) * BLT_PADDED + (1 + x) * 4 + channel] ==
                           (which == 2 ? 35 : rotations[which][3 * y + x]));
        assert(f.destination[BLT_PADDED] == 0);
    }
    source.desc.width = BLT_WIDTH;
    source.desc.height = BLT_ROWS;
    args.DstRight = BLT_WIDTH;
    args.Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY;
    args.Flags.Stretch = FALSE;

    /* Synthetic overlapping views stress the copy independently of which
     * descriptors Windows will expose for a single shared allocation. */
    source.desc.width -= 2;
    source.desc.height -= 2;
    source.desc.pitch = BLT_TIGHT;
    args.DstLeft = 2;
    args.DstTop = 1;
    args.DstBottom = BLT_ROWS - 1;
    for (UINT convert = 0; convert <= 1; ++convert) {
        if (convert)
            destination.desc.format = DXGI_FORMAT_R8G8B8A8_UNORM;
        f = (struct pitch_blt_fixture){.shared_source = read_view, .shared_destination = write_view};
        memcpy(write_view, original, sizeof(original));
        device.render_pending = TRUE;
        assert(osvgpu_dxgi_blt(&args) == S_OK);
        assert(f.rendered == 1 && f.locks == 2 && f.unlocks == 2 && !f.held);
        for (UINT i = 0; i < sizeof(original); ++i) {
            UINT row = i / BLT_PADDED, byte = i % BLT_PADDED;
            BYTE expected = original[i];
            if (row >= args.DstTop && row < args.DstBottom && byte >= 8 && byte < BLT_TIGHT) {
                UINT src_byte = byte - 8;
                if (convert && (src_byte % 4 == 0 || src_byte % 4 == 2))
                    src_byte ^= 2;
                expected = original[(row - args.DstTop) * BLT_TIGHT + src_byte];
            }
            assert(read_view[i] == expected);
        }
    }
    assert(UnmapViewOfFile(write_view) && UnmapViewOfFile(read_view));
    assert(CloseHandle(backing));
    puts("DXGI Blt shared backing: sequential locks, overlapping snapshots and failures passed");
}

static void test_dxgi_present_blt_pitch(void)
{
    struct pitch_blt_fixture f = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnRenderCb = pitch_blt_render,
        .pfnLockCb = pitch_blt_lock, .pfnUnlockCb = pitch_blt_unlock};
    UINT command = 0;
    D3DDDI_ALLOCATIONLIST allocation = {.hAllocation = 100, .WriteOperation = TRUE};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .runtime_device = {&f}, .callbacks = &callbacks, .context_created = TRUE,
        .context = (HANDLE)1, .command_buffer = &command, .command_buffer_size = sizeof(command),
        .allocation_list = &allocation, .allocation_list_size = 1,
        .pending_command_bytes = sizeof(command), .pending_allocations = 1,
        .gpu_color_copy = TRUE};
    osvgpu_umd_resource source, destination;
    DXGI_DDI_ARG_BLT args = {.hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device,
        .hSrcResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source,
        .hDstResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination,
        .DstLeft = 2, .DstTop = 1, .DstRight = BLT_WIDTH, .DstBottom = BLT_ROWS - 1,
        .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
    args.Flags.Present = TRUE;

    for (UINT src_pitch = BLT_TIGHT; src_pitch <= BLT_PADDED; src_pitch += 16) {
        for (UINT dst_pitch = BLT_TIGHT; dst_pitch <= BLT_PADDED; dst_pitch += 16) {
            osvgpu_umd_standard_desc desc = {.magic = OSVGPU_WDDM_PRIMARY_MAGIC,
                .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(desc),
                .width = BLT_WIDTH - 2, .height = BLT_ROWS - 2, .pitch = src_pitch,
                .format = DXGI_FORMAT_B8G8R8A8_UNORM,
                .allocation_bytes = sizeof(f.source)};
            D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = 100,
                .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
            D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &info};
            osvgpu_open_resource((D3D10DDI_HDEVICE){&device}, &open,
                (D3D10DDI_HRESOURCE){&source}, (D3D10DDI_HRTRESOURCE){0});
            desc.width = BLT_WIDTH;
            desc.height = BLT_ROWS;
            desc.pitch = dst_pitch;
            info.hAllocation = 101;
            osvgpu_open_resource((D3D10DDI_HDEVICE){&device}, &open,
                (D3D10DDI_HRESOURCE){&destination}, (D3D10DDI_HRTRESOURCE){0});
            assert(source.allocated && destination.allocated);
            assert(source.desc.pitch == src_pitch && destination.desc.pitch == dst_pitch);

            memset(f.source, 0xa5, sizeof(f.source));
            for (UINT row = 0; row < BLT_ROWS - 2; ++row)
                for (UINT byte = 0; byte < (BLT_WIDTH - 2) * 4; ++byte)
                    f.source[row * src_pitch + byte] = pitch_blt_pixel(row, byte);

            for (UINT fail = 0; fail <= 1; ++fail) {
                f.rendered = f.locks = f.unlocks = 0;
                f.destination_lock_status = fail ? E_ACCESSDENIED : S_OK;
                memset(f.destination, 0xcc, sizeof(f.destination));
                device.render_pending = TRUE;
                assert(osvgpu_dxgi_blt(&args) == f.destination_lock_status);
                assert(f.rendered == 1 && f.locks == 2 && f.unlocks == (fail ? 1u : 2u));

                for (UINT row = 0; row < BLT_ROWS; ++row)
                    for (UINT byte = 0; byte < dst_pitch; ++byte) {
                        BYTE expected = 0xcc;
                        if (!fail && row > 0 && row < BLT_ROWS - 1 &&
                            byte >= 8 && byte < BLT_WIDTH * 4)
                            expected = pitch_blt_pixel(row - 1, byte - 8);
                        assert(f.destination[row * dst_pitch + byte] == expected);
                    }
                for (UINT byte = BLT_ROWS * dst_pitch; byte < sizeof(f.destination); ++byte)
                    assert(f.destination[byte] == 0xcc);
            }

            /* Invalid backing must fail before submit or any allocation lock. */
            f.rendered = f.locks = f.unlocks = 0;
            destination.desc.allocation_bytes = BLT_ROWS * dst_pitch - 1;
            assert(osvgpu_dxgi_blt(&args) == E_INVALIDARG);
            assert(!f.rendered && !f.locks && !f.unlocks);
        }
    }
    puts("DXGI Present Blt: independent 1264/1280 strides, clipping, padding and lock failure passed");
}

static BOOL fail_present_allocation;
static HRESULT present_allocation_error;
static void APIENTRY present_error_test(D3D10DDI_HRTCORELAYER core, HRESULT error)
{
    (void)core;present_allocation_error=error;
}
static HANDLE query_completion;
static BOOL fail_query_completion;

static HRESULT APIENTRY enqueue_query_completion(HANDLE device,
    const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *signal)
{
    (void)device;
    assert(signal->hContext == (HANDLE)1 && signal->ObjectCount == 0);
    assert(signal->Flags.EnqueueCpuEvent && !signal->Flags.SignalAtSubmission);
    if (fail_query_completion)
        return E_FAIL;
    query_completion = signal->CpuEventHandle;
    return S_OK;
}

static void test_event_query(void)
{
    D3DDDI_DEVICECALLBACKS callbacks = {0};
    callbacks.pfnSignalSynchronizationObject2Cb = enqueue_query_completion;
    D3D10DDI_CORELAYER_DEVICECALLBACKS core = {0};
    core.pfnSetErrorCb = present_error_test;
    osvgpu_umd_device device = {0};
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.callbacks = &callbacks;
    device.core_callbacks = &core;
    device.context_created = TRUE;
    device.context = (HANDLE)1;
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_event_query storage = {.completion = (HANDLE)1};
    D3D10DDI_HQUERY query = {&storage};
    D3D10DDI_HRTQUERY runtime = {0};
    D3D10DDIARG_CREATEQUERY args = {D3D10DDI_QUERY_OCCLUSION, 0};
    osvgpu_create_query(handle, &args, query, runtime);
    assert(present_allocation_error == E_OUTOFMEMORY && storage.completion == NULL);
    /* A miniport with no sample counter refuses both query types. */
    args.Query = D3D10DDI_QUERY_OCCLUSIONPREDICATE;
    osvgpu_create_query(handle, &args, query, runtime);
    assert(present_allocation_error == E_OUTOFMEMORY && storage.completion == NULL);
    args.Query = D3D10DDI_QUERY_EVENT;
    assert(osvgpu_calc_private_query_size(handle, &args) == sizeof(storage));
    osvgpu_create_query(handle, &args, query, runtime);
    assert(device.last_error == S_OK);
    for (UINT i = 0; i < 2; ++i) {
        BOOL complete = FALSE;
        osvgpu_query_begin(handle, query);
        osvgpu_query_end(handle, query);
        assert(device.last_error == S_OK && storage.completion == query_completion);
        osvgpu_query_get_data(handle, query, &complete, sizeof(complete),
                              D3D10_DDI_GET_DATA_DO_NOT_FLUSH);
        assert(!complete && present_allocation_error == DXGI_DDI_ERR_WASSTILLDRAWING);
        assert(SetEvent(query_completion));
        osvgpu_query_get_data(handle, query, &complete, sizeof(complete), 0);
        assert(complete && device.last_error == S_OK);
    }
    /* A failed End must not reuse the signaled event from the prior End. */
    fail_query_completion = TRUE;
    osvgpu_query_end(handle, query);
    assert(storage.completion == NULL && storage.failed);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED);
    BOOL complete = FALSE;
    osvgpu_query_get_data(handle, query, &complete, sizeof(complete), 0);
    assert(!complete && device.last_error == D3DDDIERR_DEVICEREMOVED);
    fail_query_completion = FALSE;
    osvgpu_query_end(handle, query);
    assert(storage.completion == query_completion && !storage.failed);
    osvgpu_query_get_data(handle, query, &complete, sizeof(complete), 0);
    assert(!complete && device.last_error == DXGI_DDI_ERR_WASSTILLDRAWING);
    assert(SetEvent(query_completion));
    osvgpu_query_get_data(handle, query, &complete, sizeof(complete), 0);
    assert(complete && device.last_error == S_OK);
    osvgpu_destroy_query(handle, query);
}

struct query_mock {
    osvgpu_umd_device *device;
    union {
        struct osvgpu_sample_report samples;
        struct osvgpu_timestamp_report timestamp;
    } report;
    UINT64 next_samples, next_time;
    UINT renders;
};

static HRESULT APIENTRY render_query(HANDLE handle, D3DDDICB_RENDER *render)
{
    struct query_mock *mock = handle;
    const UINT *header = mock->device->command_buffer;
    const D3DDDI_ALLOCATIONLIST *refs = mock->device->allocation_list;
    assert(header[2] == render->CommandLength);
    assert(refs[render->NumAllocations - 1].hAllocation == 900 &&
           refs[render->NumAllocations - 1].WriteOperation);
    if (header[3] == OSVGPU_WDDM_COMMAND_COUNTED_DRAW) {
        const struct osvgpu_wddm_counted_draw *packet = (const void *)header;
        const struct osvgpu_wddm_draw *draw = (const void *)(packet + 1);
        assert(render->NumAllocations == 2 && !packet->report_offset &&
               refs[0].hAllocation == 901 && draw->operation == OSVGPU_WDDM_COMMAND_DRAW);
        assert(mock->report.samples.samples == UINT64_MAX);
        mock->report.samples.samples = mock->next_samples;
    } else {
        const struct osvgpu_wddm_timestamp *packet = (const void *)header;
        assert(packet->operation == OSVGPU_WDDM_COMMAND_TIMESTAMP &&
               render->NumAllocations == 1 && packet->marker &&
               mock->report.timestamp.marker == ~packet->marker);
        mock->report.timestamp.marker = packet->marker;
        mock->report.timestamp.nanoseconds = mock->next_time;
    }
    ++mock->renders;
    return S_OK;
}

static HRESULT APIENTRY lock_query(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct query_mock *mock = handle;
    assert(lock->hAllocation == 900 && lock->Flags.ReadOnly && lock->Flags.LockEntire);
    lock->pData = &mock->report;
    return S_OK;
}

static HRESULT APIENTRY unlock_query(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    (void)handle;
    assert(unlock->NumAllocations == 1 && *unlock->phAllocations == 900);
    return S_OK;
}

static void begin_test_query(osvgpu_umd_device *device, osvgpu_umd_event_query *storage,
                             D3D10DDI_QUERY type)
{
    D3D10DDI_HDEVICE h = {device};
    D3D10DDI_HQUERY query = {storage};
    const D3D10DDIARG_CREATEQUERY args = {type, 0};
    osvgpu_create_query(h, &args, query, (D3D10DDI_HRTQUERY){0});
    assert(device->last_error == S_OK);
    osvgpu_query_begin(h, query);
}

static void end_test_query(osvgpu_umd_device *device, osvgpu_umd_event_query *storage,
                           void *data, UINT size)
{
    D3D10DDI_HDEVICE h = {device};
    D3D10DDI_HQUERY query = {storage};
    osvgpu_query_end(h, query);
    assert(device->last_error == S_OK && storage->completion == query_completion);
    osvgpu_query_get_data(h, query, NULL, 0, D3D10_DDI_GET_DATA_DO_NOT_FLUSH);
    assert(device->last_error == DXGI_DDI_ERR_WASSTILLDRAWING);
    assert(SetEvent(query_completion));
    osvgpu_query_get_data(h, query, data, size, 0);
    assert(device->last_error == S_OK);
}

static void issue_mock_counted_draw(struct query_mock *mock, UINT64 samples)
{
    osvgpu_umd_device *device = mock->device;
    const struct osvgpu_wddm_draw draw = {
        .operation = OSVGPU_WDDM_COMMAND_DRAW, .size = sizeof(draw),
        .topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST, .count = 6, .instances = 2,
    };
    UINT bytes = sizeof(draw), refs = 1;
    memcpy(device->command_buffer, &draw, bytes);
    device->allocation_list[0].hAllocation = 901;
    mock->next_samples = samples;
    assert(osvgpu_has_sample_query(device));
    osvgpu_wrap_counted_draw(device, &bytes, &refs);
    device->pending_command_bytes = bytes;
    device->pending_allocations = refs;
    device->render_pending = TRUE;
    const HRESULT status = osvgpu_submit_pending_render(device);
    assert(SUCCEEDED(osvgpu_record_query_draw(device, &draw, TRUE, FALSE, status)));
}

static void test_extended_format_admission(void)
{
    osvgpu_umd_adapter adapter = {0};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .adapter = &adapter, .qualify_rgba8_4x = TRUE};
    const D3D10DDI_HDEVICE h = {&device};
    D3D10DDI_MIPINFO mips[] = {{16, 8, 1, 16, 8, 1}, {8, 4, 1, 8, 4, 1}, {4, 2, 1, 4, 4, 1}};
    D3D10DDIARG_CREATERESOURCE a = {.pMipInfoList = mips, .MipLevels = 3, .ArraySize = 1,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_DEFAULT,
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE, .SampleDesc = {1, 0}};
    const DXGI_FORMAT formats[] = {DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC1_UNORM_SRGB,
        DXGI_FORMAT_BC2_UNORM, DXGI_FORMAT_BC2_UNORM_SRGB, DXGI_FORMAT_BC3_UNORM,
        DXGI_FORMAT_BC3_UNORM_SRGB, DXGI_FORMAT_BC4_UNORM, DXGI_FORMAT_BC4_SNORM,
        DXGI_FORMAT_BC5_UNORM, DXGI_FORMAT_BC5_SNORM, DXGI_FORMAT_BC6H_UF16, DXGI_FORMAT_BC6H_SF16,
        DXGI_FORMAT_BC7_UNORM, DXGI_FORMAT_BC7_UNORM_SRGB, DXGI_FORMAT_R11G11B10_FLOAT,
        DXGI_FORMAT_R9G9B9E5_SHAREDEXP, DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_B5G6R5_UNORM,
        DXGI_FORMAT_B5G5R5A1_UNORM, DXGI_FORMAT_B4G4R4A4_UNORM};
    for (unsigned i = 0; i < ARRAYSIZE(formats); ++i) {
        UINT flags = 0;
        a.Format = formats[i];
        if (osvgpu_bc_block_bytes(a.Format)) {
            adapter.features4 = 0;
            osvgpu_check_format_support(h, a.Format, &flags);
            assert(!(flags & D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE));
            adapter.features4 = OSVGPU_UMD_FEATURE4_TYPED_BC;
        }
        osvgpu_check_format_support(h, a.Format, &flags);
        assert(flags & D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE);
        assert(osvgpu_calc_private_resource_size(h, &a) == sizeof(osvgpu_umd_resource));
    }
    const DXGI_FORMAT ms_formats[] = {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT,
        DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_D32_FLOAT};
    if (OSVGPU_INTERNAL_D3D_MSAA_EXTENDED) {
        adapter.features4 = OSVGPU_UMD_FEATURE4_D3D_MSAA_EXTENDED;
        a.MipLevels = 1;
        for (unsigned i = 0; i < ARRAYSIZE(ms_formats); ++i)
            for (UINT samples = 4; samples <= 8; samples *= 2) {
                UINT quality;
                a.Format = ms_formats[i];
                a.SampleDesc.Count = samples;
                a.BindFlags = i < 2 ? D3D10_DDI_BIND_RENDER_TARGET : D3D10_DDI_BIND_DEPTH_STENCIL;
                osvgpu_check_multisample(h, a.Format, samples, &quality);
                assert(quality == 1);
                assert(osvgpu_calc_private_resource_size(h, &a) == sizeof(osvgpu_umd_resource));
            }
        adapter.features4 = 0;
        UINT quality;
        osvgpu_check_multisample(h, DXGI_FORMAT_R8G8B8A8_UNORM, 8, &quality);
        assert(!quality);
    }
    puts("EXTENDED_FORMAT_ADMISSION=PASS");
}

static void test_counted_queries(void)
{
    osvgpu_umd_device device = {0};
    struct query_mock mock = {.device = &device};
    osvgpu_umd_adapter adapter = {0};
    osvgpu_umd_resource report = {.device = &device, .allocation = 900,
        .resident = TRUE, .pixels = &mock.report};
    BYTE command[sizeof(struct osvgpu_wddm_counted_draw) + sizeof(struct osvgpu_wddm_draw)];
    D3DDDI_ALLOCATIONLIST refs[2] = {0};
    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnRenderCb = render_query, .pfnLockCb = lock_query, .pfnUnlockCb = unlock_query,
        .pfnSignalSynchronizationObject2Cb = enqueue_query_completion,
    };
    device.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    device.context_created = TRUE;
    device.context = (HANDLE)1;
    device.runtime_device.handle = &mock;
    device.adapter = &adapter;
    adapter.adapter_info.features3 = OSVGPU_UMD_FEATURE3_COUNTED_DRAW | OSVGPU_UMD_FEATURE3_TIMESTAMP_PACKET;
    device.callbacks = &callbacks;
    device.query_report = &report;
    device.command_buffer = command;
    device.command_buffer_size = sizeof(command);
    device.allocation_list = refs;
    device.allocation_list_size = ARRAYSIZE(refs);
    const D3D10DDI_HDEVICE h = {&device};
    osvgpu_umd_event_query occlusion, predicate, so, pipeline10, pipeline11, time, interval;

    begin_test_query(&device, &occlusion, D3D10DDI_QUERY_OCCLUSION);
    begin_test_query(&device, &predicate, D3D10DDI_QUERY_OCCLUSIONPREDICATE);
    begin_test_query(&device, &so, D3D11DDI_QUERY_STREAMOUTPUTSTATS_STREAM2);
    begin_test_query(&device, &pipeline10, D3D10DDI_QUERY_PIPELINESTATS);
    begin_test_query(&device, &pipeline11, D3D11DDI_QUERY_PIPELINESTATS);
    issue_mock_counted_draw(&mock, UINT64_C(0x100000011));
    issue_mock_counted_draw(&mock, 7);
    UINT64 samples = 0;
    end_test_query(&device, &occlusion, &samples, sizeof(samples));
    assert(samples == UINT64_C(0x100000018));
    osvgpu_destroy_query(h, (D3D10DDI_HQUERY){&occlusion});

    D3D10_DDI_QUERY_DATA_SO_STATISTICS so_stats = {1, 1};
    end_test_query(&device, &so, &so_stats, sizeof(so_stats));
    assert(!so_stats.NumPrimitivesWritten && !so_stats.PrimitivesStorageNeeded);
    osvgpu_destroy_query(h, (D3D10DDI_HQUERY){&so});

    D3D10_DDI_QUERY_DATA_PIPELINE_STATISTICS stats10 = {0};
    D3D11_DDI_QUERY_DATA_PIPELINE_STATISTICS stats11 = {0};
    end_test_query(&device, &pipeline10, &stats10, sizeof(stats10));
    end_test_query(&device, &pipeline11, &stats11, sizeof(stats11));
    assert(stats10.IAVertices == 24 && stats10.IAPrimitives == 8 &&
           stats10.VSInvocations == 24 && stats10.CInvocations == 8 &&
           stats10.CPrimitives == 8 && !stats10.PSInvocations && !stats10.GSInvocations);
    assert(!memcmp(&stats10, &stats11, sizeof(stats10)) &&
           !stats11.HSInvocations && !stats11.DSInvocations && !stats11.CSInvocations);
    osvgpu_destroy_query(h, (D3D10DDI_HQUERY){&pipeline10});
    osvgpu_destroy_query(h, (D3D10DDI_HQUERY){&pipeline11});

    const D3D10DDI_HQUERY pred = {&predicate};
    for (unsigned pass = 0; pass < 2; ++pass) {
        BOOL visible = FALSE;
        end_test_query(&device, &predicate, &visible, sizeof(visible));
        assert(visible == !pass);
        osvgpu_set_predication(h, pred, visible);
        const UINT renders = mock.renders;
        osvgpu_draw(h, 3, 0);
        osvgpu_copy_resource(h, (D3D10DDI_HRESOURCE){0}, (D3D10DDI_HRESOURCE){0});
        assert(device.predicate_skip && device.last_error == S_OK && mock.renders == renders);
        osvgpu_set_predication(h, pred, !visible);
        assert(!device.predicate_skip);
        osvgpu_set_predication(h, pred, visible);
        osvgpu_set_predication(h, (D3D10DDI_HQUERY){0}, FALSE);
        assert(!device.predicate_skip);
        if (!pass) {
            osvgpu_query_begin(h, pred);
            issue_mock_counted_draw(&mock, 0);
        }
    }
    osvgpu_destroy_query(h, pred);

    mock.next_time = 100;
    begin_test_query(&device, &interval, D3D10DDI_QUERY_TIMESTAMPDISJOINT);
    begin_test_query(&device, &time, D3D10DDI_QUERY_TIMESTAMP);
    mock.next_time = UINT64_C(0x100000050);
    UINT64 timestamp = 0;
    end_test_query(&device, &time, &timestamp, sizeof(timestamp));
    assert(timestamp == mock.next_time);
    osvgpu_destroy_query(h, (D3D10DDI_HQUERY){&time});

    ++mock.next_time;
    D3D10_DDI_QUERY_DATA_TIMESTAMP_DISJOINT disjoint = {0};
    end_test_query(&device, &interval, &disjoint, sizeof(disjoint));
    assert(disjoint.Frequency == UINT64_C(1000000000) && !disjoint.Disjoint);
    osvgpu_query_begin(h, (D3D10DDI_HQUERY){&interval});
    mock.next_time = 1;
    end_test_query(&device, &interval, &disjoint, sizeof(disjoint));
    assert(disjoint.Disjoint);
    osvgpu_destroy_query(h, (D3D10DDI_HQUERY){&interval});
    assert(!device.active_queries && mock.renders == 8);
    puts("D3D_QUERY_TYPES=PASS occlusion predicate so pipeline10 pipeline11 timestamp disjoint");
}

static BOOL last_present_primary, expect_section_backed_present;
static HRESULT APIENTRY allocate_present_test(HANDLE handle,D3DDDICB_ALLOCATE *args)
{
    (void)handle;assert(args->NumAllocations==1);
    D3DDDI_ALLOCATIONINFO2 *info=&args->pAllocationInfo2[0];
    if(info->Flags.Primary){
        const osvgpu_umd_standard_desc *desc=info->pPrivateDriverData;
        assert(!info->pSystemMem && info->VidPnSourceId==0);
        assert(info->PrivateDriverDataSize==sizeof(*desc));
        assert(desc->magic==OSVGPU_WDDM_PRIMARY_MAGIC && desc->width==32 && desc->height==32);
        assert(desc->pitch>=128 && desc->allocation_bytes>=desc->pitch*32);
        assert(desc->format==DXGI_FORMAT_B8G8R8A8_UNORM);
    }else assert(info->pSystemMem || expect_section_backed_present);
    last_present_primary=info->Flags.Primary;
    if(fail_present_allocation)return E_OUTOFMEMORY;
    args->pAllocationInfo2[0].hAllocation=888;return S_OK;
}
/* A displayable optional primary is allocated like the mandatory one, so DXGI
 * may flip to it. Every other shape stays on copy presentation. */
static void test_flippable_optional_primary(osvgpu_umd_device *device,D3D10DDI_HDEVICE h,
    D3D10DDIARG_CREATERESOURCE *args,DXGI_DDI_PRIMARY_DESC *primary)
{
    const D3D10DDIARG_CREATERESOURCE saved=*args;
    D3D10DDI_HRTRESOURCE runtime={0};
    static BYTE texels[32*128];
    const D3D10_DDIARG_SUBRESOURCE_UP data={texels,128,sizeof(texels)};
    enum { flips, switched_off, not_displayable, shared, discard, srgb, with_data, cases };
    for(unsigned variant=0;variant<cases;variant++){
        *args=saved;device->flip_primaries=variant!=switched_off;
        args->MiscFlags=D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE;
        if(variant==not_displayable)args->MiscFlags=0;
        if(variant==shared)args->MiscFlags|=D3D10_DDI_RESOURCE_MISC_SHARED;
        if(variant==discard)args->MiscFlags|=D3D10_DDI_RESOURCE_MISC_DISCARD_ON_PRESENT;
        if(variant==srgb)args->Format=DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        if(variant==with_data)args->pInitialDataUP=&data;
        primary->Flags=DXGI_DDI_PRIMARY_OPTIONAL;primary->DriverFlags=0;
        expect_section_backed_present=variant==shared;
        osvgpu_umd_resource resource={0};D3D10DDI_HRESOURCE rh={&resource};
        last_present_primary=FALSE;device->last_error=S_OK;
        osvgpu_create_resource(h,args,rh,runtime);
        assert(resource.allocated && resource.allocation==888);
        const BOOL no_scanout=
            !!(primary->DriverFlags & DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT);
        if(variant==flips)
            assert(last_present_primary && !no_scanout && !resource.pixels);
        else
            assert(!last_present_primary && no_scanout);
        if(resource.pixels)assert(VirtualFree(resource.pixels,0,MEM_RELEASE));
    }
    expect_section_backed_present=FALSE;device->flip_primaries=FALSE;
    *args=saved;primary->Flags=0;primary->DriverFlags=0;
}
/* A8 and R8 are pitch-linear textures at one byte per texel (card #141): the
 * creation upload, UpdateSubresource and a staging copy must each follow the
 * caller's row pitch, which is not the width of the rows. */
static void test_one_byte_bytes(DXGI_FORMAT format)
{
    osvgpu_umd_device device={0};device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};D3DDDI_DEVICECALLBACKS callbacks={0};
    callbacks.pfnAllocateCb=allocate_present_test;device.callbacks=&callbacks;
    D3D10DDI_MIPINFO mip={0};mip.TexelWidth=mip.PhysicalWidth=16;
    mip.TexelHeight=mip.PhysicalHeight=4;mip.TexelDepth=mip.PhysicalDepth=1;
    BYTE source[4*40];for(unsigned i=0;i<sizeof(source);i++)source[i]=(BYTE)(i+1);
    const D3D10_DDIARG_SUBRESOURCE_UP initial={source,40,sizeof(source)};
    D3D10DDIARG_CREATERESOURCE args={0};args.pMipInfoList=&mip;
    args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;args.Usage=D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;args.Format=format;
    args.SampleDesc.Count=1;args.MipLevels=args.ArraySize=1;args.pInitialDataUP=&initial;
    osvgpu_umd_resource created={0};D3D10DDI_HRESOURCE created_handle={&created};
    D3D10DDI_HRTRESOURCE runtime={0};
    osvgpu_create_resource(h,&args,created_handle,runtime);
    assert(created.allocated && created.pixels && created.desc.pitch>=16);
    for(unsigned y=0;y<4;y++)for(unsigned x=0;x<16;x++)
        assert(((const BYTE *)created.pixels)[y*created.desc.pitch+x]==source[y*40+x]);
    assert(VirtualFree(created.pixels,0,MEM_RELEASE));

    update_locks=update_unlocks=0;
    callbacks.pfnLockCb=update_lock;callbacks.pfnUnlockCb=update_unlock;
    osvgpu_umd_resource r={0};D3D10DDI_HRESOURCE rh={&r};
    r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;r.device=&device;r.allocated=TRUE;r.allocation=777;
    r.usage=D3D10_DDI_USAGE_DEFAULT;r.desc.width=4;r.desc.height=3;r.desc.pitch=32;
    r.desc.allocation_bytes=96;r.desc.format=format;
    memset(update_memory,0xa5,sizeof(update_memory));
    osvgpu_update_buffer(h,rh,0,NULL,source,20,0);
    assert(device.last_error==S_OK && update_locks==1 && update_unlocks==1);
    for(unsigned i=0;i<sizeof(update_memory);i++)
        assert(update_memory[i]==(i<96 && i%32<4?source[(i/32)*20+i%32]:0xa5));
    memset(update_memory,0xa5,sizeof(update_memory));
    D3D10_DDI_BOX box={1,1,0,3,3,1};
    osvgpu_update_buffer(h,rh,0,&box,source,12,0);
    assert(device.last_error==S_OK && update_locks==2 && update_unlocks==2);
    for(unsigned i=0;i<sizeof(update_memory);i++){
        const unsigned row=i/32,col=i%32;
        assert(update_memory[i]==(row>=1 && row<3 && col>=1 && col<3?source[(row-1)*12+col-1]:0xa5));
    }
    /* One byte short of the box's row (card #276): row y from y times 1. */
    memset(update_memory,0xa5,sizeof(update_memory));
    osvgpu_update_buffer(h,rh,0,&box,source,1,0);
    assert(device.last_error==S_OK && update_locks==3 && update_unlocks==3);
    for(unsigned i=0;i<sizeof(update_memory);i++){
        const unsigned row=i/32,col=i%32;
        assert(update_memory[i]==(row>=1 && row<3 && col>=1 && col<3?source[(row-1)*1+col-1]:0xa5));
    }

    /* The default-to-staging copy between two different pitches. */
    osvgpu_umd_resource staging=r;staging.usage=D3D10_DDI_USAGE_STAGING;
    staging.desc.pitch=16;staging.desc.allocation_bytes=48;
    struct osvgpu_copy_view from,to;
    assert(osvgpu_copy_view_make(&r,0,&from) && osvgpu_copy_view_make(&staging,0,&to));
    assert(from.bpp==1 && to.bpp==1);
    BYTE gpu[96],cpu[48];for(unsigned i=0;i<sizeof(gpu);i++)gpu[i]=(BYTE)(200-i);
    memset(cpu,0xa5,sizeof(cpu));
    assert(osvgpu_copy_rectangle(&from,&to,gpu,cpu,0,0,0,0,4,3)==S_OK);
    for(unsigned i=0;i<sizeof(cpu);i++)
        assert(cpu[i]==(i%16<4?gpu[(i/16)*32+i%16]:0xa5));
}
/* An A8 or R8 render target has block-linear backing (card #170). Its creation
 * upload, a copy to and from linear staging rows and UpdateSubresource must put
 * every texel where the block-linear layout says. What the GPU writes into one
 * is not run here. */
static void test_one_byte_target_bytes(DXGI_FORMAT format)
{
    osvgpu_umd_device device={0};device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};D3DDDI_DEVICECALLBACKS callbacks={0};
    callbacks.pfnAllocateCb=allocate_present_test;device.callbacks=&callbacks;
    D3D10DDI_MIPINFO mip={0};mip.TexelWidth=mip.PhysicalWidth=100;
    mip.TexelHeight=mip.PhysicalHeight=20;mip.TexelDepth=mip.PhysicalDepth=1;
    static BYTE source[20*120];for(unsigned i=0;i<sizeof(source);i++)source[i]=(BYTE)(i*7+i/251);
    const D3D10_DDIARG_SUBRESOURCE_UP initial={source,120,sizeof(source)};
    D3D10DDIARG_CREATERESOURCE args={0};args.pMipInfoList=&mip;
    args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;args.Usage=D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET;args.Format=format;
    args.SampleDesc.Count=1;args.MipLevels=args.ArraySize=1;args.pInitialDataUP=&initial;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(osvgpu_umd_resource));
    osvgpu_umd_resource created={0};D3D10DDI_HRESOURCE created_handle={&created};
    D3D10DDI_HRTRESOURCE runtime={0};
    osvgpu_create_resource(h,&args,created_handle,runtime);
    assert(created.allocated && created.pixels);
    assert(created.desc.flags==(OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    assert(created.desc.pitch==128 && created.desc.allocation_bytes==4096 &&
           created.desc.format==(UINT)format);
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_color_mip_layout_make(format,100,20,1,&layout));
    unsigned moved=0;
    for(unsigned y=0;y<20;y++)for(unsigned x=0;x<100;x++){
        UINT offset;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        assert(((const BYTE *)created.pixels)[offset]==source[y*120+x]);
        moved+=offset!=y*128+x;
    }
    assert(moved);

    osvgpu_umd_resource staging={0};staging.usage=D3D10_DDI_USAGE_STAGING;
    staging.desc.width=100;staging.desc.height=20;staging.desc.pitch=128;
    staging.desc.allocation_bytes=4096;staging.desc.format=format;
    struct osvgpu_copy_view from,to;
    assert(osvgpu_copy_view_make(&created,0,&from) && osvgpu_copy_view_make(&staging,0,&to));
    assert(from.tiled && !to.tiled && from.bpp==1 && to.bpp==1);
    static BYTE rows[4096],back[4096];
    memset(rows,0xa5,sizeof(rows));
    assert(osvgpu_copy_rectangle(&from,&to,created.pixels,rows,0,0,0,0,100,20)==S_OK);
    for(unsigned i=0;i<sizeof(rows);i++)
        assert(rows[i]==(i/128<20 && i%128<100?source[(i/128)*120+i%128]:0xa5));
    memset(back,0,sizeof(back));
    assert(osvgpu_copy_rectangle(&to,&from,rows,back,0,0,0,0,100,20)==S_OK);
    for(unsigned y=0;y<20;y++)for(unsigned x=0;x<100;x++){
        UINT offset;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        assert(back[offset]==source[y*120+x]);
    }
    assert(VirtualFree(created.pixels,0,MEM_RELEASE));

    update_locks=update_unlocks=0;
    callbacks.pfnLockCb=update_lock;callbacks.pfnUnlockCb=update_unlock;
    osvgpu_umd_resource r={0};D3D10DDI_HRESOURCE rh={&r};
    r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;r.device=&device;r.allocated=TRUE;r.allocation=777;
    r.usage=D3D10_DDI_USAGE_DEFAULT;r.desc=created.desc;
    r.desc.height=8;r.desc.allocation_bytes=sizeof(update_memory);
    assert(!osvgpu_color_mip_layout_make(format,100,8,1,&layout) && layout.bytes==sizeof(update_memory));
    memset(update_memory,0xa5,sizeof(update_memory));
    const D3D10_DDI_BOX box={3,2,0,70,7,1};
    osvgpu_update_buffer(h,rh,0,&box,source,80,0);
    assert(device.last_error==S_OK && update_locks==1 && update_unlocks==1);
    static BYTE expected[sizeof(update_memory)];memset(expected,0xa5,sizeof(expected));
    for(unsigned y=2;y<7;y++)for(unsigned x=3;x<70;x++){
        UINT offset;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        expected[offset]=source[(y-2)*80+(x-3)];
    }
    assert(!memcmp(update_memory,expected,sizeof(expected)));
}
/* A caller may pass any pitch, 0 included, with an update of one row or one row
 * of blocks, because no second row is ever addressed (card #165). With more rows
 * any pitch is taken too: row y is read y times the pitch after the first (card
 * #276). */
static void test_one_row_linear_updates(DXGI_FORMAT format, UINT texel_bytes)
{
    update_locks=update_unlocks=0;
    osvgpu_umd_device device={0};device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};D3DDDI_DEVICECALLBACKS callbacks={0};
    callbacks.pfnLockCb=update_lock;callbacks.pfnUnlockCb=update_unlock;device.callbacks=&callbacks;
    osvgpu_umd_resource r={0};D3D10DDI_HRESOURCE rh={&r};
    r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;r.device=&device;r.allocated=TRUE;r.allocation=777;
    r.usage=D3D10_DDI_USAGE_DEFAULT;r.desc.width=4;r.desc.height=3;r.desc.pitch=32;
    r.desc.allocation_bytes=96;r.desc.format=format;
    BYTE source[64];for(unsigned i=0;i<sizeof(source);i++)source[i]=(BYTE)(i+1);
    const struct { D3D10_DDI_BOX box; UINT pitch; } rows[]={
        {{0,1,0,4,2,1},0},{{1,2,0,3,3,1},0},{{1,0,0,4,1,1},1},
    };
    for(unsigned c=0;c<ARRAYSIZE(rows);c++){
        const D3D10_DDI_BOX *box=&rows[c].box;
        const unsigned first=box->left*texel_bytes,bytes=(box->right-box->left)*texel_bytes;
        memset(update_memory,0xa5,sizeof(update_memory));
        osvgpu_update_buffer(h,rh,0,box,source,rows[c].pitch,0);
        assert(device.last_error==S_OK && update_locks==c+1 && update_unlocks==c+1);
        for(unsigned i=0;i<sizeof(update_memory);i++){
            const BOOL inside=i/32==(unsigned)box->top && i%32>=first && i%32<first+bytes;
            assert(update_memory[i]==(inside?source[i%32-first]:0xa5));
        }
    }
    /* Two rows by a box, and all three without one, below a row's length. */
    D3D10_DDI_BOX two={0,0,0,4,2,1};
    const struct { const D3D10_DDI_BOX *box; unsigned count; UINT pitch; } many[]={
        {&two,2,0},{&two,2,4*texel_bytes-1},{NULL,3,0},
    };
    for(unsigned c=0;c<ARRAYSIZE(many);c++){
        memset(update_memory,0xa5,sizeof(update_memory));
        osvgpu_update_buffer(h,rh,0,many[c].box,source,many[c].pitch,0);
        assert(device.last_error==S_OK && update_locks==4+c && update_unlocks==4+c);
        for(unsigned i=0;i<sizeof(update_memory);i++){
            const BOOL inside=i/32<many[c].count && i%32<4*texel_bytes;
            assert(update_memory[i]==(inside?source[(i/32)*many[c].pitch+i%32]:0xa5));
        }
    }

    /* A texture of one row, as a 1D texture or the last level, with no box. */
    r.desc.height=1;r.desc.allocation_bytes=32;
    memset(update_memory,0xa5,sizeof(update_memory));
    osvgpu_update_buffer(h,rh,0,NULL,source,0,0);
    assert(device.last_error==S_OK && update_locks==7 && update_unlocks==7);
    for(unsigned i=0;i<sizeof(update_memory);i++)
        assert(update_memory[i]==(i<4*texel_bytes?source[i]:0xa5));
}
/* The same for a pitch-linear BC3 texture, where a row is a row of blocks. */
static void test_one_row_linear_bc_updates(void)
{
    update_locks=update_unlocks=0;
    osvgpu_umd_device device={0};device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};D3DDDI_DEVICECALLBACKS callbacks={0};
    callbacks.pfnLockCb=update_lock;callbacks.pfnUnlockCb=update_unlock;device.callbacks=&callbacks;
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_bc3_layout_make(8,8,1,&layout));
    osvgpu_umd_resource r={0};D3D10DDI_HRESOURCE rh={&r};
    r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;r.device=&device;r.allocated=TRUE;r.allocation=777;
    r.usage=D3D10_DDI_USAGE_DEFAULT;
    r.desc.version=OSVGPU_UMD_RESOURCE_VERSION;r.desc.format=DXGI_FORMAT_BC3_UNORM;
    r.desc.width=r.desc.height=8;r.desc.pitch=layout.levels[0].row_bytes;
    r.desc.flags=OSVGPU_UMD_RESOURCE_LINEAR_BC3|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    r.desc.allocation_bytes=osvgpu_bc3_allocation_bytes(&layout);
    struct osvgpu_copy_view view;
    assert(osvgpu_copy_view_make(&r,0,&view) && view.compressed && !view.tiled);
    const unsigned pitch=layout.levels[0].row_bytes;
    assert(layout.levels[0].offset==0 && pitch+32<=sizeof(update_memory));
    BYTE source[64];for(unsigned i=0;i<sizeof(source);i++)source[i]=(BYTE)(i+1);
    memset(update_memory,0xa5,sizeof(update_memory));
    const D3D10_DDI_BOX second={0,4,0,8,8,1};
    osvgpu_update_buffer(h,rh,0,&second,source,0,0);
    assert(device.last_error==S_OK && update_locks==1 && update_unlocks==1);
    for(unsigned i=0;i<sizeof(update_memory);i++)
        assert(update_memory[i]==(i>=pitch && i<pitch+32?source[i-pitch]:0xa5));
    /* Both rows of blocks below a row's 32 bytes (card #276). */
    const UINT short_pitches[]={0,31};
    for(unsigned c=0;c<ARRAYSIZE(short_pitches);c++){
        memset(update_memory,0xa5,sizeof(update_memory));
        osvgpu_update_buffer(h,rh,0,NULL,source,short_pitches[c],0);
        assert(device.last_error==S_OK && update_locks==2+c && update_unlocks==2+c);
        for(unsigned i=0;i<sizeof(update_memory);i++){
            const unsigned block_row=i/pitch,col=i%pitch;
            assert(update_memory[i]==(block_row<2 && col<32?
                source[block_row*short_pitches[c]+col]:0xa5));
        }
    }
}
static void test_present_resource(void)
{
    osvgpu_umd_device device={0};device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};D3DDDI_DEVICECALLBACKS callbacks={0};
    callbacks.pfnAllocateCb=allocate_present_test;device.callbacks=&callbacks;
    D3D10DDI_MIPINFO mip={0};mip.TexelWidth=mip.PhysicalWidth=32;
    mip.TexelHeight=mip.PhysicalHeight=32;mip.TexelDepth=mip.PhysicalDepth=1;
    D3D10DDIARG_CREATERESOURCE args={0};args.pMipInfoList=&mip;
    args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;args.Usage=D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags=D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_PRESENT;
    args.Format=DXGI_FORMAT_B8G8R8A8_UNORM;args.SampleDesc.Count=1;args.MipLevels=args.ArraySize=1;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(osvgpu_umd_resource));
    DXGI_DDI_PRIMARY_DESC primary={0};args.pPrimaryDesc=&primary;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(osvgpu_umd_resource));
    primary.VidPnSourceId=1;
    assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    primary.VidPnSourceId=0;
    primary.Flags=DXGI_DDI_PRIMARY_OPTIONAL;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(osvgpu_umd_resource));
    primary.Flags|=DXGI_DDI_PRIMARY_STEREO;
    assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    primary.Flags=DXGI_DDI_PRIMARY_OPTIONAL;args.BindFlags&=~D3D10_DDI_BIND_PRESENT;
    assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    args.BindFlags|=D3D10_DDI_BIND_PRESENT;
    osvgpu_umd_resource resource={0};D3D10DDI_HRESOURCE rh={&resource};D3D10DDI_HRTRESOURCE runtime={0};
    osvgpu_create_resource(h,&args,rh,runtime);
    assert(resource.allocated && resource.allocation==888 && resource.pixels);
    assert(primary.DriverFlags & DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT);
    // The mock publishes no pages, so its backing can be reclaimed here.
    assert(VirtualFree(resource.pixels,0,MEM_RELEASE));
    primary.Flags=0;primary.DriverFlags=0;
    memset(&resource,0,sizeof(resource));
    osvgpu_create_resource(h,&args,rh,runtime);
    assert(resource.allocated && resource.allocation==888 && !resource.pixels);
    assert(!(primary.DriverFlags & DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT));
    test_flippable_optional_primary(&device,h,&args,&primary);
    args.pPrimaryDesc=NULL;args.Usage=D3D10_DDI_USAGE_IMMUTABLE;
    args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    BYTE pixels[32*144];for(unsigned i=0;i<sizeof(pixels);i++)pixels[i]=(BYTE)(i*13);
    D3D10_DDIARG_SUBRESOURCE_UP initial={0};initial.pSysMem=pixels;initial.SysMemPitch=144;
    args.pInitialDataUP=&initial;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(osvgpu_umd_resource));
    memset(&resource,0,sizeof(resource));osvgpu_create_resource(h,&args,rh,runtime);
    assert(resource.allocated && resource.pixels);
    for(unsigned y=0;y<32;y++){
        assert(!memcmp((BYTE *)resource.pixels+y*resource.desc.pitch,pixels+y*144,128));
        for(unsigned x=128;x<resource.desc.pitch;x++)assert(!((BYTE *)resource.pixels)[y*resource.desc.pitch+x]);
    }
    assert(VirtualFree(resource.pixels,0,MEM_RELEASE));
    initial.SysMemPitch=127;assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(osvgpu_umd_resource)); /* card #249 */
    initial.SysMemPitch=144;args.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE;
    assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    args.MapFlags=0;args.BindFlags|=D3D10_DDI_BIND_RENDER_TARGET;
    assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    args.Usage=D3D10_DDI_USAGE_STAGING;args.pInitialDataUP=NULL;
    args.BindFlags=0;args.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(resource));
    memset(&resource,0,sizeof(resource));osvgpu_create_resource(h,&args,rh,runtime);
    assert(resource.allocated && resource.map_flags==D3D10_DDI_CPU_ACCESS_WRITE);
    assert(VirtualFree(resource.pixels,0,MEM_RELEASE));
    args.MapFlags=0;assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    args.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(resource));
    args.MapFlags|=4;assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    args.MapFlags=0;args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE|D3D10_DDI_BIND_RENDER_TARGET;
    // Large metadata now succeeds; actual allocation failures reach the runtime.
    args.Usage=D3D10_DDI_USAGE_DEFAULT;args.pInitialDataUP=NULL;
    mip.TexelWidth=mip.PhysicalWidth=960;mip.TexelHeight=mip.PhysicalHeight=640;
    memset(&resource,0,sizeof(resource));device.last_error=S_OK;
    osvgpu_create_resource(h,&args,rh,runtime);
    assert(resource.allocated && resource.desc.allocation_bytes==2457600);
    assert(VirtualFree(resource.pixels,0,MEM_RELEASE));
    mip.TexelWidth=mip.PhysicalWidth=2080;mip.TexelHeight=mip.PhysicalHeight=800;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(resource));
    osvgpu_create_resource(h,&args,rh,runtime);
    assert(resource.allocated && resource.desc.width==2080 && resource.desc.height==800);
    assert(resource.desc.allocation_bytes<=OSVGPU_UMD_MAX_RESOURCE_BYTES);
    assert(VirtualFree(resource.pixels,0,MEM_RELEASE));
    mip.TexelWidth=mip.PhysicalWidth=8192;mip.TexelHeight=mip.PhysicalHeight=1;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(resource));
    mip.TexelWidth=8193;assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    mip.TexelWidth=mip.PhysicalWidth=1;mip.TexelHeight=mip.PhysicalHeight=8192;
    assert(osvgpu_calc_private_resource_size(h,&args)==sizeof(resource));
    mip.TexelHeight=8193;assert(osvgpu_calc_private_resource_size(h,&args)==(SIZE_T)-1);
    mip.TexelHeight=8192;
    D3D10DDI_CORELAYER_DEVICECALLBACKS core={0};core.pfnSetErrorCb=present_error_test;
    device.core_callbacks=&core;fail_present_allocation=TRUE;present_allocation_error=S_OK;
    memset(&resource,0,sizeof(resource));
    osvgpu_create_resource(h,&args,rh,runtime);
    assert(device.last_error==E_OUTOFMEMORY && !resource.allocated && !resource.pixels);
    assert(present_allocation_error==E_OUTOFMEMORY);fail_present_allocation=FALSE;


}
/* Custom BORDER colours (card #103): each bound sampler's colour reaches the
 * draw's table, equal colours share an entry across both stages, the packet
 * passes the miniport's validation, and a fifth colour drops the draw. */
static void test_draw_border_colors(void)
{
    static osvgpu_umd_device d;
    static osvgpu_umd_shader vs, ps;
    static osvgpu_umd_sampler samplers[8];
    static struct osvgpu_draw_textures t;
    static const FLOAT colours[8][4] = {
        {0.5f, 0.5f, 0.5f, 1.0f},  /* grey */
        {1.0f, 0.0f, 0.0f, 1.0f},  /* red */
        {0.5f, 0.5f, 0.5f, 1.0f},  /* grey again */
        {1.0f, 0.0f, 0.0f, 1.0f},  /* unused: this sampler clamps */
        {0.0f, 0.0f, 1.0f, 0.5f},  /* blue, half transparent */
        {-1.0f, 2.0f, 0.0f, 3.0f}, /* outside 0..1 */
        {0.25f, 0.0f, 0.0f, 1.0f}, /* the fifth colour */
        {0.5f, 0.5f, 0.5f, 1.0f},
    };
    osvgpu_umd_resource target = {0};
    osvgpu_umd_resource *refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
    UINT count = 0;
    BOOL active = FALSE;

    memset(&d, 0, sizeof(d));
    memset(&vs, 0, sizeof(vs));
    memset(&ps, 0, sizeof(ps));
    for (UINT i = 0; i < ARRAYSIZE(samplers); ++i) {
        D3D10_DDI_SAMPLER_DESC desc = {0};
        desc.Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_POINT;
        desc.AddressU = desc.AddressV = D3D10_DDI_TEXTURE_ADDRESS_BORDER;
        desc.AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
        if (i == 3)
            desc.AddressU = desc.AddressV = D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
        if (i == 4)
            desc.AddressV = D3D10_DDI_TEXTURE_ADDRESS_WRAP;
        desc.MaxLOD = 3.402823466e38f;
        memcpy(desc.BorderColor, colours[i], sizeof(desc.BorderColor));
        samplers[i] = (osvgpu_umd_sampler){.device = &d, .desc = desc,
            .packet_supported = TRUE};
        assert(osvgpu_sampler_packet(&desc, &samplers[i].packet));
    }
    d.shaders[1] = &vs;
    d.shaders[0] = &ps;
    vs.program.sampler_mask = 1;
    ps.program.sampler_mask = 0x3f;
    d.samplers[0][0] = &samplers[7];
    for (UINT slot = 0; slot < 6; ++slot)
        d.samplers[1][slot] = &samplers[slot];
    assert(osvgpu_draw_textures(&d, &t, refs, &count, &target, 0, &active) ==
           S_OK && active);
    assert(t.samplers[0][0].address_u == OSVGPU_ADDRESS_BORDER_CUSTOM);
    const UINT entry[6] = {0, 1, 0, 0, 2, 3};
    for (UINT slot = 0; slot < 6; ++slot) {
        const struct osvgpu_texture_sampler *s = &t.samplers[1][slot];
        assert(s->address_w == 3);
        if (slot == 3) {
            assert(s->address_u == 3 && s->address_v == 3);
            continue;
        }
        assert(s->address_u == OSVGPU_ADDRESS_BORDER_CUSTOM + entry[slot]);
        assert(s->address_v == (slot == 4 ? 1 : s->address_u));
        assert(!memcmp(t.borders[entry[slot]].rgba, colours[slot], 16));
    }
    /* The 8-bit sRGB copy: red, green and blue encoded and clamped to 0..1. */
    assert(t.borders[0].srgb == 0x00bcbcbcu);
    assert(t.borders[1].srgb == 0x000000ffu);
    assert(t.borders[2].srgb == 0x00ff0000u);
    assert(t.borders[3].srgb == 0x0000ff00u);
    const struct osvgpu_draw_allocation only = {
        UINT64_C(0x1000000000), 64 * 64 * 4, 0, 64, 64, 256,
        OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM};
    assert(!osvgpu_textures_validate(&t, &only, 1, 0));

    ps.program.sampler_mask = 0x7f;
    d.samplers[1][6] = &samplers[6];
    count = 0;
    assert(osvgpu_draw_textures(&d, &t, refs, &count, &target, 0, &active) ==
           DXGI_ERROR_UNSUPPORTED);
    /* A table starts empty for the next draw. */
    ps.program.sampler_mask = 0x40;
    vs.program.sampler_mask = 0;
    count = 0;
    assert(osvgpu_draw_textures(&d, &t, refs, &count, &target, 0, &active) ==
           S_OK);
    assert(t.samplers[1][6].address_u == OSVGPU_ADDRESS_BORDER_CUSTOM &&
           !memcmp(t.borders[0].rgba, colours[6], 16) && !t.borders[1].srgb &&
           !t.borders[1].rgba[0]);
}

static void test_buffer_srv(void)
{
 osvgpu_umd_device d={0};d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
 D3D10DDI_HDEVICE h={&d};osvgpu_umd_shader vs={0},ps={0};d.shaders[1]=&vs;d.shaders[0]=&ps;
 D3D10DDI_MIPINFO mip={0};mip.TexelWidth=1024;mip.TexelHeight=1;mip.TexelDepth=1;
 D3D10DDIARG_CREATERESOURCE create={0};create.pMipInfoList=&mip;
 create.ResourceDimension=D3D10DDIRESOURCE_BUFFER;create.MipLevels=create.ArraySize=1;
 create.Usage=D3D10_DDI_USAGE_DEFAULT;create.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
 assert(osvgpu_calc_private_resource_size(h,&create)==sizeof(osvgpu_umd_resource));
 osvgpu_umd_resource r={0},target={0};r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
 r.device=&d;r.allocated=TRUE;r.allocation=12;r.bind_flags=D3D10_DDI_BIND_SHADER_RESOURCE;
 r.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;r.desc.width=1024;r.desc.allocation_bytes=4096;
 target.allocation=13;
 D3D10DDIARG_CREATESHADERRESOURCEVIEW a={0};a.hDrvResource.pDrvPrivate=&r;
 a.ResourceDimension=D3D10DDIRESOURCE_BUFFER;a.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
 a.Buffer.FirstElement=4;a.Buffer.NumElements=60;
 osvgpu_umd_srv v={0};D3D10DDI_HSHADERRESOURCEVIEW vh={&v};D3D10DDI_HRTSHADERRESOURCEVIEW rt={0};
 assert(osvgpu_calc_srv(h,&a)==sizeof(v));
 a.Buffer.NumElements=61;assert(osvgpu_calc_srv(h,&a)==(SIZE_T)-1);
 a.Buffer.NumElements=0;assert(osvgpu_calc_srv(h,&a)==(SIZE_T)-1);
 a.Buffer.FirstElement=UINT_MAX;a.Buffer.NumElements=UINT_MAX;assert(osvgpu_calc_srv(h,&a)==(SIZE_T)-1);
 a.Buffer.FirstElement=4;a.Buffer.NumElements=60;a.Format=DXGI_FORMAT_R32G32B32_FLOAT;
 assert(osvgpu_calc_srv(h,&a)==(SIZE_T)-1);
 /* The views Direct2D asked for in DWM and LogonUI, over the whole buffer. */
 a.Buffer.FirstElement=0;
 a.Format=DXGI_FORMAT_R32G32_FLOAT;a.Buffer.NumElements=128;assert(osvgpu_calc_srv(h,&a)==sizeof(v));
 a.Format=DXGI_FORMAT_R16G16_UINT;a.Buffer.NumElements=256;assert(osvgpu_calc_srv(h,&a)==sizeof(v));
 a.Format=DXGI_FORMAT_R16_SINT;a.Buffer.NumElements=512;assert(osvgpu_calc_srv(h,&a)==sizeof(v));
 a.Buffer.NumElements=513;assert(osvgpu_calc_srv(h,&a)==(SIZE_T)-1);
 a.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;a.Buffer.FirstElement=4;a.Buffer.NumElements=60;
 osvgpu_create_srv(h,&a,vh,rt);assert(v.resource==&r && v.first_element==4 && v.element_count==60);
 osvgpu_set_resources(h,3,1,&vh);ps.program.srv_mask[0]=ps.program.buffer_mask[0]=8;
 struct osvgpu_draw_textures t;osvgpu_umd_resource *refs[OSVGPU_DRAW_MAX_ALLOCATIONS];UINT count=0;BOOL active=FALSE;
 assert(osvgpu_draw_textures(&d,&t,refs,&count,&target,0,&active)==S_OK && active && count==1 && refs[0]==&r);
 assert(t.views[1][3].format==2 && t.views[1][3].first==4 && t.views[1][3].count==60 && !t.sampler_mask[1]);

 osvgpu_destroy_srv(h,vh);a.Format=DXGI_FORMAT_R8_UINT;
 a.Buffer.FirstElement=5;a.Buffer.NumElements=1019;
 assert(osvgpu_calc_srv(h,&a)==sizeof(v));
 a.Buffer.NumElements=1020;assert(osvgpu_calc_srv(h,&a)==(SIZE_T)-1);
 a.Buffer.NumElements=1019;osvgpu_create_srv(h,&a,vh,rt);
 osvgpu_set_resources(h,3,1,&vh);count=0;
 assert(osvgpu_draw_textures(&d,&t,refs,&count,&target,0,&active)==S_OK);
 assert(t.views[1][3].format==62 && t.views[1][3].first==5 && t.views[1][3].count==1019);
 ps.program.buffer_mask[0]=0;count=0;
 assert(osvgpu_draw_textures(&d,&t,refs,&count,&target,0,&active)==DXGI_ERROR_UNSUPPORTED);
 ps.program.buffer_mask[0]=8;r.desc.flags=0;count=0;
 assert(osvgpu_draw_textures(&d,&t,refs,&count,&target,0,&active)==DXGI_ERROR_UNSUPPORTED);
 /* An RTV at mip 1 can read mip 0 from the original allocation.
  * The backing already occupies the render target's allocation index. */
 ps.program.buffer_mask[0]=0;
 r.desc.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(3u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
 v.first_mip=0;v.mip_count=1;refs[0]=&target;count=1;
 assert(osvgpu_draw_textures(&d,&t,refs,&count,&r,1,&active)==S_OK);
 assert(count==2 && refs[1]==&r && t.allocations[1][3]==1);
 v.mip_count=2;count=1;
 assert(osvgpu_draw_textures(&d,&t,refs,&count,&r,1,&active)==DXGI_ERROR_UNSUPPORTED);
 assert(count==1);
 r.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;r.allocated=FALSE;
 osvgpu_destroy_resource(h,a.hDrvResource);assert(!v.resource && !d.shader_resources[1][3]);
 osvgpu_destroy_srv(h,vh);assert(!d.srv_list);
}
static void test_index_binding(void)
{
    osvgpu_umd_device device={0},foreign={0};
    device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};
    osvgpu_umd_resource r={0};r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    r.device=&device;r.allocated=TRUE;r.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;
    r.desc.width=64;r.bind_flags=D3D10_DDI_BIND_INDEX_BUFFER;
    D3D10DDI_HRESOURCE resource={&r},none={0};
    osvgpu_index_buffer(h,resource,DXGI_FORMAT_R16_UINT,2);
    assert(device.index_buffer==&r && device.index_offset==2 && device.index_format==DXGI_FORMAT_R16_UINT);
    osvgpu_index_buffer(h,resource,DXGI_FORMAT_R32_UINT,4);
    assert(device.index_offset==4 && device.index_format==DXGI_FORMAT_R32_UINT);
    osvgpu_index_buffer(h,resource,DXGI_FORMAT_R32_UINT,3);
    assert(FAILED(device.last_error) && device.index_offset==4);
    r.device=&foreign;device.last_error=S_OK;
    osvgpu_index_buffer(h,resource,DXGI_FORMAT_R16_UINT,0);
    assert(FAILED(device.last_error) && device.index_offset==4);r.device=&device;
    osvgpu_index_buffer(h,none,DXGI_FORMAT_UNKNOWN,0);
    assert(!device.index_buffer && !device.index_offset && device.index_format==DXGI_FORMAT_UNKNOWN);
    osvgpu_index_buffer(h,resource,DXGI_FORMAT_R16_UINT,0);
    r.allocated=FALSE;osvgpu_destroy_resource(h,resource);
    assert(!device.index_buffer && !device.index_offset && device.index_format==DXGI_FORMAT_UNKNOWN);
}

#include "test_umd_copy.inc"
#include "test_umd_mip.inc"
#include "test_umd_card340.inc"
#include "test_umd_blend.inc"
#include "test_umd_dwm_resources.inc"
#include "test_umd_hazard.inc"
#include "test_umd_uav_clear.inc"
static HRESULT APIENTRY capture_window_clear(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device = handle;
    const osvgpu_wddm_command *command = device->command_buffer;
    assert(render->CommandLength == sizeof(*command) && render->NumAllocations == 1);
    assert(command->operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET);
    assert(command->format == DXGI_FORMAT_R8G8B8A8_UNORM && command->allocation_index == 0);
    assert(device->allocation_list[0].hAllocation == 401 &&
        device->allocation_list[0].WriteOperation);
    return S_OK;
}

/* Cards #195 and #260: the UMD's own admission of linear BC1_UNORM,
 * BC1_UNORM_SRGB and BC3_UNORM views, at slots and with samplers the narrow
 * profiles refused. What it admits goes
 * through the shared validator too, as the miniport runs it. */
static void test_bc_unorm_admission(void)
{
    osvgpu_umd_adapter adapter = {0};
    adapter.adapter_info.features = OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE |
        OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE | OSVGPU_UMD_FEATURE_BC3_SAMPLE;
    osvgpu_umd_device d = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .adapter = &adapter};
    D3D10DDI_HDEVICE h = {&d};
    osvgpu_umd_shader vs = {0}, ps = {0};
    d.shaders[1] = &vs;
    d.shaders[0] = &ps;
    osvgpu_umd_resource target = {.allocation = 13};

    static const DXGI_FORMAT formats[] = {DXGI_FORMAT_BC1_UNORM, DXGI_FORMAT_BC3_UNORM,
        DXGI_FORMAT_BC1_UNORM_SRGB};
    for (UINT f = 0; f < ARRAYSIZE(formats); ++f) {
        const DXGI_FORMAT format = formats[f];
        UINT support = UINT_MAX;
        osvgpu_check_format_support(h, format, &support);
        assert(support == D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE);

        const UINT storage = format == DXGI_FORMAT_BC3_UNORM ?
            OSVGPU_UMD_RESOURCE_LINEAR_BC3 : OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB;
        struct osvgpu_mip_layout layout;
        assert(!osvgpu_bc_layout_make_storage(format, 4, 4, 1, storage, &layout));
        osvgpu_umd_resource r = {
            .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &d, .allocated = TRUE,
            .allocation = 12, .bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE,
            .format = format,
            .desc = {.version = OSVGPU_UMD_RESOURCE_VERSION, .format = format,
                .flags = storage | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
                .width = 4, .height = 4, .pitch = layout.levels[0].row_bytes,
                .allocation_bytes = osvgpu_bc3_allocation_bytes(&layout)},
        };
        osvgpu_umd_srv v = {.resource = &r, .device = &d, .format = format,
            .mip_count = 1, .layer_count = 1};
        const struct osvgpu_draw_allocation allocations[] = {
            {0x200000, r.desc.allocation_bytes, r.desc.flags, 4, 4, r.desc.pitch, format},
            {0x300000, 8192, 0, 32, 16, 128, DXGI_FORMAT_R8G8B8A8_UNORM},
        };
        static struct osvgpu_draw_textures t;
        osvgpu_umd_resource *refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
        static const struct { UINT slot, samplers; } cases[] = {
            {0, 1}, {0, 0}, {1, 0}, {7, 0}, {7, 1}, {127, 0},
        };
        for (UINT c = 0; c < ARRAYSIZE(cases); ++c) {
            const UINT slot = cases[c].slot;
            memset(&ps.program, 0, sizeof(ps.program));
            memset(d.shader_resources, 0, sizeof(d.shader_resources));
            ps.program.srv_mask[slot / 32] = 1u << (slot % 32);
            ps.program.sampler_mask = cases[c].samplers;
            d.shader_resources[1][slot] = &v;
            UINT count = 0;
            BOOL active = FALSE;
            assert(osvgpu_draw_textures(&d, &t, refs, &count, &target, 0, &active) == S_OK);
            assert(active && count == 1 && refs[0] == &r && t.allocations[1][slot] == 0 &&
                t.views[1][slot].format == (UINT)format && t.views[1][slot].count == 1);
            assert(!osvgpu_textures_validate(&t, allocations, 2, 1));
        }
        /* A vertex shader reads it at the same slots (card #294), alone and
         * beside a pixel shader that reads it too. */
        for (UINT both = 0; both < 2; ++both)
            for (UINT c = 0; c < ARRAYSIZE(cases); ++c) {
                const UINT slot = cases[c].slot;
                memset(&ps.program, 0, sizeof(ps.program));
                memset(&vs.program, 0, sizeof(vs.program));
                memset(d.shader_resources, 0, sizeof(d.shader_resources));
                vs.program.srv_mask[slot / 32] = 1u << (slot % 32);
                vs.program.sampler_mask = cases[c].samplers;
                d.shader_resources[0][slot] = &v;
                if (both) {
                    ps.program.srv_mask[0] = 1u << 3;
                    d.shader_resources[1][3] = &v;
                }
                UINT count = 0;
                BOOL active = FALSE;
                assert(osvgpu_draw_textures(&d, &t, refs, &count, &target, 0, &active) == S_OK);
                assert(active && count == 1 && refs[0] == &r && t.allocations[0][slot] == 0 &&
                    t.views[0][slot].format == (UINT)format && t.views[0][slot].count == 1);
                assert(!both || (t.allocations[1][3] == 0 && t.views[1][3].format == (UINT)format));
                assert(!osvgpu_textures_validate(&t, allocations, 2, 1));
            }
        memset(&vs.program, 0, sizeof(vs.program));
    }
#if !OSVGPU_BC1_MIP_SAMPLE_BUILD && !OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV
    /* Card #309: of the three-level linear BC1 sRGB texture that creation
     * admits (test_bc_mip_creation_defaults), no shader view is made, of all
     * its levels or of level 0; and a draw handed such a view all the same is
     * refused, even at pixel t0 with s0. */
    {
        struct osvgpu_mip_layout layout;
        assert(!osvgpu_bc_layout_make_storage(DXGI_FORMAT_BC1_UNORM_SRGB, 16, 8, 1,
            OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB, &layout));
        osvgpu_umd_resource r = {.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &d,
            .allocation = 7, .allocated = TRUE, .bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE,
            .desc = {.version = OSVGPU_UMD_RESOURCE_VERSION, .format = DXGI_FORMAT_BC1_UNORM_SRGB,
                .flags = OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
                .width = 16, .height = 8, .pitch = layout.levels[0].row_bytes,
                .allocation_bytes = osvgpu_bc3_allocation_bytes(&layout)},
        };
        const D3D10DDIARG_CREATESHADERRESOURCEVIEW one_level = {
            .hDrvResource = {&r}, .Format = DXGI_FORMAT_BC1_UNORM_SRGB,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
            .Tex2D = {.MipLevels = 1, .ArraySize = 1},
        };
        /* The control: of the same texture with one level, a view is made. */
        assert(osvgpu_calc_srv(h, &one_level) == sizeof(osvgpu_umd_srv));
        assert(!osvgpu_bc_layout_make_storage(DXGI_FORMAT_BC1_UNORM_SRGB, 16, 8, 3,
            OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB, &layout));
        r.desc.flags = OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB | (3u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
        r.desc.pitch = layout.levels[0].row_bytes;
        r.desc.allocation_bytes = osvgpu_bc3_allocation_bytes(&layout);
        for (UINT levels = 1; levels <= 3; levels += 2) {
            osvgpu_umd_srv v = {.resource = &r, .device = &d,
                .format = DXGI_FORMAT_BC1_UNORM_SRGB, .mip_count = levels, .layer_count = 1};
            static struct osvgpu_draw_textures t;
            osvgpu_umd_resource *refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
            D3D10DDI_HRESOURCE resource = {&r};
            const D3D10DDIARG_CREATESHADERRESOURCEVIEW view = {
                .hDrvResource = resource, .Format = DXGI_FORMAT_BC1_UNORM_SRGB,
                .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
                .Tex2D = {.MipLevels = levels, .ArraySize = 1},
            };
            assert(osvgpu_calc_srv(h, &view) == OSVGPU_REFUSED_SIZE);
            memset(&ps.program, 0, sizeof(ps.program));
            memset(d.shader_resources, 0, sizeof(d.shader_resources));
            ps.program.srv_mask[0] = 1;
            ps.program.sampler_mask = 1;
            d.shader_resources[1][0] = &v;
            UINT count = 0;
            BOOL active = FALSE;
            assert(osvgpu_draw_textures(&d, &t, refs, &count, &target, 0, &active) ==
                DXGI_ERROR_UNSUPPORTED);
        }
        puts("BC1 sRGB mip chain with the mip switches off: no shader view, and draws from it are refused");
    }
#endif
    puts("BC1 UNORM and sRGB, BC3 UNORM UMD admission: vertex and pixel slots 0, 1, 7 and 127, with and "
        "without a sampler, admitted and accepted by the shared validator");
}

static void test_srgb_window_views(void)
{
    osvgpu_wddm_command command = {0};
    D3DDDI_ALLOCATIONLIST allocation = {0};
    const D3DDDI_DEVICECALLBACKS callbacks = {.pfnRenderCb = capture_window_clear};
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .callbacks = &callbacks, .context_created = TRUE, .context = (HANDLE)1,
        .command_buffer = &command, .command_buffer_size = sizeof(command),
        .allocation_list = &allocation, .allocation_list_size = 1,
    };
    device.runtime_device.handle = &device;
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource resource = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device,
        .allocated = TRUE, .resident = TRUE, .allocation = 401,
        .format = DXGI_FORMAT_R8G8B8A8_UNORM, .usage = D3D10_DDI_USAGE_DEFAULT,
        .bind_flags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT,
        .desc = {.width = 32, .height = 32, .pitch = 128, .format = DXGI_FORMAT_R8G8B8A8_UNORM},
    };
    D3D10DDIARG_CREATERENDERTARGETVIEW args = {
        .hDrvResource = {&resource}, .Format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = {.ArraySize = 1},
    };
    assert(osvgpu_calc_private_rtv_size(handle, &args) == (SIZE_T)-1);
    resource.presentable = TRUE;
    assert(osvgpu_calc_private_rtv_size(handle, &args) == sizeof(osvgpu_umd_rtv));
    UINT support = 0;
    osvgpu_check_format_support(handle, args.Format, &support);
    assert(support & D3D10_DDI_FORMAT_SUPPORT_BLENDABLE);
    osvgpu_umd_rtv linear = {0}, encoded = {0};
    D3D10DDI_HRENDERTARGETVIEW views[] = {{&linear}, {&encoded}};
    osvgpu_create_rtv(handle, &args, views[1], (D3D10DDI_HRTRENDERTARGETVIEW){0});
    args.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    osvgpu_create_rtv(handle, &args, views[0], (D3D10DDI_HRTRENDERTARGETVIEW){0});

    FLOAT color[] = {0.25f, 0.5f, 0.75f, 0.375f};
    const int expected[][4] = {{64, 128, 191, 96}, {137, 188, 225, 96}};
    for (UINT mode = 0; mode < 3; ++mode) {
        const UINT srgb = mode == 1;
        const osvgpu_umd_rtv *view = views[srgb].pDrvPrivate;
        assert(view->resource == &resource);
        memset(&command, 0, sizeof(command));
        osvgpu_clear_rtv(handle, views[srgb], color);
        assert(device.last_error == S_OK && !device.render_pending);
        assert(command.operation == OSVGPU_WDDM_COMMAND_CLEAR_TARGET);
        FLOAT submitted_color[4];
        memcpy(submitted_color, command.rgba, sizeof(submitted_color));
        for (UINT channel = 0; channel < 4; ++channel)
            assert((int)roundf(submitted_color[channel] * 255.0f) == expected[srgb][channel]);
        assert(submitted_color[3] == color[3]);
    }
    for (UINT i = 0; i < 2; ++i)
        osvgpu_destroy_rtv(handle, views[i]);
    assert(!device.rtv_list);
    puts("presentable UNORM/sRGB RTV aliases and clear packets passed");
}

static HRESULT APIENTRY capture_depth_clear(HANDLE handle, D3DDDICB_RENDER *render)
{
    osvgpu_umd_device *device=handle;
    const osvgpu_wddm_command *command=device->command_buffer;
    assert(render->CommandLength==sizeof(*command) && render->NumAllocations==1);
    assert(command->operation==OSVGPU_WDDM_COMMAND_CLEAR_DEPTH);
    assert(command->width==17 && command->height==9 && command->pitch==128);
    assert(command->allocation_index==0 && !command->rgba[3]);
    assert(device->allocation_list[0].hAllocation==401 && device->allocation_list[0].WriteOperation);
    return S_OK;
}

static HRESULT APIENTRY capture_stencil_draw(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device=handle;
    const struct osvgpu_wddm_draw *draw=device->command_buffer;
    assert(render->CommandLength==sizeof(*draw) && draw->operation==OSVGPU_WDDM_COMMAND_DRAW);
    assert((draw->depth_control & ~OSVGPU_DRAW_DEPTH_INDEX_MASK)==OSVGPU_DRAW_STENCIL_ENABLE);
    UINT index=(draw->depth_control & OSVGPU_DRAW_DEPTH_INDEX_MASK);
    assert(index && index<=render->NumAllocations);
    assert(device->allocation_list[index-1].hAllocation==402);
    assert(device->allocation_list[index-1].WriteOperation);
    assert(draw->stencil.reference==0x87 && draw->stencil.read_mask==0xb4);
    assert(draw->stencil.write_mask==0x52 && draw->stencil.front.pass==3);
    assert(draw->stencil.back.depth_fail==5 && draw->stencil.back.compare==8);
    return S_OK;
}

static HRESULT APIENTRY capture_batched_backing(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device=handle;
    const struct osvgpu_wddm_draw *draw=device->command_buffer;
    const D3DDDI_ALLOCATIONLIST *refs=device->allocation_list;
    assert(render->CommandLength==sizeof(*draw) && render->NumAllocations>=2);
    assert(draw->flags & OSVGPU_DRAW_BATCHED_BACKING);
    assert(draw->target < render->NumAllocations-1);
    assert(refs[draw->target].hAllocation==403 && refs[draw->target].WriteOperation);
    assert(refs[render->NumAllocations-1].hAllocation==100 &&
        refs[render->NumAllocations-1].WriteOperation);
    return S_OK;
}

static void test_rgba8_sample_contract(void)
{
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    const D3D10DDI_HDEVICE handle = {&device};
    const DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    UINT support = UINT_MAX;
    osvgpu_check_format_support(handle, format, &support);
    assert(support == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
        D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));

    D3D10DDI_MIPINFO mip = {.TexelWidth = 16, .TexelHeight = 16, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT,
        .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = format,
        .MipLevels = 1,
        .ArraySize = 1,
    };
    for (UINT count = 0; count <= 32; ++count) {
        UINT levels = UINT_MAX;
        osvgpu_check_multisample(handle, format, count, &levels);
        assert(levels == (count == 1 ? 1u : 0u));
        args.SampleDesc.Count = count;
        assert(osvgpu_calc_private_resource_size(handle, &args) ==
            (count == 1 ? sizeof(osvgpu_umd_resource) : (SIZE_T)-1));
    }
    args.SampleDesc = (DXGI_SAMPLE_DESC){1, 1};
    assert(osvgpu_calc_private_resource_size(handle, &args) == (SIZE_T)-1);
}

#include "test_umd_msaa.inc"

static void test_depth_resource_admission(void)
{
    osvgpu_umd_device device={0};
    device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE handle={&device};
    D3D10DDI_MIPINFO mip={0};
    mip.TexelWidth=17;mip.TexelHeight=9;mip.TexelDepth=1;
    D3D10DDIARG_CREATERESOURCE args={0};
    args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    args.Usage=D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags=D3D10_DDI_BIND_DEPTH_STENCIL;
    args.Format=DXGI_FORMAT_D32_FLOAT;
    args.MipLevels=args.ArraySize=args.SampleDesc.Count=1;
    args.pMipInfoList=&mip;
    assert(osvgpu_calc_private_resource_size(handle,&args)==sizeof(osvgpu_umd_resource));
    args.Format=DXGI_FORMAT_D16_UNORM;
    assert(osvgpu_calc_private_resource_size(handle,&args)==sizeof(osvgpu_umd_resource));
    assert(osvgpu_depth_layout_matches(OSVGPU_DXGI_FORMAT_D16_UNORM,17,9,64,1024));
    assert(!osvgpu_depth_layout_matches(OSVGPU_DXGI_FORMAT_D16_UNORM,17,9,128,2048));
    args.Format=DXGI_FORMAT_D32_FLOAT;
    assert(osvgpu_depth_layout_matches(OSVGPU_DXGI_FORMAT_D32_FLOAT,17,9,128,2048));
    assert(!osvgpu_depth_layout_matches(OSVGPU_DXGI_FORMAT_D32_FLOAT,17,9,128,2047));
    assert(!osvgpu_depth_layout_matches(OSVGPU_DXGI_FORMAT_D32_FLOAT,17,9,68,4096));
    args.SampleDesc.Count=2;
    assert(osvgpu_calc_private_resource_size(handle,&args)==(SIZE_T)-1);
    args.SampleDesc.Count=1;
    args.BindFlags|=D3D10_DDI_BIND_SHADER_RESOURCE;
    assert(osvgpu_calc_private_resource_size(handle,&args)==(SIZE_T)-1);

    osvgpu_umd_resource resource={0};
    resource.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    resource.device=&device;
    resource.allocated=TRUE;
    resource.desc.flags=OSVGPU_UMD_RESOURCE_DEPTH;
    resource.desc.format=DXGI_FORMAT_D32_FLOAT;
    D3D10DDIARG_CREATEDEPTHSTENCILVIEW view_args={0};
    view_args.hDrvResource.pDrvPrivate=&resource;
    view_args.Format=DXGI_FORMAT_D32_FLOAT;
    view_args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    view_args.Tex2D.ArraySize=1;
    assert(osvgpu_calc_dsv(handle,&view_args)==sizeof(osvgpu_umd_dsv));
    view_args.Format=DXGI_FORMAT_D16_UNORM;
    assert(osvgpu_calc_dsv(handle,&view_args)==(SIZE_T)-1);
    resource.desc.format=DXGI_FORMAT_D16_UNORM;
    assert(osvgpu_calc_dsv(handle,&view_args)==sizeof(osvgpu_umd_dsv));
    view_args.Format=resource.desc.format=DXGI_FORMAT_D32_FLOAT;
    view_args.Tex2D.MipSlice=1;
    assert(osvgpu_calc_dsv(handle,&view_args)==(SIZE_T)-1);
    view_args.Tex2D.MipSlice=0;
    osvgpu_umd_dsv view={0}, foreign={0};
    D3D10DDI_HDEPTHSTENCILVIEW dsv={&view}, invalid={&foreign};
    D3D10DDI_HRTDEPTHSTENCILVIEW runtime={0};
    osvgpu_create_dsv(handle,&view_args,dsv,runtime);
    osvgpu_set_render_targets(handle,NULL,0,0,dsv);
    assert(device.depth_view==&view && view.resource==&resource);
    osvgpu_set_render_targets(handle,NULL,0,0,invalid);
    assert(device.last_error==D3DDDIERR_DEVICEREMOVED && device.depth_view==&view);
    osvgpu_wddm_command command={0};
    D3DDDI_ALLOCATIONLIST allocation={0};
    D3DDDI_DEVICECALLBACKS callbacks={0};callbacks.pfnRenderCb=capture_depth_clear;
    device.callbacks=&callbacks;device.context_created=TRUE;device.context=(HANDLE)1;
    device.runtime_device.handle=&device;
    device.command_buffer=&command;device.command_buffer_size=sizeof(command);
    device.allocation_list=&allocation;device.allocation_list_size=1;
    resource.resident=TRUE;resource.allocation=401;
    resource.desc.width=17;resource.desc.height=9;resource.desc.pitch=128;
    device.last_error=S_OK;
    resource.gpu_referenced=FALSE;
    osvgpu_clear_dsv(handle,dsv,D3D10_DDI_CLEAR_DEPTH,0.5f,0);
    assert(command.operation==OSVGPU_WDDM_COMMAND_CLEAR_DEPTH && !device.render_pending);
    /* A clear gives the GPU an already resident buffer again (card #317). */
    assert(resource.resident && resource.gpu_referenced);
    assert(command.format==OSVGPU_DXGI_FORMAT_D32_FLOAT);
    assert(command.rgba[0]==0x3f000000 && !command.rgba[1] && !command.rgba[2]);
    assert(device.last_error==S_OK);
    command.operation=0;
    osvgpu_clear_dsv(handle,dsv,D3D10_DDI_CLEAR_STENCIL,0.5f,0);
    assert(!command.operation && device.last_error==D3DDDIERR_DEVICEREMOVED);
    resource.desc.format=DXGI_FORMAT_D24_UNORM_S8_UINT;
    device.last_error=S_OK;
    osvgpu_clear_dsv(handle,dsv,D3D10_DDI_CLEAR_STENCIL,2.0f,0x87);
    assert(device.last_error==S_OK && command.format==OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT);
    assert(!command.rgba[0] && command.rgba[1]==0x87 &&
        command.rgba[2]==OSVGPU_CLEAR_STENCIL_ASPECT);
    osvgpu_clear_dsv(handle,dsv,D3D10_DDI_CLEAR_DEPTH|D3D10_DDI_CLEAR_STENCIL,0.5f,0xff);
    assert(device.last_error==S_OK && command.rgba[0]==0x3f000000 &&
        command.rgba[1]==0xff && command.rgba[2]==
        (OSVGPU_CLEAR_DEPTH_ASPECT|OSVGPU_CLEAR_STENCIL_ASPECT));
    resource.resident=FALSE;
    resource.allocated=FALSE;
    osvgpu_destroy_resource(handle,view_args.hDrvResource);
    assert(!device.depth_view && !view.resource);
    osvgpu_destroy_dsv(handle,dsv);
    assert(!device.depth_views);
}

#if OSVGPU_EXPERIMENTAL_D3D10_1
static void test_10_1_table(void)
{
    D3D10DDI_DEVICEFUNCS common = {
        .pfnDraw = osvgpu_draw,
        .pfnResourceResolveSubresource = osvgpu_resolve_subresource,
    };
    D3D10_1DDI_DEVICEFUNCS table;
    osvgpu_init_10_1_table(&table,&common);
    assert(table.pfnDraw == osvgpu_draw && table.pfnResourceConvert == osvgpu_copy_resource);
    assert(table.pfnResourceConvertRegion == osvgpu_copy_region);
    assert(table.pfnResourceResolveSubresource == osvgpu_resolve_subresource);
    osvgpu_umd_device device = {.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    const D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_blend blend = {0};
    D3D10_1_DDI_BLEND_DESC desc = {.RenderTarget[0] = {
        .BlendEnable=TRUE,.SrcBlend=D3D10_DDI_BLEND_SRC_ALPHA,
        .RenderTargetWriteMask=7,
    }};
    assert(table.pfnCalcPrivateBlendStateSize(handle,&desc) == sizeof(blend));
    table.pfnCreateBlendState(handle,&desc,(D3D10DDI_HBLENDSTATE){&blend},
        (D3D10DDI_HRTBLENDSTATE){0});
    assert(blend.desc.RenderTarget[0].BlendEnable && blend.desc.RenderTarget[0].SrcBlend==D3D10_DDI_BLEND_SRC_ALPHA);
    assert(blend.desc.RenderTarget[0].RenderTargetWriteMask==7);
    desc.RenderTarget[3].RenderTargetWriteMask=3;
    desc.RenderTarget[0].BlendEnable=FALSE;
    device.blend_state=&blend;
    struct osvgpu_draw_blend packet;
    table.pfnCreateBlendState(handle,&desc,(D3D10DDI_HBLENDSTATE){&blend},
        (D3D10DDI_HRTBLENDSTATE){0});
    assert(osvgpu_blend_packet(&device,3,&packet) && packet.write_mask==7);
    desc.IndependentBlendEnable=TRUE;
    table.pfnCreateBlendState(handle,&desc,(D3D10DDI_HBLENDSTATE){&blend},
        (D3D10DDI_HRTBLENDSTATE){0});
    assert(osvgpu_blend_packet(&device,3,&packet) && packet.write_mask==3);
    assert(osvgpu_blend_packet(&device,0,&packet) && packet.write_mask==7);
    D3D10_1DDIARG_CREATESHADERRESOURCEVIEW view = {.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE};
    assert(table.pfnCalcPrivateShaderResourceViewSize(handle,&view) == (SIZE_T)-1);
    UINT32 count = 4;
    UINT64 versions[4];
    assert(osvgpu_get_supported_versions((D3D10DDI_HADAPTER){0},&count,versions)==S_OK);
    assert(count==4 && versions[0]==D3D10_1_7_DDI_SUPPORTED && versions[2]==D3D10_0_7_DDI_SUPPORTED);
}
#endif

static HRESULT APIENTRY capture_mrt_draw(HANDLE handle,D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device=handle;
    const struct osvgpu_wddm_mrt_draw *packet=device->command_buffer;
    const BOOL indexed=packet->draw.operation==OSVGPU_WDDM_COMMAND_INDEXED_MRT_DRAW;
    assert(packet->target_count==2);
    if(packet->draw.operation==OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW){
        const struct osvgpu_wddm_textured_mrt_draw *textured=device->command_buffer;
        const struct osvgpu_draw_index *index=&textured->draw.index;
        assert(render->CommandLength==sizeof(*textured) && packet->draw.size==sizeof(*textured));
        assert(textured->textures.srv_mask[1][0]==8 && textured->textures.sampler_mask[1]==32);
        assert(textured->textures.allocations[1][3]==4 && packet->additional_targets[0]==(5u | OSVGPU_DRAW_TARGET_SRGB));
        assert(device->allocation_list[4].hAllocation==110 && !device->allocation_list[4].WriteOperation);
        assert(device->allocation_list[0].WriteOperation && device->allocation_list[5].WriteOperation);
        if(index->format){
            assert(render->NumAllocations==7 && index->format==DXGI_FORMAT_R16_UINT);
            assert(index->allocation==6 && index->offset==4 && index->base_vertex==-3);
            assert(device->allocation_list[6].hAllocation==111 && !device->allocation_list[6].WriteOperation);
        }else{
            assert(render->NumAllocations==6 && !index->allocation && !index->offset && !index->base_vertex);
        }
        submitted++;
        return S_OK;
    }
    if(indexed){
        const struct osvgpu_wddm_indexed_mrt_draw *indexed_packet=device->command_buffer;
        assert(render->CommandLength==sizeof(*indexed_packet) && render->NumAllocations==6);
        assert(packet->draw.size==sizeof(*indexed_packet) && packet->draw.first==2 && packet->draw.count==3);
        assert(indexed_packet->index.allocation==5 && indexed_packet->index.offset==4 &&
            indexed_packet->index.format==DXGI_FORMAT_R16_UINT && indexed_packet->index.base_vertex==-3);
        assert(device->allocation_list[5].hAllocation==111 && !device->allocation_list[5].WriteOperation);
    }else{
        assert(render->CommandLength==sizeof(*packet) && render->NumAllocations==5);
        assert(packet->draw.operation==OSVGPU_WDDM_COMMAND_MRT_DRAW);
    }
    assert(packet->additional_targets[0]==(4u | (indexed ? OSVGPU_DRAW_TARGET_SRGB : 0u)) &&
        packet->additional_blend[0].write_mask==15);
    assert(device->allocation_list[0].WriteOperation && device->allocation_list[4].WriteOperation);
    for(UINT i=1;i<4;i++)assert(!device->allocation_list[i].WriteOperation);
    submitted++;
    return S_OK;
}

static unsigned budget_draws;

static HRESULT APIENTRY capture_budget_mrt(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device = handle;
    const struct osvgpu_wddm_mrt_draw *packet = device->command_buffer;
    const struct osvgpu_wddm_draw *draw = &packet->draw;
    struct osvgpu_draw_allocation views[OSVGPU_DRAW_MAX_ALLOCATIONS] = {0};
    for (UINT i = 0; i < render->NumAllocations; ++i) {
        const D3DKMT_HANDLE allocation = device->allocation_list[i].hAllocation;
        const uint64_t va = 0x100000 + i * 0x10000;
        if (allocation == 402)
            views[i] = (struct osvgpu_draw_allocation){va, 8192,
                OSVGPU_UMD_RESOURCE_DEPTH, 64, 32, 256, OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT};
        else if (allocation >= 101 && allocation <= 103)
            views[i] = (struct osvgpu_draw_allocation){va, 4096,
                OSVGPU_UMD_RESOURCE_BUFFER, 384, 1, 384, 0};
        else
            views[i] = (struct osvgpu_draw_allocation){va, 8192,
                OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
                64, 32, 256, DXGI_FORMAT_R8G8B8A8_UNORM};
    }
    assert(draw->operation == OSVGPU_WDDM_COMMAND_MRT_DRAW);
    assert(!draw->cb_mask[0] && !draw->cb_mask[1]);
    uint32_t push[1024];
    size_t words;
    assert(!osvgpu_encode_c997_mrt_draw(packet, render->CommandLength, views,
        render->NumAllocations, push, ARRAYSIZE(push), &words));
    printf("1x MRT RenderCb: %u targets, %zu words (limit %u)\n",
        packet->target_count, words, OSVGPU_C997_DRAW_MAX_DWORDS);
    ++budget_draws;
    const int status = osvgpu_encode_c997_mrt_draw(packet, render->CommandLength,
        views, render->NumAllocations, push, OSVGPU_C997_DRAW_MAX_DWORDS, &words);
    return status ? E_INVALIDARG : S_OK;
}

static void test_open_color_resource(void)
{
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource opened = {0};
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC,
        .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc),
        .width = 32, .height = 16, .pitch = 128,
        .format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .allocation_bytes = 4096,
        .user_address = 0x10000,
        .gpu_virtual_address = 0x20000,
    };
    D3DDDI_OPENALLOCATIONINFO allocation = {
        .hAllocation = 41,
        .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc),
    };
    const D3D10DDIARG_OPENRESOURCE args = {
        .NumAllocations = 1,
        .pOpenAllocationInfo = &allocation,
        .hKMResource = {42},
    };
    osvgpu_open_resource(handle, &args, (D3D10DDI_HRESOURCE){&opened},
        (D3D10DDI_HRTRESOURCE){(HANDLE)43});
    assert(opened.allocated && opened.device == &device);
    assert(opened.allocation == 41 && opened.kernel_resource == 42);
    assert(opened.desc.width == 32 && opened.desc.height == 16 && opened.desc.pitch == 128);
    assert(opened.format == DXGI_FORMAT_B8G8R8A8_UNORM);
    assert(opened.desc.gpu_virtual_address == desc.gpu_virtual_address);
    assert(!opened.desc.user_address && !opened.pixels);
    assert(device.last_error == S_OK);
}

#if OSVGPU_INTERNAL_D3D9_HAL
/* DWM's view of a D3D9 flip chain's X8R8G8B8 back buffer (card #269): a
 * B8G8R8X8 shader resource view of another UMD's linear BGRA8 surface, which
 * reads alpha as one. Nothing else may be viewed that way. */
static void open_flip_buffer(osvgpu_umd_device *device, osvgpu_umd_resource *resource,
    UINT format, BOOL standard)
{
    osvgpu_umd_resource_desc desc = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(desc), .width = 32, .height = 16, .pitch = 128, .format = format,
        .allocation_bytes = 4096, .gpu_virtual_address = 0x20000};
    osvgpu_umd_standard_desc kernel = {
        .magic = OSVGPU_WDDM_STANDARD_MAGIC, .version = OSVGPU_WDDM_PRIMARY_VERSION,
        .size = sizeof(kernel), .width = 32, .height = 16, .pitch = 128, .format = format,
        .allocation_bytes = 4096, .gpu_virtual_address = 0x20000};
    D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = 61,
        .pPrivateDriverData = standard ? (void *)&kernel : (void *)&desc,
        .PrivateDriverDataSize = standard ? sizeof(kernel) : sizeof(desc)};
    const D3D10DDIARG_OPENRESOURCE args = {.NumAllocations = 1, .pOpenAllocationInfo = &info,
        .hKMResource = {62}};
    osvgpu_open_resource((D3D10DDI_HDEVICE){device}, &args, (D3D10DDI_HRESOURCE){resource},
        (D3D10DDI_HRTRESOURCE){(HANDLE)63});
    assert(device->last_error == S_OK && resource->allocated);
}

static void test_d3d9_shared_view(void)
{
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    const D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource buffer = {0};
    open_flip_buffer(&device, &buffer, DXGI_FORMAT_B8G8R8A8_UNORM, FALSE);
    D3D10DDIARG_CREATESHADERRESOURCEVIEW args = {
        .hDrvResource = {&buffer}, .Format = DXGI_FORMAT_B8G8R8X8_UNORM,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipLevels = 1, .ArraySize = 1}};
    assert(osvgpu_calc_srv(handle, &args) == sizeof(osvgpu_umd_srv));
    osvgpu_umd_srv srv = {0};
    osvgpu_create_srv(handle, &args, (D3D10DDI_HSHADERRESOURCEVIEW){&srv},
        (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    assert(srv.resource == &buffer && srv.format == DXGI_FORMAT_B8G8R8X8_UNORM);

    /* The draw carries the view's format, and its texture header is the one of a
     * BGRX8 surface: the BGRA8 one with alpha read as one. */
    osvgpu_umd_shader shader = {0};
    shader.program.srv_mask[0] = 1;
    device.shaders[0] = &shader;
    device.shader_resources[1][0] = &srv;
    osvgpu_umd_resource target = {.allocation = 99};
    struct osvgpu_draw_textures textures;
    osvgpu_umd_resource *references[OSVGPU_DRAW_MAX_ALLOCATIONS];
    UINT count = 0;
    BOOL active = FALSE;
    assert(osvgpu_draw_textures(&device, &textures, references, &count, &target, 0,
        &active) == S_OK);
    assert(active && count == 1 && references[0] == &buffer &&
        textures.views[1][0].format == DXGI_FORMAT_B8G8R8X8_UNORM);
    const struct osvgpu_draw_allocation backing = {
        .gpu_va = 0x20000, .bytes = 4096, .width = 32, .height = 16, .pitch = 128,
        .format = DXGI_FORMAT_B8G8R8A8_UNORM};
    struct osvgpu_draw_allocation opaque = backing;
    opaque.format = DXGI_FORMAT_B8G8R8X8_UNORM;
    uint32_t viewed[8], wanted[8], plain[8];
    assert(!osvgpu_resource_view_header(&backing, &textures.views[1][0], viewed));
    assert(!osvgpu_texture_header(&opaque, wanted) && !osvgpu_texture_header(&backing, plain));
    assert(!memcmp(viewed, wanted, sizeof(viewed)));
    assert((viewed[0] ^ plain[0]) == (7u ^ 5u) << 28 &&
        !memcmp(viewed + 1, plain + 1, sizeof(viewed) - sizeof(viewed[0])));
    device.shaders[0] = NULL;
    device.shader_resources[1][0] = NULL;

    /* No render target view, no sRGB form. */
    assert(!osvgpu_color_view_compatible(&buffer, DXGI_FORMAT_B8G8R8X8_UNORM, TRUE));
    args.Format = DXGI_FORMAT_B8G8R8X8_UNORM_SRGB;
    assert(osvgpu_calc_srv(handle, &args) == (SIZE_T)-1);
    args.Format = DXGI_FORMAT_B8G8R8X8_UNORM;
    /* Not of the device's own surface, of a standard one, or of an RGBA8 one. */
    const enum osvgpu_pitch_origin origin = buffer.pitch_origin;
    buffer.pitch_origin = (enum osvgpu_pitch_origin)0;
    assert(osvgpu_calc_srv(handle, &args) == (SIZE_T)-1);
    buffer.pitch_origin = origin;
    osvgpu_umd_resource other = {0};
    args.hDrvResource.pDrvPrivate = &other;
    open_flip_buffer(&device, &other, DXGI_FORMAT_B8G8R8A8_UNORM, TRUE);
    assert(osvgpu_calc_srv(handle, &args) == (SIZE_T)-1);
    open_flip_buffer(&device, &other, DXGI_FORMAT_R8G8B8A8_UNORM, FALSE);
    assert(osvgpu_calc_srv(handle, &args) == (SIZE_T)-1);
    puts("D3D9 flip buffer: DWM's BGRX8 view of the shared BGRA8 surface reads alpha as one PASS");
}
#endif

struct shared_lifetime {
    BYTE backing[4096];
    osvgpu_umd_resource_desc exported, resource_data;
    UINT resource_size;
    unsigned live, pins, unpins;
};

struct shared_binding {
    struct shared_lifetime *shared;
    unsigned slot;
    unsigned deallocations, locks, unlocks;
    BYTE readback[4096];
};

static HRESULT APIENTRY allocate_shared_lifetime(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    struct shared_binding *binding = handle;
    struct shared_lifetime *shared = binding->shared;
    assert(binding->slot == 0 && !shared->live && args->NumAllocations == 1);
    assert(args->hResource == binding);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    /* Another process must be able to open the surface, so it names no page
     * of the creator: the miniport and VidMm supply the backing. */
    assert(!info->pSystemMem && !desc->user_address &&
           desc->allocation_bytes == sizeof(shared->backing));
    if (args->PrivateDriverDataSize) {
        assert(args->PrivateDriverDataSize == sizeof(shared->resource_data));
        assert(args->pPrivateDriverData != desc);
        assert(!memcmp(args->pPrivateDriverData, desc, sizeof(*desc)));
        shared->resource_data = *desc;
        shared->resource_size = args->PrivateDriverDataSize;
    }
    memset(shared->backing, 0xcd, sizeof(shared->backing));
    shared->live = 1;
    ++shared->pins;
    info->hAllocation = 41;
    args->hKMResource = 51;
    desc->gpu_virtual_address = 0x20000;
    shared->exported = *desc;
    return S_OK;
}

static HRESULT APIENTRY deallocate_shared_lifetime(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{
    struct shared_binding *binding = handle;
    struct shared_lifetime *shared = binding->shared;
    const unsigned bit = 1u << binding->slot;
    assert(args->hResource == binding && !args->NumAllocations);
    assert(shared->live & bit);
    ++binding->deallocations;
    shared->live &= ~bit;
    if (!shared->live) ++shared->unpins;
    return S_OK;
}

static HRESULT APIENTRY lock_shared_lifetime(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct shared_binding *binding = handle;
    assert(binding->shared->live & (1u << binding->slot));
    assert(lock->Flags.LockEntire);
    if (lock->Flags.ReadOnly || lock->hAllocation == 41 + binding->slot) {
        /* Reads of the surface, and the creator's initial-data upload. */
        assert(lock->hAllocation == 41 + binding->slot);
        lock->pData = binding->shared->backing;
    } else {
        assert(lock->Flags.WriteOnly && lock->hAllocation == 60);
        lock->pData = binding->readback;
    }
    ++binding->locks;
    return S_OK;
}

static HRESULT APIENTRY unlock_shared_lifetime(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    struct shared_binding *binding = handle;
    for (UINT i = 0; i < unlock->NumAllocations; ++i) {
        D3DKMT_HANDLE allocation = unlock->phAllocations[i];
        assert(allocation == 41 + binding->slot || allocation == 60);
        ++binding->unlocks;
    }
    return S_OK;
}

/* The shared fixture submits no GPU work. Reuse the context and paging
 * setup used by the loaded DDI tests, with per-device allocation callbacks. */
static HRESULT APIENTRY create_shared_context(HANDLE handle, D3DDDICB_CREATECONTEXT *args)
{
    assert(handle);
    return create_msaa_context((HANDLE)2, args);
}

static HRESULT APIENTRY destroy_shared_context(HANDLE handle, const D3DDDICB_DESTROYCONTEXT *args)
{
    assert(handle);
    return destroy_msaa_context((HANDLE)2, args);
}

static HRESULT APIENTRY create_shared_queue(HANDLE handle, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    assert(handle);
    return create_msaa_queue((HANDLE)2, args);
}

static HRESULT APIENTRY destroy_shared_queue(HANDLE handle, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(handle);
    return destroy_msaa_queue((HANDLE)2, args);
}

static HRESULT APIENTRY unexpected_shared_render(HANDLE handle, D3DDDICB_RENDER *args)
{
    (void)handle;
    (void)args;
    assert(!"Shared format fixture must not render");
    return E_FAIL;
}

/* A new device batches the tiled-backing copies of linear depth targets into
 * the draw. OSVGPU_GPU_COLOR_COPY still selects the other copy paths. */
static void test_color_copy_default(PFND3D10DDI_CREATEDEVICE create_device,
    D3D10DDI_HADAPTER adapter, D3D10DDIARG_CREATEDEVICE args)
{
    static const struct { const WCHAR *value; BOOL gpu, batched; } cases[] = {
        {NULL, TRUE, TRUE}, {L"0", FALSE, FALSE}, {L"1", TRUE, FALSE},
        {L"2", TRUE, TRUE},
    };
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        (void)SetEnvironmentVariableW(L"OSVGPU_GPU_COLOR_COPY", cases[i].value);
        assert(create_device(adapter, &args) == S_OK);
        const osvgpu_umd_device *device = args.hDrvDevice.pDrvPrivate;
        assert(device->gpu_color_copy == cases[i].gpu);
        assert(device->batched_color_copy == cases[i].batched);
        args.pDeviceFuncs->pfnDestroyDevice(args.hDrvDevice);
    }
    assert(SetEnvironmentVariableW(L"OSVGPU_GPU_COLOR_COPY", NULL) ||
           GetLastError() == ERROR_ENVVAR_NOT_FOUND);
    puts("UMD color copy: batched backing by default, 0/1/2 overrides pass");
}

/* DXGI's optional primaries are copy presented unless OSVGPU_FLIP_PRIMARIES is 1. */
static void test_flip_default(PFND3D10DDI_CREATEDEVICE create_device,
    D3D10DDI_HADAPTER adapter, D3D10DDIARG_CREATEDEVICE args)
{
    static const struct { const WCHAR *value; BOOL flips; } cases[] = {
        {NULL, FALSE}, {L"0", FALSE}, {L"1", TRUE}, {L"2", FALSE}, {L"10", FALSE},
    };
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        (void)SetEnvironmentVariableW(L"OSVGPU_FLIP_PRIMARIES", cases[i].value);
        assert(create_device(adapter, &args) == S_OK);
        const osvgpu_umd_device *device = args.hDrvDevice.pDrvPrivate;
        assert(device->flip_primaries == cases[i].flips);
        args.pDeviceFuncs->pfnDestroyDevice(args.hDrvDevice);
    }
    assert(SetEnvironmentVariableW(L"OSVGPU_FLIP_PRIMARIES", NULL) ||
           GetLastError() == ERROR_ENVVAR_NOT_FOUND);
    puts("UMD desktop flip: off by default, on only with OSVGPU_FLIP_PRIMARIES=1");
}

static void test_shared_lifetime(BOOL producer_first, DXGI_FORMAT format,
    PFND3D10DDI_OPENADAPTER open_adapter, BOOL legacy)
{
    struct shared_lifetime shared = {0};
    struct shared_binding bindings[2] = {{.shared = &shared}, {.shared = &shared, .slot = 1}};
    static const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_shared_lifetime, .pfnDeallocateCb = deallocate_shared_lifetime,
        .pfnLockCb = lock_shared_lifetime, .pfnUnlockCb = unlock_shared_lifetime,
        .pfnCreateContextCb = create_shared_context, .pfnDestroyContextCb = destroy_shared_context,
        .pfnCreatePagingQueueCb = create_shared_queue, .pfnDestroyPagingQueueCb = destroy_shared_queue,
        .pfnMakeResidentCb = resident_msaa, .pfnEvictCb = evict_msaa,
        .pfnEscapeCb = unexpected_msaa_escape, .pfnRenderCb = unexpected_shared_render,
        .pfnWaitForSynchronizationObjectFromCpuCb = unexpected_msaa_wait,
    };
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = present_error_test};
    osvgpu_umd_device devices[2];
    D3D10DDI_HDEVICE handles[2] = {{&devices[0]}, {&devices[1]}};
    D3D10DDI_DEVICEFUNCS funcs[2];
    D3D10DDI_ADAPTERFUNCS adapter_funcs;
    const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_msaa};
    D3D10DDIARG_OPENADAPTER adapter = {
        .hRTAdapter = {(HANDLE)1}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_funcs,
    };
    assert(open_adapter(&adapter) == S_OK);
    assert(adapter_funcs.pfnCalcPrivateDeviceSize(adapter.hAdapter, NULL) == sizeof(devices[0]));
    for (UINT i = 0; i < 2; ++i) {
        D3D10DDIARG_CREATEDEVICE create_device = {
            .hRTDevice = {&bindings[i]}, .Interface = adapter.Interface,
            .hDrvDevice = handles[i], .pKTCallbacks = &callbacks, .pDeviceFuncs = &funcs[i],
            .pUMCallbacks = &core,
        };
        static BOOL color_copy_checked;
        if (!color_copy_checked) {
            test_color_copy_default(adapter_funcs.pfnCreateDevice, adapter.hAdapter,
                create_device);
            test_flip_default(adapter_funcs.pfnCreateDevice, adapter.hAdapter,
                create_device);
            color_copy_checked = TRUE;
        }
        assert(adapter_funcs.pfnCreateDevice(adapter.hAdapter, &create_device) == S_OK);
    }
    osvgpu_umd_resource resources[2];
    D3D10DDI_HRESOURCE objects[2] = {{&resources[0]}, {&resources[1]}};
    D3D10DDI_HRTRESOURCE runtime[2] = {{&bindings[0]}, {&bindings[1]}};
    UINT pixels[4] = {0x6089bce1, 0xad623719, 0x71ab5c3d, 0x91827364};
    const D3D10_DDIARG_SUBRESOURCE_UP initial = {.pSysMem = pixels, .SysMemPitch = 8};
    const D3D10DDI_MIPINFO mip = {.TexelWidth = 2, .PhysicalWidth = 2,
        .TexelHeight = 2, .PhysicalHeight = 2, .TexelDepth = 1, .PhysicalDepth = 1};
    const D3D10DDIARG_CREATERESOURCE create = {
        .pMipInfoList = &mip, .pInitialDataUP = &initial, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED, .Format = format,
        .SampleDesc.Count = 1, .MipLevels = 1, .ArraySize = 1,
    };
    assert(funcs[0].pfnCalcPrivateResourceSize(handles[0], &create) == sizeof(resources[0]));
    funcs[0].pfnCreateResource(handles[0], &create, objects[0], runtime[0]);
    assert(!resources[0].pixels && !resources[0].desc.user_address &&
        resources[0].allocated && shared.pins == 1);
    assert(bindings[0].locks == 1 && bindings[0].unlocks == 1);
    assert(!memcmp(shared.backing, pixels, 8) &&
        !memcmp(shared.backing + resources[0].desc.pitch, pixels + 2, 8));
    const DXGI_FORMAT storage = DXGI_FORMAT_B8G8R8A8_UNORM;
    assert(resources[0].desc.format == storage && resources[0].format == format);
    const UINT version = format != storage ?
        OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION : OSVGPU_UMD_RESOURCE_VERSION;
    assert(resources[0].desc.version == version);
    assert(resources[0].desc.shared_format == (format != storage ? format : 0));
    if (open_adapter == OpenAdapter10)
        assert(!!shared.resource_size == (OSVGPU_INTERNAL_INTEROP_BACKING && format == storage));
    assert(!memcmp(&shared.exported, &resources[0].desc, sizeof(shared.exported)));
    osvgpu_umd_resource_desc desc = shared.exported;
    D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = 42, .pPrivateDriverData = &desc,
        .PrivateDriverDataSize = sizeof(desc)};
    const D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &info,
        .hKMResource = {52}, .pPrivateDriverData = shared.resource_size ? &shared.resource_data : NULL,
        .PrivateDriverDataSize = shared.resource_size};
    assert(funcs[1].pfnCalcPrivateOpenedResourceSize(handles[1], &open) == sizeof(resources[1]));
    for (unsigned invalid = 0; invalid < 5; ++invalid) {
        desc = shared.exported;
        if (invalid == 0) desc.version = OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION + 1;
        else if (invalid == 1) desc.pitch = 1;
        else if (invalid == 2) desc.shared_format = DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        else if (invalid == 3) desc.size--;
        else desc.version = version == OSVGPU_UMD_RESOURCE_VERSION ?
            OSVGPU_UMD_RESOURCE_SHARED_FORMAT_VERSION : OSVGPU_UMD_RESOURCE_VERSION;
        memset(&resources[1], 0xa5, sizeof(resources[1]));
        shared.live |= 2; /* Runtime tentatively opens the consumer alias. */
        funcs[1].pfnOpenResource(handles[1], &open, objects[1], runtime[1]);
        assert(devices[1].last_error == D3DDDIERR_DEVICEREMOVED);
        assert(!resources[1].magic && !resources[1].allocated && !resources[1].pixels);
        funcs[1].pfnDestroyResource(handles[1], objects[1]);
        assert(shared.live == 3 && shared.pins == 1 && !shared.unpins);
        shared.live &= ~2u; /* Runtime unwinds the rejected open. */
        assert(!bindings[0].deallocations && !bindings[1].deallocations);
    }
    devices[1].last_error = S_OK;
    desc = shared.exported;
    if (legacy) {
        desc.version = OSVGPU_UMD_RESOURCE_VERSION;
        desc.shared_format = 0;
    }
    shared.live |= 2;
    funcs[1].pfnOpenResource(handles[1], &open, objects[1], runtime[1]);
    assert(resources[1].allocated && resources[1].allocation == 42);
    assert(devices[1].last_error == S_OK);
    assert(resources[1].format == (legacy ? storage : format));
    assert(resources[1].desc.version == desc.version && resources[1].desc.format == storage &&
        resources[1].desc.shared_format == desc.shared_format);
    assert(resources[1].desc.width == desc.width && resources[1].desc.height == desc.height &&
        resources[1].desc.pitch == desc.pitch && resources[1].desc.allocation_bytes == desc.allocation_bytes &&
        resources[1].desc.gpu_virtual_address == desc.gpu_virtual_address);
    assert(!resources[1].pixels && !resources[1].desc.user_address);
    UINT support = 0;
    funcs[0].pfnCheckFormatSupport(handles[0], format == DXGI_FORMAT_B8G8R8A8_TYPELESS ? storage : format, &support);
    const UINT required = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
    assert((support & required) == required);
    for (UINT i = 0; i < 2; ++i) {
        const BOOL typeless = resources[i].format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
        const DXGI_FORMAT view_formats[] = {
            typeless ? storage : resources[i].format, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB,
        };
        for (UINT view = 0; view < (typeless ? 2u : 1u); ++view) {
            const DXGI_FORMAT requested = view_formats[view];
            const D3D10DDIARG_CREATESHADERRESOURCEVIEW args = {
                .hDrvResource = objects[i], .Format = requested,
                .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
                .Tex2D = {.MipLevels = 1, .ArraySize = 1},
            };
            osvgpu_umd_srv srv = {0};
            assert(funcs[i].pfnCalcPrivateShaderResourceViewSize(handles[i], &args) == sizeof(srv));
            const D3D10DDI_HSHADERRESOURCEVIEW srv_handle = {&srv};
            funcs[i].pfnCreateShaderResourceView(handles[i], &args, srv_handle, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
            assert(srv.resource == &resources[i] && srv.format == requested);
            funcs[i].pfnPsSetShaderResources(handles[i], 0, 1, &srv_handle);

            osvgpu_umd_shader shader = {0};
            shader.program.srv_mask[0] = 1;
            devices[i].shaders[0] = &shader;
            struct osvgpu_draw_textures textures;
            osvgpu_umd_resource *references[OSVGPU_DRAW_MAX_ALLOCATIONS];
            UINT count = 0;
            BOOL active = FALSE;
            /* Inspect the CPU packet and TIC helpers using the bound UMD view. */
            assert(osvgpu_draw_textures(&devices[i], &textures, references, &count,
                &resources[1 - i], 0, &active) == S_OK);
            assert(active && count == 1 && references[0] == &resources[i]);
            const BOOL srgb = osvgpu_rgba8_is_srgb(requested);
            assert(textures.allocations[1][0] == 0 &&
                textures.views[1][0].format == (srgb ? requested : 0));
            const struct osvgpu_draw_allocation backing = {
                .gpu_va = resources[i].desc.gpu_virtual_address,
                .bytes = resources[i].desc.allocation_bytes, .flags = resources[i].desc.flags,
                .width = resources[i].desc.width, .height = resources[i].desc.height,
                .format = resources[i].desc.format, .pitch = resources[i].desc.pitch,
            };
            uint32_t tic[8];
            assert(!osvgpu_resource_view_header(&backing, &textures.views[1][0], tic));
            assert(!!(tic[4] & (1u << 22)) == srgb);
            funcs[i].pfnDestroyShaderResourceView(handles[i], srv_handle);
            devices[i].shaders[0] = NULL;
            const D3D10DDIARG_CREATERENDERTARGETVIEW target = {
                .hDrvResource = objects[i], .Format = requested,
                .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
                .Tex2D = {.ArraySize = 1},
            };
            osvgpu_umd_rtv rtv = {0};
            const D3D10DDI_HRENDERTARGETVIEW rtv_handle = {&rtv};
            assert(funcs[i].pfnCalcPrivateRenderTargetViewSize(handles[i], &target) == sizeof(rtv));
            funcs[i].pfnCreateRenderTargetView(handles[i], &target, rtv_handle, (D3D10DDI_HRTRENDERTARGETVIEW){0});
            assert(rtv.resource == &resources[i] && rtv.format == requested);
            funcs[i].pfnDestroyRenderTargetView(handles[i], rtv_handle);
            printf("Shared format=%u %s descriptor=v%u view=%u: SRV, RTV, sample packet and TIC pass\n",
                format, i ? "opener" : "creator", resources[i].desc.version, requested);
        }
    }
    osvgpu_umd_rtv views[2] = {{.resource = &resources[0]}, {.resource = &resources[1]}};
    for (unsigned i = 0; i < 2; ++i) devices[i].render_targets[0] = devices[i].rtv_list = &views[i];

    const unsigned first = producer_first ? 0 : 1, survivor = 1 - first;
    funcs[survivor].pfnDestroyResource(handles[survivor], objects[first]);
    assert(shared.live == 3 && !bindings[first].deallocations);
    funcs[first].pfnDestroyResource(handles[first], objects[first]);
    assert(!resources[first].magic && !views[first].resource && !devices[first].render_targets[0]);
    assert(views[survivor].resource == &resources[survivor] && devices[survivor].render_targets[0] == &views[survivor]);
    assert(shared.live == (1u << survivor) && shared.pins == 1 && !shared.unpins);
    osvgpu_umd_resource destination = resources[survivor];
    destination.allocation = 60;
    destination.usage = D3D10_DDI_USAGE_STAGING;
    destination.pixels = NULL;
    funcs[survivor].pfnResourceCopyRegion(handles[survivor], (D3D10DDI_HRESOURCE){&destination},
        0, 0, 0, 0, objects[survivor], 0, NULL);
    assert(devices[survivor].last_error == S_OK);
    /* The creator also locked once to upload the initial data. */
    const unsigned survivor_locks = survivor == 0 ? 3u : 2u;
    assert(bindings[survivor].locks == survivor_locks && bindings[survivor].unlocks == survivor_locks);
    assert(!memcmp(bindings[survivor].readback, pixels, 8));
    assert(!memcmp(bindings[survivor].readback + destination.desc.pitch, pixels + 2, 8));
    funcs[survivor].pfnDestroyResource(handles[survivor], objects[survivor]);
    assert(!views[survivor].resource && !devices[survivor].render_targets[0]);
    assert(!shared.live && shared.pins == 1 && shared.unpins == 1);
    assert(bindings[0].deallocations == 1 && bindings[1].deallocations == 1);
    for (UINT i = 0; i < 2; ++i) funcs[i].pfnDestroyDevice(handles[i]);
    assert(adapter_funcs.pfnCloseAdapter(adapter.hAdapter) == S_OK);
    printf("UMD shared lifetime %s first: failed imports, device cleanup and surviving pixel copy pass\n",
        producer_first ? "producer" : "consumer");
}

enum { PRESENT_WIDTH = 316, PRESENT_HEIGHT = 339, PRESENT_TIGHT = 1264,
       PRESENT_ALIGNED = 1280 };

static BYTE present_source[PRESENT_HEIGHT][PRESENT_TIGHT];
static BYTE present_destination[PRESENT_HEIGHT * PRESENT_ALIGNED];

struct present_pitch_fixture {
    unsigned locks, unlocks, presents;
    HRESULT present_result;
    void *source_backing;
    void *dxgi_context;
    BOOL null_destination;
};

static HRESULT APIENTRY lock_present_pitch(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct present_pitch_fixture *fixture = handle;
    ++fixture->locks;
    assert(lock->Flags.LockEntire);
    if (lock->hAllocation == 888) {
        assert(lock->Flags.ReadOnly);
        lock->pData = fixture->source_backing;
    } else {
        assert(lock->hAllocation == 41 && lock->Flags.WriteOnly);
        lock->pData = present_destination;
    }
    return S_OK;
}

static HRESULT APIENTRY unlock_present_pitch(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    struct present_pitch_fixture *fixture = handle;
    assert(unlock->NumAllocations == 1);
    assert(*unlock->phAllocations == (fixture->unlocks == 0 ? 888u : 41u));
    ++fixture->unlocks;
    return S_OK;
}

static HRESULT APIENTRY present_pitch_result(HANDLE handle, DXGIDDICB_PRESENT *present)
{
    struct present_pitch_fixture *fixture = handle;
    assert(present->hSrcAllocation == 888 &&
        present->hDstAllocation == (fixture->null_destination ? 0u : 41u));
    assert(present->hContext == (HANDLE)1);
    assert(present->pDXGIContext == fixture->dxgi_context);
    assert(!present->BroadcastContextCount && !present->BroadcastSrcAllocation &&
           !present->BroadcastDstAllocation);
    assert(!present->PrivateDriverDataSize && !present->pPrivateDriverData);
    assert(!present->bOptimizeForComposition && !present->SyncIntervalOverrideValid);
    ++fixture->presents;
    return fixture->present_result;
}

static void test_present_pitch(void)
{
    struct present_pitch_fixture fixture = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnAllocateCb = allocate_present_test,
        .pfnLockCb = lock_present_pitch, .pfnUnlockCb = unlock_present_pitch};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .callbacks = &callbacks, .runtime_device.handle = &fixture,
        .context_created = TRUE, .context = (HANDLE)1, .present_callback = present_pitch_result};
    D3D10DDI_HDEVICE handle = {&device};
    D3D10DDI_MIPINFO mip = {.TexelWidth = PRESENT_WIDTH, .PhysicalWidth = PRESENT_WIDTH,
        .TexelHeight = PRESENT_HEIGHT, .PhysicalHeight = PRESENT_HEIGHT,
        .TexelDepth = 1, .PhysicalDepth = 1};
    const D3D10_DDIARG_SUBRESOURCE_UP initial = {
        .pSysMem = present_source, .SysMemPitch = PRESENT_TIGHT,
    };
    const D3D10DDIARG_CREATERESOURCE create = {
        .pMipInfoList = &mip, .pInitialDataUP = &initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_IMMUTABLE,
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .SampleDesc.Count = 1, .MipLevels = 1, .ArraySize = 1,
    };
    for (UINT row = 0; row < PRESENT_HEIGHT; ++row)
        memset(present_source[row], row % 251, PRESENT_TIGHT);
    osvgpu_umd_resource source, destination;
    osvgpu_create_resource(handle, &create, (D3D10DDI_HRESOURCE){&source},
        (D3D10DDI_HRTRESOURCE){0});
    assert(source.allocated && source.desc.pitch == PRESENT_ALIGNED);
    fixture.source_backing = source.pixels;
    for (UINT row = 0; row < PRESENT_HEIGHT; ++row) {
        const BYTE *backing = (const BYTE *)source.pixels + row * PRESENT_ALIGNED;
        assert(!memcmp(backing, present_source[row], PRESENT_TIGHT));
        for (UINT byte = PRESENT_TIGHT; byte < PRESENT_ALIGNED; ++byte)
            assert(backing[byte] == 0);
    }

    osvgpu_umd_standard_desc desc = {.magic = OSVGPU_WDDM_STANDARD_MAGIC,
        .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(desc),
        .width = PRESENT_WIDTH, .height = PRESENT_HEIGHT,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .gpu_virtual_address = 0x20000};
    D3DDDI_OPENALLOCATIONINFO allocation = {.hAllocation = 41,
        .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    const D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &allocation};
    DXGI_DDI_HRESOURCE src = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source;
    DXGI_DDI_HRESOURCE dst = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination;
    DXGI_DDI_HDEVICE dxgi = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device;
    for (UINT pitch = PRESENT_TIGHT; pitch <= PRESENT_ALIGNED; pitch += 16) {
        desc.pitch = pitch;
        desc.allocation_bytes = (pitch * PRESENT_HEIGHT + 4095u) & ~4095u;
        osvgpu_open_resource(handle, &open, (D3D10DDI_HRESOURCE){&destination},
            (D3D10DDI_HRTRESOURCE){0});
        assert(destination.allocated && destination.desc.pitch == pitch);
        DXGI_DDI_ARG_BLT blt = {.hDevice = dxgi, .hSrcResource = src,
            .hDstResource = dst, .DstRight = PRESENT_WIDTH, .DstBottom = PRESENT_HEIGHT,
            .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
        blt.Flags.Present = TRUE;
        fixture.locks = fixture.unlocks = 0;
        memset(present_destination, 0xcc, sizeof(present_destination));
        assert(osvgpu_dxgi_blt(&blt) == S_OK);
        assert(fixture.locks == 2 && fixture.unlocks == 2);
        for (UINT row = 0; row < PRESENT_HEIGHT; ++row) {
            const BYTE *backing = present_destination + row * pitch;
            assert(!memcmp(backing, present_source[row], PRESENT_TIGHT));
            for (UINT byte = PRESENT_TIGHT; byte < pitch; ++byte)
                assert(backing[byte] == 0xcc);
        }
        source.resident = destination.resident = TRUE;
        DXGI_DDI_ARG_PRESENT present = {.hDevice = dxgi, .hSurfaceToPresent = src,
            .hDstResource = dst};
        fixture.present_result = pitch == PRESENT_TIGHT ? E_INVALIDARG : S_OK;
        assert(osvgpu_dxgi_present(&present) == fixture.present_result);
        assert(device.last_error == fixture.present_result);
    }
    assert(fixture.presents == 2);
    /* Each present is a submission a later destroy has to wait for. */
    assert(device.submitted_serial == 2 && !device.retired_serial);
    assert(VirtualFree(source.pixels, 0, MEM_RELEASE));
    puts("Present pitch fixture passed: upload, opened strides, row copies and HRESULT");
}

struct shared_layout_fixture {
    osvgpu_umd_resource_desc private_data;
    BYTE *source;
    BYTE *destination;
    D3DKMT_HANDLE read_handle;
};

static HRESULT APIENTRY shared_layout_allocate(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    struct shared_layout_fixture *fixture = handle;
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    assert(args->NumAllocations == 1);
    assert(info->PrivateDriverDataSize == sizeof(fixture->private_data));
    if (!fixture->source) {
        /* The shared surface comes first. The fixture stands in for the
         * VidMm pages the miniport binds to it. */
        assert(!info->pSystemMem);
        fixture->private_data = *(osvgpu_umd_resource_desc *)info->pPrivateDriverData;
        fixture->source = VirtualAlloc(NULL, fixture->private_data.allocation_bytes,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        assert(fixture->source);
        info->hAllocation = 888;
    } else {
        assert(info->pSystemMem);
        fixture->destination = (BYTE *)info->pSystemMem;
        info->hAllocation = 42;
    }
    return S_OK;
}

static HRESULT APIENTRY shared_layout_lock(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct shared_layout_fixture *fixture = handle;
    assert(lock->Flags.LockEntire);
    if (lock->Flags.ReadOnly) {
        assert(lock->hAllocation == fixture->read_handle);
        lock->pData = fixture->source;
    } else {
        assert(lock->hAllocation == 42 && lock->Flags.WriteOnly);
        lock->pData = fixture->destination;
    }
    return S_OK;
}

static HRESULT APIENTRY shared_layout_unlock(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    struct shared_layout_fixture *fixture = handle;
    assert(unlock->NumAllocations == 2 && unlock->phAllocations[0] == fixture->read_handle);
    assert(unlock->phAllocations[1] == 42);
    return S_OK;
}

static uint32_t shared_layout_pixel(UINT x, UINT y)
{
    return 0xc0000000u | (y << 16) | (x << 8) | (x ^ y);
}

static BOOL check_shared_layout_use(osvgpu_umd_device *device, osvgpu_umd_resource *source,
    osvgpu_umd_resource *destination, UINT width, UINT pitch, UINT bytes)
{
    D3D10DDI_HDEVICE handle = {device};
    const D3D10DDIARG_CREATESHADERRESOURCEVIEW args = {
        .hDrvResource = {source}, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipLevels = 1, .ArraySize = 1},
    };
    osvgpu_umd_srv srv;
    assert(osvgpu_calc_srv(handle, &args) == sizeof(srv));
    osvgpu_create_srv(handle, &args, (D3D10DDI_HSHADERRESOURCEVIEW){&srv},
        (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    assert(srv.resource == source && srv.format == DXGI_FORMAT_B8G8R8A8_UNORM);
    assert(srv.first_mip == 0 && srv.mip_count == 1);

    osvgpu_umd_shader shader = {0};
    shader.program.srv_mask[0] = 1;
    device->shaders[1] = &shader;
    device->shader_resources[0][0] = &srv;
    struct osvgpu_draw_textures textures;
    osvgpu_umd_resource *references[OSVGPU_DRAW_MAX_ALLOCATIONS];
    UINT count = 0;
    BOOL active;
    assert(osvgpu_draw_textures(device, &textures, references, &count, destination, 0,
        &active) == S_OK);
    assert(active && count == 1 && references[0] == source && textures.allocations[0][0] == 0);
    assert(textures.views[0][0].format == 0 && textures.views[0][0].first == 0);
    /* KMD derives the TIC from its bound allocation, with no UMD format override.
     * Decode the packet fields independently as in test_texture.c. */
    const struct osvgpu_draw_allocation backing = {
        .gpu_va = 0x20000, .bytes = source->desc.allocation_bytes, .flags = source->desc.flags,
        .width = source->desc.width, .height = source->desc.height,
        .format = source->desc.format, .pitch = source->desc.pitch,
    };
    uint32_t tic[8];
    assert(!osvgpu_resource_view_header(&backing, &textures.views[0][0], tic));
    assert(tic[0] == 0x54e24908 && tic[1] == 0x20000 && tic[2] == (2u << 21));
    assert(tic[3] == pitch / 32 && (tic[4] & 0x1ffff) == width - 1);
    assert((tic[5] & 0xffff) == 191 && !tic[7]);
    device->shaders[1] = NULL;
    osvgpu_destroy_srv(handle, (D3D10DDI_HSHADERRESOURCEVIEW){&srv});

    struct osvgpu_copy_view view;
    UINT offset;
    assert(!osvgpu_copy_view_make(source, 1, &view));
    assert(osvgpu_copy_view_make(source, 0, &view));
    assert(!view.tiled && view.width == width && view.height == 192);
    assert(view.bpp == 4 && view.pitch == pitch && view.bytes == bytes);
    assert(osvgpu_copy_view_offset(&view, 0, 0, &offset) && offset == 0);
    assert(osvgpu_copy_view_offset(&view, width - 1, 191, &offset));
    assert(offset == pitch * 191 + (width - 1) * 4);

    struct shared_layout_fixture *fixture = device->runtime_device.handle;
    fixture->read_handle = source->allocation;
    fixture->destination = (BYTE *)destination->pixels;
    memset(fixture->destination, 0x5a, 147456);
    osvgpu_copy_resource(handle, (D3D10DDI_HRESOURCE){destination}, args.hDrvResource);
    assert(device->last_error == S_OK);
    BOOL matches = TRUE;
    for (UINT y = 0; y < 192; ++y) {
        const uint32_t *row = (const uint32_t *)(fixture->destination + y * 768);
        for (UINT x = 0; x < width; ++x)
            if (row[x] != shared_layout_pixel(x, y)) matches = FALSE;
        for (UINT x = width; x < 192; ++x)
            assert(row[x] == 0x5a5a5a5a);
    }
    return matches;
}

static void test_shared_view_layout(void)
{
    const UINT widths[] = {192, 184};
    for (UINT i = 0; i < ARRAYSIZE(widths); ++i) {
        const UINT width = widths[i];
        struct shared_layout_fixture fixture = {0};
        D3DDDI_DEVICECALLBACKS callbacks = {.pfnAllocateCb = shared_layout_allocate,
            .pfnLockCb = shared_layout_lock, .pfnUnlockCb = shared_layout_unlock};
        osvgpu_umd_device producer = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
            .callbacks = &callbacks, .runtime_device.handle = &fixture};
        osvgpu_umd_device consumer = producer;
        D3D10DDI_MIPINFO mip = {.TexelWidth = width, .PhysicalWidth = width,
            .TexelHeight = 192, .PhysicalHeight = 192, .TexelDepth = 1, .PhysicalDepth = 1};
        D3D10DDIARG_CREATERESOURCE create = {.pMipInfoList = &mip,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_DEFAULT,
            .BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE,
            .MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
            .SampleDesc.Count = 1, .MipLevels = 1, .ArraySize = 1};
        osvgpu_umd_resource original, opened, producer_staging, staging;
        D3D10DDI_HDEVICE ph = {&producer}, ch = {&consumer};
        osvgpu_create_resource(ph, &create, (D3D10DDI_HRESOURCE){&original},
            (D3D10DDI_HRTRESOURCE){0});
        assert(original.allocated && !original.pixels && !original.desc.user_address);
        assert(!fixture.private_data.user_address);
        assert(original.desc.pitch == 768 && original.desc.allocation_bytes == 147456);
        memset(fixture.source, 0xa5, 147456);
        for (UINT y = 0; y < 192; ++y)
            for (UINT x = 0; x < width; ++x)
                ((uint32_t *)(fixture.source + y * 768))[x] = shared_layout_pixel(x, y);

        create.Usage = D3D10_DDI_USAGE_STAGING;
        create.BindFlags = create.MiscFlags = 0;
        create.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
        osvgpu_create_resource(ph, &create, (D3D10DDI_HRESOURCE){&producer_staging},
            (D3D10DDI_HRTRESOURCE){0});
        osvgpu_create_resource(ch, &create, (D3D10DDI_HRESOURCE){&staging},
            (D3D10DDI_HRTRESOURCE){0});
        assert(staging.allocated && staging.desc.pitch == 768);
        assert(producer_staging.allocated && producer_staging.desc.pitch == 768);
        assert(check_shared_layout_use(&producer, &original, &producer_staging, width, 768, 147456));

        D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = 41, .pPrivateDriverData = &fixture.private_data,
            .PrivateDriverDataSize = sizeof(fixture.private_data)};
        const D3D10DDIARG_OPENRESOURCE args = {.NumAllocations = 1, .pOpenAllocationInfo = &info};
        osvgpu_open_resource(ch, &args, (D3D10DDI_HRESOURCE){&opened}, (D3D10DDI_HRTRESOURCE){0});
        assert(opened.allocated && opened.allocation == 41 && !opened.pixels && !opened.desc.user_address);
        assert(check_shared_layout_use(&consumer, &opened, &staging, width, 768, 147456));
        printf("G01 shared view width=%u producer=768 open=768 UMD payload alias_matches=1\n", width);

        osvgpu_umd_standard_desc standard = {.version = OSVGPU_WDDM_PRIMARY_VERSION,
            .size = sizeof(standard), .width = width, .height = 192,
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, .gpu_virtual_address = 0x20000};
        info.pPrivateDriverData = &standard;
        info.PrivateDriverDataSize = sizeof(standard);
        for (UINT primary = 0; primary < 2; ++primary) {
            standard.magic = primary ? OSVGPU_WDDM_PRIMARY_MAGIC : OSVGPU_WDDM_STANDARD_MAGIC;
            standard.pitch = primary ? width * 4 : 768;
            standard.allocation_bytes = standard.pitch == 736 ? 143360 : 147456;
            osvgpu_open_resource(ch, &args, (D3D10DDI_HRESOURCE){&opened},
                (D3D10DDI_HRTRESOURCE){0});
            assert(opened.allocated && !opened.pixels && !opened.desc.user_address);
            assert(opened.desc.gpu_virtual_address == standard.gpu_virtual_address);
            /* Deliberately pair the standard descriptor with the producer backing.
             * A tight stride is valid for its own backing, but cannot describe this alias. */
            const BOOL alias_matches = standard.pitch == 768;
            assert(check_shared_layout_use(&consumer, &opened, &staging, width,
                standard.pitch, standard.allocation_bytes) == alias_matches);
            if (!alias_matches) {
                BYTE *producer_backing = fixture.source;
                BYTE *standard_backing = VirtualAlloc(NULL, standard.allocation_bytes,
                    MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
                assert(standard_backing);
                for (UINT y = 0; y < 192; ++y)
                    for (UINT x = 0; x < width; ++x)
                        ((uint32_t *)(standard_backing + y * standard.pitch))[x] = shared_layout_pixel(x, y);
                fixture.source = standard_backing;
                assert(check_shared_layout_use(&consumer, &opened, &staging, width,
                    standard.pitch, standard.allocation_bytes));
                fixture.source = producer_backing;
                assert(VirtualFree(standard_backing, 0, MEM_RELEASE));
            }
            printf("G01 shared view width=%u producer=768 open=%u magic=%#lx alias_matches=%d own_layout=pass\n",
                width, standard.pitch, (unsigned long)standard.magic, alias_matches);
        }
        assert(VirtualFree(fixture.source, 0, MEM_RELEASE));
        assert(VirtualFree(producer_staging.pixels, 0, MEM_RELEASE));
        assert(VirtualFree(staging.pixels, 0, MEM_RELEASE));
    }
}

enum { REBIND_HEIGHT = 192, REBIND_STRIDE = 196 };

struct primary_rebind_fixture {
    UINT generation, retired;
    D3DKMT_HANDLE locked;
    BYTE *source;
    ULONG output[REBIND_HEIGHT][REBIND_STRIDE];
};

static HRESULT APIENTRY lock_primary_rebind(HANDLE handle, D3DDDICB_LOCK *lock)
{
    struct primary_rebind_fixture *fixture = handle;
    assert(!fixture->locked && lock->Flags.LockEntire);
    if (lock->hAllocation == 99) {
        assert(lock->Flags.WriteOnly);
        lock->pData = fixture->output;
    } else {
        assert(lock->hAllocation == fixture->generation + 40 && lock->Flags.ReadOnly);
        assert(fixture->generation > fixture->retired);
        lock->pData = fixture->source;
    }
    fixture->locked = lock->hAllocation;
    return S_OK;
}

static HRESULT APIENTRY unlock_primary_rebind(HANDLE handle, const D3DDDICB_UNLOCK *unlock)
{
    struct primary_rebind_fixture *fixture = handle;
    assert(unlock->NumAllocations == 1 && *unlock->phAllocations == fixture->locked);
    fixture->locked = 0;
    return S_OK;
}

static HRESULT APIENTRY deallocate_primary_rebind(HANDLE handle, const D3DDDICB_DEALLOCATE *args)
{
    struct primary_rebind_fixture *fixture = handle;
    assert(!fixture->locked && fixture->retired + 1 == fixture->generation);
    assert(args->hResource == (HANDLE)(ULONG_PTR)(fixture->generation + 80));
    assert(args->NumAllocations == 0);
    ++fixture->retired;
    return S_OK;
}

static void test_primary_resize_reopen(void)
{
    static struct primary_rebind_fixture fixture;
    static ULONG backing[3][192 * REBIND_HEIGHT];
    const D3DDDI_DEVICECALLBACKS callbacks = {.pfnLockCb = lock_primary_rebind,
        .pfnUnlockCb = unlock_primary_rebind, .pfnDeallocateCb = deallocate_primary_rebind};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .callbacks = &callbacks, .runtime_device.handle = &fixture};
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource source, destination;
    const UINT widths[] = {192, 184, 192};
    for (UINT i = 0; i < ARRAYSIZE(widths); ++i) {
        const UINT width = widths[i];
        fixture.generation = i + 1;
        fixture.source = (BYTE *)backing[i];
        for (UINT y = 0; y < REBIND_HEIGHT; ++y)
            for (UINT x = 0; x < width; ++x)
                backing[i][y * width + x] = ((i + 1) << 24) | (y << 12) | x;

        /* Standard-data fields verified by the KMD fixture. Runtime handles
         * and the lock mapping are supplied by this fixture. */
        const osvgpu_umd_standard_desc desc = {.magic = OSVGPU_WDDM_PRIMARY_MAGIC,
            .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(desc),
            .width = width, .height = REBIND_HEIGHT, .pitch = width * 4,
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
            .allocation_bytes = width == 184 ? 143360 : 147456,
            .gpu_virtual_address = 0x100000ull * (i + 1)};
        D3DDDI_OPENALLOCATIONINFO info = {.hAllocation = i + 41,
            .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
        D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &info};
        osvgpu_open_resource(handle, &open, (D3D10DDI_HRESOURCE){&source},
            (D3D10DDI_HRTRESOURCE){(HANDLE)(ULONG_PTR)(i + 81)});
        assert(source.allocated && source.allocation == info.hAllocation &&
            source.desc.width == width && source.desc.height == REBIND_HEIGHT &&
            source.desc.pitch == desc.pitch && source.desc.allocation_bytes == desc.allocation_bytes &&
            source.desc.gpu_virtual_address == desc.gpu_virtual_address && !source.pixels &&
            source.pitch_origin == OSVGPU_PITCH_OPEN_PRIMARY);

        destination = source;
        destination.allocation = 99;
        destination.desc.width = REBIND_STRIDE;
        destination.desc.pitch = sizeof(fixture.output[0]);
        destination.desc.allocation_bytes = sizeof(fixture.output);
        memset(fixture.output, 0xa5, sizeof(fixture.output));
        DXGI_DDI_ARG_BLT blt = {.hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device,
            .hSrcResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source,
            .hDstResource = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination,
            .DstLeft = 2, .DstRight = width + 2, .DstBottom = REBIND_HEIGHT,
            .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
        blt.SrcSubresource = 1;
        assert(osvgpu_dxgi_blt(&blt) == DXGI_ERROR_UNSUPPORTED && !fixture.locked);
        blt.SrcSubresource = 0;
        assert(osvgpu_dxgi_blt(&blt) == S_OK && !fixture.locked);
        for (UINT y = 0; y < REBIND_HEIGHT; ++y)
            for (UINT x = 0; x < REBIND_STRIDE; ++x)
                assert(fixture.output[y][x] == (x >= 2 && x < width + 2 ?
                    (((i + 1) << 24) | (y << 12) | (x - 2)) : 0xa5a5a5a5));
        osvgpu_destroy_resource(handle, (D3D10DDI_HRESOURCE){&source});
        assert(fixture.retired == i + 1 && !source.allocated && !source.allocation &&
            !source.desc.pitch && !source.magic);
        assert(osvgpu_dxgi_blt(&blt) == E_INVALIDARG && !fixture.locked);
        memset(backing[i], 0xdd, sizeof(backing[i]));
    }
    puts("UMD standard primary destroy/reopen 192 -> 184 -> 192: pixels and lifetime pass");
}

static BOOL present_provider_enabled;
static unsigned present_event_count;
static WCHAR present_event[512];

static BOOL upload_provider_enabled;
static unsigned upload_event_count;
static WCHAR upload_event[384];

static BOOLEAN WINAPI test_present_provider_enabled(REGHANDLE handle, UCHAR level,
                                                   ULONGLONG keyword)
{
    if (keyword == 2) /* upload and map records */
        return upload_provider_enabled != FALSE;
    assert(handle == 1 && level == 4 && keyword == 0);
    return present_provider_enabled != FALSE;
}

static ULONG WINAPI test_present_event(REGHANDLE handle, UCHAR level,
                                       ULONGLONG keyword, PCWSTR message)
{
    if (level == 3) { /* a report of dropped work */
        assert(handle && keyword == 0 && wcslen(message) < ARRAYSIZE(report_event));
        wcscpy(report_event, message);
        ++report_events;
        return ERROR_SUCCESS;
    }
    if (keyword == 2) {
        assert(upload_provider_enabled && level == 4 && wcslen(message) < ARRAYSIZE(upload_event));
        wcscpy(upload_event, message);
        ++upload_event_count;
        return ERROR_SUCCESS;
    }
    assert(handle == 1 && level == 4 && keyword == 0);
    assert(present_provider_enabled && wcslen(message) < ARRAYSIZE(present_event));
    wcscpy(present_event, message);
    ++present_event_count;
    return ERROR_SUCCESS;
}

/* The record tools/upload_trace_report.ps1 parses: nothing while no session
 * listens, then every field in order. */
static void test_upload_event(void)
{
    const osvgpu_umd_resource source = {.usage = D3D10_DDI_USAGE_STAGING};
    const osvgpu_umd_resource target = {.format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .usage = D3D10_DDI_USAGE_DEFAULT, .bind_flags = 0x8, .scanout_primary = TRUE,
        .desc = {.allocation_bytes = 65536, .flags = 0x30}};
    present_provider_enabled = FALSE;
    assert(!osvgpu_upload_begin());
    osvgpu_upload_end(0, "copy", &target, TRUE, &source, FALSE, 16, 8, S_OK);
    assert(!upload_event_count);
    upload_provider_enabled = TRUE;
    const LONGLONG begin = osvgpu_upload_begin();
    assert(begin);
    LARGE_INTEGER frequency;
    assert(QueryPerformanceFrequency(&frequency));
    osvgpu_upload_end_timed(begin, "copy", &target, TRUE, &source, FALSE, 16, 8, S_OK,
        frequency.QuadPart / 500, frequency.QuadPart / 1000);
    upload_provider_enabled = FALSE;
    assert(upload_event_count == 1);
    WCHAR op[16], exe[65];
    unsigned long long us, lock_wait_us, copy_us;
    unsigned w, h, bytes, format, usage, bind, used, source_used;
    unsigned flags, source_flags, primary, source_primary;
    int source_usage;
    unsigned long status;
    assert(swscanf(upload_event, L"osvgpu-upload-v1 op=%15ls us=%llu w=%u h=%u bytes=%u fmt=%u "
        L"dst_usage=%u dst_bind=0x%x dst_gpu=%u src_usage=%d src_gpu=%u status=0x%lx "
        L"dst_flags=0x%x src_flags=0x%x dst_primary=%u src_primary=%u exe=%64ls "
        L"lock_wait_us=%llu copy_us=%llu",
        op, &us, &w, &h, &bytes, &format, &usage, &bind, &used, &source_usage, &source_used,
        &status, &flags, &source_flags, &primary, &source_primary, exe, &lock_wait_us, &copy_us) == 19);
    assert(lock_wait_us >= 1999 && lock_wait_us <= 2000 && copy_us >= 999 && copy_us <= 1000);
    assert(!wcscmp(op, L"copy") && w == 16 && h == 8 && bytes == 65536 &&
        format == DXGI_FORMAT_B8G8R8A8_UNORM && usage == D3D10_DDI_USAGE_DEFAULT &&
        bind == 0x8 && used == 1 && source_usage == D3D10_DDI_USAGE_STAGING &&
        !source_used && !status && flags == 0x30 && !source_flags && primary == 1 &&
        !source_primary && wcsstr(exe, L".exe"));
    puts("UMD upload record: silent when disabled, all fields when enabled");
}

#include "test_umd_present_order.inc"

static void check_present_event(const WCHAR *callback, const WCHAR *fields,
                                LONGLONG app_begin, LONGLONG app_end)
{
    WCHAR actual_callback[8];
    LONGLONG begin, end;
    int fields_offset = 0;
    assert(swscanf(present_event, L"osvgpu-present-v2 callback=%7ls qpc=%lld,%lld %n",
        actual_callback, &begin, &end, &fields_offset) == 3);
    assert(!wcscmp(actual_callback, callback));
    assert(app_begin <= begin && begin <= end && end <= app_end);
    assert(fields_offset > 0 && !wcscmp(present_event + fields_offset, fields));
    printf("Tutorial07 Present phase=%u pid=%lu tid=%lu qpc=%lld,%lld valid=1\n",
        present_event_count, GetCurrentProcessId(), GetCurrentThreadId(), app_begin, app_end);
    printf("PRESENT-UMD %lu %lu %lld %ls\n",
        GetCurrentProcessId(), GetCurrentThreadId(), end, present_event);
}

static HRESULT APIENTRY allocate_present_correlation(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    HRESULT status = allocate_present_test(handle, args);
    assert(SUCCEEDED(status));
    assert(args->pAllocationInfo2[0].PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc));
    osvgpu_umd_resource_desc *desc = args->pAllocationInfo2[0].pPrivateDriverData;
    desc->gpu_virtual_address = 0x100001000ull;
    return status;
}

static void test_present_correlation(void)
{
    struct present_pitch_fixture fixture = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnAllocateCb = allocate_present_correlation,
        .pfnLockCb = lock_present_pitch, .pfnUnlockCb = unlock_present_pitch};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .callbacks = &callbacks, .runtime_device.handle = &fixture,
        .context_created = TRUE, .context = (HANDLE)1, .present_callback = present_pitch_result};
    D3D10DDI_HDEVICE handle = {&device};
    DXGI_DDI_HDEVICE dxgi = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device;
    osvgpu_umd_resource source, destination;
    DXGI_DDI_HRESOURCE src = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source;
    DXGI_DDI_HRESOURCE dst = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&destination;
    osvgpu_umd_standard_desc desc = {.magic = OSVGPU_WDDM_STANDARD_MAGIC,
        .version = OSVGPU_WDDM_PRIMARY_VERSION, .size = sizeof(desc),
        .height = 192, .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
        .gpu_virtual_address = 0x100002000ull};
    D3DDDI_OPENALLOCATIONINFO allocation = {.hAllocation = 41,
        .pPrivateDriverData = &desc, .PrivateDriverDataSize = sizeof(desc)};
    const D3D10DDIARG_OPENRESOURCE open = {.NumAllocations = 1, .pOpenAllocationInfo = &allocation};
    D3D10DDI_MIPINFO mip = {.TexelHeight = 192, .PhysicalHeight = 192,
        .TexelDepth = 1, .PhysicalDepth = 1};
    const D3D10DDIARG_CREATERESOURCE create = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET |
            D3D10_DDI_BIND_PRESENT, .Format = DXGI_FORMAT_B8G8R8A8_UNORM,
        .SampleDesc.Count = 1, .MipLevels = 1, .ArraySize = 1,
    };
    const UINT widths[] = {192, 184};
    fixture.dxgi_context = &allocation;
    osvgpu_present_trace_handle = 1;
    puts("Tutorial07 DXGI callback correlation fixture:");
    for (UINT i = 0; i < ARRAYSIZE(widths); ++i) {
        const UINT width = widths[i];
        mip.TexelWidth = mip.PhysicalWidth = desc.width = width;
        desc.pitch = width * 4;
        desc.allocation_bytes = width == 184 ? 143360 : 147456;
        osvgpu_create_resource(handle, &create, (D3D10DDI_HRESOURCE){&source},
            (D3D10DDI_HRTRESOURCE){0});
        osvgpu_open_resource(handle, &open, (D3D10DDI_HRESOURCE){&destination},
            (D3D10DDI_HRTRESOURCE){0});
        assert(source.allocated && destination.allocated);
        assert(source.desc.pitch == 768 && source.desc.allocation_bytes == 147456);
        assert(destination.desc.pitch == desc.pitch &&
               destination.desc.allocation_bytes == desc.allocation_bytes);
        source.resident = destination.resident = TRUE;
        fixture.source_backing = source.pixels;
        DXGI_DDI_ARG_BLT blt = {.hDevice = dxgi, .hSrcResource = src,
            .hDstResource = dst, .DstRight = width, .DstBottom = 192,
            .Rotate = DXGI_DDI_MODE_ROTATION_IDENTITY};
        blt.Flags.Present = TRUE;
        DXGI_DDI_ARG_PRESENT present = {.hDevice = dxgi, .hSurfaceToPresent = src,
            .hDstResource = dst, .pDXGIContext = fixture.dxgi_context};
        present.Flags.Blt = TRUE;

        /* Both conditions are required, even when a session is collecting. */
        fixture.locks = fixture.unlocks = 0;
        present_provider_enabled = TRUE;
        device.trace_present = FALSE;
        /* A Present gives the GPU both of its already resident surfaces again
         * (card #317). */
        source.gpu_referenced = destination.gpu_referenced = FALSE;
        assert(osvgpu_dxgi_present(&present) == S_OK);
        assert(source.resident && destination.resident &&
            source.gpu_referenced && destination.gpu_referenced);
        device.trace_present = TRUE;
        present_provider_enabled = FALSE;
        assert(osvgpu_dxgi_present(&present) == S_OK);
        assert(present_event_count == 4 * i);
        assert(fixture.locks == 0 && fixture.unlocks == 0);

        present_provider_enabled = TRUE;
        LARGE_INTEGER begin, end;
        WCHAR fields[384];
        fixture.locks = fixture.unlocks = 0;
        memset(source.pixels, 0xa7, source.desc.allocation_bytes);
        memset(present_destination, 0xcc, sizeof(present_destination));
        assert(QueryPerformanceCounter(&begin));
        assert(osvgpu_dxgi_blt(&blt) == S_OK);
        assert(QueryPerformanceCounter(&end));
        assert(fixture.locks == 2 && fixture.unlocks == 2);
        assert(present_destination[desc.pitch * 192 - 1] == 0xa7);
        assert(present_destination[desc.pitch * 192] == 0xcc);
        swprintf(fields, ARRAYSIZE(fields),
            L"hr=0x00000000 flags=0x8 sub=0,0 src=%ux192,768,87,0,1 dst=%ux192,%u,87,0,3 "
            L"runtime_called=0 dst_rect_present=1 dst_rect=0,0,%u,192 "
            L"dst_requested=1 alloc=0x378,0x29 bytes=147456,%u gpu_va=0x100001000,0x100002000",
            width, width, desc.pitch, width, desc.allocation_bytes);
        check_present_event(L"Blt", fields, begin.QuadPart, end.QuadPart);

        /* A short destination rectangle fails before either backing is locked. */
        --blt.DstRight;
        fixture.locks = fixture.unlocks = 0;
        assert(QueryPerformanceCounter(&begin));
        assert(osvgpu_dxgi_blt(&blt) == DXGI_ERROR_UNSUPPORTED);
        assert(QueryPerformanceCounter(&end));
        assert(fixture.locks == 0 && fixture.unlocks == 0);
        swprintf(fields, ARRAYSIZE(fields),
            L"hr=0x887a0004 flags=0x8 sub=0,0 src=%ux192,768,87,0,1 dst=%ux192,%u,87,0,3 "
            L"runtime_called=0 dst_rect_present=1 dst_rect=0,0,%u,192 "
            L"dst_requested=1 alloc=0x378,0x29 bytes=147456,%u gpu_va=0x100001000,0x100002000",
            width, width, desc.pitch, width - 1, desc.allocation_bytes);
        check_present_event(L"Blt", fields, begin.QuadPart, end.QuadPart);
        ++blt.DstRight;

        fixture.present_result = E_INVALIDARG;
        fixture.locks = fixture.unlocks = 0;
        assert(QueryPerformanceCounter(&begin));
        assert(osvgpu_dxgi_present(&present) == E_INVALIDARG);
        assert(QueryPerformanceCounter(&end));
        assert(device.last_error == E_INVALIDARG);
        assert(fixture.locks == 0 && fixture.unlocks == 0);
        swprintf(fields, ARRAYSIZE(fields),
            L"hr=0x80070057 flags=0x1 sub=0,0 src=%ux192,768,87,0,1 dst=%ux192,%u,87,0,3 "
            L"runtime_called=1 dst_rect_present=0 dst_rect=0,0,0,0 "
            L"dst_requested=1 alloc=0x378,0x29 bytes=147456,%u gpu_va=0x100001000,0x100002000",
            width, width, desc.pitch, desc.allocation_bytes);
        check_present_event(L"Present", fields, begin.QuadPart, end.QuadPart);
        fixture.present_result = S_OK;
        fixture.null_destination = TRUE;
        present.hDstResource = 0;
        assert(QueryPerformanceCounter(&begin));
        assert(osvgpu_dxgi_present(&present) == S_OK);
        assert(QueryPerformanceCounter(&end));
        swprintf(fields, ARRAYSIZE(fields),
            L"hr=0x00000000 flags=0x1 sub=0,0 src=%ux192,768,87,0,1 dst=0x0,0,0,0,0 "
            L"runtime_called=1 dst_rect_present=0 dst_rect=0,0,0,0 "
            L"dst_requested=0 alloc=0x378,0x0 bytes=147456,0 gpu_va=0x100001000,0x0", width);
        check_present_event(L"Present", fields, begin.QuadPart, end.QuadPart);
        fixture.null_destination = FALSE;
        assert(present_event_count == 4 * (i + 1));
        assert(VirtualFree(source.pixels, 0, MEM_RELEASE));
    }
    assert(fixture.presents == 8);
    present_provider_enabled = FALSE;
    osvgpu_present_trace_handle = 0;
}

/* Tutorial07's first indexed draw with a linear back buffer and the
 * preallocated tiled color backing used for depth-tested rendering. */
enum {
    CUBE_TILED, CUBE_VS, CUBE_PS, CUBE_DEPTH, CUBE_VERTICES,
    CUBE_VIEW, CUBE_PROJECTION, CUBE_FRAME, CUBE_TEXTURE, CUBE_INDICES,
    CUBE_BACK_BUFFER, CUBE_REFS
};

static BOOL cube_empty_t0;
static unsigned cube_empty_submits;
/* Set: the draw samples this FP16 cube through the cube view (card #360), at
 * pixel t0 and, with cube_bound_at_127, at t127 too. */
static const osvgpu_umd_resource *cube_bound;
static BOOL cube_bound_at_127;
static unsigned cube_bound_submits;
/* Set for a draw that must not go out: a packet is then only counted. */
static BOOL cube_bound_refused;

static void check_bound_cube_packet(const osvgpu_umd_device *device,
    const D3DDDICB_RENDER *render, const struct osvgpu_wddm_indexed_draw *packet)
{
    const struct osvgpu_draw_textures *textures = &packet->textures;
    assert(render->CommandLength == sizeof(*packet) && render->NumAllocations == CUBE_REFS);
    const uint32_t srv_masks[2][4] = {{0}, {1, 0, 0, cube_bound_at_127 ? 1u << 31 : 0}};
    assert(!memcmp(textures->srv_mask, srv_masks, sizeof(srv_masks)));
    for (unsigned i = 0; i < (cube_bound_at_127 ? 2u : 1u); ++i) {
        const unsigned slot = i ? 127u : 0u;
        const struct osvgpu_buffer_view *view = &textures->views[1][slot];
        assert(view->format == OSVGPU_TEXTURE_FP16_CUBE_VIEW && view->first == 1 &&
               view->count == 3);
        assert(textures->allocations[1][slot] == CUBE_TEXTURE);
    }
    /* The cube is in the list where the 2D texture was, and is only read. */
    assert(device->allocation_list[CUBE_TEXTURE].hAllocation == cube_bound->allocation &&
           !device->allocation_list[CUBE_TEXTURE].WriteOperation);
    /* The shared preparation the miniport runs on the packet. Only a build with
     * the FP16 cube switch has a header for the view. */
    const struct osvgpu_draw_allocation views[] = {
        {0x100000, 147456, OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            192, 192, 768, DXGI_FORMAT_R8G8B8A8_UNORM},
        {0x200000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 240, 1, 240, 0},
        {0x300000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 384, 1, 384, 0},
        {0x400000, 147456, OSVGPU_UMD_RESOURCE_DEPTH, 192, 192, 768, DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x500000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 480, 1, 480, 0},
        {0x600000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 64, 1, 64, 0},
        {0x700000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 64, 1, 64, 0},
        {0x800000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 80, 1, 80, 0},
        {0x900000, cube_bound->desc.allocation_bytes, cube_bound->desc.flags,
            cube_bound->desc.width, cube_bound->desc.height, cube_bound->desc.pitch,
            cube_bound->desc.format},
        {0xa00000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 72, 1, 72, 0},
    };
    struct osvgpu_wddm_indexed_draw indexed = *packet;
    indexed.draw.flags &= ~OSVGPU_DRAW_BATCHED_BACKING;
    static struct osvgpu_texture_pools pools;
    static uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    uint32_t reason = 0;
    size_t words = 0;
    const int result = osvgpu_indexed_draw_prepare(&indexed, sizeof(indexed), views,
        ARRAYSIZE(views), 0xb00000, &pools, push, ARRAYSIZE(push), &words, &reason);
    assert(OSVGPU_INTERNAL_FP16_CUBE_STORAGE ? !result && words : result != 0);
    ++cube_bound_submits;
}

/* Use real shader/resource creation with the tutorial's existing indexed state. */
static BOOL texture1d_fixture;
static osvgpu_umd_resource *texture1d_resources;
static const osvgpu_umd_resource *texture1d_source;
static const osvgpu_umd_resource *texture1d_program;
static unsigned texture1d_submits;

static HRESULT APIENTRY texture1d_allocate(HANDLE handle, D3DDDICB_ALLOCATE *allocate)
{
    (void)handle;
    assert(allocate->NumAllocations == 1);
    D3DDDI_ALLOCATIONINFO2 *info = allocate->pAllocationInfo2;
    assert(info->PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc));
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    info->hAllocation = allocate->hResource ? 700 : 701;
    if (allocate->hResource)
        assert(desc->flags == (OSVGPU_INTERNAL_TILED_RGBA32_1D ? OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D : 0));
    else
        assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER);
    return S_OK;
}

static HRESULT APIENTRY texture1d_deallocate(HANDLE handle, const D3DDDICB_DEALLOCATE *deallocate)
{
    (void)handle;
    (void)deallocate;
    return S_OK;
}

static HRESULT APIENTRY texture1d_resident(HANDLE handle, D3DDDI_MAKERESIDENT *resident)
{
    (void)handle;
    assert(resident->NumAllocations == 1 && (*resident->AllocationList == 700 ||
        *resident->AllocationList == 701));
    return S_OK;
}

static HRESULT APIENTRY capture_texture1d(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device = handle;
    const struct osvgpu_wddm_indexed_draw *packet = device->command_buffer;
    assert(render->CommandLength == sizeof(*packet) && render->NumAllocations <= CUBE_REFS);
    struct osvgpu_draw_allocation allocations[CUBE_REFS] = {0};
    for (UINT i = 0; i < render->NumAllocations; ++i) {
        const D3DKMT_HANDLE allocation = device->allocation_list[i].hAllocation;
        assert(allocation == 700 || allocation == 701 ||
            (allocation >= 600 && allocation < 600 + CUBE_REFS));
        const osvgpu_umd_resource *resource = allocation == 700 ? texture1d_source :
            allocation == 701 ? texture1d_program : &texture1d_resources[allocation - 600];
        const osvgpu_umd_resource_desc *desc = &resource->desc;
        const UINT bytes = desc->allocation_bytes ? desc->allocation_bytes :
            desc->flags == OSVGPU_UMD_RESOURCE_BUFFER ? 4096 : desc->pitch * desc->height;
        allocations[i] = (struct osvgpu_draw_allocation){0x100000ull * (i + 1), bytes,
            desc->flags, desc->width, desc->height ? desc->height : 1,
            desc->pitch ? desc->pitch : desc->width, desc->format};
    }
    const struct osvgpu_draw_textures *textures = &packet->textures;
    const BOOL bound = device->shader_resources[1][0] != NULL;
    assert(!textures->srv_mask[0][0] && textures->srv_mask[1][0] == (UINT)bound);
    assert(textures->sampler_mask[1] == (UINT)OSVGPU_INTERNAL_TILED_RGBA32_1D);
    if (bound) {
        const UINT index = textures->allocations[1][0];
        const struct osvgpu_buffer_view view = textures->views[1][0];
        assert(view.format == OSVGPU_TEXTURE_RGBA32_1D_VIEW && !view.first && view.count == 1);
        assert(index < render->NumAllocations && device->allocation_list[index].hAllocation == 700 &&
            !device->allocation_list[index].WriteOperation);
    }
    static struct osvgpu_texture_pools pools;
    static uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    uint32_t reason = 0;
    size_t words = 0;
    const int status = osvgpu_indexed_draw_prepare(packet, render->CommandLength, allocations,
        render->NumAllocations, 0x2000000, &pools, push, ARRAYSIZE(push), &words, &reason);
    if (status)
        fprintf(stderr, "Texture1D shared prepare reason=%u\n", reason);
    assert(!status && words);
    assert(pools.textures[128][0] == (bound ?
        osvgpu_color_texture_word(OSVGPU_DXGI_FORMAT_RGBA32_FLOAT) : 0));
    assert(!bound || pools.textures[128][4] >> 29 == 7);
    ++texture1d_submits;
    return S_OK;
}

static void test_texture1d_callbacks(D3D10DDI_HDEVICE h, osvgpu_umd_resource *resources,
    D3D10DDI_HSHADERRESOURCEVIEW wrong_view)
{
    osvgpu_umd_device *device = h.pDrvPrivate;
    osvgpu_umd_adapter adapter = {0};
    adapter.adapter_info.features = OSVGPU_UMD_FEATURE_TILED_RGBA32_1D;
    device->adapter = &adapter;
    device->paging_queue_created = TRUE;
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnMakeResidentCb = texture1d_resident,
        .pfnAllocateCb = texture1d_allocate, .pfnDeallocateCb = texture1d_deallocate,
        .pfnRenderCb = capture_texture1d,
    };
    device->callbacks = &callbacks;
    const D3D10DDI_DEVICEFUNCS funcs = {
        .pfnCalcPrivateShaderSize = osvgpu_calc_shader_size, .pfnCreatePixelShader = osvgpu_create_ps,
    };
    const D3D10DDI_HSHADER shader = create_compiled_test_shader(&funcs, h, FALSE,
        "Texture1D<float4> image : register(t0); SamplerState samp : register(s0);"
        "float4 ps() : SV_Target { return image.Sample(samp, 0.375); }", "ps");
    const osvgpu_umd_shader *ps = shader.pDrvPrivate;
    assert(ps->native_status == S_OK && ps->program.code && ps->program.srv_mask[0] == 1);
    assert(ps->texture_1d_mask[0] == (UINT)OSVGPU_INTERNAL_TILED_RGBA32_1D);
    assert(ps->program.sampler_mask == (UINT)OSVGPU_INTERNAL_TILED_RGBA32_1D);
    osvgpu_bind_ps(h, shader);

    osvgpu_umd_resource resource = {0};
    const D3D10DDI_HRESOURCE resource_handle = {&resource};
    const D3D10DDI_MIPINFO mip = {8, 1, 1, 8, 1, 1};
    FLOAT pixels[8][4] = {{1, 0, 0, 1}, [3] = {0, 1, 0, 1}, [7] = {0, 0, 1, 1}};
    const D3D10_DDIARG_SUBRESOURCE_UP initial = {.pSysMem = pixels};
    const D3D10DDIARG_CREATERESOURCE create = {
        .pInitialDataUP = &initial,
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE1D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE,
        .Format = DXGI_FORMAT_R32G32B32A32_FLOAT, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {1, 0},
    };
    osvgpu_create_resource(h, &create, resource_handle, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
    assert(resource.allocated && resource.texture_1d);
    osvgpu_umd_srv view;
    const D3D10DDI_HSHADERRESOURCEVIEW srv = {&view};
    const D3D10DDIARG_CREATESHADERRESOURCEVIEW view_args = {
        .hDrvResource = resource_handle, .Format = create.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE1D, .Tex1D = {.MipLevels = 1, .ArraySize = 1},
    };
    assert(osvgpu_calc_srv(h, &view_args) == sizeof(view));
    osvgpu_create_srv(h, &view_args, srv, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    assert(device->last_error == S_OK && view.resource == &resource);
    texture1d_resources = resources;
    texture1d_source = &resource;
    texture1d_program = &ps->program_resource;

    osvgpu_set_resources(h, 0, 1, &srv);
    osvgpu_draw_indexed(h, 36, 0, 0);
    const UINT expected = OSVGPU_INTERNAL_TILED_RGBA32_1D;
    assert(texture1d_submits == expected);
    assert(device->last_error == (expected ? S_OK : DXGI_ERROR_UNSUPPORTED));
    if (expected) {
        osvgpu_set_resources(h, 0, 1, &wrong_view);
        osvgpu_draw_indexed(h, 36, 0, 0);
        assert(texture1d_submits == expected && device->last_error == DXGI_ERROR_UNSUPPORTED);
        osvgpu_set_resources(h, 0, 1, &srv);
        adapter.adapter_info.features = 0;
        osvgpu_draw_indexed(h, 36, 0, 0);
        assert(texture1d_submits == expected && device->last_error == DXGI_ERROR_UNSUPPORTED);
    }
    device->last_error = S_OK;
    osvgpu_set_resources(h, 0, 1, &(D3D10DDI_HSHADERRESOURCEVIEW){0});
    osvgpu_draw_indexed(h, 36, 0, 0);
    assert(texture1d_submits == expected + 1 && device->last_error == S_OK);
    osvgpu_destroy_srv(h, srv);
    osvgpu_destroy_resource(h, resource_handle);
    osvgpu_destroy_shader(h, shader);
    free(shader.pDrvPrivate);
    printf("Texture1D compiled shader, bind and indexed shared preparation passed (storage=%u)\n", expected);
}

static HRESULT APIENTRY capture_cube_draw(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device = handle;
    const struct osvgpu_wddm_indexed_draw *packet = device->command_buffer;
    const struct osvgpu_wddm_draw *draw = &packet->draw;
    if (cube_bound) {
        if (cube_bound_refused) ++cube_bound_submits;
        else check_bound_cube_packet(device, render, packet);
        return S_OK;
    }
    if (cube_empty_t0) {
        /* The same draw without its texture: one reference fewer, no view. */
        assert(render->CommandLength == sizeof(*packet) &&
            render->NumAllocations == CUBE_REFS - 1 && draw->count == 36);
        assert(!packet->textures.srv_mask[1][0] && !packet->textures.allocations[1][0] &&
            packet->textures.sampler_mask[1] == 1);
        ++cube_empty_submits;
        return S_OK;
    }
    assert(render->CommandLength == sizeof(*packet) && render->NumAllocations == CUBE_REFS);
    assert(draw->size == sizeof(*packet) && draw->operation == OSVGPU_WDDM_COMMAND_INDEXED_DRAW);
    assert(draw->flags == (OSVGPU_DRAW_CULL_BACK | OSVGPU_DRAW_BATCHED_BACKING));
    assert(draw->target == CUBE_TILED && draw->vs == CUBE_VS && draw->ps == CUBE_PS);
    assert(draw->format == DXGI_FORMAT_R8G8B8A8_UNORM && draw->width == 192 &&
        draw->height == 192 && draw->pitch == 768);
    assert(draw->depth_control == ((CUBE_DEPTH + 1) | OSVGPU_DRAW_DEPTH_WRITE |
        (2u << OSVGPU_DRAW_DEPTH_COMPARE_SHIFT)));
    assert(draw->topology == D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    assert(draw->first == 0 && draw->count == 36 && draw->instances == 1);
    assert(packet->index_allocation == CUBE_INDICES && packet->index_format == DXGI_FORMAT_R16_UINT &&
        packet->index_offset == 0 && packet->base_vertex == 0);
    assert(draw->buffer_count == 1 && draw->buffers[0].allocation == CUBE_VERTICES &&
        draw->buffers[0].stride == 20 && draw->buffers[0].offset == 0);
    assert(draw->attribute_count == 2 && draw->attributes[0].offset == 0 &&
        draw->attributes[0].format == DXGI_FORMAT_R32G32B32_FLOAT &&
        draw->attributes[1].offset == 12 && draw->attributes[1].format == DXGI_FORMAT_R32G32_FLOAT);
    assert(draw->cb_mask[0] == 7 && draw->cb_mask[1] == 4);
    const struct osvgpu_draw_cbuf vs_constants[] = {
        {CUBE_VIEW, 0, 256}, {CUBE_PROJECTION, 0, 256}, {CUBE_FRAME, 0, 256}
    };
    assert(!memcmp(draw->cbufs[0], vs_constants, sizeof(vs_constants)));
    assert(!memcmp(&draw->cbufs[1][2], &vs_constants[2], sizeof(vs_constants[2])));
    const uint32_t srv_masks[2][4] = {{0}, {1}};
    assert(!memcmp(packet->textures.srv_mask, srv_masks, sizeof(srv_masks)));
    assert(packet->textures.allocations[1][0] == CUBE_TEXTURE);
    assert(packet->textures.sampler_mask[0] == 0 && packet->textures.sampler_mask[1] == 1);
    const struct osvgpu_texture_sampler *sampler = &packet->textures.samplers[1][0];
    assert(sampler->min_linear == 1 && sampler->mag_linear == 1 && sampler->mip_filter == 2 &&
        sampler->address_u == 1 && sampler->address_v == 1 && sampler->address_w == 1 &&
        sampler->lod_bias == 0 && sampler->min_lod == 0 && sampler->max_lod == 4095);
    for (UINT i = 0; i < CUBE_REFS; ++i) {
        assert(device->allocation_list[i].hAllocation == 600 + i);
        assert(device->allocation_list[i].WriteOperation ==
            (i == CUBE_TILED || i == CUBE_DEPTH || i == CUBE_BACK_BUFFER));
    }
    /* Match the kernel's draw-only allocation view after it separates
     * the batched copy destination. The expected methods use fixed VAs. */
    const struct osvgpu_draw_allocation views[] = {
        {0x100000, 147456, OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
            192, 192, 768, DXGI_FORMAT_R8G8B8A8_UNORM},
        {0x200000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 240, 1, 240, 0},
        {0x300000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 384, 1, 384, 0},
        {0x400000, 147456, OSVGPU_UMD_RESOURCE_DEPTH, 192, 192, 768, DXGI_FORMAT_D24_UNORM_S8_UINT},
        {0x500000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 480, 1, 480, 0},
        {0x600000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 64, 1, 64, 0},
        {0x700000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 64, 1, 64, 0},
        {0x800000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 80, 1, 80, 0},
        {0x900000, 262144, 0, 256, 256, 1024, DXGI_FORMAT_R8G8B8A8_UNORM},
        {0xa00000, 4096, OSVGPU_UMD_RESOURCE_BUFFER, 72, 1, 72, 0},
    };
    struct osvgpu_wddm_indexed_draw indexed = *packet;
    indexed.draw.flags &= ~OSVGPU_DRAW_BATCHED_BACKING;
    struct osvgpu_texture_pools pools;
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS], reason;
    size_t words;
    assert(!osvgpu_indexed_draw_prepare(&indexed, sizeof(indexed), views, ARRAYSIZE(views),
        0xb00000, &pools, push, ARRAYSIZE(push), &words, &reason));
    unsigned seen = 0;
    for (size_t pos = 0; pos < words;) {
        const uint32_t header = push[pos++];
        const uint32_t method = (header & 0x1fff) * 4;
        const uint32_t count = (header >> 16) & 0x1fff;
        if ((header >> 29) == 4) continue; /* Immediate method. */
        assert(pos + count <= words);
        if (method == 0x17c8) {
            assert(count == 2 && push[pos] == 0 && push[pos + 1] == 0xa00000);
            seen |= 1;
        }
        if (method == 0x17d8) {
            assert(count == 1 && push[pos] == 1); /* 16-bit index format. */
            seen |= 2;
        }
        if (method == 0x0268) {
            assert(count == 2 && push[pos] == 0 && push[pos + 1] == 36 && pos + count == words);
            seen |= 4;
        }
        pos += count;
    }
    assert(seen == 7);
    return S_OK;
}

static void test_tutorial07_draw(void)
{
    struct osvgpu_wddm_indexed_draw packet = {0};
    D3DDDI_ALLOCATIONLIST refs[CUBE_REFS];
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnRenderCb = capture_cube_draw};
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .context_created = TRUE, .context = (HANDLE)1,
        .callbacks = &callbacks, .command_buffer = &packet, .command_buffer_size = sizeof(packet),
        .allocation_list = refs, .allocation_list_size = ARRAYSIZE(refs),
        .sample_mask = UINT_MAX, .batched_color_copy = TRUE,
    };
    device.runtime_device.handle = &device;
    const D3D10DDI_HDEVICE h = {&device};
    osvgpu_umd_resource resources[CUBE_REFS] = {0};
    for (UINT i = 0; i < CUBE_REFS; ++i) {
        resources[i] = (osvgpu_umd_resource){
            .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device,
            .allocated = TRUE, .resident = TRUE, .allocation = 600 + i,
            .desc.flags = OSVGPU_UMD_RESOURCE_BUFFER,
        };
    }
    resources[CUBE_VERTICES].desc.width = 24 * 20;
    resources[CUBE_VERTICES].bind_flags = D3D10_DDI_BIND_VERTEX_BUFFER;
    resources[CUBE_INDICES].desc.width = 36 * 2;
    resources[CUBE_INDICES].bind_flags = D3D10_DDI_BIND_INDEX_BUFFER;
    for (UINT i = CUBE_VIEW; i <= CUBE_FRAME; ++i) {
        resources[i].desc.width = i == CUBE_FRAME ? 80 : 64;
        resources[i].bind_flags = D3D10_DDI_BIND_CONSTANT_BUFFER;
    }
    osvgpu_umd_resource *color = &resources[CUBE_BACK_BUFFER];
    color->usage = D3D10_DDI_USAGE_DEFAULT;
    color->desc = (osvgpu_umd_resource_desc){
        .width = 192, .height = 192, .pitch = 768, .format = DXGI_FORMAT_R8G8B8A8_UNORM,
    };
    color->tiled_render_backing[0] = &resources[CUBE_TILED];
    resources[CUBE_TILED].desc = color->desc;
    resources[CUBE_TILED].desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    resources[CUBE_DEPTH].desc = color->desc;
    resources[CUBE_DEPTH].desc.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    resources[CUBE_DEPTH].desc.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    resources[CUBE_TEXTURE].desc = (osvgpu_umd_resource_desc){
        .width = 256, .height = 256, .pitch = 1024, .format = DXGI_FORMAT_R8G8B8A8_UNORM,
    };

    osvgpu_umd_rtv rtv = {
        .magic = OSVGPU_UMD_VIEW_HANDLE_MAGIC, .resource = color, .format = DXGI_FORMAT_R8G8B8A8_UNORM,
    };
    osvgpu_umd_dsv dsv = {.resource = &resources[CUBE_DEPTH]};
    device.depth_views = &dsv;
    device.rtv_list = &rtv;
    osvgpu_set_render_targets(h, &(D3D10DDI_HRENDERTARGETVIEW){&rtv}, 1, 0,
        (D3D10DDI_HDEPTHSTENCILVIEW){&dsv});
    osvgpu_viewports(h, 1, 0, &(D3D10_DDI_VIEWPORT){0, 0, 192, 192, 0, 1});

    const D3D10DDIARG_INPUT_ELEMENT_DESC elements[] = {
        {0, 0, DXGI_FORMAT_R32G32B32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 0},
        {0, 12, DXGI_FORMAT_R32G32_FLOAT, D3D10_DDI_INPUT_PER_VERTEX_DATA, 0, 1},
    };
    osvgpu_umd_layout layout;
    const D3D10DDI_HELEMENTLAYOUT layout_handle = {&layout};
    const D3D10DDIARG_CREATEELEMENTLAYOUT layout_args = {
        .pVertexElements = elements, .NumElements = ARRAYSIZE(elements),
    };
    osvgpu_create_layout(h, &layout_args, layout_handle, (D3D10DDI_HRTELEMENTLAYOUT){0});
    osvgpu_bind_layout(h, layout_handle);
    osvgpu_vertex_buffers(h, 0, 1, &(D3D10DDI_HRESOURCE){&resources[CUBE_VERTICES]},
        &(UINT){20}, &(UINT){0});
    osvgpu_index_buffer(h, (D3D10DDI_HRESOURCE){&resources[CUBE_INDICES]}, DXGI_FORMAT_R16_UINT, 0);
    osvgpu_topology(h, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    /* Compiled shader metadata is fixture input. Test resource binding and
     * submission independently of the shader compiler and the GPU. */
    osvgpu_umd_shader vs = {.program = {.code_bytes = 112, .gprs = 24, .cb_mask = 7}};
    osvgpu_umd_shader ps = {
        .program = {.code_bytes = 256, .gprs = 24, .cb_mask = 4, .srv_mask = {1}, .sampler_mask = 1},
    };
    vs.program_resource = resources[CUBE_VS];
    ps.program_resource = resources[CUBE_PS];
    device.shaders[1] = &vs;
    device.shaders[0] = &ps;
    const D3D10DDI_HRESOURCE constants[] = {
        {&resources[CUBE_VIEW]}, {&resources[CUBE_PROJECTION]}, {&resources[CUBE_FRAME]},
    };
    osvgpu_vs_cbufs(h, 0, ARRAYSIZE(constants), constants);
    osvgpu_ps_cbufs(h, 2, 1, &constants[2]);
    resources[CUBE_TEXTURE].format = DXGI_FORMAT_R8G8B8A8_UNORM;
    resources[CUBE_TEXTURE].bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE;
    osvgpu_umd_srv srv;
    const D3D10DDI_HSHADERRESOURCEVIEW srv_handle = {&srv};
    const D3D10DDIARG_CREATESHADERRESOURCEVIEW srv_args = {
        .hDrvResource = {&resources[CUBE_TEXTURE]}, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = {.MipLevels = 1, .ArraySize = 1},
    };
    osvgpu_create_srv(h, &srv_args, srv_handle, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    osvgpu_set_resources(h, 0, 1, &srv_handle);
    osvgpu_umd_sampler sampler;
    const D3D10DDI_HSAMPLER sampler_handle = {&sampler};
    const D3D10_DDI_SAMPLER_DESC sampler_desc = {
        .Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D10_DDI_TEXTURE_ADDRESS_WRAP, .AddressV = D3D10_DDI_TEXTURE_ADDRESS_WRAP,
        .AddressW = D3D10_DDI_TEXTURE_ADDRESS_WRAP, .MaxLOD = FLT_MAX,
    };
    osvgpu_create_sampler(h, &sampler_desc, sampler_handle, (D3D10DDI_HRTSAMPLER){0});
    osvgpu_set_samplers(h, 0, 1, &sampler_handle);
    assert(device.last_error == S_OK);
    if (texture1d_fixture) {
        /* Use the tiled target directly so the submitted packet needs no
         * backing-copy translation before shared preparation. */
        rtv.resource = &resources[CUBE_TILED];
        resources[CUBE_VS].desc.width = OSVGPU_SHADER_HEADER_BYTES + vs.program.code_bytes;
        test_texture1d_callbacks(h, resources, srv_handle);
        return;
    }
    /* Until the draw the sampled texture is the CPU's: no lock is needed. The
     * draw itself, not the test, has to end that. */
    static BYTE texture_pages[16];
    device.direct_upload = TRUE;
    resources[CUBE_TEXTURE].pixels = texture_pages;
    assert(!resources[CUBE_TEXTURE].gpu_referenced &&
        osvgpu_cpu_owned(&resources[CUBE_TEXTURE]));
    osvgpu_draw_indexed(h, 36, 0, 0);
    assert(device.last_error == S_OK && color->gpu_copy_written && !device.render_pending);
    assert(resources[CUBE_TEXTURE].gpu_referenced &&
        !osvgpu_cpu_owned(&resources[CUBE_TEXTURE]));
    assert(resources[CUBE_VERTICES].gpu_referenced && resources[CUBE_INDICES].gpu_referenced &&
        resources[CUBE_VIEW].gpu_referenced && resources[CUBE_DEPTH].gpu_referenced);

    /* An empty t0 is legal: the same draw is submitted without a view. */
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    osvgpu_set_resources(h, 0, 1, &(D3D10DDI_HSHADERRESOURCEVIEW){0});
    assert(device.last_error == S_OK && !device.shader_resources[1][0]);
    cube_empty_t0 = TRUE;
    cube_empty_submits = 0;
    osvgpu_draw_indexed(h, 36, 0, 0);
    cube_empty_t0 = FALSE;
    assert(device.last_error == S_OK && cube_empty_submits == 1 && color->gpu_copy_written &&
        !device.render_pending);

    /* A pixel shader that samples a cube at t0 (card #293): with the slot
     * empty the same draw goes out. */
    ps.cube_mask[0] = 1;
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    cube_empty_t0 = TRUE;
    cube_empty_submits = 0;
    osvgpu_draw_indexed(h, 36, 0, 0);
    cube_empty_t0 = FALSE;
    assert(device.last_error == S_OK && cube_empty_submits == 1 && color->gpu_copy_written &&
        !device.render_pending);

    /* With a view in the cube slot the draw is dropped before RenderCb. */
    osvgpu_set_resources(h, 0, 1, &srv_handle);
    assert(device.last_error == S_OK && device.shader_resources[1][0] == &srv);
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    osvgpu_draw_indexed(h, 36, 0, 0);
    assert(FAILED(device.last_error) && !color->gpu_copy_written && !device.render_pending);
    assert(packet.draw.size == 0);
    device.last_error = S_OK;

    /* Only cube slots count: a cube at t127, empty, beside the 2D texture at
     * t0 leaves the first draw's packet as it was. A view at t127 drops it. */
    ps.cube_mask[0] = 0;
    ps.cube_mask[3] = ps.program.srv_mask[3] = 1u << 31;
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    osvgpu_draw_indexed(h, 36, 0, 0);
    assert(device.last_error == S_OK && color->gpu_copy_written && !device.render_pending &&
        packet.draw.size == sizeof(packet));
    device.shader_resources[1][127] = &srv;
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    osvgpu_draw_indexed(h, 36, 0, 0);
    assert(FAILED(device.last_error) && !color->gpu_copy_written && !device.render_pending);
    assert(packet.draw.size == 0);
    device.last_error = S_OK;
    device.shader_resources[1][127] = NULL;
    ps.cube_mask[3] = ps.program.srv_mask[3] = 0;

    /* Two cube slots, t0 and t127 (card #314): a view in either one alone drops
     * the draw, so the rule looks at every declared cube slot and one bound slot
     * is enough. With both empty the draw goes out. */
    ps.cube_mask[0] = 1;
    ps.cube_mask[3] = ps.program.srv_mask[3] = 1u << 31;
    for (UINT bound = 0; bound < 2; ++bound) {
        osvgpu_set_resources(h, 0, 1, bound == 0 ? &srv_handle :
            &(D3D10DDI_HSHADERRESOURCEVIEW){0});
        device.shader_resources[1][127] = bound == 1 ? &srv : NULL;
        assert(device.last_error == S_OK);
        memset(&packet, 0, sizeof(packet));
        color->gpu_copy_written = FALSE;
        osvgpu_draw_indexed(h, 36, 0, 0);
        assert(FAILED(device.last_error) && !color->gpu_copy_written && !device.render_pending);
        assert(packet.draw.size == 0);
        device.last_error = S_OK;
    }
    device.shader_resources[1][127] = NULL;
    assert(!device.shader_resources[1][0]);
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    cube_empty_t0 = TRUE;
    cube_empty_submits = 0;
    osvgpu_draw_indexed(h, 36, 0, 0);
    cube_empty_t0 = FALSE;
    assert(device.last_error == S_OK && cube_empty_submits == 1 && color->gpu_copy_written &&
        !device.render_pending);
    ps.cube_mask[0] = ps.cube_mask[3] = ps.program.srv_mask[3] = 0;

    /* A vertex-stage view at t0 says nothing about the pixel stage's cube. */
    osvgpu_set_resources(h, 0, 1, &(D3D10DDI_HSHADERRESOURCEVIEW){0});
    ps.cube_mask[0] = 1;
    device.shader_resources[0][0] = &srv;
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    cube_empty_t0 = TRUE;
    cube_empty_submits = 0;
    osvgpu_draw_indexed(h, 36, 0, 0);
    cube_empty_t0 = FALSE;
    assert(device.last_error == S_OK && cube_empty_submits == 1 && color->gpu_copy_written);
    device.shader_resources[0][0] = NULL;
    ps.cube_mask[0] = 0;

    /* A view of another device still rejects it before it reaches RenderCb. */
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    static osvgpu_umd_device other;
    osvgpu_umd_srv foreign = srv;
    foreign.device = &other;
    device.shader_resources[1][0] = &foreign;
    osvgpu_draw_indexed(h, 36, 0, 0);
    device.shader_resources[1][0] = NULL;
    assert(FAILED(device.last_error) && !color->gpu_copy_written && !device.render_pending);
    assert(packet.draw.size == 0);
    device.last_error = S_OK;
    puts("Tutorial07 indexed draw state, empty-t0 draw and foreign-view control passed");

    /* A bound FP16 cube with a miniport that stores them (card #360). An 8x8
     * cube of four mips, viewed from its second mip. */
    osvgpu_umd_adapter adapter = {0};
    adapter.adapter_info.size = sizeof(adapter.adapter_info);
    adapter.adapter_info.features = OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE;
    device.adapter = &adapter;
    struct osvgpu_mip_layout layout_of_cube;
    UINT cube_bytes = 0;
    assert(!osvgpu_color_array_layout_make(DXGI_FORMAT_R16G16B16A16_FLOAT, 8, 8, 4, 6,
        &layout_of_cube, &cube_bytes));
    osvgpu_umd_resource cube_resource = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device, .allocated = TRUE,
        .resident = TRUE, .allocation = 600 + CUBE_REFS,
        .bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE,
        .format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .desc = {.magic = OSVGPU_UMD_RESOURCE_MAGIC, .size = sizeof(osvgpu_umd_resource_desc),
            .version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION,
            .format = DXGI_FORMAT_R16G16B16A16_FLOAT,
            .flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
                (4u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT),
            .width = 8, .height = 8, .pitch = layout_of_cube.levels[0].row_bytes,
            .allocation_bytes = cube_bytes},
    };
    osvgpu_umd_srv cube_srv;
    const D3D10DDI_HSHADERRESOURCEVIEW cube_handle = {&cube_srv};
    const D3D10DDIARG_CREATESHADERRESOURCEVIEW cube_args = {
        .hDrvResource = {&cube_resource}, .Format = DXGI_FORMAT_R16G16B16A16_FLOAT,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURECUBE,
        .TexCube = {.MostDetailedMip = 1, .MipLevels = 3},
    };
    osvgpu_create_srv(h, &cube_args, cube_handle, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    assert(device.last_error == S_OK && cube_srv.resource == &cube_resource);
    ps.cube_mask[0] = 1;
    osvgpu_set_resources(h, 0, 1, &cube_handle);
    assert(device.last_error == S_OK && device.shader_resources[1][0] == &cube_srv);

    /* The draw goes out with the cube view, at t0 alone and at t0 and t127. */
    for (UINT both = 0; both < 2; ++both) {
        if (both) {
            ps.cube_mask[3] = ps.program.srv_mask[3] = 1u << 31;
            device.shader_resources[1][127] = &cube_srv;
        }
        memset(&packet, 0, sizeof(packet));
        color->gpu_copy_written = FALSE;
        cube_bound = &cube_resource;
        cube_bound_at_127 = both;
        cube_bound_submits = 0;
        osvgpu_draw_indexed(h, 36, 0, 0);
        cube_bound = NULL;
        assert(device.last_error == S_OK && cube_bound_submits == 1 &&
            color->gpu_copy_written && !device.render_pending);
        assert(cube_resource.gpu_referenced);
    }

    /* Dropped, with nothing submitted: what the view cannot say. */
    osvgpu_umd_srv long_range = cube_srv, plain_in_cube_slot = srv;
    long_range.mip_count = 4; /* mips 1 to 4 of four */
    /* The same pixel shader with a ps_5_0 version token behind it. */
    cube_bound_refused = TRUE;
    static union {
        osvgpu_umd_shader shader;
        unsigned char room[sizeof(osvgpu_umd_shader) + sizeof(uint32_t)];
    } shader_model_5;
    shader_model_5.shader = ps;
    shader_model_5.shader.dwords = 1;
    shader_model_5.shader.code[0] = 0x50u;
    for (UINT bad = 0; bad < 6; ++bad) {
        device.shaders[0] = &ps;
        ps.cube_mask[0] = 1;
        ps.cube_mask[3] = ps.program.srv_mask[3] = 0;
        device.shader_resources[1][127] = NULL;
        device.shader_resources[1][0] = &cube_srv;
        cube_resource.resource_min_lod = 0.0f;
        vs.cube_mask[0] = vs.program.srv_mask[0] = 0;
        device.shader_resources[0][0] = NULL;
        switch (bad) {
        case 0: /* a 2D view in a cube slot */
            device.shader_resources[1][0] = &plain_in_cube_slot;
            break;
        case 1: /* a cube in a slot the shader does not sample as one */
            ps.cube_mask[0] = 0;
            break;
        case 2: /* a minimum LOD above the view's first mip, with a ps_5_0
                   * shader, whose 2D views the driver would clamp */
            cube_resource.resource_min_lod = 1.5f;
            shader_model_5.shader.cube_mask[0] = 1;
            shader_model_5.shader.cube_mask[3] = shader_model_5.shader.program.srv_mask[3] = 0;
            device.shaders[0] = &shader_model_5.shader;
            break;
        case 3: /* a mip range the cube does not have */
            device.shader_resources[1][0] = &long_range;
            break;
        case 4: /* a second cube slot whose view is not a cube's */
            ps.cube_mask[3] = ps.program.srv_mask[3] = 1u << 31;
            device.shader_resources[1][127] = &plain_in_cube_slot;
            break;
        case 5: /* the vertex stage: the view is the pixel stage's alone */
            vs.cube_mask[0] = vs.program.srv_mask[0] = 1;
            device.shader_resources[0][0] = &cube_srv;
            break;
        }
        memset(&packet, 0, sizeof(packet));
        color->gpu_copy_written = FALSE;
        cube_bound = &cube_resource;
        cube_bound_submits = 0;
        osvgpu_draw_indexed(h, 36, 0, 0);
        cube_bound = NULL;
        if (!(FAILED(device.last_error) && !cube_bound_submits && !color->gpu_copy_written &&
              !device.render_pending && !packet.draw.size)) {
            printf("bound cube refusal %u: %08lx, %u submitted\n", bad,
                   (unsigned long)device.last_error, cube_bound_submits);
            assert(0);
        }
        device.last_error = S_OK;
    }
    vs.cube_mask[0] = vs.program.srv_mask[0] = 0;
    device.shader_resources[0][0] = NULL;
    device.shaders[0] = &ps;
    ps.cube_mask[0] = 1;
    ps.cube_mask[3] = ps.program.srv_mask[3] = 0;
    device.shader_resources[1][127] = NULL;
    cube_resource.resource_min_lod = 0.0f;

    /* The same cube with a miniport that does not store FP16 cubes: dropped. */
    device.shader_resources[1][0] = &cube_srv;
    adapter.adapter_info.features = 0;
    memset(&packet, 0, sizeof(packet));
    color->gpu_copy_written = FALSE;
    cube_bound = &cube_resource;
    cube_bound_submits = 0;
    osvgpu_draw_indexed(h, 36, 0, 0);
    cube_bound = NULL;
    assert(FAILED(device.last_error) && !cube_bound_submits && !color->gpu_copy_written &&
        !packet.draw.size);
    device.last_error = S_OK;
    cube_bound_refused = FALSE;
    device.shader_resources[1][0] = NULL;
    ps.cube_mask[0] = 0;
    osvgpu_destroy_srv(h, cube_handle);
    device.adapter = NULL;
    printf("Bound FP16 cube draws: the cube view at one and two pixel slots, six shapes and a "
           "miniport without the feature dropped, with FP16 cube storage %d passed\n",
           (int)OSVGPU_INTERNAL_FP16_CUBE_STORAGE);
}

#if OSVGPU_INTERNAL_GEOMETRY_DRAW
#include "test_umd_geometry.inc"
#endif

static unsigned table_presents;

static HRESULT APIENTRY table_present_cb(HANDLE device, DXGIDDICB_PRESENT *args)
{
    assert(device == (HANDLE)2 && args->hContext == (HANDLE)3);
    assert(args->hSrcAllocation == 501 && !args->hDstAllocation);
    assert(args->pDXGIContext == &table_presents);
    ++table_presents;
    return S_OK;
}

#if OSVGPU_EXPERIMENTAL_D3D10_1
static void test_d3d11_shared_slots(const D3D10_1DDI_DEVICEFUNCS *source,
    D3D10DDI_HDEVICE device)
{
    /* These checks target the non-PSGP WDK 11.0 build-2 table. */
    _Static_assert(D3D11_0_DDI_INTERFACE_VERSION == 0x000b000a, "11.0 interface");
    _Static_assert(D3D11_0_DDI_BUILD_VERSION == 2, "11.0 build");
    _Static_assert(sizeof(D3D11DDI_DEVICEFUNCS) == 150 * sizeof(void *), "11.0 table");
    _Static_assert(offsetof(D3D11DDI_DEVICEFUNCS, pfnRecycleCommandList) ==
        146 * sizeof(void *), "11.0 build-2 tail");
    D3D11DDI_DEVICEFUNCS table = {0};
    unsigned slots = 0;
#define OSVGPU_DDI_COMMON(slot, callback) \
    _Static_assert(__builtin_types_compatible_p(__typeof__(table.slot), \
        __typeof__(source->slot)), #slot " ABI"); \
    assert(source->slot); \
    table.slot = source->slot; \
    ++slots;
#define OSVGPU_DDI_10_1(slot, callback) OSVGPU_DDI_COMMON(slot, callback)
#define OSVGPU_DDI_QUALIFIED(slot, callback) \
    _Static_assert(__builtin_types_compatible_p(__typeof__(table.slot), \
        __typeof__(source->slot)), #slot " ABI"); \
    assert(!source->slot); \
    table.slot = source->slot;
#include "../src/um/osvgpu_umd_device_slots.inc"
#undef OSVGPU_DDI_QUALIFIED
#undef OSVGPU_DDI_10_1
#undef OSVGPU_DDI_COMMON
    assert(slots == 91 && !table.pfnResourceResolveSubresource);
    UINT support = 0;
    table.pfnCheckFormatSupport(device, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
    assert(support & D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE);
    assert(table.pfnCalcPrivateBlendStateSize(device, &(D3D10_1_DDI_BLEND_DESC){0}) ==
        sizeof(osvgpu_umd_blend));
    table.pfnDestroyDevice(device);
    printf("WDK 11.0 build-2 shared slots=%u; qualified resolve disabled\n", slots);
}
#endif

struct compute_prepare_fixture {
    osvgpu_umd_device *device;
    UINT submits;
    UINT flushes;
    int rotate;
    void *next_command;
    UINT next_command_size;
    D3DDDI_ALLOCATIONLIST *next_allocations;
    UINT next_allocation_count;
};

static HRESULT APIENTRY render_compute_prepare(HANDLE handle, D3DDDICB_RENDER *args)
{
    struct compute_prepare_fixture *fixture = handle;
    const osvgpu_umd_device *device = fixture->device;
    if (fixture->rotate && args->CommandLength == 1) {
        ++fixture->flushes;
        if (fixture->rotate == 4) return E_FAIL;
        args->pNewCommandBuffer = fixture->next_command;
        args->NewCommandBufferSize = fixture->next_command_size;
        args->pNewAllocationList = fixture->next_allocations;
        args->NewAllocationListSize = fixture->next_allocation_count;
        return S_OK;
    }
    const struct osvgpu_wddm_compute_prepare *packet = device->command_buffer;
    assert(args->CommandLength == sizeof(*packet) && args->NumAllocations == 2);
    assert(packet->magic == OSVGPU_WDDM_COMMAND_MAGIC &&
        packet->version == OSVGPU_WDDM_COMMAND_VERSION &&
        packet->size == sizeof(*packet) &&
        packet->operation == 20u &&
        packet->operation != 18u && packet->operation != 19u &&
        OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE == 20u &&
        OSVGPU_WDDM_COMMAND_COPY_BUFFER == 18u &&
        OSVGPU_WDDM_COMMAND_FILL_RECT == 19u);
    assert(packet->code_bytes == 16 && packet->gprs == 1 &&
        packet->storage_offset == 12 && packet->storage_min_bytes == 16 &&
        packet->first_element == 8 && packet->element_count == 4 &&
        packet->format == DXGI_FORMAT_R32_UINT);
    assert(packet->group_count[0] == 1 && packet->group_count[1] == 1 &&
        packet->group_count[2] == 1);
    assert(device->allocation_list[0].hAllocation == 101 &&
        !device->allocation_list[0].WriteOperation &&
        device->allocation_list[1].hAllocation == 202 &&
        device->allocation_list[1].WriteOperation);
    ++fixture->submits;
    return S_OK;
}

static void test_d3d11_compute_prepare_callbacks(void)
{
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC,
        .qualify_compute_prepare = TRUE, .context_created = TRUE,
        .context = (HANDLE)(ULONG_PTR)1};
    D3D11DDI_DEVICEFUNCS table;
    osvgpu_init_11_table(&table, &device);
    assert(table.pfnCsSetUnorderedAccessViews == osvgpu_cs_set_uav_11 &&
        table.pfnCsSetShader == osvgpu_cs_set_shader_11 &&
        table.pfnDispatch == osvgpu_cs_dispatch_11 &&
        table.pfnDispatchIndirect == osvgpu_cs_dispatch_indirect_11 &&
        !table.pfnCreateComputeShader);
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource code = {.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
        .device = &device, .allocated = TRUE, .allocation = 101,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 144, .allocation_bytes = 4096}};
    uint8_t mapped[64];
    memset(mapped, 0xa5, sizeof(mapped));
    osvgpu_umd_resource storage = {.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
        .device = &device, .allocated = TRUE, .allocation = 202,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = sizeof(mapped)},
        .bind_flags = D3D11_DDI_BIND_UNORDERED_ACCESS, .pixels = mapped};
    osvgpu_umd_uav view = {.device = &device, .resource = &storage,
        .format = DXGI_FORMAT_R32_UINT, .first_element = 8, .element_count = 4};
    device.uav_list = &view;
    uint32_t code_words[4] = {0};
    osvgpu_umd_compute_program shader = {.magic = OSVGPU_COMPUTE_PROGRAM_MAGIC,
        .device = &device, .code_resource = &code,
        .compute = {.program = {.size = sizeof(shader.compute.program),
            .abi = OSVGPU_COMPILER_ABI, .stage = OSVGPU_SHADER_COMPUTE,
            .sm = 89, .code = code_words, .code_bytes = 16, .gprs = 1,
            .cb_mask = 1}, .local_size = {1, 1, 1},
            .dispatch_groups = {1, 1, 1},
            .storage_offset = 12, .storage_min_bytes = 16}};
    struct osvgpu_wddm_compute_prepare packet = {0};
    D3DDDI_ALLOCATIONLIST allocations[2] = {{0}};
    struct compute_prepare_fixture fixture = {.device = &device};
    const D3DDDI_DEVICECALLBACKS callbacks = {.pfnRenderCb = render_compute_prepare,
        .pfnLockCb = lock_indirect, .pfnUnlockCb = unlock_indirect};
    device.command_buffer = &packet;
    device.command_buffer_size = sizeof(packet);
    device.allocation_list = allocations;
    device.allocation_list_size = 2;
    device.callbacks = &callbacks;
    device.runtime_device.handle = &fixture;
    const D3D11DDI_HUNORDEREDACCESSVIEW uav_handle = {&view};
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &uav_handle, NULL);
    table.pfnCsSetShader(handle, (D3D10DDI_HSHADER){&shader});
    assert(device.cs_uavs[0] == &view && device.cs_program == &shader);
    table.pfnCsSetUnorderedAccessViews(handle, 0, 0, NULL, NULL);
    table.pfnCsSetUnorderedAccessViews(handle, 1, 0, NULL, NULL);
    if (device.cs_uavs[0] != &view) {
        fputs("FAIL zero-view UAV update changed an existing binding\n", stderr);
        exit(91);
    }
    const D3D11DDI_HUNORDEREDACCESSVIEW null_uav_handle = {NULL};
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &null_uav_handle, NULL);
    assert(device.cs_uavs[0] == NULL);
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &uav_handle, NULL);
    assert(device.cs_uavs[0] == &view);
    /* A dispatch hands both allocations to the GPU, so the CPU may no longer
     * write the storage buffer without a lock. */
    device.direct_upload = TRUE;
    code.resident = storage.resident = TRUE;
    assert(osvgpu_cpu_owned(&storage));
    table.pfnDispatch(handle, 1, 1, 1);
    device.last_error = S_OK;
    table.pfnDispatch(handle, 0, 1, 1);
    table.pfnDispatch(handle, 1, 0, 1);
    table.pfnDispatch(handle, 1, 1, 0);
    assert(device.last_error == S_OK && fixture.submits == 1);
    assert(fixture.submits == 1 && !device.render_pending &&
        !device.pending_command_bytes && !device.pending_allocations);
    assert(code.gpu_referenced && storage.gpu_referenced && !osvgpu_cpu_owned(&storage));
    for (UINT i = 0; i < sizeof(mapped); ++i) assert(mapped[i] == 0xa5);
    UINT first_count = 0, later_count = 7;
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &uav_handle, &first_count);
    assert(device.cs_uavs[0] == &view);
    table.pfnDispatch(handle, 1, 1, 1);
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &uav_handle, &later_count);
    assert(device.cs_uavs[0] == &view);
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.submits == 3);
    shader.compute.program.code_bytes = 32;
    code.desc.width = 16;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.submits == 3 && device.last_error == E_INVALIDARG);
    code.desc.width = 144;
    code.desc.allocation_bytes = 16;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.submits == 3 && device.last_error == E_INVALIDARG);
    code.desc.allocation_bytes = 4096;
    shader.compute.program.code_bytes = 16;
    shader.compute.program.srv_mask[0] = 1;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.submits == 3 && device.last_error == E_INVALIDARG);
    shader.compute.program.srv_mask[0] = 0;
    view.element_count = 3;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.submits == 3 && device.last_error == E_INVALIDARG);
    view.element_count = 4;
    table.pfnDispatch(handle, 2, 1, 1);
    assert(fixture.submits == 3 && device.last_error == E_INVALIDARG);
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &null_uav_handle, NULL);
    assert(!device.cs_uavs[0]);
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.submits == 3 && device.last_error == E_INVALIDARG);
    /* A pending flush may rotate both buffers. The post-flush validation
     * must reject short backings without writing their guard bytes. */
    struct { unsigned char before; unsigned char bytes[sizeof(packet)]; unsigned char after; } rotated = {0};
    struct { unsigned char before; D3DDDI_ALLOCATIONLIST slots[2]; unsigned char after; } rotated_list = {0};
    rotated.before = rotated.after = rotated_list.before = rotated_list.after = 0xa5;
    memset(rotated.bytes, 0xa5, sizeof(rotated.bytes));
    memset(rotated_list.slots, 0xa5, sizeof(rotated_list.slots));
    table.pfnCsSetUnorderedAccessViews(handle, 0, 1, &uav_handle, NULL);
    fixture.rotate = 1;
    fixture.next_command = rotated.bytes;
    fixture.next_command_size = sizeof(packet) - 1;
    fixture.next_allocations = rotated_list.slots;
    fixture.next_allocation_count = 2;
    device.render_pending = TRUE;
    device.pending_command_bytes = device.pending_allocations = 1;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.flushes == 1 && fixture.submits == 3 &&
        device.last_error == E_INVALIDARG && !device.render_pending);
    for (UINT i = 0; i < sizeof(rotated.bytes); ++i) assert(rotated.bytes[i] == 0xa5);
    assert(rotated.before == 0xa5 && rotated.after == 0xa5);
    fixture.next_command_size = sizeof(packet);
    fixture.next_allocation_count = 1;
    device.command_buffer = &packet; device.command_buffer_size = sizeof(packet);
    device.allocation_list = allocations; device.allocation_list_size = 2;
    device.render_pending = TRUE;
    device.pending_command_bytes = device.pending_allocations = 1;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.flushes == 2 && fixture.submits == 3 &&
        device.last_error == E_INVALIDARG && !device.render_pending);
    for (UINT i = 0; i < sizeof(rotated_list.slots); ++i)
        assert(((unsigned char *)rotated_list.slots)[i] == 0xa5);
    assert(rotated_list.before == 0xa5 && rotated_list.after == 0xa5);
    fixture.next_allocation_count = 2;
    device.command_buffer = &packet; device.command_buffer_size = sizeof(packet);
    device.allocation_list = allocations; device.allocation_list_size = 2;
    device.render_pending = TRUE;
    device.pending_command_bytes = device.pending_allocations = 1;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.flushes == 3 && fixture.submits == 4 &&
        rotated.before == 0xa5 && rotated.after == 0xa5 &&
        rotated_list.before == 0xa5 && rotated_list.after == 0xa5);
    fixture.rotate = 4;
    device.command_buffer = &packet; device.command_buffer_size = sizeof(packet);
    device.allocation_list = allocations; device.allocation_list_size = 2;
    device.render_pending = TRUE;
    device.pending_command_bytes = device.pending_allocations = 1;
    table.pfnDispatch(handle, 1, 1, 1);
    assert(fixture.flushes == 4 && fixture.submits == 4 &&
        device.render_pending && device.pending_command_bytes == 1 &&
        device.pending_allocations == 1);
    device.render_pending = FALSE;
    device.pending_command_bytes = device.pending_allocations = 0;
    /* The argument pointer must name runtime storage, with a byte offset.
     * The private shadow intentionally contains different group counts. */
    const UINT shadow[4] = {0, 9, 9, 9};
    osvgpu_umd_resource argument_buffer = {.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
        .device = &device, .allocated = TRUE, .allocation = 112,
        .usage = D3D10_DDI_USAGE_DEFAULT, .misc_flags = D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = sizeof(shadow)},
        .pixels = (void *)shadow};
    const D3D10DDI_HRESOURCE argument_handle = {&argument_buffer};
    const UINT groups[3] = {1, 1, 1};
    memcpy(indirect_bytes + 4, groups, sizeof(groups));
    indirect_locks = indirect_unlocks = 0;
    device.last_error = S_OK;
    table.pfnDispatchIndirect(handle, argument_handle, 4);
    assert(device.last_error == S_OK && fixture.submits == 5 &&
        indirect_locks == 1 && indirect_unlocks == 1);
    memset(indirect_bytes + 4, 0, sizeof(groups));
    table.pfnDispatchIndirect(handle, argument_handle, 4);
    assert(device.last_error == S_OK && fixture.submits == 5 &&
        indirect_locks == 2 && indirect_unlocks == 2);
    table.pfnDispatchIndirect(handle, argument_handle, 8);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED && fixture.submits == 5 &&
        indirect_locks == 2 && indirect_unlocks == 2);
    indirect_locks = indirect_unlocks = 0;
    puts("PASS opt-in typed compute bind/packet callbacks; mapped bytes unchanged offline");
}

static void test_d3d11_constructed_table(void)
{
    struct { unsigned char before[32]; D3D11DDI_DEVICEFUNCS funcs;
        unsigned char after[32]; } guarded;
    osvgpu_umd_device device = {0}, other = {0};
    D3D10DDI_HDEVICE handle = {&device}, wrong = {&other};
    memset(&guarded, 0xa5, sizeof(guarded));
    device.magic = other.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    osvgpu_init_11_table(&guarded.funcs, &device);
    for (size_t i = 0; i < sizeof(guarded.before); ++i)
        assert(guarded.before[i] == 0xa5 && guarded.after[i] == 0xa5);
    assert(guarded.funcs.pfnRelocateDeviceFuncs == osvgpu_relocate_11);
    assert(guarded.funcs.pfnCalcPrivateResourceSize == osvgpu_calc_private_resource_size_11);
    assert(guarded.funcs.pfnCreateResource == osvgpu_create_resource_11);
    assert(guarded.funcs.pfnCalcPrivateShaderResourceViewSize == osvgpu_calc_srv_11);
    assert(guarded.funcs.pfnCreateShaderResourceView == osvgpu_create_srv_11);
    assert(guarded.funcs.pfnCalcPrivateDepthStencilViewSize == osvgpu_calc_dsv_11);
    assert(guarded.funcs.pfnCreateDepthStencilView == osvgpu_create_dsv_11);
    assert(guarded.funcs.pfnSetRenderTargets == osvgpu_set_render_targets_11);
    assert(guarded.funcs.pfnSetResourceMinLOD == osvgpu_set_resource_min_lod);
    assert(guarded.funcs.pfnDrawInstancedIndirect == osvgpu_draw_instanced_indirect);
    assert(guarded.funcs.pfnDrawIndexedInstancedIndirect == osvgpu_draw_indexed_instanced_indirect);
    assert(!guarded.funcs.pfnDispatch);
    assert(guarded.funcs.pfnCalcPrivateUnorderedAccessViewSize == osvgpu_calc_uav_11);
    assert(guarded.funcs.pfnCreateUnorderedAccessView == osvgpu_create_uav_11);
    assert(guarded.funcs.pfnDestroyUnorderedAccessView == osvgpu_destroy_uav_11);
    assert(guarded.funcs.pfnClearUnorderedAccessViewUint == osvgpu_clear_uav_uint_11);
    assert(guarded.funcs.pfnClearUnorderedAccessViewFloat == osvgpu_clear_uav_float_11);
    size_t installed = 0;
    uintptr_t slots[150];
    _Static_assert(sizeof(slots) == sizeof(guarded.funcs), "slot extent");
    memcpy(slots, &guarded.funcs, sizeof(slots));
    for (size_t i = 0; i < 150; ++i) installed += slots[i] != 0;
    assert(installed == 106 + (OSVGPU_INTERNAL_STREAM_OUTPUT ? 3 : 0));
    for (size_t i = 146; i < 150; ++i) assert(slots[i] == 0);
    printf("Constructed 11.0 table: %zu/150 callbacks; build-2 recycle tail empty\n", installed);
    UINT support = 0;
    guarded.funcs.pfnCheckFormatSupport(handle, DXGI_FORMAT_R8G8B8A8_UNORM, &support);
    assert(support & D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE);
    assert(guarded.funcs.pfnCalcPrivateBlendStateSize(handle,
        &(D3D10_1_DDI_BLEND_DESC){0}) == sizeof(osvgpu_umd_blend));
    guarded.funcs.pfnRelocateDeviceFuncs(handle, &guarded.funcs);
    assert(device.device_functions == (D3D10DDI_DEVICEFUNCS *)&guarded.funcs);
    device.device_functions = NULL;
    guarded.funcs.pfnRelocateDeviceFuncs(wrong, &guarded.funcs);
    assert(device.device_functions == NULL);
    guarded.funcs.pfnRelocateDeviceFuncs(handle, NULL);
    assert(device.device_functions == NULL);
    puts("PASS constructed D3D11 table bounds, typed slots, callbacks and relocation");
}

static void test_so_shader_declarations(void)
{
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    const D3D10DDI_HDEVICE handle = {&device};
    const UINT code[] = {0x00020040, 5, 0x0100185d, 0x0100285c, 0x0100003e};
    D3D10DDIARG_SIGNATURE_ENTRY output = {
        .SystemValue = D3D10_SB_NAME_POSITION, .Register = 0, .Mask = 15};
    const D3D10DDIARG_STAGE_IO_SIGNATURES io = {
        .pOutputSignature = &output, .NumOutputSignatureEntries = 1};
    D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entry = {0, 0, 15};
    D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT desc = {
        .pShaderCode = code, .pOutputStreamDecl = &entry,
        .NumEntries = 1, .StreamOutputStrideInBytes = 16};
    PFND3D10DDI_CALCPRIVATEGEOMETRYSHADERWITHSTREAMOUTPUT size10 = osvgpu_calc_gs_so_10;
    PFND3D10DDI_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT create10 = osvgpu_create_gs_so_10;
    const SIZE_T bytes = size10(handle, &desc, &io);
    assert(bytes == sizeof(osvgpu_umd_shader) + sizeof(code) + sizeof(output));
    entry.RegisterMask = 0;
    assert(size10(handle, &desc, &io) == (SIZE_T)-1);
    create10(handle, &desc, (D3D10DDI_HSHADER){0}, (D3D10DDI_HRTSHADER){0}, &io);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED);
    entry.RegisterMask = 15;
    desc.StreamOutputStrideInBytes = 12;
    assert(size10(handle, &desc, &io) == (SIZE_T)-1);
    desc.StreamOutputStrideInBytes = 16;
    entry.RegisterIndex = 1;
    assert(size10(handle, &desc, &io) == (SIZE_T)-1);
    entry.RegisterIndex = 0;
    entry.OutputSlot = 4;
    assert(size10(handle, &desc, &io) == (SIZE_T)-1);
    entry.OutputSlot = 0;

    UINT stride = 16;
    D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entry11 = {0, 0, 0, 15};
    D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT desc11 = {
        .pShaderCode = code, .pOutputStreamDecl = &entry11, .NumEntries = 1,
        .BufferStridesInBytes = &stride, .NumStrides = 1, .RasterizedStream = 0};
    PFND3D11DDI_CALCPRIVATEGEOMETRYSHADERWITHSTREAMOUTPUT size11 = osvgpu_calc_gs_so_11;
    PFND3D11DDI_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT create11 = osvgpu_create_gs_so_11;
    assert(size11(handle, &desc11, &io) == bytes);
    entry11.Stream = 1;
    assert(size11(handle, &desc11, &io) == (SIZE_T)-1);
    create11(handle, &desc11, (D3D10DDI_HSHADER){0}, (D3D10DDI_HRTSHADER){0}, &io);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED);
    entry11.Stream = 0;
    desc11.NumStrides = 5;
    assert(size11(handle, &desc11, &io) == (SIZE_T)-1);
    D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY two[] = {{0,0,0,7},{0,0,1,15}};
    desc11.pOutputStreamDecl = two;
    desc11.NumEntries = 2;
    desc11.NumStrides = 1;
    stride = 28;
    assert(size11(handle, &desc11, &io) == OSVGPU_REFUSED_SIZE);
    create11(handle,&desc11,(D3D10DDI_HSHADER){0},(D3D10DDI_HRTSHADER){0},&io);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED);
    puts("typed SO declaration validation: 10.x and 11.0 callbacks passed");
}

/* A default-profile capture with no raster target. The bytes come through
 * the ordinary resource-copy path and drive the subsequent DrawAuto count. */
static void test_default_stream_capture(void)
{
    static const UINT vs_code[] = {0x10040,15,0x0300005f,0x001010f2,0,
        0x04000067,0x001020f2,0,1,0x05000036,0x001020f2,0,0x00101e46,0,0x0100003e};
    static const UINT gs_code[] = {0x20040,37,0x05000061,0x002010f2,3,0,1,
        0x0100185d,0x0100285c,0x04000067,0x001020f2,0,1,0x0200005e,3,
        0x06000036,0x001020f2,0,0x00201e46,0,0,0x01000013,
        0x06000036,0x001020f2,0,0x00201e46,1,0,0x01000013,
        0x06000036,0x001020f2,0,0x00201e46,2,0,0x01000013,0x0100003e};
    osvgpu_umd_device d={.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC,.direct_upload=TRUE,
        .topology=D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST, .sample_mask=UINT_MAX};
    osvgpu_umd_shader *vs=calloc(1,sizeof(*vs)+sizeof(vs_code));
    osvgpu_umd_shader *gs=calloc(1,sizeof(*gs)+sizeof(gs_code));
    assert(vs && gs);
    memcpy(vs->code,vs_code,sizeof(vs_code)); vs->dwords=ARRAYSIZE(vs_code);
    memcpy(gs->code,gs_code,sizeof(gs_code)); gs->dwords=ARRAYSIZE(gs_code);
    gs->so_count=1; gs->so_stride[0]=16; gs->so_entries[0].RegisterMask=15;
    gs->stage=OSVGPU_SHADER_GEOMETRY;
    d.shaders[OSVGPU_SHADER_VERTEX]=vs; d.shaders[OSVGPU_SHADER_GEOMETRY]=gs;
    osvgpu_umd_layout layout={.count=1};
    layout.elements[0].Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
    d.input_layout=&layout;
    UINT input[12],out[12]={0};
    for (UINT i=0;i<12;i++) input[i]=i+1;
    osvgpu_umd_resource src={.device=&d,.allocation=1,.allocated=TRUE,.pixels=input};
    src.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;
    src.desc.width=src.desc.pitch=src.desc.allocation_bytes=sizeof(input);
    src.desc.height=1;
    osvgpu_umd_resource dst=src;
    dst.allocation=2; dst.pixels=out;
    d.vertex_buffers[0]=&src; d.vertex_strides[0]=16; d.stream_outputs[0]=&dst;
    osvgpu_umd_event_query stats={.owner=&d,.type=D3D10DDI_QUERY_STREAMOUTPUTSTATS};
    d.active_queries=&stats;
    assert(osvgpu_build_draw_internal(&d,3,0,FALSE,0,1,0)==S_OK);
    assert(!memcmp(input,out,sizeof(out)) && dst.so_vertices==3);
    osvgpu_umd_event_query pred={.owner=&d,.type=D3D10DDI_QUERY_STREAMOVERFLOWPREDICATE,.next=&stats};
    d.active_queries=&pred;
    assert(osvgpu_build_draw_internal(&d,3,0,FALSE,0,1,0)==S_OK);
    assert(dst.so_vertices==3 && pred.samples==1);
    assert(stats.primitives.NumPrimitivesWritten==1 && stats.primitives.PrimitivesStorageNeeded==2);
    free(gs); free(vs);
}

static unsigned resource11_allocs, resource11_frees, resource11_errors;
static HRESULT resource11_allocate_result, resource11_error;

static HRESULT APIENTRY allocate_resource11(HANDLE handle, D3DDDICB_ALLOCATE *allocate)
{
    assert(handle == (HANDLE)2 && allocate->hResource == (HANDLE)21);
    assert(allocate->NumAllocations == 1);
    D3DDDI_ALLOCATIONINFO2 *info = allocate->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(!info->Flags.Primary && info->PrivateDriverDataSize == sizeof(*desc));
    assert(info->pSystemMem && desc->user_address == (ULONG_PTR)info->pSystemMem);
    ++resource11_allocs;
    if (FAILED(resource11_allocate_result))
        return resource11_allocate_result;
    info->hAllocation = 602;
    allocate->hKMResource = 601;
    return S_OK;
}

static HRESULT APIENTRY free_resource11(HANDLE handle, const D3DDDICB_DEALLOCATE *deallocate)
{
    assert(handle == (HANDLE)2 && deallocate->hResource == (HANDLE)21);
    ++resource11_frees;
    return S_OK;
}

static void APIENTRY error_resource11(D3D10DDI_HRTCORELAYER core, HRESULT status)
{
    (void)core;
    ++resource11_errors;
    resource11_error = status;
}

/* The model keeps one runtime allocation (602) and the buffer's further
 * backings (700 up). The GPU is a count of submissions: an event queued on the
 * context is set once that many have completed. */
#define DISCARD_BACKINGS 64u
#define DISCARD_SIGNALS 128u
static struct discard_backing {
    void *memory;
    BOOL live, resident;
} discard_backings[DISCARD_BACKINGS];
static struct discard_signal {
    HANDLE event;
    UINT sequence;
} discard_signals_pending[DISCARD_SIGNALS];
static UINT discard_pending_signals, discard_submitted, discard_completed;
static osvgpu_umd_resource *discard_buffer;
static BOOL discard_null_data;
static HRESULT discard_render_result, discard_lock_result, discard_unlock_result;
static HRESULT discard_internal_result, discard_signal_result;
/* One byte the stand-in GPU writes once it has completed `sequence`
 * submissions, so only after a wait for them; and whether a lock may be a CPU
 * copy's, which reads or writes (test_umd_upload_ring.inc, card #334). */
static struct { BYTE *at; BYTE value; UINT sequence; } discard_gpu_write;
static BOOL discard_copy_locks;
static UINT discard_renders, discard_locks, discard_unlocks, discard_signals;
static UINT discard_internal_allocs, discard_internal_frees;

static struct discard_backing *discard_slot(D3DKMT_HANDLE handle)
{
    const UINT index = handle == 602 ? 0u : handle - 699u;
    assert(index < DISCARD_BACKINGS);
    return &discard_backings[index];
}

static void discard_gpu_run(UINT sequence)
{
    if (sequence > discard_completed) discard_completed = sequence;
    if (discard_gpu_write.at && discard_gpu_write.sequence <= discard_completed) {
        *discard_gpu_write.at = discard_gpu_write.value;
        discard_gpu_write.at = NULL;
    }
    UINT kept = 0;
    for (UINT i = 0; i < discard_pending_signals; ++i) {
        if (discard_signals_pending[i].sequence <= discard_completed)
            SetEvent(discard_signals_pending[i].event);
        else
            discard_signals_pending[kept++] = discard_signals_pending[i];
    }
    discard_pending_signals = kept;
}

/* A submitted draw that reads the buffer's current backing. */
static void discard_draw(osvgpu_umd_resource *resource)
{
    assert(osvgpu_make_resource_resident(resource) == S_OK);
    ++discard_submitted;
    ++resource->device->submitted_serial;
}

static DWORD WINAPI discard_complete_later(void *sequence)
{
    Sleep(100);
    discard_gpu_run((UINT)(UINT_PTR)sequence);
    return 0;
}

static HRESULT APIENTRY signal_discard(HANDLE device,
    const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *signal)
{
    assert(device == (HANDLE)2 && signal->hContext == (HANDLE)3);
    assert(signal->Flags.EnqueueCpuEvent && signal->CpuEventHandle && !signal->ObjectCount);
    assert(WaitForSingleObject(signal->CpuEventHandle, 0) == WAIT_TIMEOUT);
    ++discard_signals;
    if (FAILED(discard_signal_result)) return discard_signal_result;
    if (discard_submitted <= discard_completed) {
        SetEvent(signal->CpuEventHandle);
    } else {
        assert(discard_pending_signals < DISCARD_SIGNALS);
        discard_signals_pending[discard_pending_signals++] =
            (struct discard_signal){signal->CpuEventHandle, discard_submitted};
    }
    return S_OK;
}

static HRESULT APIENTRY allocate_discard(HANDLE device, D3DDDICB_ALLOCATE *allocate)
{
    D3DDDI_ALLOCATIONINFO2 *info = allocate->pAllocationInfo2;
    if (allocate->hResource) {
        const HRESULT status = allocate_resource11(device, allocate);
        if (SUCCEEDED(status))
            discard_backings[0] = (struct discard_backing){ .memory = (void *)info->pSystemMem, .live = TRUE };
        return status;
    }
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(device == (HANDLE)2 && allocate->NumAllocations == 1);
    assert(info->PrivateDriverDataSize == sizeof(*desc) && !info->Flags.Primary);
    assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && !desc->gpu_virtual_address);
    assert(info->pSystemMem && desc->user_address == (ULONG_PTR)info->pSystemMem);
    if (FAILED(discard_internal_result))
        return discard_internal_result;
    info->hAllocation = 700 + discard_internal_allocs++;
    struct discard_backing *backing = discard_slot(info->hAllocation);
    assert(!backing->live);
    *backing = (struct discard_backing){ .memory = (void *)info->pSystemMem, .live = TRUE };
    return S_OK;
}

static HRESULT APIENTRY free_discard(HANDLE device, const D3DDDICB_DEALLOCATE *deallocate)
{
    if (deallocate->hResource) {
        discard_backings[0].live = FALSE;
        discard_backings[0].resident = FALSE;
        return free_resource11(device, deallocate);
    }
    assert(device == (HANDLE)2 && deallocate->NumAllocations == 1);
    struct discard_backing *backing = discard_slot(*deallocate->HandleList);
    assert(*deallocate->HandleList >= 700 && backing->live);
    backing->resident = FALSE;
    backing->live = FALSE;
    ++discard_internal_frees;
    return S_OK;
}

static HRESULT APIENTRY resident_discard(HANDLE device, D3DDDI_MAKERESIDENT *args)
{
    assert(device == (HANDLE)2 && args->NumAllocations == 1);
    struct discard_backing *backing = discard_slot(*args->AllocationList);
    assert(backing->live && !backing->resident);
    backing->resident = TRUE;
    return S_OK;
}

static HRESULT APIENTRY evict_discard(HANDLE device, D3DDDICB_EVICT *args)
{
    (void)device;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

static HRESULT APIENTRY render_discard(HANDLE device, D3DDDICB_RENDER *render)
{
    assert(device == (HANDLE)2 && render->hContext == (HANDLE)3);
    assert(render->NumAllocations == 1 && render->CommandLength == sizeof(UINT));
    ++discard_renders;
    if (SUCCEEDED(discard_render_result))
        ++discard_submitted;
    return discard_render_result;
}

/* Like the adapter, the blocking lock finishes all submitted work first. */
static HRESULT APIENTRY lock_discard(HANDLE device, D3DDDICB_LOCK *lock)
{
    assert(device == (HANDLE)2);
    struct discard_backing *backing = discard_slot(lock->hAllocation);
    assert(backing->live);
    assert(lock->Flags.LockEntire);
    assert(discard_copy_locks ? !!lock->Flags.WriteOnly != !!lock->Flags.ReadOnly :
        lock->Flags.WriteOnly && !lock->Flags.ReadOnly);
    assert(!lock->Flags.Discard && !lock->Flags.IgnoreSync && !lock->Flags.IgnoreReadSync);
    assert(!lock->Flags.NoExistingReference && !lock->Flags.DonotWait);
    ++discard_locks;
    if (FAILED(discard_lock_result))
        return discard_lock_result;
    discard_gpu_run(discard_submitted);
    if (!discard_null_data)
        lock->pData = backing->memory;
    return S_OK;
}

static HRESULT APIENTRY unlock_discard(HANDLE device, const D3DDDICB_UNLOCK *unlock)
{
    /* A CPU copy releases what it locked in one call, up to both sides. */
    assert(device == (HANDLE)2 && (unlock->NumAllocations == 1 ||
        (discard_copy_locks && unlock->NumAllocations == 2)));
    for (UINT i = 0; i < unlock->NumAllocations; ++i)
        assert(discard_slot(unlock->phAllocations[i])->live);
    assert(resource11_frees == 0);
    ++discard_unlocks;
    return discard_unlock_result;
}

static void APIENTRY error_discard(D3D10DDI_HRTCORELAYER core, HRESULT status)
{
    assert(core.handle == &discard_buffer);
    error_resource11(core, status);
}

static void discard_reset(void)
{
    discard_gpu_run(discard_submitted); /* Leaves no event unset. */
    memset(discard_backings, 0, sizeof(discard_backings));
    discard_renders = discard_locks = discard_unlocks = discard_signals = 0;
    discard_internal_allocs = discard_internal_frees = 0;
    discard_pending_signals = discard_submitted = discard_completed = 0;
    discard_null_data = FALSE;
    discard_lock_result = discard_unlock_result = discard_render_result = S_OK;
    discard_gpu_write.at = NULL;
    discard_copy_locks = FALSE;
    discard_internal_result = discard_signal_result = S_OK;
    resource11_allocs = resource11_frees = 0;
}

static void discard_expect_released(void)
{
    assert(resource11_frees == 1 && discard_internal_frees == discard_internal_allocs);
    for (UINT i = 0; i < DISCARD_BACKINGS; ++i)
        assert(!discard_backings[i].live);
}

#include "test_umd_retire.inc"
#include "test_umd_upload_ring.inc"

static void test_dynamic_discard(D3D10DDI_HADAPTER adapter,
    PFND3D10DDI_CREATEDEVICE create_device, D3D10DDIARG_CREATEDEVICE create, BOOL use_10_1)
{
    D3DDDI_DEVICECALLBACKS callbacks = *create.pKTCallbacks;
    callbacks.pfnAllocateCb = allocate_discard;
    callbacks.pfnDeallocateCb = free_discard;
    callbacks.pfnMakeResidentCb = resident_discard;
    callbacks.pfnEvictCb = evict_discard;
    callbacks.pfnDeallocate2Cb = free2_discard;
    callbacks.pfnRenderCb = render_discard;
    callbacks.pfnSignalSynchronizationObject2Cb = signal_discard;
    callbacks.pfnLockCb = lock_discard;
    callbacks.pfnUnlockCb = unlock_discard;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_discard};
    create.pKTCallbacks = &callbacks;
    create.DXGIBaseDDI = (DXGI_DDI_BASE_ARGS){0};
    create.pUMCallbacks = &core;
    create.hRTCoreLayer.handle = &discard_buffer;
    assert(create_device(adapter, &create) == S_OK);

    D3D10DDI_HDEVICE handle = create.hDrvDevice;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    PFND3D10DDI_RESOURCEMAP map = use_10_1 ? create.p10_1DeviceFuncs->pfnDynamicResourceMapDiscard :
        create.pDeviceFuncs->pfnDynamicResourceMapDiscard;
    PFND3D10DDI_RESOURCEUNMAP unmap = use_10_1 ? create.p10_1DeviceFuncs->pfnDynamicResourceUnmap :
        create.pDeviceFuncs->pfnDynamicResourceUnmap;
    PFND3D10DDI_RESOURCEMAP no_overwrite = use_10_1 ?
        create.p10_1DeviceFuncs->pfnDynamicIABufferMapNoOverwrite :
        create.pDeviceFuncs->pfnDynamicIABufferMapNoOverwrite;
    PFND3D10DDI_RESOURCEUNMAP plain_unmap = use_10_1 ?
        create.p10_1DeviceFuncs->pfnDynamicIABufferUnmap :
        create.pDeviceFuncs->pfnDynamicIABufferUnmap;
    PFND3D10DDI_RESOURCEUPDATESUBRESOURCEUP update = use_10_1 ?
        create.p10_1DeviceFuncs->pfnResourceUpdateSubresourceUP :
        create.pDeviceFuncs->pfnResourceUpdateSubresourceUP;
    PFND3D10DDI_DESTROYRESOURCE destroy = use_10_1 ? create.p10_1DeviceFuncs->pfnDestroyResource :
        create.pDeviceFuncs->pfnDestroyResource;
    assert(device && map && unmap && no_overwrite && plain_unmap && update && destroy);
    D3D11DDI_DEVICEFUNCS resource_table = {0};
    osvgpu_set_resource_callbacks_11(&resource_table);
    D3D10DDI_MIPINFO mip = {64, 1, 1, 64, 1, 1};
    D3D11DDIARG_CREATERESOURCE desc = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .Usage = D3D10_DDI_USAGE_DYNAMIC, .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE,
        .MapFlags = D3D10_DDI_CPU_ACCESS_WRITE, .MipLevels = 1, .ArraySize = 1,
        .SampleDesc = {1, 0},
    };
    osvgpu_umd_resource resource;
    const D3D10DDI_HRESOURCE buffer = {&resource};
    resource11_errors = 0;
    resource11_allocate_result = S_OK;

    D3D10DDI_MIPINFO indirect_mip = {64, 1, 1, 64, 1, 1};
    D3D11DDIARG_CREATERESOURCE indirect_desc = {
        .pMipInfoList = &indirect_mip, .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .Format = DXGI_FORMAT_UNKNOWN,
        .MiscFlags = D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS,
        .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
    };
    assert(resource_table.pfnCalcPrivateResourceSize(handle, &indirect_desc) == sizeof(osvgpu_umd_resource));
    indirect_desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    assert(resource_table.pfnCalcPrivateResourceSize(handle, &indirect_desc) == (SIZE_T)-1);
    indirect_desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    indirect_desc.MiscFlags |= D3D10_DDI_RESOURCE_MISC_SHARED;
    assert(resource_table.pfnCalcPrivateResourceSize(handle, &indirect_desc) == (SIZE_T)-1);
    indirect_desc.MiscFlags = D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    indirect_desc.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    assert(resource_table.pfnCalcPrivateResourceSize(handle, &indirect_desc) == (SIZE_T)-1);

    discard_reset();
    discard_buffer = &resource;
    assert(resource_table.pfnCalcPrivateResourceSize(handle, &desc) == sizeof(resource));
    resource_table.pfnCreateResource(handle, &desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    assert(resource11_allocs == 1 && resource11_errors == 0 && resource.allocation == 602);
    void *const original = resource.pixels;
    *(BYTE *)original = 0x4a;
    D3D10DDI_MAPPED_SUBRESOURCE mapped = {resource.pixels, 1, 1};
    map(handle, buffer, 1, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(!mapped.pData && !mapped.RowPitch && !mapped.DepthPitch && discard_locks == 0);
    assert(resource11_errors == 1 && resource11_error == D3DDDIERR_DEVICEREMOVED);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_NOOVERWRITE, 0, &mapped);
    assert(!mapped.pData && resource11_errors == 2 && discard_locks == 0);

    /* A backing the GPU was never given is overwritten where it is, with no
     * runtime call at all. */
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(mapped.pData == original && resource.allocation == 602 &&
        !discard_locks && !discard_signals && !discard_internal_allocs);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(!mapped.pData && resource.mapped);
    unmap(handle, buffer, 0);
    assert(!discard_unlocks && !resource.mapped);

    /* A failed submission stops the map. */
    discard_draw(&resource);
    device->allocation_list[0].hAllocation = resource.allocation;
    device->pending_command_bytes = sizeof(UINT);
    device->pending_allocations = 1;
    device->render_pending = TRUE;
    discard_render_result = E_FAIL;
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(!mapped.pData && resource11_error == D3DDDIERR_DEVICEREMOVED);
    assert(discard_renders == 1 && !discard_signals && device->render_pending);

    /* No-overwrite neither submits that work nor waits for the GPU. */
    no_overwrite(handle, buffer, 0, D3D10_DDI_MAP_WRITE_NOOVERWRITE, 0, &mapped);
    assert(mapped.pData == original && resource.allocation == 602);
    assert(discard_renders == 1 && !discard_locks && !discard_signals &&
        device->render_pending && discard_completed < discard_submitted);
    plain_unmap(handle, buffer, 0);
    assert(!resource.mapped && !discard_unlocks);

    /* Discard of a busy buffer takes a new backing, even without waiting. The
     * submitted work keeps the bytes it was recorded with. */
    discard_render_result = S_OK;
    const UINT errors_before = resource11_errors;
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
    assert(discard_renders == 2 && !device->render_pending);
    assert(resource11_errors == errors_before && discard_signals == 1 && !discard_locks);
    assert(resource.allocation == 700 && discard_internal_allocs == 1 &&
        mapped.pData == resource.pixels && mapped.pData != original &&
        resource.desc.user_address == (ULONG_PTR)resource.pixels &&
        mapped.RowPitch == resource.desc.pitch &&
        mapped.DepthPitch == resource.desc.allocation_bytes && resource.resident);
    *(BYTE *)mapped.pData = 0x73;
    unmap(handle, buffer, 0);
    assert(*(BYTE *)original == 0x4a && !discard_unlocks);

    /* Discarding again before a draw reads it changes nothing. */
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(resource.allocation == 700 && discard_signals == 1);
    unmap(handle, buffer, 0);

    /* The runtime's allocation is reused once its event is set. */
    discard_draw(&resource);
    discard_gpu_run(discard_submitted);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(resource.allocation == 602 && mapped.pData == original &&
        discard_internal_allocs == 1 && discard_signals == 2);
    unmap(handle, buffer, 0);

    /* The set grows while every backing is busy, up to its limit. Backing 700
     * is idle, so it is taken first. */
    for (UINT i = 0; i < OSVGPU_RENAME_MAX_BACKINGS - 1u; ++i) {
        discard_draw(&resource);
        map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD,
            D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
        assert(mapped.pData == resource.pixels);
        unmap(handle, buffer, 0);
    }
    assert(discard_internal_allocs == OSVGPU_RENAME_MAX_BACKINGS - 1u);
    discard_draw(&resource);
    const D3DKMT_HANDLE newest = resource.allocation;
    const D3DKMT_HANDLE oldest = resource.rename->spare[0].allocation;
    const UINT oldest_done = discard_signals_pending[0].sequence;
    const UINT signals_at_limit = discard_signals;
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
    assert(!mapped.pData && !resource.mapped && resource.allocation == newest &&
        resource11_error == DXGI_DDI_ERR_WASSTILLDRAWING &&
        discard_signals == signals_at_limit);
    /* At the limit a waiting map waits for the oldest backing only. */
    HANDLE gpu = CreateThread(NULL, 0, discard_complete_later,
        (void *)(UINT_PTR)oldest_done, 0, NULL);
    assert(gpu);
    const ULONGLONG waited_from = GetTickCount64();
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(GetTickCount64() - waited_from >= 50 && mapped.pData &&
        resource.allocation == oldest && discard_completed == oldest_done &&
        discard_internal_allocs == OSVGPU_RENAME_MAX_BACKINGS - 1u && !discard_locks);
    assert(WaitForSingleObject(gpu, INFINITE) == WAIT_OBJECT_0 && CloseHandle(gpu));
    /* Destroying a mapped buffer owes the runtime no unlock. */
    destroy(handle, buffer);
    assert(!discard_unlocks);
    discard_expect_released();

    /* A backing that cannot be created leaves one that is waited for. */
    discard_reset();
    resource_table.pfnCreateResource(handle, &desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    discard_internal_result = E_OUTOFMEMORY;
    discard_draw(&resource);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
    assert(!mapped.pData && resource11_error == DXGI_DDI_ERR_WASSTILLDRAWING);
    discard_internal_result = S_OK;
    gpu = CreateThread(NULL, 0, discard_complete_later,
        (void *)(UINT_PTR)discard_submitted, 0, NULL);
    assert(gpu);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(mapped.pData == resource.pixels && resource.allocation == 602 &&
        discard_completed == discard_submitted && !discard_internal_allocs && !discard_locks);
    assert(WaitForSingleObject(gpu, INFINITE) == WAIT_OBJECT_0 && CloseHandle(gpu));
    unmap(handle, buffer, 0);
    destroy(handle, buffer);
    discard_expect_released();

    /* With no event to queue, the blocking lock is the wait. The backing made
     * for the rename is not kept. */
    discard_reset();
    resource_table.pfnCreateResource(handle, &desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    discard_signal_result = E_FAIL;
    discard_draw(&resource);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(mapped.pData == resource.pixels && resource.allocation == 602 &&
        discard_locks == 1 && discard_unlocks == 1 &&
        discard_completed == discard_submitted &&
        discard_internal_allocs == 1 && discard_internal_frees == 1);
    unmap(handle, buffer, 0);
    destroy(handle, buffer);
    discard_expect_released();

    /* A buffer that cannot be renamed keeps the runtime lock. A success with no
     * pointer still owes an unlock, even if cleanup fails. */
    discard_reset();
    resource_table.pfnCreateResource(handle, &desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    resource.gpu_copy_written = TRUE;
    discard_null_data = TRUE;
    discard_unlock_result = E_FAIL;
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(!mapped.pData && discard_locks == 1 && discard_unlocks == 1 &&
        resource11_error == D3DDDIERR_DEVICEREMOVED);
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(!mapped.pData && discard_locks == 1);
    discard_unlock_result = S_OK;
    destroy(handle, buffer);
    assert(discard_unlocks == 2);
    discard_expect_released();

    discard_reset();
    resource_table.pfnCreateResource(handle, &desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    resource.gpu_copy_written = TRUE;
    discard_lock_result = E_FAIL;
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    assert(!mapped.pData && !resource.mapped && !resource.dynamic_discard_locked &&
        discard_locks == 1 && !discard_unlocks && resource11_error == D3DDDIERR_DEVICEREMOVED);
    destroy(handle, buffer);
    discard_expect_released();

    /* A failed unlock keeps such a mapping; destroy retries it. */
    discard_reset();
    resource_table.pfnCreateResource(handle, &desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    resource.gpu_copy_written = TRUE;
    map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD, 0, &mapped);
    discard_unlock_result = E_FAIL;
    const UINT errors = resource11_errors;
    unmap(handle, buffer, 0);
    assert(resource.mapped && resource11_errors == errors + 1 &&
        resource11_error == D3DDDIERR_DEVICEREMOVED && discard_unlocks == 1);
    discard_unlock_result = S_OK;
    destroy(handle, buffer);
    assert(discard_unlocks == 2);
    discard_expect_released();

    /* UpdateSubresource of a constant buffer follows the same rule. */
    D3D11DDIARG_CREATERESOURCE constants = desc;
    constants.Usage = D3D10_DDI_USAGE_DEFAULT;
    constants.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
    constants.MapFlags = 0;
    discard_reset();
    resource_table.pfnCreateResource(handle, &constants, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    BYTE source[64];
    for (UINT i = 0; i < sizeof(source); ++i) source[i] = (BYTE)(i + 1);
    const UINT clean_errors = resource11_errors;
    update(handle, buffer, 0, NULL, source, 0, 0);
    assert(resource.allocation == 602 && !memcmp(resource.pixels, source, 64) &&
        !discard_internal_allocs && !discard_signals);
    discard_draw(&resource);
    const BYTE patch[4] = {0xa0, 0xa1, 0xa2, 0xa3};
    const D3D10_DDI_BOX box = {8, 0, 0, 12, 1, 1};
    update(handle, buffer, 0, &box, patch, 0, 0);
    assert(resource.allocation == 700 && discard_signals == 1);
    assert(!memcmp(resource.pixels, source, 8) && !memcmp((BYTE *)resource.pixels + 8, patch, 4) &&
        !memcmp((BYTE *)resource.pixels + 12, source + 12, 52));
    assert(!memcmp(discard_slot(602)->memory, source, 64));
    discard_draw(&resource);
    for (UINT i = 0; i < sizeof(source); ++i) source[i] = (BYTE)(200 - i);
    update(handle, buffer, 0, NULL, source, 0, 0);
    assert(!memcmp(resource.pixels, source, 64) && discard_internal_allocs == 2 &&
        resource11_errors == clean_errors && !discard_locks && !discard_unlocks &&
        discard_completed < discard_submitted);
    destroy(handle, buffer);
    discard_expect_released();

    /* Part of a larger buffer waits rather than copying all of it. */
    D3D10DDI_MIPINFO large_mip = {OSVGPU_RENAME_PARTIAL_BYTES * 2u, 1, 1,
        OSVGPU_RENAME_PARTIAL_BYTES * 2u, 1, 1};
    D3D11DDIARG_CREATERESOURCE large = constants;
    large.pMipInfoList = &large_mip;
    large.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    discard_reset();
    resource_table.pfnCreateResource(handle, &large, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
    discard_draw(&resource);
    update(handle, buffer, 0, &box, patch, 0, 0);
    assert(resource.allocation == 602 && !discard_internal_allocs &&
        discard_completed == discard_submitted &&
        discard_locks == 1 && discard_unlocks == 1);
    /* The lock waited, so the next update needs none. */
    update(handle, buffer, 0, &box, patch, 0, 0);
    assert(discard_locks == 1);
    destroy(handle, buffer);
    discard_expect_released();
    test_retirement(handle, &callbacks, &resource_table, &desc, buffer, destroy, map, unmap);
    if (use_10_1)
        create.p10_1DeviceFuncs->pfnDestroyDevice(handle);
    else
        create.pDeviceFuncs->pfnDestroyDevice(handle);
    test_retirement_at_device_destroy(adapter, create_device, &create, &callbacks,
        use_10_1, &resource_table, &desc, buffer);
}

static void test_d3d11_resource_slots(D3D10DDI_HDEVICE handle,
    PFND3D10DDI_CALCPRIVATERESOURCESIZE size10, PFND3D10DDI_CREATERESOURCE create10,
    PFND3D10DDI_DESTROYRESOURCE destroy,
    __typeof__(((D3D11DDI_DEVICEFUNCS *)0)->pfnSoSetTargets) so_targets)
{
    D3D11DDI_DEVICEFUNCS table = {0};
    osvgpu_set_resource_callbacks_11(&table);
    table.pfnDestroyResource = destroy;
    table.pfnSoSetTargets = so_targets;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    const D3DDDI_DEVICECALLBACKS *saved_callbacks = device->callbacks;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *saved_core = device->core_callbacks;
    D3DDDI_DEVICECALLBACKS callbacks = *saved_callbacks;
    callbacks.pfnAllocateCb = allocate_resource11;
    callbacks.pfnDeallocateCb = free_resource11;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_resource11};
    device->callbacks = &callbacks;
    device->core_callbacks = &core;
    resource11_allocs = resource11_frees = resource11_errors = 0;
    resource11_allocate_result = S_OK;

    D3D10DDI_MIPINFO mip = {7, 3, 1, 7, 3, 1};
    BYTE pixels[3][32];
    for (UINT row = 0; row < ARRAYSIZE(pixels); ++row)
        memset(pixels[row], 0x31 + row, sizeof(pixels[row]));
    const D3D10_DDIARG_SUBRESOURCE_UP initial = {pixels, sizeof(pixels[0]), sizeof(pixels)};
    DXGI_DDI_PRIMARY_DESC primary = {.Flags = DXGI_DDI_PRIMARY_OPTIONAL, .DriverFlags = 0x80};
    D3D11DDIARG_CREATERESOURCE desc = {
        .pMipInfoList = &mip, .pInitialDataUP = &initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .MipLevels = 1, .ArraySize = 1, .pPrimaryDesc = &primary,
    };
    DXGI_DDI_PRIMARY_DESC primary10 = primary;
    const D3D10DDIARG_CREATERESOURCE legacy = {
        .pMipInfoList = &mip, .pInitialDataUP = &initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .BindFlags = D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_PRESENT,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .SampleDesc = {1, 0},
        .MipLevels = 1, .ArraySize = 1, .pPrimaryDesc = &primary10,
    };
    const D3D10DDI_HRTRESOURCE runtime = {(HANDLE)21};
    struct {
        UINT64 before;
        osvgpu_umd_resource resource;
        UINT64 after;
    } guarded = {.before = 0x1122334455667788ull, .after = 0x8877665544332211ull};
    const D3D10DDI_HRESOURCE out = {&guarded.resource};
    osvgpu_umd_resource control;
    const D3D10DDI_HRESOURCE out10 = {&control};
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    const SIZE_T prefix_bytes = offsetof(D3D11DDIARG_CREATERESOURCE, ByteStride) + sizeof(UINT);
    const SIZE_T descriptor_bytes = (prefix_bytes + sizeof(void *) - 1) & ~(sizeof(void *) - 1);
    assert(descriptor_bytes <= system.dwPageSize);
    BYTE *pages = VirtualAlloc(NULL, (SIZE_T)system.dwPageSize * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(pages);
    DWORD previous_protection;
    assert(VirtualProtect(pages + system.dwPageSize, system.dwPageSize,
        PAGE_NOACCESS, &previous_protection));
    BYTE *descriptor = pages + system.dwPageSize - descriptor_bytes;
    memset(descriptor, 0xa5, descriptor_bytes);
    memcpy(descriptor, &desc, prefix_bytes);
    const D3D11DDIARG_CREATERESOURCE *version11 = (const void *)descriptor;
    assert(table.pfnCalcPrivateResourceSize(handle, version11) == sizeof(guarded.resource));
    assert(size10(handle, &legacy) == sizeof(control));
    assert(primary.DriverFlags == 0x80 && !resource11_allocs && !resource11_errors);
    table.pfnCreateResource(handle, version11, out, runtime);
    assert(VirtualFree(pages, 0, MEM_RELEASE));
    create10(handle, &legacy, out10, runtime);
    assert(resource11_allocs == 2 && !resource11_errors);
    assert(primary.DriverFlags == (0x80 | DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT) &&
        primary.DriverFlags == primary10.DriverFlags);
    const osvgpu_umd_resource *created = &guarded.resource;
    assert(created->allocated && created->allocation == 602 && created->kernel_resource == 601);
    assert(created->device == device && created->runtime_resource.handle == runtime.handle);
    assert(created->desc.width == 7 && created->desc.height == 3 &&
        created->desc.pitch == control.desc.pitch &&
        created->desc.allocation_bytes == control.desc.allocation_bytes);
    assert(!memcmp(created->pixels, control.pixels, control.desc.allocation_bytes));
    for (UINT row = 0; row < ARRAYSIZE(pixels); ++row)
        assert(!memcmp((BYTE *)created->pixels + row * created->desc.pitch, pixels[row], 7 * 4));
    table.pfnDestroyResource(handle, out);
    destroy(handle, out10);
    assert(resource11_frees == 2);

    const D3D10DDI_MIPINFO buffer_mip = {16, 1, 1, 16, 1, 1};
    const D3D11DDIARG_CREATERESOURCE buffer = {
        .pMipInfoList = &buffer_mip, .pInitialDataUP = &initial,
        .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER, .MipLevels = 1, .ArraySize = 1,
    };
    assert(table.pfnCalcPrivateResourceSize(handle, &buffer) == sizeof(guarded.resource));
    table.pfnCreateResource(handle, &buffer, out, runtime);
    assert(created->allocated && created->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER &&
        !memcmp(created->pixels, pixels, buffer_mip.TexelWidth));
    table.pfnDestroyResource(handle, out);
    assert(resource11_allocs == 3 && resource11_frees == 3 && !resource11_errors);

    osvgpu_set_uav_callbacks_11(&table);
    osvgpu_umd_device other_device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    const D3D10DDI_HDEVICE wrong = {&other_device};
    const D3D10DDI_MIPINFO uav_mip = {64, 1, 1, 64, 1, 1};
    const D3D11DDIARG_CREATERESOURCE uav_buffer = {
        .pMipInfoList = &uav_mip, .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .BindFlags = D3D11_DDI_BIND_UNORDERED_ACCESS,
        .MiscFlags = D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .MipLevels = 1, .ArraySize = 1,
    };
    const D3D10DDIARG_CREATERESOURCE legacy_uav = {
        .pMipInfoList = &uav_mip, .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .BindFlags = D3D11_DDI_BIND_UNORDERED_ACCESS,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .MipLevels = 1, .ArraySize = 1,
    };
    assert(size10(handle, &legacy_uav) == (SIZE_T)-1);
    BYTE rejected_legacy[sizeof(guarded.resource)];
    memset(&guarded.resource, 0xa5, sizeof(guarded.resource));
    memset(rejected_legacy, 0xa5, sizeof(rejected_legacy));
    create10(handle, &legacy_uav, out, runtime);
    assert(!memcmp(&guarded.resource, rejected_legacy, sizeof(rejected_legacy)) &&
        resource11_allocs == 3 && !resource11_errors);
    D3D11DDIARG_CREATERESOURCE mixed_uav = uav_buffer;
    mixed_uav.BindFlags |= D3D10_DDI_BIND_CONSTANT_BUFFER;
    assert(table.pfnCalcPrivateResourceSize(handle, &mixed_uav) == (SIZE_T)-1);
    table.pfnCreateResource(handle, &mixed_uav, out, runtime);
    assert(!memcmp(&guarded.resource, rejected_legacy, sizeof(rejected_legacy)) &&
        resource11_allocs == 3 && resource11_errors == 1 && resource11_error == D3DDDIERR_DEVICEREMOVED);
    resource11_errors = 0;
    device->last_error = S_OK;
    assert(table.pfnCalcPrivateResourceSize(handle, &uav_buffer) == sizeof(guarded.resource));
    table.pfnCreateResource(handle, &uav_buffer, out, runtime);
    assert(created->allocated && created->desc.flags == OSVGPU_UMD_RESOURCE_BUFFER &&
        created->bind_flags == D3D11_DDI_BIND_UNORDERED_ACCESS &&
        created->misc_flags == D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS && !resource11_errors);
    osvgpu_umd_uav state = {0};
    const D3D11DDI_HUNORDEREDACCESSVIEW view = {&state};
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uav = {
        .hDrvResource = out, .Format = DXGI_FORMAT_R8_UINT,
        .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .Buffer = {.FirstElement = 8, .NumElements = 24},
    };
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &uav) == sizeof(state));
    table.pfnCreateUnorderedAccessView(handle, &uav, view,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(state.device == device && state.resource == created &&
        state.first_element == 8 && state.element_count == 24 && device->uav_list == &state);
    osvgpu_umd_resource foreign = *created;
    foreign.device = &other_device;
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW other_view = uav;
    other_view.hDrvResource = (D3D10DDI_HRESOURCE){&foreign};
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &other_view) == (SIZE_T)-1);
    foreign.device = device;
    foreign.bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &other_view) == (SIZE_T)-1);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW float_view = uav;
    float_view.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    float_view.Buffer.FirstElement = 1;
    float_view.Buffer.NumElements = 3;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &float_view) == sizeof(state));
    float_view.Buffer.NumElements = 4;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &float_view) == (SIZE_T)-1);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW uint_view = uav;
    uint_view.Format = DXGI_FORMAT_R32_UINT;
    uint_view.Buffer.FirstElement = 8;
    uint_view.Buffer.NumElements = 4;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &uint_view) == sizeof(state));
    uint_view.Buffer.FirstElement = 13;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &uint_view) == (SIZE_T)-1);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW r32_float_view = uav;
    r32_float_view.Format = DXGI_FORMAT_R32_FLOAT;
    r32_float_view.Buffer.FirstElement = 8;
    r32_float_view.Buffer.NumElements = 8;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &r32_float_view) == sizeof(state));
    r32_float_view.Buffer.NumElements = 9;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &r32_float_view) == (SIZE_T)-1);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW r16_uint_view = uav;
    r16_uint_view.Format = DXGI_FORMAT_R16_UINT;
    r16_uint_view.Buffer.FirstElement = 30;
    r16_uint_view.Buffer.NumElements = 2;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &r16_uint_view) == sizeof(state));
    r16_uint_view.Buffer.NumElements = 3;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &r16_uint_view) == (SIZE_T)-1);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW rgba_uint_view = uav;
    rgba_uint_view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    rgba_uint_view.Buffer.FirstElement = 1;
    rgba_uint_view.Buffer.NumElements = 3;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &rgba_uint_view) == sizeof(state));
    osvgpu_umd_uav rgba_uint_state = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW rgba_uint_handle = {&rgba_uint_state};
    table.pfnCreateUnorderedAccessView(handle, &rgba_uint_view, rgba_uint_handle,
        (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
    assert(rgba_uint_state.device == device && rgba_uint_state.resource == created &&
        rgba_uint_state.format == DXGI_FORMAT_R32G32B32A32_UINT &&
        rgba_uint_state.first_element == 1 && rgba_uint_state.element_count == 3 &&
        device->uav_list == &rgba_uint_state && rgba_uint_state.next == &state);
    table.pfnDestroyUnorderedAccessView(handle, rgba_uint_handle);
    assert(!rgba_uint_state.device && device->uav_list == &state);
    rgba_uint_view.Buffer.NumElements = 4;
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &rgba_uint_view) == (SIZE_T)-1);
    D3D11DDIARG_CREATEUNORDEREDACCESSVIEW invalid[] = {
        {.hDrvResource = out, .Format = DXGI_FORMAT_R8_UINT,
         .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
         .Buffer = {.FirstElement = 0, .NumElements = 0}},
        {.hDrvResource = out, .Format = DXGI_FORMAT_R8_UINT,
         .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
         .Buffer = {.FirstElement = 60, .NumElements = 8}},
        {.hDrvResource = out, .Format = DXGI_FORMAT_R8_UINT,
         .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
         .Buffer = {.FirstElement = UINT_MAX, .NumElements = UINT_MAX}},
        {.hDrvResource = out, .Format = DXGI_FORMAT_UNKNOWN,
         .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
         .Buffer = {.FirstElement = 0, .NumElements = 1}},
        {.hDrvResource = out, .Format = DXGI_FORMAT_R8_UINT,
         .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
         .Buffer = {.FirstElement = 0, .NumElements = 1}},
        {.hDrvResource = out, .Format = DXGI_FORMAT_R8_UINT,
         .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
         .Buffer = {.FirstElement = 0, .NumElements = 1,
                    .Flags = D3D11_DDI_BUFFER_UAV_FLAG_RAW}},
    };
    for (UINT i = 0; i < ARRAYSIZE(invalid); ++i) {
        osvgpu_umd_uav rejected;
        memset(&rejected, 0xa5, sizeof(rejected));
        osvgpu_umd_uav before = rejected;
        assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &invalid[i]) == (SIZE_T)-1);
        table.pfnCreateUnorderedAccessView(handle, &invalid[i],
            (D3D11DDI_HUNORDEREDACCESSVIEW){&rejected},
            (D3D11DDI_HRTUNORDEREDACCESSVIEW){0});
        assert(!memcmp(&rejected, &before, sizeof(rejected)) &&
            resource11_errors == i + 1 && resource11_error == E_INVALIDARG);
    }
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(wrong, &uav) == (SIZE_T)-1);
    table.pfnDestroyResource(handle, out);
    assert(state.resource == NULL && device->uav_list == &state);
    assert(table.pfnCalcPrivateUnorderedAccessViewSize(handle, &uav) == (SIZE_T)-1);
    table.pfnDestroyUnorderedAccessView(wrong, view);
    assert(device->uav_list == &state);
    table.pfnDestroyUnorderedAccessView(handle, view);
    assert(!device->uav_list && !state.device);
    assert(resource11_allocs == 4 && resource11_frees == 4);
    resource11_errors = 0;
    device->last_error = S_OK;

    /* The 11.0 resource path admits the same VB|SO buffer as 10.x.
     * Binding is observable, while draws remain rejected until capture exists. */
    D3D11DDIARG_CREATERESOURCE stream = buffer;
    stream.Usage = D3D10_DDI_USAGE_DEFAULT;
    stream.BindFlags |= D3D10_DDI_BIND_STREAM_OUTPUT;
    D3D11DDIARG_CREATERESOURCE invalid_stream = stream;
    invalid_stream.BindFlags = D3D10_DDI_BIND_STREAM_OUTPUT;
    assert(table.pfnCalcPrivateResourceSize(handle, &invalid_stream) ==
        (OSVGPU_INTERNAL_STREAM_OUTPUT ? sizeof(osvgpu_umd_resource) : (SIZE_T)-1));
    invalid_stream.BindFlags = stream.BindFlags | D3D10_DDI_BIND_INDEX_BUFFER;
    assert(table.pfnCalcPrivateResourceSize(handle, &invalid_stream) == (SIZE_T)-1);
    invalid_stream.BindFlags = stream.BindFlags | D3D11_DDI_BIND_UNORDERED_ACCESS;
    assert(table.pfnCalcPrivateResourceSize(handle, &invalid_stream) == (SIZE_T)-1);
    BYTE rejected_stream[sizeof(guarded.resource)];
    memset(&guarded.resource, 0xa5, sizeof(guarded.resource));
    memcpy(rejected_stream, &guarded.resource, sizeof(rejected_stream));
    table.pfnCreateResource(handle, &invalid_stream, out, runtime);
    assert(!memcmp(&guarded.resource, rejected_stream, sizeof(rejected_stream)) &&
        resource11_allocs == 4 && resource11_errors == 1 && resource11_error == D3DDDIERR_DEVICEREMOVED);
    resource11_errors = 0;
    device->last_error = S_OK;
    invalid_stream = stream;
    invalid_stream.Usage = D3D10_DDI_USAGE_DYNAMIC;
    assert(table.pfnCalcPrivateResourceSize(handle, &invalid_stream) == (SIZE_T)-1);
    fprintf(stderr, "SO resource admission: bind=%x size=%llu\n", stream.BindFlags,
        (unsigned long long)table.pfnCalcPrivateResourceSize(handle, &stream));
    assert(table.pfnCalcPrivateResourceSize(handle, &stream) == sizeof(guarded.resource));
    table.pfnCreateResource(handle, &stream, out, runtime);
    assert(created->allocated && created->bind_flags == stream.BindFlags &&
        !memcmp(created->pixels, pixels, buffer_mip.TexelWidth));
    const UINT stream_offset = 4;
    table.pfnSoSetTargets(handle, 1, 0, &out, &stream_offset);
    assert(device->stream_outputs[0] == created && device->stream_output_offsets[0] == 4);
    assert(!osvgpu_draw_profile(device));
    UINT invalid_offset = 3;
    table.pfnSoSetTargets(handle, 1, 0, &out, &invalid_offset);
    assert(resource11_errors == 1 && device->stream_outputs[0] == created &&
        device->stream_output_offsets[0] == 4);
    invalid_offset = buffer_mip.TexelWidth + 4;
    table.pfnSoSetTargets(handle, 1, 0, &out, &invalid_offset);
    assert(resource11_errors == 2 && device->stream_outputs[0] == created &&
        device->stream_output_offsets[0] == 4);
    resource11_errors = 0;
    device->last_error = S_OK;
    table.pfnSoSetTargets(handle, 0, 1, NULL, NULL);
    assert(!device->stream_outputs[0]);
    table.pfnDestroyResource(handle, out);
    assert(resource11_allocs == 5 && resource11_frees == 5 && !resource11_errors);

    const D3D10DDI_MIPINFO padded = {7, 3, 1, 16, 3, 1};
    const D3D10DDI_MIPINFO large = {8192, 8192, 1, 8192, 8192, 1};
    D3D11DDIARG_CREATERESOURCE bad[11];
    for (UINT i = 0; i < ARRAYSIZE(bad); ++i)
        bad[i] = desc;
    bad[0].ByteStride = 4;
    bad[1].BindFlags |= D3D11_DDI_BIND_UNORDERED_ACCESS;
    bad[2].MiscFlags = D3D11_DDI_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
    bad[3].MiscFlags = D3D11_DDI_RESOURCE_MISC_BUFFER_STRUCTURED;
    bad[4].MiscFlags = D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    bad[5].MiscFlags = D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP;
    bad[6].Format = DXGI_FORMAT_BC7_UNORM;
    bad[7].ResourceDimension = D3D10DDIRESOURCE_TEXTURE3D;
    bad[8].pMipInfoList = &padded;
    bad[9].SampleDesc.Quality = 1;
    bad[10].pMipInfoList = &large;
    bad[10].pInitialDataUP = NULL;
    D3D10DDIARG_CREATERESOURCE large10 = legacy;
    large10.pMipInfoList = &large;
    large10.pInitialDataUP = NULL;
    assert(size10(handle, &large10) == sizeof(control));

    BYTE sentinel[sizeof(guarded.resource)];
    memset(sentinel, 0xa5, sizeof(sentinel));
    primary.DriverFlags = 0x80;
    for (UINT i = 0; i <= ARRAYSIZE(bad); ++i) {
        const D3D11DDIARG_CREATERESOURCE *invalid = i < ARRAYSIZE(bad) ? &bad[i] : NULL;
        memcpy(&guarded.resource, sentinel, sizeof(sentinel));
        assert(table.pfnCalcPrivateResourceSize(handle, invalid) == (SIZE_T)-1);
        assert(resource11_errors == i && device->last_error == (i ? resource11_error : S_OK));
        table.pfnCreateResource(handle, invalid, out, runtime);
        assert(resource11_errors == i + 1 &&
            resource11_error == (i == 10 ? E_OUTOFMEMORY : D3DDDIERR_DEVICEREMOVED));
        assert(!memcmp(&guarded.resource, sentinel, sizeof(sentinel)));
        assert(primary.DriverFlags == 0x80 && resource11_allocs == 5 && resource11_frees == 5);
    }

    resource11_allocate_result = E_FAIL;
    table.pfnCreateResource(handle, &desc, out, runtime);
    assert(resource11_allocs == 6 && resource11_errors == ARRAYSIZE(bad) + 2 &&
        resource11_error == D3DDDIERR_DEVICEREMOVED && device->last_error == D3DDDIERR_DEVICEREMOVED);
    assert(primary.DriverFlags == 0x80 && !created->magic && !created->allocated && !created->pixels);
    table.pfnDestroyResource(handle, out);
    assert(resource11_frees == 5);
    assert(guarded.before == 0x1122334455667788ull && guarded.after == 0x8877665544332211ull);

    resource11_allocate_result = S_OK;
    const D3D10DDIARG_CREATERESOURCE ordinary_cb = {
        .pMipInfoList = &uav_mip, .ResourceDimension = D3D10DDIRESOURCE_BUFFER,
        .BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .MipLevels = 1, .ArraySize = 1,
    };
    D3D11DDIARG_CREATERESOURCE ordinary_cb11 = uav_buffer;
    ordinary_cb11.BindFlags = D3D10_DDI_BIND_CONSTANT_BUFFER;
    ordinary_cb11.MiscFlags = 0;
    assert(size10(handle, &ordinary_cb) == sizeof(guarded.resource));
    assert(table.pfnCalcPrivateResourceSize(handle, &ordinary_cb11) == sizeof(guarded.resource));
    create10(handle, &ordinary_cb, out, runtime);
    assert(created->allocated && created->bind_flags == D3D10_DDI_BIND_CONSTANT_BUFFER);
    destroy(handle, out);
    assert(resource11_allocs == 7 && resource11_frees == 6);

    device->callbacks = saved_callbacks;
    device->core_callbacks = saved_core;
    device->last_error = S_OK;
}

_Static_assert(offsetof(D3D11DDI_DEVICEFUNCS, pfnCalcPrivateShaderResourceViewSize) ==
    61 * sizeof(void *) &&
    offsetof(D3D11DDI_DEVICEFUNCS, pfnCreateShaderResourceView) == 62 * sizeof(void *),
    "WDK 11.0 SRV callback slots");
_Static_assert(sizeof(D3D11DDIARG_CREATESHADERRESOURCEVIEW) == sizeof(void *) + 24 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, hDrvResource) == 0 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, Format) == sizeof(void *) &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, ResourceDimension) == sizeof(void *) + 4 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, Buffer) == sizeof(void *) + 8 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, BufferEx.Flags) == sizeof(void *) + 16 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, Tex2D.FirstArraySlice) == sizeof(void *) + 12 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, TexCube.First2DArrayFace) == sizeof(void *) + 16 &&
    offsetof(D3D11DDIARG_CREATESHADERRESOURCEVIEW, TexCube.NumCubes) == sizeof(void *) + 20,
    "WDK 11.0 SRV descriptor layout");
_Static_assert(D3D10DDIRESOURCE_BUFFER == 1 && D3D10DDIRESOURCE_TEXTURE1D == 2 &&
    D3D10DDIRESOURCE_TEXTURE2D == 3 && D3D10DDIRESOURCE_TEXTURE3D == 4 &&
    D3D10DDIRESOURCE_TEXTURECUBE == 5 && D3D11DDIRESOURCE_BUFFEREX == 6 &&
    D3D11_DDI_BUFFEREX_SRV_FLAG_RAW == 1, "WDK 11.0 SRV union discriminants");

static void test_d3d11_srv_slots(D3D10DDI_HDEVICE handle,
    const D3D10DDI_DEVICEFUNCS *funcs10, const D3D10_1DDI_DEVICEFUNCS *funcs101)
{
    D3D11DDI_DEVICEFUNCS table = {0};
    osvgpu_set_srv_callbacks_11(&table);
    table.pfnDestroyShaderResourceView = funcs101 ?
        funcs101->pfnDestroyShaderResourceView : funcs10->pfnDestroyShaderResourceView;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *saved_core = device->core_callbacks;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_resource11};
    device->core_callbacks = &core;
    resource11_errors = 0;

    osvgpu_umd_resource texture = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
        .bind_flags = D3D10_DDI_BIND_SHADER_RESOURCE, .format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .desc = {.format = DXGI_FORMAT_R8G8B8A8_UNORM},
    };
    osvgpu_umd_resource texture1d = texture;
    texture1d.texture_1d = TRUE;
    osvgpu_umd_resource buffer = texture;
    buffer.format = DXGI_FORMAT_UNKNOWN;
    buffer.desc = (osvgpu_umd_resource_desc){
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 64, .allocation_bytes = 4096,
    };
    osvgpu_umd_resource cube = texture;
    cube.format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    struct osvgpu_mip_layout layout;
    UINT bytes;
    assert(!osvgpu_color_array_layout_make(cube.format, 8, 8, 4, 6, &layout, &bytes));
    cube.desc = (osvgpu_umd_resource_desc){
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .size = sizeof(cube.desc),
        .version = OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION, .format = cube.format,
        .flags = OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (4u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (6u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT),
        .width = 8, .height = 8, .pitch = layout.levels[0].row_bytes, .allocation_bytes = bytes,
    };
    const UINT saved_features = device->adapter->adapter_info.features;
    device->adapter->adapter_info.features |= OSVGPU_UMD_FEATURE_FP16_CUBE_STORAGE;

    const D3D11DDIARG_CREATESHADERRESOURCEVIEW valid[] = {
        {{&texture}, texture.format, D3D10DDIRESOURCE_TEXTURE2D, {.Tex2D = {0, 0, 1, 1}}},
        {{&texture1d}, texture1d.format, D3D10DDIRESOURCE_TEXTURE1D, {.Tex1D = {0, 0, 1, 1}}},
        {{&buffer}, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D10DDIRESOURCE_BUFFER,
            {.Buffer = {.FirstElement = 1, .NumElements = 3}}},
        {{&cube}, cube.format, D3D10DDIRESOURCE_TEXTURECUBE, {.TexCube = {1, 3, 0, 1}}},
    };
    const D3D10DDIARG_CREATESHADERRESOURCEVIEW legacy[] = {
        {{&texture}, texture.format, D3D10DDIRESOURCE_TEXTURE2D, {.Tex2D = {0, 0, 1, 1}}},
        {{&texture1d}, texture1d.format, D3D10DDIRESOURCE_TEXTURE1D, {.Tex1D = {0, 0, 1, 1}}},
        {{&buffer}, DXGI_FORMAT_R32G32B32A32_FLOAT, D3D10DDIRESOURCE_BUFFER,
            {.Buffer = {.FirstElement = 1, .NumElements = 3}}},
        {{&cube}, cube.format, D3D10DDIRESOURCE_TEXTURECUBE, {.TexCube = {1, 3}}},
    };
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    BYTE *pages = VirtualAlloc(NULL, (SIZE_T)system.dwPageSize * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(pages);
    DWORD old_protection;
    assert(VirtualProtect(pages + system.dwPageSize, system.dwPageSize,
        PAGE_NOACCESS, &old_protection));
    const SIZE_T descriptor_bytes = sizeof(void *) + 24;
    D3D11DDIARG_CREATESHADERRESOURCEVIEW *desc =
        (void *)(pages + system.dwPageSize - descriptor_bytes);
    struct {
        UINT64 before;
        osvgpu_umd_srv view;
        UINT64 after;
    } output = {.before = 0x1122334455667788ull, .after = 0x8877665544332211ull};
    const D3D10DDI_HSHADERRESOURCEVIEW view = {&output.view};
    const D3D10DDI_HRTSHADERRESOURCEVIEW runtime = {0};
    osvgpu_umd_srv control;
    const D3D10DDI_HSHADERRESOURCEVIEW control_handle = {&control};
    osvgpu_umd_srv *const original_head = device->srv_list;

    for (UINT i = 0; i < ARRAYSIZE(valid); ++i) {
        memcpy(desc, &valid[i], descriptor_bytes);
        assert(table.pfnCalcPrivateShaderResourceViewSize(handle, desc) == sizeof(output.view));
        assert(device->srv_list == original_head && !resource11_errors);
        table.pfnCreateShaderResourceView(handle, desc, view, runtime);
        assert(device->srv_list == &output.view && output.view.next == original_head);
        assert(!memcmp(desc, &valid[i], descriptor_bytes));
        table.pfnDestroyShaderResourceView(handle, view);
        assert(device->srv_list == original_head);

        if (funcs101) {
            D3D10_1DDIARG_CREATESHADERRESOURCEVIEW control_desc;
            memcpy(&control_desc, &valid[i], sizeof(control_desc));
            assert(funcs101->pfnCalcPrivateShaderResourceViewSize(handle, &control_desc) ==
                sizeof(control));
            funcs101->pfnCreateShaderResourceView(handle, &control_desc, control_handle, runtime);
        } else {
            assert(funcs10->pfnCalcPrivateShaderResourceViewSize(handle, &legacy[i]) ==
                sizeof(control));
            funcs10->pfnCreateShaderResourceView(handle, &legacy[i], control_handle, runtime);
        }
        assert(device->srv_list == &control && !resource11_errors);
        table.pfnCreateShaderResourceView(handle, desc, view, runtime);
        assert(device->srv_list == &output.view && output.view.next == &control);
        assert(output.view.resource == control.resource && output.view.device == control.device &&
            output.view.dimension == control.dimension && output.view.format == control.format &&
            output.view.first_mip == control.first_mip && output.view.mip_count == control.mip_count &&
            output.view.first_layer == control.first_layer && output.view.layer_count == control.layer_count &&
            output.view.first_element == control.first_element && output.view.element_count == control.element_count);
        table.pfnDestroyShaderResourceView(handle, view);
        table.pfnDestroyShaderResourceView(handle, control_handle);
        assert(device->srv_list == original_head);
    }

    osvgpu_umd_resource unbound = texture, unallocated = texture, foreign = texture;
    osvgpu_umd_resource linear_array = texture;
    linear_array.linear_mip_count = 1;
    linear_array.linear_array_size = 2;
    unbound.bind_flags = 0;
    unallocated.allocated = FALSE;
    foreign.device = NULL;
    D3D11DDIARG_CREATESHADERRESOURCEVIEW bad[] = {
        valid[0], valid[0], valid[0], valid[0], valid[0], valid[0], valid[0], valid[0],
        valid[1], valid[2], valid[2], valid[2], valid[2], valid[3], valid[3], valid[3],
        valid[0], valid[0], valid[0], valid[0], valid[2],
    };
    bad[0].hDrvResource.pDrvPrivate = NULL;
    bad[1].hDrvResource.pDrvPrivate = &unbound;
    bad[2].hDrvResource.pDrvPrivate = &unallocated;
    bad[3].hDrvResource.pDrvPrivate = &foreign;
    bad[4].Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bad[5].Tex2D.FirstArraySlice = 1;
    bad[6].Tex2D.MipLevels = 0;
    bad[7].Tex2D.MostDetailedMip = UINT_MAX;
    bad[8].Tex1D.ArraySize = 2;
    bad[9].Buffer.NumElements = 4;
    bad[10].Buffer.FirstElement = UINT_MAX;
    bad[11].Format = DXGI_FORMAT_UNKNOWN;
    bad[12].ResourceDimension = D3D11DDIRESOURCE_BUFFEREX;
    bad[12].BufferEx.Flags = D3D11_DDI_BUFFEREX_SRV_FLAG_RAW;
    bad[13].TexCube.First2DArrayFace = 6;
    bad[14].TexCube.NumCubes = 2;
    bad[15].TexCube.MipLevels = 4;
    bad[16].ResourceDimension = D3D10DDIRESOURCE_TEXTURE3D;
    bad[17].ResourceDimension = (D3D10DDIRESOURCE_TYPE)0;
    bad[18].hDrvResource.pDrvPrivate = &buffer;
    bad[19].hDrvResource.pDrvPrivate = &linear_array;
    bad[20].ResourceDimension = D3D11DDIRESOURCE_BUFFEREX;
    if (funcs101) {
        const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW control_desc = {
            .hDrvResource = {&linear_array}, .Format = linear_array.format,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = {0, 0, 1, 1},
        };
        assert(funcs101->pfnCalcPrivateShaderResourceViewSize(handle, &control_desc) ==
            sizeof(control));
    } else {
        D3D10DDIARG_CREATESHADERRESOURCEVIEW control_desc = legacy[0];
        control_desc.hDrvResource.pDrvPrivate = &linear_array;
        assert(funcs10->pfnCalcPrivateShaderResourceViewSize(handle, &control_desc) ==
            sizeof(control));
    }
    BYTE sentinel[sizeof(output.view)];
    memset(sentinel, 0xa5, sizeof(sentinel));
    memcpy(&output.view, sentinel, sizeof(sentinel));
    for (UINT i = 0; i <= ARRAYSIZE(bad); ++i) {
        const D3D11DDIARG_CREATESHADERRESOURCEVIEW *invalid = NULL;
        if (i < ARRAYSIZE(bad)) {
            memcpy(desc, &bad[i], descriptor_bytes);
            invalid = desc;
        }
        assert(table.pfnCalcPrivateShaderResourceViewSize(handle, invalid) == (SIZE_T)-1);
        assert(resource11_errors == i && device->last_error == (i ? E_INVALIDARG : S_OK));
        table.pfnCreateShaderResourceView(handle, invalid, view, runtime);
        assert(resource11_errors == i + 1 && resource11_error == E_INVALIDARG);
        assert(device->srv_list == original_head && !memcmp(&output.view, sentinel, sizeof(sentinel)));
        assert(!invalid || !memcmp(desc, &bad[i], descriptor_bytes));
    }
    table.pfnCreateShaderResourceView(handle, &valid[0], (D3D10DDI_HSHADERRESOURCEVIEW){0}, runtime);
    assert(resource11_errors == ARRAYSIZE(bad) + 2 && resource11_error == E_INVALIDARG);
    assert(output.before == 0x1122334455667788ull && output.after == 0x8877665544332211ull);
    assert(VirtualFree(pages, 0, MEM_RELEASE));
    device->adapter->adapter_info.features = saved_features;
    device->core_callbacks = saved_core;
    device->last_error = S_OK;
}

_Static_assert(offsetof(D3D11DDI_DEVICEFUNCS, pfnCalcPrivateDepthStencilViewSize) ==
    67 * sizeof(void *) &&
    offsetof(D3D11DDI_DEVICEFUNCS, pfnCreateDepthStencilView) == 68 * sizeof(void *),
    "WDK 11.0 DSV callback slots");
_Static_assert(sizeof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW) == sizeof(void *) + 24 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, hDrvResource) == 0 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, Format) == sizeof(void *) &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, ResourceDimension) == sizeof(void *) + 4 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, Flags) == sizeof(void *) + 8 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, Tex1D) == sizeof(void *) + 12 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, TexCube) == sizeof(void *) + 12 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, Tex2D.MipSlice) == sizeof(void *) + 12 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, Tex2D.FirstArraySlice) == sizeof(void *) + 16 &&
    offsetof(D3D11DDIARG_CREATEDEPTHSTENCILVIEW, Tex2D.ArraySize) == sizeof(void *) + 20,
    "WDK 11.0 DSV descriptor layout");
_Static_assert(D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH == 1 &&
    D3D11_DDI_CREATE_DSV_READ_ONLY_STENCIL == 2 && D3D11_DDI_CREATE_DSV_FLAG_MASK == 3,
    "WDK 11.0 DSV flag values");

_Static_assert(offsetof(D3D11DDI_DEVICEFUNCS, pfnSetRenderTargets) == 30 * sizeof(void *),
    "WDK 11.0 OM callback slot");
_Static_assert(__builtin_types_compatible_p(__typeof__(&osvgpu_set_render_targets_11),
    PFND3D11DDI_SETRENDERTARGETS), "WDK 11.0 OM callback signature");

static void test_d3d11_om_slot(PFND3D10DDI_SETRENDERTARGETS legacy)
{
    D3D11DDI_DEVICEFUNCS table = {0};
    osvgpu_set_om_callbacks_11(&table);
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_resource11};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .core_callbacks = &core};
    D3D10DDI_HDEVICE handle = {&device};
    osvgpu_umd_resource backing = {.device = &device, .allocated = TRUE};
    osvgpu_umd_rtv color = {.magic = OSVGPU_UMD_VIEW_HANDLE_MAGIC, .resource = &backing};
    osvgpu_umd_dsv depth = {.resource = &backing};
    device.rtv_list = &color;
    device.depth_views = &depth;
    const D3D10DDI_HRENDERTARGETVIEW views[2] = {{&color}, {&color}};
    const D3D10DDI_HDEPTHSTENCILVIEW dsv = {&depth}, no_depth = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW uavs[2] = {{0}, {0}};
    const UINT initial_counts[2] = {0, 7};

    resource11_errors = 0;
    legacy(handle, views, 2, 0, dsv);
    assert(device.render_target_count == 2 && device.render_targets[1] == &color);
    table.pfnSetRenderTargets(handle, views, 1, 1, no_depth, NULL, NULL, 0, 0, 0, 0);
    assert(resource11_errors == 1 && resource11_error == D3DDDIERR_DEVICEREMOVED);
    assert(device.render_target_count == 2 && device.render_targets[0] == &color &&
        device.render_targets[1] == &color && device.depth_view == &depth &&
        !device.depth_4x_bind_rejected);
    resource11_errors = 0;
    table.pfnSetRenderTargets(handle, views, 1, 1, dsv, NULL, NULL, 1, 0, 0, 0);
    assert(device.render_target_count == 1 && device.render_targets[0] == &color &&
        !device.render_targets[1] && device.depth_view == &depth);
    table.pfnSetRenderTargets(handle, views, 1, 0, dsv, uavs, initial_counts, 1, 2, 0, 3);
    assert(!resource11_errors);

    struct {
        const D3D10DDI_HRENDERTARGETVIEW *views;
        UINT count, clear;
        D3D10DDI_HDEPTHSTENCILVIEW depth;
        const D3D11DDI_HUNORDEREDACCESSVIEW *uavs;
        UINT start, num, range, size;
    } rejected[] = {
        {NULL, 0, 1, no_depth, uavs, 0, 2, 0, 0},
        {NULL, 0, 1, no_depth, NULL, 0, 1, 0, 1},
        {NULL, 0, 1, no_depth, uavs, UINT_MAX, 1, 0, 0},
        {NULL, 0, 1, no_depth, uavs, OSVGPU_OM_DDI_UAV_SLOT_COUNT - 1, 2, 0, 0},
        {NULL, 0, 1, no_depth, NULL, 0, 0, UINT_MAX, 0},
        {NULL, 0, 1, no_depth, NULL, 0, 0, 1, UINT_MAX},
        {views, 1, 1, no_depth, uavs, 0, 1, 0, 1},
        {views, 9, 0, no_depth, NULL, 9, 0, 0, 0},
        {views, 1, 8, no_depth, NULL, 1, 0, 0, 0},
        {NULL, 1, 0, no_depth, NULL, 1, 0, 0, 0},
        {&(D3D10DDI_HRENDERTARGETVIEW){&depth}, 1, 0, dsv, NULL, 1, 0, 0, 0},
        {NULL, 0, 1, {&color}, NULL, 0, 0, 0, 0},
    };
    uavs[1].pDrvPrivate = &depth;
    for (UINT i = 0; i < ARRAYSIZE(rejected); ++i) {
        table.pfnSetRenderTargets(handle, rejected[i].views, rejected[i].count,
            rejected[i].clear, rejected[i].depth, rejected[i].uavs, initial_counts,
            rejected[i].start, rejected[i].num, rejected[i].range, rejected[i].size);
        assert(resource11_errors == i + 1 && resource11_error == D3DDDIERR_DEVICEREMOVED);
        assert(device.render_target_count == 1 && device.render_targets[0] == &color &&
            !device.render_targets[1] && device.depth_view == &depth && !device.depth_4x_bind_rejected);
    }
    table.pfnSetRenderTargets(handle, NULL, 0, 1, no_depth, NULL, NULL, 0, 0, 0, 1);
    assert(!device.render_target_count && !device.render_targets[0] && !device.depth_view);
    assert(resource11_errors == ARRAYSIZE(rejected));
}

static void test_d3d11_dsv_slots(D3D10DDI_HDEVICE handle,
    PFND3D10DDI_CALCPRIVATEDEPTHSTENCILVIEWSIZE legacy_size,
    PFND3D10DDI_CREATEDEPTHSTENCILVIEW legacy_create,
    PFND3D10DDI_DESTROYDEPTHSTENCILVIEW destroy)
{
    D3D11DDI_DEVICEFUNCS table = {0};
    osvgpu_set_dsv_callbacks_11(&table);
    table.pfnDestroyDepthStencilView = destroy;
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *saved_core = device->core_callbacks;
    const HRESULT saved_error = device->last_error;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_resource11};
    device->core_callbacks = &core;
    device->last_error = S_OK;
    resource11_errors = 0;

    osvgpu_umd_resource depth = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
        .bind_flags = D3D10_DDI_BIND_DEPTH_STENCIL, .format = DXGI_FORMAT_D24_UNORM_S8_UINT,
        .desc = {.format = DXGI_FORMAT_D24_UNORM_S8_UINT, .flags = OSVGPU_UMD_RESOURCE_DEPTH},
    };
    const D3D11DDIARG_CREATEDEPTHSTENCILVIEW valid = {
        .hDrvResource = {&depth}, .Format = depth.format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = {.ArraySize = 1},
    };
    const D3D10DDIARG_CREATEDEPTHSTENCILVIEW legacy = {
        .hDrvResource = {&depth}, .Format = depth.format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = {.ArraySize = 1},
    };
    SYSTEM_INFO system;
    GetSystemInfo(&system);
    BYTE *pages = VirtualAlloc(NULL, (SIZE_T)system.dwPageSize * 2,
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    assert(pages);
    DWORD old_protection;
    assert(VirtualProtect(pages + system.dwPageSize, system.dwPageSize,
        PAGE_NOACCESS, &old_protection));
    D3D11DDIARG_CREATEDEPTHSTENCILVIEW *desc =
        (void *)(pages + system.dwPageSize - sizeof(*desc));
    memcpy(desc, &valid, sizeof(*desc));

    struct {
        UINT64 before;
        osvgpu_umd_dsv view;
        UINT64 after;
    } output = {.before = 0x1122334455667788ull, .after = 0x8877665544332211ull};
    const D3D10DDI_HDEPTHSTENCILVIEW view = {&output.view};
    const D3D10DDI_HRTDEPTHSTENCILVIEW runtime = {0};
    osvgpu_umd_dsv control;
    const D3D10DDI_HDEPTHSTENCILVIEW control_handle = {&control};
    osvgpu_umd_dsv *const original_head = device->depth_views;
    const UINT backings[] = {OSVGPU_UMD_RESOURCE_DEPTH, OSVGPU_UMD_RESOURCE_D24S8_4X};
    for (UINT i = 0; i < ARRAYSIZE(backings); ++i) {
        depth.desc.flags = backings[i];
        assert(legacy_size(handle, &legacy) == sizeof(control));
        legacy_create(handle, &legacy, control_handle, runtime);
        assert(device->depth_views == &control && control.next == original_head);
        assert(table.pfnCalcPrivateDepthStencilViewSize(handle, desc) == sizeof(output.view));
        assert(device->depth_views == &control && !resource11_errors);
        table.pfnCreateDepthStencilView(handle, desc, view, runtime);
        assert(device->depth_views == &output.view && output.view.next == &control);
        assert(output.view.resource == &depth && output.view.resource == control.resource);
        assert(!memcmp(desc, &valid, sizeof(*desc)));
        table.pfnDestroyDepthStencilView(handle, view);
        assert(device->depth_views == &control);
        table.pfnDestroyDepthStencilView(handle, control_handle);
        assert(device->depth_views == original_head && !resource11_errors);
    }

    depth.desc.flags = OSVGPU_UMD_RESOURCE_DEPTH;
    osvgpu_umd_resource unbound = depth, unallocated = depth, foreign = depth;
    osvgpu_umd_resource color = depth, texture1d = depth;
    unbound.bind_flags = 0;
    unallocated.allocated = FALSE;
    foreign.device = NULL;
    color.desc.flags = 0;
    texture1d.texture_1d = TRUE;
    D3D11DDIARG_CREATEDEPTHSTENCILVIEW bad[] = {
        valid, valid, valid, valid, valid, valid, valid, valid, valid, valid, valid,
        valid, valid, valid, valid, valid, valid, valid, valid, valid, valid, valid,
    };
    bad[0].Flags = D3D11_DDI_CREATE_DSV_READ_ONLY_DEPTH;
    bad[1].Flags = D3D11_DDI_CREATE_DSV_READ_ONLY_STENCIL;
    bad[2].Flags = D3D11_DDI_CREATE_DSV_FLAG_MASK;
    bad[3].Flags = 0x80000000u;
    bad[4].ResourceDimension = D3D10DDIRESOURCE_TEXTURE1D;
    bad[5].ResourceDimension = D3D10DDIRESOURCE_TEXTURECUBE;
    bad[6].ResourceDimension = D3D10DDIRESOURCE_TEXTURE3D;
    bad[7].ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    bad[8].ResourceDimension = (D3D10DDIRESOURCE_TYPE)0;
    bad[9].Format = DXGI_FORMAT_D32_FLOAT;
    bad[10].Format = DXGI_FORMAT_R24G8_TYPELESS;
    bad[11].Tex2D.MipSlice = 1;
    bad[12].Tex2D.FirstArraySlice = 1;
    bad[13].Tex2D.ArraySize = 0;
    bad[14].Tex2D.ArraySize = UINT_MAX;
    bad[15].hDrvResource.pDrvPrivate = &unbound;
    bad[16].hDrvResource.pDrvPrivate = &unallocated;
    bad[17].hDrvResource.pDrvPrivate = &foreign;
    bad[18].hDrvResource.pDrvPrivate = &color;
    bad[19].hDrvResource.pDrvPrivate = &texture1d;
    bad[20].hDrvResource.pDrvPrivate = NULL;
    osvgpu_umd_resource invalid_4x = depth;
    invalid_4x.desc.flags = OSVGPU_INTERNAL_D3D_MSAA_EXTENDED ?
        OSVGPU_UMD_RESOURCE_DEPTH_8X : OSVGPU_UMD_RESOURCE_DEPTH_4X;
    invalid_4x.desc.format = OSVGPU_INTERNAL_D3D_MSAA_EXTENDED ?
        DXGI_FORMAT_D16_UNORM : DXGI_FORMAT_D32_FLOAT;
    bad[21].hDrvResource.pDrvPrivate = &invalid_4x;
    bad[21].Format = invalid_4x.desc.format;

    legacy_create(handle, &legacy, control_handle, runtime);
    assert(device->depth_views == &control && !resource11_errors);
    BYTE sentinel[sizeof(output.view)];
    memset(sentinel, 0xa5, sizeof(sentinel));
    memcpy(&output.view, sentinel, sizeof(sentinel));
    for (UINT i = 0; i <= ARRAYSIZE(bad); ++i) {
        const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *invalid = NULL;
        if (i < ARRAYSIZE(bad)) {
            memcpy(desc, &bad[i], sizeof(*desc));
            invalid = desc;
        }
        assert(table.pfnCalcPrivateDepthStencilViewSize(handle, invalid) == (SIZE_T)-1);
        assert(resource11_errors == i && device->last_error == (i ? E_INVALIDARG : S_OK));
        table.pfnCreateDepthStencilView(handle, invalid, view, runtime);
        assert(resource11_errors == i + 1 && resource11_error == E_INVALIDARG);
        assert(device->depth_views == &control && control.next == original_head);
        assert(!memcmp(&output.view, sentinel, sizeof(sentinel)));
        assert(!invalid || !memcmp(desc, &bad[i], sizeof(*desc)));
    }
    memcpy(desc, &valid, sizeof(*desc));
    table.pfnCreateDepthStencilView(handle, desc, (D3D10DDI_HDEPTHSTENCILVIEW){0}, runtime);
    assert(resource11_errors == ARRAYSIZE(bad) + 2 && resource11_error == E_INVALIDARG);
    const D3D10DDI_HDEVICE invalid_device = {0};
    assert(table.pfnCalcPrivateDepthStencilViewSize(invalid_device, desc) == (SIZE_T)-1);
    table.pfnCreateDepthStencilView(invalid_device, desc, view, runtime);
    assert(resource11_errors == ARRAYSIZE(bad) + 2);
    assert(!memcmp(&output.view, sentinel, sizeof(sentinel)));
    assert(!memcmp(desc, &valid, sizeof(*desc)));
    assert(device->depth_views == &control);
    D3D10DDIARG_CREATEDEPTHSTENCILVIEW invalid_legacy = legacy;
    invalid_legacy.Tex2D.MipSlice = 1;
    assert(legacy_size(handle, &invalid_legacy) == (SIZE_T)-1);
    legacy_create(handle, &invalid_legacy, view, runtime);
    assert(resource11_errors == ARRAYSIZE(bad) + 3 &&
        resource11_error == D3DDDIERR_DEVICEREMOVED);
    assert(!memcmp(&output.view, sentinel, sizeof(sentinel)));
    assert(device->depth_views == &control && control.next == original_head);
    table.pfnDestroyDepthStencilView(handle, control_handle);
    assert(device->depth_views == original_head);
    assert(output.before == 0x1122334455667788ull && output.after == 0x8877665544332211ull);
    assert(VirtualFree(pages, 0, MEM_RELEASE));
    device->core_callbacks = saved_core;
    device->last_error = saved_error;
}

static void test_dxgi_flip_table(PFND3D10DDI_OPENADAPTER open_adapter)
{
    const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_msaa};
    D3D10_2DDI_ADAPTERFUNCS adapter_funcs;
    D3D10DDIARG_OPENADAPTER open = {
        .hRTAdapter = {(HANDLE)1}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs_2 = &adapter_funcs,
    };
    assert(open_adapter(&open) == S_OK);
    UINT64 versions[4] = {0};
    UINT count = ARRAYSIZE(versions);
    assert(adapter_funcs.pfnGetSupportedVersions(open.hAdapter, &count, versions) == S_OK);
#if OSVGPU_EXPERIMENTAL_D3D10_1
    assert(count == 4 && versions[0] == D3D10_1_7_DDI_SUPPORTED &&
           versions[1] == D3D10_1_DDI_SUPPORTED);
#else
    assert(count == 2);
#endif
    assert(versions[count - 2] == D3D10_0_7_DDI_SUPPORTED &&
           versions[count - 1] == D3D10_0_DDI_SUPPORTED);

    D3D11DDI_3DPIPELINESUPPORT_CAPS pipeline = {0};
    D3D10_2DDIARG_GETCAPS caps = {
        .Type = D3D11DDICAPS_3DPIPELINESUPPORT, .pData = &pipeline, .DataSize = sizeof(pipeline),
    };
    assert(adapter_funcs.pfnGetCaps(open.hAdapter, &caps) == S_OK);
    assert(pipeline.Caps == D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(
#if OSVGPU_EXPERIMENTAL_D3D10_1
        D3D11DDI_3DPIPELINELEVEL_10_1
#else
        D3D11DDI_3DPIPELINELEVEL_10_0
#endif
    ));

    const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate_msaa, .pfnDeallocateCb = deallocate_msaa,
        .pfnRenderCb = render_msaa, .pfnLockCb = lock_msaa, .pfnUnlockCb = unlock_msaa,
        .pfnCreateContextCb = create_msaa_context, .pfnDestroyContextCb = destroy_msaa_context,
        .pfnCreatePagingQueueCb = create_msaa_queue, .pfnDestroyPagingQueueCb = destroy_msaa_queue,
        .pfnMakeResidentCb = resident_msaa, .pfnEvictCb = evict_msaa,
        .pfnEscapeCb = unexpected_msaa_escape,
        .pfnWaitForSynchronizationObjectFromCpuCb = unexpected_msaa_wait,
    };
    D3D11DDI_DEVICEFUNCS rejected_table;
    unsigned char sentinel[sizeof(rejected_table)];
    memset(sentinel, 0xa5, sizeof(sentinel));
    memcpy(&rejected_table, sentinel, sizeof(rejected_table));
    osvgpu_umd_device rejected_device = {0};
    const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = error_resource11};
    /* Everything else is in order, so only the interface can be refused. */
    D3D10DDIARG_CREATEDEVICE rejected = {
        .Interface = D3D11_0_DDI_INTERFACE_VERSION,
        .Version = (UINT)D3D11_0_DDI_SUPPORTED | VISTA_GOLD_PRODUCT_VER,
        .hRTDevice = {(HANDLE)2}, .hDrvDevice = {&rejected_device},
        .pKTCallbacks = &callbacks, .p11DeviceFuncs = &rejected_table,
        .pUMCallbacks = &core,
    };
    assert(adapter_funcs.pfnCreateDevice(open.hAdapter, &rejected) == DXGI_ERROR_UNSUPPORTED);
    assert(!memcmp(&rejected_table, sentinel, sizeof(rejected_table)));
    assert(!rejected_device.magic);
    const D3D10DDI_CORELAYER_DEVICECALLBACKS empty_core = {0};
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *const missing_core[] = {NULL, &empty_core};
    DXGI_DDI_BASE_CALLBACKS dxgi_callbacks = {.pfnPresentCb = table_present_cb};
    const UINT runtime_versions[] = {VISTA_GOLD_PRODUCT_VER,
        VISTA_GOLD_PRODUCT_VER | DXGI_RESOLVE_SHARED_RESOURCE};
    for (UINT i = 0; i < count; ++i) {
        for (UINT j = 0; j < ARRAYSIZE(runtime_versions); ++j) {
            osvgpu_umd_device device;
            D3D10DDI_DEVICEFUNCS funcs = {0};
            D3D10_1DDI_DEVICEFUNCS funcs_10_1 = {0};
            DXGI1_3_DDI_BASE_FUNCTIONS dxgi = {0};
            D3D10DDIARG_CREATEDEVICE create = {
                .hRTDevice = {(HANDLE)2}, .hDrvDevice = {&device}, .pKTCallbacks = &callbacks,
                .Interface = (UINT)(versions[i] >> 32),
                .Version = (UINT)versions[i] | runtime_versions[j], .pDeviceFuncs = &funcs,
                .DXGIBaseDDI = {.pDXGIBaseCallbacks = &dxgi_callbacks,
                    .pDXGIDDIBaseFunctions = (DXGI_DDI_BASE_FUNCTIONS *)&dxgi},
            };
            const BOOL use_10_1 = create.Interface == D3D10_1_DDI_INTERFACE_VERSION ||
                create.Interface == D3D10_1_7_DDI_INTERFACE_VERSION;
            if (use_10_1)
                create.p10_1DeviceFuncs = &funcs_10_1;
            assert(!IS_DXGI1_2_BASE_FUNCTIONS(create.Interface, create.Version));
            assert(!IS_DXGI1_3_BASE_FUNCTIONS(create.Interface, create.Version));
            if (j == 0) {
                unsigned char device_sentinel[sizeof(device)];
                unsigned char funcs_sentinel[sizeof(funcs_10_1)];
                unsigned char dxgi_sentinel[sizeof(dxgi)];
                const size_t funcs_size = use_10_1 ? sizeof(funcs_10_1) : sizeof(funcs);
                memset(device_sentinel, 0xa5, sizeof(device_sentinel));
                memset(funcs_sentinel, 0xa5, sizeof(funcs_sentinel));
                memset(dxgi_sentinel, 0xa5, sizeof(dxgi_sentinel));
                memcpy(&device, device_sentinel, sizeof(device));
                memcpy(create.pDeviceFuncs, funcs_sentinel, funcs_size);
                memcpy(&dxgi, dxgi_sentinel, sizeof(dxgi));
                for (UINT k = 0; k < ARRAYSIZE(missing_core); ++k) {
                    create.pUMCallbacks = missing_core[k];
                    assert(adapter_funcs.pfnCreateDevice(open.hAdapter, &create) == DXGI_ERROR_UNSUPPORTED);
                    assert(!memcmp(&device, device_sentinel, sizeof(device)));
                    assert(!memcmp(create.pDeviceFuncs, funcs_sentinel, funcs_size));
                    assert(!memcmp(&dxgi, dxgi_sentinel, sizeof(dxgi)));
                }
                test_dynamic_discard(open.hAdapter, adapter_funcs.pfnCreateDevice, create, use_10_1);
                test_upload_ring(open.hAdapter, adapter_funcs.pfnCreateDevice, create, use_10_1);
                memset(&dxgi, 0, sizeof(dxgi));
            }
            create.pUMCallbacks = &core;
            assert(adapter_funcs.pfnCreateDevice(open.hAdapter, &create) == S_OK);
            assert(dxgi.pfnPresent && dxgi.pfnBlt && dxgi.pfnGetGammaCaps &&
                   dxgi.pfnSetDisplayMode && dxgi.pfnSetResourcePriority &&
                   dxgi.pfnQueryResourceResidency && dxgi.pfnRotateResourceIdentities);
            assert(!!dxgi.pfnResolveSharedResource == (j != 0));
            assert(!dxgi.pfnBlt1 && !dxgi.pfnPresent1 && !dxgi.pfnPresentMultiplaneOverlay);

            osvgpu_umd_resource source = {
                .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device,
                .allocated = TRUE, .resident = TRUE, .allocation = 501,
                .desc = {.format = DXGI_FORMAT_B8G8R8A8_UNORM},
            };
            DXGI_DDI_ARG_PRESENT present = {
                .hDevice = (DXGI_DDI_HDEVICE)(ULONG_PTR)&device,
                .hSurfaceToPresent = (DXGI_DDI_HRESOURCE)(ULONG_PTR)&source,
                .pDXGIContext = &table_presents, .Flags.Flip = 1,
            };
            assert(dxgi.pfnPresent(&present) == S_OK && table_presents == i * 2 + j + 1);
            if (j == 0) {
                test_d3d11_om_slot(use_10_1 ? funcs_10_1.pfnSetRenderTargets : funcs.pfnSetRenderTargets);
                test_d3d11_dsv_slots(create.hDrvDevice,
                    use_10_1 ? funcs_10_1.pfnCalcPrivateDepthStencilViewSize : funcs.pfnCalcPrivateDepthStencilViewSize,
                    use_10_1 ? funcs_10_1.pfnCreateDepthStencilView : funcs.pfnCreateDepthStencilView,
                    use_10_1 ? funcs_10_1.pfnDestroyDepthStencilView : funcs.pfnDestroyDepthStencilView);
                test_d3d11_srv_slots(create.hDrvDevice, &funcs, use_10_1 ? &funcs_10_1 : NULL);
                test_d3d11_resource_slots(create.hDrvDevice,
                    use_10_1 ? funcs_10_1.pfnCalcPrivateResourceSize : funcs.pfnCalcPrivateResourceSize,
                    use_10_1 ? funcs_10_1.pfnCreateResource : funcs.pfnCreateResource,
                    use_10_1 ? funcs_10_1.pfnDestroyResource : funcs.pfnDestroyResource,
                    use_10_1 ? funcs_10_1.pfnSoSetTargets : funcs.pfnSoSetTargets);
            }
#if OSVGPU_EXPERIMENTAL_D3D10_1
            if (use_10_1)
                test_d3d11_shared_slots(&funcs_10_1, create.hDrvDevice);
            else
#endif
                funcs.pfnDestroyDevice(create.hDrvDevice);
            printf("DXGI interface=%#x version=%#x resolve=%u PresentCb dest=0\n",
                create.Interface, create.Version, !!dxgi.pfnResolveSharedResource);
        }
    }
    assert(adapter_funcs.pfnCloseAdapter(open.hAdapter) == S_OK);
    puts("CreateDevice rejected missing SetErrorCb and preserved all output buffers");
    puts("Published dynamic discard slots passed submit, busy, lock ownership and teardown checks");
    puts("WDK 11.0 OM slot accepts null UAVs and preserves bindings on rejection");
    puts("WDK 11.0 DSV slots match live 10.x D24S8 views and preserve output on rejection");
    puts("WDK 11.0 SRV slots match live 10.x views and preserve output on rejection");
    puts("WDK 11.0 resource slots match live 10.x initialization and reject unsupported descriptors");
}

/* ANGLE's WebGL depth buffer: a typeless 24/8 depth resource bound for depth
 * and, optionally, as a shader resource (card #48). */
static void test_typeless_depth_buffer(void)
{
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC};
    const D3D10DDI_HDEVICE handle = {&device};
    const D3D10DDI_MIPINFO mip = {.TexelWidth = 160, .TexelHeight = 120, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .Format = DXGI_FORMAT_R24G8_TYPELESS,
        .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
        .BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL | D3D10_DDI_BIND_SHADER_RESOURCE,
    };
    const SIZE_T size = sizeof(osvgpu_umd_resource);
    assert(osvgpu_resource_admission(handle, &args) == size);
    args.BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL;
    assert(osvgpu_resource_admission(handle, &args) == size);
    const UINT refused_binds[] = {
        0, D3D10_DDI_BIND_SHADER_RESOURCE,
        D3D10_DDI_BIND_DEPTH_STENCIL | D3D10_DDI_BIND_RENDER_TARGET,
    };
    for (UINT i = 0; i < ARRAYSIZE(refused_binds); ++i) {
        args.BindFlags = refused_binds[i];
        assert(osvgpu_resource_admission(handle, &args) == OSVGPU_REFUSED_SIZE);
    }
    args.BindFlags = D3D10_DDI_BIND_DEPTH_STENCIL | D3D10_DDI_BIND_SHADER_RESOURCE;
    args.Usage = D3D10_DDI_USAGE_DYNAMIC;
    assert(osvgpu_resource_admission(handle, &args) == OSVGPU_REFUSED_SIZE);
    args.Usage = D3D10_DDI_USAGE_DEFAULT;
    args.SampleDesc.Count = 4;
    assert(osvgpu_resource_admission(handle, &args) == OSVGPU_REFUSED_SIZE);
    args.SampleDesc.Count = 1;
    args.MipLevels = 2;
    assert(osvgpu_resource_admission(handle, &args) == OSVGPU_REFUSED_SIZE);
    args.MipLevels = 1;
    args.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
    assert(osvgpu_resource_admission(handle, &args) == OSVGPU_REFUSED_SIZE);
    args.MiscFlags = 0;
    /* The typed depth format gains no shader-resource flag. */
    args.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    assert(osvgpu_resource_admission(handle, &args) == OSVGPU_REFUSED_SIZE);
    /* The stencil readback resource is unchanged. */
    args.Format = DXGI_FORMAT_R24G8_TYPELESS;
    args.Usage = D3D10_DDI_USAGE_STAGING;
    args.BindFlags = 0;
    args.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    assert(osvgpu_resource_admission(handle, &args) == size);

    osvgpu_umd_resource buffer = {
        .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = &device, .allocated = TRUE,
        .bind_flags = D3D10_DDI_BIND_DEPTH_STENCIL | D3D10_DDI_BIND_SHADER_RESOURCE,
        .format = DXGI_FORMAT_D24_UNORM_S8_UINT, .allocation = 2,
        .desc = {.format = DXGI_FORMAT_D24_UNORM_S8_UINT, .flags = OSVGPU_UMD_RESOURCE_DEPTH},
    };
    D3D10DDIARG_CREATESHADERRESOURCEVIEW view = {
        .hDrvResource = {&buffer}, .Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipLevels = 1, .ArraySize = 1},
    };
    assert(osvgpu_calc_srv_impl(handle, &view, FALSE) == sizeof(osvgpu_umd_srv));
    view.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    assert(osvgpu_calc_srv_impl(handle, &view, FALSE) == OSVGPU_REFUSED_SIZE);
    view.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    assert(osvgpu_calc_srv_impl(handle, &view, FALSE) == OSVGPU_REFUSED_SIZE);
    view.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    view.Tex2D.MipLevels = 2;
    assert(osvgpu_calc_srv_impl(handle, &view, FALSE) == OSVGPU_REFUSED_SIZE);
    view.Tex2D.MipLevels = 1;
    view.Tex2D.ArraySize = 2;
    assert(osvgpu_calc_srv_impl(handle, &view, FALSE) == OSVGPU_REFUSED_SIZE);

    /* A draw whose shader reads that view is refused, not encoded. */
    osvgpu_umd_srv bound = {
        .device = &device, .resource = &buffer, .format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS,
        .mip_count = 1, .layer_count = 1,
    };
    osvgpu_umd_shader pixel = {0};
    pixel.program.srv_mask[0] = 1;
    device.shaders[0] = &pixel;
    device.shader_resources[1][0] = &bound;
    struct osvgpu_draw_textures textures;
    /* Another allocation, so the feedback-loop check is not what refuses. */
    osvgpu_umd_resource *resources[8] = {0}, target = {.allocation = 3};
    UINT references = 0;
    BOOL active = FALSE;
    assert(osvgpu_draw_textures(&device, &textures, resources, &references, &target, 0,
                                &active) == DXGI_ERROR_UNSUPPORTED);
    assert(active && !references && device.refusal_line);
}

#if OSVGPU_INTERNAL_STREAM_OUTPUT
#include "test_umd_so.inc"
#endif

int main(int argc, char **argv)
{
#if OSVGPU_INTERNAL_STREAM_OUTPUT
    if (argc == 2 && !strcmp(argv[1], "--queries")) {
        test_event_query();
        test_counted_queries();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--stream-output")) {
        test_so_capture_and_draw_auto();
        return 0;
    }
#endif
    /* First: it registers the provider, whose handle later tests replace. */
    test_upload_event();
#if OSVGPU_INTERNAL_DESKTOP_DUPLICATION
    test_desktop_frame_copy();
    test_desktop_fp16_open_copy();
#endif
    test_typeless_depth_buffer();
    test_empty_texture_slot();
    test_refused_render_residency_retry();
    if (argc == 3 && !strcmp(argv[1], "--d3d11-uav-clear")) {
        HMODULE umd = LoadLibraryExA(argv[2], NULL,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!umd) {
            fprintf(stderr, "LoadLibraryEx failed for %s: %lu\n", argv[2], GetLastError());
            return 2;
        }
        char loaded[4096];
        DWORD length = GetModuleFileNameA(umd, loaded, sizeof(loaded));
        assert(length && length < sizeof(loaded));
        printf("LoadedUmdPath=%s\n", loaded);
        test_d3d11_clear_uav_uint();
        test_d3d11_clear_uav_float();
        assert(FreeLibrary(umd));
        return 0;
    }
    if (argc == 3 && !strcmp(argv[1], "--d3d11-uav-create")) {
        HMODULE umd = LoadLibraryExA(argv[2], NULL,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!umd) return 2;
        test_d3d11_uav_r16_creation();
        assert(FreeLibrary(umd));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--texture1d")) {
        texture1d_fixture = TRUE;
        test_tutorial07_draw();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--shared-format-parity")) {
        setvbuf(stdout, NULL, _IONBF, 0);
        puts("SharedHandoff=simulated-runtime CallbackSource=linked-umd");
        test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM, OpenAdapter10, FALSE);
        test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, OpenAdapter10, FALSE);
        return 0;
    }
#if OSVGPU_INTERNAL_GEOMETRY_DRAW
    if ((argc == 5 || argc == 6) && !strcmp(argv[1], "--geometry")) {
        test_geometry_draw(argv[2], argv[3], argv[4], argc == 6 ? argv[5] : NULL);
        return 0;
    }
#endif
    const BOOL flip_table = argc == 3 && !strcmp(argv[1], "--dxgi-flip-table");
    const BOOL staging_busy_10_1 = argc == 3 && !strcmp(argv[1], "--staging-busy-10.1");
    const BOOL array_10_1 = argc == 3 && !strcmp(argv[1], "--array-sample-10.1");
    array_sampling = array_10_1 || (argc == 3 && !strcmp(argv[1], "--array-sample-10.0"));
    const BOOL subresources_10_1 = array_10_1 ||
        (argc == 3 && !strcmp(argv[1], "--staging-subresources-10.1"));
    const BOOL subresources = array_sampling || subresources_10_1 ||
        (argc == 3 && !strcmp(argv[1], "--staging-subresources-10.0"));
    const BOOL off_10_1 = argc == 3 && !strcmp(argv[1], "--rgba8-4x-off-10.1");
    const BOOL compiled_bgra8_10_0 = argc == 3 && !strcmp(argv[1], "--bgra8-4x-compiled-10.0");
    const BOOL compiled_10_0 = compiled_bgra8_10_0 ||
        (argc == 3 && !strcmp(argv[1], "--rgba8-4x-compiled-10.0"));
    const BOOL compiled_bgra8 = compiled_bgra8_10_0 ||
        (argc == 3 && !strcmp(argv[1], "--bgra8-4x-compiled"));
    const BOOL release_10_1 = argc == 3 && !strcmp(argv[1], "--rgba8-4x-release-10.1");
    const BOOL production_10_0 = argc == 3 && !strcmp(argv[1], "--rgba8-production-10.0");
    const BOOL shared_format = argc == 3 && !strcmp(argv[1], "--shared-format-parity");
    if (argc == 3 && (shared_format || flip_table || off_10_1 || compiled_10_0 || compiled_bgra8 || release_10_1 || production_10_0 || subresources || staging_busy_10_1 || !strcmp(argv[1], "--rgba8-4x-on") ||
            !strcmp(argv[1], "--rgba8-4x-off") ||
            !strcmp(argv[1], "--rgba8-4x-release") ||
            !strcmp(argv[1], "--rgba8-production") ||
            !strcmp(argv[1], "--rgba8-4x-compiled"))) {
        msaa_compiled = compiled_10_0 || compiled_bgra8 || !strcmp(argv[1], "--rgba8-4x-compiled");
        if (compiled_bgra8) msaa_format = DXGI_FORMAT_B8G8R8A8_UNORM;
        msaa_release = production_10_0 || !strcmp(argv[1], "--rgba8-production");
        const BOOL enabled = msaa_compiled || !strcmp(argv[1], "--rgba8-4x-on");
        const BOOL request = enabled || msaa_release || release_10_1 || !strcmp(argv[1], "--rgba8-4x-release");
        const BOOL use_10_1 = off_10_1 || release_10_1 || staging_busy_10_1 || subresources_10_1 ||
            (msaa_compiled && !compiled_10_0) || (msaa_release && !production_10_0);
        /* The default DLL must advertise 4x with the override absent. */
        const WCHAR *qualify = !strcmp(argv[1], "--rgba8-4x-on") ? NULL : request ? L"1" : L"0";
        assert(SetEnvironmentVariableW(L"OSVGPU_RGBA8_4X_QUALIFY", qualify));
        HMODULE umd = LoadLibraryExA(argv[2], NULL,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!umd) {
            fprintf(stderr, "LoadLibraryEx failed for %s: %lu\n", argv[2], GetLastError());
            return 2;
        }
        char loaded[4096];
        DWORD length = GetModuleFileNameA(umd, loaded, sizeof(loaded));
        assert(length && length < sizeof(loaded));
        printf("LoadedUmdPath=%s\n", loaded);
        FARPROC address = GetProcAddress(umd,
            (flip_table || use_10_1) ? "OpenAdapter10_2" : "OpenAdapter10");
        PFND3D10DDI_OPENADAPTER open_adapter;
        assert(address && sizeof(address) == sizeof(open_adapter));
        memcpy(&open_adapter, &address, sizeof(open_adapter));
        if (shared_format) {
            puts("SharedHandoff=simulated-runtime CallbackSource=loaded-umd");
            test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM, open_adapter, FALSE);
            test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, open_adapter, FALSE);
            test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_TYPELESS, open_adapter, FALSE);
            test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, open_adapter, TRUE);
        } else if (flip_table)
            test_dxgi_flip_table(open_adapter);
        else {
            test_internal_rgba8_4x(open_adapter, enabled, staging_busy_10_1, subresources, use_10_1);
            if (!strcmp(argv[1], "--rgba8-4x-on")) test_bgra8_4x_callbacks(open_adapter);
        }
        assert(FreeLibrary(umd));
        if (!strcmp(argv[1], "--rgba8-4x-on")) {
            /* The installed compiler's scratch import still points into this DLL. */
            HMODULE retained = GetModuleHandleA(loaded);
            assert(retained == umd);
            puts("Compiler scratch wrapper's UMD survived FreeLibrary");
        }
        return 0;
    }
    if (argc != 1) {
        fprintf(stderr, "Usage: %s [--shared-format-parity|--dxgi-flip-table|--bgra8-4x-compiled|--bgra8-4x-compiled-10.0|--rgba8-4x-on|--rgba8-4x-off|--rgba8-4x-off-10.1|--rgba8-4x-release|--rgba8-4x-release-10.1|--rgba8-4x-compiled|--rgba8-4x-compiled-10.0|--rgba8-production|--rgba8-production-10.0|--staging-busy-10.1|--staging-subresources-10.0|--staging-subresources-10.1|--array-sample-10.0|--array-sample-10.1 <absolute-umd-path>]\n       %s --geometry <VS.dxbc> <GS.dxbc> <PS.dxbc> [unsupported-GS.dxbc]\n", argv[0], argv[0]);
        return 2;
    }
#if OSVGPU_EXPERIMENTAL_D3D10_1
    test_10_1_table();
#endif
    assert(osvgpu_viewport_pixel_edge(-1.0,64)==0);
    assert(osvgpu_viewport_pixel_edge(19.5,64)==19);
    assert(osvgpu_viewport_pixel_edge(19.75,64)==20);
    assert(osvgpu_viewport_pixel_edge(80.0,64)==64);
    test_tutorial07_draw();
    test_open_color_resource();
#if OSVGPU_INTERNAL_D3D9_HAL
    test_d3d9_shared_view();
#endif
    test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM, OpenAdapter10, FALSE);
    test_shared_lifetime(TRUE, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, OpenAdapter10, FALSE);
    test_shared_lifetime(FALSE, DXGI_FORMAT_B8G8R8A8_UNORM, OpenAdapter10, FALSE);
    test_dxgi_blt_shared();
    test_present_pitch();
    test_shared_view_layout();
    test_present_correlation();
    test_resource_copies();
    test_copy_only_textures();
    test_mip_resource_creation();
    test_d3d11_constructed_table();
    test_so_shader_declarations();
    test_default_stream_capture();
    test_d3d11_compute_prepare_callbacks();
    test_d3d11_clear_uav_uint();
    test_d3d11_clear_uav_float();
    test_d3d11_min_lod();
    test_rg32_blur_prerequisite();
    test_rg32_cascade_storage();
    test_tiled_color_creation();
    test_rgba8_sample_contract();
    assert(SetEnvironmentVariableW(L"OSVGPU_RGBA8_4X_QUALIFY", L"1"));
    test_internal_rgba8_4x(OpenAdapter10, OSVGPU_INTERNAL_RGBA8_4X, FALSE, FALSE, FALSE);
    test_bgra8_4x_callbacks(OpenAdapter10);
    test_depth_resource_admission();
    test_srgb_window_views();
    test_mip_copies();
    test_present_copy_order();
    test_umd_blend();
    test_bgra8_4x_profile();
    test_4x_depth_binding();
    test_umd_one_byte(DXGI_FORMAT_A8_UNORM);
    test_umd_one_byte(DXGI_FORMAT_R8_UNORM);
    test_umd_seen_resources();
    test_umd_hazards();
    test_texture_updates();
    test_one_byte_bytes(DXGI_FORMAT_A8_UNORM);
    test_one_byte_bytes(DXGI_FORMAT_R8_UNORM);
    test_one_byte_target_bytes(DXGI_FORMAT_A8_UNORM);
    test_one_byte_target_bytes(DXGI_FORMAT_R8_UNORM);
    test_one_row_linear_updates(DXGI_FORMAT_A8_UNORM, 1);
    test_one_row_linear_updates(DXGI_FORMAT_R8_UNORM, 1);
    test_one_row_linear_updates(DXGI_FORMAT_R8G8B8A8_UNORM, 4);
    test_one_row_linear_bc_updates();
    test_one_row_mip_updates();
    test_one_row_creation_data();
    test_one_row_creation_routes();
    test_bc1_unorm_immutable_refusals();
    test_bc_mip_creation_defaults();
    test_staging_1d();
    test_byte_mip_chains();
    test_card340_probe_shapes();
    test_staging_1d_writes();
    test_staging_rgba32f_2d();
    test_one_row_bc_mip_updates();
    test_copy_packet_marks_both();
    test_rotate_present_resources();
    test_rotate_bound_rtv(DXGI_FORMAT_B8G8R8A8_UNORM);
    test_rotate_bound_rtv(DXGI_FORMAT_R16G16B16A16_FLOAT);
    test_primary_resize_reopen();
    test_dxgi_residency();
    test_dxgi_blt_rejects_non_linear_color();
    test_dxgi_present_blt_pitch();
    test_event_query();
    test_counted_queries();
    test_extended_format_admission();
    test_present_resource();test_buffer_srv();test_bc_unorm_admission();test_index_binding();
    osvgpu_umd_device device={0};D3D10DDI_HDEVICE h={&device};
    D3DDDI_DEVICECALLBACKS callbacks={0};callbacks.pfnRenderCb=capture_render;
    osvgpu_umd_resource target={0},buffer={0};
    osvgpu_umd_shader vs={0},ps={0};osvgpu_umd_rtv rtv={0};
    osvgpu_umd_layout layout={0};osvgpu_umd_depth depth={0};osvgpu_umd_raster raster={0};
    unsigned char command[sizeof(struct osvgpu_wddm_textured_mrt_draw)];
    D3DDDI_ALLOCATIONLIST refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
    device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;device.context_created=TRUE;device.context=(HANDLE)1;
    UINT quality;
    D3D10DDI_DEVICEFUNCS query_table={0};
#define OSVGPU_DDI_COMMON(slot, callback) query_table.slot=callback;
#define OSVGPU_DDI_QUALIFIED(slot, callback)
#define OSVGPU_DDI_10_1(slot, callback)
#include "../src/um/osvgpu_umd_device_slots.inc"
#undef OSVGPU_DDI_10_1
#undef OSVGPU_DDI_QUALIFIED
#undef OSVGPU_DDI_COMMON
    assert(query_table.pfnCheckMultisampleQualityLevels);
    assert(query_table.pfnCheckFormatSupport);
    UINT support;
    query_table.pfnCheckFormatSupport(h, DXGI_FORMAT_D24_UNORM_S8_UINT, &support);
    assert(!(support & (D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD)));
    query_table.pfnCheckFormatSupport(h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, &support);
    assert(!(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET));
    /* An ordinary device reports no 4x format at all, depth included. */
    for(UINT format=1;format<=DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;format++){
        quality=UINT_MAX;
        query_table.pfnCheckMultisampleQualityLevels(h,(DXGI_FORMAT)format,4,&quality);
        assert(quality==0);
    }
    device.last_error=S_OK;
    query_table.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_D32_FLOAT,4,&quality);
    assert(quality==0);
    query_table.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,4,&quality);
    assert(quality==0);
    device.qualify_rgba8_4x=TRUE;
    query_table.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,4,&quality);
    assert(quality==1);
    query_table.pfnCheckMultisampleQualityLevels(h,DXGI_FORMAT_D24_UNORM_S8_UINT,4,&quality);
    assert(quality==1);
    query_table.pfnCheckFormatSupport(h, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, &support);
    assert(support & D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET);
    device.qualify_rgba8_4x=FALSE;
    const DXGI_FORMAT single_sample_formats[]={
        DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM,
        DXGI_FORMAT_R10G10B10A2_UNORM,
        DXGI_FORMAT_D16_UNORM,DXGI_FORMAT_D24_UNORM_S8_UINT,
        DXGI_FORMAT_D32_FLOAT,DXGI_FORMAT_D32_FLOAT_S8X24_UINT
    };
    for(size_t i=0;i<sizeof(single_sample_formats)/sizeof(single_sample_formats[0]);i++){
        osvgpu_check_multisample(h,single_sample_formats[i],1,&quality);
        assert(quality==1);
        osvgpu_check_multisample(h,single_sample_formats[i],2,&quality);
        assert(quality==0);
    }
    osvgpu_check_multisample(h,DXGI_FORMAT_UNKNOWN,1,&quality);
    assert(quality==0);
    const D3D10DDI_HDEVICE invalid_device={0};
    osvgpu_check_multisample(invalid_device,DXGI_FORMAT_D32_FLOAT,1,&quality);
    assert(quality==0);
    device.runtime_device.handle=&device;
    device.callbacks=&callbacks;device.command_buffer=command;device.command_buffer_size=sizeof(command);
    device.allocation_list=refs;device.allocation_list_size=35;device.sample_mask=UINT_MAX;
    device.depth_state=&depth;device.raster_state=&raster;depth.device=raster.device=&device;
    depth.magic=OSVGPU_DEPTH_MAGIC;raster.magic=OSVGPU_RASTER_MAGIC;
    raster.desc.FillMode=D3D10_DDI_FILL_SOLID;raster.desc.CullMode=D3D10_DDI_CULL_NONE;
    raster.desc.DepthClipEnable=TRUE;
    target.device=buffer.device=&device;target.allocated=buffer.allocated=TRUE;
    target.resident=buffer.resident=TRUE;target.allocation=100;buffer.allocation=103;
    target.desc.width=64;target.desc.height=32;target.desc.pitch=256;
    rtv.format=target.format=target.desc.format=DXGI_FORMAT_R8G8B8A8_UNORM;
    vs.native_status=ps.native_status=S_OK;vs.program.code_bytes=112;ps.program.code_bytes=256;
    vs.program.gprs=ps.program.gprs=24;
    vs.program_resource.device=ps.program_resource.device=&device;
    vs.program_resource.allocated=ps.program_resource.allocated=TRUE;
    vs.program_resource.resident=ps.program_resource.resident=TRUE;
    vs.program_resource.allocation=101;ps.program_resource.allocation=102;
    device.shaders[1]=&vs;device.shaders[0]=&ps;rtv.resource=&target;
    device.render_targets[0]=&rtv;device.render_target_count=1;device.viewport_count=1;
    device.viewports[0]=(D3D10_DDI_VIEWPORT){0,0,64,32,0,1};
    device.topology=D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    layout.count=2;layout.elements[0]=(D3D10DDIARG_INPUT_ELEMENT_DESC){0,0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,0};
    layout.elements[1]=(D3D10DDIARG_INPUT_ELEMENT_DESC){0,16,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,1};
    device.input_layout=&layout;device.vertex_buffers[0]=&buffer;device.vertex_strides[0]=32;
    /* SO reset must clear every trailing slot; active capture is not silently ignored. */
    osvgpu_umd_resource so={0};so.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    so.device=&device;so.allocated=TRUE;so.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;
    so.desc.width=256;so.bind_flags=D3D10_DDI_BIND_STREAM_OUTPUT;
    D3D10DDI_HRESOURCE sh[4]={{NULL},{NULL},{NULL},{&so}};
    UINT offsets[4]={0,0,16,UINT_MAX};
    osvgpu_so_targets(h,4,0,sh,offsets);
    assert(device.stream_outputs[3]==&so && device.stream_output_offsets[3]==UINT_MAX);
    assert(!osvgpu_draw_profile(&device));
    sh[0].pDrvPrivate=&so; offsets[0]=3;device.last_error=S_OK;osvgpu_so_targets(h,1,3,sh,offsets);
    assert(FAILED(device.last_error) && device.stream_outputs[3]==&so);
    offsets[0]=4;osvgpu_so_targets(h,1,3,sh,offsets);
    assert(device.stream_outputs[0]==&so && device.stream_output_offsets[0]==4);
    for(UINT i=1;i<4;i++)assert(!device.stream_outputs[i] && !device.stream_output_offsets[i]);
    osvgpu_so_targets(h,0,1,NULL,NULL);assert(osvgpu_draw_profile(&device));
    osvgpu_so_targets(h,1,0,sh,offsets);so.allocated=FALSE;
    osvgpu_destroy_resource(h,sh[0]);assert(!device.stream_outputs[0]);
    device.last_error=S_OK;
    D3D10DDI_HQUERY empty_query={NULL},unsupported_query={&so};
    osvgpu_set_predication(h,empty_query,TRUE);assert(device.last_error==S_OK);
    osvgpu_set_predication(h,empty_query,FALSE);assert(device.last_error==S_OK);
    osvgpu_umd_event_query pred = {.owner=&device,.type=D3D10DDI_QUERY_OCCLUSIONPREDICATE,.completion=(HANDLE)1,.samples=1};
    D3D10DDI_HQUERY ph = {&pred};
    osvgpu_set_predication(h,ph,TRUE);
    assert(device.predicate_skip);
    osvgpu_draw(h,3,0);
    assert(device.last_error==S_OK);
    osvgpu_set_predication(h,ph,FALSE);
    assert(!device.predicate_skip);
    osvgpu_set_text_filter_size(h,0,9);
    assert(device.text_filter_width==1 && device.text_filter_height==7);
    osvgpu_set_predication(h,unsupported_query,TRUE);assert(FAILED(device.last_error));
    device.last_error=S_OK;
    D3D10DDI_HSHADERRESOURCEVIEW empty_views[128]={{0}};
    osvgpu_set_resources(h,0,128,empty_views);assert(device.last_error==S_OK);
    osvgpu_set_resources(h,128,0,NULL);assert(device.last_error==S_OK);
    osvgpu_set_resources(h,127,2,empty_views);assert(FAILED(device.last_error));
    device.last_error=S_OK;
    osvgpu_set_resources(h,0,1,NULL);assert(FAILED(device.last_error));
    device.last_error=S_OK;empty_views[0].pDrvPrivate=&so;
    osvgpu_set_resources(h,0,1,empty_views);assert(FAILED(device.last_error));
    device.last_error=S_OK;
    osvgpu_umd_sampler sampler={0},foreign_sampler={0};
    D3D10_DDI_SAMPLER_DESC sampler_desc={0};
    sampler_desc.MinLOD=-2.0f;sampler_desc.MaxLOD=4.0f;
    sampler_desc.AddressU=D3D10_DDI_TEXTURE_ADDRESS_WRAP;
    sampler_desc.AddressV=D3D10_DDI_TEXTURE_ADDRESS_MIRROR;
    sampler_desc.AddressW=D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
    struct osvgpu_texture_sampler sampler_packet={0};
    assert(osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    assert(!sampler_packet.min_linear && sampler_packet.address_w==3);
    sampler_desc.Filter=D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR;
    assert(osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    assert(sampler_packet.min_linear && sampler_packet.mag_linear);
    struct osvgpu_texture_sampler packet_before=sampler_packet;
    sampler_desc.Filter=D3D10_DDI_FILTER_ANISOTROPIC;
    assert(!osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    assert(!memcmp(&packet_before,&sampler_packet,sizeof(packet_before)));
    sampler_desc.Filter=D3D10_DDI_FILTER_MIN_MAG_MIP_POINT;
    /* Binary32 neighbors of the first U4.8 clamp and signed bias half-step. */
    const FLOAT half_step[] = {0x1.fffffep-10f, 0x1p-9f, 0x1.000002p-9f};
    for (unsigned i = 0; i < ARRAYSIZE(half_step); ++i) {
        const INT expected = i != 0;
        sampler_desc.MinLOD = sampler_desc.MaxLOD = half_step[i];
        sampler_desc.MipLODBias = half_step[i];
        assert(osvgpu_sampler_packet(&sampler_desc, &sampler_packet));
        assert(sampler_packet.min_lod == (UINT)expected &&
               sampler_packet.max_lod == (UINT)expected &&
               sampler_packet.lod_bias == expected);
        sampler_desc.MipLODBias = -half_step[i];
        assert(osvgpu_sampler_packet(&sampler_desc, &sampler_packet));
        assert(sampler_packet.lod_bias == -expected);
    }
    sampler_desc.MinLOD = -2.0f;
    sampler_desc.MaxLOD = 4.0f;
    sampler_desc.MipLODBias=1.0f;assert(osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    assert(sampler_packet.lod_bias==256 && sampler_packet.mip_filter==1);
    sampler_desc.MipLODBias=0.0f;
    sampler_desc.MinLOD=1.0f;assert(osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    assert(sampler_packet.min_lod==256 && sampler_packet.max_lod==1024);
    sampler_desc.MinLOD=5.0f;assert(!osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    sampler_desc.MinLOD=-2.0f;sampler_desc.MaxLOD=3.402823466e38f;
    sampler_desc.MipLODBias=-1.25f;
    assert(osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    assert(sampler_packet.min_lod==0 && sampler_packet.max_lod==4095 && sampler_packet.lod_bias==-320);
    sampler_desc.MipLODBias=16.0f;assert(!osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    sampler_desc.MipLODBias=0.0f;sampler_desc.MaxLOD=4.0f;
    uint32_t nan_bits=0x7fc00000;memcpy(&sampler_desc.MinLOD,&nan_bits,4);
    assert(!osvgpu_sampler_packet(&sampler_desc,&sampler_packet));
    sampler_desc.MinLOD=-2.0f;
    /* The sampler DWM's Direct2D layer draws with (#15): linear min/mag, point
     * mip, a transparent black border on U and V, clamp on W. */
    D3D10_DDI_SAMPLER_DESC d2d_border={0};
    d2d_border.Filter=D3D10_DDI_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    d2d_border.AddressU=D3D10_DDI_TEXTURE_ADDRESS_BORDER;
    d2d_border.AddressV=D3D10_DDI_TEXTURE_ADDRESS_BORDER;
    d2d_border.AddressW=D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
    d2d_border.ComparisonFunc=D3D10_DDI_COMPARISON_NEVER;
    d2d_border.MaxLOD=3.402823466e38f;
    assert(osvgpu_sampler_packet(&d2d_border,&sampler_packet));
    assert(sampler_packet.address_u==4 && sampler_packet.address_v==4 &&
        sampler_packet.address_w==3 && sampler_packet.min_linear==1 &&
        sampler_packet.mag_linear==1 && sampler_packet.mip_filter==1);
    /* Opaque black and opaque white have address modes of their own, like
     * transparent black. Every other colour is named in the draw's table. */
    for(UINT bits=1;bits<16;++bits){
        D3D10_DDI_SAMPLER_DESC coloured=d2d_border;
        for(UINT component=0;component<4;++component)
            coloured.BorderColor[component]=(bits>>component)&1u?1.0f:0.0f;
        const UINT mode=bits==8?6:bits==15?7:OSVGPU_ADDRESS_BORDER_CUSTOM;
        assert(osvgpu_sampler_packet(&coloured,&sampler_packet));
        assert(sampler_packet.address_u==mode && sampler_packet.address_v==mode &&
            sampler_packet.address_w==3);
        coloured.AddressU=coloured.AddressV=D3D10_DDI_TEXTURE_ADDRESS_CLAMP;
        assert(osvgpu_sampler_packet(&coloured,&sampler_packet)); /* colour unused */
        assert(sampler_packet.address_u==3 && sampler_packet.address_v==3);
    }
    test_draw_border_colors();
    D3D10_DDI_SAMPLER_DESC mirror_once=d2d_border;
    mirror_once.AddressU=D3D10_DDI_TEXTURE_ADDRESS_MIRRORONCE;
    assert(osvgpu_sampler_packet(&mirror_once,&sampler_packet));
    assert(sampler_packet.address_u==5 && sampler_packet.address_v==4 &&
        sampler_packet.address_w==3);
    mirror_once.BorderColor[0]=1.0f; /* still a coloured border on V */
    assert(osvgpu_sampler_packet(&mirror_once,&sampler_packet));
    assert(sampler_packet.address_u==5 &&
        sampler_packet.address_v==OSVGPU_ADDRESS_BORDER_CUSTOM);
    {
        osvgpu_umd_sampler created;
        osvgpu_create_sampler(h,&d2d_border,(D3D10DDI_HSAMPLER){&created},(D3D10DDI_HRTSAMPLER){0});
        assert(created.packet_supported && created.packet.address_u==4);
    }
    D3D10DDI_HSAMPLER sampler_handle={&sampler};
    D3D10DDI_HRTSAMPLER runtime_sampler={0};
    assert(osvgpu_calc_private_sampler_size(h,&sampler_desc)==sizeof(sampler));
    osvgpu_create_sampler(h,&sampler_desc,sampler_handle,runtime_sampler);
    assert(sampler.device==&device && sampler.desc.MinLOD==-2.0f);
    sampler_desc.MinLOD=0;assert(sampler.desc.MinLOD==-2.0f);
    osvgpu_vs_samplers(h,15,1,&sampler_handle);
    osvgpu_set_samplers(h,2,1,&sampler_handle);
    osvgpu_gs_samplers(h,3,1,&sampler_handle);
    assert(device.samplers[0][15]==&sampler && !device.samplers[1][15]);
    assert(device.samplers[1][2]==&sampler && device.samplers[2][3]==&sampler);
    D3D10DDI_HSAMPLER invalid_batch[2]={{NULL},{&foreign_sampler}};
    osvgpu_set_samplers(h,2,2,invalid_batch);
    assert(FAILED(device.last_error) && device.samplers[1][2]==&sampler);
    device.last_error=S_OK;osvgpu_vs_samplers(h,16,1,&sampler_handle);
    assert(FAILED(device.last_error) && device.samplers[0][15]==&sampler);
    device.last_error=S_OK;osvgpu_vs_samplers(h,16,0,NULL);
    assert(device.last_error==S_OK);
    osvgpu_destroy_sampler(h,sampler_handle);
    assert(!sampler.device && !device.samplers[0][15] &&
        !device.samplers[1][2] && !device.samplers[2][3]);
    osvgpu_set_samplers(h,2,1,&sampler_handle);assert(FAILED(device.last_error));
    device.last_error=S_OK;
    D3D10DDI_MIPINFO texture_mip={0};
    texture_mip.TexelWidth=64;texture_mip.TexelHeight=32;
    texture_mip.TexelDepth=1;
    D3D10DDIARG_CREATERESOURCE texture_args={0};
    texture_args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    texture_args.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_args.Usage=D3D10_DDI_USAGE_DEFAULT;
    texture_args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    texture_args.MipLevels=1;texture_args.ArraySize=1;
    texture_args.SampleDesc.Count=1;texture_args.pMipInfoList=&texture_mip;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==sizeof(osvgpu_umd_resource));
    texture_args.BindFlags|=D3D10_DDI_BIND_RENDER_TARGET;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==sizeof(osvgpu_umd_resource));
    texture_args.BindFlags|=D3D10_DDI_BIND_DEPTH_STENCIL;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==(SIZE_T)-1);
    texture_args.BindFlags=0;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==sizeof(osvgpu_umd_resource));
    texture_args.Format=DXGI_FORMAT_R10G10B10A2_UNORM;
    texture_args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==sizeof(osvgpu_umd_resource));
    texture_args.BindFlags|=D3D10_DDI_BIND_PRESENT;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==(SIZE_T)-1);
    texture_args.BindFlags&=~D3D10_DDI_BIND_PRESENT;
    texture_args.MiscFlags=D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==(SIZE_T)-1);
    texture_args.MiscFlags=0;
    texture_args.Format=DXGI_FORMAT_R10G10B10A2_TYPELESS;
    assert(osvgpu_calc_private_resource_size(h,&texture_args)==(SIZE_T)-1);
    UINT format_support;
    osvgpu_check_format_support(h,DXGI_FORMAT_R10G10B10A2_UNORM,&format_support);
    assert(format_support==(D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
    osvgpu_umd_resource sampled={0};sampled.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    sampled.device=&device;sampled.allocated=TRUE;
    sampled.format=sampled.desc.format=DXGI_FORMAT_R8G8B8A8_UNORM;
    sampled.bind_flags=D3D10_DDI_BIND_SHADER_RESOURCE;
    D3D10DDIARG_CREATESHADERRESOURCEVIEW srv_args={0};
    srv_args.hDrvResource.pDrvPrivate=&sampled;
    srv_args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    srv_args.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    srv_args.Tex2D.MipLevels=1;srv_args.Tex2D.ArraySize=1;
    srv_args.Format=sampled.format=sampled.desc.format=DXGI_FORMAT_R10G10B10A2_UNORM;
    assert(osvgpu_calc_srv(h,&srv_args)==sizeof(osvgpu_umd_srv));
    srv_args.Format=DXGI_FORMAT_R10G10B10A2_UINT;
    assert(osvgpu_calc_srv(h,&srv_args)==(SIZE_T)-1);
    srv_args.Format=sampled.format=sampled.desc.format=DXGI_FORMAT_R8G8B8A8_UNORM;
    osvgpu_umd_srv view_a={0},view_b={0};
    D3D10DDI_HSHADERRESOURCEVIEW view_ha={&view_a},view_hb={&view_b};
    D3D10DDI_HRTSHADERRESOURCEVIEW view_runtime={0};
    assert(osvgpu_calc_srv(h,&srv_args)==sizeof(view_a));
    srv_args.Tex2D.MostDetailedMip=1;assert(osvgpu_calc_srv(h,&srv_args)==(SIZE_T)-1);
    srv_args.Tex2D.MostDetailedMip=0;
    osvgpu_create_srv(h,&srv_args,view_ha,view_runtime);
    osvgpu_create_srv(h,&srv_args,view_hb,view_runtime);
    osvgpu_vs_resources(h,127,1,&view_ha);osvgpu_set_resources(h,4,1,&view_hb);
    assert(device.shader_resources[0][127]==&view_a && !device.shader_resources[1][127]);
    D3D10DDI_HSHADERRESOURCEVIEW invalid_views[2]={{NULL},{&so}};
    osvgpu_set_resources(h,4,2,invalid_views);
    assert(FAILED(device.last_error) && device.shader_resources[1][4]==&view_b);
    device.last_error=S_OK;
    osvgpu_destroy_srv(h,view_ha);
    assert(!device.shader_resources[0][127] && device.srv_list==&view_b);
    osvgpu_set_resources(h,0,1,&view_ha);assert(FAILED(device.last_error));
    device.last_error=S_OK;
    sampled.allocated=FALSE;osvgpu_destroy_resource(h,srv_args.hDrvResource);
    assert(!view_b.resource && !device.shader_resources[1][4]);
    osvgpu_set_resources(h,4,1,&view_hb);assert(FAILED(device.last_error));
    device.last_error=S_OK;osvgpu_destroy_srv(h,view_hb);assert(!device.srv_list);
    test_device=&device;
    /* A compiled GS handle can bind, but must block packet submission. */
    osvgpu_umd_shader gs = {
        .magic=OSVGPU_SHADER_HANDLE_MAGIC, .device=&device,
        .stage=OSVGPU_SHADER_GEOMETRY, .native_status=S_OK,
    };
    osvgpu_bind_gs(h, (D3D10DDI_HSHADER){&gs});
    assert(device.shaders[OSVGPU_SHADER_GEOMETRY] == &gs);
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==0);
    osvgpu_bind_gs(h, (D3D10DDI_HSHADER){0});
    osvgpu_draw(h,3,2);assert(submitted==1 && device.last_error==S_OK && !device.render_pending);
    osvgpu_umd_resource index_resource={0};index_resource.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    index_resource.device=&device;index_resource.allocated=index_resource.resident=TRUE;
    index_resource.allocation=111;index_resource.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;
    index_resource.desc.width=64;index_resource.bind_flags=D3D10_DDI_BIND_INDEX_BUFFER;
    D3D10DDI_HRESOURCE index_handle={&index_resource},index_none={0};
    expect_indexed=TRUE;
    for(UINT i=0;i<2;i++){
        expected_index_format=i?DXGI_FORMAT_R32_UINT:DXGI_FORMAT_R16_UINT;
        expected_base_vertex=i?4:-3;
        osvgpu_index_buffer(h,index_handle,(DXGI_FORMAT)expected_index_format,4);
        osvgpu_draw_indexed(h,3,2,expected_base_vertex);
        assert(indexed_submitted==i+1 && !device.render_pending);
    }
    /* Single-instance entrypoints preserve index/base semantics and bounds. */
    for(UINT i=0;i<2;i++){
        expected_index_format=i?DXGI_FORMAT_R32_UINT:DXGI_FORMAT_R16_UINT;
        expected_base_vertex=i?4:-3;
        osvgpu_index_buffer(h,index_handle,(DXGI_FORMAT)expected_index_format,4);
        osvgpu_draw_indexed_instanced(h,3,1,2,expected_base_vertex,0);
        assert(indexed_submitted==3+i && device.last_error==S_OK);
    }
    osvgpu_draw_indexed_instanced(h,3,0,2,0,0);
    osvgpu_draw_indexed_instanced(h,0,99,2,0,99);
    assert(indexed_submitted==4 && device.last_error==S_OK);
    for(UINT i=0;i<2;i++){
        layout.elements[i].InputSlotClass=D3D10_DDI_INPUT_PER_INSTANCE_DATA;
        layout.elements[i].InstanceDataStepRate=1;
    }
    osvgpu_draw_indexed_instanced(h,3,1,2,expected_base_vertex,0);
    assert(indexed_submitted==5 && device.last_error==S_OK);
    for(UINT i=0;i<2;i++){
        layout.elements[i].InputSlotClass=D3D10_DDI_INPUT_PER_VERTEX_DATA;
        layout.elements[i].InstanceDataStepRate=0;
    }
    expect_indexed=FALSE;
    osvgpu_draw_instanced(h,3,1,2,0);
    assert(submitted==2 && device.last_error==S_OK);
    osvgpu_draw_instanced(h,3,0,2,0);
    assert(submitted==2 && device.last_error==S_OK);
    osvgpu_draw_instanced(h,3,1,2,1);
    assert(submitted==3 && device.last_error==S_OK);
    /* The indirect callbacks decode the synchronized runtime allocation and
     * submit the same packet as the direct entrypoints. */
    callbacks.pfnLockCb = lock_indirect;
    callbacks.pfnUnlockCb = unlock_indirect;
    osvgpu_umd_resource arguments = {0};
    arguments.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    arguments.device = &device;
    arguments.allocated = TRUE;
    arguments.allocation = 112;
    arguments.desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    arguments.desc.width = sizeof(indirect_bytes);
    arguments.usage = D3D10_DDI_USAGE_DEFAULT;
    arguments.misc_flags = D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    D3D10DDI_HRESOURCE indirect_handle = {&arguments};
    UINT plain_args[4] = {3, 1, 2, 1};
    memset(indirect_bytes, 0xa5, sizeof(indirect_bytes));
    memcpy(indirect_bytes + 8, plain_args, sizeof(plain_args));
    BYTE direct_packet[sizeof(command)];
    osvgpu_draw_instanced(h, 3, 1, 2, 1);
    memcpy(direct_packet, command, sizeof(command));
    unsigned before = submitted;
    osvgpu_draw_instanced_indirect(h, indirect_handle, 8);
    assert(submitted == before + 1 && indirect_locks == 1 && indirect_unlocks == 1);
    assert(!memcmp(direct_packet, command, sizeof(command)));
    UINT indexed_args[5] = {3, 1, 2, (UINT)-3, 1};
    memcpy(indirect_bytes + 12, indexed_args, sizeof(indexed_args));
    expected_base_vertex = -3;
    expected_index_format = DXGI_FORMAT_R16_UINT;
    osvgpu_index_buffer(h,index_handle,DXGI_FORMAT_R16_UINT,4);
    expect_indexed = TRUE;
    osvgpu_draw_indexed_instanced(h, 3, 1, 2, -3, 1);
    memcpy(direct_packet, command, sizeof(command));
    unsigned indexed_before = indexed_submitted;
    osvgpu_draw_indexed_instanced_indirect(h, indirect_handle, 12);
    assert(indexed_submitted == indexed_before + 1 && indirect_locks == 2 && indirect_unlocks == 2);
    assert(!memcmp(direct_packet, command, sizeof(command)));
    /* A zero count or zero instance count reads only its own argument record
     * and submits nothing; offsets and foreign handles fail before locking. */
    indexed_args[0] = 0;
    memcpy(indirect_bytes + 12, indexed_args, sizeof(indexed_args));
    osvgpu_draw_indexed_instanced_indirect(h, indirect_handle, 12);
    assert(indexed_submitted == indexed_before + 1 && indirect_locks == 3);
    plain_args[1] = 0;
    memcpy(indirect_bytes + 8, plain_args, sizeof(plain_args));
    osvgpu_draw_instanced_indirect(h, indirect_handle, 8);
    assert(indirect_locks == 4 && submitted == before + 1);
    arguments.device = NULL;
    osvgpu_draw_instanced_indirect(h, indirect_handle, 8);
    assert(FAILED(device.last_error) && indirect_locks == 4);
    arguments.device = &device; device.last_error = S_OK;
    osvgpu_draw_instanced_indirect(h, indirect_handle, 1);
    assert(FAILED(device.last_error) && indirect_locks == 4);
    device.last_error = S_OK;
    osvgpu_draw_indexed_instanced_indirect(h, indirect_handle, 48);
    assert(FAILED(device.last_error) && indirect_locks == 4);
    callbacks.pfnLockCb = NULL;
    callbacks.pfnUnlockCb = NULL;
    device.last_error=S_OK;submitted=1;indexed_submitted=2;expect_indexed=TRUE;
    assert(osvgpu_build_draw_internal(&device,UINT_MAX,2,TRUE,0,1,0)==DXGI_ERROR_UNSUPPORTED);
    assert(indexed_submitted==2);
    osvgpu_index_buffer(h,index_none,DXGI_FORMAT_UNKNOWN,0);
    assert(osvgpu_build_draw_internal(&device,3,2,TRUE,0,1,0)==DXGI_ERROR_UNSUPPORTED);
    expect_indexed=FALSE;

    osvgpu_umd_resource sampled_gpu=target;sampled_gpu.allocation=110;
    osvgpu_umd_srv bound_view={0};bound_view.device=&device;bound_view.resource=&sampled_gpu;
    osvgpu_umd_sampler bound_sampler={0};bound_sampler.device=&device;
    bound_sampler.packet_supported=TRUE;
    bound_sampler.packet=(struct osvgpu_texture_sampler){1,1,3,3,3,0,0,0,0};
    device.shader_resources[1][3]=&bound_view;device.samplers[1][5]=&bound_sampler;
    ps.program.srv_mask[0]=8;ps.program.sampler_mask=32;expect_texture=TRUE;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==2);
    /* An empty view slot draws: no reference and no view in the packet. */
    device.shader_resources[1][3]=NULL;expect_empty_view=TRUE;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==3);
    expect_empty_view=FALSE;submitted=2;
    /* A view of another device is still refused. */
    static osvgpu_umd_device foreign_device;
    device.shader_resources[1][3]=&bound_view;bound_view.device=&foreign_device;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==2);
    bound_view.device=&device;sampled_gpu.allocation=target.allocation;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==2);
    sampled_gpu.allocation=110;bound_sampler.packet_supported=FALSE;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==2);
    /* An empty sampler slot is legal and means the default state: linear
     * filtering, clamp addressing, every mip level. */
    bound_sampler.packet_supported=TRUE;
    device.samplers[1][5]=NULL;
    memset(&last_texture_sampler,0xff,sizeof(last_texture_sampler));
    submitted=1;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==2);
    const struct osvgpu_texture_sampler trilinear_clamp={
        .min_linear=1,.mag_linear=1,.address_u=3,.address_v=3,.address_w=3,
        .mip_filter=2,.min_lod=0,.max_lod=4095,.lod_bias=0};
    assert(!memcmp(&last_texture_sampler,&trilinear_clamp,sizeof(trilinear_clamp)));
    /* The constant matches what creating that state would produce. */
    struct osvgpu_texture_sampler converted;
    assert(osvgpu_sampler_packet(&osvgpu_default_sampler.desc,&converted));
    assert(!memcmp(&converted,&trilinear_clamp,sizeof(converted)));
    device.samplers[1][5]=&bound_sampler;
    /* A transparent-black border sampler reaches the draw packet unchanged. */
    bound_sampler.packet.address_u=bound_sampler.packet.address_v=4;
    submitted=1;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==2);
    bound_sampler.packet.address_u=bound_sampler.packet.address_v=3;
    bound_sampler.packet_supported=FALSE;
    /* A draw this driver cannot express is dropped and the device is kept:
     * the runtime accepts only D3DDDIERR_DEVICEREMOVED from a draw, and
     * reporting it made DWM rebuild its device and hit the same draw again. */
    const D3D10DDI_CORELAYER_DEVICECALLBACKS draw_core = {.pfnSetErrorCb = count_draw_error};
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *previous_core = device.core_callbacks;
    device.core_callbacks = &draw_core;
    const UINT refused_before = device.refused_draws;
    const UINT64 submissions_before = device.submitted_serial;
    device.last_error = S_OK;
    osvgpu_draw(h, 3, 2);
    assert(!draw_error_calls && submitted == 2 && device.last_error == DXGI_ERROR_UNSUPPORTED);
    bound_sampler.packet_supported = TRUE;
    osvgpu_umd_srv foreign_view = bound_view;
    foreign_view.device = &foreign_device;
    device.shader_resources[1][3] = &foreign_view;
    osvgpu_draw_instanced(h, 3, 1, 2, 0);
    osvgpu_draw_indexed(h, 3, 2, 0);
    assert(!draw_error_calls && submitted == 2 && device.refused_draws == refused_before + 3);
    /* A dropped draw submits nothing, so it leaves no work a destroy waits for. */
    assert(device.submitted_serial == submissions_before);
    /* The same device still draws once the state is one the driver supports. */
    device.shader_resources[1][3] = &bound_view;
    osvgpu_draw(h, 3, 2);
    assert(!draw_error_calls && submitted == 3 && device.last_error == S_OK);
    /* A failed submission is not a refusal and still removes the device. */
    HRESULT (APIENTRY *working_render)(HANDLE, D3DDDICB_RENDER *) = callbacks.pfnRenderCb;
    callbacks.pfnRenderCb = fail_draw_render;
    osvgpu_draw(h, 3, 2);
    assert(draw_error_calls == 1 && draw_error_status == D3DDDIERR_DEVICEREMOVED);
    assert(device.render_pending && device.refused_draws == refused_before + 3);
    /* Neither is a retained submission that can no longer be sent: the next
     * draw gets DXGI_ERROR_UNSUPPORTED from it, with work still pending. */
    const UINT retained_bytes = device.pending_command_bytes;
    device.pending_command_bytes = 0;
    osvgpu_draw(h, 3, 2);
    assert(draw_error_calls == 2 && draw_error_status == D3DDDIERR_DEVICEREMOVED);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED && retained_bytes &&
        device.refused_draws == refused_before + 3);
    callbacks.pfnRenderCb = working_render;
    device.render_pending = FALSE; device.pending_allocations = 0;
    device.last_error = S_OK;
    /* Every build reports a dropped draw with the check that refused it, at the
     * 1st, 2nd, 4th... drop of that check: to the debugger and as an event. */
    memset((void *)osvgpu_report_sites, 0, sizeof(osvgpu_report_sites));
    report_lines = report_events = 0; submitted = 2; draw_error_calls = 0;
    bound_sampler.packet_supported = FALSE;
    for (unsigned i = 0; i < 5; ++i) osvgpu_draw(h, 3, 2);
    assert(report_lines == 3 && report_events == 3 && submitted == 2 && !draw_error_calls);
    const unsigned sampler_site = reported_site(report_line[0]);
    assert(sampler_site && reported_site(report_line[1]) == sampler_site &&
        reported_site(report_line[2]) == sampler_site);
    assert(strstr(report_line[0], " count=1\n") && strstr(report_line[1], " count=2\n") &&
        strstr(report_line[2], " count=4\n"));
    assert(strstr(report_line[0], "dropped draw ") && strstr(report_line[0], "status=0x887a0004") &&
        !strstr(report_line[0], "reason="));
    WCHAR expected_event[200];
    assert(MultiByteToWideChar(CP_UTF8, 0, report_line[2], -1, expected_event, 200));
    assert(!wcscmp(report_event, expected_event));
    /* Another check is another site, with its own count. */
    bound_sampler.packet_supported = TRUE;
    device.shader_resources[1][3] = &foreign_view;
    osvgpu_draw_indexed(h, 3, 2, 0);
    assert(report_lines == 4 && reported_site(report_line[3]) &&
        reported_site(report_line[3]) != sampler_site && strstr(report_line[3], " count=1\n"));
    device.shader_resources[1][3] = &bound_view;
    /* A draw that is submitted reports nothing. */
    osvgpu_draw(h, 3, 2);
    assert(report_lines == 4 && submitted == 3);
    /* A shader that did not compile, or has no program, is named as such. */
    const HRESULT compiled = ps.native_status;
    ps.native_status = E_FAIL;
    osvgpu_draw(h, 3, 2);
    assert(report_lines == 5 && strstr(report_line[4], " reason=a bound shader did not compile\n"));
    ps.native_status = compiled;
    const BOOL uploaded = ps.program_resource.allocated;
    ps.program_resource.allocated = FALSE;
    osvgpu_draw(h, 3, 2);
    assert(uploaded && report_lines == 6 &&
        strstr(report_line[5], " reason=a bound shader has no uploaded program\n"));
    ps.program_resource.allocated = uploaded;
    assert(!draw_error_calls && submitted == 3);
    /* A failed submission removes the device; nothing was dropped silently. */
    callbacks.pfnRenderCb = fail_draw_render;
    osvgpu_draw(h, 3, 2);
    assert(draw_error_calls == 1 && report_lines == 6);
    callbacks.pfnRenderCb = working_render;
    device.render_pending = FALSE; device.pending_allocations = 0;
    /* A full site table stops reporting new sites; it does not misattribute. */
    memset((void *)osvgpu_report_sites, 0, sizeof(osvgpu_report_sites));
    for (LONG i = 1; i <= (LONG)OSVGPU_REPORT_SITES; ++i) assert(osvgpu_report_count(i) == 1);
    assert(!osvgpu_report_count(OSVGPU_REPORT_SITES + 1) && osvgpu_report_count(7) == 2);
    memset((void *)osvgpu_report_sites, 0, sizeof(osvgpu_report_sites));
    device.core_callbacks = previous_core; device.last_error = S_OK;
    submitted = 2;
    bound_sampler.packet_supported = FALSE;
    device.shader_resources[1][3]=NULL;device.samplers[1][5]=NULL;
    ps.program.srv_mask[0]=0;ps.program.sampler_mask=0;expect_texture=FALSE;
    submitted=1;
    device.sample_mask=0;osvgpu_draw(h,3,2);assert(submitted==1);
    device.sample_mask=UINT_MAX;
    depth.desc.DepthEnable=TRUE;
    depth.desc.StencilEnable=TRUE;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==2);
    device.depth_state=NULL;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==3);
    submitted=1;
    device.depth_state=&depth;
    depth.desc.DepthEnable=FALSE;
    depth.desc.StencilEnable=FALSE;
    osvgpu_umd_resource stencil_resource=target;
    stencil_resource.allocation=402;
    stencil_resource.desc.flags=OSVGPU_UMD_RESOURCE_DEPTH;
    stencil_resource.desc.format=OSVGPU_DXGI_FORMAT_D24_UNORM_S8_UINT;
    osvgpu_umd_dsv stencil_view={0};
    stencil_view.resource=&stencil_resource;
    device.depth_view=&stencil_view;
    depth.desc.StencilEnable=TRUE;
    depth.desc.StencilReadMask=0xb4;
    depth.desc.StencilWriteMask=0x52;
    depth.desc.FrontFace=(D3D10_DDI_DEPTH_STENCILOP_DESC){1,2,3,4};
    depth.desc.BackFace=(D3D10_DDI_DEPTH_STENCILOP_DESC){4,5,6,8};
    device.stencil_ref=0x87;
    HRESULT (APIENTRY *previous_render)(HANDLE,D3DDDICB_RENDER *)=callbacks.pfnRenderCb;
    target.desc.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    callbacks.pfnRenderCb=capture_stencil_draw;
    assert(osvgpu_build_draw(&device,3,2)==S_OK);
    osvgpu_umd_resource tiled_backing=target;
    tiled_backing.allocation=403;
    target.desc.flags=0;
    target.tiled_render_backing[0]=&tiled_backing;
    device.batched_color_copy=TRUE;
    callbacks.pfnRenderCb=capture_batched_backing;
    assert(osvgpu_build_draw(&device,3,2)==S_OK);
    assert(target.gpu_copy_written && !device.render_pending);
    target.gpu_copy_written=FALSE;
    target.tiled_render_backing[0]=NULL;
    device.batched_color_copy=FALSE;
    callbacks.pfnRenderCb=previous_render;
    depth.desc.StencilEnable=FALSE;
    device.depth_view=NULL;
    vs.program.local_bytes=16;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==1);
    vs.program.local_bytes=0;
    device.allocation_list_size=3;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==1);
    device.allocation_list_size=35;
    raster.desc.ScissorEnable=TRUE;device.scissor_count=1;
    device.scissors[0]=(D3D10_DDI_RECT){-4,-3,-1,20};
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==1);
    const D3D10_DDI_VIEWPORT viewports[]={
        {0,0,64,32,0,1},{16,8,8,8,0,1}
    };
    const D3D10_DDI_RECT scissors[]={{-4,-3,12,20},{24,8,32,16}};
    osvgpu_viewports(h,2,0,viewports);
    osvgpu_scissors(h,0,1,NULL);
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==1);
    osvgpu_scissors(h,2,0,scissors);
    osvgpu_viewports(h,0,2,NULL);
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==1);
    osvgpu_viewports(h,2,0,viewports);
    raster.desc.MultisampleEnable=TRUE;
    raster.desc.AntialiasedLineEnable=TRUE;
    expected_flags=OSVGPU_DRAW_SCISSOR;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==2);
    osvgpu_viewports(h,1,1,viewports);
    raster.desc.ScissorEnable=FALSE;raster.desc.CullMode=D3D10_DDI_CULL_FRONT;
    raster.desc.FrontCounterClockwise=TRUE;raster.desc.FillMode=D3D10_DDI_FILL_WIREFRAME;
    raster.desc.DepthClipEnable=FALSE;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==2);
    raster.desc.MultisampleEnable=FALSE;
    raster.desc.AntialiasedLineEnable=FALSE;
    expected_flags=OSVGPU_DRAW_FRONT_CCW|OSVGPU_DRAW_CULL_FRONT|
        OSVGPU_DRAW_WIREFRAME|OSVGPU_DRAW_NO_DEPTH_CLIP;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==3);
    device.raster_state=NULL;expected_flags=OSVGPU_DRAW_CULL_BACK;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==4);
    expect_clear=TRUE;FLOAT color[4]={1,0,0,1};
    assert(osvgpu_submit_graphics_clear(&device,&target,color,OSVGPU_WDDM_COMMAND_CLEAR_TARGET,0)==S_OK);
    assert(submitted==5 && !device.render_pending);
    expect_clear=FALSE;expect_cbuf=TRUE;
    osvgpu_umd_resource cb={0};cb.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    cb.device=&device;cb.allocated=cb.resident=TRUE;cb.allocation=104;
    cb.bind_flags=D3D10_DDI_BIND_CONSTANT_BUFFER;
    cb.desc.flags=OSVGPU_UMD_RESOURCE_BUFFER;cb.desc.width=cb.desc.pitch=48;
    cb.desc.height=1;cb.desc.allocation_bytes=4096;
    D3D10DDI_HRESOURCE cb_handle={&cb},unbound={0};
    osvgpu_vs_cbufs(h,3,1,&cb_handle);osvgpu_ps_cbufs(h,0,1,&cb_handle);
    assert(device.constant_buffers[0][3]==&cb && device.constant_buffers[1][0]==&cb);
    vs.program.cb_mask=8;ps.program.cb_mask=1;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==6);
    osvgpu_ps_cbufs(h,0,1,&unbound);
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==6);
    callbacks.pfnAllocateCb=allocate_zero;callbacks.pfnDeallocateCb=free_zero;
    callbacks.pfnMakeResidentCb=resident_zero;callbacks.pfnEvictCb=evict_zero;
    device.paging_queue_created=TRUE;device.paging_queue=77;expect_zero=TRUE;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==7);
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==8);
    assert(zero_allocated==1 && zero_resident==1 && device.zero_cbuf);
    osvgpu_release_internal_buffer(device.zero_cbuf);
    HeapFree(GetProcessHeap(),0,device.zero_cbuf);device.zero_cbuf=NULL;expect_zero=FALSE;
    assert(zero_evicted==1 && zero_freed==1);
    vs.program.cb_mask=ps.program.cb_mask=0;expect_cbuf=FALSE;
    cb.allocated=cb.resident=FALSE;osvgpu_destroy_resource(h,cb_handle);
    assert(device.constant_buffers[0][3]==NULL && cb.magic==0);
    osvgpu_umd_resource second=target;
    second.allocation=499;
    osvgpu_umd_rtv second_view={.magic=OSVGPU_UMD_VIEW_HANDLE_MAGIC,.resource=&second,
        .format=DXGI_FORMAT_R8G8B8A8_UNORM};
    device.render_target_count=2;device.render_targets[1]=&second_view;
    callbacks.pfnRenderCb=capture_mrt_draw;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==9);
    device.last_error=S_OK;
    second_view.format=DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    osvgpu_index_buffer(h,index_handle,DXGI_FORMAT_R16_UINT,4);
    osvgpu_draw_indexed(h,3,2,-3);
    assert(submitted==10 && device.last_error==S_OK);
    second.allocation=target.allocation;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==10);
    assert(osvgpu_build_draw_internal(&device,3,2,TRUE,-3,1,0)==DXGI_ERROR_UNSUPPORTED &&
        submitted==10);
    second.allocation=499;
    bound_sampler.packet_supported=TRUE;
    device.shader_resources[1][3]=&bound_view;device.samplers[1][5]=&bound_sampler;
    ps.program.srv_mask[0]=8;ps.program.sampler_mask=32;
    assert(osvgpu_build_draw(&device,3,2)==S_OK && submitted==11);
    osvgpu_draw_indexed(h,3,2,-3);
    assert(submitted==12 && device.last_error==S_OK);
    sampled_gpu.allocation=second.allocation;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==12);
    sampled_gpu.allocation=110;
    second_view.mip=1;
    assert(osvgpu_build_draw(&device,3,2)==DXGI_ERROR_UNSUPPORTED && submitted==12);
    device.shader_resources[1][3]=NULL;device.samplers[1][5]=NULL;
    ps.program.srv_mask[0]=0;ps.program.sampler_mask=0;
    /* The callback models a miniport refusing an oversized packet. */
    osvgpu_umd_resource extra[7];
    osvgpu_umd_rtv extra_views[7];
    const UINT saved_target_flags = target.desc.flags;
    target.desc.flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    for (UINT i = 0; i < ARRAYSIZE(extra); ++i) {
        extra[i] = target;
        extra[i].allocation = 600 + i;
        extra_views[i] = second_view;
        extra_views[i].mip = 0;
        extra_views[i].format = rtv.format;
        extra_views[i].resource = &extra[i];
        device.render_targets[i + 1] = &extra_views[i];
    }
    device.render_target_count = 8;
    device.depth_view = &stencil_view;
    depth.desc.StencilEnable = TRUE;
    osvgpu_umd_blend budget_blend = {.magic = OSVGPU_BLEND_MAGIC, .device = &device};
    budget_blend.desc.RenderTarget[0].BlendEnable = TRUE;
    budget_blend.desc.RenderTarget[0].RenderTargetWriteMask = 15;
    budget_blend.desc.RenderTarget[0].BlendOp = budget_blend.desc.RenderTarget[0].BlendOpAlpha =
        D3D10_DDI_BLEND_OP_ADD;
    budget_blend.desc.RenderTarget[0].SrcBlend = budget_blend.desc.RenderTarget[0].SrcBlendAlpha =
        D3D10_DDI_BLEND_ONE;
    budget_blend.desc.RenderTarget[0].DestBlend = budget_blend.desc.RenderTarget[0].DestBlendAlpha =
        D3D10_DDI_BLEND_ONE;
    osvgpu_set_blend_state(h, (D3D10DDI_HBLENDSTATE){&budget_blend}, NULL, UINT_MAX);
    callbacks.pfnRenderCb = capture_budget_mrt;
    const UINT old_refusals = device.refused_draws;
    osvgpu_draw(h, 3, 2);
    printf("1x MRT result: calls=%u last_error=%#lx pending=%d\n",
        budget_draws, (unsigned long)device.last_error, device.render_pending);
    fflush(stdout);
    assert(!budget_draws && !device.render_pending &&
        device.last_error == DXGI_ERROR_UNSUPPORTED && device.refused_draws == old_refusals + 1 &&
        device.refusal_line && device.refusal_reason);
    for (UINT i = 5; i < 8; ++i) device.render_targets[i] = NULL;
    device.render_target_count = 5;
    osvgpu_draw(h, 3, 2);
    assert(budget_draws == 1 && !device.render_pending &&
        device.refused_draws == old_refusals + 1);
    for (UINT i = 1; i < 5; ++i) device.render_targets[i] = NULL;
    device.depth_view = NULL;
    depth.desc.StencilEnable = FALSE;
    target.desc.flags = saved_target_flags;
    osvgpu_set_blend_state(h, (D3D10DDI_HBLENDSTATE){0}, NULL, UINT_MAX);
    callbacks.pfnRenderCb=previous_render;
    device.render_target_count=1;device.render_targets[1]=NULL;
    /* Destroy bound state clears the retained pointer; foreign state is rejected. */
    D3D10DDI_HDEPTHSTENCILSTATE dh={&depth};
    osvgpu_destroy_depth_state(h,dh);assert(device.depth_state==NULL && depth.magic==0);
    osvgpu_umd_device foreign={0};depth.magic=OSVGPU_DEPTH_MAGIC;depth.device=&foreign;
    osvgpu_set_depth_state(h,dh,0);
    assert(device.depth_state==NULL && FAILED(device.last_error));
    assert(osvgpu_calc_private_blend_state_size(h,NULL)==(SIZE_T)-1);
    /* Default UMD must reject/free a compiler result needing unbound CBs. The
     * null-multisample flag is set on every device (card #188): the compile
     * runs with the 4x qualification off and on, and the mock asserts the
     * flag's exact set both ways, for the four stages: the Texture1D flag is
     * for vertex and pixel shaders only (card #343). */
    osvgpu_umd_shader *requiring=calloc(1,sizeof(*requiring)+12);assert(requiring);
    requiring->device=&device;requiring->dwords=3;
    device.compile_native=compile_requiring_cb;device.free_native=release_cb_program;
    const UINT stages[]={OSVGPU_SHADER_VERTEX,OSVGPU_SHADER_PIXEL,
        OSVGPU_SHADER_GEOMETRY,OSVGPU_SHADER_COMPUTE};
    for(UINT q=0,compiles=0;q<2;q++)for(UINT s=0;s<4;s++){
        device.compiler_attempted=TRUE;device.compiler_status=S_OK;device.qualify_rgba8_4x=q;
        requiring->stage=stages[s];
        osvgpu_compile_owned_shader(requiring);
        assert(requiring->native_status==DXGI_ERROR_UNSUPPORTED && !requiring->program.code);
        assert(!requiring->program_resource.allocated && cb_program_freed==++compiles);
    }
    puts("UMD compile flags: vertex, pixel, geometry and compute");
    free(requiring);device.qualify_rgba8_4x=FALSE;
    /* Unknown allocation ownership is cached, never retried or freed early. */
    osvgpu_umd_device failed_device={0};D3DDDI_DEVICECALLBACKS failed_callbacks={0};
    failed_callbacks.pfnAllocateCb=fail_zero_allocation;failed_callbacks.pfnDeallocateCb=free_zero;
    failed_device.callbacks=&failed_callbacks;osvgpu_umd_resource *missing=NULL;
    assert(osvgpu_get_zero_cbuf(&failed_device,&missing)==E_FAIL && missing==NULL);
    assert(osvgpu_get_zero_cbuf(&failed_device,&missing)==E_FAIL && failed_zero_attempts==1);
    assert(failed_device.zero_cbuf && !failed_device.zero_cbuf->pixels);
    osvgpu_release_internal_buffer(failed_device.zero_cbuf);
    HeapFree(GetProcessHeap(),0,failed_device.zero_cbuf);
    /* The mock published no MDL; only the test can prove freeing is safe. */
    assert(VirtualFree(failed_zero_backing,0,MEM_RELEASE));
    puts("UMD draw packet/lifetime CPU tests passed");return 0;
}
