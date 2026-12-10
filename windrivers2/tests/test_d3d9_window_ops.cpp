// SPDX-License-Identifier: MIT
// D3D9 windowed device operations, one per run so that a crash in one does not
// hide the others: drawing and Present, Reset with a resize, an additional swap
// chain, two back buffers, a present interval, a stretched Present, queries and
// D3D9Ex. What a window shows is read back from the screen. Run as the
// logged-on user.
//
// Usage: test_d3d9_window_ops <step>
// Steps: draw reset swapchain backbuffers interval stretch stretchmap query
// event occlusion timestamp ex flipex flipex-argb ex-alpha flipex-alpha
// present-stats
// present-stats accepts --capture-reference FILE or --compare-reference FILE.
// Exit 0: every call and screen check succeeded. 1: something failed. 2: no
// adapter or device.
#include "d3d9_probe.hpp"
#include "d3d9_reference.h"

#include <windows.h>
#include <d3d9.h>
#include <cstdio>
#include <cstring>

static unsigned failures;
static UINT ordinal;
static enum probe_adapter adapter_kind;
static POINT desktop; // the adapter's monitor origin
static d3d9_reference::Session reference;
static constexpr DWORD stats_schema = 2;
static constexpr DWORD stats_values = 12 * (1 + 3 * 4);
static bool reference_unavailable;


static bool call(const char *what, HRESULT status)
{
    printf("%s=0x%08lx\n", what, static_cast<unsigned long>(status));
    fflush(stdout);
    if (FAILED(status)) ++failures;
    return SUCCEEDED(status);
}

static void pump(DWORD milliseconds)
{
    const DWORD begin = GetTickCount();
    do {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
            DispatchMessageW(&message);
        Sleep(10);
    } while (GetTickCount() - begin < milliseconds);
}

static HWND make_window(int x, int y, int width, int height)
{
    WNDCLASSW cls = {};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsvgpuD3D9Window";
    RegisterClassW(&cls);
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"d3d9",
        WS_POPUP | WS_VISIBLE, desktop.x + x, desktop.y + y, width, height,
        nullptr, nullptr, cls.hInstance, nullptr);
    pump(800);
    return window;
}

// Every pixel of this part of the window's client area must be rgb on screen.
static void shows(const char *what, HWND window, const RECT &part, DWORD rgb)
{
    const int width = part.right - part.left, height = part.bottom - part.top;
    POINT origin = {part.left, part.top};
    ClientToScreen(window, &origin);
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    unsigned wrong = width * height;
    DWORD first = 0;
    if (bitmap) {
        HGDIOBJ old = SelectObject(memory, bitmap);
        if (BitBlt(memory, 0, 0, width, height, screen, origin.x, origin.y,
                   SRCCOPY | CAPTUREBLT)) {
            GdiFlush();
            const DWORD *pixels = static_cast<const DWORD *>(bits);
            first = pixels[0] & 0xffffffu;
            wrong = 0;
            for (int i = 0; i < width * height; ++i) wrong += (pixels[i] & 0xffffffu) != rgb;
        }
        SelectObject(memory, old);
        DeleteObject(bitmap);
    }
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    printf("check %s want=%06lx first=%06lx wrong=%u of %d\n", what,
           static_cast<unsigned long>(rgb), static_cast<unsigned long>(first), wrong,
           width * height);
    fflush(stdout);
    if (wrong) ++failures;
}

static void shows_all(const char *what, HWND window, DWORD rgb)
{
    RECT all = {};
    GetClientRect(window, &all);
    shows(what, window, all, rgb);
}

static D3DPRESENT_PARAMETERS windowed(HWND window, UINT width, UINT height)
{
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = width;
    pp.BackBufferHeight = height;
    pp.BackBufferCount = 1;
    pp.hDeviceWindow = window;
    pp.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    return pp;
}

static IDirect3DDevice9 *make_device(IDirect3D9 *d3d, D3DPRESENT_PARAMETERS &pp)
{
    IDirect3DDevice9 *device = nullptr;
    if (!pp.hDeviceWindow ||
        !call("CreateDevice", d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL, pp.hDeviceWindow,
            D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &device)) ||
        !probe_d3d9_verify(device, adapter_kind, ordinal))
        ExitProcess(d3d9_setup_failure("device creation"));
    return device;
}

static HRESULT make_device_ex(IDirect3D9Ex *d3d, D3DPRESENT_PARAMETERS &pp, DWORD behavior,
                              IDirect3DDevice9Ex **device)
{
    UINT selected;
    if (!pp.hDeviceWindow || FAILED(probe_d3d9_select(d3d, adapter_kind, &selected)) ||
        selected != ordinal)
        ExitProcess(d3d9_setup_failure("device creation"));
    const HRESULT status = d3d->CreateDeviceEx(ordinal, D3DDEVTYPE_HAL, pp.hDeviceWindow,
        behavior, &pp, nullptr, device);
    if (SUCCEEDED(status) && !probe_d3d9_verify(*device, adapter_kind, ordinal))
        ExitProcess(d3d9_setup_failure("device identity"));
    return status;
}

// Three frames: a discard chain may be composed one frame late.
static void clear_and_present(IDirect3DDevice9 *device, DWORD rgb)
{
    for (int frame = 0; frame < 3; ++frame) {
        const HRESULT cleared = device->Clear(0, nullptr, D3DCLEAR_TARGET,
            0xff000000u | rgb, 1.0f, 0);
        const HRESULT presented = device->Present(nullptr, nullptr, nullptr, nullptr);
        if (!frame || FAILED(cleared) || FAILED(presented)) {
            call("Clear", cleared);
            call("Present", presented);
        }
        pump(60);
    }
    pump(700);
}

static void release_device(IDirect3DDevice9 *device)
{
    if (!d3d9_drain(device)) ExitProcess(d3d9_setup_failure("device drain"));
    const ULONG left = device->Release();
    printf("device references left=%lu\n", left);
    if (left) ++failures;
}

static void step_draw(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    struct vertex { float x, y, z, rhw; DWORD colour; };
    const vertex triangle[] = {
        {0, 0, 0.5f, 1, 0xffff0000}, {300, 0, 0.5f, 1, 0xffff0000},
        {0, 220, 0.5f, 1, 0xffff0000},
    };
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    for (int frame = 0; frame < 3; ++frame) {
        HRESULT status = device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff0000ff, 1.0f, 0);
        if (SUCCEEDED(status)) status = device->BeginScene();
        if (SUCCEEDED(status)) status = device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        if (SUCCEEDED(status))
            status = device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 1, triangle, sizeof(vertex));
        if (SUCCEEDED(status)) status = device->EndScene();
        const HRESULT presented = device->Present(nullptr, nullptr, nullptr, nullptr);
        if (!frame || FAILED(status) || FAILED(presented)) {
            call("draw", status);
            call("Present", presented);
        }
        pump(60);
    }
    pump(700);
    shows("inside the triangle", window, {20, 20, 52, 52}, 0xff0000);
    shows("outside the triangle", window, {270, 190, 302, 222}, 0x0000ff);
    release_device(device);
}

static void step_reset(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    clear_and_present(device, 0x123456);
    shows_all("before Reset", window, 0x123456);
    SetWindowPos(window, nullptr, 0, 0, 400, 300, SWP_NOMOVE | SWP_NOZORDER);
    pp = windowed(window, 400, 300);
    if (call("Reset(400x300)", device->Reset(&pp))) {
        call("TestCooperativeLevel", device->TestCooperativeLevel());
        D3DVIEWPORT9 view = {};
        if (call("GetViewport", device->GetViewport(&view)))
            printf("viewport %lux%lu\n", view.Width, view.Height);
        clear_and_present(device, 0x40c020);
        shows_all("after Reset to a larger size", window, 0x40c020);
    }
    SetWindowPos(window, nullptr, 0, 0, 200, 150, SWP_NOMOVE | SWP_NOZORDER);
    pp = windowed(window, 200, 150);
    if (call("Reset(200x150)", device->Reset(&pp))) {
        clear_and_present(device, 0x00c8ff);
        shows_all("after Reset to a smaller size", window, 0x00c8ff);
    }
    release_device(device);
}

static void step_swapchain(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    HWND other = make_window(400, 40, 240, 160);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    D3DPRESENT_PARAMETERS second = windowed(other, 240, 160);
    IDirect3DSwapChain9 *chain = nullptr;
    IDirect3DSurface9 *back = nullptr, *main_back = nullptr;
    if (call("CreateAdditionalSwapChain", device->CreateAdditionalSwapChain(&second, &chain)) &&
        call("GetBackBuffer(second)", chain->GetBackBuffer(0, D3DBACKBUFFER_TYPE_MONO, &back)) &&
        call("GetRenderTarget", device->GetRenderTarget(0, &main_back))) {
        if (call("SetRenderTarget(second)", device->SetRenderTarget(0, back)) &&
            call("Clear(second)", device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xffc04080, 1.0f, 0)))
            call("Present(second)", chain->Present(nullptr, nullptr, nullptr, nullptr, 0));
        if (call("SetRenderTarget(first)", device->SetRenderTarget(0, main_back)))
            clear_and_present(device, 0x205080);
        shows_all("additional swap chain's window", other, 0xc04080);
        shows_all("implicit swap chain's window", window, 0x205080);
    }
    if (main_back) main_back->Release();
    if (back) back->Release();
    if (chain) chain->Release();
    release_device(device);
}

static void step_backbuffers(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    pp.BackBufferCount = 2;
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    const DWORD colours[] = {0xff0000, 0x00ff00, 0x0000ff, 0x808040, 0x123456};
    for (DWORD colour : colours) {
        clear_and_present(device, colour);
        shows_all("two back buffers", window, colour);
    }
    release_device(device);
}

static void step_interval(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    pp.PresentationInterval = D3DPRESENT_INTERVAL_ONE;
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    clear_and_present(device, 0xa0b0c0);
    shows_all("interval one", window, 0xa0b0c0);
    release_device(device);
}

static void step_stretch(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 160, 120);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    clear_and_present(device, 0xc08020);
    shows_all("stretched to the window", window, 0xc08020);
    release_device(device);
}

/* The pattern of step stretchmap: one-pixel lines and blocks that move or grow
 * visibly if a sample is taken from the wrong source pixel. */
static DWORD pattern_at(UINT x, UINT y, UINT width, UINT height)
{
    if (x == 37 || y == 71) return 0xffffff;
    if (x == width - 1 || y == height - 1) return 0xff0000;
    if (x == 0 || y == 0) return 0x00ff00;
    if (x >= 96 && x < 128 && y >= 8 && y < 40) return 0x0000ff;
    if (x >= 50 && x < 51 && y >= 20 && y < 60) return 0xffff00;
    return 0x203040;
}

/* A back buffer of one size shown in a client area of another: every window
 * pixel must be the back buffer pixel nearest its centre. Where a centre falls
 * exactly between two, either is taken. */
static void stretch_map(IDirect3D9 *d3d, int window_width, int window_height,
                        UINT width, UINT height)
{
    HWND window = make_window(40, 40, window_width, window_height);
    D3DPRESENT_PARAMETERS pp = windowed(window, width, height);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    IDirect3DSurface9 *back = nullptr;
    if (!call("GetBackBuffer", device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back))) {
        release_device(device);
        return;
    }
    for (int frame = 0; frame < 3; ++frame) {
        HRESULT filled = S_OK;
        /* One ColorFill for each horizontal run of one colour. */
        for (UINT y = 0; y < height && SUCCEEDED(filled); ++y)
            for (UINT x = 0; x < width && SUCCEEDED(filled);) {
                const DWORD rgb = pattern_at(x, y, width, height);
                UINT end = x + 1;
                while (end < width && pattern_at(end, y, width, height) == rgb) ++end;
                const RECT run = {static_cast<LONG>(x), static_cast<LONG>(y),
                                  static_cast<LONG>(end), static_cast<LONG>(y + 1)};
                filled = device->ColorFill(back, &run, 0xff000000u | rgb);
                x = end;
            }
        const HRESULT presented = device->Present(nullptr, nullptr, nullptr, nullptr);
        if (!frame || FAILED(filled) || FAILED(presented)) {
            call("ColorFill", filled);
            call("Present", presented);
        }
        pump(60);
    }
    pump(700);

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = window_width;
    info.bmiHeader.biHeight = -window_height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    POINT origin = {0, 0};
    ClientToScreen(window, &origin);
    unsigned wrong = window_width * window_height, ties = 0;
    if (bitmap) {
        HGDIOBJ old = SelectObject(memory, bitmap);
        if (BitBlt(memory, 0, 0, window_width, window_height, screen, origin.x, origin.y,
                   SRCCOPY | CAPTUREBLT)) {
            GdiFlush();
            const DWORD *pixels = static_cast<const DWORD *>(bits);
            wrong = 0;
            for (int y = 0; y < window_height; ++y) {
                for (int x = 0; x < window_width; ++x) {
                    const UINT64 sx2 = (2 * x + 1) * static_cast<UINT64>(width);
                    const UINT64 sy2 = (2 * y + 1) * static_cast<UINT64>(height);
                    const UINT sx = static_cast<UINT>(sx2 / (2 * window_width));
                    const UINT sy = static_cast<UINT>(sy2 / (2 * window_height));
                    const UINT back_x = sx2 % (2 * window_width) == 0 && sx ? 1 : 0;
                    const UINT back_y = sy2 % (2 * window_height) == 0 && sy ? 1 : 0;
                    const DWORD got = pixels[y * window_width + x] & 0xffffffu;
                    bool good = false;
                    for (UINT i = 0; i <= back_x; ++i)
                        for (UINT j = 0; j <= back_y; ++j)
                            good = good || got == pattern_at(sx - i, sy - j, width, height);
                    if (!good && wrong < 5)
                        printf("  window (%d,%d) got %06lx want %06lx\n", x, y,
                               static_cast<unsigned long>(got),
                               static_cast<unsigned long>(pattern_at(sx, sy, width, height)));
                    wrong += !good;
                    ties += back_x || back_y;
                }
            }
        }
        SelectObject(memory, old);
        DeleteObject(bitmap);
    }
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    printf("check stretchmap %ux%u in %dx%d wrong=%u of %d (ties %u)\n", width, height,
           window_width, window_height, wrong, window_width * window_height, ties);
    fflush(stdout);
    if (wrong) ++failures;
    back->Release();
    release_device(device);
    DestroyWindow(window);
    pump(300);
}

static void step_stretch_map(IDirect3D9 *d3d)
{
    stretch_map(d3d, 320, 240, 160, 120); /* enlarged twice */
    stretch_map(d3d, 280, 200, 160, 120); /* enlarged by 7/4 and 5/3 */
    stretch_map(d3d, 200, 150, 320, 240); /* reduced by 8/5 */
}

static void run_query(IDirect3DDevice9 *device, D3DQUERYTYPE type, const char *name)
{
    printf("--- query %s\n", name);
    IDirect3DQuery9 *query = nullptr;
    if (!call("CreateQuery", device->CreateQuery(type, &query))) return;
    if (type == D3DQUERYTYPE_OCCLUSION || type == D3DQUERYTYPE_TIMESTAMPDISJOINT)
        call("Issue(begin)", query->Issue(D3DISSUE_BEGIN));
    call("Clear", device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff102030, 1.0f, 0));
    call("Issue(end)", query->Issue(D3DISSUE_END));
    UINT64 data = 0;
    HRESULT status = S_FALSE;
    const DWORD begin = GetTickCount();
    while ((status = query->GetData(&data, query->GetDataSize(), D3DGETDATA_FLUSH)) == S_FALSE &&
           GetTickCount() - begin < 5000)
        Sleep(1);
    printf("GetData=0x%08lx size=%lu value=%llu\n", static_cast<unsigned long>(status),
           query->GetDataSize(), static_cast<unsigned long long>(data));
    if (status != S_OK || (type == D3DQUERYTYPE_EVENT && !(data & 1))) ++failures;
    query->Release();
}

static void step_query(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    run_query(device, D3DQUERYTYPE_EVENT, "event");
    run_query(device, D3DQUERYTYPE_OCCLUSION, "occlusion");
    run_query(device, D3DQUERYTYPE_TIMESTAMP, "timestamp");
    release_device(device);
}

// The event query alone: issued after a Clear and polled until it signals,
// several times with one query object.
static void step_event_query(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    IDirect3DQuery9 *query = nullptr;
    if (call("CreateQuery(event)", device->CreateQuery(D3DQUERYTYPE_EVENT, &query))) {
        unsigned signalled = 0;
        const unsigned rounds = 8;
        for (unsigned round = 0; round < rounds; ++round) {
            for (int work = 0; work < 16; ++work)
                device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u + round * 17 + work,
                              1.0f, 0);
            if (FAILED(query->Issue(D3DISSUE_END))) { call("Issue(end)", E_FAIL); break; }
            BOOL done = FALSE;
            HRESULT status = S_FALSE;
            const DWORD begin = GetTickCount();
            while ((status = query->GetData(&done, sizeof(done), D3DGETDATA_FLUSH)) == S_FALSE &&
                   GetTickCount() - begin < 5000)
                Sleep(0);
            BOOL again = FALSE;
            const HRESULT repeated = query->GetData(&again, sizeof(again), 0);
            if (status == S_OK && done && repeated == S_OK && again) ++signalled;
            else printf("round %u GetData=0x%08lx done=%d repeated=0x%08lx\n", round,
                        static_cast<unsigned long>(status), done,
                        static_cast<unsigned long>(repeated));
        }
        printf("check event query signalled %u of %u\n", signalled, rounds);
        if (signalled != rounds) ++failures;
        query->Release();
    }
    release_device(device);
}

// Polls one query's data, with a flush, for at most five seconds.
static bool query_value(IDirect3DQuery9 *query, const char *name, void *data, DWORD size)
{
    HRESULT status = S_FALSE;
    const DWORD begin = GetTickCount();
    while ((status = query->GetData(data, size, D3DGETDATA_FLUSH)) == S_FALSE &&
           GetTickCount() - begin < 5000)
        Sleep(0);
    if (status != S_OK) {
        printf("%s GetData=0x%08lx\n", name, static_cast<unsigned long>(status));
        ++failures;
    }
    return status == S_OK;
}

// The CPU's performance counter, in seconds.
static double cpu_seconds()
{
    LARGE_INTEGER hertz, now;
    QueryPerformanceFrequency(&hertz);
    QueryPerformanceCounter(&now);
    return double(now.QuadPart) / double(hertz.QuadPart);
}

// The timestamp queries. Two times around some work come in order; a third,
// 200 ms of sleep later, is about 0.2 s after the second at the reported
// frequency, which a wrong frequency would not give.
static void step_timestamp(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    IDirect3DQuery9 *disjoint = nullptr, *frequency = nullptr, *stamp[3] = {};
    if (call("CreateQuery(disjoint)",
            device->CreateQuery(D3DQUERYTYPE_TIMESTAMPDISJOINT, &disjoint)) &&
        call("CreateQuery(frequency)",
            device->CreateQuery(D3DQUERYTYPE_TIMESTAMPFREQ, &frequency)) &&
        call("CreateQuery(time 0)", device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &stamp[0])) &&
        call("CreateQuery(time 1)", device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &stamp[1])) &&
        call("CreateQuery(time 2)", device->CreateQuery(D3DQUERYTYPE_TIMESTAMP, &stamp[2]))) {
        // Twice, so that each query object is also used again.
        for (int round = 0; round < 2; ++round) {
            unsigned long long time[3] = {}, hertz = 0;
            BOOL broken = TRUE;
            call("Issue(disjoint begin)", disjoint->Issue(D3DISSUE_BEGIN));
            /* CPU times around the same span (card #143). The GPU writes the
             * first stamp after the first reading here and the second before
             * the last, so their distance cannot honestly exceed it. */
            const double began = cpu_seconds();
            stamp[0]->Issue(D3DISSUE_END);
            double longest_clear = 0;
            for (int work = 0; work < 64; ++work) {
                const double before = cpu_seconds();
                device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u + work * 3, 1.0f, 0);
                const double took = cpu_seconds() - before;
                if (took > longest_clear) longest_clear = took;
            }
            stamp[1]->Issue(D3DISSUE_END);
            const double issued = cpu_seconds();
            if (!query_value(stamp[0], "time 0", &time[0], sizeof(time[0])))
                break;
            const double first_read = cpu_seconds();
            if (!query_value(stamp[1], "time 1", &time[1], sizeof(time[1])))
                break;
            const double second_read = cpu_seconds();
            Sleep(200);
            stamp[2]->Issue(D3DISSUE_END);
            call("Issue(disjoint end)", disjoint->Issue(D3DISSUE_END));
            call("Issue(frequency)", frequency->Issue(D3DISSUE_END));
            if (!query_value(stamp[2], "time 2", &time[2], sizeof(time[2])) ||
                !query_value(disjoint, "disjoint", &broken, sizeof(broken)) ||
                !query_value(frequency, "frequency", &hertz, sizeof(hertz)))
                break;
            const double work_seconds = hertz ? double(time[1] - time[0]) / double(hertz) : -1;
            const double sleep_seconds = hertz ? double(time[2] - time[1]) / double(hertz) : -1;
            const bool good = !broken && hertz && time[1] > time[0] && time[2] > time[1] &&
                work_seconds < 5 && sleep_seconds >= 0.18 && sleep_seconds < 2;
            printf("check timestamps round %d disjoint=%d hz=%llu work=%.6fs sleep=%.3fs %s\n",
                   round, broken, hertz, work_seconds, sleep_seconds, good ? "ok" : "wrong");
            printf("cpu round %d: issued in %.6fs (longest Clear %.6fs), first stamp read at "
                   "%.6fs, second at %.6fs; gpu span within cpu span: %s\n", round,
                   issued - began, longest_clear, first_read - began, second_read - began,
                   work_seconds <= second_read - began ? "yes" : "no");
            fflush(stdout);
            if (!good) ++failures;
        }
    }
    for (IDirect3DQuery9 *query : stamp)
        if (query) query->Release();
    if (frequency) frequency->Release();
    if (disjoint) disjoint->Release();
    release_device(device);
}

// An axis-aligned rectangle of pre-transformed vertices. With integer corners,
// Direct3D 9's rules light the pixels x0 to x1-1 and y0 to y1-1: exactly
// (x1-x0)*(y1-y0) of them.
static HRESULT draw_rectangle(IDirect3DDevice9 *device, float x0, float y0,
    float x1, float y1, float z, DWORD colour)
{
    struct vertex { float x, y, z, rhw; DWORD colour; };
    const vertex corners[] = {
        {x0, y0, z, 1, colour}, {x1, y0, z, 1, colour}, {x0, y1, z, 1, colour},
        {x0, y1, z, 1, colour}, {x1, y0, z, 1, colour}, {x1, y1, z, 1, colour},
    };
    return device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, corners, sizeof(vertex));
}

static void check_samples(const char *what, IDirect3DQuery9 *query, DWORD want)
{
    DWORD got = 0xffffffffu;
    if (!query_value(query, what, &got, sizeof(got))) return;
    printf("check %s samples=%lu want=%lu %s\n", what, got, want,
           got == want ? "ok" : "wrong");
    fflush(stdout);
    if (got != want) ++failures;
}

// A textured rectangle of width x height pixels whose first pixel is (x, y).
// The corners sit half a pixel up and left, so pixel column k samples the
// coordinate (k + 0.5) / width: with these sizes never on a texel's edge.
static HRESULT draw_textured(IDirect3DDevice9 *device, float x, float y,
    float width, float height, float z, DWORD colour)
{
    struct vertex { float x, y, z, rhw; DWORD colour; float u, v; };
    const float left = x - 0.5f, top = y - 0.5f;
    const float right = left + width, bottom = top + height;
    const vertex corners[] = {
        {left, top, z, 1, colour, 0, 0}, {right, top, z, 1, colour, 1, 0},
        {left, bottom, z, 1, colour, 0, 1}, {left, bottom, z, 1, colour, 0, 1},
        {right, top, z, 1, colour, 1, 0}, {right, bottom, z, 1, colour, 1, 1},
    };
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_TEX1);
    return device->DrawPrimitiveUP(D3DPT_TRIANGLELIST, 2, corners, sizeof(vertex));
}

// A 16x16 A8R8G8B8 texture whose alpha is 255 in the texels of columns below
// `columns` and rows below `rows`, and 0 elsewhere.
static IDirect3DTexture9 *alpha_corner_texture(IDirect3DDevice9 *device,
    UINT columns, UINT rows)
{
    IDirect3DTexture9 *system = nullptr, *video = nullptr;
    D3DLOCKED_RECT locked;
    if (!call("CreateTexture(system)", device->CreateTexture(16, 16, 1, 0,
            D3DFMT_A8R8G8B8, D3DPOOL_SYSTEMMEM, &system, nullptr)))
        return nullptr;
    if (call("LockRect(system)", system->LockRect(0, &locked, nullptr, 0))) {
        for (UINT row = 0; row < 16; ++row) {
            DWORD *texels = reinterpret_cast<DWORD *>(
                static_cast<char *>(locked.pBits) + row * locked.Pitch);
            for (UINT column = 0; column < 16; ++column)
                texels[column] =
                    (column < columns && row < rows ? 0xff000000u : 0u) | 0x00406080u;
        }
        system->UnlockRect(0);
        if (call("CreateTexture(default)", device->CreateTexture(16, 16, 1, 0,
                D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &video, nullptr)) &&
            !call("UpdateTexture", device->UpdateTexture(system, video))) {
            video->Release();
            video = nullptr;
        }
    }
    system->Release();
    return video;
}

// Counted draws that sample a texture (card #190). Each rectangle is 128x64
// pixels, so a texel covers 8x4 of them.
static void textured_counts(IDirect3DDevice9 *device, IDirect3DQuery9 *query)
{
    IDirect3DTexture9 *corner = alpha_corner_texture(device, 5, 3);
    IDirect3DTexture9 *columns = alpha_corner_texture(device, 12, 16);
    if (corner && columns) {
        device->SetTexture(0, corner);
        device->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_POINT);
        device->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_POINT);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);

        query->Issue(D3DISSUE_BEGIN);
        call("textured draw", draw_textured(device, 10, 10, 128, 64, 0.5f, 0xffffffff));
        query->Issue(D3DISSUE_END);
        check_samples("textured, no alpha test", query, 128 * 64);

        // Alpha above 0x80 passes: 5 x 3 texels of 8 x 4 pixels.
        device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
        device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
        device->SetRenderState(D3DRS_ALPHAREF, 0x80);
        query->Issue(D3DISSUE_BEGIN);
        draw_textured(device, 10, 10, 128, 64, 0.5f, 0xffffffff);
        query->Issue(D3DISSUE_END);
        check_samples("textured, alpha test on texture alpha", query, 15 * 32);

        // The opposite comparison keeps the other texels.
        device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_LESS);
        query->Issue(D3DISSUE_BEGIN);
        draw_textured(device, 10, 10, 128, 64, 0.5f, 0xffffffff);
        query->Issue(D3DISSUE_END);
        check_samples("textured, the discarded texels", query, 128 * 64 - 15 * 32);

        // Texture alpha times vertex alpha: with 0xc0 the opaque texels still
        // pass the test, with 0x40 none does.
        device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_MODULATE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG2, D3DTA_DIFFUSE);
        query->Issue(D3DISSUE_BEGIN);
        draw_textured(device, 10, 10, 128, 64, 0.5f, 0xc0ffffff);
        query->Issue(D3DISSUE_END);
        check_samples("textured, modulated alpha 0xc0", query, 15 * 32);
        query->Issue(D3DISSUE_BEGIN);
        draw_textured(device, 10, 10, 128, 64, 0.5f, 0x40ffffff);
        query->Issue(D3DISSUE_END);
        check_samples("textured, modulated alpha 0x40", query, 0);
        device->SetTextureStageState(0, D3DTSS_ALPHAOP, D3DTOP_SELECTARG1);

        // With the depth test: an untextured occluder hides the left 64
        // columns, the texture passes columns 0..95, so 32 columns count.
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetTexture(0, nullptr);
        device->SetTextureStageState(0, D3DTSS_COLOROP, D3DTOP_SELECTARG1);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetRenderState(D3DRS_ZENABLE, TRUE);
        device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
        device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
        device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        draw_rectangle(device, 10, 10, 74, 74, 0.3f, 0xff00ff00);
        device->SetTexture(0, columns);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_TEXTURE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_TEXTURE);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
        query->Issue(D3DISSUE_BEGIN);
        draw_textured(device, 10, 10, 128, 64, 0.8f, 0xffffffff);
        query->Issue(D3DISSUE_END);
        check_samples("textured, alpha and depth test", query, 32 * 64);
        device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        device->SetRenderState(D3DRS_ZENABLE, FALSE);

        // Textured and untextured draws in one query.
        query->Issue(D3DISSUE_BEGIN);
        draw_textured(device, 10, 10, 128, 64, 0.5f, 0xffffffff);
        device->SetTexture(0, nullptr);
        device->SetTextureStageState(0, D3DTSS_COLORARG1, D3DTA_DIFFUSE);
        device->SetTextureStageState(0, D3DTSS_ALPHAARG1, D3DTA_DIFFUSE);
        device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
        draw_rectangle(device, 0, 0, 10, 10, 0.5f, 0xff0000ff);
        query->Issue(D3DISSUE_END);
        check_samples("textured then untextured", query, 128 * 64 + 100);
    } else {
        ++failures;
    }
    device->SetTexture(0, nullptr);
    if (corner) corner->Release();
    if (columns) columns->Release();
}

// Occlusion queries against counts the rasterization rules fix: without and
// with the depth test, with the alpha test, overlapping queries, a rectangle
// partly outside the target, a Clear, and more draws than the driver has
// report slots (4096).
static void step_occlusion(IDirect3D9 *d3d)
{
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    pp.EnableAutoDepthStencil = TRUE;
    pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    IDirect3DDevice9 *device = make_device(d3d, pp);
    if (!device) return;
    IDirect3DQuery9 *outer = nullptr, *inner = nullptr;
    if (!call("CreateQuery(occlusion)",
            device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &outer)) ||
        !call("CreateQuery(occlusion 2)",
            device->CreateQuery(D3DQUERYTYPE_OCCLUSION, &inner))) {
        if (outer) outer->Release();
        release_device(device);
        return;
    }
    device->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    device->SetRenderState(D3DRS_LIGHTING, FALSE);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);
    device->SetFVF(D3DFVF_XYZRHW | D3DFVF_DIFFUSE);
    call("Clear", device->Clear(0, nullptr, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER |
        D3DCLEAR_STENCIL, 0xff000000, 1.0f, 0));
    call("BeginScene", device->BeginScene());

    outer->Issue(D3DISSUE_BEGIN);
    device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff202020, 1.0f, 0);
    outer->Issue(D3DISSUE_END);
    check_samples("a Clear only", outer, 0);

    outer->Issue(D3DISSUE_BEGIN);
    call("draw", draw_rectangle(device, 10, 10, 110, 90, 0.5f, 0xffff0000));
    outer->Issue(D3DISSUE_END);
    check_samples("100x80, no depth test", outer, 8000);

    outer->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, -20, 100, 20, 120, 0.5f, 0xffff0000);
    outer->Issue(D3DISSUE_END);
    check_samples("40x20 half outside", outer, 400);

    outer->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, 0, 0, 100, 100, 0.5f, 0xffff0000);
    inner->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, 0, 0, 40, 40, 0.5f, 0xff00ff00);
    outer->Issue(D3DISSUE_END);
    draw_rectangle(device, 0, 0, 10, 10, 0.5f, 0xff0000ff);
    inner->Issue(D3DISSUE_END);
    check_samples("overlapping, first", outer, 10000 + 1600);
    check_samples("overlapping, second", inner, 1600 + 100);

    device->SetRenderState(D3DRS_ALPHATESTENABLE, TRUE);
    device->SetRenderState(D3DRS_ALPHAFUNC, D3DCMP_GREATER);
    device->SetRenderState(D3DRS_ALPHAREF, 0x80);
    outer->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, 10, 10, 110, 90, 0.5f, 0x40ff0000);
    draw_rectangle(device, 10, 10, 60, 90, 0.5f, 0xc0ff0000);
    outer->Issue(D3DISSUE_END);
    check_samples("alpha test", outer, 4000);
    device->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);

    device->SetRenderState(D3DRS_ZENABLE, TRUE);
    device->SetRenderState(D3DRS_ZWRITEENABLE, TRUE);
    device->SetRenderState(D3DRS_ZFUNC, D3DCMP_LESSEQUAL);
    device->Clear(0, nullptr, D3DCLEAR_ZBUFFER, 0, 1.0f, 0);
    outer->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, 20, 20, 120, 100, 0.5f, 0xffff0000);
    outer->Issue(D3DISSUE_END);
    check_samples("depth, empty buffer", outer, 8000);
    outer->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, 20, 20, 120, 100, 0.8f, 0xff00ff00);
    outer->Issue(D3DISSUE_END);
    check_samples("depth, hidden", outer, 0);
    outer->Issue(D3DISSUE_BEGIN);
    draw_rectangle(device, 70, 20, 170, 100, 0.8f, 0xff00ff00);
    outer->Issue(D3DISSUE_END);
    check_samples("depth, half hidden", outer, 4000);
    device->SetRenderState(D3DRS_ZENABLE, FALSE);

    outer->Issue(D3DISSUE_BEGIN);
    inner->Issue(D3DISSUE_BEGIN);
    for (int i = 0; i < 100; ++i)
        draw_rectangle(device, 0, 0, 4, 4, 0.5f, 0xffff0000);
    inner->Issue(D3DISSUE_END);
    for (int i = 100; i < 5000; ++i)
        draw_rectangle(device, 0, 0, 4, 4, 0.5f, 0xffff0000);
    outer->Issue(D3DISSUE_END);
    check_samples("5000 draws", outer, 5000 * 16);
    check_samples("its first 100", inner, 100 * 16);

    textured_counts(device, outer);

    call("EndScene", device->EndScene());
    inner->Release();
    outer->Release();
    release_device(device);
}

static void step_ex(bool flip, D3DFORMAT format = D3DFMT_X8R8G8B8)
{
    IDirect3D9Ex *d3d = nullptr;
    if (!call("Direct3DCreate9Ex", Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d)))
        ExitProcess(d3d9_setup_failure("device creation"));
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    pp.BackBufferFormat = format;
    if (flip) {
        pp.SwapEffect = D3DSWAPEFFECT_FLIPEX;
        pp.BackBufferCount = 2;
    }
    IDirect3DDevice9Ex *device = nullptr;
    if (!call("CreateDeviceEx", make_device_ex(d3d, pp, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &device)))
        ExitProcess(d3d9_setup_failure("device creation"));
    D3DDISPLAYMODEEX adapter_mode = {}, device_mode = {};
    adapter_mode.Size = sizeof(adapter_mode);
    device_mode.Size = sizeof(device_mode);
    D3DDISPLAYROTATION adapter_rotation = {}, device_rotation = {};
    if (call("GetAdapterDisplayModeEx",
             d3d->GetAdapterDisplayModeEx(ordinal, &adapter_mode, &adapter_rotation)) &&
        call("GetDisplayModeEx", device->GetDisplayModeEx(0, &device_mode, &device_rotation))) {
        if (!device_mode.Width || !device_mode.Height ||
            device_mode.Width != adapter_mode.Width || device_mode.Height != adapter_mode.Height ||
            device_mode.Format != adapter_mode.Format ||
            device_mode.RefreshRate != adapter_mode.RefreshRate ||
            device_mode.ScanLineOrdering != adapter_mode.ScanLineOrdering ||
            device_rotation != adapter_rotation) {
            puts("windowed device and adapter display modes differ");
            ++failures;
        }
    }
    call("WaitForVBlank", device->WaitForVBlank(0));
    const DWORD colours[] = {0x7030a0, 0x30a070};
    for (DWORD colour : colours) {
        for (int frame = 0; frame < 3; ++frame) {
            const HRESULT cleared = device->Clear(0, nullptr, D3DCLEAR_TARGET,
                0xff000000u | colour, 1.0f, 0);
            const HRESULT presented =
                device->PresentEx(nullptr, nullptr, nullptr, nullptr, 0);
            if (!frame || FAILED(cleared) || FAILED(presented)) {
                call("Clear", cleared);
                call("PresentEx", presented);
            }
            pump(60);
        }
        pump(700);
        shows_all(flip ? "FLIPEX" : "PresentEx", window, colour);
    }
    call("CheckDeviceState", device->CheckDeviceState(window));
    pp.BackBufferWidth = 320;
    call("ResetEx", device->ResetEx(&pp, nullptr));
    release_device(device);
    d3d->Release();
}

// Every pixel of the 320x240 A8R8G8B8 back buffer must hold all of argb, alpha
// too, read before it is presented.
static void holds(const char *what, IDirect3DDevice9Ex *device, DWORD argb)
{
    IDirect3DSurface9 *back = nullptr, *copy = nullptr;
    D3DLOCKED_RECT lock = {};
    unsigned wrong = 320 * 240;
    DWORD first = 0;
    HRESULT status = device->GetBackBuffer(0, 0, D3DBACKBUFFER_TYPE_MONO, &back);
    if (SUCCEEDED(status))
        status = device->CreateOffscreenPlainSurface(320, 240, D3DFMT_A8R8G8B8,
            D3DPOOL_SYSTEMMEM, &copy, nullptr);
    if (SUCCEEDED(status)) status = device->GetRenderTargetData(back, copy);
    if (SUCCEEDED(status)) status = copy->LockRect(&lock, nullptr, D3DLOCK_READONLY);
    if (SUCCEEDED(status)) {
        wrong = 0;
        for (UINT y = 0; y < 240; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            if (!y) first = row[0];
            for (UINT x = 0; x < 320; ++x) wrong += row[x] != argb;
        }
        copy->UnlockRect();
    }
    if (copy) copy->Release();
    if (back) back->Release();
    printf("buffer %s status=0x%08lx want=%08lx first=%08lx wrong=%u of 76800\n", what,
           static_cast<unsigned long>(status), static_cast<unsigned long>(argb),
           static_cast<unsigned long>(first), wrong);
    fflush(stdout);
    if (wrong) ++failures;
}

// A8R8G8B8 back buffers cleared with an alpha below 255, over a white window
// (card #315): what reaches the screen through a windowed PresentEx chain, with
// and without FLIPEX. The check expects the colour alone, as for a window that
// takes no per-pixel alpha; it prints the screen pixel either way, so another
// result (a blend with the white window, say) can be read from the output.
static void step_alpha(bool flip)
{
    WNDCLASSW cls = {};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsvgpuD3D9Backdrop";
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    RegisterClassW(&cls);
    HWND backdrop = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"backdrop",
        WS_POPUP | WS_VISIBLE, desktop.x + 20, desktop.y + 20, 360, 280,
        nullptr, nullptr, cls.hInstance, nullptr);
    pump(800);
    const RECT behind = {20, 20, 340, 260}; // where the test window will be
    shows("backdrop before the window", backdrop, behind, 0xffffff);

    IDirect3D9Ex *d3d = nullptr;
    if (!call("Direct3DCreate9Ex", Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d)))
        ExitProcess(d3d9_setup_failure("device creation"));
    HWND window = make_window(40, 40, 320, 240);
    D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
    pp.BackBufferFormat = D3DFMT_A8R8G8B8;
    if (flip) {
        pp.SwapEffect = D3DSWAPEFFECT_FLIPEX;
        pp.BackBufferCount = 2;
    }
    IDirect3DDevice9Ex *device = nullptr;
    if (!call("CreateDeviceEx", make_device_ex(d3d, pp, D3DCREATE_SOFTWARE_VERTEXPROCESSING, &device)))
        ExitProcess(d3d9_setup_failure("device creation"));
    // A colour for each alpha, so that a picture left from the step before
    // cannot pass.
    const struct { DWORD alpha, colour; } cases[] = {
        {0xff, 0x7030a0}, {0x80, 0x30a070}, {0x00, 0xa07030}, {0x80, 0x204060}};
    for (const auto &c : cases) {
        char what[64];
        snprintf(what, sizeof(what), "%s alpha=%02lx", flip ? "FLIPEX" : "PresentEx",
                 static_cast<unsigned long>(c.alpha));
        for (int frame = 0; frame < 3; ++frame) {
            const HRESULT cleared = device->Clear(0, nullptr, D3DCLEAR_TARGET,
                c.alpha << 24 | c.colour, 1.0f, 0);
            if (frame == 2) holds(what, device, c.alpha << 24 | c.colour);
            const HRESULT presented =
                device->PresentEx(nullptr, nullptr, nullptr, nullptr, 0);
            if (!frame || FAILED(cleared) || FAILED(presented)) {
                call("Clear", cleared);
                call("PresentEx", presented);
            }
            pump(60);
        }
        pump(700);
        shows_all(what, window, c.colour);
    }
    release_device(device);
    d3d->Release();
    DestroyWindow(window);
    DestroyWindow(backdrop);
}

// How PresentEx is paced and what GetPresentStats reports (card #333): 240
// presents of a windowed chain, with and without FLIPEX, at the immediate and
// the one-refresh interval, then the statistics, read at once, after ten more
// presents and again half a second later. A FLIPEX device is made with
// D3DCREATE_ENABLE_PRESENTSTATS, which Windows asks for before the statistics
// mean anything; the first GetPresentStats of such a chain may answer
// D3DERR_PRESENT_STATISTICS_DISJOINT. The chains named "PresentEx" are made
// without the flag, so what their statistics calls answer is no evidence about
// the driver (card #349). Those named "PresentEx+flag" are chains without
// FLIPEX made with it (card #364). A measurement: it judges only that the calls
// that make and present the chain succeed and that a last colour reaches the
// screen.
// Present IDs of submitted frames are deterministic. Display-side counters
// and timestamps are asynchronous, so compare only zero, sentinel or
// populated status for each field of a successful flagged statistics read.
static DWORD stat_class(ULONGLONG value, ULONGLONG sentinel)
{
    return !value ? 0 : value == sentinel ? 1 : 2;
}

static void step_present_stats()
{
    IDirect3D9Ex *d3d = nullptr;
    if (!call("Direct3DCreate9Ex", Direct3DCreate9Ex(D3D_SDK_VERSION, &d3d))) {
        reference_unavailable = true;
        return;
    }
    D3DADAPTER_IDENTIFIER9 ex_id = {};
    if (FAILED(d3d->GetAdapterIdentifier(ordinal, 0, &ex_id)) ||
        strcmp(ex_id.Driver, reference.identity.driver) ||
        strcmp(ex_id.Description, reference.identity.description) ||
        ex_id.VendorId != reference.identity.vendor || ex_id.DeviceId != reference.identity.device) {
        puts("D3D9Ex adapter identity differs from D3D9 selection");
        reference_unavailable = true;
        d3d->Release();
        return;
    }
    bool printed_identity = false;
    D3DDISPLAYMODE mode = {};
    if (!call("GetAdapterDisplayMode", d3d->GetAdapterDisplayMode(ordinal, &mode)))
        ExitProcess(d3d9_setup_failure("display mode"));
    printf("display %ux%u refresh=%u Hz\n", mode.Width, mode.Height, mode.RefreshRate);
    LARGE_INTEGER frequency;
    QueryPerformanceFrequency(&frequency);
    /* Intervals two to four (card #349) may be refused for a windowed chain:
     * then the create's answer is the reading. */
    const struct { UINT value; const char *name; DWORD plain_colour, flip_colour; } intervals[] = {
        {D3DPRESENT_INTERVAL_IMMEDIATE, "immediate", 0x503070, 0x705030},
        {D3DPRESENT_INTERVAL_ONE, "interval one", 0x507030, 0x305070},
        {D3DPRESENT_INTERVAL_TWO, "interval two", 0x703050, 0x307050},
        {D3DPRESENT_INTERVAL_THREE, "interval three", 0x609020, 0x209060},
        {D3DPRESENT_INTERVAL_FOUR, "interval four", 0x902060, 0x602090},
    };
    /* Kind 2 (card #364): the chain without FLIPEX made with the statistics
     * flag too, at immediate and interval one; Microsoft says the statistics of a
     * windowed blt-model chain are all zero. */
    for (int kind = 0; kind < 3; ++kind)
        for (int interval = 0; interval < (kind == 2 ? 2 : 5); ++interval) {
            const bool flip = kind == 1;
            char name[48];
            snprintf(name, sizeof(name), "%s %s",
                     flip ? "FLIPEX" : kind == 2 ? "PresentEx+flag" : "PresentEx",
                     intervals[interval].name);
            HWND window = make_window(40, 40, 320, 240);
            D3DPRESENT_PARAMETERS pp = windowed(window, 320, 240);
            pp.PresentationInterval = intervals[interval].value;
            if (flip) {
                pp.SwapEffect = D3DSWAPEFFECT_FLIPEX;
                pp.BackBufferCount = 2;
            }
            IDirect3DDevice9Ex *device = nullptr;
            const DWORD behaviour = D3DCREATE_SOFTWARE_VERTEXPROCESSING |
                (kind ? D3DCREATE_ENABLE_PRESENTSTATS : 0);
            const HRESULT made = make_device_ex(d3d, pp, behaviour, &device);
            printf("create %s: CreateDeviceEx=0x%08lx\n", name,
                   static_cast<unsigned long>(made));
            const size_t record = reference.observed.size();
            reference.observed.resize(record + 13);
            reference.observed[record] = made;
            if (FAILED(made)) {
                if (interval < 2) {
                    puts("windowed D3D9Ex HAL device unavailable for required case");
                    reference_unavailable = true;
                    ++failures;
                }
                DestroyWindow(window);
                continue;
            }
            if (!printed_identity || reference.capture || reference.compare) {
                const bool verified = d3d9_reference::check_device(reference.identity, adapter_kind == PROBE_BASIC_RENDER);
                printed_identity = true;
                if (!verified) {
                    puts("device identity verification failed");
                    reference_unavailable = true;
                    release_device(device);
                    DestroyWindow(window);
                    d3d->Release();
                    return;
                }
            }
            IDirect3DSwapChain9 *chain = nullptr;
            IDirect3DSwapChain9Ex *chain_ex = nullptr;
            if (call("GetSwapChain", device->GetSwapChain(0, &chain)))
                call("QueryInterface IDirect3DSwapChain9Ex", chain->QueryInterface(
                    __uuidof(IDirect3DSwapChain9Ex), reinterpret_cast<void **>(&chain_ex)));
            unsigned failed = 0;
            LARGE_INTEGER begin = {}, end = {};
            for (int frame = -10; frame < 240; ++frame) { // ten to settle
                if (!frame) QueryPerformanceCounter(&begin);
                failed += FAILED(device->Clear(0, nullptr, D3DCLEAR_TARGET,
                    frame & 1 ? 0xff404040u : 0xffc0c0c0u, 1.0f, 0));
                failed += FAILED(device->PresentEx(nullptr, nullptr, nullptr, nullptr, 0));
                MSG message;
                while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
                    DispatchMessageW(&message);
            }
            QueryPerformanceCounter(&end);
            const double seconds =
                double(end.QuadPart - begin.QuadPart) / double(frequency.QuadPart);
            printf("pace %s: 240 presents in %.3f s, %.1f per second, failed calls %u\n",
                   name, seconds, 240.0 / seconds, failed);
            if (failed) ++failures;
            const char *const when[] = {"at once", "after 10 more", "500ms later"};
            for (int reading = 0; reading < 3 && chain_ex; ++reading) {
                if (reading == 1)
                    for (int frame = 0; frame < 10; ++frame)
                        failures += FAILED(device->PresentEx(nullptr, nullptr, nullptr,
                                                             nullptr, 0));
                if (reading == 2) pump(500);
                UINT last = 0;
                const HRESULT counted = chain_ex->GetLastPresentCount(&last);
                /* Filled with 0xA5 bytes: a field read as zero was written,
                 * one that still holds the pattern was not (card #349). */
                D3DPRESENTSTATS stats;
                memset(&stats, 0xa5, sizeof(stats));
                const HRESULT read = chain_ex->GetPresentStats(&stats);
                if (kind) {
                    const size_t offset = record + 1 + reading * 4;
                    reference.observed[offset] = counted;
                    reference.observed[offset + 1] = counted == S_OK ? last : 0;
                    reference.observed[offset + 2] = read;
                    if (read == S_OK) {
                        reference.observed[offset + 3] =
                            stat_class(stats.PresentCount, 0xa5a5a5a5u) |
                            stat_class(stats.PresentRefreshCount, 0xa5a5a5a5u) << 2 |
                            stat_class(stats.SyncRefreshCount, 0xa5a5a5a5u) << 4 |
                            stat_class(stats.SyncQPCTime.QuadPart, 0xa5a5a5a5a5a5a5a5ull) << 6 |
                            stat_class(stats.SyncGPUTime.QuadPart, 0xa5a5a5a5a5a5a5a5ull) << 8;
                    }
                }
                printf("stats %s %s: GetLastPresentCount=0x%08lx %u GetPresentStats=0x%08lx "
                       "PresentCount=0x%08x PresentRefreshCount=0x%08x SyncRefreshCount=0x%08x "
                       "SyncQPCTime=0x%016llx SyncGPUTime=0x%016llx\n", name, when[reading],
                       static_cast<unsigned long>(counted), last,
                       static_cast<unsigned long>(read), stats.PresentCount,
                       stats.PresentRefreshCount, stats.SyncRefreshCount,
                       static_cast<unsigned long long>(stats.SyncQPCTime.QuadPart),
                       static_cast<unsigned long long>(stats.SyncGPUTime.QuadPart));
            }
            fflush(stdout);
            const DWORD last_colour = flip ? intervals[interval].flip_colour
                                           : intervals[interval].plain_colour;
            clear_and_present(device, last_colour);
            pump(700);
            shows_all(name, window, last_colour);
            if (chain_ex) chain_ex->Release();
            if (chain) chain->Release();
            release_device(device);
            DestroyWindow(window);
        }
    if (!printed_identity) d3d9_reference::print_identity(reference.identity);
    d3d->Release();
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    static const char *const steps[] = {
        "draw", "reset", "swapchain", "backbuffers", "interval", "stretch", "stretchmap",
        "query", "event", "timestamp", "occlusion", "ex", "flipex", "flipex-argb",
        "ex-alpha", "flipex-alpha", "present-stats"
    };
    D3D9Options options;
    const char *step = nullptr;
    const auto parse = [](int count, char *const *args, void *data) {
        auto &selected = *static_cast<const char **>(data);
        if (!selected) {
            for (const char *candidate : steps) {
                if (!strcmp(args[0], candidate)) {
                    selected = candidate;
                    return 1;
                }
            }
        }
        if (count > 1 && args[1][0] && strncmp(args[1], "--", 2)) {
            if (!strcmp(args[0], "--capture-reference") && !reference.capture) {
                reference.capture = args[1];
                return 2;
            }
            if (!strcmp(args[0], "--compare-reference") && !reference.compare) {
                reference.compare = args[1];
                return 2;
            }
        }
        return 0;
    };
    if (!options.parse(argc, argv, parse, &step) || !step ||
        ((reference.capture || reference.compare) && strcmp(step, "present-stats")) ||
        (reference.capture && reference.compare) ||
        ((reference.capture || reference.compare) && options.common.adapter != PROBE_OURS))
        return d3d9_setup_failure("arguments");
    adapter_kind = reference.capture ? PROBE_BASIC_RENDER : options.common.adapter;
    if (!reference.load(stats_schema, stats_values)) return d3d9_setup_failure("reference input");
    SetProcessDPIAware();
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d || FAILED(probe_d3d9_select(d3d, adapter_kind, &ordinal)) ||
        !d3d9_reference::identify(d3d, ordinal, reference.identity))
        return d3d9_setup_failure("device creation");
    d3d9_reference::print_caps(d3d, ordinal);
    MONITORINFO monitor = {};
    monitor.cbSize = sizeof(monitor);
    if (ordinal == UINT_MAX || !GetMonitorInfoW(d3d->GetAdapterMonitor(ordinal), &monitor)) {
        puts("selected adapter has no usable display monitor");
        d3d->Release();
        return d3d9_setup_failure("display monitor");
    }
    desktop = {monitor.rcMonitor.left, monitor.rcMonitor.top};
    if (!strcmp(step, "draw")) step_draw(d3d);
    else if (!strcmp(step, "reset")) step_reset(d3d);
    else if (!strcmp(step, "swapchain")) step_swapchain(d3d);
    else if (!strcmp(step, "backbuffers")) step_backbuffers(d3d);
    else if (!strcmp(step, "interval")) step_interval(d3d);
    else if (!strcmp(step, "stretch")) step_stretch(d3d);
    else if (!strcmp(step, "stretchmap")) step_stretch_map(d3d);
    else if (!strcmp(step, "query")) step_query(d3d);
    else if (!strcmp(step, "event")) step_event_query(d3d);
    else if (!strcmp(step, "timestamp")) step_timestamp(d3d);
    else if (!strcmp(step, "occlusion")) step_occlusion(d3d);
    else if (!strcmp(step, "ex")) step_ex(false);
    else if (!strcmp(step, "flipex")) step_ex(true);
    else if (!strcmp(step, "flipex-argb")) step_ex(true, D3DFMT_A8R8G8B8);
    else if (!strcmp(step, "ex-alpha")) step_alpha(false);
    else if (!strcmp(step, "flipex-alpha")) step_alpha(true);
    else step_present_stats();
    if (strcmp(step, "present-stats"))
        d3d9_reference::check_device(reference.identity, adapter_kind == PROBE_BASIC_RENDER);
    d3d->Release();
    if (reference_unavailable) return d3d9_setup_failure("device creation");
    if (reference.compare) {
        for (size_t i = 0; i < reference.expected.size(); ++i) {
            if (reference.observed[i] == reference.expected[i]) continue;
            printf("reference mismatch chain=%zu slot=%zu expected=0x%08lx got=0x%08lx\n",
                   i / 13, i % 13, reference.expected[i], reference.observed[i]);
            ++failures;
        }
    }
    if (!failures && !reference.save(stats_schema, stats_values))
        return d3d9_setup_failure("reference output");
    printf("%s %s failures=%u\n", failures ? "FAIL" : "PASS", step, failures);
    return d3d9_verdict("window ops", !failures);
}
