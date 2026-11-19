#include <d3d11.h>
#include "osvgpu_test_adapter.hpp"

#define FORMAT(name) { DXGI_FORMAT_##name, #name }

static bool query_formats(IDXGIAdapter1 *adapter, const char *label)
{
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_1;
    D3D_FEATURE_LEVEL selected = {};
    ID3D11Device *device = nullptr;
    const HRESULT create = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN,
        nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &requested, 1,
        D3D11_SDK_VERSION, &device, &selected, nullptr);
    printf("Backend=%s Create=0x%08lx FeatureLevel=0x%x\n",
        label, static_cast<unsigned long>(create), selected);
    if (FAILED(create)) return false;

    const bool matches = osvgpu_test_adapter_identity(device, adapter);
    const struct { DXGI_FORMAT format; const char *name; } formats[] = {
        FORMAT(B8G8R8A8_UNORM), FORMAT(B8G8R8A8_UNORM_SRGB),
        FORMAT(B8G8R8X8_UNORM), FORMAT(R8G8B8A8_UNORM),
        FORMAT(R8G8B8A8_UNORM_SRGB), FORMAT(R8G8_UNORM), FORMAT(R8_UNORM),
        FORMAT(R16_UNORM), FORMAT(R16G16_UNORM), FORMAT(R16G16B16A16_FLOAT),
        FORMAT(R10G10B10A2_UNORM), FORMAT(NV12), FORMAT(P010),
        FORMAT(D24_UNORM_S8_UINT), FORMAT(D32_FLOAT), FORMAT(BC1_UNORM),
    };
    for (const auto &entry : formats) {
        UINT flags = 0, single = 0, four = 0;
        D3D11_FEATURE_DATA_FORMAT_SUPPORT2 extra = {entry.format, 0};
        const HRESULT support = device->CheckFormatSupport(entry.format, &flags);
        const HRESULT support2 = device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2,
            &extra, sizeof(extra));
        const HRESULT msaa1 = device->CheckMultisampleQualityLevels(entry.format, 1, &single);
        const HRESULT msaa4 = device->CheckMultisampleQualityLevels(entry.format, 4, &four);
        printf("%s Support=0x%08lx/0x%08x Support2=0x%08lx/0x%08x "
            "Samples1=0x%08lx/%u Samples4=0x%08lx/%u\n",
            entry.name, static_cast<unsigned long>(support), flags,
            static_cast<unsigned long>(support2), extra.OutFormatSupport2,
            static_cast<unsigned long>(msaa1), single,
            static_cast<unsigned long>(msaa4), four);
    }
    const HRESULT health = device->GetDeviceRemovedReason();
    printf("DeviceRemovedReason=0x%08lx\n", static_cast<unsigned long>(health));
    device->Release();
    return matches && health == S_OK;
}

int main()
{
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 1;

    bool nvidia = false, warp = false;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc = {};
        if (SUCCEEDED(adapter->GetDesc1(&desc))) {
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1)
                nvidia = query_formats(adapter, "NVIDIA");
            else if (desc.VendorId == 0x1414 && desc.DeviceId == 0x008c &&
                     (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
                warp = query_formats(adapter, "WARP");
        }
        adapter->Release();
    }
    factory->Release();
    return nvidia && warp ? 0 : 1;
}
