#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>
#include <stdio.h>
#include <wchar.h>
#include "osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

struct format_case {
    const wchar_t *name;
    DXGI_FORMAT format;
    DXGI_FORMAT srgb;
    DXGI_FORMAT typeless;
};

static constexpr format_case formats[] = {
    {L"bgra8", DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, DXGI_FORMAT_B8G8R8A8_TYPELESS},
    {L"rgba8", DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, DXGI_FORMAT_R8G8B8A8_TYPELESS},
    {L"rgb10a2", DXGI_FORMAT_R10G10B10A2_UNORM, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN},
    {L"rgba16f", DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_UNKNOWN, DXGI_FORMAT_UNKNOWN},
};

static bool report(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

static void query_format(ID3D11Device *device, DXGI_FORMAT format)
{
    UINT flags = 0, quality = 0;
    printf("Format=%u\n", static_cast<unsigned>(format));
    report("CheckFormatSupport", device->CheckFormatSupport(format, &flags));
    report("CheckMultisampleQualityLevels(1)", device->CheckMultisampleQualityLevels(format, 1, &quality));
    printf("Support=0x%08x QualityLevels=%u\n", flags, quality);
}

static bool test_texture(ID3D11Device *device, ID3D11Texture2D *back_buffer,
    DXGI_FORMAT format, const char *label, bool present,
    DXGI_FORMAT storage_format = DXGI_FORMAT_UNKNOWN)
{
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    printf("Surface=%s ViewFormat=%u\n", label, static_cast<unsigned>(format));
    if (back_buffer) {
        texture = back_buffer;
    } else {
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = desc.Height = 64;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = storage_format == DXGI_FORMAT_UNKNOWN ? format : storage_format;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        printf("StorageFormat=%u\n", static_cast<unsigned>(desc.Format));
        if (!report("CreateTexture2D", device->CreateTexture2D(&desc, nullptr, &texture)))
            return false;
    }
    D3D11_RENDER_TARGET_VIEW_DESC desc = {};
    desc.Format = format;
    desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    if (!report("CreateRenderTargetView", device->CreateRenderTargetView(texture.Get(), &desc, &rtv)))
        return false;
    if (present) {
        ComPtr<ID3D11DeviceContext> context;
        device->GetImmediateContext(&context);
        const FLOAT color[] = {1.f, 0.f, 0.f, 1.f};
        context->ClearRenderTargetView(rtv.Get(), color);
        return report("AfterClearDeviceRemovedReason", device->GetDeviceRemovedReason());
    }
    if (back_buffer)
        return true;
    D3D11_SHADER_RESOURCE_VIEW_DESC view = {};
    view.Format = format;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view.Texture2D.MipLevels = 1;
    return report("CreateShaderResourceView", device->CreateShaderResourceView(texture.Get(), &view, &srv));
}

static bool test_chain(IDXGIFactory2 *factory, ID3D11Device *device, const format_case &test,
    HWND window, bool composition)
{
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = desc.Height = 64;
    desc.Format = test.format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = composition ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE;
    ComPtr<IDXGISwapChain1> chain;
    const HRESULT hr = composition
        ? factory->CreateSwapChainForComposition(device, &desc, nullptr, &chain)
        : factory->CreateSwapChainForHwnd(device, window, &desc, nullptr, nullptr, &chain);
    if (!report(composition ? "CreateSwapChainForComposition" : "CreateSwapChainForHwnd", hr))
        return false;
    bool views_ok = false;
    {
        ComPtr<ID3D11Texture2D> buffer;
        if (!report("GetBuffer", chain->GetBuffer(0, IID_PPV_ARGS(&buffer))))
            return false;
        views_ok = test_texture(device, buffer.Get(), test.format, "back-buffer", true);
        if (test.srgb != DXGI_FORMAT_UNKNOWN)
            views_ok &= test_texture(device, buffer.Get(), test.srgb, "back-buffer-srgb", false);
    }
    // The composition chain is deliberately unattached. Present here checks
    // submission through DXGI, without making a visible-composition claim.
    const HRESULT present = chain->Present(0, 0);
    report("Present", present);
    const bool device_ok = report("DeviceRemovedReason", device->GetDeviceRemovedReason());
    return present == S_OK && device_ok && views_ok;
}

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 3) {
        fprintf(stderr, "Usage: osvgpu-d3d11-surface-test <bgra8|rgba8|rgb10a2|rgba16f> <texture|hwnd|composition>\n");
        return 2;
    }
    const format_case *test = nullptr;
    for (const auto &format : formats)
        if (wcscmp(argv[1], format.name) == 0)
            test = &format;
    const bool texture = wcscmp(argv[2], L"texture") == 0;
    const bool hwnd = wcscmp(argv[2], L"hwnd") == 0;
    const bool composition = wcscmp(argv[2], L"composition") == 0;
    if (!test || !(texture || hwnd || composition))
        return 2;

    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session))
        return 2;
    printf("FormatCase=%ls Mode=%ls Session=%lu\n", test->name, argv[2], session);
    if (!texture && (session == 0 || session != WTSGetActiveConsoleSessionId())) {
        fprintf(stderr, "Swap-chain cases require the active console session.\n");
        return 2;
    }

    ComPtr<IDXGIFactory2> factory;
    if (!report("CreateDXGIFactory1", CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return 1;
    ComPtr<IDXGIAdapter> adapter;
    for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
        DXGI_ADAPTER_DESC desc = {};
        if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10de && desc.DeviceId == 0x26b1)
            break;
        adapter.Reset();
    }
    if (!adapter) {
        fprintf(stderr, "NVIDIA 10de:26b1 adapter missing.\n");
        return 1;
    }

    ComPtr<ID3D11Device> device;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    if (!report("D3D11CreateDevice", D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
            &device, nullptr, nullptr)) || !osvgpu_test_adapter_identity(device.Get(), adapter.Get()))
        return 1;

    query_format(device.Get(), test->format);
    if (test->srgb != DXGI_FORMAT_UNKNOWN)
        query_format(device.Get(), test->srgb);
    if (texture) {
        bool ok = test_texture(device.Get(), nullptr, test->format, "offscreen", false);
        if (test->srgb != DXGI_FORMAT_UNKNOWN)
            ok &= test_texture(device.Get(), nullptr, test->srgb, "offscreen-srgb", false);
        if (test->typeless != DXGI_FORMAT_UNKNOWN) {
            query_format(device.Get(), test->typeless);
            ok &= test_texture(device.Get(), nullptr, test->format, "offscreen-typeless-unorm",
                false, test->typeless);
            ok &= test_texture(device.Get(), nullptr, test->srgb, "offscreen-typeless-srgb",
                false, test->typeless);
        }
        return ok ? 0 : 1;
    }

    HWND window = nullptr;
    if (hwnd) {
        window = CreateWindowExW(0, L"STATIC", L"D3D11 surface probe", WS_OVERLAPPEDWINDOW,
            CW_USEDEFAULT, CW_USEDEFAULT, 160, 160, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) {
            fprintf(stderr, "CreateWindowExW failed: %lu\n", GetLastError());
            return 1;
        }
        ShowWindow(window, SW_SHOWNOACTIVATE);
    }
    const bool ok = test_chain(factory.Get(), device.Get(), *test, window, composition);
    if (window)
        DestroyWindow(window);
    return ok ? 0 : 1;
}
