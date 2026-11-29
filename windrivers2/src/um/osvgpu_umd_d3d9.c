/* D3D9 adapter discovery through the WDDM runtime callback. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#include <d3dumddi.h>
#include <string.h>
#include "osvgpu/umd_protocol.h"
#include "osvgpu_umd_d3d9_context.h"

/* Only these offscreen render targets have GPU allocation and fill support. */
static const FORMATOP osvgpu_d3d9_formats[] = {
    {.Format = D3DDDIFMT_X8R8G8B8, .Operations = FORMATOP_OFFSCREEN_RENDERTARGET},
    {.Format = D3DDDIFMT_A8R8G8B8, .Operations = FORMATOP_OFFSCREEN_RENDERTARGET},
};
static const UINT osvgpu_d3d9_format_count =
    sizeof(osvgpu_d3d9_formats) / sizeof(osvgpu_d3d9_formats[0]);
static const D3DCAPS9 osvgpu_d3d9_caps = {
    .DeviceType = D3DDEVTYPE_HAL,
};

static HRESULT APIENTRY osvgpu_d3d9_get_caps(
    HANDLE adapter, const D3DDDIARG_GETCAPS *args)
{
    const void *data;
    UINT size;

    if (adapter == NULL || args == NULL)
        return E_INVALIDARG;

    switch (args->Type) {
    case D3DDDICAPS_GETFORMATCOUNT:
        data = &osvgpu_d3d9_format_count;
        size = sizeof(osvgpu_d3d9_format_count);
        break;
    case D3DDDICAPS_GETFORMATDATA:
        data = osvgpu_d3d9_formats;
        size = osvgpu_d3d9_format_count * sizeof(FORMATOP);
        break;
    case D3DDDICAPS_GETD3D9CAPS:
        data = &osvgpu_d3d9_caps;
        size = sizeof(osvgpu_d3d9_caps);
        break;
    default:
        return D3DERR_NOTAVAILABLE;
    }

    if (args->pInfo != NULL || args->DataSize < size ||
        (args->DataSize != 0 && args->pData == NULL))
        return E_INVALIDARG;
    if (size != 0)
        memcpy(args->pData, data, size);
    return S_OK;
}

static HRESULT APIENTRY osvgpu_d3d9_create_device(
    HANDLE adapter, D3DDDIARG_CREATEDEVICE *args)
{
    if (adapter == NULL || args == NULL)
        return E_INVALIDARG;
    return osvgpu_d3d9_create_device_state(args);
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
        !osvgpu_umd_adapter_info_check_size(&info) || info.device_id != 0x26b1u ||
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
