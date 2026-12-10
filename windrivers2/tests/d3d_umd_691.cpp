// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d9.h>
#include <d3d11.h>
#include <dxgi.h>
#include <setupapi.h>
#include <vector>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>

#include "../src/um/osvgpu_test_adapter.hpp"
#include "d3d_umd_691_kmt.hpp"

using Microsoft::WRL::ComPtr;

static constexpr UINT Side = 64;

static bool status(const char *api, const char *call, HRESULT hr)
{
    std::printf("%s %s HRESULT=0x%08lx\n", api, call, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

static bool modules(const char *api)
{
    const wchar_t *names[] = {L"nvldumdx.dll", L"nvd3dumx.dll", L"nvwgf2umx.dll",
                             L"osvgpu-wddm-umd.dll"};
    for (const wchar_t *name : names) {
        HMODULE module = GetModuleHandleW(name);
        wchar_t path[MAX_PATH] = {};
        if (module && GetModuleFileNameW(module, path, MAX_PATH))
            std::printf("%s LoadedModule=%ls Path=%ls\n", api, name, path);
    }
    const bool loaded = GetModuleHandleW(names[0]) != nullptr;
    std::printf("%s NvidiaLoaderLoaded=%u\n", api, loaded);
    return loaded;
}

static bool adapter_service(LUID luid)
{
    DISPLAYCONFIG_ADAPTER_NAME name{};
    name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
    name.header.size = sizeof(name);
    name.header.adapterId = luid;
    if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS)
        return false;

    HDEVINFO devices = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (devices == INVALID_HANDLE_VALUE)
        return false;
    SP_DEVICE_INTERFACE_DATA iface{sizeof(iface), {}, 0, 0};
    SP_DEVINFO_DATA device{sizeof(device), {}, 0, 0};
    DWORD size = 0;
    bool ok = SetupDiOpenDeviceInterfaceW(devices, name.adapterDevicePath, 0, &iface);
    if (ok) {
        ok = !SetupDiGetDeviceInterfaceDetailW(devices, &iface, nullptr, 0, &size, nullptr) &&
             GetLastError() == ERROR_INSUFFICIENT_BUFFER &&
             size >= sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    }
    if (ok) {
        std::vector<BYTE> storage(size);
        auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(storage.data());
        detail->cbSize = sizeof(*detail);
        wchar_t service[128]{};
        DWORD type = 0;
        ok = SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, size, nullptr, &device) &&
             SetupDiGetDeviceRegistryPropertyW(devices, &device, SPDRP_SERVICE, &type,
                 reinterpret_cast<BYTE *>(service), sizeof(service), &size) &&
             type == REG_SZ && size == sizeof(L"osvgpu-wddm") &&
             !std::memcmp(service, L"osvgpu-wddm", size);
    }
    SetupDiDestroyDeviceInfoList(devices);
    if (ok)
        std::printf("AdapterInterface=%ls Service=osvgpu-wddm\n", name.adapterDevicePath);
    return ok;
}

static HRESULT select_adapter(IDXGIAdapter1 **out, DXGI_ADAPTER_DESC1 *selected)
{
    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
    if (FAILED(hr))
        return hr;
    ComPtr<IDXGIAdapter1> match;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> candidate;
        hr = factory->EnumAdapters1(i, candidate.GetAddressOf());
        if (hr == DXGI_ERROR_NOT_FOUND)
            break;
        if (FAILED(hr))
            return hr;
        DXGI_ADAPTER_DESC1 desc = {};
        hr = candidate->GetDesc1(&desc);
        if (FAILED(hr))
            return hr;
        if (desc.VendorId != 0x10de || desc.DeviceId != 0x26b1 ||
            desc.SubSysId != 0x170e10de || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;
        if (match)
            return HRESULT_FROM_WIN32(ERROR_DUP_NAME);
        match = candidate;
        *selected = desc;
    }
    if (!match || !adapter_service(selected->AdapterLuid))
        return DXGI_ERROR_NOT_FOUND;
    *out = match.Detach();
    return S_OK;
}

static bool check_pixels(const char *api, const void *data, UINT pitch,
                         const unsigned char (&expected)[4])
{
    const auto *pixels = static_cast<const unsigned char *>(data);
    if (!pixels || pitch < 4 * Side)
        return false;
    for (UINT y = 0; y != Side; ++y) {
        for (UINT x = 0; x != Side; ++x) {
            const unsigned char *p = pixels + y * pitch + x * 4;
            if (std::memcmp(p, expected, 4) != 0) {
                std::printf("%s PixelMismatch x=%u y=%u got=%02x,%02x,%02x,%02x\n",
                            api, x, y, p[0], p[1], p[2], p[3]);
                return false;
            }
        }
    }
    return true;
}

static bool d3d11(IDXGIAdapter1 *adapter)
{
    const char *api = "D3D11";
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL level = {};
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
                                  nullptr, 0, D3D11_SDK_VERSION, device.GetAddressOf(),
                                  &level, context.GetAddressOf());
    const bool created = status(api, "D3D11CreateDevice", hr);
    std::printf("%s FeatureLevel=0x%04x\n", api, static_cast<unsigned>(level));
    const bool loaded = modules(api);
    if (!created || !osvgpu_test_adapter_identity(device.Get(), adapter, false))
        return false;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = Side;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> view;
    if (!status(api, "CreateTexture2D(target)", device->CreateTexture2D(&desc, nullptr, target.GetAddressOf())) ||
        !status(api, "CreateRenderTargetView", device->CreateRenderTargetView(target.Get(), nullptr, view.GetAddressOf())))
        return false;
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!status(api, "CreateTexture2D(staging)", device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf())))
        return false;
    const FLOAT rgb[] = {1, 0, 0, 1};
    context->ClearRenderTargetView(view.Get(), rgb);
    context->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (!status(api, "Map", context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map)))
        return false;
    const bool match = check_pixels(api, map.pData, map.RowPitch, {255, 0, 0, 255});
    context->Unmap(staging.Get(), 0);
    return match && loaded;
}

static bool d3d9ex(const LUID &selected, HWND window)
{
    const char *api = "D3D9Ex";
    ComPtr<IDirect3D9Ex> runtime;
    if (!status(api, "Direct3DCreate9Ex", Direct3DCreate9Ex(D3D_SDK_VERSION, runtime.GetAddressOf())))
        return false;
    const UINT count = runtime->GetAdapterCount();
    UINT ordinal = 0;
    for (; ordinal < count; ++ordinal) {
        LUID luid = {};
        if (SUCCEEDED(runtime->GetAdapterLUID(ordinal, &luid)) &&
            luid.HighPart == selected.HighPart && luid.LowPart == selected.LowPart)
            break;
    }
    if (ordinal == count)
        return status(api, "GetAdapterLUID(match)", D3DERR_NOTAVAILABLE);

    D3DPRESENT_PARAMETERS present = {};
    present.BackBufferWidth = present.BackBufferHeight = Side;
    present.BackBufferFormat = D3DFMT_UNKNOWN;
    present.SwapEffect = D3DSWAPEFFECT_DISCARD;
    present.hDeviceWindow = window;
    present.Windowed = TRUE;
    ComPtr<IDirect3DDevice9Ex> device;
    HRESULT hr = runtime->CreateDeviceEx(ordinal, D3DDEVTYPE_HAL, window,
        D3DCREATE_HARDWARE_VERTEXPROCESSING | D3DCREATE_FPU_PRESERVE, &present, nullptr, device.GetAddressOf());
    const bool created = status(api, "CreateDeviceEx", hr);
    const bool loaded = modules(api);
    if (!created)
        return false;
    D3DCAPS9 caps = {};
    if (!status(api, "GetDeviceCaps", device->GetDeviceCaps(&caps)))
        return false;
    std::printf("%s VertexShaderVersion=0x%08lx PixelShaderVersion=0x%08lx\n", api,
                caps.VertexShaderVersion, caps.PixelShaderVersion);
    ComPtr<IDirect3DSurface9> target, staging;
    const D3DFORMAT format = D3DFMT_A8R8G8B8;
    if (!status(api, "CreateRenderTarget", device->CreateRenderTarget(Side, Side, format,
                D3DMULTISAMPLE_NONE, 0, FALSE, target.GetAddressOf(), nullptr)) ||
        !status(api, "CreateOffscreenPlainSurface", device->CreateOffscreenPlainSurface(Side, Side, format,
                D3DPOOL_SYSTEMMEM, staging.GetAddressOf(), nullptr)) ||
        !status(api, "SetRenderTarget", device->SetRenderTarget(0, target.Get())) ||
        !status(api, "Clear", device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_ARGB(255, 255, 0, 0), 1, 0)) ||
        !status(api, "GetRenderTargetData", device->GetRenderTargetData(target.Get(), staging.Get())))
        return false;
    D3DLOCKED_RECT map = {};
    if (!status(api, "LockRect", staging->LockRect(&map, nullptr, D3DLOCK_READONLY)))
        return false;
    const bool match = map.Pitch > 0 && check_pixels(api, map.pBits, static_cast<UINT>(map.Pitch), {0, 0, 255, 255});
    const bool unlocked = status(api, "UnlockRect", staging->UnlockRect());
    return match && loaded && unlocked;
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const bool run11 = argc == 1 || (argc == 2 && std::strcmp(argv[1], "d3d11") == 0);
    const bool run9 = argc == 1 || (argc == 2 && std::strcmp(argv[1], "d3d9ex") == 0);
    if (!run11 && !run9) {
        std::puts("Usage: d3d_umd_691.exe [d3d11|d3d9ex]");
        return 2;
    }
    std::printf("KMT hooks installed=%u\n", kmt_trace::install());
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc = {};
    if (!status("DXGI", "select_osvgpu", select_adapter(adapter.GetAddressOf(), &desc))) {
        kmt_trace::dump();
        return 1;
    }
    std::printf("Adapter=%ls PCI=%04x:%04x:%08x LUID=%08lx:%08lx\n", desc.Description,
                desc.VendorId, desc.DeviceId, desc.SubSysId, desc.AdapterLuid.HighPart, desc.AdapterLuid.LowPart);
    bool ok = true;
    if (run11) {
        const bool passed = d3d11(adapter.Get());
        std::printf("RESULT D3D11 %s\n", passed ? "PASS" : "FAIL");
        ok &= passed;
    }
    if (run9) {
        HWND window = CreateWindowExW(0, L"STATIC", L"d3d_umd_691", WS_OVERLAPPEDWINDOW,
                                      0, 0, Side, Side, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window)
            status("D3D9Ex", "CreateWindowExW", HRESULT_FROM_WIN32(GetLastError()));
        const bool passed = window && d3d9ex(desc.AdapterLuid, window);
        if (window)
            DestroyWindow(window);
        std::printf("RESULT D3D9Ex %s\n", passed ? "PASS" : "FAIL");
        ok &= passed;
    }
    kmt_trace::dump();
    return ok ? 0 : 1;
}
