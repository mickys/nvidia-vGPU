// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <dxgi1_3.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstring>
#include "../include/osvgpu/video_retrieval.h"
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

static bool step(const char *name, HRESULT hr)
{
    printf("RESULT %s hr=%08lx\n", name, (unsigned long)hr);
    fflush(stdout);
    return SUCCEEDED(hr);
}

using DiagnosticQuery = UINT (WINAPI *)();

static DiagnosticQuery diagnostic(const char *name)
{
    HMODULE module = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
    FARPROC proc = module ? GetProcAddress(module, name) : nullptr;
    DiagnosticQuery query = nullptr;
    memcpy(&query, &proc, sizeof(query));
    return query;
}

static void retrieval(const char *phase)
{
    auto query = diagnostic("OsvgpuTakeVideoRetrievalForms");
    if (!query) { printf("RESULT retrieval %s diagnostic-unavailable\n", phase); return; }
    UINT forms = query();
    printf("RESULT retrieval %s%s%s%s%s%s\n", phase, forms ? "" : " none-observed",
        forms & OSVGPU_VIDEO_TABLE_OUTPUT ? " full-output" : "",
        forms & OSVGPU_VIDEO_TABLE_INPUT ? " embedded" : "",
        forms & OSVGPU_VIDEO_TABLE_INPUT_RESERVED ? " embedded+reserved-byte" : "",
        forms & OSVGPU_VIDEO_TABLE_REJECTED ? " rejected" : "");
}

static bool video_checks(IDXGIAdapter1 *adapter, ID3D11Device *plain)
{
    ComPtr<ID3D11VideoDevice> video;
    bool plain_ok = false;
    if (plain) {
        plain_ok = step("BGRA-QI-ID3D11VideoDevice", plain->QueryInterface(IID_PPV_ARGS(&video)));
        retrieval("BGRA-QI");
        video.Reset();
    } else puts("RESULT BGRA-QI-ID3D11VideoDevice skipped no-device");
    ComPtr<ID3D11Device> flagged;
    D3D_FEATURE_LEVEL level = {};
    const HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &flagged, &level, nullptr);
    step("VIDEO_SUPPORT-create", hr);
    retrieval("VIDEO_SUPPORT-create");
    if (FAILED(hr)) { puts("RESULT VIDEO_SUPPORT-QI-ID3D11VideoDevice skipped no-device"); return false; }
    printf("RESULT VIDEO_SUPPORT-feature-level=%04x\n", level);
    bool flagged_ok = step("VIDEO_SUPPORT-QI-ID3D11VideoDevice", flagged.As(&video));
    retrieval("VIDEO_SUPPORT-QI");
    return plain_ok && flagged_ok;
}

static void print_features(ID3D11Device *device)
{
    D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS hw = {};
    HRESULT hr = device->CheckFeatureSupport(D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, &hw, sizeof(hw));
    printf("RESULT D3D10_X_HARDWARE_OPTIONS hr=%08lx compute4x=%d\n",
        (unsigned long)hr, hw.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x);
    D3D11_FEATURE_DATA_DOUBLES doubles = {};
    hr = device->CheckFeatureSupport(D3D11_FEATURE_DOUBLES, &doubles, sizeof(doubles));
    printf("RESULT DOUBLES hr=%08lx doublePrecision=%d\n", (unsigned long)hr,
        doubles.DoublePrecisionFloatShaderOps);
    const struct { const char *name; DXGI_FORMAT format; } formats[] = {
        {"BGRA8", DXGI_FORMAT_B8G8R8A8_UNORM}, {"NV12", DXGI_FORMAT_NV12}, {"P010", DXGI_FORMAT_P010}};
    for (const auto &f : formats) {
        D3D11_FEATURE_DATA_FORMAT_SUPPORT data = {f.format, 0};
        hr = device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT, &data, sizeof(data));
        printf("RESULT FORMAT_SUPPORT %s hr=%08lx mask=%08x\n", f.name, (unsigned long)hr, data.OutFormatSupport);
    }
}

int main(int argc, char **argv)
{
    const bool require_fl11 = argc == 2 && !strcmp(argv[1], "--require-fl11");
    if (argc != 1 && !require_fl11) return 2;
    ComPtr<IDXGIFactory2> factory;
    ComPtr<IDXGIAdapter1> adapter;
    if (!step("factory", CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 1;
    for (UINT n = 0;; ++n) {
        HRESULT hr = factory->EnumAdapters1(n, &adapter);
        if (FAILED(hr)) { step("select-osvgpu", hr); return 1; }
        DXGI_ADAPTER_DESC1 desc = {};
        if (!step("adapter-desc", adapter->GetDesc1(&desc))) return 1;
        if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) break;
        adapter.Reset();
    }
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL actual = {};
    auto create = [&](D3D_FEATURE_LEVEL level) {
        return D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device, &actual, &context);
    };
    HRESULT hr = create(D3D_FEATURE_LEVEL_11_0);
    step("request-FL11_0", hr);
    retrieval("BGRA-FL11_0-create");
    if (hr == DXGI_ERROR_UNSUPPORTED && !require_fl11) {
        hr = create(D3D_FEATURE_LEVEL_10_1);
        step("request-FL10_1", hr);
        retrieval("BGRA-FL10_1-create");
    }
    auto ddi = diagnostic("OsvgpuLastCreatedDDI");
    const UINT version = ddi ? ddi() : 0;
    const bool video_ok = video_checks(adapter.Get(), device.Get());
    if (FAILED(hr) || !osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 1;
    printf("RESULT feature-level=%04x device-DDI=%08x\n", actual, version);
    print_features(device.Get());
    if ((version >> 16) != 11 || (require_fl11 && actual != D3D_FEATURE_LEVEL_11_0)) return 1;
    UINT support = 0;
    if (!step("format-BGRA8", device->CheckFormatSupport(DXGI_FORMAT_B8G8R8A8_UNORM, &support))) return 1;
    printf("RESULT BGRA8-mask=%08x\n", support);
    D3D11_FEATURE_DATA_THREADING threading = {};
    if (!step("threading", device->CheckFeatureSupport(D3D11_FEATURE_THREADING, &threading, sizeof(threading)))) return 1;
    printf("RESULT THREADING concurrentCreates=%d driverCommandLists=%d\n",
        threading.DriverConcurrentCreates, threading.DriverCommandLists);
    if (threading.DriverCommandLists) {
        ComPtr<ID3D11DeviceContext> deferred;
        if (!step("deferred-context", device->CreateDeferredContext(0, &deferred))) return 1;
    } else puts("RESULT deferred-context skipped DriverCommandLists=0");
    HWND window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"DWM flip probe",
        WS_OVERLAPPEDWINDOW, 0, 0, 320, 200, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) { step("window", HRESULT_FROM_WIN32(GetLastError())); return 1; }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = 320; desc.Height = 200; desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1; desc.BufferCount = 2; desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    ComPtr<IDXGISwapChain1> chain;
    if (!step("create-flip-chain", factory->CreateSwapChainForHwnd(device.Get(), window, &desc, nullptr, nullptr, &chain))) return 1;
    ComPtr<ID3D11Texture2D> back;
    ComPtr<ID3D11RenderTargetView> view;
    if (!step("get-buffer", chain->GetBuffer(0, IID_PPV_ARGS(&back))) ||
        !step("create-RTV", device->CreateRenderTargetView(back.Get(), nullptr, &view))) return 1;
    const FLOAT colour[] = {0.25f, 0.5f, 0.75f, 1};
    context->ClearRenderTargetView(view.Get(), colour);
    if (!step("clear", device->GetDeviceRemovedReason()) || !step("present", chain->Present(1, 0)) ||
        !step("device-status", device->GetDeviceRemovedReason())) return 1;
    chain.Reset();
    DestroyWindow(window);
    puts("PASS DWM windowed flip setup");
    if (!video_ok) return 1;
    puts("PASS video device checks");
    return 0;
}
