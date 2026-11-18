// Actual callbacks: producer submission, retained binding state, and failures.
static unsigned hazard_submits;
static HRESULT hazard_result;
static HRESULT APIENTRY hazard_render(HANDLE h,D3DDDICB_RENDER *args)
{
    (void)h;assert(args->CommandLength==16 && args->NumAllocations==1);
    ++hazard_submits;return hazard_result;
}
static void test_umd_hazards(void)
{
    osvgpu_umd_device d={0},other={0};d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&d};
    osvgpu_umd_resource r={0};r.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    r.device=&d;r.allocated=TRUE;r.allocation=1;
    D3D10DDI_HRESOURCE rh={&r};
    osvgpu_umd_srv v={0};v.device=&d;v.resource=&r;d.srv_list=&v;
    D3D10DDI_HSHADERRESOURCEVIEW vh={&v};d.shader_resources[1][3]=&v;
    d.vertex_buffers[0]=&r;
    D3DDDI_DEVICECALLBACKS cb={0};cb.pfnRenderCb=hazard_render;d.callbacks=&cb;
    d.context_created=TRUE;d.context=(HANDLE)1;
    BYTE command[16]={0};D3DDDI_ALLOCATIONLIST alloc={0};
    d.command_buffer=command;d.command_buffer_size=sizeof(command);
    d.allocation_list=&alloc;d.allocation_list_size=1;
    d.pending_command_bytes=16;d.pending_allocations=1;d.render_pending=TRUE;
    hazard_submits=0;hazard_result=S_OK;
    osvgpu_srv_read_after_write(h,vh,rh);
    assert(hazard_submits==1 && !d.render_pending && d.last_error==S_OK);
    assert(d.shader_resources[1][3]==&v && d.vertex_buffers[0]==&r);
    osvgpu_resource_read_after_write(h,rh);assert(hazard_submits==1);
    d.render_pending=TRUE;osvgpu_resource_read_after_write(h,rh);
    assert(hazard_submits==2 && !d.render_pending);
    v.resource=NULL;osvgpu_srv_read_after_write(h,vh,rh);
    assert(d.last_error==D3DDDIERR_DEVICEREMOVED && hazard_submits==2);v.resource=&r;
    d.last_error=S_OK;r.device=&other;osvgpu_resource_read_after_write(h,rh);
    assert(d.last_error==D3DDDIERR_DEVICEREMOVED && hazard_submits==2);r.device=&d;
    d.last_error=S_OK;d.render_pending=TRUE;hazard_result=E_FAIL;
    osvgpu_srv_read_after_write(h,vh,rh);
    assert(hazard_submits==3 && d.render_pending && d.last_error==D3DDDIERR_DEVICEREMOVED);
}
