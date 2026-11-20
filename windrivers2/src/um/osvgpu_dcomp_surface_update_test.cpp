// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cstdio>
#include <cstring>
#include <vector>

#include "osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

static constexpr LONG edge = 192;
static constexpr RECT full = {0, 0, edge, edge};
static constexpr RECT first_patch = {37, 53, 66, 70};
static constexpr RECT second_patch = {109, 23, 132, 54};
static constexpr DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
using Pixel = std::array<BYTE, 4>;
using Image = std::array<Pixel, edge * edge>;

static bool check(const char *step, HRESULT hr)
{
    printf("%s hr=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

static bool contains(const RECT &rect, LONG x, LONG y)
{
    return x >= rect.left && x < rect.right && y >= rect.top && y < rect.bottom;
}

static Pixel expected_pixel(const RECT &patch, LONG x, LONG y)
{
    if (contains(patch, x, y))
        return {static_cast<BYTE>(x - patch.left), static_cast<BYTE>(y - patch.top), 224, 255};
    return {static_cast<BYTE>(x), static_cast<BYTE>(y), 16, 255};
}

struct Comparison {
    unsigned inside = 0, outside = 0;
    LONG first_x = -1, first_y = -1;
};

static Comparison compare(const Image &image, const RECT &patch)
{
    Comparison result;
    for (LONG y = 0; y < edge; ++y) {
        for (LONG x = 0; x < edge; ++x) {
            const Pixel expected = expected_pixel(patch, x, y);
            if (!memcmp(image[y * edge + x].data(), expected.data(), 3)) {
                if (contains(patch, x, y)) ++result.inside;
                else ++result.outside;
            } else if (result.first_x < 0) {
                result.first_x = x;
                result.first_y = y;
            }
        }
    }
    return result;
}

static bool update_box(POINT origin, UINT width, UINT height, UINT surface_width,
    UINT surface_height, D3D11_BOX &box)
{
    if (origin.x < 0 || origin.y < 0 || !width || !height) return false;
    const UINT x = static_cast<UINT>(origin.x), y = static_cast<UINT>(origin.y);
    if (x > surface_width || y > surface_height ||
        width > surface_width - x || height > surface_height - y) return false;
    box = {x, y, 0, x + width, y + height, 1};
    return true;
}

static int self_test()
{
    Image image;
    for (LONG y = 0; y < edge; ++y)
        for (LONG x = 0; x < edge; ++x)
            image[y * edge + x] = {static_cast<BYTE>(x), static_cast<BYTE>(y), 16, 0};
    if (compare(image, {}).outside != 36864 || compare(image, first_patch).inside != 0)
        return 1;
    for (LONG y = 0; y < 17; ++y)
        for (LONG x = 0; x < 29; ++x)
            image[(53 + y) * edge + 37 + x] = {static_cast<BYTE>(x), static_cast<BYTE>(y), 224, 0};
    auto result = compare(image, first_patch);
    if (result.inside != 493 || result.outside != 36371) return 1;
    image[52 * edge + 37][2] ^= 1;
    image[69 * edge + 65][0] ^= 1;
    result = compare(image, first_patch);
    if (result.inside != 492 || result.outside != 36370 ||
        result.first_x != 37 || result.first_y != 52) return 1;

    D3D11_BOX correct = {}, candidate = {};
    if (!update_box({5, 11}, 29, 17, 34, 28, correct) ||
        correct.left != 5 || correct.top != 11 || correct.right != 34 || correct.bottom != 28 ||
        update_box({-1, 11}, 29, 17, 34, 28, candidate) ||
        update_box({5, 11}, 29, 17, 33, 28, candidate) ||
        update_box({5, 11}, 29, 17, 34, 27, candidate) ||
        update_box({5, 11}, UINT_MAX, 17, 34, 28, candidate)) return 1;
    for (POINT wrong : {POINT{37, 53}, POINT{0, 0}, POINT{42, 64}}) {
        if (!update_box(wrong, 29, 17, 192, 192, candidate) ||
            memcmp(&correct, &candidate, sizeof(correct)) == 0) return 1;
        unsigned missing = 0;
        for (UINT y : {correct.top, correct.bottom - 1})
            for (UINT x : {correct.left, correct.right - 1})
                missing += x < candidate.left || x >= candidate.right ||
                    y < candidate.top || y >= candidate.bottom;
        if (!missing) return 1;
    }
    puts("self_test=pass seed=36864 inside=493 outside=36371 rgb_alpha_ignored=1 "
         "inside_and_border_corruption_detected=1 origin_controls=3");
    return 0;
}

static void pump_messages()
{
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

struct Output {
    const char *name;
    HMONITOR monitor = nullptr;
    RECT area = {};
};

static BOOL CALLBACK select_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM parameter)
{
    auto &output = *reinterpret_cast<Output *>(parameter);
    MONITORINFOEXA info = {};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoA(monitor, &info) || _stricmp(info.szDevice, output.name))
        return TRUE;
    output.monitor = monitor;
    output.area = info.rcWork;
    return FALSE;
}

static bool owned(HWND window, POINT fixed, HMONITOR monitor)
{
    POINT current = {};
    RECT client;
    if (!IsWindowVisible(window) || IsIconic(window) ||
        MonitorFromWindow(window, MONITOR_DEFAULTTONULL) != monitor ||
        !ClientToScreen(window, &current) || current.x != fixed.x || current.y != fixed.y ||
        !GetClientRect(window, &client) || !EqualRect(&client, &full)) return false;
    for (LONG y = 0; y < edge; ++y)
        for (LONG x = 0; x < edge; ++x)
            if (WindowFromPoint({fixed.x + x, fixed.y + y}) != window) return false;
    return true;
}

enum Capture { exact, mismatch, unavailable };

static Capture capture(HWND window, POINT origin, HMONITOR monitor, const RECT &patch)
{
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = edge;
    info.bmiHeader.biHeight = -edge;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    HDC memory = screen ? CreateCompatibleDC(screen) : nullptr;
    void *bits = nullptr;
    HBITMAP bitmap = memory ? CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    HGDIOBJ old = bitmap ? SelectObject(memory, bitmap) : nullptr;
    Capture status = unavailable;
    const char *reason = "gdi_setup";
    if (old && old != HGDI_ERROR) {
        Image previous, image;
        unsigned stable = 0;
        for (unsigned attempt = 1; attempt <= 40; ++attempt) {
            pump_messages();
            reason = "owner_or_geometry";
            if (!owned(window, origin, monitor)) break;
            reason = "screen_copy";
            if (!BitBlt(memory, 0, 0, edge, edge, screen, origin.x, origin.y, SRCCOPY | CAPTUREBLT) ||
                !GdiFlush()) break;
            reason = "owner_or_geometry";
            if (!owned(window, origin, monitor)) break;
            memcpy(image.data(), bits, sizeof(image));
            for (auto &pixel : image) pixel[3] = 0;
            stable = stable && image == previous ? stable + 1 : 1;
            previous = image;
            const auto result = compare(image, patch);
            if (stable >= 2 && (result.first_x < 0 || attempt == 40)) {
                const unsigned count = (patch.right - patch.left) * (patch.bottom - patch.top);
                status = result.first_x < 0 ? exact : mismatch;
                printf("desktop=%s inside=%u/%u outside=%u/%u stable=%u attempt=%u origin=(%ld,%ld)\n",
                    status == exact ? "exact" : "mismatch", result.inside, count, result.outside,
                    static_cast<unsigned>(edge * edge) - count, stable, attempt, origin.x, origin.y);
                if (status == mismatch) {
                    const auto actual = image[result.first_y * edge + result.first_x];
                    const auto expected = expected_pixel(patch, result.first_x, result.first_y);
                    printf("first_mismatch=(%ld,%ld) actual_bgr=(%u,%u,%u) expected_bgr=(%u,%u,%u)\n",
                        result.first_x, result.first_y, actual[0], actual[1], actual[2],
                        expected[0], expected[1], expected[2]);
                }
                break;
            }
            reason = "unstable_rgb";
            if (attempt < 40) Sleep(50);
        }
        SelectObject(memory, old);
    }
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
    if (screen) ReleaseDC(nullptr, screen);
    if (status == unavailable) printf("desktop=incomplete reason=%s\n", reason);
    return status;
}

static bool write_update(IDXGISurface *surface, POINT origin, const RECT &logical,
    ID3D11Device *device, ID3D11DeviceContext *context, ID3D11Texture2D *source)
{
    DXGI_SURFACE_DESC view = {};
    ComPtr<IUnknown> surface_id, resource_id, device_id, owner_id;
    if (!check("surface.GetDesc", surface->GetDesc(&view)) ||
        !check("surface.QI(IUnknown)", surface->QueryInterface(IID_PPV_ARGS(&surface_id))))
        return false;
    printf("surface_iunknown=%p width=%u height=%u format=%u samples=%u quality=%u\n",
        static_cast<void *>(surface_id.Get()), view.Width, view.Height, view.Format,
        view.SampleDesc.Count, view.SampleDesc.Quality);

    ComPtr<IDXGISurface2> surface2;
    ComPtr<ID3D11Texture2D> texture;
    UINT subresource = 0;
    const HRESULT query = surface->QueryInterface(IID_PPV_ARGS(&surface2));
    check("surface.QI(IDXGISurface2)", query);
    if (SUCCEEDED(query)) {
        if (!check("surface2.GetResource", surface2->GetResource(IID_PPV_ARGS(&texture), &subresource)))
            return false;
    } else if (query != E_NOINTERFACE ||
        !check("surface.QI(ID3D11Texture2D)", surface->QueryInterface(IID_PPV_ARGS(&texture)))) {
        return false;
    }
    ComPtr<ID3D11Device> owner;
    texture->GetDevice(&owner);
    if (!check("resource.QI(IUnknown)", texture.As(&resource_id)) ||
        !check("owner.QI(IUnknown)", owner.As(&owner_id)) ||
        !check("device.QI(IUnknown)", device->QueryInterface(IID_PPV_ARGS(&device_id))))
        return false;
    D3D11_TEXTURE2D_DESC desc = {};
    texture->GetDesc(&desc);
    printf("resource_iunknown=%p owner_iunknown=%p same_device=%u subresource=%u width=%u "
           "height=%u mips=%u array=%u format=%u samples=%u quality=%u usage=%u bind=0x%x "
           "cpu=0x%x misc=0x%x identity_scope=transaction\n",
        static_cast<void *>(resource_id.Get()), static_cast<void *>(owner_id.Get()),
        owner_id.Get() == device_id.Get(), subresource, desc.Width, desc.Height,
        desc.MipLevels, desc.ArraySize, desc.Format, desc.SampleDesc.Count,
        desc.SampleDesc.Quality, desc.Usage, desc.BindFlags, desc.CPUAccessFlags, desc.MiscFlags);

    if (owner_id.Get() != device_id.Get() || !desc.MipLevels || desc.MipLevels > 32 ||
        subresource / desc.MipLevels >= desc.ArraySize ||
        (!surface2 && (desc.MipLevels != 1 || desc.ArraySize != 1 ||
                        surface_id.Get() != resource_id.Get()))) {
        puts("write=incomplete reason=resource_identity_or_subresource");
        return false;
    }
    const UINT mip = subresource % desc.MipLevels;
    const UINT mip_width = (desc.Width >> mip) ? (desc.Width >> mip) : 1;
    const UINT mip_height = (desc.Height >> mip) ? (desc.Height >> mip) : 1;
    const UINT width = logical.right - logical.left, height = logical.bottom - logical.top;
    D3D11_BOX destination;
    if (view.Format != format || desc.Format != format || view.SampleDesc.Count != 1 ||
        desc.SampleDesc.Count != 1 || view.SampleDesc.Quality || desc.SampleDesc.Quality ||
        desc.Usage != D3D11_USAGE_DEFAULT || view.Width != mip_width || view.Height != mip_height ||
        !update_box(origin, width, height, view.Width, view.Height, destination)) {
        puts("write=incomplete reason=incompatible_view_or_update_bounds");
        return false;
    }
    const D3D11_BOX source_box = {0, 0, 0, width, height, 1};
    printf("copy src_subresource=0 src_box=[0,0,%u,%u] dst_subresource=%u dst_box=[%u,%u,%u,%u]\n",
        width, height, subresource, destination.left, destination.top, destination.right,
        destination.bottom);
    context->CopySubresourceRegion(texture.Get(), subresource, destination.left, destination.top,
        0, source, 0, &source_box);
    return check("device.GetDeviceRemovedReason.after_copy", device->GetDeviceRemovedReason());
}

struct OffsetEvidence {
    bool different_logical = false;
    bool different_zero = false;
};

static bool transaction(IDCompositionSurface *surface, IDCompositionDevice *composition,
    ID3D11Device *device, ID3D11DeviceContext *context, const RECT *patch, OffsetEvidence &evidence)
{
    const RECT &logical = patch ? *patch : full;
    const UINT width = logical.right - logical.left, height = logical.bottom - logical.top;
    std::vector<Pixel> pixels(width * height);
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x)
            pixels[y * width + x] = {static_cast<BYTE>(x), static_cast<BYTE>(y),
                static_cast<BYTE>(patch ? 224 : 16), 255};
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    const D3D11_SUBRESOURCE_DATA data = {pixels.data(), static_cast<UINT>(width * sizeof(Pixel)), 0};
    ComPtr<ID3D11Texture2D> source;
    if (!check("device.CreateTexture2D.upload", device->CreateTexture2D(&desc, &data, &source)))
        return false;

    printf("update=%s logical=[%ld,%ld,%ld,%ld]\n", patch ? "patch" : "seed",
        logical.left, logical.top, logical.right, logical.bottom);
    POINT origin = {};
    ComPtr<IDXGISurface> update;
    if (!check("surface.BeginDraw", surface->BeginDraw(patch, IID_PPV_ARGS(&update), &origin)))
        return false;
    printf("returned_origin=(%ld,%ld)\n", origin.x, origin.y);
    const bool wrote = update && write_update(update.Get(), origin, logical, device, context, source.Get());
    // BeginDraw grants a write-only update. Even a boxed staging copy would
    // read the returned surface. Resource QI grants no additional access.
    puts("producer_readback=incomplete reason=begindraw_surface_write_only");
    update.Reset();
    const bool ended = check("surface.EndDraw", surface->EndDraw());
    if (!wrote || !ended) return false;
    if (patch) {
        const bool different_logical = origin.x != logical.left || origin.y != logical.top;
        const bool different_zero = origin.x || origin.y;
        printf("offset_distinguishes_logical=%u offset_distinguishes_zero=%u\n",
            different_logical, different_zero);
        evidence.different_logical |= different_logical;
        evidence.different_zero |= different_zero;
    }
    return check("composition.Commit", composition->Commit()) &&
        check("composition.WaitForCommitCompletion", composition->WaitForCommitCompletion()) &&
        check("DwmFlush", DwmFlush()) &&
        check("device.GetDeviceRemovedReason.after_commit", device->GetDeviceRemovedReason());
}

static void module_path(const wchar_t *name)
{
    wchar_t path[MAX_PATH] = {};
    const HMODULE module = GetModuleHandleW(name);
    const DWORD length = module ? GetModuleFileNameW(module, path, MAX_PATH) : 0;
    printf("module=%ls path=%ls\n", name, length && length < MAX_PATH ? path : L"<unavailable>");
}

static int run(bool warp, bool factory_only, const char *display)
{
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    if (!factory_only) {
        if (!check("CreateDXGIFactory1", CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return 10;
        if (warp) {
            if (!check("factory.EnumWarpAdapter", factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))))
                return 10;
        } else {
            for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
                DXGI_ADAPTER_DESC desc = {};
                if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10de &&
                    desc.DeviceId == 0x26b1) break;
                adapter.Reset();
            }
        }
        if (!adapter) {
            puts("adapter=incomplete reason=requested_adapter_missing");
            return 10;
        }
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    const auto driver = warp ? D3D_DRIVER_TYPE_WARP :
        factory_only ? D3D_DRIVER_TYPE_HARDWARE : D3D_DRIVER_TYPE_UNKNOWN;
    if (!check("D3D11CreateDevice", D3D11CreateDevice(warp ? nullptr : adapter.Get(),
            driver, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
            &device, nullptr, &context))) return 10;
    ComPtr<IDXGIDevice> dxgi;
    if (!check("device.QI(IDXGIDevice)", device.As(&dxgi))) return 10;
    if (factory_only && !check("device.GetAdapter", dxgi->GetAdapter(&adapter))) return 10;
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 10;
    module_path(L"d3d11.dll");
    module_path(L"dxgi.dll");
    module_path(L"dcomp.dll");
    module_path(L"dwmapi.dll");

    ComPtr<IDCompositionDevice> composition;
    const HRESULT created = DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&composition));
    check("DCompositionCreateDevice", created);
    printf("composition_device=%p\n", static_cast<void *>(composition.Get()));
    if (FAILED(created) || !composition) return 10;
    if (factory_only) {
        puts("factory_gate=available desktop=incomplete reason=factory_only");
        return 0;
    }

    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) || !session ||
        session != WTSGetActiveConsoleSessionId() || !SetProcessDPIAware()) {
        puts("window=incomplete reason=active_console_or_dpi_awareness");
        return 10;
    }
    Output output = {display};
    EnumDisplayMonitors(nullptr, nullptr, select_monitor, reinterpret_cast<LPARAM>(&output));
    if (!output.monitor || output.area.right - output.area.left < edge ||
        output.area.bottom - output.area.top < edge) {
        printf("window=incomplete reason=display_unavailable_or_too_small display=%s\n", display);
        return 10;
    }
    if (!warp) {
        bool attached = false;
        ComPtr<IDXGIOutput> candidate;
        for (UINT index = 0; adapter->EnumOutputs(index, &candidate) == S_OK; ++index) {
            DXGI_OUTPUT_DESC desc = {};
            if (SUCCEEDED(candidate->GetDesc(&desc))) {
                const bool selected = desc.Monitor == output.monitor;
                printf("adapter_output=%ls attached=%u selected=%u\n", desc.DeviceName,
                    desc.AttachedToDesktop, selected);
                attached |= selected && desc.AttachedToDesktop;
            }
            candidate.Reset();
        }
        if (!attached) {
            puts("window=incomplete reason=display_not_attached_to_requested_adapter");
            return 10;
        }
    }
    const POINT origin = {
        output.area.left + (output.area.right - output.area.left - edge) / 2,
        output.area.top + (output.area.bottom - output.area.top - edge) / 2};
    printf("display=%s session=%lu client=%ldx%ld origin=(%ld,%ld)\n",
        display, session, edge, edge, origin.x, origin.y);
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE |
        WS_EX_NOREDIRECTIONBITMAP, L"STATIC", L"DirectComposition surface update test",
        WS_POPUP | SS_NOTIFY, origin.x, origin.y, edge, edge, nullptr, nullptr,
        GetModuleHandleW(nullptr), nullptr);
    if (!window) {
        printf("window=incomplete reason=create_window error=%lu\n", GetLastError());
        return 10;
    }
    ShowWindow(window, SW_SHOWNOACTIVATE);
    pump_messages();

    const int result = [&] {
        ComPtr<IDCompositionTarget> target;
        ComPtr<IDCompositionVisual> visual;
        ComPtr<IDCompositionSurface> surface;
        if (!check("composition.CreateTargetForHwnd", composition->CreateTargetForHwnd(window, TRUE, &target)) ||
            !check("composition.CreateVisual", composition->CreateVisual(&visual)) ||
            !check("composition.CreateSurface", composition->CreateSurface(edge, edge, format,
                DXGI_ALPHA_MODE_PREMULTIPLIED, &surface)) ||
            !check("visual.SetContent", visual->SetContent(surface.Get())) ||
            !check("target.SetRoot", target->SetRoot(visual.Get()))) return 10;

        OffsetEvidence evidence;
        for (const RECT *patch : {&first_patch, &second_patch}) {
            if (!transaction(surface.Get(), composition.Get(), device.Get(), context.Get(), nullptr, evidence))
                return 11;
            const Capture seed = capture(window, origin, output.monitor, {});
            if (seed != exact) return seed == mismatch ? 20 : 12;
            if (!transaction(surface.Get(), composition.Get(), device.Get(), context.Get(), patch, evidence))
                return 11;
            const Capture partial = capture(window, origin, output.monitor, *patch);
            if (partial != exact) return partial == mismatch ? 21 : 12;
            if (evidence.different_logical && evidence.different_zero) return 0;
        }
        printf("offset_coverage=incomplete differs_logical=%u differs_zero=%u\n",
            evidence.different_logical, evidence.different_zero);
        return 13;
    }();
    if (!DestroyWindow(window)) {
        printf("window_cleanup=incomplete error=%lu\n", GetLastError());
        return result ? result : 12;
    }
    return result;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc == 2 && !strcmp(argv[1], "--self-test")) return self_test();
    const bool factory_only = argc == 3 && !strcmp(argv[2], "--factory-only");
    if (argc != 3 || (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp"))) {
        fprintf(stderr, "Usage: %s <hardware|warp> <display-device|--factory-only> | --self-test\n", argv[0]);
        return 2;
    }
    printf("backend=%s mode=%s\n", argv[1], factory_only ? "factory_only" : "native_surface_update");
    const int code = run(!strcmp(argv[1], "warp"), factory_only, argv[2]);
    const char *status = "incomplete";
    if (!code) status = factory_only ? "factory_available" : "desktop_exact_offsets_distinguished";
    if (code == 20) status = "seed_desktop_mismatch";
    if (code == 21) status = "partial_desktop_mismatch";
    printf("result=%s exit=%d producer_readback=incomplete\n", status, code);
    return code;
}
