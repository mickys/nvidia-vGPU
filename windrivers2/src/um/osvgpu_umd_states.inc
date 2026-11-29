/* Runtime-owned state objects retain descriptors until destruction. */
#define OSVGPU_BLEND_MAGIC 0x4247564fu
#define OSVGPU_DEPTH_MAGIC 0x4447564fu
#define OSVGPU_RASTER_MAGIC 0x5247564fu
#define OSVGPU_STATE_OBJECT(kind,desc_type) \
struct osvgpu_umd_##kind { UINT magic; osvgpu_umd_device *device; desc_type desc; };
OSVGPU_STATE_OBJECT(blend,D3D10_1_DDI_BLEND_DESC)
OSVGPU_STATE_OBJECT(depth,D3D10_DDI_DEPTH_STENCIL_DESC)
OSVGPU_STATE_OBJECT(raster,D3D10_DDI_RASTERIZER_DESC)
#undef OSVGPU_STATE_OBJECT

#if OSVGPU_DDI_TRACE
/* alpha to coverage, independent, then target 0: enable, source, destination,
 * operation, alpha source, alpha destination, alpha operation, write mask */
static void osvgpu_trace_state_blend(const D3D10_1_DDI_BLEND_DESC *d)
{
    const D3D10_DDI_RENDER_TARGET_BLEND_DESC1 *t=&d->RenderTarget[0];
    const UINT words[]={d->AlphaToCoverageEnable,d->IndependentBlendEnable,t->BlendEnable,
        t->SrcBlend,t->DestBlend,t->BlendOp,t->SrcBlendAlpha,t->DestBlendAlpha,
        t->BlendOpAlpha,t->RenderTargetWriteMask};
    osvgpu_trace_words("BlendState",words,ARRAYSIZE(words));
}
/* depth enable, write mask, function, stencil enable */
static void osvgpu_trace_state_depth(const D3D10_DDI_DEPTH_STENCIL_DESC *d)
{
    const UINT words[]={d->DepthEnable,d->DepthWriteMask,d->DepthFunc,d->StencilEnable};
    osvgpu_trace_words("DepthState",words,ARRAYSIZE(words));
}
/* fill, cull, front counterclockwise, depth clip, scissor, multisample,
 * antialiased line */
static void osvgpu_trace_state_raster(const D3D10_DDI_RASTERIZER_DESC *d)
{
    const UINT words[]={d->FillMode,d->CullMode,d->FrontCounterClockwise,d->DepthClipEnable,
        d->ScissorEnable,d->MultisampleEnable,d->AntialiasedLineEnable};
    osvgpu_trace_words("RasterState",words,ARRAYSIZE(words));
}
#define OSVGPU_TRACE_STATE(kind,desc) osvgpu_trace_state_##kind(desc)
#else
#define OSVGPU_TRACE_STATE(kind,desc) ((void)0)
#endif

#define OSVGPU_STATE_LIFETIME(kind,suffix,desc_type,handle_type,rt_type,tag,field) \
static SIZE_T APIENTRY osvgpu_calc_private_##suffix##_state_size( \
    D3D10DDI_HDEVICE h,CONST desc_type *desc) \
{ return osvgpu_device_from_handle(h) && desc ? sizeof(osvgpu_umd_##kind) : OSVGPU_REFUSED_SIZE; } \
static void APIENTRY osvgpu_create_##suffix##_state(D3D10DDI_HDEVICE h, \
    CONST desc_type *desc,handle_type handle,rt_type runtime) \
{ \
    osvgpu_umd_device *device=osvgpu_device_from_handle(h); \
    osvgpu_umd_##kind *state=handle.pDrvPrivate;(void)runtime; \
    if(!device || !desc || !state){osvgpu_shader_error(device);return;} \
    memset(state,0,sizeof(*state));state->magic=tag;state->device=device;state->desc=*desc; \
    OSVGPU_TRACE_STATE(kind,desc); \
} \
static void APIENTRY osvgpu_destroy_##suffix##_state(D3D10DDI_HDEVICE h,handle_type handle) \
{ \
    osvgpu_umd_device *device=osvgpu_device_from_handle(h); \
    osvgpu_umd_##kind *state=handle.pDrvPrivate; \
    if(!device || !state || state->magic!=tag || state->device!=device)return; \
    if(device->field==state)device->field=NULL; \
    memset(state,0,sizeof(*state)); \
}
OSVGPU_STATE_LIFETIME(blend,blend_10_1,D3D10_1_DDI_BLEND_DESC,D3D10DDI_HBLENDSTATE,
    D3D10DDI_HRTBLENDSTATE,OSVGPU_BLEND_MAGIC,blend_state)
OSVGPU_STATE_LIFETIME(depth,depth,D3D10_DDI_DEPTH_STENCIL_DESC,D3D10DDI_HDEPTHSTENCILSTATE,
    D3D10DDI_HRTDEPTHSTENCILSTATE,OSVGPU_DEPTH_MAGIC,depth_state)
OSVGPU_STATE_LIFETIME(raster,rasterizer,D3D10_DDI_RASTERIZER_DESC,D3D10DDI_HRASTERIZERSTATE,
    D3D10DDI_HRTRASTERIZERSTATE,OSVGPU_RASTER_MAGIC,raster_state)
#undef OSVGPU_STATE_LIFETIME

static SIZE_T APIENTRY osvgpu_calc_private_blend_state_size(D3D10DDI_HDEVICE handle,
    const D3D10_DDI_BLEND_DESC *args)
{
    const D3D10_1_DDI_BLEND_DESC desc = {0};
    return osvgpu_calc_private_blend_10_1_state_size(handle,args ? &desc : NULL);
}

static void APIENTRY osvgpu_create_blend_state(D3D10DDI_HDEVICE handle,
    const D3D10_DDI_BLEND_DESC *args,D3D10DDI_HBLENDSTATE state,D3D10DDI_HRTBLENDSTATE runtime)
{
    D3D10_1_DDI_BLEND_DESC desc = {0};
    if (args) {
        desc.AlphaToCoverageEnable = args->AlphaToCoverageEnable;
        desc.IndependentBlendEnable = TRUE;
        for (UINT i=0;i<ARRAYSIZE(desc.RenderTarget);i++) {
            desc.RenderTarget[i] = (D3D10_DDI_RENDER_TARGET_BLEND_DESC1){
                args->BlendEnable[i],args->SrcBlend,args->DestBlend,args->BlendOp,
                args->SrcBlendAlpha,args->DestBlendAlpha,args->BlendOpAlpha,
                args->RenderTargetWriteMask[i],
            };
        }
    }
    osvgpu_create_blend_10_1_state(handle,args ? &desc : NULL,state,runtime);
}

static void APIENTRY osvgpu_set_blend_state(D3D10DDI_HDEVICE h,
    D3D10DDI_HBLENDSTATE handle,CONST FLOAT *factor,UINT mask)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(h);
    osvgpu_umd_blend *state=handle.pDrvPrivate;
    if(!device)return;
    if(state && (state->magic!=OSVGPU_BLEND_MAGIC || state->device!=device)){
        osvgpu_shader_error(device);return;
    }
    device->blend_state=state;device->sample_mask=mask;
    for(UINT i=0;i<4;i++)device->blend_factor[i]=factor?factor[i]:1.0f;
}
static void APIENTRY osvgpu_set_depth_state(D3D10DDI_HDEVICE h,
    D3D10DDI_HDEPTHSTENCILSTATE handle,UINT ref)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(h);
    osvgpu_umd_depth *state=handle.pDrvPrivate;
    if(!device)return;
    if(state && (state->magic!=OSVGPU_DEPTH_MAGIC || state->device!=device)){
        osvgpu_shader_error(device);return;
    }
    device->depth_state=state;device->stencil_ref=ref;
}
static void APIENTRY osvgpu_set_rasterizer_state(D3D10DDI_HDEVICE h,
    D3D10DDI_HRASTERIZERSTATE handle)
{
    osvgpu_umd_device *device=osvgpu_device_from_handle(h);
    osvgpu_umd_raster *state=handle.pDrvPrivate;
    if(!device)return;
    if(state && (state->magic!=OSVGPU_RASTER_MAGIC || state->device!=device)){
        osvgpu_shader_error(device);return;
    }
    device->raster_state=state;
}
