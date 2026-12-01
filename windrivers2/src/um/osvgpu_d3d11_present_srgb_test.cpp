#include <windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"
#include "osvgpu_test_phase_log.hpp"

using Microsoft::WRL::ComPtr;

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return hr == S_OK;
}

#define PHASE_CALL(frame, phase, call, status) do { \
    if (!phases.record(frame, phase, "begin")) return false; \
    status = (call); \
    if (!phases.record(frame, phase, "end", status)) return false; \
} while (0)

#define CHECK_PHASE(frame, phase, call) do { \
    HRESULT phase_status; \
    PHASE_CALL(frame, phase, call, phase_status); \
    if (!phases.record(frame, phase "_report", "begin")) return false; \
    const bool reported = check(#call, phase_status); \
    if (!phases.record(frame, phase "_report", "end", phase_status)) return false; \
    if (!reported) return false; \
} while (0)

#define CHECK(call) do { if (!check(#call, (call))) return false; } while (0)

struct frame {
    FLOAT linear[4];
    int expected[3];
};

static constexpr frame srgb_frames[] = {
    {{0.25f, 0.5f, 0.75f, 1.f}, {137, 188, 225}},
    {{0.75f, 0.25f, 0.5f, 1.f}, {225, 137, 188}},
};

// Keep the same byte-normalized inputs across all UNORM presentation modes.
static constexpr frame unorm_frames[] = {
    {{64.f / 255.f, 128.f / 255.f, 191.f / 255.f, 1.f}, {64, 128, 191}},
    {{191.f / 255.f, 64.f / 255.f, 128.f / 255.f, 1.f}, {191, 64, 128}},
};

static constexpr int default_size = 192;

// --no-capture presents without reading the screen. A GDI screen capture can
// itself make the compositor read window surfaces back, which would hide
// whether ordinary composition copies them. Pixels are then not checked.
static bool skip_capture = false;
// --no-wait, with --no-capture only: leaves out the 50 ms sleep after each
// frame; each frame still calls Present and DwmFlush. It
// also prints the time at the first frame, every 60th and the last one, so that
// the frames inside another program's counter window can be counted (#355).
static bool skip_wait = false;

// UTC in milliseconds since 1601, as .NET's DateTime.ToFileTimeUtc / 10000.
static void mark_frame(unsigned number)
{
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const unsigned long long ticks =
        (static_cast<unsigned long long>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    printf("FrameMark Frame=%u FileTimeMs=%llu\n", number, ticks / 10000);
    fflush(stdout);
}

static void pump_messages()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static bool pixel_matches(const BYTE *pixel, const frame &test, int tolerance)
{
    return abs(pixel[2] - test.expected[0]) <= tolerance &&
        abs(pixel[1] - test.expected[1]) <= tolerance &&
        abs(pixel[0] - test.expected[2]) <= tolerance;
}

static unsigned count_client_matches(const BYTE *client, int stride, int client_width,
    int client_height, const frame &test, int tolerance)
{
    unsigned count = 0;
    for (int y = 0; y < client_height; ++y) {
        const BYTE *pixel = client + static_cast<size_t>(y) * stride * 4;
        for (int x = 0; x < client_width; ++x, pixel += 4)
            count += pixel_matches(pixel, test, tolerance);
    }
    return count;
}

static bool capture(HWND window, int client_width, int client_height, const frame &test,
    const char *path, bool check_full_client)
{
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    POINT origin = {};
    if (!ClientToScreen(window, &origin) || origin.x < left || origin.y < top ||
        origin.x + client_width > left + width || origin.y + client_height > top + height)
        return false;

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC memory = CreateCompatibleDC(screen);
    void *bits = nullptr;
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = memory && bitmap ? SelectObject(memory, bitmap) : nullptr;
    bool saved = false;
    bool matches = false;
    bool captured = false;
    bool owns_samples = false;
    if (old && old != HGDI_ERROR) {
        const auto *pixels = static_cast<const BYTE *>(bits);
        const size_t client_offset = static_cast<size_t>(origin.y - top) * width + origin.x - left;
        const BYTE *client = pixels + client_offset * 4;
        const unsigned client_pixels = static_cast<unsigned>(client_width * client_height);
        const LONG low = client_width / 4, high = 3 * client_width / 4;
        const LONG upper = client_height / 4, lower = 3 * client_height / 4;
        const POINT samples[] = {{low, upper}, {high, upper},
                                 {client_width / 2, client_height / 2},
                                 {low, lower}, {high, lower}};
        for (unsigned attempt = 0; attempt < 40; ++attempt) {
            pump_messages();
            captured = BitBlt(memory, 0, 0, width, height, screen, left, top,
                SRCCOPY | CAPTUREBLT) && GdiFlush();
            if (!captured) break;
            matches = true;
            owns_samples = true;
            for (const auto &sample : samples) {
                const POINT point = {origin.x + sample.x, origin.y + sample.y};
                owns_samples &= WindowFromPoint(point) == window;
                const size_t row = static_cast<size_t>(point.y - top) * width;
                const BYTE *p = pixels + (row + (point.x - left)) * 4;
                matches &= pixel_matches(p, test, 1);
            }
            if (matches && owns_samples && check_full_client)
                matches = count_client_matches(client, width, client_width, client_height,
                    test, 1) == client_pixels;
            if (matches && owns_samples) break;
            Sleep(50);
        }
        BITMAPFILEHEADER header = {};
        header.bfType = 0x4d42;
        header.bfOffBits = sizeof(header) + sizeof(info.bmiHeader);
        const size_t bytes = static_cast<size_t>(width) * height * 4;
        header.bfSize = header.bfOffBits + bytes;
        if (FILE *file = captured && path ? fopen(path, "wb") : nullptr) {
            saved = fwrite(&header, sizeof(header), 1, file) == 1 &&
                fwrite(&info.bmiHeader, sizeof(info.bmiHeader), 1, file) == 1 &&
                fwrite(bits, bytes, 1, file) == 1;
            saved = fclose(file) == 0 && saved;
        }
        printf("Desktop=%dx%d%+d%+d Expected=%d,%d,%d Saved=%u Match=%u OwnsSamples=%u File=%s\n",
            width, height, left, top, test.expected[0], test.expected[1], test.expected[2],
            saved, captured && matches && owns_samples, owns_samples, path ? path : "(none)");
        if (!captured) fprintf(stderr, "Desktop capture failed\n");
        else if (!owns_samples) fprintf(stderr, "Probe window does not own all sample points\n");
        if (captured && owns_samples)
            printf("DesktopExactClientPixels=%u/%u\n",
                count_client_matches(client, width, client_width, client_height, test, 0),
                client_pixels);
        for (const auto &sample : samples) {
            if (!captured) break;
            const long x = origin.x + sample.x;
            const long y = origin.y + sample.y;
            const size_t row = static_cast<size_t>(y - top) * width;
            const BYTE *p = pixels + (row + (x - left)) * 4;
            printf("DesktopPixel(%ld,%ld)=%u,%u,%u\n", x, y, p[2], p[1], p[0]);
        }
        SelectObject(memory, old);
    }
    if (bitmap) DeleteObject(bitmap);
    if (memory) DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return captured && (!path || saved) && matches && owns_samples;
}

// Optional diagnostic. Mapping waits for the copy, so keep this out of
// the ordinary presentation path where it could mask an ordering problem.
static bool read_back(ID3D11DeviceContext *context, ID3D11Texture2D *buffer,
    ID3D11Texture2D *staging, int width, int height, const frame &test, bool bgra, bool exact)
{
    context->CopyResource(staging, buffer);
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK(context->Map(staging, 0, D3D11_MAP_READ, 0, &map));
    const BYTE *p = static_cast<const BYTE *>(map.pData) + height / 2 * map.RowPitch + width / 2 * 4;
    const int rgba[] = {p[bgra ? 2 : 0], p[1], p[bgra ? 0 : 2], p[3]};
    printf("BackBufferRGBA=%d,%d,%d,%d\n", rgba[0], rgba[1], rgba[2], rgba[3]);
    unsigned matches = 0;
    if (exact) {
        for (int y = 0; y < height; ++y) {
            const auto *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
            for (int x = 0; x < width; ++x) {
                const BYTE *pixel = row + x * 4;
                matches += pixel[bgra ? 2 : 0] == test.expected[0] &&
                    pixel[1] == test.expected[1] &&
                    pixel[bgra ? 0 : 2] == test.expected[2] && pixel[3] == 255;
            }
        }
        printf("ExactBackBufferPixels=%u/%d\n", matches, width * height);
    }
    context->Unmap(staging, 0);
    if (exact) return matches == static_cast<unsigned>(width * height);
    return abs(rgba[0] - test.expected[0]) <= 1 && abs(rgba[1] - test.expected[1]) <= 1 &&
        abs(rgba[2] - test.expected[2]) <= 1 && rgba[3] == 255;
}

// Let the launcher enable tracing after initialization and the first clear.
static bool wait_for_trace(const char *gate)
{
    char ready[MAX_PATH];
    int length = snprintf(ready, sizeof(ready), "%s.ready", gate);
    if (length < 0 || static_cast<size_t>(length) >= sizeof(ready)) return false;
    HANDLE file = CreateFileA(ready, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
        CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    CloseHandle(file);
    const ULONGLONG deadline = GetTickCount64() + 8000;
    do {
        if (GetFileAttributesA(gate) != INVALID_FILE_ATTRIBUTES) return true;
        pump_messages();
        Sleep(20);
    } while (GetTickCount64() < deadline);
    fprintf(stderr, "Timed out waiting for trace gate %s\n", gate);
    return false;
}

// This optional query observes immediate-context work through End. It does
// not identify the scheduler fence for Present or the compositor.
static HRESULT wait_for_event(ID3D11DeviceContext *context, ID3D11Query *event)
{
    context->End(event);
    context->Flush();
    const ULONGLONG deadline = GetTickCount64() + 5000;
    do {
        BOOL complete = FALSE;
        const HRESULT status = context->GetData(event, &complete, sizeof(complete),
            D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (status != S_FALSE) return status == S_OK && !complete ? E_FAIL : status;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
}

static bool run(HWND window, bool warp, bool bgra, bool srgb, const char *mode, const char *prefix,
    bool readback, bool flush, UINT sync_interval, const char *gate, unsigned frame_count,
    osvgpu_test_phase_log &phases, bool event_query)
{
    ComPtr<IDXGIFactory2> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    if (warp) {
        ComPtr<IDXGIFactory4> factory4;
        CHECK(factory.As(&factory4));
        CHECK(factory4->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else {
        for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(adapter->GetDesc(&desc)) &&
                desc.VendorId == 0x10de && desc.DeviceId == 0x26b1)
                break;
            adapter.Reset();
        }
    }
    if (!adapter) {
        fprintf(stderr, "Requested adapter missing\n");
        return false;
    }

    for (UINT index = 0;; ++index) {
        ComPtr<IDXGIOutput> output;
        if (adapter->EnumOutputs(index, &output) != S_OK) break;
        DXGI_OUTPUT_DESC output_desc = {};
        if (output->GetDesc(&output_desc) == S_OK)
            printf("AdapterOutput=%ls Attached=%u WindowMonitor=%u\n",
                output_desc.DeviceName, output_desc.AttachedToDesktop,
                output_desc.Monitor == MonitorFromWindow(window, MONITOR_DEFAULTTONULL));
        // Which presentations the system says it can scan out without composing.
        ComPtr<IDXGIOutput6> output6;
        if (SUCCEEDED(output.As(&output6))) {
            UINT support = 0;
            const HRESULT queried = output6->CheckHardwareCompositionSupport(&support);
            printf("HardwareCompositionSupport=0x%x status=0x%08lx\n", support,
                static_cast<unsigned long>(queried));
        }
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    CHECK_PHASE(0, "device_create", D3D11CreateDevice(warp ? nullptr : adapter.Get(),
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION,
        &device, nullptr, &context));
    if (!phases.record(0, "device_create_result", "begin")) return false;
    const bool created_identity = osvgpu_test_adapter_identity(device.Get(), adapter.Get(), true, &phases);
    if (!phases.record(0, "device_create_result", "end", created_identity ? S_OK : E_FAIL)) return false;
    if (!created_identity) return false;
    // Reported for software that needs more than feature level 10_1.
    D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};
    const HRESULT options_status = device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS,
        &options, sizeof(options));
    const D3D_FEATURE_LEVEL eleven = D3D_FEATURE_LEVEL_11_0;
    const HRESULT eleven_status = D3D11CreateDevice(warp ? nullptr : adapter.Get(),
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &eleven, 1,
        D3D11_SDK_VERSION, nullptr, nullptr, nullptr);
    printf("D3D11Options status=0x%08lx ConstantBufferOffsetting=%d ConstantBufferPartialUpdate=%d "
        "FeatureLevel11_0Create=0x%08lx\n", static_cast<unsigned long>(options_status),
        options.ConstantBufferOffsetting, options.ConstantBufferPartialUpdate,
        static_cast<unsigned long>(eleven_status));

    const bool composition = !strcmp(mode, "composition");
    const bool discard = !strcmp(mode, "hwnd-discard");
    const bool blit_sequential = !strcmp(mode, "hwnd-blit-sequential");
    // Both cover the whole monitor: a borderless window, which the system may
    // promote to direct flip, and DXGI exclusive fullscreen.
    const bool fullscreen = !strcmp(mode, "fullscreen");
    const bool covering = fullscreen || !strcmp(mode, "hwnd-covering");
    const bool flip_discard = !strcmp(mode, "hwnd-flip-discard") || covering;
    RECT client = {};
    if (!GetClientRect(window, &client)) return false;
    const int client_width = client.right, client_height = client.bottom;
    DXGI_SWAP_CHAIN_DESC1 desc = {};
    desc.Width = client_width;
    desc.Height = client_height;
    desc.Format = bgra ? DXGI_FORMAT_B8G8R8A8_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = discard || blit_sequential ? 1 : 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = discard ? DXGI_SWAP_EFFECT_DISCARD :
        blit_sequential ? DXGI_SWAP_EFFECT_SEQUENTIAL :
        flip_discard ? DXGI_SWAP_EFFECT_FLIP_DISCARD : DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = composition ? DXGI_ALPHA_MODE_PREMULTIPLIED : DXGI_ALPHA_MODE_IGNORE;
    ComPtr<IDXGISwapChain1> chain;
    ComPtr<IDCompositionDevice> compositor;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    if (composition) {
        CHECK_PHASE(0, "swap_chain_create",
            factory->CreateSwapChainForComposition(device.Get(), &desc, nullptr, &chain));
        CHECK(DCompositionCreateDevice(nullptr, IID_PPV_ARGS(&compositor)));
        CHECK(compositor->CreateTargetForHwnd(window, TRUE, &target));
        CHECK(compositor->CreateVisual(&visual));
        CHECK(visual->SetContent(chain.Get()));
        CHECK(target->SetRoot(visual.Get()));
        CHECK(compositor->Commit());
        CHECK(compositor->WaitForCommitCompletion());
    } else {
        CHECK_PHASE(0, "swap_chain_create",
            factory->CreateSwapChainForHwnd(device.Get(), window, &desc, nullptr, nullptr, &chain));
        MONITORINFOEXW monitor = {};
        monitor.cbSize = sizeof(monitor);
        if (GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONULL), &monitor))
            printf("WindowDisplay=%ls Visible=%d Minimized=%d\n",
                monitor.szDevice, IsWindowVisible(window), IsIconic(window));
        ComPtr<IDXGIOutput> output;
        const HRESULT output_status = chain->GetContainingOutput(&output);
        if (check("GetContainingOutput", output_status)) {
            DXGI_OUTPUT_DESC output_desc = {};
            if (check("GetOutputDesc", output->GetDesc(&output_desc)))
                printf("SwapChainDisplay=%ls Attached=%d\n",
                    output_desc.DeviceName, output_desc.AttachedToDesktop);
        }
    }

    DXGI_SWAP_CHAIN_DESC1 actual = {};
    CHECK(chain->GetDesc1(&actual));
    printf("SwapEffect=%u BufferCount=%u Format=%u\n", static_cast<unsigned>(actual.SwapEffect),
        actual.BufferCount, static_cast<unsigned>(actual.Format));
    if (actual.SwapEffect != desc.SwapEffect || actual.BufferCount != desc.BufferCount)
        return false;

    // Leaves exclusive mode on every path; DXGI refuses to release the chain in it.
    struct exclusive_mode {
        IDXGISwapChain1 *chain = nullptr;
        ~exclusive_mode() { if (chain) chain->SetFullscreenState(FALSE, nullptr); }
    } exclusive;
    if (fullscreen) {
        ComPtr<IDXGIOutput> output;
        CHECK(chain->GetContainingOutput(&output));
        CHECK_PHASE(0, "set_fullscreen", chain->SetFullscreenState(TRUE, output.Get()));
        exclusive.chain = chain.Get();
        Sleep(1000);
        pump_messages();
        // A flip-model chain must resize its buffers after the transition.
        CHECK(chain->ResizeBuffers(0, client_width, client_height, DXGI_FORMAT_UNKNOWN, 0));
        BOOL is_fullscreen = FALSE;
        CHECK(chain->GetFullscreenState(&is_fullscreen, nullptr));
        printf("Fullscreen=%d\n", is_fullscreen);
        if (!is_fullscreen) return false;
    }

    // DXGI's own report of how each frame reached the screen: composed by the
    // compositor, or scanned out from the application's buffer.
    ComPtr<IDXGISwapChainMedia> media;
    if (!discard && !blit_sequential) chain.As(&media);
    unsigned presentation_modes[4] = {}, presentation_unknown = 0;

    ComPtr<ID3D11Texture2D> buffer;
    CHECK(chain->GetBuffer(0, IID_PPV_ARGS(&buffer)));
    D3D11_RENDER_TARGET_VIEW_DESC view = {};
    view.Format = !srgb ? desc.Format : bgra ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
    view.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(device->CreateRenderTargetView(buffer.Get(), &view, &rtv));

    ComPtr<ID3D11Texture2D> staging;
    if (readback) {
        D3D11_TEXTURE2D_DESC cpu = {};
        buffer->GetDesc(&cpu);
        cpu.Usage = D3D11_USAGE_STAGING;
        cpu.BindFlags = cpu.MiscFlags = 0;
        cpu.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        CHECK(device->CreateTexture2D(&cpu, nullptr, &staging));
    }

    ComPtr<ID3D11Query> event;
    if (event_query) {
        const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
        CHECK(device->CreateQuery(&query_desc, &event));
    }

    bool passed = true;
    ComPtr<IDXGISwapChain3> indexed_chain;
    if (!discard && !blit_sequential)
        check("Query IDXGISwapChain3", chain.As(&indexed_chain));
    const auto &frames = srgb ? srgb_frames : unorm_frames;
    const ULONGLONG loop_start = GetTickCount64();
    for (unsigned i = 0; i < frame_count; ++i) {
        const frame &expected = frames[i % (sizeof(frames) / sizeof(frames[0]))];
        const unsigned number = i + 1;
        HRESULT status;
        if (!phases.record(number, "clear", "begin")) return false;
        context->ClearRenderTargetView(rtv.Get(), expected.linear);
        if (!phases.record(number, "clear", "end")) return false;
        if (flush) {
            if (!phases.record(number, "context_flush", "begin")) return false;
            context->Flush();
            if (!phases.record(number, "context_flush", "end")) return false;
        }
        if (readback) {
            PHASE_CALL(number, "readback",
                read_back(context.Get(), buffer.Get(), staging.Get(), client_width, client_height,
                    expected, bgra, !srgb)
                    ? S_OK : E_FAIL, status);
            passed &= status == S_OK;
        }
        if (i == 0 && gate && !wait_for_trace(gate)) return false;
        if (indexed_chain)
            printf("Frame=%u BackBufferIndexBeforePresent=%u\n",
                i + 1, indexed_chain->GetCurrentBackBufferIndex());
        HRESULT present_status;
        PHASE_CALL(number, "present", chain->Present(sync_interval, 0), present_status);
        const bool presented = check("Present", present_status);
        PHASE_CALL(number, "device_status", device->GetDeviceRemovedReason(), status);
        const bool healthy = check("GetDeviceRemovedReason", status);
        if (!presented || !healthy) return false;
        if (event) {
            PHASE_CALL(number, "event_wait", wait_for_event(context.Get(), event.Get()), status);
            if (!check("GetData(event)", status)) return false;
        }
        if (indexed_chain)
            printf("Frame=%u BackBufferIndexAfterPresent=%u\n",
                i + 1, indexed_chain->GetCurrentBackBufferIndex());
        pump_messages();
        CHECK_PHASE(number, "dwm_flush", DwmFlush());
        if (media) {
            DXGI_FRAME_STATISTICS_MEDIA statistics = {};
            const HRESULT queried = media->GetFrameStatisticsMedia(&statistics);
            if (queried == S_OK && static_cast<unsigned>(statistics.CompositionMode) < 4)
                ++presentation_modes[statistics.CompositionMode];
            else
                ++presentation_unknown;
        }
        if (skip_wait && (number == 1 || number % 60 == 0 || number == frame_count))
            mark_frame(number);
        char path[MAX_PATH];
        if (i < 2) {
            const int written = snprintf(path, sizeof(path), "%s-%u.bmp", prefix, i + 1);
            if (written < 0 || static_cast<size_t>(written) >= sizeof(path)) return false;
        }
        if (skip_capture) {
            if (!skip_wait)
                Sleep(50);
            continue;
        }
        PHASE_CALL(number, "capture",
            capture(window, client_width, client_height, expected,
                i < 2 ? path : nullptr, frame_count > 2)
                ? S_OK : E_FAIL, status);
        passed &= status == S_OK;
        if (frame_count > 2 && !passed) {
            fprintf(stderr, "Soak failed at frame %u of %u\n", i + 1, frame_count);
            return false;
        }
    }
    if (media)
        printf("PresentationModes composed=%u overlay=%u none=%u composition_failure=%u unknown=%u\n",
            presentation_modes[DXGI_FRAME_PRESENTATION_MODE_COMPOSED],
            presentation_modes[DXGI_FRAME_PRESENTATION_MODE_OVERLAY],
            presentation_modes[DXGI_FRAME_PRESENTATION_MODE_NONE],
            presentation_modes[DXGI_FRAME_PRESENTATION_MODE_COMPOSITION_FAILURE],
            presentation_unknown);
    printf(skip_capture ? "FramesPresentedUnchecked=%u\n" : "FramesChecked=%u\n", frame_count);
    printf("FrameLoopMs=%llu NoWait=%d\n",
        static_cast<unsigned long long>(GetTickCount64() - loop_start), skip_wait ? 1 : 0);
    return passed;
}

struct monitor_selection {
    const char *name;
    RECT work_area;
    RECT monitor_area;
    bool found;
};

static BOOL CALLBACK select_monitor(HMONITOR monitor, HDC, LPRECT, LPARAM data)
{
    auto &selection = *reinterpret_cast<monitor_selection *>(data);
    MONITORINFOEXA info = {};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoA(monitor, &info) || _stricmp(info.szDevice, selection.name))
        return TRUE;
    selection.work_area = info.rcWork;
    selection.monitor_area = info.rcMonitor;
    selection.found = true;
    return FALSE;
}

static int probe(int argc, char **argv, osvgpu_test_phase_log &phases)
{
    skip_capture = argc >= 2 && !strcmp(argv[argc - 1], "--no-capture");
    if (skip_capture) --argc;
    skip_wait = argc >= 2 && !strcmp(argv[argc - 1], "--no-wait");
    if (skip_wait) --argc;
    if (skip_wait && !skip_capture) {
        fprintf(stderr, "--no-wait needs --no-capture after it\n");
        return 2;
    }
    const bool event_query = argc >= 2 && !strcmp(argv[argc - 1], "--event-query");
    if (event_query) --argc;
    const char *phase_path = nullptr;
    if (argc >= 3 && !strcmp(argv[argc - 2], "--phase-log")) {
        phase_path = argv[argc - 1];
        argc -= 2;
    }
    int size = default_size;
    unsigned frame_count = 2;
    if (argc >= 3 && !strcmp(argv[argc - 2], "--frames")) {
        char *end = nullptr;
        const long value = strtol(argv[argc - 1], &end, 10);
        if (*end || value < 2 || value > 3600) {
            fprintf(stderr, "--frames requires a count from 2 to 3600\n");
            return 2;
        }
        frame_count = static_cast<unsigned>(value);
        argc -= 2;
    }
    if (argc >= 3 && !strcmp(argv[argc - 2], "--size")) {
        char *end = nullptr;
        const long value = strtol(argv[argc - 1], &end, 10);
        if (*end || value < 16 || value > 2048) {
            fprintf(stderr, "--size requires a window edge from 16 to 2048 pixels\n");
            return 2;
        }
        size = static_cast<int>(value);
        argc -= 2;
    }
    const bool bgra = argc >= 3 && (!strcmp(argv[2], "bgra8") || !strcmp(argv[2], "bgra8-unorm"));
    const bool rgba = argc >= 3 && (!strcmp(argv[2], "rgba8") || !strcmp(argv[2], "rgba8-unorm"));
    const bool readback = argc >= 7 && !strcmp(argv[6], "readback");
    const bool flush = argc >= 7 && !strcmp(argv[6], "flush");
    const bool immediate = argc >= 7 && !strcmp(argv[6], "immediate");
    if ((argc < 5 || argc > 8) || (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp")) ||
        (!bgra && !rgba) ||
        (strcmp(argv[3], "hwnd") && strcmp(argv[3], "composition") &&
         strcmp(argv[3], "hwnd-discard") && strcmp(argv[3], "hwnd-blit-sequential") &&
         strcmp(argv[3], "hwnd-flip-discard") && strcmp(argv[3], "hwnd-covering") &&
         strcmp(argv[3], "fullscreen")) ||
        (argc >= 7 && !readback && !flush && !immediate) || (argc == 8 && !readback)) {
        fprintf(stderr, "Usage: %s <hardware|warp> <bgra8|rgba8|bgra8-unorm|rgba8-unorm> "
            "<hwnd|composition|hwnd-discard|hwnd-blit-sequential|hwnd-flip-discard|hwnd-covering|fullscreen> <capture-prefix> "
            "[display-device [immediate|flush|readback [trace-gate]]] [--size pixels] [--frames count] [--phase-log new-file] [--event-query] [--no-wait] [--no-capture]\n",
            argv[0]);
        return 2;
    }

    if (!phases.open(phase_path) || !phases.record(0, "run", "begin")) return 1;
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session) ||
        session == 0 || session != WTSGetActiveConsoleSessionId()) {
        fprintf(stderr, "The active console session is required\n");
        return 2;
    }
    printf("Backend=%s Family=%s Mode=%s Session=%lu\n", argv[1], argv[2], argv[3], session);
    const UINT sync_interval = immediate ? 0 : 1;
    printf("PrePresent=%s SyncInterval=%u\n", readback ? "readback" : flush ? "flush" : "none",
        sync_interval);
    if (!SetProcessDPIAware()) return 1;
    RECT area = {}, monitor_area = {};
    if (argc >= 6) {
        monitor_selection selection = {argv[5], {}, {}, false};
        EnumDisplayMonitors(nullptr, nullptr, select_monitor, reinterpret_cast<LPARAM>(&selection));
        if (!selection.found) {
            fprintf(stderr, "Display device unavailable: %s\n", argv[5]);
            return 1;
        }
        area = selection.work_area;
        monitor_area = selection.monitor_area;
    } else if (!SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0)) {
        return 1;
    } else {
        SetRect(&monitor_area, 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    }
    if (area.right - area.left < size || area.bottom - area.top < size) return 1;
    const bool whole_monitor = !strcmp(argv[3], "hwnd-covering") || !strcmp(argv[3], "fullscreen");
    const int window_width = whole_monitor ? monitor_area.right - monitor_area.left : size;
    const int window_height = whole_monitor ? monitor_area.bottom - monitor_area.top : size;
    const int window_x = whole_monitor ? monitor_area.left :
        area.left + (area.right - area.left - size) / 2;
    const int window_y = whole_monitor ? monitor_area.top :
        area.top + (area.bottom - area.top - size) / 2;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"STATIC", L"DXGI presentation test", WS_POPUP | SS_NOTIFY, window_x, window_y,
        window_width, window_height, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!window) return 1;
    ShowWindow(window, SW_SHOWNOACTIVATE);
    pump_messages();
    const bool srgb = !strcmp(argv[2], "bgra8") || !strcmp(argv[2], "rgba8");
    printf("ClientSize=%dx%d\n", window_width, window_height);
    const bool ok = run(window, !strcmp(argv[1], "warp"), bgra, srgb,
        argv[3], argv[4], readback, flush, sync_interval, argc == 8 ? argv[7] : nullptr,
        frame_count, phases, event_query);
    if (!phases.record(0, "window_destroy", "begin")) {
        DestroyWindow(window);
        return 1;
    }
    const BOOL destroyed = DestroyWindow(window);
    if (!phases.record(0, "window_destroy", "end", destroyed ? S_OK : E_FAIL)) return 1;
    const bool passed = ok && destroyed;
    if (!phases.record(0, "run", "end", passed ? S_OK : E_FAIL)) return 1;
    return passed ? 0 : 1;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    osvgpu_test_phase_log phases;
    const int code = probe(argc, argv, phases);
    // The caller must also observe process exit 0. A terminal record is
    // written before the actual process exit and cannot prove it occurred.
    return phases.record(0, "exit", "intent", static_cast<HRESULT>(code)) ? code : 1;
}
