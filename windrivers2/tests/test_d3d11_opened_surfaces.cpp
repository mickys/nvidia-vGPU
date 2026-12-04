// SPDX-License-Identifier: MIT
// Can an application make the driver open the primary or a standard surface and
// then write into it? (cards #199 and #233, the cases test_d3d11_upload_cost
// cannot reach.)
//
//   primary      the adapter's shared primary: D3DKMTGetSharedPrimaryHandle, then
//                ID3D11Device::OpenSharedResource, then writes into it
//   duplication  a Desktop Duplication frame, then writes into it
//   windows      GDI window painting and moving, a flip-model window and screen
//                captures, which make the desktop compositor open surfaces
//   shared       a window's redirection surface, from DwmDxGetWindowSharedSurface
//                (ordinal 100 of dwmapi.dll; Microsoft documents it for drivers
//                and runtimes, and only for Windows 7): opened by Direct3D 11,
//                written by an update, a copy, a clear and a draw, each read back
//                and read again through a second device; then what Map, mip
//                generation, resolve and unordered access allow on it
//   fullscreen   asks for the shared primary again while a swap chain holds
//                exclusive full screen (blt and flip model)
//   modeset      asks for it after a display mode change and after the restore
//   bltwindow    a windowed blt-model swap chain, for which the runtime opens
//                the window's redirection surface in this process and Present
//                has it as the destination: two per-pixel patterns and a clear
//                are presented, and every window pixel is read from the screen
//
// A write is checked by reading the same rectangle back. Run an OSVGPU_DDI_TRACE=1
// build with the trace directory present: its OpenedOrigin and OpenedWrite lines
// say what the driver was given. Writes into the primary or a duplication frame
// may change what is on screen; use a disposable guest.
//
// Exit 0: the mode ran and no attempted write failed, whatever was or was not
// openable. Exit 1: a write read back wrong, or a write or its read-back could
// not be made. Exit 2: the mode could not start.
#include <windows.h>
#include "d3d11_resource_probe.hpp"
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// The two gdi32 entry points and their argument blocks (d3dkmthk.h).
struct OpenFromGdiName {
    WCHAR device_name[32];
    UINT adapter;
    LUID luid;
    UINT source;
};
struct SharedPrimaryHandle {
    UINT adapter;
    UINT source;
    UINT handle;
};
struct CloseAdapter {
    UINT adapter;
};

constexpr UINT kWidth = 64, kRows = 32;

template <typename T> void release(T *&value) {
    if (value) value->Release();
    value = nullptr;
}

bool read_back(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *texture,
    UINT left, UINT top, std::vector<UINT> &pixels) {
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    desc.Width = kWidth;
    desc.Height = kRows;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *staging = nullptr;
    HRESULT status = device->CreateTexture2D(&desc, nullptr, &staging);
    if (FAILED(status)) {
        printf("  readback staging: 0x%08lx\n", status);
        return false;
    }
    const D3D11_BOX box = {left, top, 0, left + kWidth, top + kRows, 1};
    context->CopySubresourceRegion(staging, 0, 0, 0, 0, texture, 0, &box);
    D3D11_MAPPED_SUBRESOURCE mapped;
    status = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
    if (SUCCEEDED(status)) {
        pixels.resize(kWidth * kRows);
        for (UINT row = 0; row < kRows; ++row)
            memcpy(&pixels[row * kWidth], static_cast<const BYTE *>(mapped.pData) +
                row * mapped.RowPitch, kWidth * 4);
        context->Unmap(staging, 0);
    } else {
        printf("  readback map: 0x%08lx\n", status);
    }
    staging->Release();
    return SUCCEEDED(status);
}

UINT pattern(UINT seed, UINT x, UINT y) {
    return 0xff000000u | ((seed * 37u) & 0xffu) << 16 | ((x * 3u + seed) & 0xffu) << 8 |
        ((y * 7u + seed) & 0xffu);
}

// UpdateSubresource, then a copy from a staging texture, into the opened texture.
// Each rectangle is read back right after its write. Returns the wrong pixels
// (0 also when the texture is not one to write into), or -1 if a write could not
// be set up or read back, whatever an earlier write read.
long write_checks(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *texture) {
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    printf("  opened: %ux%u format=%u usage=%u bind=0x%x misc=0x%x\n", desc.Width, desc.Height,
        desc.Format, desc.Usage, desc.BindFlags, desc.MiscFlags);
    if (desc.Width < 2 * kWidth || desc.Height < 2 * kRows || desc.Usage != D3D11_USAGE_DEFAULT) {
        printf("  not written: too small or not a default-usage texture\n");
        return 0;
    }
    long wrong = 0;
    std::vector<UINT> source(kWidth * kRows), pixels;
    for (UINT operation = 0; operation < 2; ++operation) {
        const UINT seed = 11 + operation, left = operation * kWidth;
        for (UINT y = 0; y < kRows; ++y)
            for (UINT x = 0; x < kWidth; ++x)
                source[y * kWidth + x] = pattern(seed, x, y);
        const D3D11_BOX box = {left, 0, 0, left + kWidth, kRows, 1};
        if (operation == 0) {
            context->UpdateSubresource(texture, 0, &box, source.data(), kWidth * 4, 0);
        } else {
            D3D11_TEXTURE2D_DESC staging_desc = desc;
            staging_desc.Width = kWidth;
            staging_desc.Height = kRows;
            staging_desc.Usage = D3D11_USAGE_STAGING;
            staging_desc.BindFlags = 0;
            staging_desc.MiscFlags = 0;
            staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            const D3D11_SUBRESOURCE_DATA initial = {source.data(), kWidth * 4, 0};
            ID3D11Texture2D *staging = nullptr;
            const HRESULT status = device->CreateTexture2D(&staging_desc, &initial, &staging);
            if (FAILED(status)) {
                printf("  copy source: 0x%08lx\n", status);
                return -1;
            }
            context->CopySubresourceRegion(texture, 0, left, 0, 0, staging, 0, nullptr);
            staging->Release();
        }
        if (!read_back(device, context, texture, left, 0, pixels)) return -1;
        long differ = 0;
        for (UINT i = 0; i < kWidth * kRows; ++i)
            differ += (pixels[i] & 0x00ffffffu) != (source[i] & 0x00ffffffu);
        printf("  %s: wrong=%ld of %u (colour channels) device=0x%08lx\n",
            operation == 0 ? "update" : "copy", differ, kWidth * kRows,
            device->GetDeviceRemovedReason());
        wrong += differ;
    }
    context->Flush();
    return wrong;
}

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    // bring_to_front's ALT press must not open the window's menu loop, which
    // waits for input that never comes.
    if (message == WM_SYSCOMMAND && (wparam & 0xfff0) == SC_KEYMENU) return 0;
    return DefWindowProcW(window, message, wparam, lparam);
}

HWND make_window(const WCHAR *name, int x, int y) {
    WNDCLASSW cls = {};
    cls.lpfnWndProc = window_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsvgpuOpenedSurfaces";
    RegisterClassW(&cls);
    return CreateWindowExW(0, cls.lpszClassName, name, WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y,
        320, 240, nullptr, nullptr, cls.hInstance, nullptr);
}

void pump() {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

void paint(HWND window, int step) {
    HDC dc = GetDC(window);
    if (!dc) return;
    RECT rect;
    GetClientRect(window, &rect);
    HBRUSH brush = CreateSolidBrush(RGB((step * 53) & 255, (step * 29) & 255, (step * 97) & 255));
    FillRect(dc, &rect, brush);
    DeleteObject(brush);
    TextOutW(dc, 10, 10, L"card 199", 8);
    ReleaseDC(window, dc);
    GdiFlush();
}

int run_primary(ID3D11Device *device, ID3D11DeviceContext *context, const DXGI_OUTPUT_DESC &output) {
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    using Call = LONG (APIENTRY *)(void *);
    const auto open = reinterpret_cast<Call>(reinterpret_cast<void *>(
        GetProcAddress(gdi, "D3DKMTOpenAdapterFromGdiDisplayName")));
    const auto query = reinterpret_cast<Call>(reinterpret_cast<void *>(
        GetProcAddress(gdi, "D3DKMTGetSharedPrimaryHandle")));
    const auto close = reinterpret_cast<Call>(reinterpret_cast<void *>(
        GetProcAddress(gdi, "D3DKMTCloseAdapter")));
    if (!open || !query || !close) {
        printf("gdi32 entry points missing\n");
        return 2;
    }
    OpenFromGdiName name = {};
    static_assert(sizeof(name.device_name) == sizeof(output.DeviceName), "display name size");
    memcpy(name.device_name, output.DeviceName, sizeof(name.device_name));
    LONG status = open(&name);
    printf("D3DKMTOpenAdapterFromGdiDisplayName: 0x%08lx source=%u\n", status, name.source);
    if (status) return 2;
    SharedPrimaryHandle primary = {name.adapter, name.source, 0};
    status = query(&primary);
    printf("D3DKMTGetSharedPrimaryHandle: 0x%08lx handle=0x%x\n", status, primary.handle);
    long wrong = 0;
    if (!status && primary.handle) {
        ID3D11Texture2D *texture = nullptr;
        const HRESULT opened = device->OpenSharedResource(
            reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(primary.handle)),
            __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&texture));
        printf("OpenSharedResource(shared primary): 0x%08lx device=0x%08lx\n", opened,
            device->GetDeviceRemovedReason());
        if (SUCCEEDED(opened) && texture) {
            wrong = write_checks(device, context, texture);
            release(texture);
        }
    }
    CloseAdapter done = {name.adapter};
    close(&done);
    return wrong != 0 ? 1 : 0;
}

int run_duplication(ID3D11Device *device, ID3D11DeviceContext *context, IDXGIOutput *output) {
    IDXGIOutput1 *output1 = nullptr;
    HRESULT status = output->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void **>(&output1));
    if (FAILED(status)) {
        printf("IDXGIOutput1: 0x%08lx\n", status);
        return 2;
    }
    IDXGIOutputDuplication *duplication = nullptr;
    status = output1->DuplicateOutput(device, &duplication);
    printf("DuplicateOutput: 0x%08lx\n", status);
    output1->Release();
    if (FAILED(status)) return 0;
    HWND window = make_window(L"duplication source", 80, 80);
    long wrong = 0;
    bool got = false;
    for (int step = 0; step < 40 && !got; ++step) {
        paint(window, step);
        pump();
        DXGI_OUTDUPL_FRAME_INFO info = {};
        IDXGIResource *resource = nullptr;
        status = duplication->AcquireNextFrame(250, &info, &resource);
        if (status == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(status)) {
            printf("AcquireNextFrame: 0x%08lx\n", status);
            break;
        }
        ID3D11Texture2D *texture = nullptr;
        // The first frames may carry only a pointer update and no new picture.
        if (info.LastPresentTime.QuadPart && resource &&
            SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D),
                reinterpret_cast<void **>(&texture)))) {
            printf("AcquireNextFrame: frame at step %d\n", step);
            wrong = write_checks(device, context, texture);
            got = true;
        }
        release(texture);
        release(resource);
        duplication->ReleaseFrame();
    }
    if (!got) printf("no frame with a picture\n");
    release(duplication);
    DestroyWindow(window);
    return wrong != 0 ? 1 : 0;
}

int run_windows(ID3D11Device *device, ID3D11DeviceContext *context, IDXGIAdapter1 *adapter) {
    HWND gdi_window = make_window(L"GDI window", 40, 40);
    for (int step = 0; step < 60; ++step) {
        SetWindowPos(gdi_window, HWND_TOP, 40 + (step % 20) * 12, 40 + (step % 15) * 10, 0, 0,
            SWP_NOSIZE);
        paint(gdi_window, step);
        pump();
        Sleep(30);
    }
    printf("GDI window: painted and moved 60 times\n");
    HWND flip_window = make_window(L"flip window", 420, 120);
    pump();
    IDXGIFactory2 *factory = nullptr;
    HRESULT status = adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void **>(&factory));
    IDXGISwapChain1 *chain = nullptr;
    if (SUCCEEDED(status)) {
        DXGI_SWAP_CHAIN_DESC1 desc = {};
        desc.Width = 256;
        desc.Height = 192;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        status = factory->CreateSwapChainForHwnd(device, flip_window, &desc, nullptr, nullptr, &chain);
    }
    printf("flip-model swap chain: 0x%08lx\n", status);
    if (SUCCEEDED(status)) {
        ID3D11Texture2D *back = nullptr;
        ID3D11RenderTargetView *view = nullptr;
        chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&back));
        if (back) device->CreateRenderTargetView(back, nullptr, &view);
        int presented = 0;
        for (int frame = 0; frame < 60 && view; ++frame) {
            const float color[4] = {(frame % 10) / 10.0f, 0.4f, 0.6f, 1.0f};
            context->ClearRenderTargetView(view, color);
            presented += SUCCEEDED(chain->Present(1, 0));
            pump();
        }
        printf("flip-model window: %d of 60 presents succeeded\n", presented);
        release(view);
        release(back);
    }
    int captures = 0;
    HDC screen = GetDC(nullptr);
    HDC memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateCompatibleBitmap(screen, 640, 480);
    HGDIOBJ previous = SelectObject(memory, bitmap);
    for (int step = 0; step < 10; ++step) {
        paint(gdi_window, step);
        pump();
        captures += BitBlt(memory, 0, 0, 640, 480, screen, 0, 0, SRCCOPY | CAPTUREBLT) != 0;
        Sleep(30);
    }
    printf("screen captures: %d of 10 succeeded\n", captures);
    SelectObject(memory, previous);
    DeleteObject(bitmap);
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    release(chain);
    release(factory);
    DestroyWindow(flip_window);
    DestroyWindow(gdi_window);
    return 0;
}

constexpr UINT kClearPixel = 0xff336699u, kDrawPixel = 0xffff9933u;

// Pixels of one kWidth x kRows rectangle whose colour channels differ from
// expected(x, y), or -1 if it cannot be read back.
template <typename Expected>
long rectangle_wrong(ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *texture,
    UINT left, UINT top, Expected expected) {
    std::vector<UINT> pixels;
    if (!read_back(device, context, texture, left, top, pixels)) return -1;
    long differ = 0;
    for (UINT y = 0; y < kRows; ++y)
        for (UINT x = 0; x < kWidth; ++x)
            differ += (pixels[y * kWidth + x] & 0x00ffffffu) != (expected(x, y) & 0x00ffffffu);
    return differ;
}

// Prints one check and adds it to the totals; false if it could not be made.
bool report(const char *what, long differ, long &wrong) {
    printf("  %s: wrong=%ld of %u\n", what, differ, kWidth * kRows);
    if (differ < 0) return false;
    wrong += differ;
    return true;
}

bool wait_idle(ID3D11Device *device, ID3D11DeviceContext *context) {
    const D3D11_QUERY_DESC desc = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *query = nullptr;
    if (FAILED(device->CreateQuery(&desc, &query))) return false;
    context->End(query);
    BOOL done = FALSE;
    HRESULT status = S_FALSE;
    for (int step = 0; step < 500 && status == S_FALSE; ++step) {
        status = context->GetData(query, &done, sizeof(done), 0);
        if (status == S_FALSE) Sleep(10);
    }
    query->Release();
    return status == S_OK && done;
}

// A triangle that covers the viewport, in one colour, into the target.
bool draw_viewport(ID3D11Device *device, ID3D11DeviceContext *context,
    ID3D11RenderTargetView *target, UINT left, UINT top) {
    static const char source[] =
        "float4 vs(uint i : SV_VertexID) : SV_Position {"
        "  return float4(i == 1 ? 3.0 : -1.0, i == 2 ? 3.0 : -1.0, 0.0, 1.0); }"
        "float4 ps() : SV_Target { return float4(1.0, 0.6, 0.2, 1.0); }";
    const HMODULE module = LoadLibraryW(L"d3dcompiler_47.dll");
    const auto compile = module ? reinterpret_cast<pD3DCompile>(reinterpret_cast<void *>(
        GetProcAddress(module, "D3DCompile"))) : nullptr;
    if (!compile) {
        printf("  no D3DCompile\n");
        return false;
    }
    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    HRESULT status = compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "vs",
        "vs_4_0", 0, 0, &vs_code, nullptr);
    if (SUCCEEDED(status))
        status = compile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, "ps",
            "ps_4_0", 0, 0, &ps_code, nullptr);
    if (SUCCEEDED(status))
        status = device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
            nullptr, &vs);
    if (SUCCEEDED(status))
        status = device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
            nullptr, &ps);
    if (SUCCEEDED(status)) {
        const D3D11_VIEWPORT viewport = {static_cast<float>(left), static_cast<float>(top),
            static_cast<float>(kWidth), static_cast<float>(kRows), 0.0f, 1.0f};
        context->ClearState();
        context->OMSetRenderTargets(1, &target, nullptr);
        context->RSSetViewports(1, &viewport);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs, nullptr, 0);
        context->PSSetShader(ps, nullptr, 0);
        context->Draw(3, 0);
        context->ClearState();
    } else {
        printf("  shaders: 0x%08lx\n", status);
    }
    release(ps);
    release(vs);
    release(ps_code);
    release(vs_code);
    return SUCCEEDED(status);
}

// The update, copy, clear and draw checks on an opened surface. Returns the
// wrong pixels, or -1 if a check could not be made.
long shared_write_checks(ID3D11Device *device, ID3D11DeviceContext *context,
    ID3D11Texture2D *texture, HANDLE handle) {
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    if (desc.Width < 4 * kWidth || desc.Height < 3 * kRows || desc.Usage != D3D11_USAGE_DEFAULT) {
        printf("  not written: %ux%u usage=%u\n", desc.Width, desc.Height, desc.Usage);
        return -1;
    }
    long wrong = write_checks(device, context, texture);
    if (wrong < 0) return -1;

    ID3D11Device *other = nullptr;
    ID3D11DeviceContext *other_context = nullptr;
    ID3D11Texture2D *again = nullptr;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    HRESULT status = probe_d3d11_create(PROBE_OURS, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), &other, &other_context);
    if (SUCCEEDED(status))
        status = other->OpenSharedResource(handle, __uuidof(ID3D11Texture2D),
            reinterpret_cast<void **>(&again));
    printf("  second device and its open: 0x%08lx\n", status);
    bool made = SUCCEEDED(status) && again && wait_idle(device, context);
    for (UINT operation = 0; operation < 2 && made; ++operation)
        made = report(operation == 0 ? "second device, the update" : "second device, the copy",
            rectangle_wrong(other, other_context, again, operation * kWidth, 0,
                [operation](UINT x, UINT y) { return pattern(11 + operation, x, y); }), wrong);

    ID3D11RenderTargetView *target = nullptr;
    if (made && (desc.BindFlags & D3D11_BIND_RENDER_TARGET)) {
        status = device->CreateRenderTargetView(texture, nullptr, &target);
        printf("  render target view: 0x%08lx\n", status);
        made = SUCCEEDED(status);
    }
    const auto cleared = [](UINT, UINT) { return kClearPixel; };
    const auto drawn = [](UINT, UINT) { return kDrawPixel; };
    if (made && target) {
        // The rectangle the update wrote must change with the clear.
        const long before = rectangle_wrong(device, context, texture, 0, 0, cleared);
        printf("  before the clear, pixels at 0,0 that differ from its colour: %ld\n", before);
        const float color[4] = {0.2f, 0.4f, 0.6f, 1.0f};
        context->ClearRenderTargetView(target, color);
        made = before > 0 &&
            report("clear at 0,0", rectangle_wrong(device, context, texture, 0, 0, cleared), wrong) &&
            report("clear at the far corner", rectangle_wrong(device, context, texture,
                desc.Width - kWidth, desc.Height - kRows, cleared), wrong) &&
            report("clear where the draw will go", rectangle_wrong(device, context, texture,
                2 * kWidth, 2 * kRows, cleared), wrong) &&
            draw_viewport(device, context, target, 2 * kWidth, 2 * kRows) &&
            report("draw", rectangle_wrong(device, context, texture, 2 * kWidth, 2 * kRows, drawn),
                wrong) &&
            report("right of the draw, still the clear", rectangle_wrong(device, context, texture,
                3 * kWidth, 2 * kRows, cleared), wrong) &&
            wait_idle(device, context) &&
            report("second device, the draw", rectangle_wrong(other, other_context, again,
                2 * kWidth, 2 * kRows, drawn), wrong) &&
            report("second device, the clear", rectangle_wrong(other, other_context, again, 0, 0,
                cleared), wrong);
    } else if (made) {
        printf("  no render target bind: no clear or draw\n");
    }
    printf("  device removed reasons 0x%08lx 0x%08lx\n", device->GetDeviceRemovedReason(),
        other ? other->GetDeviceRemovedReason() : 0);

    // The routes OpenedWrite does not log: what the surface allows of them.
    for (UINT i = 0; i < 2; ++i) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const D3D11_MAP type = i == 0 ? D3D11_MAP_READ : D3D11_MAP_WRITE;
        status = context->Map(texture, 0, type, 0, &mapped);
        printf("  Map %s: 0x%08lx (cpu access 0x%x)\n", i == 0 ? "read" : "write", status,
            desc.CPUAccessFlags);
        if (SUCCEEDED(status)) context->Unmap(texture, 0);
    }
    printf("  mip levels %u, generate-mips flag %s\n", desc.MipLevels,
        desc.MiscFlags & D3D11_RESOURCE_MISC_GENERATE_MIPS ? "set" : "not set");
    for (UINT samples = 2; samples <= 8; samples *= 2) {
        UINT quality = 0;
        status = device->CheckMultisampleQualityLevels(desc.Format, samples, &quality);
        printf("  %ux multisample quality levels: %u (0x%08lx)\n", samples, quality, status);
    }
    ID3D11UnorderedAccessView *unordered = nullptr;
    status = device->CreateUnorderedAccessView(texture, nullptr, &unordered);
    printf("  unordered access view: 0x%08lx\n", status);
    release(unordered);

    release(target);
    release(again);
    release(other_context);
    release(other);
    return made ? wrong : -1;
}

int run_shared(ID3D11Device *device, ID3D11DeviceContext *context,
    const LUID &luid) {
    using GetSurface = HRESULT (WINAPI *)(HWND, LUID, HMONITOR, DWORD, DXGI_FORMAT *, HANDLE *,
        UINT64 *);
    using UpdateSurface = HRESULT (WINAPI *)(HWND, UINT64, DWORD, HMONITOR, RECT *);
    const HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    const auto get = dwm ? reinterpret_cast<GetSurface>(reinterpret_cast<void *>(
        GetProcAddress(dwm, MAKEINTRESOURCEA(100)))) : nullptr;
    const auto update = dwm ? reinterpret_cast<UpdateSurface>(reinterpret_cast<void *>(
        GetProcAddress(dwm, MAKEINTRESOURCEA(101)))) : nullptr;
    if (!get || !update) {
        printf("dwmapi ordinals 100 and 101 missing\n");
        return 2;
    }
    HWND window = make_window(L"shared surface window", 40, 40);
    SetWindowLongPtrW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowPos(window, HWND_TOPMOST, 40, 40, 320, 240, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    for (int step = 0; step < 10; ++step) {
        paint(window, step);
        pump();
        Sleep(50);
    }
    DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
    HANDLE handle = nullptr;
    UINT64 update_id = 0;
    const HRESULT got = get(window, luid, nullptr, 0, &format, &handle, &update_id);
    printf("DwmDxGetWindowSharedSurface: 0x%08lx format=%u handle=%p update=%llu\n", got, format,
        handle, static_cast<unsigned long long>(update_id));
    long wrong = 0;
    if (got == S_OK && handle) {
        ID3D11Texture2D *texture = nullptr;
        const HRESULT opened = device->OpenSharedResource(handle, __uuidof(ID3D11Texture2D),
            reinterpret_cast<void **>(&texture));
        printf("OpenSharedResource(window surface): 0x%08lx device=0x%08lx\n", opened,
            device->GetDeviceRemovedReason());
        if (SUCCEEDED(opened) && texture) {
            wrong = shared_write_checks(device, context, texture, handle);
            context->Flush();
            release(texture);
        }
    }
    if (got == S_OK) {
        // Required after every S_OK, whether or not the surface was written.
        RECT rect = {0, 0, 320, 240};
        const HRESULT told = update(window, update_id, 0, nullptr, &rect);
        printf("DwmDxUpdateWindowSharedSurface: 0x%08lx\n", told);
    }
    pump();
    DestroyWindow(window);
    return wrong != 0 ? 1 : 0;
}

// Pixels of a screen rectangle whose colour differs from expected(x, y); every
// pixel when the screen cannot be read.
template <typename Expected>
long screen_wrong(POINT origin, int width, int height, Expected expected) {
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    long differ = static_cast<long>(width) * height;
    if (bitmap) {
        HGDIOBJ previous = SelectObject(memory, bitmap);
        if (BitBlt(memory, 0, 0, width, height, screen, origin.x, origin.y,
                SRCCOPY | CAPTUREBLT)) {
            GdiFlush();
            const UINT *pixels = static_cast<const UINT *>(bits);
            differ = 0;
            for (int y = 0; y < height; ++y)
                for (int x = 0; x < width; ++x)
                    differ += (pixels[y * width + x] & 0x00ffffffu) !=
                        (expected(x, y) & 0x00ffffffu);
        }
        SelectObject(memory, previous);
        DeleteObject(bitmap);
    }
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return differ;
}

void settle() {
    for (int step = 0; step < 20; ++step) {
        pump();
        Sleep(25);
    }
}

int run_bltwindow(ID3D11Device *device, ID3D11DeviceContext *context, IDXGIAdapter1 *adapter) {
    constexpr int width = 320, height = 240;
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
        return 2;
    HWND window = make_window(L"blt window", 40, 40);
    SetWindowLongPtrW(window, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowPos(window, HWND_TOPMOST, 40, 40, width, height, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    settle();
    POINT origin = {0, 0};
    ClientToScreen(window, &origin);
    DXGI_SWAP_CHAIN_DESC desc = {};
    desc.BufferDesc.Width = width;
    desc.BufferDesc.Height = height;
    desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 1;
    desc.OutputWindow = window;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    IDXGISwapChain *chain = nullptr;
    HRESULT status = factory->CreateSwapChain(device, &desc, &chain);
    printf("blt-model swap chain: 0x%08lx, window client at %ld,%ld\n", status, origin.x,
        origin.y);
    long wrong = 0;
    bool made = SUCCEEDED(status);
    std::vector<UINT> source(width * height);
    for (UINT step = 0; step < 3 && made; ++step) {
        const UINT seed = 31 + 60 * step;
        const bool clear = step == 2;
        const auto expected = [seed, clear](int x, int y) {
            return clear ? kClearPixel : pattern(seed, static_cast<UINT>(x), static_cast<UINT>(y));
        };
        const long before = screen_wrong(origin, width, height, expected);
        int presented = 0;
        for (int frame = 0; frame < 3 && made; ++frame) {
            ID3D11Texture2D *back = nullptr;
            made = SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                reinterpret_cast<void **>(&back)));
            if (made && clear) {
                ID3D11RenderTargetView *view = nullptr;
                made = SUCCEEDED(device->CreateRenderTargetView(back, nullptr, &view));
                const float color[4] = {0.2f, 0.4f, 0.6f, 1.0f};
                if (made) context->ClearRenderTargetView(view, color);
                release(view);
            } else if (made) {
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                        source[y * width + x] = expected(x, y);
                context->UpdateSubresource(back, 0, nullptr, source.data(), width * 4, 0);
            }
            release(back);
            if (made) presented += chain->Present(1, 0) == S_OK;
            pump();
        }
        settle();
        const long after = screen_wrong(origin, width, height, expected);
        printf("  %s %u: %d of 3 presents S_OK, screen wrong=%ld of %d (before them %ld)\n",
            clear ? "clear" : "pattern", step, presented, after, width * height, before);
        // The screen must have shown something else before the presents.
        made = made && presented == 3 && before > 0;
        wrong += after;
    }
    printf("  device removed reason 0x%08lx\n", device->GetDeviceRemovedReason());
    context->ClearState();
    release(chain);
    release(factory);
    DestroyWindow(window);
    return !made || wrong ? 1 : 0;
}

// A process started by a scheduled task is not the foreground one; Windows lets
// it take the foreground after it has sent input of its own.
void bring_to_front(HWND window) {
    keybd_event(VK_MENU, 0, 0, 0);
    keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    SetForegroundWindow(window);
    pump();
    Sleep(300);
    pump();
    printf("  window is in the foreground: %s\n",
        GetForegroundWindow() == window ? "yes" : "no");
}

int run_fullscreen(ID3D11Device *device, ID3D11DeviceContext *context, IDXGIAdapter1 *adapter,
    IDXGIOutput *output, const DXGI_OUTPUT_DESC &output_desc) {
    IDXGIFactory1 *factory = nullptr;
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))))
        return 2;
    int result = 0, held = 0;
    for (UINT model = 0; model < 2; ++model) {
        const char *name = model == 0 ? "blt-model" : "flip-model";
        HWND window = make_window(L"full screen", 40, 40);
        pump();
        bring_to_front(window);
        DXGI_SWAP_CHAIN_DESC desc = {};
        desc.BufferDesc.Width = output_desc.DesktopCoordinates.right -
            output_desc.DesktopCoordinates.left;
        desc.BufferDesc.Height = output_desc.DesktopCoordinates.bottom -
            output_desc.DesktopCoordinates.top;
        desc.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        desc.OutputWindow = window;
        desc.Windowed = TRUE;
        desc.SwapEffect = model == 0 ? DXGI_SWAP_EFFECT_DISCARD : DXGI_SWAP_EFFECT_FLIP_DISCARD;
        IDXGISwapChain *chain = nullptr;
        HRESULT status = factory->CreateSwapChain(device, &desc, &chain);
        printf("%s swap chain: 0x%08lx\n", name, status);
        if (SUCCEEDED(status)) {
            status = chain->SetFullscreenState(TRUE, output);
            printf("  SetFullscreenState(TRUE): 0x%08lx\n", status);
            pump();
            Sleep(1000);
            pump();
            printf("  ResizeBuffers: 0x%08lx\n",
                chain->ResizeBuffers(0, 0, 0, DXGI_FORMAT_UNKNOWN, 0));
            ID3D11Texture2D *back = nullptr;
            ID3D11RenderTargetView *view = nullptr;
            chain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void **>(&back));
            if (back) device->CreateRenderTargetView(back, nullptr, &view);
            int presented = 0;
            for (int frame = 0; frame < 30 && view; ++frame) {
                const float color[4] = {(frame % 10) / 10.0f, 0.4f, 0.6f, 1.0f};
                context->OMSetRenderTargets(1, &view, nullptr);
                context->ClearRenderTargetView(view, color);
                presented += chain->Present(1, 0) == S_OK;
                pump();
            }
            BOOL fullscreen = FALSE;
            chain->GetFullscreenState(&fullscreen, nullptr);
            printf("  full screen now: %s, presents that returned S_OK: %d of 30\n",
                fullscreen ? "yes" : "no", presented);
            held += fullscreen != FALSE;
            if (run_primary(device, context, output_desc) != 0) result = 1;
            context->ClearState();
            release(view);
            release(back);
            chain->SetFullscreenState(FALSE, nullptr);
            context->Flush();
            release(chain);
        }
        DestroyWindow(window);
        pump();
        Sleep(1000);
    }
    release(factory);
    printf("models that held full screen: %d of 2\n", held);
    return result;
}

void print_mode(const char *when, const WCHAR *name) {
    DEVMODEW mode = {};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(name, ENUM_CURRENT_SETTINGS, &mode))
        printf("%s: %lux%lu\n", when, mode.dmPelsWidth, mode.dmPelsHeight);
}

int run_modeset(ID3D11Device *device, ID3D11DeviceContext *context,
    const DXGI_OUTPUT_DESC &output) {
    DEVMODEW mode = {};
    mode.dmSize = sizeof(mode);
    if (!EnumDisplaySettingsW(output.DeviceName, ENUM_CURRENT_SETTINGS, &mode)) return 2;
    print_mode("mode before", output.DeviceName);
    const bool small = mode.dmPelsWidth == 1024 && mode.dmPelsHeight == 768;
    mode.dmPelsWidth = small ? 800 : 1024;
    mode.dmPelsHeight = small ? 600 : 768;
    mode.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
    const LONG changed = ChangeDisplaySettingsExW(output.DeviceName, &mode, nullptr,
        CDS_FULLSCREEN, nullptr);
    printf("ChangeDisplaySettingsEx: %ld\n", changed);
    if (changed != DISP_CHANGE_SUCCESSFUL) return 2;
    int result = 0;
    for (int restored = 0; restored < 2; ++restored) {
        if (restored)
            printf("restore: %ld\n", ChangeDisplaySettingsExW(output.DeviceName, nullptr, nullptr,
                0, nullptr));
        HWND window = make_window(L"mode change", 40, 40);
        for (int step = 0; step < 30; ++step) {
            paint(window, step);
            pump();
            Sleep(100);
        }
        print_mode(restored ? "mode after the restore" : "mode after the change",
            output.DeviceName);
        if (run_primary(device, context, output) != 0) result = 1;
        DestroyWindow(window);
    }
    return result;
}

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *mode = nullptr;
    static const char *const modes[] = {"primary", "duplication", "windows", "shared",
        "fullscreen", "modeset", "bltwindow"};
    probe_options options;
    if (!resource_parse(argc, argv, options, [&](int, char *const *args) {
        if (mode) return 0;
        for (const char *each : modes) {
            if (!strcmp(args[0], each)) {
                mode = each;
                return 1;
            }
        }
        return 0;
    }) || !mode) return resource_result("arguments", 2);
    if (resource_wine_reference(options.adapter)) return resource_result("device creation", 2);
    printf("pid=0x%08lx\n", GetCurrentProcessId());
    SetProcessDPIAware();
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    resource_check(probe_d3d11_create(options.adapter, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, ARRAYSIZE(levels), &device, &context), "device creation");
    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *base = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    IDXGIOutput *output = nullptr;
    resource_check(device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi)),
        "DXGI device");
    resource_check(dxgi->GetAdapter(&base), "DXGI adapter");
    resource_check(base->QueryInterface(__uuidof(IDXGIAdapter1), reinterpret_cast<void **>(&adapter)),
        "DXGI adapter");
    release(base);
    release(dxgi);
    resource_check(adapter->EnumOutputs(0, &output), "display output");
    // A reference run records display-output availability. The surface modes
    // are tied to the vGPU desktop and its allocation handles.
    if (options.adapter != PROBE_OURS) return resource_result("display reference", 2);
    DXGI_ADAPTER_DESC1 adapter_desc;
    DXGI_OUTPUT_DESC output_desc;
    resource_check(adapter->GetDesc1(&adapter_desc), "adapter description");
    resource_check(output->GetDesc(&output_desc), "output description");
    printf("mode=%s adapter=%ls output=%ls device=0x%08lx level=0x%x\n", mode,
        adapter_desc.Description, output_desc.DeviceName, S_OK, device->GetFeatureLevel());
    const int result = !strcmp(mode, "primary") ? run_primary(device, context, output_desc) :
        !strcmp(mode, "duplication") ? run_duplication(device, context, output) :
        !strcmp(mode, "windows") ? run_windows(device, context, adapter) :
        !strcmp(mode, "shared") ?
            run_shared(device, context, adapter_desc.AdapterLuid) :
        !strcmp(mode, "bltwindow") ? run_bltwindow(device, context, adapter) :
        !strcmp(mode, "fullscreen") ?
            run_fullscreen(device, context, adapter, output, output_desc) :
        run_modeset(device, context, output_desc);
    printf("device removed reason 0x%08lx\nexit=%d\n", device->GetDeviceRemovedReason(), result);
    if (SUCCEEDED(device->GetDeviceRemovedReason()))
        resource_check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    release(context);
    release(device);
    release(output);
    release(adapter);
    return resource_result("opened surfaces", result);
}
