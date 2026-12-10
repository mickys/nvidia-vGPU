#include <windows.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <cstdio>

using Microsoft::WRL::ComPtr;

static HRESULT result(const char *step, HRESULT hr)
{
    printf("RESULT %s=0x%08lx\n", step, (unsigned long)hr);
    return hr;
}

struct Display {
    LUID luid{};
    WCHAR name[CCHDEVICENAME]{};
};

/* A mode set can invalidate the factory and duplication object. Reacquire
 * both on the same adapter LUID and desktop device name after each switch. */
static bool locate(Display &target, ComPtr<IDXGIAdapter1> &owner, ComPtr<IDXGIOutput> &out)
{
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(result("CreateFactory", CreateDXGIFactory1(IID_PPV_ARGS(&factory))))) return false;
    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        HRESULT hr = factory->EnumAdapters1(i, &adapter);
        if (hr == DXGI_ERROR_NOT_FOUND) return false;
        DXGI_ADAPTER_DESC1 ad;
        if (FAILED(result("EnumAdapter", hr)) || FAILED(result("AdapterDesc", adapter->GetDesc1(&ad)))) return false;
        if (ad.VendorId != 0x10de || !wcsstr(ad.Description, L"Open Source vGPU")) continue;
        if (target.name[0] && (target.luid.HighPart != ad.AdapterLuid.HighPart ||
                                target.luid.LowPart != ad.AdapterLuid.LowPart)) continue;
        for (UINT j = 0;; ++j) {
            ComPtr<IDXGIOutput> output;
            hr = adapter->EnumOutputs(j, &output);
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC od;
            if (FAILED(result("EnumOutput", hr)) || FAILED(result("OutputDesc", output->GetDesc(&od)))) return false;
            if (!od.AttachedToDesktop || (target.name[0] && wcscmp(target.name, od.DeviceName))) continue;
            target.luid = ad.AdapterLuid;
            wcscpy_s(target.name, od.DeviceName);
            owner = adapter;
            out = output;
            return true;
        }
    }
}

static bool frame_size(Display &target, DWORD width, DWORD height)
{
    ComPtr<IDXGIAdapter1> owner;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput1> output1;
    ComPtr<ID3D11Device> device;
    ComPtr<IDXGIOutputDuplication> dup;
    if (!locate(target, owner, output) ||
        FAILED(result("QueryOutput1", output.As(&output1))) ||
        FAILED(result("CreateDevice", D3D11CreateDevice(owner.Get(), D3D_DRIVER_TYPE_UNKNOWN,
            nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
            &device, nullptr, nullptr))) ||
        FAILED(result("DuplicateOutput", output1->DuplicateOutput(device.Get(), &dup)))) return false;
    DXGI_OUTPUT_DESC od;
    if (FAILED(result("CaptureOutputDesc", output->GetDesc(&od)))) return false;
    HWND window = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, L"STATIC", L"mode-switch",
        WS_POPUP | WS_VISIBLE, od.DesktopCoordinates.left + 16, od.DesktopCoordinates.top + 16,
        96, 48, nullptr, nullptr, nullptr, nullptr);
    if (!window) return false;
    UpdateWindow(window);
    DXGI_OUTDUPL_FRAME_INFO info{};
    ComPtr<IDXGIResource> frame;
    HRESULT hr = result("AcquireNextFrame", dup->AcquireNextFrame(1000, &info, &frame));
    DestroyWindow(window);
    if (FAILED(hr)) return false;
    ComPtr<ID3D11Texture2D> texture;
    bool ok = SUCCEEDED(result("QueryTexture", frame.As(&texture)));
    if (ok) {
        D3D11_TEXTURE2D_DESC desc;
        texture->GetDesc(&desc);
        printf("acquired=%ux%u format=%u\n", desc.Width, desc.Height, desc.Format);
        ok = desc.Width == width && desc.Height == height;
    }
    texture.Reset();
    frame.Reset();
    return SUCCEEDED(result("ReleaseFrame", dup->ReleaseFrame())) && ok;
}

static bool current(const WCHAR *name, const DEVMODEW &want)
{
    DEVMODEW got{};
    got.dmSize = sizeof(got);
    if (!EnumDisplaySettingsW(name, ENUM_CURRENT_SETTINGS, &got)) return false;
    printf("current=%lux%lu@%lu bpp=%lu rotation=%lu\n", got.dmPelsWidth, got.dmPelsHeight,
           got.dmDisplayFrequency, got.dmBitsPerPel, got.dmDisplayOrientation);
    return got.dmPelsWidth == want.dmPelsWidth && got.dmPelsHeight == want.dmPelsHeight &&
           got.dmDisplayFrequency == want.dmDisplayFrequency && got.dmBitsPerPel == want.dmBitsPerPel &&
           got.dmDisplayOrientation == want.dmDisplayOrientation && got.dmPosition.x == want.dmPosition.x &&
           got.dmPosition.y == want.dmPosition.y;
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Display target;
    {
        ComPtr<IDXGIAdapter1> owner;
        ComPtr<IDXGIOutput> output;
        if (!locate(target, owner, output)) return 1;
    }
    DEVMODEW original{};
    original.dmSize = sizeof(original);
    if (!EnumDisplaySettingsW(target.name, ENUM_CURRENT_SETTINGS, &original)) return 1;
    printf("output=%ls original=%lux%lu@%lu\n", target.name, original.dmPelsWidth,
           original.dmPelsHeight, original.dmDisplayFrequency);
    struct Mode { DWORD width, height, hz; };
    const Mode cases[] = {{1920,1080,60}, {2560,1440,120}, {3840,2160,60}};
    bool all = true;
    for (const Mode &mode : cases) {
        DEVMODEW want = original;
        want.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;
        want.dmPelsWidth = mode.width;
        want.dmPelsHeight = mode.height;
        want.dmBitsPerPel = 32;
        want.dmDisplayFrequency = mode.hz;
        LONG status = ChangeDisplaySettingsExW(target.name, &want, nullptr, CDS_TEST, nullptr);
        printf("RESULT CDS_TEST=0x%08lx\n", (unsigned long)status);
        bool applied = false, verified = false;
        if (status == DISP_CHANGE_SUCCESSFUL) {
            status = ChangeDisplaySettingsExW(target.name, &want, nullptr, 0, nullptr);
            printf("RESULT CDS_apply=0x%08lx\n", (unsigned long)status);
            applied = status == DISP_CHANGE_SUCCESSFUL;
            for (int attempt = 0; applied && !verified && attempt < 4; ++attempt) {
                Sleep(200);
                verified = current(target.name, want) && frame_size(target, mode.width, mode.height);
            }
        }
        bool restored = true;
        if (applied || !current(target.name, original)) {
            status = ChangeDisplaySettingsExW(target.name, &original, nullptr, 0, nullptr);
            restored = false;
            for (int attempt = 0; status == DISP_CHANGE_SUCCESSFUL && !restored && attempt < 5; ++attempt) {
                if (attempt) Sleep(200);
                restored = current(target.name, original);
            }
            printf("RESULT CDS_restore=0x%08lx verified=%u\n", (unsigned long)status, restored);
        }
        printf("RESULT mode %lux%lu@%lu %s\n", mode.width, mode.height, mode.hz,
               verified && restored ? "PASS" : "FAIL");
        if (!restored) return 1;
        all &= verified;
    }
    if (all) puts("RESULT mode-switch PASS");
    return all ? 0 : 1;
}
