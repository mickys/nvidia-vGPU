#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <initializer_list>

struct Levels {
    const char *name;
    const D3D_FEATURE_LEVEL *values;
    UINT count;
};

static HRESULT attempt(const Levels &levels, UINT flags, IDXGIAdapter *adapter,
                       D3D_DRIVER_TYPE type, const char *route)
{
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    D3D_FEATURE_LEVEL granted = {};
    HRESULT hr = D3D11CreateDevice(adapter, type, nullptr, flags, levels.values,
        levels.count, D3D11_SDK_VERSION, &device, &granted, &context);
    std::printf("create levels=%s flags=0x%02x route=%s hr=0x%08lx granted=0x%04x\n",
        levels.name, flags, route, static_cast<unsigned long>(hr),
        SUCCEEDED(hr) ? static_cast<unsigned>(granted) : 0u);
    std::fflush(stdout);
    if (context) context->Release();
    if (device) device->Release();
    return hr;
}

int main(int argc, char **argv)
{
    const bool apps2 = argc == 2 && std::strcmp(argv[1], "--apps2") == 0;
    if (argc != 1 && !apps2) return 2;
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    HRESULT hr = CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory));
    if (SUCCEEDED(hr)) hr = factory->EnumAdapters(0, &adapter);
    if (factory) factory->Release();
    if (FAILED(hr)) {
        std::printf("FAIL adapter enumeration hr=0x%08lx\n", static_cast<unsigned long>(hr));
        return 1;
    }
    DXGI_ADAPTER_DESC desc = {};
    if (SUCCEEDED(adapter->GetDesc(&desc)))
        std::printf("adapter=0 vendor=%04x device=%04x luid=%08lx:%08lx\n", desc.VendorId,
            desc.DeviceId, static_cast<unsigned long>(desc.AdapterLuid.HighPart), desc.AdapterLuid.LowPart);
    const D3D_FEATURE_LEVEL fl[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0,
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3};
    if (apps2) {
        const char *suffix[] = {"12_1..11_0", "12_0..11_0", "11_1+11_0", "11_0"};
        for (auto type : {D3D_DRIVER_TYPE_UNKNOWN, D3D_DRIVER_TYPE_WARP}) {
            for (UINT i = 0; i < 4; ++i) {
                hr = attempt({suffix[i], fl+i, 4-i},
                    D3D11_CREATE_DEVICE_SINGLETHREADED | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                    adapter, type, type == D3D_DRIVER_TYPE_UNKNOWN ? "adapter0+UNKNOWN" : "adapter0+WARP");
                if (SUCCEEDED(hr)) break;
            }
            if (SUCCEEDED(hr)) break;
        }
        adapter->Release();
        return FAILED(hr);
    }
    const Levels sets[] = {{"11_1+11_0",fl+2,2},{"11_0",fl+3,1},{"10_1",fl+4,1},
        {"10_0",fl+5,1},{"9_3",fl+6,1},{"NULL",nullptr,0}};
    const UINT flags[] = {0, D3D11_CREATE_DEVICE_BGRA_SUPPORT, D3D11_CREATE_DEVICE_VIDEO_SUPPORT,
        D3D11_CREATE_DEVICE_DEBUG, D3D11_CREATE_DEVICE_SINGLETHREADED};
    unsigned rows = 0, ok = 0;
    for (const Levels &levels : sets) {
        for (UINT flag : flags) {
            ok += SUCCEEDED(attempt(levels, flag, nullptr, D3D_DRIVER_TYPE_HARDWARE, "NULL+HARDWARE"));
            ok += SUCCEEDED(attempt(levels, flag, adapter, D3D_DRIVER_TYPE_UNKNOWN, "adapter0+UNKNOWN"));
            rows += 2;
        }
    }
    std::printf("RESULT create655 rows=%u ok=%u\n", rows, ok);
    adapter->Release();
    return rows == 60 ? 0 : 1;
}
