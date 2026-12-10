/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <vector>
#include <wrl/client.h>
#include <osvgpu/wire.h>

using Microsoft::WRL::ComPtr;

static HCURSOR test_cursor;

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_SETCURSOR) {
        SetCursor(test_cursor);
        return TRUE;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

static bool wait_for_pointer(IDXGIOutputDuplication *dup, POINT expected, bool need_shape)
{
    bool got_shape = !need_shape;
    bool got_position = false;
    const ULONGLONG deadline = GetTickCount64() + 3000;
    while (GetTickCount64() < deadline) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        DXGI_OUTDUPL_FRAME_INFO frame{};
        ComPtr<IDXGIResource> desktop;
        const HRESULT result = dup->AcquireNextFrame(80, &frame, desktop.GetAddressOf());
        if (result == DXGI_ERROR_WAIT_TIMEOUT)
            continue;
        if (FAILED(result)) {
            std::printf("AcquireNextFrame hr=0x%08lx\n", static_cast<unsigned long>(result));
            return false;
        }
        if (frame.LastMouseUpdateTime.QuadPart && frame.PointerPosition.Visible &&
            frame.PointerPosition.Position.x == expected.x &&
            frame.PointerPosition.Position.y == expected.y)
            got_position = true;
        if (!got_shape && frame.PointerShapeBufferSize) {
            std::vector<BYTE> pixels(frame.PointerShapeBufferSize);
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
            UINT used = 0;
            const HRESULT status = dup->GetFramePointerShape(static_cast<UINT>(pixels.size()),
                pixels.data(), &used, &shape);
            const bool mono = shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
            if (SUCCEEDED(status) && used <= pixels.size() &&
                shape.Pitch >= (mono ? 4u : 128u) && used / shape.Pitch >= shape.Height &&
                shape.Width == 32 && !shape.HotSpot.x && !shape.HotSpot.y &&
                ((mono && shape.Height == 64) ||
                 ((shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR ||
                   shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR) && shape.Height == 32))) {
                got_shape = true;
                std::printf("PointerShape type=%u size=%ux%u pitch=%u bytes=%u\n",
                    shape.Type, shape.Width, shape.Height, shape.Pitch, used);
            }
        }
        desktop.Reset();
        if (FAILED(dup->ReleaseFrame()))
            return false;
        if (got_shape && got_position) {
            std::printf("PointerPosition x=%ld y=%ld visible=1\n", expected.x, expected.y);
            return true;
        }
    }
    std::printf("Pointer timeout expected=%ld,%ld position=%u shape=%u\n",
        expected.x, expected.y, got_position, got_shape);
    return false;
}

static bool probe()
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))))
        return false;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<IDXGIOutput> output;
    DXGI_OUTPUT_DESC monitor{};
    for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a) {
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || desc.VendorId != 0x10de ||
            desc.DeviceId != OSVGPU_PCI_DEVICE_W11_04)
            continue;
        for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o)
            if (SUCCEEDED(output->GetDesc(&monitor)) && monitor.AttachedToDesktop &&
                monitor.Rotation == DXGI_MODE_ROTATION_IDENTITY)
                break;
        if (output)
            break;
    }
    if (!adapter || !output) {
        std::puts("No active unrotated OSVGPU output");
        return false;
    }
    ComPtr<IDXGIOutput1> output1;
    ComPtr<ID3D11Device> device;
    ComPtr<IDXGIOutputDuplication> dup;
    HRESULT status = output.As(&output1);
    if (SUCCEEDED(status))
        status = D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            device.GetAddressOf(), nullptr, nullptr);
    if (SUCCEEDED(status))
        status = output1->DuplicateOutput(device.Get(), dup.GetAddressOf());
    if (FAILED(status)) {
        std::printf("DuplicateOutput setup hr=0x%08lx\n", static_cast<unsigned long>(status));
        return false;
    }

    BYTE and_mask[32 * 4]{}, xor_mask[32 * 4]{};
    for (unsigned row = 0; row < 32; ++row)
        xor_mask[row * 4 + row / 8] = static_cast<BYTE>(0x80u >> (row % 8));
    HINSTANCE instance = GetModuleHandleW(nullptr);
    test_cursor = CreateCursor(instance, 0, 0, 32, 32, and_mask, xor_mask);
    if (!test_cursor)
        return false;
    WNDCLASSW cls{};
    cls.hInstance = instance;
    cls.lpfnWndProc = window_proc;
    cls.lpszClassName = L"OSVGPUCursorProbe";
    cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    const RECT &screen = monitor.DesktopCoordinates;
    HWND window = RegisterClassW(&cls) ? CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        cls.lpszClassName, L"Cursor probe", WS_POPUP | WS_VISIBLE,
        screen.left + 32, screen.top + 32, 150, 100, nullptr, nullptr, instance, nullptr) : nullptr;
    POINT saved{};
    const BOOL restore_position = GetCursorPos(&saved);
    HCURSOR saved_cursor = GetCursor();
    bool passed = false;
    if (window) {
        UpdateWindow(window);
        const POINT first{48, 48}, second{96, 72};
        SetCursor(test_cursor);
        passed = SetCursorPos(screen.left + first.x, screen.top + first.y) &&
            wait_for_pointer(dup.Get(), first, true) &&
            SetCursorPos(screen.left + second.x, screen.top + second.y) &&
            wait_for_pointer(dup.Get(), second, false);
        DestroyWindow(window);
    }
    SetCursor(saved_cursor);
    if (restore_position)
        SetCursorPos(saved.x, saved.y);
    DestroyCursor(test_cursor);
    return passed;
}

int main()
{
    SetProcessDPIAware();
    const bool passed = probe();
    std::printf("DESKTOP_CURSOR=%s\n", passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}
