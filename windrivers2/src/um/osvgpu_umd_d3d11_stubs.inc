/* SPDX-License-Identifier: MIT */
/* Stubs for the slots of the D3D11 device table that have no implementation
 * (card #277), included by osvgpu_umd_stub.c with OSVGPU_INTERNAL_D3D11_DDI.
 * A call through an empty slot would crash the calling program. A call that
 * only unbinds, or releases what no stub ever made, does nothing: a runtime may
 * make one while it clears state, and nothing is bound or made here. Anything
 * that would need the missing feature reports the device removed. Each stub has
 * its slot's own header type. In a DDI trace build each stub writes its name when
 * it is reached, and "refused" when it reports, so that a guest run shows which
 * ones Windows calls (card #316). */
#if OSVGPU_DDI_TRACE
static void osvgpu_11_reached(const char *name)
{
    char line[120];
    const int length = _snprintf(line, sizeof(line), "D3D11 stub %s\r\n", name);
    if (length > 0 && length < (int)sizeof(line))
        osvgpu_trace_ddi(line, (DWORD)length);
}
#define OSVGPU_11_REACHED() osvgpu_11_reached(__func__)
#else
#define OSVGPU_11_REACHED() ((void)0)
#endif

static void osvgpu_11_refuse(D3D10DDI_HDEVICE handle)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    if (device == NULL)
        return;
#if OSVGPU_DDI_TRACE
    osvgpu_11_reached("refused");
#endif
    device->last_error = D3DDDIERR_DEVICEREMOVED;
    if (device->core_callbacks && device->core_callbacks->pfnSetErrorCb)
        device->core_callbacks->pfnSetErrorCb(device->runtime_core,
            D3DDDIERR_DEVICEREMOVED);
}

/* Refuses when any of `count` driver handles names an object. */
#define OSVGPU_11_REFUSE_BOUND(device, handles, count)      \
    do {                                                    \
        for (UINT i = 0; (handles) && i < (count); ++i)     \
            if ((handles)[i].pDrvPrivate) {                 \
                osvgpu_11_refuse(device);                   \
                return;                                     \
            }                                               \
    } while (0)

static void APIENTRY osvgpu_11_set_srvs(D3D10DDI_HDEVICE device, UINT start,
    UINT count, CONST D3D10DDI_HSHADERRESOURCEVIEW *views)
{
    OSVGPU_11_REACHED();
    (void)start;
    OSVGPU_11_REFUSE_BOUND(device, views, count);
}
static void APIENTRY osvgpu_11_set_samplers(D3D10DDI_HDEVICE device, UINT start,
    UINT count, CONST D3D10DDI_HSAMPLER *samplers)
{
    OSVGPU_11_REACHED();
    (void)start;
    OSVGPU_11_REFUSE_BOUND(device, samplers, count);
}
static void APIENTRY osvgpu_11_set_constant_buffers(D3D10DDI_HDEVICE device,
    UINT start, UINT count, CONST D3D10DDI_HRESOURCE *buffers)
{
    OSVGPU_11_REACHED();
    (void)start;
    OSVGPU_11_REFUSE_BOUND(device, buffers, count);
}
static void APIENTRY osvgpu_11_set_cs_uavs(D3D10DDI_HDEVICE device, UINT start,
    UINT count, CONST D3D11DDI_HUNORDEREDACCESSVIEW *views, CONST UINT *counts)
{
    OSVGPU_11_REACHED();
    (void)start;
    (void)counts;
    OSVGPU_11_REFUSE_BOUND(device, views, count);
}
static void APIENTRY osvgpu_11_set_shader(D3D10DDI_HDEVICE device,
    D3D10DDI_HSHADER shader)
{
    OSVGPU_11_REACHED();
    if (shader.pDrvPrivate)
        osvgpu_11_refuse(device);
}
/* Class linkage: no shader with class instances is supported. */
static void APIENTRY osvgpu_11_set_shader_with_ifaces(D3D10DDI_HDEVICE device,
    D3D10DDI_HSHADER shader, UINT count, CONST UINT *instances,
    CONST D3D11DDIARG_POINTERDATA *data)
{
    OSVGPU_11_REACHED();
    (void)instances;
    (void)data;
    if (shader.pDrvPrivate || count)
        osvgpu_11_refuse(device);
}

/* Shader creation: the runtime allocates what the size query names, and the
 * create that follows is refused. A compute shader has no size query of its own:
 * the runtime sizes it with CalcPrivateShaderSize, whose 10.x query refuses
 * compute code with (SIZE_T)-1 and reports nothing. The 11.0 table has this one
 * there instead: a pointer's size for compute, and the 10.x answer for every
 * other program. */
static SIZE_T APIENTRY osvgpu_11_calc_shader_size(D3D10DDI_HDEVICE device,
    CONST UINT *code, CONST D3D10DDIARG_STAGE_IO_SIGNATURES *signatures)
{
    /* The version token's program type 5 is compute. */
    if (code != NULL && (code[0] >> 16) == 5u) {
        OSVGPU_11_REACHED();
        return sizeof(void *);
    }
    return osvgpu_calc_shader_size(device, code, signatures);
}
static SIZE_T APIENTRY osvgpu_11_calc_gs_stream_output(D3D10DDI_HDEVICE device,
    CONST D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    CONST D3D10DDIARG_STAGE_IO_SIGNATURES *signatures)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)args;
    (void)signatures;
    return sizeof(void *);
}
static void APIENTRY osvgpu_11_create_gs_stream_output(D3D10DDI_HDEVICE device,
    CONST D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *args,
    D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime_shader,
    CONST D3D10DDIARG_STAGE_IO_SIGNATURES *signatures)
{
    OSVGPU_11_REACHED();
    (void)args;
    (void)shader;
    (void)runtime_shader;
    (void)signatures;
    osvgpu_11_refuse(device);
}
static SIZE_T APIENTRY osvgpu_11_calc_tessellation(D3D10DDI_HDEVICE device,
    CONST UINT *code, CONST D3D11DDIARG_TESSELLATION_IO_SIGNATURES *signatures)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)code;
    (void)signatures;
    return sizeof(void *);
}
static void APIENTRY osvgpu_11_create_tessellation(D3D10DDI_HDEVICE device,
    CONST UINT *code, D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime_shader,
    CONST D3D11DDIARG_TESSELLATION_IO_SIGNATURES *signatures)
{
    OSVGPU_11_REACHED();
    (void)code;
    (void)shader;
    (void)runtime_shader;
    (void)signatures;
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_create_compute(D3D10DDI_HDEVICE device,
    CONST UINT *code, D3D10DDI_HSHADER shader, D3D10DDI_HRTSHADER runtime_shader)
{
    OSVGPU_11_REACHED();
    (void)code;
    (void)shader;
    (void)runtime_shader;
    osvgpu_11_refuse(device);
}

/* Operations. */
static void APIENTRY osvgpu_11_draw_auto(D3D10DDI_HDEVICE device)
{
    OSVGPU_11_REACHED();
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_resolve(D3D10DDI_HDEVICE device,
    D3D10DDI_HRESOURCE destination, UINT destination_subresource,
    D3D10DDI_HRESOURCE source, UINT source_subresource, DXGI_FORMAT format)
{
    OSVGPU_11_REACHED();
    (void)destination;
    (void)destination_subresource;
    (void)source;
    (void)source_subresource;
    (void)format;
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_dispatch(D3D10DDI_HDEVICE device, UINT x, UINT y,
    UINT z)
{
    OSVGPU_11_REACHED();
    (void)x;
    (void)y;
    (void)z;
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_dispatch_indirect(D3D10DDI_HDEVICE device,
    D3D10DDI_HRESOURCE arguments, UINT offset)
{
    OSVGPU_11_REACHED();
    (void)arguments;
    (void)offset;
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_copy_structure_count(D3D10DDI_HDEVICE device,
    D3D10DDI_HRESOURCE destination, UINT offset,
    D3D11DDI_HUNORDEREDACCESSVIEW view)
{
    OSVGPU_11_REACHED();
    (void)destination;
    (void)offset;
    (void)view;
    osvgpu_11_refuse(device);
}
/* A size of zero, the only one this driver renders, needs nothing. */
static void APIENTRY osvgpu_11_set_text_filter_size(D3D10DDI_HDEVICE device,
    UINT width, UINT height)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)width;
    (void)height;
}

/* Deferred contexts and command lists. The adapter reports no threading caps,
 * so a runtime emulates them and should call none of these. */
static void APIENTRY osvgpu_11_check_deferred_handle_sizes(
    D3D10DDI_HDEVICE device, UINT *count, D3D11DDI_HANDLESIZE *sizes)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)sizes;
    if (count)
        *count = 0;
}
static SIZE_T APIENTRY osvgpu_11_calc_deferred_handle_size(
    D3D10DDI_HDEVICE device, D3D11DDI_HANDLETYPE type, VOID *object)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)type;
    (void)object;
    return sizeof(void *);
}
static SIZE_T APIENTRY osvgpu_11_calc_deferred_context_size(
    D3D10DDI_HDEVICE device,
    CONST D3D11DDIARG_CALCPRIVATEDEFERREDCONTEXTSIZE *args)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)args;
    return sizeof(void *);
}
static void APIENTRY osvgpu_11_create_deferred_context(D3D10DDI_HDEVICE device,
    CONST D3D11DDIARG_CREATEDEFERREDCONTEXT *args)
{
    OSVGPU_11_REACHED();
    (void)args;
    osvgpu_11_refuse(device);
}
static SIZE_T APIENTRY osvgpu_11_calc_command_list_size(D3D10DDI_HDEVICE device,
    CONST D3D11DDIARG_CREATECOMMANDLIST *args)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)args;
    return sizeof(void *);
}
static void APIENTRY osvgpu_11_create_command_list(D3D10DDI_HDEVICE device,
    CONST D3D11DDIARG_CREATECOMMANDLIST *args, D3D11DDI_HCOMMANDLIST list,
    D3D11DDI_HRTCOMMANDLIST runtime_list)
{
    OSVGPU_11_REACHED();
    (void)args;
    (void)list;
    (void)runtime_list;
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_command_list_execute(D3D10DDI_HDEVICE device,
    D3D11DDI_HCOMMANDLIST list)
{
    OSVGPU_11_REACHED();
    (void)list;
    osvgpu_11_refuse(device);
}
static void APIENTRY osvgpu_11_destroy_command_list(D3D10DDI_HDEVICE device,
    D3D11DDI_HCOMMANDLIST list)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)list;
}
static void APIENTRY osvgpu_11_abandon_command_list(D3D10DDI_HDEVICE device)
{
    OSVGPU_11_REACHED();
    (void)device;
}
static void APIENTRY osvgpu_11_recycle_command_list(D3D10DDI_HDEVICE device,
    D3D11DDI_HCOMMANDLIST list)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)list;
}
static HRESULT APIENTRY osvgpu_11_recycle_create_command_list(
    D3D10DDI_HDEVICE device, CONST D3D11DDIARG_CREATECOMMANDLIST *args,
    D3D11DDI_HCOMMANDLIST list, D3D11DDI_HRTCOMMANDLIST runtime_list)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)args;
    (void)list;
    (void)runtime_list;
    return D3DDDIERR_DEVICEREMOVED;
}
static HRESULT APIENTRY osvgpu_11_recycle_create_deferred_context(
    D3D10DDI_HDEVICE device, CONST D3D11DDIARG_CREATEDEFERREDCONTEXT *args)
{
    OSVGPU_11_REACHED();
    (void)device;
    (void)args;
    return D3DDDIERR_DEVICEREMOVED;
}
#undef OSVGPU_11_REFUSE_BOUND

/* Gives every slot that is still empty its stub. */
static void osvgpu_fill_11_stubs(D3D11DDI_DEVICEFUNCS *functions)
{
#define OSVGPU_11_STUB(slot, stub) if (!functions->slot) functions->slot = stub
    OSVGPU_11_STUB(pfnDrawAuto, osvgpu_11_draw_auto);
    OSVGPU_11_STUB(pfnResourceResolveSubresource, osvgpu_11_resolve);
    OSVGPU_11_STUB(pfnCalcPrivateGeometryShaderWithStreamOutput, osvgpu_11_calc_gs_stream_output);
    OSVGPU_11_STUB(pfnCreateGeometryShaderWithStreamOutput, osvgpu_11_create_gs_stream_output);
    OSVGPU_11_STUB(pfnSetTextFilterSize, osvgpu_11_set_text_filter_size);
    OSVGPU_11_STUB(pfnCommandListExecute, osvgpu_11_command_list_execute);
    OSVGPU_11_STUB(pfnHsSetShaderResources, osvgpu_11_set_srvs);
    OSVGPU_11_STUB(pfnHsSetShader, osvgpu_11_set_shader);
    OSVGPU_11_STUB(pfnHsSetSamplers, osvgpu_11_set_samplers);
    OSVGPU_11_STUB(pfnHsSetConstantBuffers, osvgpu_11_set_constant_buffers);
    OSVGPU_11_STUB(pfnDsSetShaderResources, osvgpu_11_set_srvs);
    OSVGPU_11_STUB(pfnDsSetShader, osvgpu_11_set_shader);
    OSVGPU_11_STUB(pfnDsSetSamplers, osvgpu_11_set_samplers);
    OSVGPU_11_STUB(pfnDsSetConstantBuffers, osvgpu_11_set_constant_buffers);
    OSVGPU_11_STUB(pfnCreateHullShader, osvgpu_11_create_tessellation);
    OSVGPU_11_STUB(pfnCreateDomainShader, osvgpu_11_create_tessellation);
    OSVGPU_11_STUB(pfnCheckDeferredContextHandleSizes, osvgpu_11_check_deferred_handle_sizes);
    OSVGPU_11_STUB(pfnCalcDeferredContextHandleSize, osvgpu_11_calc_deferred_handle_size);
    OSVGPU_11_STUB(pfnCalcPrivateDeferredContextSize, osvgpu_11_calc_deferred_context_size);
    OSVGPU_11_STUB(pfnCreateDeferredContext, osvgpu_11_create_deferred_context);
    OSVGPU_11_STUB(pfnAbandonCommandList, osvgpu_11_abandon_command_list);
    OSVGPU_11_STUB(pfnCalcPrivateCommandListSize, osvgpu_11_calc_command_list_size);
    OSVGPU_11_STUB(pfnCreateCommandList, osvgpu_11_create_command_list);
    OSVGPU_11_STUB(pfnDestroyCommandList, osvgpu_11_destroy_command_list);
    OSVGPU_11_STUB(pfnCalcPrivateTessellationShaderSize, osvgpu_11_calc_tessellation);
    OSVGPU_11_STUB(pfnPsSetShaderWithIfaces, osvgpu_11_set_shader_with_ifaces);
    OSVGPU_11_STUB(pfnVsSetShaderWithIfaces, osvgpu_11_set_shader_with_ifaces);
    OSVGPU_11_STUB(pfnGsSetShaderWithIfaces, osvgpu_11_set_shader_with_ifaces);
    OSVGPU_11_STUB(pfnHsSetShaderWithIfaces, osvgpu_11_set_shader_with_ifaces);
    OSVGPU_11_STUB(pfnDsSetShaderWithIfaces, osvgpu_11_set_shader_with_ifaces);
    OSVGPU_11_STUB(pfnCsSetShaderWithIfaces, osvgpu_11_set_shader_with_ifaces);
    OSVGPU_11_STUB(pfnCreateComputeShader, osvgpu_11_create_compute);
    OSVGPU_11_STUB(pfnCsSetShader, osvgpu_11_set_shader);
    OSVGPU_11_STUB(pfnCsSetShaderResources, osvgpu_11_set_srvs);
    OSVGPU_11_STUB(pfnCsSetSamplers, osvgpu_11_set_samplers);
    OSVGPU_11_STUB(pfnCsSetConstantBuffers, osvgpu_11_set_constant_buffers);
    OSVGPU_11_STUB(pfnCsSetUnorderedAccessViews, osvgpu_11_set_cs_uavs);
    OSVGPU_11_STUB(pfnDispatch, osvgpu_11_dispatch);
    OSVGPU_11_STUB(pfnDispatchIndirect, osvgpu_11_dispatch_indirect);
    OSVGPU_11_STUB(pfnCopyStructureCount, osvgpu_11_copy_structure_count);
    OSVGPU_11_STUB(pfnRecycleCommandList, osvgpu_11_recycle_command_list);
    OSVGPU_11_STUB(pfnRecycleCreateCommandList, osvgpu_11_recycle_create_command_list);
    OSVGPU_11_STUB(pfnRecycleCreateDeferredContext, osvgpu_11_recycle_create_deferred_context);
    OSVGPU_11_STUB(pfnRecycleDestroyCommandList, osvgpu_11_destroy_command_list);
#undef OSVGPU_11_STUB
}
