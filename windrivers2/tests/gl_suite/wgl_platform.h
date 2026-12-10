#ifndef OSVGPU_WGL_PROBE_PLATFORM_H
#define OSVGPU_WGL_PROBE_PLATFORM_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <GL/gl.h>
#include <GL/glext.h>
#include <GL/wglext.h>
#include <stdexcept>
#include <string>
#include <cstring>

#ifdef SUITE_FIXTURE
// Replace only opengl32's public-handle callbacks. The ICD fills the client
// dispatch table, owns driver handles and executes all GL and WGL commands.
static FARPROC WINAPI fixture_get_proc_address(HMODULE module, LPCSTR name);
#define GetProcAddress fixture_get_proc_address
#include "osvgpu_gl_icd.cpp"
#undef GetProcAddress

namespace wgl_probe {
inline const osvgpu_gl_dispatch *fixture_dispatch = nullptr;

inline osvgpu_gl_context_handle driver_handle(HGLRC handle)
{
    return static_cast<osvgpu_gl_context_handle>(reinterpret_cast<UINT_PTR>(handle));
}

inline HGLRC WINAPI create_context(HDC dc)
{
    static const HMODULE opengl = LoadLibraryW(L"opengl32.dll");
    return opengl ? reinterpret_cast<HGLRC>(static_cast<UINT_PTR>(DrvCreateContext(dc))) : nullptr;
}

inline BOOL WINAPI delete_context(HGLRC handle)
{
    return DrvDeleteContext(driver_handle(handle));
}

inline BOOL WINAPI share_contexts(HGLRC source, HGLRC dest)
{
    return DrvShareLists(driver_handle(source), driver_handle(dest));
}

inline bool attach_fixture_device(Context &context, HDC dc)
{
    const HWND window = WindowFromDC(dc);
    if (!window) return false;
    for (auto *peer = contexts; peer; peer = peer->next) {
        if (peer != &context && peer->backend) {
            if (auto *drawable = peer->backend->find(window)) {
                if (peer->pixel_format != context.pixel_format) return false;
                context.backend = peer->backend;
                context.drawable = drawable;
                ++context.backend->refs;
                return true;
            }
        }
    }
    auto backend = std::make_unique<Backend>(context.pixel_format, LUID{}, ERROR_SUCCESS);
    const auto generation = reinterpret_cast<HANDLE>(next_window_generation++);
    auto drawable = std::make_unique<Drawable>(window, generation);
    drawable->initial_fallback = MonitorFromWindow(window, MONITOR_DEFAULTTONULL);
    if (!drawable->initial_fallback ||
        FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                 nullptr, 0, D3D11_SDK_VERSION, &drawable->device,
                                 nullptr, &drawable->immediate))) return false;
    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *adapter = nullptr;
    HRESULT result = drawable->device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi));
    if (SUCCEEDED(result)) result = dxgi->GetAdapter(&adapter);
    if (SUCCEEDED(result))
        result = adapter->GetParent(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&drawable->factory));
    if (adapter) adapter->Release();
    if (dxgi) dxgi->Release();
    if (FAILED(result) || !SetPropW(window, window_generation_property, generation) ||
        !SetPropW(window, drawable_property, drawable.get())) return false;
    drawable->tried_device = true;
    backend->drawables = drawable.get();
    backend->refs = 1;
    context.backend = backend.release();
    context.drawable = drawable.release();
    return true;
}

inline BOOL make_current(HDC dc, HGLRC handle)
{
    if (!handle) {
        if (current && !DrvReleaseContext(current->handle)) return FALSE;
        fixture_dispatch = nullptr;
        return TRUE;
    }
    auto *context = *find_context(driver_handle(handle));
    if (!context || (!context->backend && !attach_fixture_device(*context, dc))) return FALSE;
    const auto *selected = DrvSetContext(dc, driver_handle(handle), nullptr);
    if (!selected) return FALSE;
    fixture_dispatch = selected;
    return TRUE;
}

inline HGLRC current_context()
{
    return current ? reinterpret_cast<HGLRC>(static_cast<UINT_PTR>(current->handle)) : nullptr;
}

inline HDC current_dc() { return current ? current->dc : nullptr; }
inline PROC lookup(const char *name) { return DrvGetProcAddress(name); }
inline BOOL swap(HDC dc) { return DrvSwapBuffers(dc); }
inline int describe(HDC dc, int index, PIXELFORMATDESCRIPTOR *pfd)
{
    return DrvDescribePixelFormat(dc, index, pfd ? sizeof(*pfd) : 0, pfd);
}
inline int basic_format(HDC, const PIXELFORMATDESCRIPTOR &pfd)
{
    return pfd.cStencilBits ? depth24_stencil8_format : depth32_format;
}
inline BOOL set_format(HDC dc, int index, const PIXELFORMATDESCRIPTOR *pfd)
{
    return DrvSetPixelFormat(dc, index) && ::SetPixelFormat(dc, index, pfd);
}
} // namespace wgl_probe

static FARPROC WINAPI fixture_get_proc_address(HMODULE module, LPCSTR name)
{
    if (module && module == GetModuleHandleW(L"opengl32.dll") && IS_INTRESOURCE(name) == FALSE) {
        if (!strcmp(name, "wglCreateContext")) return reinterpret_cast<FARPROC>(wgl_probe::create_context);
        if (!strcmp(name, "wglDeleteContext")) return reinterpret_cast<FARPROC>(wgl_probe::delete_context);
        if (!strcmp(name, "wglShareLists")) return reinterpret_cast<FARPROC>(wgl_probe::share_contexts);
    }
    return ::GetProcAddress(module, name);
}
#include "fixture_dispatch.inc"
#else
namespace wgl_probe {
inline HGLRC WINAPI create_context(HDC dc) { return ::wglCreateContext(dc); }
inline BOOL WINAPI delete_context(HGLRC context) { return ::wglDeleteContext(context); }
inline BOOL WINAPI share_contexts(HGLRC source, HGLRC dest) { return ::wglShareLists(source, dest); }
inline BOOL make_current(HDC dc, HGLRC context) { return ::wglMakeCurrent(dc, context); }
inline HGLRC current_context() { return ::wglGetCurrentContext(); }
inline HDC current_dc() { return ::wglGetCurrentDC(); }
inline PROC lookup(const char *name) { return ::wglGetProcAddress(name); }
inline BOOL swap(HDC dc) { return ::SwapBuffers(dc); }
inline int describe(HDC dc, int index, PIXELFORMATDESCRIPTOR *pfd)
{
    return ::DescribePixelFormat(dc, index, pfd ? sizeof(*pfd) : 0, pfd);
}
inline int basic_format(HDC dc, const PIXELFORMATDESCRIPTOR &pfd) { return ::ChoosePixelFormat(dc, &pfd); }
inline BOOL set_format(HDC dc, int index, const PIXELFORMATDESCRIPTOR *pfd)
{
    return ::SetPixelFormat(dc, index, pfd);
}
} // namespace wgl_probe
#endif

namespace wgl_probe {
inline bool valid_proc(PROC proc)
{
    const auto bits = reinterpret_cast<UINT_PTR>(proc);
    return bits > 3 && bits != UINTPTR_MAX;
}

template<class T>
T load(const char *name)
{
    const auto proc = lookup(name);
    if (!valid_proc(proc)) throw std::runtime_error(std::string("missing WGL/GL entry ") + name);
    return reinterpret_cast<T>(proc);
}

using CreateExperimental = HGLRC (WINAPI *)(HDC, HGLRC, UINT);
inline HGLRC experimental_context(HDC dc, HGLRC share = nullptr, UINT flags = 0)
{
    return load<CreateExperimental>("wglCreateExperimentalContextOSVGPU")(dc, share, flags);
}

inline POINT display_origin()
{
#ifdef SUITE_FIXTURE
    return {0, 0};
#else
    DISPLAY_DEVICEA display{};
    display.cb = sizeof(display);
    for (DWORD i = 0; EnumDisplayDevicesA(nullptr, i, &display, 0); ++i) {
        constexpr char hardware[] = "PCI\\VEN_10DE&DEV_26B1&SUBSYS_170E10DE";
        if (!(display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) ||
            (!strstr(display.DeviceString, "Open Source vGPU") &&
             _strnicmp(display.DeviceID, hardware, sizeof(hardware) - 1))) continue;
        DEVMODEA mode{};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsA(display.DeviceName, ENUM_CURRENT_SETTINGS, &mode))
            return {mode.dmPosition.x, mode.dmPosition.y};
    }
    throw std::runtime_error("no active OSVGPU output");
#endif
}

struct Window {
    HWND handle = nullptr;
    HDC dc = nullptr;

    Window(const char *title, POINT origin, int width, int height, bool visible)
    {
        const auto instance = GetModuleHandleW(nullptr);
        const char class_name[] = "OsvgpuWglProbe";
        WNDCLASSA wc{};
        wc.style = CS_OWNDC;
        wc.lpfnWndProc = DefWindowProcA;
        wc.hInstance = instance;
        wc.lpszClassName = class_name;
        if (!RegisterClassA(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS)
            throw std::runtime_error("RegisterClass failed");
        constexpr DWORD style = WS_OVERLAPPEDWINDOW;
        RECT rect{0, 0, width, height};
        if (!AdjustWindowRect(&rect, style, FALSE)) throw std::runtime_error("AdjustWindowRect failed");
        handle = CreateWindowA(class_name, title, style, origin.x + 8, origin.y + 8,
                               rect.right - rect.left, rect.bottom - rect.top,
                               nullptr, nullptr, instance, nullptr);
        if (handle) dc = GetDC(handle);
        if (!dc) {
            if (handle) DestroyWindow(handle);
            throw std::runtime_error("window/DC creation failed");
        }
        if (visible) ShowWindow(handle, SW_SHOW);
    }

    Window(const Window &) = delete;
    Window &operator=(const Window &) = delete;
    ~Window() { ReleaseDC(handle, dc); DestroyWindow(handle); }

    void pixel_format(int index) const
    {
        PIXELFORMATDESCRIPTOR pfd{};
        if (!index || !describe(dc, index, &pfd) || !set_format(dc, index, &pfd))
            throw std::runtime_error("DescribePixelFormat/SetPixelFormat failed");
    }

    void legacy_pixel_format(bool stencil = false) const
    {
        PIXELFORMATDESCRIPTOR request{};
        request.nSize = sizeof(request);
        request.nVersion = 1;
        request.dwFlags = PFD_DRAW_TO_WINDOW | PFD_DOUBLEBUFFER | PFD_SUPPORT_OPENGL;
        request.iPixelType = PFD_TYPE_RGBA;
        request.cColorBits = 24;
        request.cAlphaBits = 8;
        request.cDepthBits = 24;
        request.cStencilBits = stencil ? 8 : 0;
        pixel_format(basic_format(dc, request));
    }
};

struct RenderingContext {
    HGLRC handle;

    explicit RenderingContext(HGLRC value) : handle(value)
    {
        if (!handle) throw std::runtime_error("context creation failed, error=" + std::to_string(GetLastError()));
    }

    RenderingContext(const RenderingContext &) = delete;
    RenderingContext &operator=(const RenderingContext &) = delete;
    ~RenderingContext()
    {
        if (current_context() == handle) make_current(nullptr, nullptr);
        delete_context(handle);
    }

    void bind(HDC dc) const
    {
        if (!make_current(dc, handle))
            throw std::runtime_error("wglMakeCurrent/DrvSetContext failed, error=" + std::to_string(GetLastError()));
    }
};

inline void require_osvgpu()
{
    const auto *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    if (!renderer || !strstr(renderer, "OSVGPU")) throw std::runtime_error("required OSVGPU renderer absent");
}
} // namespace wgl_probe
#endif
