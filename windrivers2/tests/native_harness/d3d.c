// SPDX-License-Identifier: MIT
#define COBJMACROS
#define WIDL_C_INLINE_WRAPPERS
#include "d3d.h"

#include <dxgi1_4.h>
#include <string.h>

static bool reference_runtime(enum probe_adapter kind)
{
    return kind == PROBE_OURS ||
        !probe_running_under_wine();
}

static bool dxgi_identity(IDXGIAdapter1 *adapter, enum probe_adapter kind,
                          DXGI_ADAPTER_DESC1 *description)
{
    return SUCCEEDED(IDXGIAdapter1_GetDesc1(adapter, description)) &&
        probe_adapter_matches(kind, description->Description, description->VendorId,
                              description->DeviceId,
                              (description->Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0);
}

static bool same_luid(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

static HRESULT select_dxgi(enum probe_adapter kind, IDXGIAdapter1 **out,
                           DXGI_ADAPTER_DESC1 *description)
{
    IDXGIFactory1 *factory;
    HRESULT hr;

    *out = NULL;
    if (!reference_runtime(kind))
        return DXGI_ERROR_UNSUPPORTED;
    hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory);
    if (FAILED(hr))
        return hr;

    if (kind == PROBE_WARP) {
        IDXGIFactory4 *warp_factory;
        hr = IDXGIFactory1_QueryInterface(factory, &IID_IDXGIFactory4, (void **)&warp_factory);
        if (SUCCEEDED(hr)) {
            hr = IDXGIFactory4_EnumWarpAdapter(warp_factory, &IID_IDXGIAdapter1, (void **)out);
            IDXGIFactory4_Release(warp_factory);
            if (SUCCEEDED(hr) && !dxgi_identity(*out, kind, description)) {
                IDXGIAdapter1_Release(*out);
                *out = NULL;
                hr = DXGI_ERROR_NOT_FOUND;
            }
        }
    } else {
        IDXGIAdapter1 *adapter;
        for (UINT i = 0; (hr = IDXGIFactory1_EnumAdapters1(factory, i, &adapter)) == S_OK; ++i) {
            if (dxgi_identity(adapter, kind, description)) {
                *out = adapter;
                break;
            }
            IDXGIAdapter1_Release(adapter);
        }
    }
    IDXGIFactory1_Release(factory);
    if (*out)
        fprintf(stderr, "adapter: %ls %04x:%04x\n", description->Description,
                description->VendorId, description->DeviceId);
    return hr;
}

int probe_reference_identity(int argc, char **argv)
{
    if (argc != 3 || strcmp(argv[1], "--reference-identity"))
        return -1;

    enum probe_adapter kind;
    if (!strcmp(argv[2], "warp"))
        kind = PROBE_WARP;
    else if (!strcmp(argv[2], "basic-render"))
        kind = PROBE_BASIC_RENDER;
    else
        return 2;

    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    if (FAILED(select_dxgi(kind, &adapter, &desc)) || !adapter)
        return 2;
    IDXGIAdapter1_Release(adapter);
    printf("%ls\n%04x:%04x\n", desc.Description, desc.VendorId, desc.DeviceId);
    return 0;
}

static bool verify_dxgi(IUnknown *device, enum probe_adapter kind, const LUID *wanted)
{
    IDXGIDevice *dxgi;
    IDXGIAdapter *base;
    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    bool match = false;

    if (FAILED(IUnknown_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi)))
        return false;
    if (SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &base))) {
        if (SUCCEEDED(IDXGIAdapter_QueryInterface(base, &IID_IDXGIAdapter1, (void **)&adapter))) {
            match = dxgi_identity(adapter, kind, &desc) && (!wanted || same_luid(desc.AdapterLuid, *wanted));
            IDXGIAdapter1_Release(adapter);
        }
        IDXGIAdapter_Release(base);
    }
    IDXGIDevice_Release(dxgi);
    return match;
}

static bool system_warp_loaded(void)
{
    HMODULE warp = GetModuleHandleW(L"d3d10warp.dll");
    wchar_t system[MAX_PATH], module[MAX_PATH];
    const wchar_t filename[] = L"\\d3d10warp.dll";
    UINT length = GetSystemDirectoryW(system, MAX_PATH);

    if (!warp || !length || length > MAX_PATH - ARRAYSIZE(filename))
        return false;
    DWORD module_length = GetModuleFileNameW(warp, module, MAX_PATH);
    if (!module_length || module_length >= MAX_PATH)
        return false;
    wcscpy(system + length, filename);
    return _wcsicmp(system, module) == 0;
}

HRESULT probe_d3d9_select(IDirect3D9 *runtime, enum probe_adapter kind, UINT *ordinal)
{
    // D3D9 has no explicit WARP adapter API. Its software reference is Basic Render HAL.
    if (kind == PROBE_WARP || !reference_runtime(kind))
        return D3DERR_NOTAVAILABLE;

    const UINT count = IDirect3D9_GetAdapterCount(runtime);
    for (UINT i = 0; i < count; ++i) {
        D3DADAPTER_IDENTIFIER9 id;
        wchar_t description[ARRAYSIZE(id.Description)];
        if (FAILED(IDirect3D9_GetAdapterIdentifier(runtime, i, 0, &id)) ||
            !MultiByteToWideChar(CP_ACP, 0, id.Description, -1, description, ARRAYSIZE(description)) ||
            !probe_adapter_matches(kind, description, id.VendorId, id.DeviceId, id.VendorId == 0x1414))
            continue;

        *ordinal = i;
        fprintf(stderr, "adapter: %ls %04lx:%04lx\n", description, id.VendorId, id.DeviceId);
        return S_OK;
    }
    return D3DERR_NOTAVAILABLE;
}

bool probe_d3d9_verify(IDirect3DDevice9 *device, enum probe_adapter kind, UINT ordinal)
{
    D3DDEVICE_CREATION_PARAMETERS created;
    bool ours = GetModuleHandleW(L"osvgpu-wddm-umd.dll") ||
                GetModuleHandleW(L"osvgpu-wddm-umd32.dll");
    return SUCCEEDED(IDirect3DDevice9_GetCreationParameters(device, &created)) &&
        created.AdapterOrdinal == ordinal && created.DeviceType == D3DDEVTYPE_HAL &&
        (kind == PROBE_OURS ? ours : kind == PROBE_BASIC_RENDER &&
         reference_runtime(kind) && !ours && system_warp_loaded());
}

HRESULT probe_d3d9_create(IDirect3D9 *runtime, enum probe_adapter kind, HWND focus,
                          DWORD behavior, const D3DPRESENT_PARAMETERS *present,
                          IDirect3DDevice9 **device)
{
    *device = NULL;
    UINT ordinal;
    HRESULT hr = probe_d3d9_select(runtime, kind, &ordinal);
    if (FAILED(hr))
        return hr;

    D3DPRESENT_PARAMETERS parameters = *present;
    hr = IDirect3D9_CreateDevice(runtime, ordinal, D3DDEVTYPE_HAL, focus, behavior,
                                &parameters, device);
    if (FAILED(hr) || probe_d3d9_verify(*device, kind, ordinal))
        return hr;

    IDirect3DDevice9_Release(*device);
    *device = NULL;
    return D3DERR_NOTAVAILABLE;
}

HRESULT probe_d3d10_create(enum probe_adapter kind, UINT flags, ID3D10Device **device)
{
    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    *device = NULL;
    HRESULT hr;
    if (kind == PROBE_WARP) {
        if (!reference_runtime(kind))
            return DXGI_ERROR_UNSUPPORTED;
        hr = D3D10CreateDevice(NULL, D3D10_DRIVER_TYPE_WARP, NULL, flags,
                               D3D10_SDK_VERSION, device);
    } else {
        hr = select_dxgi(kind, &adapter, &desc);
        if (FAILED(hr))
            return hr;
        hr = D3D10CreateDevice((IDXGIAdapter *)adapter, D3D10_DRIVER_TYPE_HARDWARE,
                               NULL, flags, D3D10_SDK_VERSION, device);
        IDXGIAdapter1_Release(adapter);
    }
    const LUID *wanted = kind == PROBE_WARP ? NULL : &desc.AdapterLuid;
    if (SUCCEEDED(hr) && !verify_dxgi((IUnknown *)*device, kind, wanted)) {
        ID3D10Device_Release(*device);
        *device = NULL;
        return DXGI_ERROR_NOT_FOUND;
    }
    return hr;
}

HRESULT probe_d3d11_create(enum probe_adapter kind, UINT flags,
                           const D3D_FEATURE_LEVEL *levels, UINT level_count,
                           ID3D11Device **device, ID3D11DeviceContext **context)
{
    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    *device = NULL;
    *context = NULL;
    HRESULT hr;
    if (kind == PROBE_WARP) {
        if (!reference_runtime(kind))
            return DXGI_ERROR_UNSUPPORTED;
        hr = D3D11CreateDevice(NULL, D3D_DRIVER_TYPE_WARP, NULL, flags, levels,
                               level_count, D3D11_SDK_VERSION, device, NULL, context);
    } else {
        hr = select_dxgi(kind, &adapter, &desc);
        if (FAILED(hr))
            return hr;
        hr = D3D11CreateDevice((IDXGIAdapter *)adapter, D3D_DRIVER_TYPE_UNKNOWN,
                               NULL, flags, levels, level_count, D3D11_SDK_VERSION,
                               device, NULL, context);
        IDXGIAdapter1_Release(adapter);
    }
    const LUID *wanted = kind == PROBE_WARP ? NULL : &desc.AdapterLuid;
    if (SUCCEEDED(hr) && !verify_dxgi((IUnknown *)*device, kind, wanted)) {
        ID3D11DeviceContext_Release(*context);
        ID3D11Device_Release(*device);
        *context = NULL;
        *device = NULL;
        return DXGI_ERROR_NOT_FOUND;
    }
    return hr;
}

HRESULT probe_d3d12_create(enum probe_adapter kind, D3D_FEATURE_LEVEL minimum,
                           ID3D12Device **device, bool *setup_failed)
{
    IDXGIAdapter1 *adapter;
    DXGI_ADAPTER_DESC1 desc;
    *device = NULL;
    HRESULT hr = select_dxgi(kind, &adapter, &desc);
    if (setup_failed)
        *setup_failed = FAILED(hr);
    if (FAILED(hr))
        return hr;

    hr = D3D12CreateDevice((IUnknown *)adapter, minimum, &IID_ID3D12Device, (void **)device);
    IDXGIAdapter1_Release(adapter);
    if (SUCCEEDED(hr) && !same_luid(ID3D12Device_GetAdapterLuid(*device), desc.AdapterLuid)) {
        ID3D12Device_Release(*device);
        *device = NULL;
        return DXGI_ERROR_NOT_FOUND;
    }
    return hr;
}

static bool wait_for_gpu(ULONGLONG start, DWORD timeout_ms)
{
    if (GetTickCount64() - start >= timeout_ms)
        return false;
    Sleep(1);
    return true;
}

HRESULT probe_d3d9_drain(IDirect3DDevice9 *device, DWORD timeout_ms)
{
    IDirect3DQuery9 *query;
    HRESULT hr = IDirect3DDevice9_CreateQuery(device, D3DQUERYTYPE_EVENT, &query);
    if (FAILED(hr))
        return hr;

    hr = IDirect3DQuery9_Issue(query, D3DISSUE_END);
    if (SUCCEEDED(hr)) {
        ULONGLONG start = GetTickCount64();
        do {
            hr = IDirect3DQuery9_GetData(query, NULL, 0, D3DGETDATA_FLUSH);
        } while (hr == S_FALSE && wait_for_gpu(start, timeout_ms));
    }
    IDirect3DQuery9_Release(query);
    return hr == S_FALSE ? HRESULT_FROM_WIN32(WAIT_TIMEOUT) : hr;
}

HRESULT probe_d3d10_drain(ID3D10Device *device, DWORD timeout_ms)
{
    const D3D10_QUERY_DESC desc = {D3D10_QUERY_EVENT, 0};
    ID3D10Query *query;
    HRESULT hr = ID3D10Device_CreateQuery(device, &desc, &query);
    if (FAILED(hr))
        return hr;

    ID3D10Query_End(query);
    ID3D10Device_Flush(device);
    ULONGLONG start = GetTickCount64();
    do {
        hr = ID3D10Query_GetData(query, NULL, 0, D3D10_ASYNC_GETDATA_DONOTFLUSH);
    } while (hr == S_FALSE && wait_for_gpu(start, timeout_ms));
    ID3D10Query_Release(query);
    return hr == S_FALSE ? HRESULT_FROM_WIN32(WAIT_TIMEOUT) : hr;
}

HRESULT probe_d3d11_drain(ID3D11Device *device, ID3D11DeviceContext *context,
                          DWORD timeout_ms)
{
    if (ID3D11DeviceContext_GetType(context) != D3D11_DEVICE_CONTEXT_IMMEDIATE)
        return E_INVALIDARG;

    const D3D11_QUERY_DESC desc = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *query;
    HRESULT hr = ID3D11Device_CreateQuery(device, &desc, &query);
    if (FAILED(hr))
        return hr;

    ID3D11DeviceContext_End(context, (ID3D11Asynchronous *)query);
    ID3D11DeviceContext_Flush(context);
    ULONGLONG start = GetTickCount64();
    do {
        hr = ID3D11DeviceContext_GetData(context, (ID3D11Asynchronous *)query,
                                       NULL, 0, D3D11_ASYNC_GETDATA_DONOTFLUSH);
    } while (hr == S_FALSE && wait_for_gpu(start, timeout_ms));
    ID3D11Query_Release(query);
    return hr == S_FALSE ? HRESULT_FROM_WIN32(WAIT_TIMEOUT) : hr;
}

HRESULT probe_d3d12_drain(ID3D12CommandQueue *queue, ID3D12Fence *fence,
                          UINT64 value, DWORD timeout_ms)
{
    const UINT64 initial = ID3D12Fence_GetCompletedValue(fence);
    if (initial == UINT64_MAX)
        return DXGI_ERROR_DEVICE_REMOVED;
    if (value <= initial || value == UINT64_MAX)
        return E_INVALIDARG;

    HRESULT hr = ID3D12CommandQueue_Signal(queue, fence, value);
    if (FAILED(hr))
        return hr;

    ULONGLONG start = GetTickCount64();
    do {
        UINT64 completed = ID3D12Fence_GetCompletedValue(fence);
        if (completed == UINT64_MAX)
            return DXGI_ERROR_DEVICE_REMOVED;
        if (completed >= value)
            return S_OK;
    } while (wait_for_gpu(start, timeout_ms));
    return HRESULT_FROM_WIN32(WAIT_TIMEOUT);
}
