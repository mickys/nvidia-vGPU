#pragma once
#define COBJMACROS
#include <windows.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <stdio.h>

static HRESULT result(const char *step, HRESULT hr)
{
    printf("RESULT %s=0x%08lx\n", step, (unsigned long)hr);
    return hr;
}

static POINT capture_texel(DXGI_MODE_ROTATION rotation, UINT width, UINT height, LONG x, LONG y)
{
    LONG sx = x, sy = y;
    switch (rotation) {
    case DXGI_MODE_ROTATION_ROTATE90: sx = y; sy = (LONG)height-1-x; break;
    case DXGI_MODE_ROTATION_ROTATE180: sx = (LONG)width-1-x; sy = (LONG)height-1-y; break;
    case DXGI_MODE_ROTATION_ROTATE270: sx = (LONG)width-1-y; sy = x; break;
    default: break;
    }
    return (POINT){sx, sy};
}

static int sample(ID3D11Device *dev, ID3D11DeviceContext *ctx, IDXGIResource *frame,
                  const DXGI_OUTPUT_DESC *output, POINT point, COLORREF expected)
{
    ID3D11Texture2D *src = NULL, *stage = NULL;
    D3D11_TEXTURE2D_DESC desc;
    D3D11_MAPPED_SUBRESOURCE map;
    int match = -1;
    LONG x = point.x - output->DesktopCoordinates.left;
    LONG y = point.y - output->DesktopCoordinates.top;
    if (FAILED(result("QueryTexture", IDXGIResource_QueryInterface(frame,
            &IID_ID3D11Texture2D, (void **)&src)))) goto done;
    ID3D11Texture2D_GetDesc(src, &desc);
    printf("frame size=%ux%u format=%u\n", desc.Width, desc.Height, desc.Format);
    POINT texel = capture_texel(output->Rotation, desc.Width, desc.Height, x, y);
    LONG sx = texel.x, sy = texel.y;
    if (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM ||
        (UINT)sx >= desc.Width || (UINT)sy >= desc.Height) goto done;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(result("CreateStaging", ID3D11Device_CreateTexture2D(dev, &desc, NULL, &stage)))) goto done;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)stage, (ID3D11Resource *)src);
    if (FAILED(result("Map", ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)stage,
            0, D3D11_MAP_READ, 0, &map)))) goto done;
    const BYTE *p = (BYTE *)map.pData + (size_t)sy * map.RowPitch + 4*(size_t)sx;
    printf("pixel[%ld,%ld] BGRA=%02x,%02x,%02x,%02x expected RGB=%02x,%02x,%02x\n",
           sx, sy, p[0], p[1], p[2], p[3], GetRValue(expected), GetGValue(expected), GetBValue(expected));
    match = RGB(p[2], p[1], p[0]) == expected;
    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)stage, 0);
done:
    if (stage) ID3D11Texture2D_Release(stage);
    if (src) ID3D11Texture2D_Release(src);
    return match;
}

static int capture_device(ID3D11Device **device, ID3D11DeviceContext **context,
                          IDXGIOutput **output_result, DXGI_OUTPUT_DESC *description)
{
    IDXGIFactory1 *factory;
    IDXGIAdapter1 *owner = NULL;
    IDXGIOutput *selected = NULL;
    DXGI_OUTPUT_DESC out = {0};
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (FAILED(result("CreateFactory", CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)))) return 1;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1 *adapter;
        DXGI_ADAPTER_DESC1 ad;
        HRESULT hr = result("EnumAdapters1", IDXGIFactory1_EnumAdapters1(factory, i, &adapter));
        if (hr == DXGI_ERROR_NOT_FOUND) break;
        if (FAILED(hr) || FAILED(result("GetAdapterDesc", IDXGIAdapter1_GetDesc1(adapter, &ad)))) return 1;
        printf("adapter[%u] %ls %04x:%04x\n", i, ad.Description, ad.VendorId, ad.DeviceId);
        for (UINT j = 0;; ++j) {
            IDXGIOutput *output;
            DXGI_OUTPUT_DESC od;
            hr = result("EnumOutputs", IDXGIAdapter1_EnumOutputs(adapter, j, &output));
            if (hr == DXGI_ERROR_NOT_FOUND) break;
            if (FAILED(hr) || FAILED(result("GetOutputDesc", IDXGIOutput_GetDesc(output, &od)))) return 1;
            printf("output[%u,%u] %ls attached=%d origin=(%ld,%ld)\n", i,j,od.DeviceName,
                   od.AttachedToDesktop,od.DesktopCoordinates.left,od.DesktopCoordinates.top);
            if (!selected && od.AttachedToDesktop && ad.VendorId == 0x10de &&
                wcsstr(ad.Description,L"Open Source vGPU")) {
                owner = adapter;
                IDXGIAdapter1_AddRef(owner);
                selected = output;
                out = od;
            } else IDXGIOutput_Release(output);
        }
        IDXGIAdapter1_Release(adapter);
    }
    if (!selected) return 1;
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    D3D_FEATURE_LEVEL level;
    if (FAILED(result("CreateDevice", D3D11CreateDevice((IDXGIAdapter *)owner, D3D_DRIVER_TYPE_UNKNOWN,
        NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, NULL, 0, D3D11_SDK_VERSION, &dev, &level, &ctx)))) return 1;
    printf("feature level=0x%x\n", level);
    *device = dev;
    *context = ctx;
    *output_result = selected;
    *description = out;
    IDXGIAdapter1_Release(owner);
    IDXGIFactory1_Release(factory);
    return 0;
}

static HWND capture_window(DXGI_OUTPUT_DESC out, POINT *centre)
{
    HWND win = CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"",WS_VISIBLE|WS_POPUP,
        out.DesktopCoordinates.left+16,out.DesktopCoordinates.top+16,96,96,NULL,NULL,NULL,NULL);
    if (!win) return NULL;
    UpdateWindow(win);
    *centre = (POINT){48,48};
    if (!ClientToScreen(win,centre)) return NULL;
    return win;
}

static int paint_window(HWND win, COLORREF colour)
{
    HDC dc = GetDC(win);
    RECT rect;
    HBRUSH brush = CreateSolidBrush(colour);
    if (!dc || !brush || !GetClientRect(win,&rect) || !FillRect(dc,&rect,brush)) return 1;
    DeleteObject(brush);
    GdiFlush();
    ReleaseDC(win,dc);
    if (FAILED(result("DwmFlush", DwmFlush()))) return 1;
    return 0;
}
