/* Progressive, mono, single-stream processor. The runtime owns the private
 * storage and keeps a view's underlying resource alive. */
#include "osvgpu/video_blit.h"
#include "osvgpu/video_layout.h"

typedef struct {
    D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC content;
    RECT src, dst, target;
    BOOL use_src, use_dst, use_target, background_yuv;
    D3D11_1DDI_VIDEO_COLOR background;
    D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE input, output;
} vp_processor;

static UINT vp_formats(DXGI_FORMAT f)
{
    if (f == DXGI_FORMAT_R8G8B8A8_UNORM) return D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT;
    if (f == DXGI_FORMAT_B8G8R8A8_UNORM || f == DXGI_FORMAT_NV12)
        return D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT | D3D11_1DDI_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT;
    return 0;
}

#define VP_SIZE(name,arg,type) static SIZE_T APIENTRY video_CalcPrivate##name##Size( \
    D3D10DDI_HDEVICE, const arg *) { return sizeof(type); }
VP_SIZE(VideoProcessorEnum,D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM,D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC)
VP_SIZE(VideoProcessor,D3D11_1DDIARG_CREATEVIDEOPROCESSOR,vp_processor)
VP_SIZE(VideoProcessorInputView,D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW,osvgpu_umd_resource *)
VP_SIZE(VideoProcessorOutputView,D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW,osvgpu_umd_resource *)
#undef VP_SIZE

static HRESULT APIENTRY video_CreateVideoProcessorEnum(D3D10DDI_HDEVICE,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM *a, D3D11_1DDI_HVIDEOPROCESSORENUM e,
    D3D11_1DDI_HRTVIDEOPROCESSORENUM)
{
    if (!a || !e.pDrvPrivate || a->Desc.InputFrameFormat != D3D11_1DDI_VIDEO_FRAME_FORMAT_PROGRESSIVE ||
        !a->Desc.InputWidth || !a->Desc.InputHeight || !a->Desc.OutputWidth || !a->Desc.OutputHeight)
        return E_INVALIDARG;
    *(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC *)e.pDrvPrivate=a->Desc;
    return S_OK;
}
static VOID APIENTRY video_CheckVideoProcessorFormat(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
    DXGI_FORMAT f, UINT *out) { if (out) *out=vp_formats(f); }
static VOID APIENTRY video_GetVideoProcessorCaps(D3D10DDI_HDEVICE, D3D11_1DDI_HVIDEOPROCESSORENUM,
    D3D11_1DDI_VIDEO_PROCESSOR_CAPS *out)
{
    if (out) *out=(D3D11_1DDI_VIDEO_PROCESSOR_CAPS){.DeviceCaps =
        D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_RGB_RANGE_CONVERSION |
        D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_YCbCr_MATRIX_CONVERSION |
        D3D11_1DDI_VIDEO_PROCESSOR_DEVICE_CAPS_NOMINAL_RANGE,
        .MaxInputStreams=1,.MaxStreamStates=1,.RateConversionCapsCount=1};
}
static VOID APIENTRY video_GetVideoProcessorRateConversionCaps(D3D10DDI_HDEVICE h,
    D3D11_1DDI_HVIDEOPROCESSORENUM,UINT index,D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS *out)
{
    if (out) memset(out,0,sizeof(*out));
    if (index || !out) osvgpu_video_error(h,E_INVALIDARG);
}
static HRESULT APIENTRY video_CreateVideoProcessor(D3D10DDI_HDEVICE,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOR *a,D3D11_1DDI_HVIDEOPROCESSOR h,D3D11_1DDI_HRTVIDEOPROCESSOR)
{
    if (!a || a->RateConversionCapsIndex || !a->hVideoProcessorEnum.pDrvPrivate || !h.pDrvPrivate) return E_INVALIDARG;
    *(vp_processor *)h.pDrvPrivate=(vp_processor){.content=*(D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC *)a->hVideoProcessorEnum.pDrvPrivate};
    return S_OK;
}
static HRESULT vp_view(D3D10DDI_HDEVICE h,D3D10DDI_HRESOURCE handle,void *out,BOOL output)
{
    osvgpu_umd_resource *r=osvgpu_resource_from_handle(handle);
    if (!out || !r || r->device!=osvgpu_device_from_handle(h) || r->mapped || r->desc.flags ||
        r->usage==D3D10_DDI_USAGE_STAGING || r->linear_mip_count>1 || r->linear_array_size>1 ||
        !(vp_formats(r->format)&(output?2:1)) || (output && !(r->bind_flags&D3D10_DDI_BIND_RENDER_TARGET)))
        return E_INVALIDARG;
    *(osvgpu_umd_resource **)out=r;
    return S_OK;
}
static HRESULT APIENTRY video_CreateVideoProcessorInputView(D3D10DDI_HDEVICE h,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW *a,D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW v,D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW)
{
    return a && a->hDrvVideoProcessorEnum.pDrvPrivate && !a->FourCC && !a->MipSlice && !a->FirstArraySlice &&
        a->ArraySize==1 ? vp_view(h,a->hDrvResource,v.pDrvPrivate,FALSE) : E_INVALIDARG;
}
static HRESULT APIENTRY video_CreateVideoProcessorOutputView(D3D10DDI_HDEVICE h,
    const D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW *a,D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW v,D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW)
{
    return a && a->hDrvVideoProcessorEnum.pDrvPrivate && !a->MipSlice && !a->FirstArraySlice &&
        a->ArraySize==1 ? vp_view(h,a->hDrvResource,v.pDrvPrivate,TRUE) : E_INVALIDARG;
}
static void vp_rect_state(BOOL enabled,const RECT *rect,BOOL *use,RECT *value)
{
    *use=enabled && rect;
    if (*use) *value=*rect;
}
#define VP_STATE vp_processor *p=h.pDrvPrivate
static VOID APIENTRY video_VideoProcessorSetOutputTargetRect(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEOPROCESSOR h,BOOL e,const RECT *r)
{ VP_STATE; vp_rect_state(e,r,&p->use_target,&p->target); }
static VOID APIENTRY video_VideoProcessorSetStreamSourceRect(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEOPROCESSOR h,UINT i,BOOL e,const RECT *r)
{ VP_STATE; if (!i) vp_rect_state(e,r,&p->use_src,&p->src); }
static VOID APIENTRY video_VideoProcessorSetStreamDestRect(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEOPROCESSOR h,UINT i,BOOL e,const RECT *r)
{ VP_STATE; if (!i) vp_rect_state(e,r,&p->use_dst,&p->dst); }
static VOID APIENTRY video_VideoProcessorSetStreamColorSpace(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEOPROCESSOR h,UINT i,const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *s)
{ VP_STATE; if (!i && s) p->input=*s; }
static VOID APIENTRY video_VideoProcessorSetOutputColorSpace(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEOPROCESSOR h,const D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE *s)
{ VP_STATE; if (s) p->output=*s; }
static VOID APIENTRY video_VideoProcessorSetOutputBackgroundColor(D3D10DDI_HDEVICE,D3D11_1DDI_HVIDEOPROCESSOR h,BOOL yuv,const D3D11_1DDI_VIDEO_COLOR *c)
{ VP_STATE; if(c){p->background=*c;p->background_yuv=yuv;} }
#undef VP_STATE
static struct vp_space vp_space_of(D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE s)
{ return (struct vp_space){s.YCbCr_Matrix,s.RGB_Range,s.Nominal_Range==2}; }
static struct vp_rect vp_area(BOOL use,RECT r,struct vp_image im)
{ return use?(struct vp_rect){r.left,r.top,r.right,r.bottom}:(struct vp_rect){0,0,im.width,im.height}; }

static HRESULT vp_lock(osvgpu_umd_resource *r,BOOL read,struct vp_image *im,D3DDDICB_LOCK *lock)
{
    *im=(struct vp_image){r->pixels,(int)r->desc.width,(int)r->desc.height,r->desc.pitch,
        r->format==DXGI_FORMAT_NV12 ? VP_NV12 : r->format==DXGI_FORMAT_B8G8R8A8_UNORM ? VP_BGRA : VP_RGBA};
#if !OSVGPU_INTERNAL_PLANE_VIEWS
    if (im->format==VP_NV12) return im->data?S_OK:E_FAIL;
#endif
    if (!r->allocated || !r->allocation || (UINT64)im->width*(im->format==VP_NV12 ? 1u : 4u)>im->pitch ||
        (UINT64)im->pitch*im->height>r->desc.allocation_bytes) return E_INVALIDARG;
    lock->hAllocation=r->allocation;
    lock->Flags.LockEntire=TRUE;
    lock->Flags.ReadOnly=read;
    HRESULT hr=r->device->callbacks->pfnLockCb(r->device->runtime_device.handle,lock);
    if (FAILED(hr)) {lock->hAllocation=0; return hr;}
    im->data=lock->pData;
    return im->data?S_OK:E_FAIL;
}
static HRESULT vp_unlock(osvgpu_umd_device *d,D3DDDICB_LOCK *lock)
{
    if (!lock->hAllocation) return S_OK;
    D3DDDICB_UNLOCK u={1,&lock->hAllocation};
    return d->callbacks->pfnUnlockCb(d->runtime_device.handle,&u);
}
static HRESULT APIENTRY video_VideoProcessorBlt(D3D10DDI_HDEVICE h,D3D11_1DDI_HVIDEOPROCESSOR ph,
    D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW oh,UINT,UINT count,const D3D11_1DDI_VIDEO_PROCESSOR_STREAM *streams)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    vp_processor *p=ph.pDrvPrivate;
    if(!d || !p || !oh.pDrvPrivate || count>1 || (count && !streams)) return E_INVALIDARG;
    osvgpu_umd_resource *out=*(osvgpu_umd_resource **)oh.pDrvPrivate,*in=NULL;
    if(count && streams->Enable) {
        if(!streams->hInputSurface.pDrvPrivate || streams->PastFrames || streams->FutureFrames ||
            streams->hInputSurfaceRight.pDrvPrivate || streams->OutputIndex) return E_INVALIDARG;
        in=*(osvgpu_umd_resource **)streams->hInputSurface.pDrvPrivate;
        if(!in || in==out || in->device!=d || in->mapped ||
            (out && in->allocation && in->allocation==out->allocation)) return E_INVALIDARG;
    }
    if(!out || out->device!=d || out->mapped) return E_INVALIDARG;
    HRESULT hr=osvgpu_submit_pending_render(d);
    D3DDDICB_LOCK il={0},ol={0};
    struct vp_image a={0},b={0};
    if(SUCCEEDED(hr) && in) hr=vp_lock(in,TRUE,&a,&il);
    if(SUCCEEDED(hr)) hr=vp_lock(out,FALSE,&b,&ol);
    if(SUCCEEDED(hr)) {
        struct vp_rect src=vp_area(p->use_src,p->src,a),dst=vp_area(p->use_dst,p->dst,b);
        if (!p->use_dst) dst=(struct vp_rect){0};
        struct vp_rect target=vp_area(p->use_target,p->target,b);
        struct vp_space from=vp_space_of(p->input),to=vp_space_of(p->output);
        struct vp_rgb bg={p->background.RGBA.R,p->background.RGBA.G,p->background.RGBA.B};
        if(p->background_yuv) bg=vp_decode(255*p->background.YCbCr.Y,255*p->background.YCbCr.Cb,
            255*p->background.YCbCr.Cr,to);
        if(in && (src.left<0 || src.top<0 || src.right>a.width || src.bottom>a.height ||
            src.left>=src.right || src.top>=src.bottom)) hr=E_INVALIDARG;
        else vp_blit(a,b,src,dst,target,bg,from,to);
    }
    HRESULT release_out=vp_unlock(d,&ol),release_in=vp_unlock(d,&il);
    return FAILED(hr)?hr:FAILED(release_out)?release_out:release_in;
}
