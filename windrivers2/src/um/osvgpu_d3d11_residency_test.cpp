#include <d3d11.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <cwchar>

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); \
    std::printf("%s = %08lx\n", #call, static_cast<unsigned long>(hr)); \
    if (FAILED(hr)) return 1; } while (false)

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool warp = argc >= 2 && !std::strcmp(argv[1], "warp");
    const char *query = argc >= 3 ? argv[2] : "unused";
    const bool skip = !std::strcmp(query, "none");
    const bool target_query = !std::strcmp(query, "target");
    if (argc > 3 || (argc >= 2 && !warp && std::strcmp(argv[1], "hardware")) ||
        (!skip && !target_query && std::strcmp(query, "unused"))) {
        std::fprintf(stderr, "Usage: %s [hardware|warp [unused|target|none]]\n", argv[0]);
        return 1;
    }
    std::printf("Backend=%s Query=%s\n", warp ? "warp" : "hardware", query);
    ComPtr<IDXGIFactory1> factory;
    ComPtr<IDXGIAdapter1> adapter;
    if (!warp) {
        CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        for (UINT i = 0; ; ++i) {
            CHECK(factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()));
            DXGI_ADAPTER_DESC1 desc{};
            CHECK(adapter->GetDesc1(&desc));
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1 &&
                wcsstr(desc.Description, L"Open Source vGPU"))
                break;
        }
    }
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    CHECK(D3D11CreateDevice(adapter.Get(), warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN,
                            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                            &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context));
    ComPtr<IDXGIDevice> dxgi;
    CHECK(device.As(&dxgi));
    ComPtr<IDXGIAdapter> active_adapter;
    DXGI_ADAPTER_DESC adapter_desc{};
    CHECK(dxgi->GetAdapter(&active_adapter));
    CHECK(active_adapter->GetDesc(&adapter_desc));
    std::printf("Adapter=%ls PCI=%04x:%04x LUID=%08lx:%08lx\n", adapter_desc.Description,
                adapter_desc.VendorId, adapter_desc.DeviceId,
                static_cast<unsigned long>(adapter_desc.AdapterLuid.HighPart),
                static_cast<unsigned long>(adapter_desc.AdapterLuid.LowPart));
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, queried, staging;
    CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    CHECK(device->CreateTexture2D(&desc, nullptr, &queried));
    ComPtr<ID3D11RenderTargetView> view;
    CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &view));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    for (unsigned frame = 0; frame < 2; ++frame) {
        if (frame == 1 && !skip) {
            IUnknown *resource = target_query ? target.Get() : queried.Get();
            DXGI_RESIDENCY residency{};
            CHECK(dxgi->QueryResourceResidency(&resource, &residency, 1));
            std::printf("Residency=%u\n", static_cast<unsigned>(residency));
            HRESULT reason = device->GetDeviceRemovedReason();
            std::printf("Immediately after query reason=%08lx\n", static_cast<unsigned long>(reason));
            if (FAILED(reason))
                return 2;
        }
        const float color[] = {frame ? 0.f : 1.f, frame ? 1.f : 0.f, 0.f, 1.f};
        context->ClearRenderTargetView(view.Get(), color);
        context->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
        HRESULT reason = device->GetDeviceRemovedReason();
        std::printf("Offscreen pass %u Map=%08lx reason=%08lx\n", frame,
                    static_cast<unsigned long>(hr), static_cast<unsigned long>(reason));
        if (FAILED(hr))
            return 3;
        const auto pixel = static_cast<const unsigned char *>(mapped.pData);
        const bool match = pixel[0] == (frame ? 0 : 255) && pixel[1] == (frame ? 255 : 0) &&
                           pixel[2] == 0 && pixel[3] == 255;
        std::printf("RGBA=%u,%u,%u,%u match=%u\n", pixel[0], pixel[1], pixel[2], pixel[3], match);
        context->Unmap(staging.Get(), 0);
        if (!match || FAILED(reason))
            return 4;
    }
    return 0;
}
