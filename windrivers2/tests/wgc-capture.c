#include "capture-pixel.h"
#define WIDL_using_Windows_Graphics
#define WIDL_using_Windows_Graphics_Capture
#define WIDL_using_Windows_Graphics_DirectX_Direct3D11
#include <initguid.h>
#include <roapi.h>
#include <winstring.h>
#include <windows.graphics.capture.h>
#include <windows.graphics.capture.interop.h>

/* C ABI from the SDK's windows.graphics.directx.direct3d11.interop.h. */
STDAPI CreateDirect3D11DeviceFromDXGIDevice(IDXGIDevice *, IInspectable **);
typedef struct DxgiAccess DxgiAccess;
struct DxgiAccess {
    const struct {
        HRESULT (STDMETHODCALLTYPE *QueryInterface)(DxgiAccess *, REFIID, void **);
        ULONG (STDMETHODCALLTYPE *AddRef)(DxgiAccess *);
        ULONG (STDMETHODCALLTYPE *Release)(DxgiAccess *);
        HRESULT (STDMETHODCALLTYPE *GetInterface)(DxgiAccess *, REFIID, void **);
    } *lpVtbl;
};
static const GUID access_iid = {0xa9b3d012,0x3df2,0x4ee3,{0xb8,0xd1,0x86,0x95,0xf4,0x57,0xd3,0xc1}};

static HRESULT factory(const WCHAR *name, REFIID iid, void **out)
{
    HSTRING string;
    HRESULT hr = result("WindowsCreateString", WindowsCreateString(name, wcslen(name), &string));
    if (FAILED(hr)) return hr;
    hr = result("RoGetActivationFactory", RoGetActivationFactory(string, iid, out));
    HRESULT cleanup = result("WindowsDeleteString", WindowsDeleteString(string));
    return FAILED(hr) ? hr : cleanup;
}

#define CHECK(step, call) do { if (FAILED(result(step, (call)))) return 1; } while (0)

int main(void)
{
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIOutput *output;
    DXGI_OUTPUT_DESC out;
    CHECK("RoInitialize", RoInitialize(RO_INIT_MULTITHREADED));
    if (capture_device(&dev, &ctx, &output, &out)) return 1;
    IDXGIDevice *dxgi;
    IInspectable *wrapped;
    IDirect3DDevice *device;
    CHECK("QueryDxgiDevice", ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&dxgi));
    CHECK("WrapDevice", CreateDirect3D11DeviceFromDXGIDevice(dxgi, &wrapped));
    CHECK("QueryWinRTDevice", IInspectable_QueryInterface(wrapped, &IID_IDirect3DDevice, (void **)&device));
    IGraphicsCaptureItemInterop *interop;
    IGraphicsCaptureItem *item;
    if (FAILED(factory(L"Windows.Graphics.Capture.GraphicsCaptureItem",
                       &IID_IGraphicsCaptureItemInterop, (void **)&interop))) return 1;
    CHECK("CreateForMonitor", IGraphicsCaptureItemInterop_CreateForMonitor(interop,
          out.Monitor, &IID_IGraphicsCaptureItem, (void **)&item));
    SizeInt32 size;
    CHECK("ItemSize", IGraphicsCaptureItem_get_Size(item, &size));
    IDirect3D11CaptureFramePoolStatics2 *statics;
    IDirect3D11CaptureFramePool *pool;
    IGraphicsCaptureSession *session;
    if (FAILED(factory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool",
                       &IID_IDirect3D11CaptureFramePoolStatics2, (void **)&statics))) return 1;
    CHECK("CreateFreeThreaded", IDirect3D11CaptureFramePoolStatics2_CreateFreeThreaded(statics,
          device, DirectXPixelFormat_B8G8R8A8UIntNormalized, 2, size, &pool));
    CHECK("CreateCaptureSession", IDirect3D11CaptureFramePool_CreateCaptureSession(pool, item, &session));
    POINT centre;
    HWND window = capture_window(out, &centre);
    COLORREF colour = RGB(33,137,211);
    if (!window || paint_window(window, colour)) return 1;
    CHECK("StartCapture", IGraphicsCaptureSession_StartCapture(session));
    IDirect3D11CaptureFrame *frame = NULL;
    for (int i = 0; i < 100 && !frame; ++i) {
        Sleep(50);
        CHECK("TryGetNextFrame", IDirect3D11CaptureFramePool_TryGetNextFrame(pool, &frame));
    }
    if (!frame) return 1;
    IDirect3DSurface *surface;
    DxgiAccess *access;
    IDXGIResource *resource;
    CHECK("FrameSurface", IDirect3D11CaptureFrame_get_Surface(frame, &surface));
    CHECK("QueryDxgiAccess", IDirect3DSurface_QueryInterface(surface, &access_iid, (void **)&access));
    CHECK("GetInterface", access->lpVtbl->GetInterface(access, &IID_IDXGIResource, (void **)&resource));
    /* WGC's monitor item is already in desktop orientation. */
    out.Rotation = DXGI_MODE_ROTATION_IDENTITY;
    if (sample(dev, ctx, resource, &out, centre, colour) != 1) return 1;
    puts("RESULT wgc-capture PASS");
    return 0;
}
