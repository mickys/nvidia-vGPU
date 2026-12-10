#define COBJMACROS
#include <windows.h>
#include <dxgi.h>
#include <stdio.h>
#include <stdlib.h>

static HRESULT result(const char *step, HRESULT hr)
{
    printf("RESULT %s=0x%08lx\n", step, (unsigned long)hr);
    return hr;
}

static int list_output(IDXGIOutput *output, const WCHAR *name)
{
    BOOL gdi = FALSE, dxgi = FALSE;
    DEVMODEW requested = {0};
    for (DWORD i = 0;; ++i) {
        DEVMODEW mode = {.dmSize = sizeof(mode)};
        if (!EnumDisplaySettingsW(name, i, &mode)) break;
        printf("GDI %ls %lux%lu@%lu %lu bpp\n", name, mode.dmPelsWidth,
               mode.dmPelsHeight, mode.dmDisplayFrequency, mode.dmBitsPerPel);
        if (mode.dmPelsWidth == 1920 && mode.dmPelsHeight == 1080 &&
            mode.dmDisplayFrequency == 60 && mode.dmBitsPerPel == 32) {
            gdi = TRUE;
            requested = mode;
        }
    }
    UINT count = 0;
    if (FAILED(result("GetDisplayModeCount", IDXGIOutput_GetDisplayModeList(output,
        DXGI_FORMAT_R8G8B8A8_UNORM, 0, &count, NULL))) || !count) return 1;
    DXGI_MODE_DESC *modes = calloc(count, sizeof(*modes));
    if (!modes) return 1;
    HRESULT hr = result("GetDisplayModeList", IDXGIOutput_GetDisplayModeList(output,
        DXGI_FORMAT_R8G8B8A8_UNORM, 0, &count, modes));
    if (SUCCEEDED(hr)) {
        for (UINT i = 0; i < count; ++i) {
            const DXGI_MODE_DESC *mode = &modes[i];
            printf("DXGI %ls %ux%u@%u/%u\n", name, mode->Width, mode->Height,
                   mode->RefreshRate.Numerator, mode->RefreshRate.Denominator);
            if (mode->Width == 1920 && mode->Height == 1080 && mode->RefreshRate.Denominator &&
                mode->RefreshRate.Numerator == 60ull * mode->RefreshRate.Denominator)
                dxgi = TRUE;
        }
    }
    free(modes);
    requested.dmSize = sizeof(requested);
    requested.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_DISPLAYFREQUENCY | DM_BITSPERPEL;
    requested.dmPelsWidth = 1920;
    requested.dmPelsHeight = 1080;
    requested.dmBitsPerPel = 32;
    requested.dmDisplayFrequency = 60;
    LONG status = ChangeDisplaySettingsExW(name, &requested, NULL, CDS_TEST, NULL);
    printf("RESULT CDS_TEST=0x%08lx\n", (unsigned long)status);
    return !(gdi && dxgi && status == DISP_CHANGE_SUCCESSFUL);
}

int main(void)
{
    IDXGIFactory1 *factory;
    if (FAILED(result("CreateFactory", CreateDXGIFactory1(&IID_IDXGIFactory1,
                                                          (void **)&factory)))) return 1;
    BOOL found = FALSE;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1 *adapter;
        DXGI_ADAPTER_DESC1 desc;
        HRESULT hr = result("EnumAdapters1", IDXGIFactory1_EnumAdapters1(factory, i, &adapter));
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr) || FAILED(result("GetDesc1", IDXGIAdapter1_GetDesc1(adapter, &desc)))) return 1;
        if (desc.VendorId == 0x10de && wcsstr(desc.Description, L"Open Source vGPU")) {
            for (UINT j = 0;; ++j) {
                IDXGIOutput *output;
                DXGI_OUTPUT_DESC od;
                hr = result("EnumOutputs", IDXGIAdapter1_EnumOutputs(adapter, j, &output));
                if (hr == DXGI_ERROR_NOT_FOUND) break;
                if (FAILED(hr) || FAILED(result("GetDesc", IDXGIOutput_GetDesc(output, &od)))) return 1;
                if (od.AttachedToDesktop) {
                    if (list_output(output, od.DeviceName)) return 1;
                    found = TRUE;
                }
                IDXGIOutput_Release(output);
            }
        }
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    if (!found) return 1;
    puts("RESULT modes-list PASS");
    return 0;
}
