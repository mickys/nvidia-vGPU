// One graphics API per invocation, bound to the OSVGPU adapter (10de:26b1).
// The primary mode makes that adapter's output the primary display.
// Each mode creates a device, clears a 64x64 target to a known colour, reads
// the pixels back and reports which user-mode driver modules were loaded.
#include <windows.h>
#include <d3d9.h>
#include <d3d10.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dxgi.h>
#include <GL/gl.h>
#include <stdio.h>
#include <string.h>

namespace {
const UINT vendor_id = 0x10de, device_id = 0x26b1, extent = 64;

void modules()
{
    static const wchar_t *const names[] = {
        L"osvgpu-wddm-umd.dll", L"osvgpu-gl-icd.dll", L"d3d10warp.dll",
        L"d3d9on12.dll", L"d3d12core.dll", L"opengl32.dll", L"openglon12.dll",
    };
    printf("Modules:");
    for (const wchar_t *name : names)
        if (GetModuleHandleW(name) != nullptr)
            printf(" %ls", name);
    printf("\n");
}

int verdict(const char *api, bool pass, const char *detail)
{
    modules();
    printf("API=%s Result=%s %s\n", api, pass ? "PASS" : "FAIL", detail);
    return pass ? 0 : 1;
}

// The first output of the OSVGPU adapter, so windows land on its display.
bool find_adapter(IDXGIAdapter **adapter, RECT *desktop, wchar_t *device_name)
{
    IDXGIFactory *factory = nullptr;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))))
        return false;
    bool found = false;
    for (UINT index = 0; !found; ++index) {
        IDXGIAdapter *candidate = nullptr;
        if (factory->EnumAdapters(index, &candidate) != S_OK)
            break;
        DXGI_ADAPTER_DESC desc = {};
        if (SUCCEEDED(candidate->GetDesc(&desc)) && desc.VendorId == vendor_id &&
            desc.DeviceId == device_id) {
            IDXGIOutput *output = nullptr;
            SetRect(desktop, 0, 0, 0, 0);
            device_name[0] = 0;
            if (candidate->EnumOutputs(0, &output) == S_OK) {
                DXGI_OUTPUT_DESC out = {};
                if (SUCCEEDED(output->GetDesc(&out))) {
                    *desktop = out.DesktopCoordinates;
                    wcsncpy(device_name, out.DeviceName, 31);
                    device_name[31] = 0;
                }
                output->Release();
            }
            printf("Adapter=\"%ls\" Output=\"%ls\" Rect=%ld,%ld,%ld,%ld\n", desc.Description,
                   device_name, desktop->left, desktop->top, desktop->right, desktop->bottom);
            *adapter = candidate;
            found = true;
        } else {
            candidate->Release();
        }
    }
    factory->Release();
    return found;
}

HWND make_window(const RECT &desktop)
{
    WNDCLASSW cls = {};
    cls.style = CS_OWNDC;
    cls.lpfnWndProc = DefWindowProcW;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"OsvgpuApiProbe";
    RegisterClassW(&cls);
    HWND window = CreateWindowExW(WS_EX_TOPMOST, cls.lpszClassName, L"osvgpu api probe",
        WS_POPUP | WS_VISIBLE, desktop.left + 32, desktop.top + 32, extent, extent,
        nullptr, nullptr, cls.hInstance, nullptr);
    if (window != nullptr) {
        ShowWindow(window, SW_SHOW);
        UpdateWindow(window);
    }
    return window;
}

int probe_d3d9(const RECT &desktop, const wchar_t *output)
{
    static char detail[256];
    IDirect3D9 *d3d = Direct3DCreate9(D3D_SDK_VERSION);
    if (d3d == nullptr)
        return verdict("d3d9", false, "Direct3DCreate9 returned null");
    MONITORINFOEXW monitor = {};
    monitor.cbSize = sizeof(monitor);
    UINT ordinal = UINT_MAX;
    bool ambiguous = false;
    for (UINT index = 0; index < d3d->GetAdapterCount(); ++index) {
        D3DADAPTER_IDENTIFIER9 id = {};
        if (SUCCEEDED(d3d->GetAdapterIdentifier(index, 0, &id))) {
            printf("D3D9Adapter[%u]=\"%s\" Driver=%s Vendor=0x%lx Device=0x%lx\n", index,
                   id.Description, id.Driver, id.VendorId, id.DeviceId);
            const HMONITOR handle = d3d->GetAdapterMonitor(index);
            if (id.VendorId == vendor_id && id.DeviceId == device_id &&
                output[0] != 0 && handle != nullptr && GetMonitorInfoW(handle, &monitor) &&
                _wcsicmp(monitor.szDevice, output) == 0) {
                ambiguous |= ordinal != UINT_MAX;
                ordinal = index;
            }
        }
    }
    if (ordinal == UINT_MAX || ambiguous) {
        d3d->Release();
        return verdict("d3d9", false, "no unique Direct3D 9 adapter for the OSVGPU display");
    }
    D3DCAPS9 caps = {};
    const HRESULT caps_status = d3d->GetDeviceCaps(ordinal, D3DDEVTYPE_HAL, &caps);
    printf("D3D9SelectedOrdinal=%u Output=%ls GetDeviceCaps(HAL)=0x%08lx DevCaps=0x%08lx\n",
           ordinal, output, static_cast<unsigned long>(caps_status), caps.DevCaps);
    HWND window = make_window(desktop);
    if (window == nullptr) {
        d3d->Release();
        return verdict("d3d9", false, "no probe window");
    }
    D3DPRESENT_PARAMETERS pp = {};
    pp.Windowed = TRUE;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8;
    pp.BackBufferWidth = extent;
    pp.BackBufferHeight = extent;
    pp.hDeviceWindow = window;
    IDirect3DDevice9 *device = nullptr;
    HRESULT status = d3d->CreateDevice(ordinal, D3DDEVTYPE_HAL, window,
        D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &device);
    if (FAILED(status)) {
        snprintf(detail, sizeof(detail), "CreateDevice(HAL, hardware VP)=0x%08lx",
                 static_cast<unsigned long>(status));
        const int result = verdict("d3d9", false, detail);
        DestroyWindow(window);
        d3d->Release();
        return result;
    }
    IDirect3DSurface9 *target = nullptr, *copy = nullptr;
    D3DLOCKED_RECT lock = {};
    UINT bad = extent * extent;
    status = device->Clear(0, nullptr, D3DCLEAR_TARGET, D3DCOLOR_XRGB(255, 0, 0), 1.0f, 0);
    if (SUCCEEDED(status))
        status = device->GetRenderTarget(0, &target);
    if (SUCCEEDED(status))
        status = device->CreateOffscreenPlainSurface(extent, extent, D3DFMT_X8R8G8B8,
            D3DPOOL_SYSTEMMEM, &copy, nullptr);
    if (SUCCEEDED(status))
        status = device->GetRenderTargetData(target, copy);
    if (SUCCEEDED(status))
        status = copy->LockRect(&lock, nullptr, D3DLOCK_READONLY);
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const DWORD *row = reinterpret_cast<const DWORD *>(
                static_cast<const BYTE *>(lock.pBits) + y * lock.Pitch);
            for (UINT x = 0; x < extent; ++x)
                bad += (row[x] & 0x00ffffffu) != 0x00ff0000u;
        }
        copy->UnlockRect();
    }
    HRESULT presented = device->Present(nullptr, nullptr, nullptr, nullptr);
    snprintf(detail, sizeof(detail), "clear/readback=0x%08lx bad=%u present=0x%08lx",
             static_cast<unsigned long>(status), bad, static_cast<unsigned long>(presented));
    const bool native = GetModuleHandleW(L"osvgpu-wddm-umd.dll") != nullptr &&
        GetModuleHandleW(L"d3d9on12.dll") == nullptr;
    const int result = verdict("d3d9", native && SUCCEEDED(status) && bad == 0 &&
                               SUCCEEDED(presented), detail);
    if (copy != nullptr) copy->Release();
    if (target != nullptr) target->Release();
    device->Release();
    DestroyWindow(window);
    d3d->Release();
    return result;
}

int probe_d3d10(IDXGIAdapter *adapter)
{
    static char detail[256];
    ID3D10Device *device = nullptr;
    HRESULT status = D3D10CreateDevice(adapter, D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
        D3D10_SDK_VERSION, &device);
    if (FAILED(status)) {
        snprintf(detail, sizeof(detail), "D3D10CreateDevice=0x%08lx", static_cast<unsigned long>(status));
        return verdict("d3d10", false, detail);
    }
    D3D10_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = extent;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D10_BIND_RENDER_TARGET;
    ID3D10Texture2D *target = nullptr, *staging = nullptr;
    ID3D10RenderTargetView *view = nullptr;
    D3D10_MAPPED_TEXTURE2D map = {};
    UINT bad = extent * extent;
    const FLOAT red[4] = {1, 0, 0, 1};
    status = device->CreateTexture2D(&desc, nullptr, &target);
    if (SUCCEEDED(status))
        status = device->CreateRenderTargetView(target, nullptr, &view);
    desc.Usage = D3D10_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    if (SUCCEEDED(status))
        status = device->CreateTexture2D(&desc, nullptr, &staging);
    if (SUCCEEDED(status)) {
        device->ClearRenderTargetView(view, red);
        device->CopyResource(staging, target);
        device->Flush();
        status = staging->Map(0, D3D10_MAP_READ, 0, &map);
    }
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(map.pData) + y * map.RowPitch);
            for (UINT x = 0; x < extent; ++x)
                bad += row[x] != 0xff0000ffu;
        }
        staging->Unmap(0);
    }
    snprintf(detail, sizeof(detail), "clear/readback=0x%08lx bad=%u", static_cast<unsigned long>(status), bad);
    return verdict("d3d10", SUCCEEDED(status) && bad == 0, detail);
}

int probe_d3d11(IDXGIAdapter *adapter, bool require_fl11)
{
    static char detail[256];
    const D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0, D3D_FEATURE_LEVEL_9_3, D3D_FEATURE_LEVEL_9_1,
    };
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    D3D_FEATURE_LEVEL level = static_cast<D3D_FEATURE_LEVEL>(0);
    HRESULT status = E_FAIL;
    if (require_fl11) {
        const D3D_FEATURE_LEVEL required = D3D_FEATURE_LEVEL_11_0;
        status = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            &required, 1, D3D11_SDK_VERSION, &device, &level, &context);
    } else {
        // Older runtimes reject a list that starts with 11_1; retry without it.
        for (UINT skip = 0; skip < 2 && FAILED(status); ++skip)
            status = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, levels + skip,
                static_cast<UINT>(sizeof(levels) / sizeof(levels[0])) - skip, D3D11_SDK_VERSION,
                &device, &level, &context);
    }
    if (FAILED(status)) {
        snprintf(detail, sizeof(detail), "D3D11CreateDevice=0x%08lx", static_cast<unsigned long>(status));
        return verdict(require_fl11 ? "d3d11-fl11" : "d3d11", false, detail);
    }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = extent;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    D3D11_MAPPED_SUBRESOURCE map = {};
    UINT bad = extent * extent;
    const FLOAT green[4] = {0, 1, 0, 1};
    status = device->CreateTexture2D(&desc, nullptr, &target);
    if (SUCCEEDED(status))
        status = device->CreateRenderTargetView(target, nullptr, &view);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (SUCCEEDED(status))
        status = device->CreateTexture2D(&desc, nullptr, &staging);
    if (SUCCEEDED(status)) {
        context->ClearRenderTargetView(view, green);
        context->CopyResource(staging, target);
        context->Flush();
        status = context->Map(staging, 0, D3D11_MAP_READ, 0, &map);
    }
    if (SUCCEEDED(status)) {
        bad = 0;
        for (UINT y = 0; y < extent; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(map.pData) + y * map.RowPitch);
            for (UINT x = 0; x < extent; ++x)
                bad += row[x] != 0xff00ff00u;
        }
        context->Unmap(staging, 0);
    }
    snprintf(detail, sizeof(detail), "feature_level=0x%04x clear/readback=0x%08lx bad=%u",
             static_cast<unsigned>(level), static_cast<unsigned long>(status), bad);
    return verdict(require_fl11 ? "d3d11-fl11" : "d3d11",
                   SUCCEEDED(status) && bad == 0 &&
                   (!require_fl11 || level == D3D_FEATURE_LEVEL_11_0), detail);
}

int probe_d3d12(IDXGIAdapter *adapter)
{
    static char detail[256];
    HMODULE library = LoadLibraryW(L"d3d12.dll");
    if (library == nullptr)
        return verdict("d3d12", false, "d3d12.dll unavailable");
    typedef HRESULT (WINAPI *create_fn)(IUnknown *, D3D_FEATURE_LEVEL, REFIID, void **);
    create_fn create = reinterpret_cast<create_fn>(
        reinterpret_cast<void *>(GetProcAddress(library, "D3D12CreateDevice")));
    if (create == nullptr)
        return verdict("d3d12", false, "D3D12CreateDevice export missing");
    ID3D12Device *device = nullptr;
    HRESULT status = create(adapter, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device),
                            reinterpret_cast<void **>(&device));
    snprintf(detail, sizeof(detail), "D3D12CreateDevice(11_0)=0x%08lx", static_cast<unsigned long>(status));
    return verdict("d3d12", SUCCEEDED(status), detail);
}

// opengl32 selects its installable client driver from the primary display.
// Make the OSVGPU output primary at the origin and keep the other displays
// at their relative positions.
int make_primary(const wchar_t *output)
{
    static char detail[256];
    DEVMODEW target = {};
    target.dmSize = sizeof(target);
    if (output[0] == 0 || !EnumDisplaySettingsExW(output, ENUM_CURRENT_SETTINGS, &target, 0))
        return verdict("primary", false, "OSVGPU output has no current mode");
    const POINTL origin = target.dmPosition;
    LONG worst = DISP_CHANGE_SUCCESSFUL;
    DISPLAY_DEVICEW device = {};
    device.cb = sizeof(device);
    // Stage the new primary first; Windows rejects a layout without one.
    for (DWORD pass = 0; pass < 2; ++pass)
    for (DWORD index = 0; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index) {
        if (!(device.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP))
            continue;
        DEVMODEW mode = {};
        mode.dmSize = sizeof(mode);
        if (!EnumDisplaySettingsExW(device.DeviceName, ENUM_CURRENT_SETTINGS, &mode, 0))
            continue;
        const bool is_target = wcscmp(device.DeviceName, output) == 0;
        if (is_target != (pass == 0))
            continue;
        mode.dmFields = DM_POSITION;
        mode.dmPosition.x -= origin.x;
        mode.dmPosition.y -= origin.y;
        const LONG result = ChangeDisplaySettingsExW(device.DeviceName, &mode, nullptr,
            CDS_UPDATEREGISTRY | CDS_NORESET | (is_target ? CDS_SET_PRIMARY : 0), nullptr);
        printf("Display=%ls primary=%u position=%ld,%ld result=%ld\n", device.DeviceName,
               is_target, mode.dmPosition.x, mode.dmPosition.y, result);
        if (result != DISP_CHANGE_SUCCESSFUL)
            worst = result;
    }
    const LONG applied = ChangeDisplaySettingsExW(nullptr, nullptr, nullptr, 0, nullptr);
    snprintf(detail, sizeof(detail), "staged=%ld applied=%ld", worst, applied);
    return verdict("primary", worst == DISP_CHANGE_SUCCESSFUL && applied == DISP_CHANGE_SUCCESSFUL, detail);
}

int probe_gl(const RECT &desktop)
{
    static char detail[512];
    HWND window = make_window(desktop);
    HDC dc = window ? GetDC(window) : nullptr;
    if (dc == nullptr)
        return verdict("opengl", false, "no window device context");
    PIXELFORMATDESCRIPTOR pfd = {};
    pfd.nSize = sizeof(pfd);
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    int format = ChoosePixelFormat(dc, &pfd);
    PIXELFORMATDESCRIPTOR chosen = {};
    if (format != 0)
        DescribePixelFormat(dc, format, sizeof(chosen), &chosen);
    printf("PixelFormat=%d Flags=0x%08lx GenericFormat=%u GenericAccelerated=%u\n", format,
           chosen.dwFlags, (chosen.dwFlags & PFD_GENERIC_FORMAT) != 0,
           (chosen.dwFlags & PFD_GENERIC_ACCELERATED) != 0);
    if (format == 0 || !SetPixelFormat(dc, format, &pfd)) {
        snprintf(detail, sizeof(detail), "SetPixelFormat failed error=%lu", GetLastError());
        return verdict("opengl", false, detail);
    }
    HGLRC context = wglCreateContext(dc);
    if (context == nullptr || !wglMakeCurrent(dc, context)) {
        snprintf(detail, sizeof(detail), "wglCreateContext/MakeCurrent failed error=%lu", GetLastError());
        return verdict("opengl", false, detail);
    }
    const char *vendor = reinterpret_cast<const char *>(glGetString(GL_VENDOR));
    const char *renderer = reinterpret_cast<const char *>(glGetString(GL_RENDERER));
    const char *version = reinterpret_cast<const char *>(glGetString(GL_VERSION));
    printf("GL_VENDOR=%s\nGL_RENDERER=%s\nGL_VERSION=%s\n", vendor ? vendor : "(null)",
           renderer ? renderer : "(null)", version ? version : "(null)");
    static BYTE pixels[extent * extent * 4];
    glViewport(0, 0, extent, extent);
    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    glReadBuffer(GL_BACK);
    glReadPixels(0, 0, extent, extent, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    UINT bad = 0;
    for (UINT i = 0; i < extent * extent; ++i)
        bad += pixels[i * 4] != 0 || pixels[i * 4 + 1] != 0 || pixels[i * 4 + 2] != 255;
    const GLenum error = glGetError();
    const BOOL swapped = SwapBuffers(dc);
    // The Microsoft software renderer also passes the pixel check, so the
    // verdict requires a non-generic pixel format and a non-GDI renderer.
    const bool hardware = (chosen.dwFlags & PFD_GENERIC_FORMAT) == 0 && renderer != nullptr &&
        strstr(renderer, "GDI Generic") == nullptr;
    snprintf(detail, sizeof(detail), "hardware_icd=%u bad=%u glGetError=0x%04x swap=%d",
             hardware, bad, error, swapped);
    wglMakeCurrent(nullptr, nullptr);
    wglDeleteContext(context);
    return verdict("opengl", hardware && bad == 0 && error == GL_NO_ERROR && swapped, detail);
}
}

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    if (argc != 2) {
        fprintf(stderr, "Usage: osvgpu-api-probe d3d9|d3d10|d3d11|d3d11-fl11|d3d12|opengl|primary\n");
        return 2;
    }
    IDXGIAdapter *adapter = nullptr;
    RECT desktop = {};
    wchar_t output[32] = {};
    if (!find_adapter(&adapter, &desktop, output)) {
        printf("API=%ls Result=FAIL OSVGPU adapter not found\n", argv[1]);
        return 1;
    }
    if (wcscmp(argv[1], L"d3d9") == 0) return probe_d3d9(desktop, output);
    if (wcscmp(argv[1], L"d3d10") == 0) return probe_d3d10(adapter);
    if (wcscmp(argv[1], L"d3d11") == 0) return probe_d3d11(adapter, false);
    if (wcscmp(argv[1], L"d3d11-fl11") == 0) return probe_d3d11(adapter, true);
    if (wcscmp(argv[1], L"d3d12") == 0) return probe_d3d12(adapter);
    if (wcscmp(argv[1], L"opengl") == 0) return probe_gl(desktop);
    if (wcscmp(argv[1], L"primary") == 0) return make_primary(output);
    fprintf(stderr, "unknown API\n");
    return 2;
}
