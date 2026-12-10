/* Each shader-visible descriptor has the 32-byte stride advertised to D3D12.
 * The draw encoder consumes this metadata and builds hardware TIC/TSC pools. */
struct osvgpu_d3d12_view {
    UINT kind;
    UINT size;
    union {
        D3D12DDI_HRESOURCE resource;
        UINT64 address;
    };
    UINT filter, u, v, w;
};
_Static_assert(sizeof(struct osvgpu_d3d12_view) == 32, "descriptor stride");
enum { OSVGPU_VIEW_SRV = 1, OSVGPU_VIEW_CBV, OSVGPU_VIEW_SAMPLER };

static void APIENTRY osvgpu_d3d12_create_srv(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_SHADER_RESOURCE_VIEW_0002 *args, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    struct osvgpu_d3d12_view *view = (void *)dst.ptr;
    if (!view) return;
    *view = (struct osvgpu_d3d12_view){0};
    if (!args || args->ResourceDimension != D3D12DDI_RD_TEXTURE2D ||
        !osvgpu_d3d12_color_format(args->Format) ||
        args->Tex2D.ArraySize != 1 || args->Tex2D.FirstArraySlice || args->Tex2D.PlaneSlice ||
        args->Tex2D.ResourceMinLODClamp || !args->Tex2D.MipLevels ||
        args->Shader4ComponentMapping != D3D12DDI_ENCODE_SHADER_4_COMPONENT_MAPPING(0,1,2,3))
        return;
    const struct osvgpu_d3d12_resource *r =
        osvgpu_d3d12_resource_from(osvgpu_d3d12_device_from(device), args->hDrvResource);
    if (r && r->format == args->Format) {
        UINT mips = r->gpu_flags & OSVGPU_UMD_RESOURCE_TILED_MIPS ? osvgpu_umd_mip_count(r->gpu_flags) : 1;
        UINT first = args->Tex2D.MostDetailedMip;
        UINT count = args->Tex2D.MipLevels;
        if (count == UINT_MAX && first < mips) count = mips - first;
        if (first < mips && count <= mips - first)
            *view = (struct osvgpu_d3d12_view){.kind = OSVGPU_VIEW_SRV, .resource = args->hDrvResource,
                .u = first, .size = count};
    }
}

static void APIENTRY osvgpu_d3d12_create_cbv(D3D12DDI_HDEVICE device,
    const D3D12DDI_CONSTANT_BUFFER_VIEW_DESC *args, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    (void)device;
    struct osvgpu_d3d12_view *view = (void *)dst.ptr;
    if (view) *view = !args || !args->SizeInBytes || args->SizeInBytes > 65536 ||
        ((args->BufferLocation | args->SizeInBytes) & 255) ? (struct osvgpu_d3d12_view){0} :
        (struct osvgpu_d3d12_view){.kind = OSVGPU_VIEW_CBV, .address = args->BufferLocation,
            .size = args->SizeInBytes};
}

static void APIENTRY osvgpu_d3d12_create_sampler(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_SAMPLER *args, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst)
{
    (void)device;
    const D3D12DDI_SAMPLER_DESC *s = args ? args->pSamplerDesc : NULL;
    struct osvgpu_d3d12_view *view = (void *)dst.ptr;
    if (view) *view = !s || s->MipLODBias || s->MinLOD > 0 || s->MaxLOD < 0 ?
        (struct osvgpu_d3d12_view){0} : (struct osvgpu_d3d12_view){
            .kind = OSVGPU_VIEW_SAMPLER, .size = s->MaxLOD >= 15.996f ? 4095u : (UINT)(s->MaxLOD * 256), .filter = s->Filter, .u = s->AddressU,
            .v = s->AddressV, .w = s->AddressW};
}

static void APIENTRY osvgpu_d3d12_copy_descriptors_simple(D3D12DDI_HDEVICE device,
    UINT count, D3D12DDI_CPU_DESCRIPTOR_HANDLE dst, D3D12DDI_CPU_DESCRIPTOR_HANDLE src,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
    (void)device; (void)type;
    if (count && dst.ptr && src.ptr)
        memmove((void *)dst.ptr, (const void *)src.ptr, (SIZE_T)count * 32);
}

static void APIENTRY osvgpu_d3d12_copy_descriptors(D3D12DDI_HDEVICE device,
    UINT nd, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *dst, const UINT *ds,
    UINT ns, const D3D12DDI_CPU_DESCRIPTOR_HANDLE *src, const UINT *ss,
    D3D12DDI_DESCRIPTOR_HEAP_TYPE type)
{
    UINT d = 0, s = 0, di = 0, si = 0;
    while (d < nd && s < ns) {
        UINT dn = ds ? ds[d] : 1, sn = ss ? ss[s] : 1;
        UINT n = min(dn - di, sn - si);
        osvgpu_d3d12_copy_descriptors_simple(device, n,
            (D3D12DDI_CPU_DESCRIPTOR_HANDLE){dst[d].ptr + (SIZE_T)di * 32},
            (D3D12DDI_CPU_DESCRIPTOR_HANDLE){src[s].ptr + (SIZE_T)si * 32}, type);
        di += n; si += n;
        if (di == dn) { ++d; di = 0; }
        if (si == sn) { ++s; si = 0; }
    }
}

static void APIENTRY osvgpu_d3d12_create_dsv(D3D12DDI_HDEVICE device,
    const D3D12DDIARG_CREATE_DEPTH_STENCIL_VIEW *args, D3D12DDI_CPU_DESCRIPTOR_HANDLE dest)
{
    D3D12DDI_HRESOURCE *slot = (void *)dest.ptr;
    if (!slot) return;
    *slot = (D3D12DDI_HRESOURCE){0};
    if (!args || args->Format != DXGI_FORMAT_D32_FLOAT || args->Flags ||
        args->ResourceDimension != D3D12DDI_RD_TEXTURE2D || args->Tex2D.MipSlice ||
        args->Tex2D.FirstArraySlice || args->Tex2D.ArraySize != 1) return;
    const struct osvgpu_d3d12_resource *r = osvgpu_d3d12_resource_from(
        osvgpu_d3d12_device_from(device), args->hDrvResource);
    if (r && r->gpu_flags == OSVGPU_UMD_RESOURCE_DEPTH) *slot = args->hDrvResource;
}

static void APIENTRY osvgpu_d3d12_clear_dsv(D3D12DDI_HCOMMANDLIST handle,
    D3D12DDI_CPU_DESCRIPTOR_HANDLE view, UINT flags, FLOAT depth, UINT8 stencil,
    UINT rect_count, const D3D12DDI_RECT *rects)
{
    (void)rects; (void)stencil;
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list) return;
    if (!osvgpu_d3d12_target_ready(list) || !view.ptr || rect_count || flags != 1)
        goto unsupported;
    const struct osvgpu_d3d12_resource *r =
        osvgpu_d3d12_resource_from(list->device, *(const D3D12DDI_HRESOURCE *)view.ptr);
    UINT bits;
    memcpy(&bits, &depth, sizeof(bits));
    size_t written;
    if (!r || r->gpu_flags != OSVGPU_UMD_RESOURCE_DEPTH ||
        osvgpu_encode_c997_depth_clear(r->backing->address + r->offset, r->width, r->height,
            r->pitch, r->bytes, r->format, bits, 0, 1, list->words + list->count,
            OSVGPU_D3D12_LIST_DWORDS - list->count, &written))
        goto unsupported;
    list->count += (UINT)written;
    return;
unsupported:
    osvgpu_d3d12_unsupported_command(handle,
        offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnClearDepthStencilView));
}
