// SPDX-License-Identifier: MIT
// Can an application make the driver open the primary or a standard surface and
// then write into it? (card #199, the cases test_d3d11_upload_cost cannot reach.)
//
//   primary      the adapter's shared primary: D3DKMTGetSharedPrimaryHandle, then
//                ID3D11Device::OpenSharedResource, then writes into it
//   duplication  a Desktop Duplication frame, then writes into it
//   windows      GDI window painting and moving, a flip-model window and screen
//                captures, which make the desktop compositor open surfaces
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
#include <d3d11.h>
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

} // namespace

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *mode = argc == 2 ? argv[1] : "";
    if (strcmp(mode, "primary") && strcmp(mode, "duplication") && strcmp(mode, "windows")) {
        printf("usage: %s primary|duplication|windows\n", argv[0]);
        return 2;
    }
    SetProcessDPIAware();
    IDXGIFactory1 *factory = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    IDXGIOutput *output = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory))) ||
        FAILED(factory->EnumAdapters1(0, &adapter)) || FAILED(adapter->EnumOutputs(0, &output))) {
        printf("no adapter or output\n");
        return 2;
    }
    DXGI_ADAPTER_DESC1 adapter_desc;
    DXGI_OUTPUT_DESC output_desc;
    adapter->GetDesc1(&adapter_desc);
    output->GetDesc(&output_desc);
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0};
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    D3D_FEATURE_LEVEL level;
    const HRESULT status = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
        &device, &level, &context);
    printf("mode=%s adapter=%ls output=%ls device=0x%08lx level=0x%x\n", mode,
        adapter_desc.Description, output_desc.DeviceName, status, SUCCEEDED(status) ? level : 0);
    if (FAILED(status)) return 2;
    const int result = !strcmp(mode, "primary") ? run_primary(device, context, output_desc) :
        !strcmp(mode, "duplication") ? run_duplication(device, context, output) :
        run_windows(device, context, adapter);
    printf("device removed reason 0x%08lx\nexit=%d\n", device->GetDeviceRemovedReason(), result);
    context->ClearState();
    context->Flush();
    release(context);
    release(device);
    release(output);
    release(adapter);
    release(factory);
    return result;
}
