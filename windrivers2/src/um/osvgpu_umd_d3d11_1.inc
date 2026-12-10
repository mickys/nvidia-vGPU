/* SPDX-License-Identifier: MIT */
/* Adapters for the Windows 8 hardware interface. Device feature levels are
 * reported independently by GetCaps. */
static volatile LONG osvgpu_last_created_ddi;
__declspec(dllexport) UINT WINAPI OsvgpuLastCreatedDDI(void)
{
    return (UINT)InterlockedCompareExchange(&osvgpu_last_created_ddi, 0, 0);
}

static void APIENTRY osvgpu_relocate_11_1(D3D10DDI_HDEVICE h, D3D11_1DDI_DEVICEFUNCS *table)
{
    osvgpu_umd_device *d = osvgpu_device_from_handle(h);
    if (d) d->device_functions = (void *)table;
}

static BOOL APIENTRY osvgpu_flush_11_1(D3D10DDI_HDEVICE h, UINT flags)
{
    (void)flags;
    osvgpu_umd_device *d = osvgpu_device_from_handle(h);
    if (!d) return FALSE;
    HRESULT status = osvgpu_submit_pending_render(d);
    if (FAILED(status)) osvgpu_11_refuse(h);
    return SUCCEEDED(status);
}

static void APIENTRY osvgpu_copy_11_1(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE dst,
    UINT sub, UINT x, UINT y, UINT z, D3D10DDI_HRESOURCE src, UINT src_sub,
    const D3D10_DDI_BOX *box, UINT flags)
{
    if (flags & ~(D3D11_1DDI_COPY_DISCARD | D3D11_1DDI_COPY_NO_OVERWRITE))
        osvgpu_11_refuse(h);
    else osvgpu_copy_region(h, dst, sub, x, y, z, src, src_sub, box);
}

static void APIENTRY osvgpu_update_11_1(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE dst,
    UINT sub, const D3D10_DDI_BOX *box, const void *data, UINT pitch, UINT slice, UINT flags)
{
    if (flags & ~(D3D11_1DDI_COPY_DISCARD | D3D11_1DDI_COPY_NO_OVERWRITE))
        osvgpu_11_refuse(h);
    else osvgpu_update_buffer(h, dst, sub, box, data, pitch, slice);
}

static void osvgpu_cbuf_range(D3D10DDI_HDEVICE h, UINT stage, UINT first, UINT count,
    const D3D10DDI_HRESOURCE *buffers, const UINT *offset, const UINT *size)
{
    /* The existing fetch path binds complete allocations of at most 64 KiB. */
    if (count > OSVGPU_DRAW_CBUF_SLOTS || (count && !buffers)) {
        osvgpu_11_refuse(h);
        return;
    }
    for (UINT i = 0; i < count; ++i) {
        osvgpu_umd_resource *r = osvgpu_resource_from_handle(buffers[i]);
        if (r && ((offset && offset[i]) || (size && size[i] < r->desc.width / 16))) {
            osvgpu_11_refuse(h);
            return;
        }
    }
    osvgpu_set_cbufs(h, stage, first, count, buffers);
}

#define CBUF(stage, index) \
static void APIENTRY osvgpu_##stage##_range(D3D10DDI_HDEVICE h, UINT first, UINT count, \
    const D3D10DDI_HRESOURCE *buffers, const UINT *offset, const UINT *size) \
{ osvgpu_cbuf_range(h, index, first, count, buffers, offset, size); }
CBUF(vs, 0)
CBUF(ps, 1)
CBUF(gs, 2)
CBUF(cs, OSVGPU_SHADER_COMPUTE)
CBUF(hs, OSVGPU_UMD_STAGE_HULL)
CBUF(ds, OSVGPU_UMD_STAGE_DOMAIN)
#undef CBUF

static BOOL osvgpu_blend_desc_11_1(const D3D11_1_DDI_BLEND_DESC *in,
    D3D10_1_DDI_BLEND_DESC *out)
{
    if (!in) return FALSE;
    out->AlphaToCoverageEnable = in->AlphaToCoverageEnable;
    out->IndependentBlendEnable = in->IndependentBlendEnable;
    for (UINT i = 0; i < ARRAYSIZE(out->RenderTarget); ++i) {
        const D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *rt =
            &in->RenderTarget[in->IndependentBlendEnable ? i : 0];
        if (rt->LogicOpEnable) return FALSE;
        out->RenderTarget[i] = (D3D10_DDI_RENDER_TARGET_BLEND_DESC1){
            rt->BlendEnable, rt->SrcBlend, rt->DestBlend, rt->BlendOp,
            rt->SrcBlendAlpha, rt->DestBlendAlpha, rt->BlendOpAlpha, rt->RenderTargetWriteMask};
    }
    return TRUE;
}

static BOOL osvgpu_raster_desc_11_1(const D3D11_1_DDI_RASTERIZER_DESC *in,
    D3D10_DDI_RASTERIZER_DESC *out)
{
    if (!in || in->ForcedSampleCount) return FALSE;
    *out = (D3D10_DDI_RASTERIZER_DESC){in->FillMode, in->CullMode, in->FrontCounterClockwise,
        in->DepthBias, in->DepthBiasClamp, in->SlopeScaledDepthBias, in->DepthClipEnable,
        in->ScissorEnable, in->MultisampleEnable, in->AntialiasedLineEnable};
    return TRUE;
}

static BOOL osvgpu_signature_11_1(D3D10DDIARG_SIGNATURE_ENTRY *out,
    const D3D11_1DDIARG_SIGNATURE_ENTRY *in, UINT count)
{
    if (count > OSVGPU_SHADER_MAX_SIGNATURES || (count && !in)) return FALSE;
    for (UINT i = 0; i < count; ++i) {
        out[i].SystemValue = in[i].SystemValue;
        out[i].Register = in[i].Register;
        out[i].Mask = in[i].Mask;
    }
    return TRUE;
}

static void APIENTRY osvgpu_discard_11_1(D3D10DDI_HDEVICE h, D3D11DDI_HANDLETYPE type,
    void *view, const D3D10_DDI_RECT *rects, UINT count)
{
    (void)h; (void)type; (void)view; (void)rects; (void)count;
}

static void APIENTRY osvgpu_debug_11_1(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER shader,
    UINT bytes, const void *data)
{
    (void)h; (void)shader; (void)bytes; (void)data;
}

static void APIENTRY osvgpu_flip_11_1(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE a,
    D3D10DDI_HRESOURCE b, UINT flags, BOOL *supported)
{
    (void)h; (void)a; (void)b; (void)flags;
    *supported = FALSE;
}

static void APIENTRY osvgpu_clear_11_1(D3D10DDI_HDEVICE h, D3D11DDI_HANDLETYPE type,
    void *view, const FLOAT color[4], const D3D10_DDI_RECT *rects, UINT count)
{
    (void)rects;
    if (type == D3D10DDI_HT_RENDERTARGETVIEW && !count && color) {
        FLOAT value[4];
        memcpy(value, color, sizeof(value));
        osvgpu_clear_rtv(h, (D3D10DDI_HRENDERTARGETVIEW){view}, value);
    }
    else osvgpu_11_refuse(h);
}

static SIZE_T APIENTRY osvgpu_calc_blend_11_1(D3D10DDI_HDEVICE h, const D3D11_1_DDI_BLEND_DESC *args)
{
    D3D10_1_DDI_BLEND_DESC desc;
    return osvgpu_blend_desc_11_1(args, &desc) ?
        osvgpu_calc_private_blend_10_1_state_size(h, &desc) : OSVGPU_REFUSED_SIZE;
}

static void APIENTRY osvgpu_create_blend_11_1(D3D10DDI_HDEVICE h, const D3D11_1_DDI_BLEND_DESC *args,
    D3D10DDI_HBLENDSTATE state, D3D10DDI_HRTBLENDSTATE runtime)
{
    D3D10_1_DDI_BLEND_DESC desc;
    if (osvgpu_blend_desc_11_1(args, &desc))
        osvgpu_create_blend_10_1_state(h, &desc, state, runtime);
    else osvgpu_11_refuse(h);
}

static SIZE_T APIENTRY osvgpu_calc_raster_11_1(D3D10DDI_HDEVICE h, const D3D11_1_DDI_RASTERIZER_DESC *args)
{
    D3D10_DDI_RASTERIZER_DESC desc;
    return osvgpu_raster_desc_11_1(args, &desc) ?
        osvgpu_calc_private_rasterizer_state_size(h, &desc) : OSVGPU_REFUSED_SIZE;
}

static void APIENTRY osvgpu_create_raster_11_1(D3D10DDI_HDEVICE h, const D3D11_1_DDI_RASTERIZER_DESC *args,
    D3D10DDI_HRASTERIZERSTATE state, D3D10DDI_HRTRASTERIZERSTATE runtime)
{
    D3D10_DDI_RASTERIZER_DESC desc;
    if (osvgpu_raster_desc_11_1(args, &desc))
        osvgpu_create_rasterizer_state(h, &desc, state, runtime);
    else osvgpu_11_refuse(h);
}

struct osvgpu_stage_io {
    D3D10DDIARG_STAGE_IO_SIGNATURES io;
    D3D10DDIARG_SIGNATURE_ENTRY input[OSVGPU_SHADER_MAX_SIGNATURES];
    D3D10DDIARG_SIGNATURE_ENTRY output[OSVGPU_SHADER_MAX_SIGNATURES];
};

static BOOL osvgpu_stage_io(const D3D11_1DDIARG_STAGE_IO_SIGNATURES *in, struct osvgpu_stage_io *out)
{
    if (!in) return TRUE;
    if (!osvgpu_signature_11_1(out->input, in->pInputSignatureDeprecated, in->NumInputSignatureEntries)) return FALSE;
    out->io.pInputSignature = out->input;
    out->io.NumInputSignatureEntries = in->NumInputSignatureEntries;
    if (!osvgpu_signature_11_1(out->output, in->pOutputSignatureDeprecated, in->NumOutputSignatureEntries)) return FALSE;
    out->io.pOutputSignature = out->output;
    out->io.NumOutputSignatureEntries = in->NumOutputSignatureEntries;
    return TRUE;
}

static SIZE_T APIENTRY osvgpu_11_calc_shader_size_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    struct osvgpu_stage_io converted;
    if (!osvgpu_stage_io(sig, &converted)) return OSVGPU_REFUSED_SIZE;
    return osvgpu_11_calc_shader_size(h, args, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_create_vs_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    struct osvgpu_stage_io converted;
    if (!osvgpu_stage_io(sig, &converted)) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_create_vs(h, args, shader, runtime, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_create_ps_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    struct osvgpu_stage_io converted;
    if (!osvgpu_stage_io(sig, &converted)) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_create_ps(h, args, shader, runtime, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_create_gs_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    struct osvgpu_stage_io converted;
    if (!osvgpu_stage_io(sig, &converted)) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_create_gs(h, args, shader, runtime, sig ? &converted.io : NULL);
}

static SIZE_T APIENTRY osvgpu_calc_gs_so_11_adapter(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    struct osvgpu_stage_io converted;
    if (!osvgpu_stage_io(sig, &converted)) return OSVGPU_REFUSED_SIZE;
    return osvgpu_calc_gs_so_11(h, args, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_create_gs_so_11_adapter(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    struct osvgpu_stage_io converted;
    if (!osvgpu_stage_io(sig, &converted)) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_create_gs_so_11(h, args, shader, runtime, sig ? &converted.io : NULL);
}

struct osvgpu_tess_io {
    D3D11DDIARG_TESSELLATION_IO_SIGNATURES io;
    D3D10DDIARG_SIGNATURE_ENTRY input[OSVGPU_SHADER_MAX_SIGNATURES];
    D3D10DDIARG_SIGNATURE_ENTRY output[OSVGPU_SHADER_MAX_SIGNATURES];
    D3D10DDIARG_SIGNATURE_ENTRY patchconstant[OSVGPU_SHADER_MAX_SIGNATURES];
};

static BOOL osvgpu_tess_io(const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *in, struct osvgpu_tess_io *out)
{
    if (!in) return TRUE;
    if (!osvgpu_signature_11_1(out->input, in->pInputSignatureDeprecated, in->NumInputSignatureEntries)) return FALSE;
    out->io.pInputSignature = out->input;
    out->io.NumInputSignatureEntries = in->NumInputSignatureEntries;
    if (!osvgpu_signature_11_1(out->output, in->pOutputSignatureDeprecated, in->NumOutputSignatureEntries)) return FALSE;
    out->io.pOutputSignature = out->output;
    out->io.NumOutputSignatureEntries = in->NumOutputSignatureEntries;
    if (!osvgpu_signature_11_1(out->patchconstant, in->pPatchConstantSignatureDeprecated, in->NumPatchConstantSignatureEntries)) return FALSE;
    out->io.pPatchConstantSignature = out->patchconstant;
    out->io.NumPatchConstantSignatureEntries = in->NumPatchConstantSignatureEntries;
    return TRUE;
}

static SIZE_T APIENTRY osvgpu_11_calc_tessellation_shader_size_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig)
{
    struct osvgpu_tess_io converted;
    if (!osvgpu_tess_io(sig, &converted)) return OSVGPU_REFUSED_SIZE;
    return osvgpu_11_calc_tessellation_shader_size(h, args, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_11_create_hull_shader_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig)
{
    struct osvgpu_tess_io converted;
    if (!osvgpu_tess_io(sig, &converted)) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_11_create_hull_shader(h, args, shader, runtime, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_11_create_domain_shader_adapter(D3D10DDI_HDEVICE h, const UINT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime,
    const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig)
{
    struct osvgpu_tess_io converted;
    if (!osvgpu_tess_io(sig, &converted)) {
        osvgpu_11_refuse(h);
        return;
    }
    osvgpu_11_create_domain_shader(h, args, shader, runtime, sig ? &converted.io : NULL);
}

static void APIENTRY osvgpu_video_format_support(D3D10DDI_HDEVICE h, DXGI_FORMAT f, UINT *support)
{
    osvgpu_check_format_support(h,f,support);
    if (!support || !osvgpu_device_from_handle(h)) return;
    if (f==DXGI_FORMAT_NV12 || f==DXGI_FORMAT_B8G8R8A8_UNORM)
        *support |= D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_OUTPUT;
    if (f==DXGI_FORMAT_NV12 || f==DXGI_FORMAT_B8G8R8A8_UNORM || f==DXGI_FORMAT_R8G8B8A8_UNORM)
        *support |= D3D11_1DDI_FORMAT_SUPPORT_VIDEO_PROCESSOR_INPUT;
}

static void osvgpu_init_11_1_table(D3D11_1DDI_DEVICEFUNCS *out, osvgpu_umd_device *d)
{
    D3D11DDI_DEVICEFUNCS base;
    osvgpu_init_11_table(&base, d);
    *out = (D3D11_1DDI_DEVICEFUNCS){
        .pfnDefaultConstantBufferUpdateSubresourceUP = osvgpu_update_11_1,
        .pfnVsSetConstantBuffers = osvgpu_vs_range,
        .pfnPsSetShaderResources = base.pfnPsSetShaderResources,
        .pfnPsSetShader = base.pfnPsSetShader,
        .pfnPsSetSamplers = base.pfnPsSetSamplers,
        .pfnVsSetShader = base.pfnVsSetShader,
        .pfnDrawIndexed = base.pfnDrawIndexed,
        .pfnDraw = base.pfnDraw,
        .pfnDynamicIABufferMapNoOverwrite = base.pfnDynamicIABufferMapNoOverwrite,
        .pfnDynamicIABufferUnmap = base.pfnDynamicIABufferUnmap,
        .pfnDynamicConstantBufferMapDiscard = base.pfnDynamicConstantBufferMapDiscard,
        .pfnDynamicIABufferMapDiscard = base.pfnDynamicIABufferMapDiscard,
        .pfnDynamicConstantBufferUnmap = base.pfnDynamicConstantBufferUnmap,
        .pfnPsSetConstantBuffers = osvgpu_ps_range,
        .pfnIaSetInputLayout = base.pfnIaSetInputLayout,
        .pfnIaSetVertexBuffers = base.pfnIaSetVertexBuffers,
        .pfnIaSetIndexBuffer = base.pfnIaSetIndexBuffer,
        .pfnDrawIndexedInstanced = base.pfnDrawIndexedInstanced,
        .pfnDrawInstanced = base.pfnDrawInstanced,
        .pfnDynamicResourceMapDiscard = base.pfnDynamicResourceMapDiscard,
        .pfnDynamicResourceUnmap = base.pfnDynamicResourceUnmap,
        .pfnGsSetConstantBuffers = osvgpu_gs_range,
        .pfnGsSetShader = base.pfnGsSetShader,
        .pfnIaSetTopology = base.pfnIaSetTopology,
        .pfnStagingResourceMap = base.pfnStagingResourceMap,
        .pfnStagingResourceUnmap = base.pfnStagingResourceUnmap,
        .pfnVsSetShaderResources = base.pfnVsSetShaderResources,
        .pfnVsSetSamplers = base.pfnVsSetSamplers,
        .pfnGsSetShaderResources = base.pfnGsSetShaderResources,
        .pfnGsSetSamplers = base.pfnGsSetSamplers,
        .pfnSetRenderTargets = base.pfnSetRenderTargets,
        .pfnShaderResourceViewReadAfterWriteHazard = base.pfnShaderResourceViewReadAfterWriteHazard,
        .pfnResourceReadAfterWriteHazard = base.pfnResourceReadAfterWriteHazard,
        .pfnSetBlendState = base.pfnSetBlendState,
        .pfnSetDepthStencilState = base.pfnSetDepthStencilState,
        .pfnSetRasterizerState = base.pfnSetRasterizerState,
        .pfnQueryEnd = base.pfnQueryEnd,
        .pfnQueryBegin = base.pfnQueryBegin,
        .pfnResourceCopyRegion = osvgpu_copy_11_1,
        .pfnResourceUpdateSubresourceUP = osvgpu_update_11_1,
        .pfnSoSetTargets = base.pfnSoSetTargets,
        .pfnDrawAuto = base.pfnDrawAuto,
        .pfnSetViewports = base.pfnSetViewports,
        .pfnSetScissorRects = base.pfnSetScissorRects,
        .pfnClearRenderTargetView = base.pfnClearRenderTargetView,
        .pfnClearDepthStencilView = base.pfnClearDepthStencilView,
        .pfnSetPredication = base.pfnSetPredication,
        .pfnQueryGetData = base.pfnQueryGetData,
        .pfnFlush = osvgpu_flush_11_1,
        .pfnGenMips = base.pfnGenMips,
        .pfnResourceCopy = base.pfnResourceCopy,
        .pfnResourceResolveSubresource = base.pfnResourceResolveSubresource,
        .pfnResourceMap = base.pfnResourceMap,
        .pfnResourceUnmap = base.pfnResourceUnmap,
        .pfnResourceIsStagingBusy = base.pfnResourceIsStagingBusy,
        .pfnRelocateDeviceFuncs = osvgpu_relocate_11_1,
        .pfnCalcPrivateResourceSize = base.pfnCalcPrivateResourceSize,
        .pfnCalcPrivateOpenedResourceSize = base.pfnCalcPrivateOpenedResourceSize,
        .pfnCreateResource = base.pfnCreateResource,
        .pfnOpenResource = base.pfnOpenResource,
        .pfnDestroyResource = base.pfnDestroyResource,
        .pfnCalcPrivateShaderResourceViewSize = base.pfnCalcPrivateShaderResourceViewSize,
        .pfnCreateShaderResourceView = base.pfnCreateShaderResourceView,
        .pfnDestroyShaderResourceView = base.pfnDestroyShaderResourceView,
        .pfnCalcPrivateRenderTargetViewSize = base.pfnCalcPrivateRenderTargetViewSize,
        .pfnCreateRenderTargetView = base.pfnCreateRenderTargetView,
        .pfnDestroyRenderTargetView = base.pfnDestroyRenderTargetView,
        .pfnCalcPrivateDepthStencilViewSize = base.pfnCalcPrivateDepthStencilViewSize,
        .pfnCreateDepthStencilView = base.pfnCreateDepthStencilView,
        .pfnDestroyDepthStencilView = base.pfnDestroyDepthStencilView,
        .pfnCalcPrivateElementLayoutSize = base.pfnCalcPrivateElementLayoutSize,
        .pfnCreateElementLayout = base.pfnCreateElementLayout,
        .pfnDestroyElementLayout = base.pfnDestroyElementLayout,
        .pfnCalcPrivateBlendStateSize = osvgpu_calc_blend_11_1,
        .pfnCreateBlendState = osvgpu_create_blend_11_1,
        .pfnDestroyBlendState = base.pfnDestroyBlendState,
        .pfnCalcPrivateDepthStencilStateSize = base.pfnCalcPrivateDepthStencilStateSize,
        .pfnCreateDepthStencilState = base.pfnCreateDepthStencilState,
        .pfnDestroyDepthStencilState = base.pfnDestroyDepthStencilState,
        .pfnCalcPrivateRasterizerStateSize = osvgpu_calc_raster_11_1,
        .pfnCreateRasterizerState = osvgpu_create_raster_11_1,
        .pfnDestroyRasterizerState = base.pfnDestroyRasterizerState,
        .pfnCalcPrivateShaderSize = osvgpu_11_calc_shader_size_adapter,
        .pfnCreateVertexShader = osvgpu_create_vs_adapter,
        .pfnCreateGeometryShader = osvgpu_create_gs_adapter,
        .pfnCreatePixelShader = osvgpu_create_ps_adapter,
        .pfnCalcPrivateGeometryShaderWithStreamOutput = osvgpu_calc_gs_so_11_adapter,
        .pfnCreateGeometryShaderWithStreamOutput = osvgpu_create_gs_so_11_adapter,
        .pfnDestroyShader = base.pfnDestroyShader,
        .pfnCalcPrivateSamplerSize = base.pfnCalcPrivateSamplerSize,
        .pfnCreateSampler = base.pfnCreateSampler,
        .pfnDestroySampler = base.pfnDestroySampler,
        .pfnCalcPrivateQuerySize = base.pfnCalcPrivateQuerySize,
        .pfnCreateQuery = base.pfnCreateQuery,
        .pfnDestroyQuery = base.pfnDestroyQuery,
        .pfnCheckFormatSupport = osvgpu_video_format_support,
        .pfnCheckMultisampleQualityLevels = base.pfnCheckMultisampleQualityLevels,
        .pfnCheckCounterInfo = base.pfnCheckCounterInfo,
        .pfnCheckCounter = base.pfnCheckCounter,
        .pfnDestroyDevice = base.pfnDestroyDevice,
        .pfnSetTextFilterSize = base.pfnSetTextFilterSize,
        .pfnResourceConvert = base.pfnResourceConvert,
        .pfnResourceConvertRegion = osvgpu_copy_11_1,
        .pfnDrawIndexedInstancedIndirect = base.pfnDrawIndexedInstancedIndirect,
        .pfnDrawInstancedIndirect = base.pfnDrawInstancedIndirect,
        .pfnCommandListExecute = base.pfnCommandListExecute,
        .pfnHsSetShaderResources = base.pfnHsSetShaderResources,
        .pfnHsSetShader = base.pfnHsSetShader,
        .pfnHsSetSamplers = base.pfnHsSetSamplers,
        .pfnHsSetConstantBuffers = osvgpu_hs_range,
        .pfnDsSetShaderResources = base.pfnDsSetShaderResources,
        .pfnDsSetShader = base.pfnDsSetShader,
        .pfnDsSetSamplers = base.pfnDsSetSamplers,
        .pfnDsSetConstantBuffers = osvgpu_ds_range,
        .pfnCreateHullShader = osvgpu_11_create_hull_shader_adapter,
        .pfnCreateDomainShader = osvgpu_11_create_domain_shader_adapter,
        .pfnCheckDeferredContextHandleSizes = base.pfnCheckDeferredContextHandleSizes,
        .pfnCalcDeferredContextHandleSize = base.pfnCalcDeferredContextHandleSize,
        .pfnCalcPrivateDeferredContextSize = base.pfnCalcPrivateDeferredContextSize,
        .pfnCreateDeferredContext = base.pfnCreateDeferredContext,
        .pfnAbandonCommandList = base.pfnAbandonCommandList,
        .pfnCalcPrivateCommandListSize = base.pfnCalcPrivateCommandListSize,
        .pfnCreateCommandList = base.pfnCreateCommandList,
        .pfnDestroyCommandList = base.pfnDestroyCommandList,
        .pfnCalcPrivateTessellationShaderSize = osvgpu_11_calc_tessellation_shader_size_adapter,
        .pfnPsSetShaderWithIfaces = base.pfnPsSetShaderWithIfaces,
        .pfnVsSetShaderWithIfaces = base.pfnVsSetShaderWithIfaces,
        .pfnGsSetShaderWithIfaces = base.pfnGsSetShaderWithIfaces,
        .pfnHsSetShaderWithIfaces = base.pfnHsSetShaderWithIfaces,
        .pfnDsSetShaderWithIfaces = base.pfnDsSetShaderWithIfaces,
        .pfnCsSetShaderWithIfaces = base.pfnCsSetShaderWithIfaces,
        .pfnCreateComputeShader = base.pfnCreateComputeShader,
        .pfnCsSetShader = base.pfnCsSetShader,
        .pfnCsSetShaderResources = base.pfnCsSetShaderResources,
        .pfnCsSetSamplers = base.pfnCsSetSamplers,
        .pfnCsSetConstantBuffers = osvgpu_cs_range,
        .pfnCalcPrivateUnorderedAccessViewSize = base.pfnCalcPrivateUnorderedAccessViewSize,
        .pfnCreateUnorderedAccessView = base.pfnCreateUnorderedAccessView,
        .pfnDestroyUnorderedAccessView = base.pfnDestroyUnorderedAccessView,
        .pfnClearUnorderedAccessViewUint = base.pfnClearUnorderedAccessViewUint,
        .pfnClearUnorderedAccessViewFloat = base.pfnClearUnorderedAccessViewFloat,
        .pfnCsSetUnorderedAccessViews = base.pfnCsSetUnorderedAccessViews,
        .pfnDispatch = base.pfnDispatch,
        .pfnDispatchIndirect = base.pfnDispatchIndirect,
        .pfnSetResourceMinLOD = base.pfnSetResourceMinLOD,
        .pfnCopyStructureCount = base.pfnCopyStructureCount,
        .pfnRecycleCommandList = base.pfnRecycleCommandList,
        .pfnRecycleCreateCommandList = base.pfnRecycleCreateCommandList,
        .pfnRecycleCreateDeferredContext = base.pfnRecycleCreateDeferredContext,
        .pfnRecycleDestroyCommandList = base.pfnRecycleDestroyCommandList,
        .pfnDiscard = osvgpu_discard_11_1,
        .pfnAssignDebugBinary = osvgpu_debug_11_1,
        .pfnDynamicConstantBufferMapNoOverwrite = osvgpu_resource_map,
        .pfnCheckDirectFlipSupport = osvgpu_flip_11_1,
        .pfnClearView = osvgpu_clear_11_1,
    };
}

static HRESULT APIENTRY osvgpu_blt1(DXGI_DDI_ARG_BLT1 *args)
{
    if (!args) return E_INVALIDARG;
    osvgpu_umd_device *device = osvgpu_dxgi_device(args->hDevice);
    osvgpu_umd_resource *src = device ? osvgpu_dxgi_resource(args->hSrcResource, device) : NULL;
    if (!src || args->SrcLeft || args->SrcTop || args->SrcRight != src->desc.width ||
        args->SrcBottom != src->desc.height) return DXGI_ERROR_UNSUPPORTED;
    DXGI_DDI_ARG_BLT blt = {args->hDevice, args->hDstResource, args->DstSubresource,
        args->DstLeft, args->DstTop, args->DstRight, args->DstBottom,
        args->hSrcResource, args->SrcSubresource, args->Flags, args->Rotate};
    return osvgpu_dxgi_blt(&blt);
}

static HRESULT APIENTRY osvgpu_offer(DXGI_DDI_ARG_OFFERRESOURCES *args)
{
    (void)args;
    return DXGI_ERROR_UNSUPPORTED;
}

static HRESULT APIENTRY osvgpu_reclaim(DXGI_DDI_ARG_RECLAIMRESOURCES *args)
{
    (void)args;
    return DXGI_ERROR_UNSUPPORTED;
}

#include "osvgpu_umd_video.inc"
