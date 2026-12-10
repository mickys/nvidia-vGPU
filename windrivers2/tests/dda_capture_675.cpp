/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <osvgpu/wire.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

using Microsoft::WRL::ComPtr;

static constexpr unsigned frame_count = 60;
static constexpr int marker_width = 64, marker_height = 48;
static constexpr uint32_t backdrop = 0x103860;
static constexpr uint32_t colors[] = {0xe53060, 0x30e593};
static constexpr POINT marker_position[] = {{48, 48}, {160, 48}};
static constexpr POINT pointer_position[] = {{32, 132}, {188, 132}};
static HCURSOR marker_cursor;
static LARGE_INTEGER qpc_frequency;

struct Steps {
    unsigned frame = 0, attempt = 0;
    template<class Call>
    HRESULT run(const char *name, Call call, double *elapsed = nullptr) const
    {
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        const HRESULT result = call();
        QueryPerformanceCounter(&end);
        const double ms = 1000.0 * (end.QuadPart - start.QuadPart) / qpc_frequency.QuadPart;
        if (elapsed)
            *elapsed = ms;
        std::printf("STEP frame=%u attempt=%u %s hr=0x%08lx ms=%.4f\n",
            frame, attempt, name, static_cast<unsigned long>(result), ms);
        return result;
    }
};

static HRESULT win32_status(BOOL ok)
{
    if (ok)
        return S_OK;
    const DWORD error = GetLastError();
    return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

static LRESULT CALLBACK marker_window(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_SETCURSOR) {
        SetCursor(marker_cursor);
        return TRUE;
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        const auto color = static_cast<uint32_t>(GetWindowLongPtrW(window, GWLP_USERDATA));
        const HBRUSH brush = CreateSolidBrush(RGB(color >> 16, color >> 8, color));
        FillRect(dc, &paint.rcPaint, brush);
        DeleteObject(brush);
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

struct DesktopWindows {
    HWND background = nullptr, marker = nullptr;
    POINT saved_pointer{};
    bool restore_pointer = false;
    HCURSOR saved_cursor = nullptr;

    ~DesktopWindows()
    {
        if (marker) DestroyWindow(marker);
        if (background) DestroyWindow(background);
        if (marker_cursor) {
            SetCursor(saved_cursor);
            if (restore_pointer) SetCursorPos(saved_pointer.x, saved_pointer.y);
            DestroyCursor(marker_cursor);
        }
    }

    HRESULT open(const RECT &output)
    {
        restore_pointer = GetCursorPos(&saved_pointer) != FALSE;
        saved_cursor = GetCursor();
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        BYTE and_mask[32 * 4]{}, xor_mask[32 * 4]{};
        for (unsigned y = 0; y < 32; ++y)
            xor_mask[y * 4 + y / 8] = static_cast<BYTE>(0x80u >> (y % 8));
        marker_cursor = CreateCursor(instance, 0, 0, 32, 32, and_mask, xor_mask);
        if (!marker_cursor) return win32_status(FALSE);
        WNDCLASSW cls{};
        cls.lpfnWndProc = marker_window;
        cls.hInstance = instance;
        cls.lpszClassName = L"OSVGPUDdaCapture675";
        if (!RegisterClassW(&cls)) return win32_status(FALSE);
        const DWORD ex = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
        background = CreateWindowExW(ex, cls.lpszClassName, L"Capture backdrop", WS_POPUP,
            output.left + 16, output.top + 16, 252, 168, nullptr, nullptr, instance, nullptr);
        if (!background) return win32_status(FALSE);
        marker = CreateWindowExW(ex, cls.lpszClassName, L"Capture marker", WS_POPUP,
            output.left + marker_position[0].x, output.top + marker_position[0].y,
            marker_width, marker_height, nullptr, nullptr, instance, nullptr);
        if (!marker) return win32_status(FALSE);
        SetWindowLongPtrW(background, GWLP_USERDATA, backdrop);
        ShowWindow(background, SW_SHOWNOACTIVATE);
        UpdateWindow(background);
        return S_OK;
    }

    HRESULT move(const RECT &output, unsigned phase)
    {
        const POINT p = marker_position[phase];
        SetWindowLongPtrW(marker, GWLP_USERDATA, colors[phase]);
        if (!SetWindowPos(marker, HWND_TOPMOST, output.left + p.x, output.top + p.y,
                marker_width, marker_height, SWP_NOACTIVATE | SWP_SHOWWINDOW) ||
            !RedrawWindow(marker, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW))
            return win32_status(FALSE);
        return S_OK;
    }
};

static void pump()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

struct Capture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    ComPtr<ID3D11Texture2D> snapshot, staging;
    DXGI_OUTPUT_DESC output{};
    DXGI_OUTDUPL_DESC info{};

    bool open(const Steps &s)
    {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(s.run("CreateDXGIFactory1", [&] {
            return CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
        }))) return false;
        ComPtr<IDXGIAdapter1> adapter;
        bool found = false;
        for (UINT i = 0; i < 32; ++i) {
            if (FAILED(s.run("EnumAdapters1", [&] {
                return factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf());
            }))) break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(s.run("GetAdapterDesc1", [&] { return adapter->GetDesc1(&desc); })))
                return false;
            if (desc.VendorId == 0x10de && desc.DeviceId == OSVGPU_PCI_DEVICE_W11_04) {
                found = true;
                break;
            }
        }
        if (FAILED(s.run("SelectOSVGPUAdapter", [&] { return found ? S_OK : DXGI_ERROR_NOT_FOUND; })))
            return false;
        ComPtr<IDXGIOutput> out;
        ComPtr<IDXGIOutput1> out1;
        if (FAILED(s.run("EnumOutputs0", [&] { return adapter->EnumOutputs(0, out.GetAddressOf()); })) ||
            FAILED(s.run("GetOutputDesc", [&] { return out->GetDesc(&output); })) ||
            FAILED(s.run("QueryOutput1", [&] { return out.As(&out1); })) ||
            FAILED(s.run("CreateD3D11Device", [&] {
                return D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
                    D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                    device.GetAddressOf(), nullptr, context.GetAddressOf());
            })) ||
            FAILED(s.run("DuplicateOutput", [&] {
                return out1->DuplicateOutput(device.Get(), duplication.GetAddressOf());
            })))
            return false;
        if (FAILED(s.run("CheckOutputDesc", [&] {
            duplication->GetDesc(&info);
            return output.AttachedToDesktop && info.Rotation == DXGI_MODE_ROTATION_IDENTITY &&
                output.DesktopCoordinates.right - output.DesktopCoordinates.left >= 268 &&
                output.DesktopCoordinates.bottom - output.DesktopCoordinates.top >= 184 &&
                info.ModeDesc.Width >= 268 && info.ModeDesc.Height >= 184 &&
                info.ModeDesc.Format == DXGI_FORMAT_B8G8R8A8_UNORM ? S_OK : E_FAIL;
        }))) return false;
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = info.ModeDesc.Width;
        desc.Height = info.ModeDesc.Height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(s.run("CreatePrivateSnapshot", [&] {
            return device->CreateTexture2D(&desc, nullptr, snapshot.GetAddressOf());
        }))) return false;
        desc.Width = 2;
        desc.Height = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        return SUCCEEDED(s.run("CreateReadback", [&] {
            return device->CreateTexture2D(&desc, nullptr, staging.GetAddressOf());
        }));
    }
};

static bool valid_rect(const RECT &r, UINT width, UINT height)
{
    return r.left >= 0 && r.top >= 0 && r.left < r.right && r.top < r.bottom &&
        static_cast<UINT>(r.right) <= width && static_cast<UINT>(r.bottom) <= height;
}

struct Metadata {
    uint64_t dirty_count = 0, move_count = 0;
    bool marker_shape = false;
    bool positions[2]{};

    HRESULT update(const Steps &s, Capture &cap, const DXGI_OUTDUPL_FRAME_INFO &frame)
    {
        const UINT bytes = frame.TotalMetadataBufferSize;
        const UINT width = cap.info.ModeDesc.Width, height = cap.info.ModeDesc.Height;
        if (bytes) {
            std::vector<DXGI_OUTDUPL_MOVE_RECT> moves(bytes / sizeof(DXGI_OUTDUPL_MOVE_RECT) + 1);
            std::vector<RECT> dirty(bytes / sizeof(RECT) + 1);
            UINT moves_used = 0, dirty_used = 0;
            HRESULT hr = s.run("GetFrameMoveRects", [&] {
                return cap.duplication->GetFrameMoveRects(bytes, moves.data(), &moves_used);
            });
            if (FAILED(hr)) return hr;
            hr = s.run("GetFrameDirtyRects", [&] {
                return cap.duplication->GetFrameDirtyRects(bytes, dirty.data(), &dirty_used);
            });
            if (FAILED(hr)) return hr;
            hr = s.run("CheckDirtyMoveBounds", [&] {
                if (moves_used > bytes || dirty_used > bytes - moves_used ||
                    moves_used % sizeof(moves[0]) || dirty_used % sizeof(dirty[0]))
                    return E_FAIL;
                for (size_t i = 0; i < moves_used / sizeof(moves[0]); ++i) {
                    const auto &m = moves[i];
                    const RECT &r = m.DestinationRect;
                    if (!valid_rect(r, width, height) || m.SourcePoint.x < 0 ||
                        m.SourcePoint.y < 0 ||
                        static_cast<int64_t>(m.SourcePoint.x) + r.right - r.left > width ||
                        static_cast<int64_t>(m.SourcePoint.y) + r.bottom - r.top > height)
                        return E_FAIL;
                }
                for (size_t i = 0; i < dirty_used / sizeof(dirty[0]); ++i)
                    if (!valid_rect(dirty[i], width, height))
                        return E_FAIL;
                move_count += moves_used / sizeof(moves[0]);
                dirty_count += dirty_used / sizeof(dirty[0]);
                return S_OK;
            });
            if (FAILED(hr)) return hr;
        }
        if (frame.LastMouseUpdateTime.QuadPart && frame.PointerPosition.Visible) {
            for (unsigned i = 0; i < 2; ++i)
                if (frame.PointerPosition.Position.x == pointer_position[i].x &&
                    frame.PointerPosition.Position.y == pointer_position[i].y)
                    positions[i] = true;
        }
        if (frame.PointerShapeBufferSize) {
            std::vector<BYTE> pixels(frame.PointerShapeBufferSize);
            UINT used = 0;
            DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
            HRESULT hr = s.run("GetFramePointerShape", [&] {
                return cap.duplication->GetFramePointerShape(frame.PointerShapeBufferSize,
                    pixels.data(), &used, &shape);
            });
            if (FAILED(hr)) return hr;
            hr = s.run("CheckPointerShape", [&] {
                const bool mono = shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MONOCHROME;
                const bool color = shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR ||
                    shape.Type == DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR;
                if ((!color && !mono) || !shape.Width || !shape.Height || (mono && (shape.Height & 1u)) ||
                    shape.Pitch < (mono ? (static_cast<uint64_t>(shape.Width) + 7) / 8 :
                        static_cast<uint64_t>(shape.Width) * 4) ||
                    static_cast<uint64_t>(shape.Pitch) * shape.Height > used ||
                    used > frame.PointerShapeBufferSize)
                    return E_FAIL;
                marker_shape |= shape.Width == 32 && shape.Height == (mono ? 64u : 32u) &&
                    !shape.HotSpot.x && !shape.HotSpot.y;
                return S_OK;
            });
            if (FAILED(hr)) return hr;
        }
        return S_OK;
    }
};

struct Timing {
    double acquire = 0, snapshot = 0, map = 0;
};

static HRESULT inspect(const Steps &s, Capture &cap, IDXGIResource *resource,
    unsigned phase, Timing &time)
{
    ComPtr<ID3D11Texture2D> texture;
    HRESULT hr = s.run("QueryFrameTexture", [&] { return resource->QueryInterface(IID_PPV_ARGS(&texture)); });
    if (FAILED(hr)) return hr;
    hr = s.run("CheckFrameTexture", [&] {
        D3D11_TEXTURE2D_DESC desc{};
        texture->GetDesc(&desc);
        return desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM &&
            desc.Width == cap.info.ModeDesc.Width && desc.Height == cap.info.ModeDesc.Height &&
            desc.MipLevels == 1 && desc.ArraySize == 1 && desc.SampleDesc.Count == 1 ? S_OK : E_FAIL;
    });
    if (FAILED(hr)) return hr;

    hr = s.run("CopyResource", [&] {
        cap.context->CopyResource(cap.snapshot.Get(), texture.Get());
        return cap.device->GetDeviceRemovedReason();
    }, &time.snapshot);
    if (FAILED(hr)) return hr;
    for (unsigned x = 0; x < 2; ++x) {
        const POINT p = marker_position[phase ^ x];
        const D3D11_BOX box{static_cast<UINT>(p.x + marker_width / 2),
            static_cast<UINT>(p.y + marker_height / 2), 0,
            static_cast<UINT>(p.x + marker_width / 2 + 1),
            static_cast<UINT>(p.y + marker_height / 2 + 1), 1};
        hr = s.run(x ? "CopyVacatedPixel" : "CopyMarkerPixel", [&] {
            cap.context->CopySubresourceRegion(cap.staging.Get(), 0, x, 0, 0,
                cap.snapshot.Get(), 0, &box);
            return cap.device->GetDeviceRemovedReason();
        });
        if (FAILED(hr)) return hr;
    }
    D3D11_MAPPED_SUBRESOURCE mapped{};
    hr = s.run("MapRead", [&] {
        return cap.context->Map(cap.staging.Get(), 0, D3D11_MAP_READ, 0, &mapped);
    }, &time.map);
    if (FAILED(hr)) return hr;
    uint32_t pixels[2]{};
    const bool readable = mapped.pData && mapped.RowPitch >= sizeof(pixels);
    if (readable) std::memcpy(pixels, mapped.pData, sizeof(pixels));
    hr = s.run("Unmap", [&] {
        cap.context->Unmap(cap.staging.Get(), 0);
        return cap.device->GetDeviceRemovedReason();
    });
    if (FAILED(hr)) return hr;
    return s.run("CheckMarkerAndVacatedPixel", [&] {
        if (!readable)
            return E_FAIL;
        return (pixels[0] & 0x00ffffff) == colors[phase] &&
            (pixels[1] & 0x00ffffff) == backdrop ? S_OK : S_FALSE;
    });
}

static void report_timing(const char *name, const std::array<Timing, frame_count> &times,
    double Timing::*field)
{
    std::array<double, frame_count> sorted{};
    for (unsigned i = 0; i < times.size(); ++i)
        sorted[i] = times[i].*field;
    std::sort(sorted.begin(), sorted.end());
    std::printf("TIMING %s hr=0x00000000 n=%u p50_ms=%.4f p95_ms=%.4f max_ms=%.4f\n",
        name, frame_count, (sorted[29] + sorted[30]) / 2, sorted[56], sorted.back());
}

static bool run()
{
    Steps s;
    Capture cap;
    DesktopWindows windows;
    if (!cap.open(s) || FAILED(s.run("CreateMarkerWindows", [&] {
        return windows.open(cap.output.DesktopCoordinates);
    }))) return false;

    std::array<Timing, frame_count> times{};
    Metadata metadata;
    const RECT &output = cap.output.DesktopCoordinates;
    const auto deadline = GetTickCount64() + 45000;
    for (unsigned i = 0; i < frame_count; ++i) {
        const unsigned phase = i & 1u;
        s = {i + 1, 0};
        if (FAILED(s.run("MoveMarker", [&] { return windows.move(output, phase); })) ||
            FAILED(s.run("MovePointer", [&] {
                SetCursor(marker_cursor);
                return win32_status(SetCursorPos(output.left + pointer_position[phase].x,
                    output.top + pointer_position[phase].y));
            })) ||
            FAILED(s.run("DwmFlush", [] { return DwmFlush(); })))
            return false;
        bool matched = false;
        for (s.attempt = 1; s.attempt <= 12 && GetTickCount64() < deadline; ++s.attempt) {
            pump();
            DXGI_OUTDUPL_FRAME_INFO frame{};
            ComPtr<IDXGIResource> desktop;
            Timing time;
            HRESULT hr = s.run("AcquireNextFrame", [&] {
                return cap.duplication->AcquireNextFrame(80, &frame, desktop.GetAddressOf());
            }, &time.acquire);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
            if (FAILED(hr)) return false;
            hr = metadata.update(s, cap, frame);
            if (SUCCEEDED(hr))
                hr = inspect(s, cap, desktop.Get(), phase, time);
            desktop.Reset();
            const HRESULT released = s.run("ReleaseFrame", [&] { return cap.duplication->ReleaseFrame(); });
            if (FAILED(hr) || FAILED(released)) return false;
            if (hr == S_OK) {
                times[i] = time;
                matched = true;
                break;
            }
        }
        if (FAILED(s.run("ConfirmFrame", [&] { return matched ? S_OK : DXGI_ERROR_WAIT_TIMEOUT; })))
            return false;
    }
    const HRESULT status = metadata.dirty_count && metadata.marker_shape &&
        metadata.positions[0] && metadata.positions[1] ? S_OK : E_FAIL;
    std::printf("METADATA hr=0x%08lx dirty=%llu moves=%llu cursor_shape=%u cursor_position_a=%u cursor_position_b=%u\n",
        static_cast<unsigned long>(status), static_cast<unsigned long long>(metadata.dirty_count),
        static_cast<unsigned long long>(metadata.move_count), metadata.marker_shape,
        metadata.positions[0], metadata.positions[1]);
    report_timing("AcquireNextFrame", times, &Timing::acquire);
    report_timing("CopyResource", times, &Timing::snapshot);
    report_timing("MapRead", times, &Timing::map);
    return status == S_OK;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDPIAware();
    const bool passed = QueryPerformanceFrequency(&qpc_frequency) && run();
    std::printf("DDA_CAPTURE_675=%s\n", passed ? "PASS" : "FAIL");
    return passed ? 0 : 1;
}
