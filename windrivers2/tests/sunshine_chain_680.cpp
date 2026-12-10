/* SPDX-License-Identifier: GPL-3.0-only */
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dxgi1_5.h>
#include <wrl/client.h>
#include <osvgpu/wire.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static constexpr UINT width = 1920, height = 1080, frames = 120;

struct Trace {
    LONGLONG frequency;
    UINT frame = 0;
    std::map<std::string, std::vector<double>> samples;

    template<class Call>
    HRESULT step(const char *name, Call call)
    {
        LARGE_INTEGER start{}, end{};
        QueryPerformanceCounter(&start);
        const HRESULT hr = call();
        QueryPerformanceCounter(&end);
        const double ms = 1000. * (end.QuadPart - start.QuadPart) / frequency;
        std::printf("STAGE frame=%u %s hr=0x%08lx ms=%.4f\n",
            frame, name, static_cast<unsigned long>(hr), ms);
        if (frame && hr == S_OK)
            samples[name].push_back(ms);
        return hr;
    }

    void report()
    {
        for (auto &[name, values] : samples) {
            std::sort(values.begin(), values.end());
            const size_t n = values.size();
            std::printf("TIMING %s hr=0x00000000 n=%zu p50_ms=%.4f p95_ms=%.4f max_ms=%.4f\n",
                name.c_str(), n, (values[(n - 1) / 2] + values[n / 2]) * .5,
                values[(95 * n + 99) / 100 - 1], values.back());
        }
    }
};

static HRESULT win32_hr(BOOL success)
{
    if (success) return S_OK;
    const DWORD error = GetLastError();
    return error ? HRESULT_FROM_WIN32(error) : E_FAIL;
}

enum class Mode { desktop, dup1, software_nv12, software_planes };

static bool desktop_mode(Mode mode)
{
    return mode == Mode::desktop || mode == Mode::dup1;
}

struct ShaderText { const char *path, *text; };
#include "sunshine_chain_680_hlsl.inc"

struct SunshineIncludes final : ID3DInclude {
    HRESULT STDMETHODCALLTYPE Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID *data, UINT *bytes) override
    {
        for (const auto &source : sunshine_sources) {
            if (std::strcmp(source.path, name) == 0) {
                *data = source.text;
                *bytes = static_cast<UINT>(std::strlen(source.text));
                return S_OK;
            }
        }
        return HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND);
    }
    HRESULT STDMETHODCALLTYPE Close(LPCVOID) override { return S_OK; }
};

static HRESULT compile(unsigned which, bool vertex, D3D_FEATURE_LEVEL level, ID3DBlob **out)
{
    const auto &source = sunshine_sources[which];
    const bool sm5 = level >= D3D_FEATURE_LEVEL_11_0;
    const char *model = vertex ? (sm5 ? "vs_5_0" : "vs_4_0") : (sm5 ? "ps_5_0" : "ps_4_0");
    SunshineIncludes includes;
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(source.text, std::strlen(source.text), source.path, nullptr,
        &includes, vertex ? "main_vs" : "main_ps", model, D3DCOMPILE_OPTIMIZATION_LEVEL3,
        0, out, errors.GetAddressOf());
    if (FAILED(hr) && errors)
        std::fputs(static_cast<const char *>(errors->GetBufferPointer()), stderr);
    return hr;
}

static HCURSOR create_color_cursor()
{
    BITMAPINFO dib{};
    dib.bmiHeader.biSize = sizeof(dib.bmiHeader);
    dib.bmiHeader.biWidth = 32;
    dib.bmiHeader.biHeight = -32;
    dib.bmiHeader.biPlanes = 1;
    dib.bmiHeader.biBitCount = 32;
    void *pixels = nullptr;
    const HBITMAP color = CreateDIBSection(nullptr, &dib, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (!color) return nullptr;

    const std::array<BYTE, 32 * 4> and_mask{};
    const HBITMAP mask = CreateBitmap(32, 32, 1, 1, and_mask.data());
    for (unsigned y = 0; y < 32; ++y)
        for (unsigned x = 0; x < 32; ++x)
            static_cast<uint32_t *>(pixels)[y * 32 + x] = x < y ? 0xff26ba58u : 0xffdb3450u;

    ICONINFO info{};
    info.hbmColor = color;
    info.hbmMask = mask;
    const HCURSOR cursor = mask ? CreateIconIndirect(&info) : nullptr;
    if (mask) DeleteObject(mask);
    DeleteObject(color);
    return cursor;
}

static LRESULT CALLBACK marker_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
{
    if (message == WM_SETCURSOR) {
        const auto cursor = static_cast<HCURSOR>(GetPropW(window, L"OSVGPUColorCursor"));
        if (cursor) {
            SetCursor(cursor);
            return TRUE;
        }
    }
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window, &paint);
        SetDCBrushColor(dc, static_cast<COLORREF>(GetWindowLongPtrW(window, GWLP_USERDATA)));
        FillRect(dc, &paint.rcPaint, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
        EndPaint(window, &paint);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

struct Source {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    D3D_FEATURE_LEVEL level{};
    DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM;
    LONGLONG last_present = 0;
    HWND marker = nullptr;
    bool held = false;
    bool check_pointer = false, restore_pointer = false;
    HCURSOR cursor = nullptr, saved_cursor = nullptr;
    POINT saved_pointer{}, marker_origin{};
    UINT color_shapes = 0;
    std::vector<BYTE> pointer_shape;
    std::vector<uint32_t> input;

    ~Source()
    {
        if (held) duplication->ReleaseFrame();
        if (marker) {
            if (cursor) RemovePropW(marker, L"OSVGPUColorCursor");
            DestroyWindow(marker);
        }
        if (cursor) {
            SetCursor(saved_cursor);
            if (restore_pointer) SetCursorPos(saved_pointer.x, saved_pointer.y);
            DestroyIcon(cursor);
        }
    }

    bool open(Trace &trace, Mode mode)
    {
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<IDXGIOutput1> output;
        RECT screen{};
        if (desktop_mode(mode)) {
            ComPtr<IDXGIFactory1> factory;
            if (FAILED(trace.step("CreateFactory", [&] {
                return CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()));
            }))) return false;
            const HRESULT selected = trace.step("SelectOSVGPUAdapter", [&] {
                for (UINT i = 0; i < 32; ++i) {
                    const HRESULT hr = factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf());
                    if (FAILED(hr)) return hr;
                    DXGI_ADAPTER_DESC1 desc{};
                    if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.VendorId == 0x10de &&
                        desc.DeviceId == OSVGPU_PCI_DEVICE_W11_04)
                        return S_OK;
                }
                return DXGI_ERROR_NOT_FOUND;
            });
            if (FAILED(selected)) return false;
            ComPtr<IDXGIOutput> out;
            DXGI_OUTPUT_DESC desc{};
            if (FAILED(trace.step("EnumOutput0", [&] { return adapter->EnumOutputs(0, out.GetAddressOf()); })) ||
                FAILED(trace.step("QueryOutput1", [&] { return out.As(&output); })) ||
                FAILED(trace.step("GetOutputDesc", [&] { return out->GetDesc(&desc); })))
                return false;
            screen = desc.DesktopCoordinates;
        }

        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0,
        };
        /* Wine's software Mesa backend can exercise the same SM4 shaders as
         * a guest which negotiates FL10.x. */
        const unsigned skip = mode == Mode::software_planes ? 1u : 0u;
        if (FAILED(trace.step("CreateD3D11Device", [&] {
            return D3D11CreateDevice(adapter.Get(),
                desktop_mode(mode) ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE,
                nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels + skip,
                static_cast<UINT>(std::size(levels)) - skip, D3D11_SDK_VERSION,
                device.GetAddressOf(), &level, context.GetAddressOf());
        }))) return false;
        std::printf("DEVICE hr=0x00000000 feature_level=0x%x\n", level);
        if (!desktop_mode(mode)) {
            input.resize(width * height);
            return true;
        }

        check_pointer = mode == Mode::dup1;
        if (check_pointer) {
            ComPtr<IDXGIOutput5> output5;
            constexpr DXGI_FORMAT requested[] = {
                DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_B8G8R8A8_UNORM,
            };
            if (FAILED(trace.step("QueryOutput5", [&] { return output.As(&output5); })) ||
                FAILED(trace.step("DuplicateOutput1", [&] {
                    return output5->DuplicateOutput1(device.Get(), 0, ARRAYSIZE(requested),
                        requested, duplication.GetAddressOf());
                }))) return false;
        } else if (FAILED(trace.step("DuplicateOutput", [&] {
            return output->DuplicateOutput(device.Get(), duplication.GetAddressOf());
        }))) return false;
        DXGI_OUTDUPL_DESC desc{};
        duplication->GetDesc(&desc);
        format = desc.ModeDesc.Format;
        const bool hdr = format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        if (FAILED(trace.step("Check1080pFormat", [&] {
            return desc.ModeDesc.Width == width && desc.ModeDesc.Height == height &&
                (format == DXGI_FORMAT_B8G8R8A8_UNORM || (mode == Mode::dup1 && hdr)) &&
                desc.Rotation == DXGI_MODE_ROTATION_IDENTITY ? S_OK : DXGI_ERROR_UNSUPPORTED;
        }))) return false;

        std::printf("GRANTED hr=0x00000000 format=%s dxgi=%u conversion=%s\n",
            hdr ? "R16G16B16A16_FLOAT" : "B8G8R8A8_UNORM", static_cast<unsigned>(format),
            hdr ? "P010" : "NV12");

        marker_origin = {screen.left + 32, screen.top + 32};
        if (FAILED(trace.step("CreateMarker", [&] {
            const HINSTANCE instance = GetModuleHandleW(nullptr);
            WNDCLASSW cls{};
            cls.hInstance = instance;
            cls.lpfnWndProc = marker_proc;
            cls.lpszClassName = L"OSVGPUSunshineChain680";
            if (!RegisterClassW(&cls)) return win32_hr(FALSE);
            marker = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                cls.lpszClassName, L"Sunshine chain probe", WS_POPUP | WS_VISIBLE,
                marker_origin.x, marker_origin.y, 96, 64, nullptr, nullptr, instance, nullptr);
            return win32_hr(marker != nullptr);
        }))) return false;
        if (!check_pointer) return true;
        return SUCCEEDED(trace.step("CreateColorPointer", [&] {
            saved_cursor = GetCursor();
            restore_pointer = GetCursorPos(&saved_pointer) != FALSE;
            cursor = create_color_cursor();
            return cursor ? win32_hr(SetPropW(marker, L"OSVGPUColorCursor", cursor)) : E_FAIL;
        }));
    }

    HRESULT release(Trace &trace)
    {
        if (!held) return S_OK;
        held = false;
        return trace.step("ReleaseFrame", [&] { return duplication->ReleaseFrame(); });
    }

    HRESULT observe_pointer(Trace &trace, const DXGI_OUTDUPL_FRAME_INFO &frame)
    {
        if (frame.LastMouseUpdateTime.QuadPart) {
            const auto &p = frame.PointerPosition;
            std::printf("POINTER frame=%u hr=0x00000000 visible=%d x=%ld y=%ld\n",
                trace.frame, p.Visible, p.Position.x, p.Position.y);
        }
        if (!frame.PointerShapeBufferSize) return S_OK;
        pointer_shape.resize(frame.PointerShapeBufferSize);
        UINT bytes = 0;
        DXGI_OUTDUPL_POINTER_SHAPE_INFO shape{};
        const HRESULT hr = trace.step("GetFramePointerShape", [&] {
            return duplication->GetFramePointerShape(frame.PointerShapeBufferSize,
                pointer_shape.data(), &bytes, &shape);
        });
        if (FAILED(hr)) return hr;
        std::printf("POINTER_SHAPE frame=%u hr=0x00000000 type=%u size=%ux%u pitch=%u bytes=%u\n",
            trace.frame, shape.Type, shape.Width, shape.Height, shape.Pitch, bytes);
        if (shape.Type != DXGI_OUTDUPL_POINTER_SHAPE_TYPE_COLOR &&
            shape.Type != DXGI_OUTDUPL_POINTER_SHAPE_TYPE_MASKED_COLOR)
            return S_OK;
        return trace.step("CheckColorPointer", [&] {
            if (!shape.Width || !shape.Height || shape.Pitch < uint64_t(shape.Width) * 4 ||
                uint64_t(shape.Pitch) * shape.Height > bytes || bytes > pointer_shape.size())
                return E_FAIL;
            ++color_shapes;
            return S_OK;
        });
    }

    bool copy_input(Trace &trace, ID3D11Texture2D *dst)
    {
        if (!duplication) {
            if (FAILED(trace.step("GenerateInputBGRA", [&] {
                for (UINT y = 0; y < height; ++y)
                    for (UINT x = 0; x < width; ++x) {
                        const UINT r = (7 * x + 11 * y + 41 * trace.frame) & 255;
                        const UINT g = (3 * x + 5 * y + 29 * trace.frame) & 255;
                        const UINT b = (x + 13 * y + 17 * trace.frame) & 255;
                        input[y * width + x] = 0xff000000u | r << 16 | g << 8 | b;
                    }
                return S_OK;
            }))) return false;
            return SUCCEEDED(trace.step("UploadInputBGRA", [&] {
                context->UpdateSubresource(dst, 0, nullptr, input.data(), width * 4, 0);
                return device->GetDeviceRemovedReason();
            }));
        }

        if (cursor && FAILED(trace.step("MoveColorPointer", [&] {
            SetCursor(cursor);
            return win32_hr(SetCursorPos(marker_origin.x + 4 + 8 * (trace.frame % 2),
                marker_origin.y + 4));
        }))) return false;
        if (FAILED(trace.step("PaintMarker", [&] {
            const UINT i = trace.frame;
            SetWindowLongPtrW(marker, GWLP_USERDATA, RGB(i * 11, i * 7, i * 19));
            return win32_hr(RedrawWindow(marker, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW));
        })) || FAILED(trace.step("DwmFlush", [] { return DwmFlush(); }))) return false;

        for (unsigned attempt = 0; attempt < 6; ++attempt) {
            MSG msg;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            DXGI_OUTDUPL_FRAME_INFO frame{};
            ComPtr<IDXGIResource> desktop;
            const HRESULT hr = trace.step("AcquireNextFrame", [&] {
                return duplication->AcquireNextFrame(250, &frame, desktop.GetAddressOf());
            });
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
            if (FAILED(hr)) return false;
            held = true;
            if (check_pointer && FAILED(observe_pointer(trace, frame))) return false;
            if (frame.LastPresentTime.QuadPart <= last_present) {
                desktop.Reset();
                if (FAILED(release(trace))) return false;
                continue;
            }
            last_present = frame.LastPresentTime.QuadPart;
            ComPtr<ID3D11Texture2D> texture;
            if (FAILED(trace.step("QueryFrameTexture", [&] { return desktop.As(&texture); })) ||
                FAILED(trace.step("CheckFrameTexture", [&] {
                    D3D11_TEXTURE2D_DESC desc{};
                    texture->GetDesc(&desc);
                    return desc.Width == width && desc.Height == height &&
                        desc.Format == format && desc.SampleDesc.Count == 1 &&
                        desc.MipLevels == 1 && desc.ArraySize == 1 ? S_OK : E_FAIL;
                }))) return false;
            return SUCCEEDED(trace.step("CopyCapturedFrame", [&] {
                context->CopyResource(dst, texture.Get());
                return device->GetDeviceRemovedReason();
            }));
        }
        return SUCCEEDED(trace.step("RequireNewDesktopFrame", [] { return DXGI_ERROR_WAIT_TIMEOUT; }));
    }
};

struct Matrix {
    float rows[3][4], range_y[2], range_uv[2];
};
static_assert(sizeof(Matrix) == 64);

static Matrix limited_matrix(bool hdr)
{
    const float kr = hdr ? .2627f : .2126f, kb = hdr ? .0593f : .0722f;
    const float kg = 1.f - kr - kb;
    return {{{kr, kg, kb, 0}, {-kr / (2 * (1 - kb)), -kg / (2 * (1 - kb)), .5f, .5f},
        {.5f, -kg / (2 * (1 - kr)), -kb / (2 * (1 - kr)), .5f}},
        {219.f / 255, 16.f / 255}, {224.f / 255, 16.f / 255}};
}

struct Mapped {
    ID3D11DeviceContext *ctx;
    ID3D11Texture2D *resource;
    D3D11_MAPPED_SUBRESOURCE data{};
    bool acquired = false;

    HRESULT map()
    {
        const HRESULT hr = ctx->Map(resource, 0, D3D11_MAP_READ, 0, &data);
        acquired = SUCCEEDED(hr);
        return hr;
    }
    void unmap()
    {
        if (acquired) {
            ctx->Unmap(resource, 0);
            acquired = false;
        }
    }
    ~Mapped() { unmap(); }
};

struct Errors {
    unsigned y = 0, u = 0, v = 0;
    uint64_t bad_y = 0, bad_u = 0, bad_v = 0;
    uint64_t marker = 0;
};

static void compare_code(unsigned got, int expected, unsigned &max_error, uint64_t &bad)
{
    const unsigned error = static_cast<unsigned>(std::abs(static_cast<int>(got) - expected));
    max_error = std::max(max_error, error);
    bad += error > 1;
}

static HRESULT check_pixels(const Mapped &rgb, const Mapped &first, const Mapped &second,
    bool split, Errors &errors)
{
    if (!rgb.data.pData || !first.data.pData || rgb.data.RowPitch < width * 4 ||
        first.data.RowPitch < width || (split && (!second.data.pData || second.data.RowPitch < width)))
        return E_FAIL;
    const auto *pixels = static_cast<const uint8_t *>(rgb.data.pData);
    const auto *luma = static_cast<const uint8_t *>(first.data.pData);
    const auto *chroma = split ? static_cast<const uint8_t *>(second.data.pData) :
        luma + static_cast<size_t>(first.data.RowPitch) * height;
    const UINT uv_pitch = split ? second.data.RowPitch : first.data.RowPitch;
    /* Marker window origin (32,32) plus its center (48,32). */
    std::memcpy(&errors.marker, pixels + 64u * rgb.data.RowPitch + 80u * 4u, sizeof(uint32_t));
    errors.marker &= 0x00ffffffu;

    constexpr double kr = .2126, kg = .7152, kb = .0722;
    for (UINT y = 0; y < height; ++y) {
        const auto *source = pixels + static_cast<size_t>(y) * rgb.data.RowPitch;
        const auto *target = luma + static_cast<size_t>(y) * first.data.RowPitch;
        for (UINT x = 0; x < width; ++x) {
            const uint8_t *p = source + x * 4;
            const int expected = static_cast<int>(16.5 + 219. / 255 *
                (kr * p[2] + kg * p[1] + kb * p[0]));
            compare_code(target[x], expected, errors.y, errors.bad_y);
        }
    }

    for (UINT y = 0; y < height / 2; ++y) {
        const auto *a = pixels + static_cast<size_t>(2 * y) * rgb.data.RowPitch;
        const auto *b = a + rgb.data.RowPitch;
        const auto *target = chroma + static_cast<size_t>(y) * uv_pitch;
        for (UINT x = 0; x < width / 2; ++x) {
            const UINT center = x * 8, left = x ? center - 4 : center, right = center + 4;
            /* Two horizontal bilinear samples, each halfway between the
             * source rows. Their average gives 1:2:1 on both rows. */
            unsigned rgb_sum[3];
            for (UINT c = 0; c < 3; ++c)
                rgb_sum[c] = a[left + c] + b[left + c] +
                    2u * (a[center + c] + b[center + c]) + a[right + c] + b[right + c];
            const double b8 = rgb_sum[0], g8 = rgb_sum[1], r8 = rgb_sum[2];
            const double y8 = kr * r8 + kg * g8 + kb * b8;
            const int u = static_cast<int>(128.5 + 112. / (8 * 255 * (1 - kb)) * (b8 - y8));
            const int v = static_cast<int>(128.5 + 112. / (8 * 255 * (1 - kr)) * (r8 - y8));
            compare_code(target[x * 2], u, errors.u, errors.bad_u);
            compare_code(target[x * 2 + 1], v, errors.v, errors.bad_v);
        }
    }
    return errors.bad_y || errors.bad_u || errors.bad_v ? E_FAIL : S_OK;
}

using Color = std::array<double, 3>;

static const std::array<double, 65536> &half_table()
{
    static const auto values = [] {
        std::array<double, 65536> result{};
        for (unsigned i = 0; i < result.size(); ++i) {
            const unsigned exponent = (i >> 10) & 31, mantissa = i & 1023;
            const double value = exponent == 31 ? 0. :
                std::ldexp(exponent ? 1024 + mantissa : mantissa,
                    exponent ? static_cast<int>(exponent) - 25 : -24);
            result[i] = i & 0x8000 ? -value : value;
        }
        return result;
    }();
    return values;
}

static double pq(double normalized_nits)
{
    /* Tabulate ST 2084 with a fourth-root axis for extra resolution near black. */
    constexpr unsigned size = 65536;
    static const auto table = [] {
        std::array<double, size + 1> result{};
        for (unsigned i = 0; i <= size; ++i) {
            const double x = static_cast<double>(i) / size;
            const double l = std::pow(x * x * x * x, 2610. / 16384);
            result[i] = std::pow((3424. / 4096 + 2413. / 128 * l) /
                                 (1 + 2392. / 128 * l), 2523. / 32);
        }
        return result;
    }();
    const double position = size * std::sqrt(std::sqrt(std::clamp(normalized_nits, 0., 1.)));
    const unsigned i = std::min(static_cast<unsigned>(position), size - 1);
    return table[i] + (position - i) * (table[i + 1] - table[i]);
}

static Color p010_codes(const Color &rgb)
{
    constexpr double gamut[3][3] = {
        {.627402, .329292, .043306},
        {.069095, .919544, .011360},
        {.016394, .088028, .895578}
    };
    Color enc{};
    for (unsigned i = 0; i < 3; ++i)
        enc[i] = pq(.008 * (gamut[i][0] * rgb[0] + gamut[i][1] * rgb[1] + gamut[i][2] * rgb[2]));
    constexpr double kr = .2627, kg = .6780, kb = .0593;
    const double y = kr * enc[0] + kg * enc[1] + kb * enc[2];
    return {16 + 219 * y, 128 + 112 * (enc[2] - y) / (1 - kb),
        128 + 112 * (enc[0] - y) / (1 - kr)};
}

static HRESULT check_p010(const Mapped &rgb, const Mapped &out, Errors &errors)
{
    if (!rgb.data.pData || !out.data.pData || rgb.data.RowPitch < width * 8 ||
        out.data.RowPitch < width * 2 || (rgb.data.RowPitch | out.data.RowPitch) % 2)
        return E_FAIL;
    const auto *pixels = static_cast<const uint16_t *>(rgb.data.pData);
    const auto *luma = static_cast<const uint16_t *>(out.data.pData);
    const size_t rgb_pitch = rgb.data.RowPitch / 2, out_pitch = out.data.RowPitch / 2;
    const auto *uv = luma + out_pitch * height;
    std::memcpy(&errors.marker, pixels + 64 * rgb_pitch + 80 * 4, sizeof(errors.marker));
    const auto &half = half_table();
    const auto code = [](double value) { return static_cast<unsigned>(65535 * value / 255 + .5) >> 6; };

    for (UINT y = 0; y < height; ++y) {
        const auto *src = pixels + y * rgb_pitch;
        for (UINT x = 0; x < width; ++x) {
            const auto *p = src + x * 4;
            if ((p[0] & 0x7c00) == 0x7c00 || (p[1] & 0x7c00) == 0x7c00 ||
                (p[2] & 0x7c00) == 0x7c00)
                return E_FAIL;
            const Color expected = p010_codes({half[p[0]], half[p[1]], half[p[2]]});
            compare_code(luma[y * out_pitch + x] >> 6, code(expected[0]), errors.y, errors.bad_y);
        }
    }
    for (UINT y = 0; y < height / 2; ++y) {
        const auto *a = pixels + 2 * y * rgb_pitch, *b = a + rgb_pitch;
        const auto *dst = uv + y * out_pitch;
        for (UINT x = 0; x < width / 2; ++x) {
            const UINT center = x * 8, left = x ? center - 4 : center, right = center + 4;
            Color filtered{};
            for (UINT c = 0; c < filtered.size(); ++c)
                filtered[c] = (half[a[left + c]] + half[b[left + c]] + half[a[right + c]] +
                    half[b[right + c]] + 2 * (half[a[center + c]] + half[b[center + c]])) / 8;
            const Color expected = p010_codes(filtered);
            compare_code(dst[x * 2] >> 6, code(expected[1]), errors.u, errors.bad_u);
            compare_code(dst[x * 2 + 1] >> 6, code(expected[2]), errors.v, errors.bad_v);
        }
    }
    return errors.bad_y || errors.bad_u || errors.bad_v ? E_FAIL : S_OK;
}

struct Pipeline {
    ComPtr<ID3D11Texture2D> input, rgb_stage, output[2], staging[2];
    ComPtr<ID3D11ShaderResourceView> input_view;
    ComPtr<ID3D11RenderTargetView> plane[2];
    ComPtr<ID3D11VertexShader> vs[2];
    ComPtr<ID3D11PixelShader> ps[2];
    ComPtr<ID3D11Buffer> offset, rotation, matrix;
    bool split;
    bool hdr = false;

    explicit Pipeline(bool split_planes) : split(split_planes) {}

    bool open(Trace &t, Source &s)
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = s.format;
        hdr = desc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(t.step("CreateInputTexture", [&] {
            return s.device->CreateTexture2D(&desc, nullptr, input.GetAddressOf());
        })) || FAILED(t.step("CreateInputSRV", [&] {
            return s.device->CreateShaderResourceView(input.Get(), nullptr, input_view.GetAddressOf());
        }))) return false;
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(t.step("CreateReferenceStaging", [&] {
            return s.device->CreateTexture2D(&desc, nullptr, rgb_stage.GetAddressOf());
        }))) return false;

        const DXGI_FORMAT formats[] = {
            hdr ? DXGI_FORMAT_R16_UNORM : DXGI_FORMAT_R8_UNORM,
            hdr ? DXGI_FORMAT_R16G16_UNORM : DXGI_FORMAT_R8G8_UNORM,
        };
        const DXGI_FORMAT planar = hdr ? DXGI_FORMAT_P010 : DXGI_FORMAT_NV12;
        constexpr unsigned hdr_y_ps = 9, hdr_uv_ps = 10;
        for (UINT i = 0; i < 2; ++i) {
            if (split || i == 0) {
                desc.Format = split ? formats[i] : planar;
                desc.Width = split && i ? width / 2 : width;
                desc.Height = split && i ? height / 2 : height;
                desc.BindFlags = D3D11_BIND_RENDER_TARGET;
                desc.Usage = D3D11_USAGE_DEFAULT;
                desc.CPUAccessFlags = 0;
                if (FAILED(t.step(split ? (i ? "CreateSplitUV" : "CreateSplitY") : hdr ? "CreateP010" : "CreateNV12", [&] {
                    return s.device->CreateTexture2D(&desc, nullptr, output[i].GetAddressOf());
                }))) return false;
                desc.BindFlags = 0;
                desc.Usage = D3D11_USAGE_STAGING;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (FAILED(t.step(split ? (i ? "CreateSplitUVStaging" : "CreateSplitYStaging") :
                    hdr ? "CreateP010Staging" : "CreateNV12Staging", [&] {
                        return s.device->CreateTexture2D(&desc, nullptr, staging[i].GetAddressOf());
                    }))) return false;
            }
            D3D11_RENDER_TARGET_VIEW_DESC rtv{};
            rtv.Format = formats[i];
            rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            if (FAILED(t.step(i ? "CreateUVPlaneRTV" : "CreateYPlaneRTV", [&] {
                return s.device->CreateRenderTargetView(output[split ? i : 0].Get(),
                    &rtv, plane[i].GetAddressOf());
            }))) return false;

            ComPtr<ID3DBlob> v, p;
            if (FAILED(t.step(i ? "CompileUVVS" : "CompileYVS", [&] {
                return compile(i * 2, true, s.level, v.GetAddressOf());
            })) || FAILED(t.step(i ? "CompileUVPS" : "CompileYPS", [&] {
                return compile(hdr ? (i ? hdr_uv_ps : hdr_y_ps) : i * 2 + 1, false, s.level, p.GetAddressOf());
            })) || FAILED(t.step(i ? "CreateUVVS" : "CreateYVS", [&] {
                return s.device->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(),
                    nullptr, vs[i].GetAddressOf());
            })) || FAILED(t.step(i ? "CreateUVPS" : "CreateYPS", [&] {
                return s.device->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(),
                    nullptr, ps[i].GetAddressOf());
            }))) return false;
        }

        const float delta[4] = {1.f / width, 1.f / height, 0, 0};
        const uint32_t zero[4] = {};
        const Matrix conversion = limited_matrix(hdr);
        const auto constant = [&](const void *bytes, UINT size, ID3D11Buffer **buffer) {
            D3D11_BUFFER_DESC b{};
            b.ByteWidth = size;
            b.Usage = D3D11_USAGE_IMMUTABLE;
            b.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            const D3D11_SUBRESOURCE_DATA init{bytes, 0, 0};
            return s.device->CreateBuffer(&b, &init, buffer);
        };
        if (FAILED(t.step("CreateUVOffset", [&] { return constant(delta, sizeof(delta), offset.GetAddressOf()); })) ||
            FAILED(t.step("CreateRotation", [&] { return constant(zero, sizeof(zero), rotation.GetAddressOf()); })) ||
            FAILED(t.step(hdr ? "CreateBT2020Matrix" : "CreateBT709Matrix", [&] {
                return constant(&conversion, sizeof(conversion), matrix.GetAddressOf());
            }))) return false;
        D3D11_RASTERIZER_DESC rd{};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        ComPtr<ID3D11RasterizerState> raster;
        if (FAILED(t.step("CreateRasterizer", [&] { return s.device->CreateRasterizerState(&rd, raster.GetAddressOf()); })))
            return false;
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> sampler;
        if (FAILED(t.step("CreateLinearSampler", [&] { return s.device->CreateSamplerState(&sd, sampler.GetAddressOf()); })))
            return false;
        s.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        s.context->RSSetState(raster.Get());
        s.context->PSSetSamplers(0, 1, sampler.GetAddressOf());
        s.context->VSSetConstantBuffers(0, 1, offset.GetAddressOf());
        s.context->VSSetConstantBuffers(1, 1, rotation.GetAddressOf());
        s.context->PSSetConstantBuffers(0, 1, matrix.GetAddressOf());
        return true;
    }

    bool convert(Trace &t, Source &s, Errors &errors)
    {
        s.context->PSSetShaderResources(0, 1, input_view.GetAddressOf());
        for (UINT i = 0; i < 2; ++i) {
            if (FAILED(t.step(i ? "DrawUV" : "DrawY", [&] {
                const D3D11_VIEWPORT viewport{0, 0, i ? width / 2.f : width, i ? height / 2.f : height, 0, 1};
                s.context->RSSetViewports(1, &viewport);
                s.context->OMSetRenderTargets(1, plane[i].GetAddressOf(), nullptr);
                s.context->VSSetShader(vs[i].Get(), nullptr, 0);
                s.context->PSSetShader(ps[i].Get(), nullptr, 0);
                s.context->Draw(3, 0);
                return s.device->GetDeviceRemovedReason();
            }))) return false;
        }
        s.context->OMSetRenderTargets(0, nullptr, nullptr);
        ID3D11ShaderResourceView *unbind = nullptr;
        s.context->PSSetShaderResources(0, 1, &unbind);
        if (FAILED(t.step(split ? "CopySplitPlanesToStaging" : hdr ? "CopyP010ToStaging" : "CopyNV12ToStaging", [&] {
            for (UINT i = 0; i < (split ? 2u : 1u); ++i)
                s.context->CopyResource(staging[i].Get(), output[i].Get());
            return s.device->GetDeviceRemovedReason();
        }))) return false;

        Mapped first{s.context.Get(), staging[0].Get()};
        Mapped second{s.context.Get(), staging[1].Get()};
        Mapped rgb{s.context.Get(), rgb_stage.Get()};
        if (FAILED(t.step(split ? "MapY" : hdr ? "MapP010" : "MapNV12", [&] { return first.map(); })) ||
            (split && FAILED(t.step("MapUV", [&] { return second.map(); }))))
            return false;
        /* Read the exact input snapshot used by both shaders. Queue its CPU
         * readback after timing the conversion result map so it does not inflate that wait. */
        if (FAILED(t.step("CopyReferenceInput", [&] {
            s.context->CopyResource(rgb_stage.Get(), input.Get());
            return s.device->GetDeviceRemovedReason();
        })) || FAILED(t.step("MapReferenceInput", [&] { return rgb.map(); })))
            return false;
        const HRESULT pixels = t.step("CompareYUVWithinOne", [&] {
            return hdr ? check_p010(rgb, first, errors) : check_pixels(rgb, first, second, split, errors);
        });
        const HRESULT unmap = t.step("UnmapReadback", [&] {
            rgb.unmap();
            second.unmap();
            first.unmap();
            return s.device->GetDeviceRemovedReason();
        });
        return SUCCEEDED(pixels) && SUCCEEDED(unmap);
    }
};

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Mode mode = Mode::desktop;
    if (argc == 2 && !std::strcmp(argv[1], "--dup1"))
        mode = Mode::dup1;
    else if (argc == 2 && !std::strcmp(argv[1], "--software"))
        mode = Mode::software_nv12;
    else if (argc == 2 && !std::strcmp(argv[1], "--software-planes"))
        mode = Mode::software_planes;
    else if (argc != 1) {
        std::puts("usage: sunshine_chain_680.exe [--dup1 | --software | --software-planes]");
        return 2;
    }
    const char *path = mode == Mode::desktop ? "desktop-nv12" : mode == Mode::dup1 ? "desktop-dup1" :
        mode == Mode::software_nv12 ? "software-nv12" : "software-split-planes";
    std::printf("INPUT mode=%s width=%u height=%u requested_frames=%u\n", path, width, height, frames);
    SetProcessDPIAware();
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency)) return 1;
    Trace trace{frequency.QuadPart, 0, {}};
    Source source;
    Pipeline pipeline(mode == Mode::software_planes);
    Errors worst;
    UINT done = 0, source_changes = 0;
    uint64_t previous_marker = 0;
    if (source.open(trace, mode) && pipeline.open(trace, source)) {
        for (trace.frame = 1; trace.frame <= frames; ++trace.frame) {
            Errors current;
            const bool ok = source.copy_input(trace, pipeline.input.Get()) &&
                pipeline.convert(trace, source, current);
            const HRESULT released = source.release(trace);
            worst.y = std::max(worst.y, current.y);
            worst.u = std::max(worst.u, current.u);
            worst.v = std::max(worst.v, current.v);
            worst.bad_y += current.bad_y;
            worst.bad_u += current.bad_u;
            worst.bad_v += current.bad_v;
            if (!ok || FAILED(released)) break;
            source_changes += done && current.marker != previous_marker;
            previous_marker = current.marker;
            ++done;
        }
    }
    trace.report();
    if (mode == Mode::dup1)
        std::printf("COLOR_POINTER_RESULT hr=0x%08lx shapes=%u\n",
            static_cast<unsigned long>(source.color_shapes ? S_OK : S_FALSE), source.color_shapes);
    const bool passed = done == frames && (desktop_mode(mode) ?
        source_changes > 0 : source_changes == frames - 1);
    std::printf("PIXELS hr=0x%08lx verified_frames=%u source_changes=%u y_max=%u u_max=%u v_max=%u y_bad=%llu u_bad=%llu v_bad=%llu\n",
        static_cast<unsigned long>(passed ? S_OK : E_FAIL), done, source_changes, worst.y, worst.u, worst.v,
        static_cast<unsigned long long>(worst.bad_y), static_cast<unsigned long long>(worst.bad_u),
        static_cast<unsigned long long>(worst.bad_v));
    std::printf("SUNSHINE_CHAIN_680=%s mode=%s\n", passed ? "PASS" : "FAIL", path);
    return passed ? 0 : 1;
}
