/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

static LONG primary_path(DISPLAYCONFIG_PATH_INFO &path)
{
    POINT origin{};
    MONITORINFOEXW monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &monitor))
        return ERROR_GEN_FAILURE;
    UINT32 path_count = 0, mode_count = 0;
    LONG status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count);
    if (status != ERROR_SUCCESS)
        return status;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
    status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(),
                                &mode_count, modes.data(), nullptr);
    if (status != ERROR_SUCCESS)
        return status;
    for (UINT32 i = 0; i < path_count; ++i) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME name{};
        name.header = {DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name),
                       paths[i].sourceInfo.adapterId, paths[i].sourceInfo.id};
        if (DisplayConfigGetDeviceInfo(&name.header) == ERROR_SUCCESS &&
            wcscmp(name.viewGdiDeviceName, monitor.szDevice) == 0) {
            path = paths[i];
            return ERROR_SUCCESS;
        }
    }
    return ERROR_NOT_FOUND;
}

static LONG query_color(const DISPLAYCONFIG_PATH_INFO &path,
                        DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO &color)
{
    color = {};
    color.header = {DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, sizeof(color),
                    path.targetInfo.adapterId, path.targetInfo.id};
    return DisplayConfigGetDeviceInfo(&color.header);
}

static LONG set_color(const DISPLAYCONFIG_PATH_INFO &path, bool enabled)
{
    DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE state{};
    state.header = {DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE, sizeof(state),
                    path.targetInfo.adapterId, path.targetInfo.id};
    state.enableAdvancedColor = enabled;
    return DisplayConfigSetDeviceInfo(&state.header);
}

static HRESULT output_info(const DISPLAYCONFIG_PATH_INFO &path, const char *step,
                           ComPtr<IDXGIFactory4> &factory, ComPtr<IDXGIAdapter1> &adapter,
                           DXGI_OUTPUT_DESC1 &desc)
{
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput6> output6;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(factory.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(hr))
        hr = factory->EnumAdapterByLuid(path.targetInfo.adapterId,
                                      IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(hr)) {
        const HMONITOR primary = MonitorFromPoint(POINT{}, MONITOR_DEFAULTTOPRIMARY);
        for (UINT i = 0; SUCCEEDED(hr = adapter->EnumOutputs(i, output.ReleaseAndGetAddressOf())); ++i) {
            DXGI_OUTPUT_DESC candidate{};
            if (SUCCEEDED(output->GetDesc(&candidate)) && candidate.Monitor == primary)
                break;
        }
    }
    if (SUCCEEDED(hr))
        hr = output.As(&output6);
    if (SUCCEEDED(hr))
        hr = output6->GetDesc1(&desc);
    std::printf("%s hr=0x%08lx color=%u bpc=%u luminance=%.4f/%.4f/%.4f\n", step,
                static_cast<unsigned long>(hr), static_cast<unsigned>(desc.ColorSpace),
                desc.BitsPerColor, desc.MinLuminance, desc.MaxLuminance, desc.MaxFullFrameLuminance);
    return hr;
}

static HRESULT render(HWND window, IDXGIFactory4 *factory, IDXGIAdapter1 *adapter)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &context);
    if (FAILED(hr))
        return hr;

    DXGI_SWAP_CHAIN_DESC1 swap_desc{};
    swap_desc.Width = 256;
    swap_desc.Height = 144;
    swap_desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    swap_desc.SampleDesc.Count = 1;
    swap_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    swap_desc.BufferCount = 2;
    swap_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ComPtr<IDXGISwapChain1> swap;
    hr = factory->CreateSwapChainForHwnd(device.Get(), window, &swap_desc, nullptr, nullptr, &swap);
    if (FAILED(hr))
        return hr;
    ComPtr<IDXGISwapChain3> swap3;
    hr = swap.As(&swap3);
    if (FAILED(hr))
        return hr;
    const auto sc_rgb = DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
    UINT support = 0;
    hr = swap3->CheckColorSpaceSupport(sc_rgb, &support);
    if (FAILED(hr) || !(support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT))
        return FAILED(hr) ? hr : DXGI_ERROR_UNSUPPORTED;
    hr = swap3->SetColorSpace1(sc_rgb);
    if (FAILED(hr))
        return hr;

    ComPtr<ID3D11Texture2D> frame, staging;
    ComPtr<ID3D11RenderTargetView> view;
    hr = swap->GetBuffer(0, IID_PPV_ARGS(frame.GetAddressOf()));
    if (SUCCEEDED(hr))
        hr = device->CreateRenderTargetView(frame.Get(), nullptr, &view);
    if (FAILED(hr))
        return hr;
    D3D11_TEXTURE2D_DESC desc{};
    frame->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = device->CreateTexture2D(&desc, nullptr, &staging);
    if (FAILED(hr))
        return hr;
    const FLOAT marker[] = {2.0f, 0.5f, 0.25f, 1.0f};
    context->ClearRenderTargetView(view.Get(), marker);
    // Flip changes ownership of buffer zero. Stage this exact frame before it flips.
    context->CopyResource(staging.Get(), frame.Get());
    hr = swap->Present(1, 0);
    std::printf("present hr=0x%08lx\n", static_cast<unsigned long>(hr));
    if (hr != S_OK)
        return FAILED(hr) ? hr : E_FAIL;

    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
        return hr;
    const UINT16 expected[] = {0x4000, 0x3800, 0x3400, 0x3c00};
    const auto *pixels = static_cast<const BYTE *>(mapped.pData);
    const bool match = mapped.RowPitch >= desc.Width * sizeof(expected) &&
        std::memcmp(pixels, expected, sizeof(expected)) == 0 &&
        std::memcmp(pixels + static_cast<size_t>(desc.Height - 1) * mapped.RowPitch +
                    (desc.Width - 1) * sizeof(expected), expected, sizeof(expected)) == 0;
    context->Unmap(staging.Get(), 0);
    return match ? S_OK : E_FAIL;
}

int main()
{
    DISPLAYCONFIG_PATH_INFO path{};
    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO original{}, enabled{}, restored{};
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    DXGI_OUTPUT_DESC1 before{}, active{}, after{};
    LONG status = primary_path(path);
    std::printf("query-path status=%ld\n", status);
    if (status == ERROR_SUCCESS)
        status = query_color(path, original);
    std::printf("query-color status=%ld supported=%u enabled=%u\n", status,
                static_cast<unsigned>(original.advancedColorSupported),
                static_cast<unsigned>(original.advancedColorEnabled));
    if (status != ERROR_SUCCESS || !original.advancedColorSupported ||
        FAILED(output_info(path, "output-before", factory, adapter, before))) {
        std::puts("hdr_mode_686 FAIL");
        return 1;
    }

    status = set_color(path, true);
    std::printf("enable-color status=%ld\n", status);
    if (status == ERROR_SUCCESS)
        status = query_color(path, enabled);
    std::printf("query-enabled status=%ld enabled=%u\n", status,
                static_cast<unsigned>(enabled.advancedColorEnabled));
    HRESULT hr = E_FAIL;
    if (status == ERROR_SUCCESS && enabled.advancedColorEnabled &&
        SUCCEEDED(output_info(path, "output-enabled", factory, adapter, active)) &&
        active.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 &&
        active.BitsPerColor >= 10 && active.MaxLuminance > 0) {
        HWND window = CreateWindowExW(0, L"STATIC", L"HDR Mode 686",
            WS_OVERLAPPEDWINDOW | WS_VISIBLE, 40, 40, 320, 220,
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (window) {
            UpdateWindow(window);
            hr = render(window, factory.Get(), adapter.Get());
            DestroyWindow(window);
        }
    }
    std::printf("fp16-readback hr=0x%08lx\n", static_cast<unsigned long>(hr));

    const LONG restore = set_color(path, original.advancedColorEnabled);
    std::printf("restore-color status=%ld\n", restore);
    const LONG check = query_color(path, restored);
    std::printf("query-restored status=%ld enabled=%u\n", check,
                static_cast<unsigned>(restored.advancedColorEnabled));
    const HRESULT report = output_info(path, "output-restored", factory, adapter, after);
    const bool pass = hr == S_OK && restore == ERROR_SUCCESS && check == ERROR_SUCCESS &&
                      restored.advancedColorEnabled == original.advancedColorEnabled && SUCCEEDED(report);
    std::puts(pass ? "hdr_mode_686 PASS" : "hdr_mode_686 FAIL");
    return pass ? 0 : 1;
}
