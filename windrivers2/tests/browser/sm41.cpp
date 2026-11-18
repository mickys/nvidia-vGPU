// SPDX-License-Identifier: MIT
#include <cstdio>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

static bool report(const char *operation, HRESULT result)
{
    std::printf("%s: 0x%08lx\n", operation, static_cast<unsigned long>(result));
    return SUCCEEDED(result);
}

int main()
{
    ComPtr<IDXGIFactory1> factory;
    if (!report("CreateDXGIFactory1", CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return 1;

    ComPtr<IDXGIAdapter1> adapter;
    DXGI_ADAPTER_DESC1 desc{};
    for (UINT i = 0; ; ++i) {
        HRESULT result = factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf());
        if (!report("EnumAdapters1", result) ||
            !report("GetDesc1", adapter->GetDesc1(&desc)))
            return 1;
        if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1 &&
            !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            break;
    }
    std::printf("PCI %04x:%04x LUID %08lx:%08lx\n", desc.VendorId, desc.DeviceId,
                static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                static_cast<unsigned long>(desc.AdapterLuid.LowPart));

    const char source[] = "float4 main(float4 p:POSITION):SV_Position{return p;}";
    const char *profiles[] = {"vs_4_0", "vs_4_1"};
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    bool passed = true;
    for (const char *profile : profiles) {
        std::printf("%s\n", profile);
        ComPtr<ID3DBlob> blob;
        if (!report("D3DCompile",
                    D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr,
                               "main", profile, 0, 0, &blob, nullptr))) {
            passed = false;
            continue;
        }

        ComPtr<ID3D11Device> device;
        if (!report("D3D11CreateDevice",
                    D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN,
                                      nullptr, 0, &level, 1, D3D11_SDK_VERSION,
                                      &device, nullptr, nullptr))) {
            passed = false;
            continue;
        }
        ComPtr<ID3D11VertexShader> shader;
        if (!report("CreateVertexShader",
                    device->CreateVertexShader(blob->GetBufferPointer(),
                                               blob->GetBufferSize(), nullptr, &shader)))
            passed = false;
    }
    return passed ? 0 : 1;
}
