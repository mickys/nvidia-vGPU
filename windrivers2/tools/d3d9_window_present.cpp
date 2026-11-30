// SPDX-License-Identifier: MIT
// Guest check for a windowed D3D9 HAL Present (notes/d3d9-windowed-present.md).
// Clears the back buffer to a few colours, presents each into a visible window
// on the vGPU adapter and reads the window back from the screen. Run as the
// logged-on user with a UMD built with OSVGPU_INTERNAL_D3D9_HAL=1.
//   x86_64-w64-mingw32-g++-posix -O2 -Wall -Werror -static -o d3d9_window_present.exe
//       tools/d3d9_window_present.cpp -ld3d9 -lgdi32 -luser32
#include <windows.h>
#include <d3d9.h>
#include <stdio.h>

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

// Pixels of the screen rectangle that differ from rgb.
static UINT screen_mismatches(POINT origin, int width, int height, DWORD rgb, DWORD *first)
{
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    void *bits = nullptr;
    HDC screen = GetDC(nullptr), memory = CreateCompatibleDC(screen);
    HBITMAP bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    UINT bad = width * height;
    *first = 0;
    if (bitmap) {
        HGDIOBJ old = SelectObject(memory, bitmap);
        if (BitBlt(memory, 0, 0, width, height, screen, origin.x, origin.y,
                   SRCCOPY | CAPTUREBLT)) {
            GdiFlush();
            const DWORD *pixels = static_cast<const DWORD *>(bits);
            *first = pixels[0] & 0xffffffu;
            bad = 0;
            for (int i = 0; i < width * height; ++i)
                bad += (pixels[i] & 0xffffffu) != rgb;
        }
        SelectObject(memory, old);
        DeleteObject(bitmap);
    }
    DeleteDC(memory);
    ReleaseDC(nullptr, screen);
    return bad;
}

int main()
{
    const int width = 320, height = 240;
    SetProcessDPIAware();
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (!d3d) return 2;
    UINT ordinal = UINT_MAX;
    for (UINT i = 0; i < d3d->GetAdapterCount(); ++i) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(i, 0, &id)) && id.VendorId == 0x10de)
            ordinal = i;
    }
    MONITORINFO monitor = {};
    monitor.cbSize = sizeof(monitor);
    if (ordinal == UINT_MAX || !GetMonitorInfoW(d3d->GetAdapterMonitor(ordinal), &monitor)) {
        puts("no vGPU adapter");
        return 2;
    }
    WNDCLASSW cls = {};
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsvgpuD3D9Present";
    RegisterClassW(&cls);
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"d3d9 present",
        WS_POPUP | WS_VISIBLE, monitor.rcMonitor.left + 40, monitor.rcMonitor.top + 40,
        width, height, nullptr, nullptr, cls.hInstance, nullptr);
    if (!window) return 2;
    pump(1000);
    // Control: the capture must see what GDI paints into this window.
    {
        HDC paint = GetDC(window);
        RECT all = {0, 0, width, height};
        HBRUSH brush = CreateSolidBrush(RGB(255, 0, 255));
        FillRect(paint, &all, brush);
        DeleteObject(brush);
        ReleaseDC(window, paint);
        pump(700);
        POINT at = {0, 0};
        ClientToScreen(window, &at);
        DWORD first = 0;
        const UINT bad = screen_mismatches(at, width, height, 0xff00ff, &first);
        printf("GDI control at %ld,%ld first=%06lx mismatches=%u\n", at.x, at.y,
               static_cast<unsigned long>(first), bad);
    }
    D3DPRESENT_PARAMETERS parameters = {};
    parameters.Windowed = TRUE;
    parameters.SwapEffect = D3DSWAPEFFECT_DISCARD;
    parameters.BackBufferFormat = D3DFMT_X8R8G8B8;
    parameters.BackBufferWidth = width;
    parameters.BackBufferHeight = height;
    parameters.BackBufferCount = 1;
    parameters.hDeviceWindow = window;
    parameters.PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    IDirect3DDevice9 *device = nullptr;
    HRESULT status = d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL, window,
        D3DCREATE_SOFTWARE_VERTEXPROCESSING, &parameters, &device);
    printf("CreateDevice=0x%08lx\n", static_cast<unsigned long>(status));
    if (FAILED(status)) return 1;
    POINT origin = {0, 0};
    ClientToScreen(window, &origin);
    const DWORD colours[] = {0xff0000, 0x123456, 0x00c8ff, 0x40c020};
    int passed = 0, total = 0;
    for (DWORD colour : colours) {
        DWORD first = 0;
        const UINT before = screen_mismatches(origin, width, height, colour, &first);
        const HRESULT cleared = device->Clear(0, nullptr, D3DCLEAR_TARGET,
            0xff000000u | colour, 1.0f, 0);
        HRESULT presented = E_FAIL;
        // A few frames: a discard chain may be composed one frame late.
        for (int frame = 0; frame < 3 && SUCCEEDED(cleared); ++frame) {
            if (frame)
                device->Clear(0, nullptr, D3DCLEAR_TARGET, 0xff000000u | colour, 1.0f, 0);
            presented = device->Present(nullptr, nullptr, nullptr, nullptr);
            pump(50);
        }
        pump(700);
        const UINT bad = screen_mismatches(origin, width, height, colour, &first);
        printf("colour=%06lx Clear=0x%08lx Present=0x%08lx screen first=%06lx "
               "mismatches=%u of %d (before present %u)\n",
               static_cast<unsigned long>(colour), static_cast<unsigned long>(cleared),
               static_cast<unsigned long>(presented), static_cast<unsigned long>(first),
               bad, width * height, before);
        passed += SUCCEEDED(cleared) && SUCCEEDED(presented) && bad == 0 && before != 0;
        ++total;
    }
    const ULONG left = device->Release();
    d3d->Release();
    DestroyWindow(window);
    printf("DeviceRelease=%lu\nResult=%s %d/%d\n", left,
           passed == total ? "PASS" : "FAIL", passed, total);
    return passed == total ? 0 : 1;
}
