// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <dxgi1_5.h>
#include <cstdint>
#include <wrl/client.h>
#include <cstdio>

using Microsoft::WRL::ComPtr;

static bool result(const char *step, HRESULT hr)
{
    printf("RESULT %s hr=0x%08lx\n", step, (unsigned long)hr);
    return SUCCEEDED(hr);
}

static HRESULT read_frame(ID3D11Device *device, ID3D11DeviceContext *ctx, IDXGIResource *frame,
    ComPtr<ID3D11Texture2D>& staging, UINT& copied, UINT& mapped, uint32_t& digest)
{
    ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = frame->QueryInterface(IID_PPV_ARGS(&texture));
    if (FAILED(hr)) return hr;
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    const UINT bpp = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ? 8 :
        desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? 4 : 0;
    if (!bpp || !desc.Width || !desc.Height || desc.Width > UINT_MAX / bpp ||
        desc.MipLevels != 1 || desc.ArraySize != 1 || desc.SampleDesc.Count != 1) return E_INVALIDARG;
    if (staging) {
        D3D11_TEXTURE2D_DESC old;
        staging->GetDesc(&old);
        if (old.Width != desc.Width || old.Height != desc.Height || old.Format != desc.Format) staging.Reset();
    }
    if (!staging) {
        desc.BindFlags = desc.MiscFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = device->CreateTexture2D(&desc, nullptr, &staging);
        if (FAILED(hr)) return hr;
    }
    ctx->CopyResource(staging.Get(), texture.Get());
    hr = device->GetDeviceRemovedReason();
    if (FAILED(hr)) return hr;
    ++copied;
    D3D11_MAPPED_SUBRESOURCE map = {};
    hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map);
    if (FAILED(hr)) return hr;
    if (!map.pData || map.RowPitch < desc.Width * bpp) hr = E_FAIL;
    else {
        for (UINT y = 0; y < desc.Height; ++y) {
            const BYTE *row = static_cast<const BYTE *>(map.pData) + SIZE_T(y) * map.RowPitch;
            for (UINT x = 0; x < desc.Width * bpp; ++x) digest = (digest ^ row[x]) * 16777619u;
        }
        if (!mapped) printf("RESULT layout width=%u height=%u format=%u RowPitch=%u\n",
            desc.Width, desc.Height, (unsigned)desc.Format, map.RowPitch);
        ++mapped;
    }
    ctx->Unmap(staging.Get(), 0);
    return hr;
}

static int capture(ID3D11Device *device, ID3D11DeviceContext *ctx, IDXGIAdapter *adapter)
{
    ComPtr<IDXGIOutput> output;
    DXGI_OUTPUT_DESC desc = {};
    HRESULT hr = adapter->EnumOutputs(0, &output);
    if (SUCCEEDED(hr)) hr = output->GetDesc(&desc);
    if (SUCCEEDED(hr) && !desc.AttachedToDesktop) hr = DXGI_ERROR_NOT_FOUND;
    if (!result("output", hr)) return 6;
    ComPtr<IDXGIOutput5> modern;
    ComPtr<IDXGIOutputDuplication> duplication;
    hr = output.As(&modern);
    if (SUCCEEDED(hr)) {
        const DXGI_FORMAT formats[] = {DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM};
        hr = modern->DuplicateOutput1(device, 0, ARRAYSIZE(formats), formats, &duplication);
    }
    if (!result("DuplicateOutput1", hr)) {
        ComPtr<IDXGIOutput1> legacy;
        hr = output.As(&legacy);
        if (SUCCEEDED(hr)) hr = legacy->DuplicateOutput(device, &duplication);
        if (!result("DuplicateOutput", hr)) return 7;
    }

    // Generate desktop changes even on an otherwise idle interactive guest.
    HWND patch = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"",
        WS_POPUP | WS_VISIBLE, desc.DesktopCoordinates.left + 8, desc.DesktopCoordinates.top + 8,
        48, 48, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!patch) { result("frame-window", HRESULT_FROM_WIN32(GetLastError())); return 8; }
    ComPtr<ID3D11Texture2D> staging;
    UINT acquired = 0, released = 0, copied = 0, mapped = 0;
    uint32_t digest = 2166136261u;
    const ULONGLONG deadline = GetTickCount64() + 45000;
    while (released < 30 && GetTickCount64() < deadline) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        HDC dc = GetDC(patch);
        if (!dc) { hr = E_FAIL; break; }
        PatBlt(dc, 0, 0, 48, 48, DSTINVERT);
        GdiFlush();
        ReleaseDC(patch, dc);
        DXGI_OUTDUPL_FRAME_INFO info = {};
        ComPtr<IDXGIResource> frame;
        hr = duplication->AcquireNextFrame(300, &info, &frame);
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) break;
        ++acquired;
        hr = read_frame(device, ctx, frame.Get(), staging, copied, mapped, digest);
        frame.Reset();
        const HRESULT release = duplication->ReleaseFrame();
        if (SUCCEEDED(release)) ++released;
        if (FAILED(hr)) break;
        hr = release;
        if (FAILED(hr)) break;
    }
    DestroyWindow(patch);
    printf("RESULT frames acquired=%u released=%u hr=0x%08lx\n", acquired, released, (unsigned long)hr);
    printf("RESULT staging copies=%u\nRESULT row-pitch maps=%u digest=%08x\n", copied, mapped, digest);
    return FAILED(hr) || acquired != 30 || released != 30 || copied != 30 || mapped != 30;
}

int main()
{
    ComPtr<ID3D11Device> device;
    // ddagrab supplies no explicit hardware device, adapter options or debug option.
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_VIDEO_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &device, nullptr, nullptr);
    printf("RESULT D3D11CreateDevice hr=0x%08lx feature_level=0x%x\n",
        (unsigned long)hr, device ? (unsigned)device->GetFeatureLevel() : 0u);
    if (FAILED(hr) || !device) return 1;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIAdapter> adapter;
    DXGI_ADAPTER_DESC desc = {};
    if (FAILED(device.As(&dxgi)) || FAILED(dxgi->GetAdapter(&adapter)) ||
        FAILED(adapter->GetDesc(&desc))) return 2;
    printf("Default adapter %04x:%04x\n", desc.VendorId, desc.DeviceId);
    if (desc.VendorId != 0x10de || desc.DeviceId != 0x26b1 ||
        !GetModuleHandleW(L"osvgpu-wddm-umd.dll")) return 3;
    ComPtr<ID3D11VideoDevice> video;
    hr = device.As(&video);
    printf("RESULT ID3D11VideoDevice hr=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr) || !video || video->GetVideoDecoderProfileCount() != 0) return 4;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11VideoContext> video_context;
    device->GetImmediateContext(&context);
    if (!context) return 5;
    hr = context.As(&video_context);
    printf("RESULT ID3D11VideoContext hr=0x%08lx\n", (unsigned long)hr);
    if (FAILED(hr) || !video_context) return 5;
    if (!result("video-interfaces", hr)) return 5;
    const int status = capture(device.Get(), context.Get(), adapter.Get());
    if (status) return status;
    puts("PASS FFmpeg D3D11VA device");
    return 0;
}
