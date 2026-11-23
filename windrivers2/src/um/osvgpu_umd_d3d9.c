/* D3D9 adapter discovery through the WDDM runtime callback. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3dumddi.h>
#include "osvgpu/umd_protocol.h"


static HRESULT APIENTRY osvgpu_d3d9_get_caps(
    HANDLE adapter, const D3DDDIARG_GETCAPS *args)
{
    if (adapter == NULL || args == NULL)
        return E_INVALIDARG;
    /* Format and device caps depend on the D3D9 resource and pipeline DDIs. */
    return D3DERR_NOTAVAILABLE;
}

static HRESULT APIENTRY osvgpu_d3d9_create_device(
    HANDLE adapter, D3DDDIARG_CREATEDEVICE *args)
{
    if (adapter == NULL || args == NULL)
        return E_INVALIDARG;
    return D3DERR_NOTAVAILABLE;
}

static HRESULT APIENTRY osvgpu_d3d9_close_adapter(HANDLE adapter)
{
    if (adapter == NULL)
        return E_INVALIDARG;
    HeapFree(GetProcessHeap(), 0, adapter);
    return S_OK;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter(D3DDDIARG_OPENADAPTER *args)
{
    osvgpu_umd_adapter_info info = {0};
    D3DDDICB_QUERYADAPTERINFO query = {0};
    static const D3DDDI_ADAPTERFUNCS funcs = {
        .pfnGetCaps = osvgpu_d3d9_get_caps,
        .pfnCreateDevice = osvgpu_d3d9_create_device,
        .pfnCloseAdapter = osvgpu_d3d9_close_adapter,
    };
    osvgpu_umd_adapter_info *adapter;
    HRESULT status;

    if (args == NULL || args->hAdapter == NULL || args->pAdapterFuncs == NULL ||
        args->pAdapterCallbacks == NULL ||
        args->pAdapterCallbacks->pfnQueryAdapterInfoCb == NULL)
        return E_INVALIDARG;

    query.pPrivateDriverData = &info;
    query.PrivateDriverDataSize = sizeof(info);
    status = args->pAdapterCallbacks->pfnQueryAdapterInfoCb(args->hAdapter, &query);
    if (FAILED(status))
        return status;
    if (info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
        info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
        info.size != sizeof(info) || info.device_id != 0x26b1u ||
        (info.features & OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR) == 0)
        return D3DERR_NOTAVAILABLE;

    adapter = HeapAlloc(GetProcessHeap(), 0, sizeof(*adapter));
    if (adapter == NULL)
        return E_OUTOFMEMORY;
    *adapter = info;
    args->hAdapter = adapter;
    args->DriverVersion = D3D_UMD_INTERFACE_VERSION;
    *args->pAdapterFuncs = funcs;
    return S_OK;
}
