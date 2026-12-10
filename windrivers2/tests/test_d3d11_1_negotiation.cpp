// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstring>
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    printf("%s failed 0x%08lx\n", #call, (unsigned long)hr); return 1; } } while (0)

int main()
{
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter> adapter;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC desc = {};
        CHECK(adapter->GetDesc(&desc));
        if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) break;
        adapter.Reset();
    }
    if (!adapter) return 2;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL actual = {};
    for (D3D_FEATURE_LEVEL requested : levels) {
        const HRESULT hr = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            0, &requested, 1, D3D11_SDK_VERSION, &device, &actual, &ctx);
        printf("request=0x%x hr=0x%08lx\n", requested, (unsigned long)hr);
        if (SUCCEEDED(hr)) break;
    }
    if (!device || !osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 1;
    HMODULE umd = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
    FARPROC proc = umd ? GetProcAddress(umd, "OsvgpuLastCreatedDDI") : nullptr;
    UINT (WINAPI *get_ddi)();
    memcpy(&get_ddi, &proc, sizeof(get_ddi));
    if (!get_ddi) return 1;
    const UINT ddi = get_ddi();
    printf("negotiated DDI=0x%08x feature level=0x%x\n", ddi, actual);
    if (ddi != 0x000b000f || FAILED(device->GetDeviceRemovedReason())) return 1;
    puts("PASS D3D11.1 DDI negotiation");
    return 0;
}
