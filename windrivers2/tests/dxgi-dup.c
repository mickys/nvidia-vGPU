#include "capture-pixel.h"

int main(void)
{
    ID3D11Device *dev;
    ID3D11DeviceContext *ctx;
    IDXGIOutput *selected;
    DXGI_OUTPUT_DESC out;
    if (capture_device(&dev, &ctx, &selected, &out)) return 1;
    IDXGIOutput1 *output1;
    IDXGIOutputDuplication *dup;
    if (FAILED(result("QueryOutput1", IDXGIOutput_QueryInterface(selected,&IID_IDXGIOutput1,(void **)&output1))) ||
        FAILED(result("DuplicateOutput", IDXGIOutput1_DuplicateOutput(output1,(IUnknown *)dev,&dup)))) return 1;
    POINT centre;
    HWND win = capture_window(out, &centre);
    if (!win) return 1;
    for (int attempt = 0; attempt < 10; ++attempt) {
        COLORREF colour = RGB(33+attempt,137,211);
        if (paint_window(win, colour)) return 1;
        IDXGIResource *frame;
        DXGI_OUTDUPL_FRAME_INFO info;
        HRESULT hr = result("AcquireNextFrame", IDXGIOutputDuplication_AcquireNextFrame(dup,500,&info,&frame));
        if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
        if (FAILED(hr)) return 1;
        int match = sample(dev,ctx,frame,&out,centre,colour);
        IDXGIResource_Release(frame);
        if (FAILED(result("ReleaseFrame",IDXGIOutputDuplication_ReleaseFrame(dup))) || match < 0) return 1;
        if (match) {
            puts("RESULT dxgi-dup PASS");
            return 0;
        }
    }
    return 1;
}
