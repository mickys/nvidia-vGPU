#include "osvgpu/wddm_compute_store_profile.h"

/* SM5 RWByteAddressBuffer.Store(immediate byte offset, immediate uint).
 * Decode the complete program before emitting the shared bounded SM89 store. */
static HRESULT osvgpu_d3d12_compile_store(struct osvgpu_d3d12_device *dev,
    const struct osvgpu_d3d12_shader *shader, struct osvgpu_d3d12_pipeline *p)
{
    UINT n;
    const UINT *code = shader ? osvgpu_d3d12_tokens(shader, &n) : NULL;
    if (!code || n < 2 || code[0] != 0x50050 || code[1] > n ||
        osvgpu_shader_validate_framing(code, n)) return DXGI_ERROR_UNSUPPORTED;
    BOOL raw = FALSE, group = FALSE, store = FALSE, end = FALSE;
    UINT value = 0, offset = 0;
    for (UINT i = 2; i < code[1];) {
        const UINT *op = code+i;
        UINT token = op[0];
        if (((token & ~0x4800u) == 0x0100006a) && !store) { /* refactoringAllowed */ }
        else if (token == 0x0300009d && !raw && !store &&
            (op[1] & ~0xfffu) == 0x0011e000 && op[2] == 0) raw = TRUE;
        else if (token == 0x0400009b && !group && !store && op[1] == 1 && op[2] == 1 && op[3] == 1)
            group = TRUE;
        else if ((token & 0x80ffffffu) == 0xa6 && raw && group && !store) {
            UINT length = token >> 24;
            if (length < 7 || op[1] != 0x0011e012 || op[2]) return DXGI_ERROR_UNSUPPORTED;
            UINT addr = op[3] == 0x4001 ? 2 : op[3] == 0x4002 ? 5 : 0;
            if (!addr || 3 + addr + 2 > length) return DXGI_ERROR_UNSUPPORTED;
            UINT data = op[3+addr] == 0x4001 ? 2 : op[3+addr] == 0x4002 ? 5 : 0;
            if (!data || length != 3 + addr + data) return DXGI_ERROR_UNSUPPORTED;
            offset = op[4]; value = op[4+addr];
            if (offset > 252 || offset % 4) return DXGI_ERROR_UNSUPPORTED;
            store = TRUE;
        } else if (token == 0x0100003e && group && (store || !raw) && i + 1 == code[1]) end = TRUE;
        else return DXGI_ERROR_UNSUPPORTED;
        i += (token >> 24) & 127;
    }
    if (!end) return DXGI_ERROR_UNSUPPORTED;
    if (!store) return S_OK;
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    (void)dev;
    p->static_store = TRUE;
    p->store_offset = offset;
    p->store_value = value;
    return S_OK;
#else
    const D3D12DDIARG_CREATEHEAP_0001 props = {.CPUPageProperty = D3D12DDI_CPU_PAGE_PROPERTY_WRITE_BACK};
    HRESULT hr = osvgpu_d3d12_new_backing(dev, &props, sizeof(osvgpu_compute_store_fixture), &p->compute_code);
    if (SUCCEEDED(hr)) {
        p->store_offset = offset;
        osvgpu_wddm_emit_static_store(p->compute_code->memory, value, offset);
    }
    return hr;
#endif
}

static void APIENTRY osvgpu_d3d12_dispatch(D3D12DDI_HCOMMANDLIST handle, UINT x, UINT y, UINT z)
{
    struct osvgpu_d3d12_list *list = osvgpu_d3d12_list_from(handle);
    if (!list || !x || !y || !z) return;
    const struct osvgpu_d3d12_pipeline *p = list->pipeline.pDrvPrivate;
    const struct osvgpu_d3d12_root *root = list->compute_root.pDrvPrivate;
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    if (!list->recording || list->queue_class == D3D12DDI_COMMAND_QUEUE_FLAG_COPY) {
        osvgpu_d3d12_fail_list(list, E_INVALIDARG);
        return;
    }
    if (root && root->tag == OSVGPU_D3D12_ROOT_TAG) {
        for (UINT i = 0; i < root->desc.NumParameters; ++i) {
            D3D12DDI_ROOT_PARAMETER_TYPE type = root->desc.pRootParameters[i].ParameterType;
            if ((type == D3D12DDI_ROOT_PARAMETER_TYPE_UAV || type == D3D12DDI_ROOT_PARAMETER_TYPE_SRV ||
                 type == D3D12DDI_ROOT_PARAMETER_TYPE_CBV) && !list->compute_address[i]) {
                osvgpu_d3d12_fail_list(list, E_INVALIDARG);
                return;
            }
        }
    }
#endif
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
    if (p && p->unsupported_compute) goto unsupported;
    const BOOL store = p && p->static_store;
#else
    const BOOL store = p && p->compute_code;
#endif
    if (p && p->tag == OSVGPU_D3D12_COMPUTE_PSO && !store) return;
    if (!osvgpu_d3d12_target_ready(list) || x != 1 || y != 1 || z != 1 ||
        !root || root->tag != OSVGPU_D3D12_ROOT_TAG || !p || p->tag != OSVGPU_D3D12_COMPUTE_PSO ||
        !store || list->dispatch_count >= 4 ||
        list->count + 6 + OSVGPU_HOST_SEMA_DWORDS + (list->dispatch_count+1)*OSVGPU_D3D12_DISPATCH_DWORDS > OSVGPU_D3D12_LIST_DWORDS)
        goto unsupported;
    for (UINT i = 0; i < root->desc.NumParameters; ++i) {
        const D3D12DDI_ROOT_PARAMETER_0013 *param = root->desc.pRootParameters+i;
        if (param->ParameterType != D3D12DDI_ROOT_PARAMETER_TYPE_UAV || param->ShaderVisibility ||
            param->Descriptor.RegisterSpace || param->Descriptor.ShaderRegister) continue;
        UINT offset;
        struct osvgpu_draw_allocation a;
        D3D12DDI_VERTEX_BUFFER_VIEW range = {.BufferLocation = list->compute_address[i],
            .SizeInBytes = p->store_offset + 4};
        if ((range.BufferLocation & 3) || !osvgpu_d3d12_vertex_allocation(list->device, &range, &a, &offset))
            goto unsupported;
        BOOL writable = FALSE;
        AcquireSRWLockShared(&list->device->buffer_lock);
        for (const struct osvgpu_d3d12_resource *r = list->device->buffers; r; r = r->next_buffer) {
            if (r->backing->address + r->offset == a.gpu_va &&
                (r->resource_flags & D3D12DDI_RESOURCE_FLAG_0022_UNORDERED_ACCESS)) { writable = TRUE; break; }
        }
        ReleaseSRWLockShared(&list->device->buffer_lock);
        if (!writable) goto unsupported;
        list->dispatch[list->dispatch_count++] = (struct osvgpu_d3d12_dispatch_record){
            .word = list->count,
#if OSVGPU_INTERNAL_D3D12_COMPUTE_STATE
            .value = p->store_value,
#else
            .code = {p->compute_code->address, p->compute_code->bytes},
#endif
            .storage = {a.gpu_va, a.bytes}, .packet = {.magic = OSVGPU_WDDM_COMMAND_MAGIC,
                .version = OSVGPU_WDDM_COMMAND_VERSION, .size = sizeof(struct osvgpu_wddm_compute_prepare),
                .operation = OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE, .code_bytes = sizeof(osvgpu_compute_store_fixture),
                .gprs = OSVGPU_COMPUTE_STORE_GPRS, .group_count = {1,1,1}, .format = DXGI_FORMAT_R32_UINT,
                .storage_offset = p->store_offset, .storage_min_bytes = range.SizeInBytes,
                .first_element = offset / 4, .element_count = range.SizeInBytes / 4}};
        list->count += 6 + OSVGPU_HOST_SEMA_DWORDS;
        return;
    }
unsupported:
    osvgpu_d3d12_unsupported_command(handle, offsetof(D3D12DDI_COMMAND_LIST_FUNCS_3D_0062, pfnDispatch));
}
