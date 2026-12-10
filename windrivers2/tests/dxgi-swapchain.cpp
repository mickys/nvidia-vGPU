// SPDX-License-Identifier: MIT
#include "d3d10-device-common.hpp"
#include <d3d11.h>
#include <dxgi1_4.h>
#include <dwmapi.h>

static void expect(bool ok, const char *why)
{
    if (!ok) check(E_FAIL, why);
}

static void pump()
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

struct Window {
    HWND handle = nullptr;
    ~Window() { if (handle) DestroyWindow(handle); }
};

// Sample the composed desktop at the client centre, independently of GetBuffer.
static bool displayed(HWND window, COLORREF expected)
{
    RECT rect{};
    if (!GetClientRect(window, &rect)) return false;
    POINT centre{rect.right/2, rect.bottom/2};
    if (!ClientToScreen(window, &centre)) return false;
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC copy = CreateCompatibleDC(screen);
    HBITMAP image = CreateCompatibleBitmap(screen, 3, 3);
    HGDIOBJ old = image && copy ? SelectObject(copy, image) : nullptr;
    bool ok = old && old != HGDI_ERROR &&
        BitBlt(copy, 0, 0, 3, 3, screen, centre.x-1, centre.y-1, SRCCOPY | CAPTUREBLT);
    for (int y=0; ok && y<3; ++y)
        for (int x=0; ok && x<3; ++x) ok = GetPixel(copy,x,y)==expected;
    if (old && old != HGDI_ERROR) SelectObject(copy,old);
    if (image) DeleteObject(image);
    if (copy) DeleteDC(copy);
    ReleaseDC(nullptr,screen);
    return ok;
}

static void wait_display(HWND window, COLORREF color)
{
    const ULONGLONG deadline = GetTickCount64()+2000;
    do {
        pump();
        DwmFlush();
        if (displayed(window,color)) return;
        Sleep(10);
    } while (GetTickCount64()<deadline);
    check(E_FAIL,"desktop pixels");
}

struct Scene {
    Window window;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGISwapChain> swap;
    ComPtr<ID3D10Device1> ten;
    ComPtr<ID3D11Device> eleven;
    ComPtr<ID3D11DeviceContext> context;
    COLORREF visible = CLR_INVALID;
    UINT frame = 0;

    ~Scene() { if (swap) swap->SetFullscreenState(FALSE,nullptr); }

    void open(bool use11, DXGI_SWAP_EFFECT effect)
    {
        adapter=find_adapter();
        if (use11) {
            D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_10_0;
            check(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,
                D3D11_SDK_VERSION,&eleven,nullptr,&context),"D3D11CreateDevice");
        } else ten=create_device(D3D10_FEATURE_LEVEL_10_0);
        ComPtr<IDXGIDevice> dxgi;
        check(use11 ? eleven.As(&dxgi) : ten.As(&dxgi),"DXGI device");
        adapter.Reset();
        check(dxgi->GetAdapter(&adapter),"device adapter");
        DXGI_OUTPUT_DESC od{};
        for (UINT i=0;;++i) {
            output.Reset();
            check(adapter->EnumOutputs(i,&output),"OSVGPU output");
            check(output->GetDesc(&od),"output description");
            if (od.AttachedToDesktop) break;
        }
        window.handle=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"OSVGPU swap chain",
            WS_POPUP|WS_VISIBLE,od.DesktopCoordinates.left+16,od.DesktopCoordinates.top+16,
            128,96,nullptr,nullptr,nullptr,nullptr);
        expect(window.handle!=nullptr,"create window");
        SetForegroundWindow(window.handle);
        UpdateWindow(window.handle);
        pump();
        ComPtr<IDXGIFactory> factory;
        check(adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())),"adapter factory");
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferDesc.Width=128;
        desc.BufferDesc.Height=96;
        desc.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount=2;
        desc.OutputWindow=window.handle;
        desc.Windowed=TRUE;
        desc.SwapEffect=effect;
        check(factory->CreateSwapChain(use11?static_cast<IUnknown *>(eleven.Get()):
            static_cast<IUnknown *>(ten.Get()),&desc,&swap),"CreateSwapChain");
        check(factory->MakeWindowAssociation(window.handle,DXGI_MWA_NO_ALT_ENTER),"window association");
    }

    COLORREF paint()
    {
        // Consecutive frames have different colours so a stale frame fails.
        const COLORREF palette[]={RGB(255,0,0),RGB(0,255,0),RGB(0,0,255),RGB(255,255,0)};
        const auto color=palette[frame++%4];
        float rgba[]={GetRValue(color)/255.f,GetGValue(color)/255.f,GetBValue(color)/255.f,1.f};
        UINT pixel=0;
        if (ten) {
            ComPtr<ID3D10Texture2D> back,staging;
            ComPtr<ID3D10RenderTargetView> view;
            check(swap->GetBuffer(0,IID_PPV_ARGS(back.GetAddressOf())),"GetBuffer10");
            D3D10_TEXTURE2D_DESC d;
            back->GetDesc(&d);
            check(ten->CreateRenderTargetView(back.Get(),nullptr,&view),"RTV10");
            ten->ClearRenderTargetView(view.Get(),rgba);
            d.Usage=D3D10_USAGE_STAGING; d.BindFlags=d.MiscFlags=0; d.CPUAccessFlags=D3D10_CPU_ACCESS_READ;
            check(ten->CreateTexture2D(&d,nullptr,&staging),"staging10");
            ten->CopyResource(staging.Get(),back.Get());
            D3D10_MAPPED_TEXTURE2D map;
            check(staging->Map(0,D3D10_MAP_READ,0,&map),"map10");
            memcpy(&pixel,static_cast<BYTE *>(map.pData)+(d.Height/2)*map.RowPitch+(d.Width/2)*4,4);
            staging->Unmap(0);
        } else {
            ComPtr<ID3D11Texture2D> back,staging;
            ComPtr<ID3D11RenderTargetView> view;
            check(swap->GetBuffer(0,IID_PPV_ARGS(back.GetAddressOf())),"GetBuffer11");
            D3D11_TEXTURE2D_DESC d;
            back->GetDesc(&d);
            check(eleven->CreateRenderTargetView(back.Get(),nullptr,&view),"RTV11");
            context->ClearRenderTargetView(view.Get(),rgba);
            d.Usage=D3D11_USAGE_STAGING; d.BindFlags=d.MiscFlags=0; d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            check(eleven->CreateTexture2D(&d,nullptr,&staging),"staging11");
            context->CopyResource(staging.Get(),back.Get());
            D3D11_MAPPED_SUBRESOURCE map;
            check(context->Map(staging.Get(),0,D3D11_MAP_READ,0,&map),"map11");
            memcpy(&pixel,static_cast<BYTE *>(map.pData)+(d.Height/2)*map.RowPitch+(d.Width/2)*4,4);
            context->Unmap(staging.Get(),0);
        }
        expect(pixel==(0xff000000u|RGB(GetBValue(color),GetGValue(color),GetRValue(color))),"back-buffer pixels");
        return color;
    }

    void present(UINT interval)
    {
        auto color=paint();
        const HRESULT hr=swap->Present(interval,0);
        check(hr,"Present");
        expect(hr==S_OK,"visible Present status");
        wait_display(window.handle,color);
        visible=color;
    }

    void resize()
    {
        if (context) { context->ClearState(); context->Flush(); }
        if (ten) { ten->ClearState(); ten->Flush(); }
        check(swap->ResizeBuffers(0,0,0,DXGI_FORMAT_UNKNOWN,0),"ResizeBuffers");
        RECT r{};
        expect(GetClientRect(window.handle,&r),"GetClientRect");
        DXGI_SWAP_CHAIN_DESC d{};
        check(swap->GetDesc(&d),"swap-chain dimensions");
        expect(d.BufferDesc.Width==UINT(r.right) && d.BufferDesc.Height==UINT(r.bottom),"buffer size");
    }
};

enum Case { Create, Interval0, Interval1, Test, Resize, Target, Stats, Occlusion, Full, Windowed, Cases };
static const char *names[]={"create","present0","present1","present-test","resize-buffers",
    "resize-target","statistics","occlusion","fullscreen-enter","fullscreen-leave"};

static void exercise(Scene &s,Case id,bool api11,DXGI_SWAP_EFFECT effect)
{
    if (id!=Create) expect(s.swap!=nullptr,"swap chain unavailable");
    switch (id) {
    case Create: s.open(api11,effect); s.present(0); break;
    case Interval0: s.present(0); break;
    case Interval1: s.present(1); break;
    case Test: {
        const auto before=s.visible;
        const auto next=s.paint();
        expect(s.swap->Present(0,DXGI_PRESENT_TEST)==S_OK,"visible TEST");
        wait_display(s.window.handle,before);
        expect(s.swap->Present(1,0)==S_OK,"present after TEST");
        wait_display(s.window.handle,next);
        s.visible=next;
        break;
    }
    case Resize:
        expect(SetWindowPos(s.window.handle,nullptr,0,0,160,120,SWP_NOMOVE|SWP_NOZORDER),"resize HWND");
        pump(); s.resize(); s.present(1); break;
    case Target: {
        DXGI_MODE_DESC mode{};
        mode.Width=192; mode.Height=144; mode.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        check(s.swap->ResizeTarget(&mode),"ResizeTarget");
        pump();
        RECT r{};
        expect(GetClientRect(s.window.handle,&r) && r.right==192 && r.bottom==144,"target dimensions");
        s.resize(); s.present(1); break;
    }
    case Stats: {
        DXGI_FRAME_STATISTICS first{},last{};
        HRESULT hr=s.swap->GetFrameStatistics(&first);
        if (effect==DXGI_SWAP_EFFECT_DISCARD) {
            expect(hr==DXGI_ERROR_INVALID_CALL || hr==DXGI_ERROR_UNSUPPORTED ||
                (hr==S_OK && !first.PresentCount && !first.PresentRefreshCount &&
                 !first.SyncRefreshCount && !first.SyncQPCTime.QuadPart && !first.SyncGPUTime.QuadPart),
                "windowed blt statistics");
            s.present(1); break;
        }
        if (hr==DXGI_ERROR_FRAME_STATISTICS_DISJOINT) {
            s.present(1);
            hr=s.swap->GetFrameStatistics(&first);
        }
        check(hr,"GetFrameStatistics");
        s.present(1);
        check(s.swap->GetFrameStatistics(&last),"updated frame statistics");
        expect(last.PresentCount>first.PresentCount && last.SyncQPCTime.QuadPart>=first.SyncQPCTime.QuadPart,
            "frame statistics progress");
        break;
    }
    case Occlusion: {
        ShowWindow(s.window.handle,SW_MINIMIZE);
        pump(); DwmFlush();
        HRESULT hr=s.swap->Present(0,DXGI_PRESENT_TEST);
        ShowWindow(s.window.handle,SW_RESTORE);
        pump();
        expect(hr==(effect==DXGI_SWAP_EFFECT_DISCARD?DXGI_STATUS_OCCLUDED:S_OK),"minimized TEST status");
        s.present(1); break;
    }
    case Full:
    case Windowed: {
        const BOOL enter=id==Full;
        BOOL actual=FALSE;
        check(s.swap->GetFullscreenState(&actual,nullptr),"starting fullscreen state");
        expect(actual!=enter,"fullscreen transition start");
        HRESULT hr=s.swap->SetFullscreenState(enter,enter?s.output.Get():nullptr);
        check(hr,"SetFullscreenState");
        check(s.swap->GetFullscreenState(&actual,nullptr),"ending fullscreen state");
        expect(actual==enter,"fullscreen transition end");
        pump(); s.resize(); s.present(1); break;
    }
    default: check(E_INVALIDARG,"case");
    }
}

int main(int argc,char **argv)
{
    if (argc!=2 || (strcmp(argv[1],"d3d10") && strcmp(argv[1],"d3d11"))) return 2;
    SetProcessDPIAware();
    const struct { DXGI_SWAP_EFFECT effect; const char *name; } models[]={
        {DXGI_SWAP_EFFECT_DISCARD,"discard"},{DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,"flip-sequential"},
        {DXGI_SWAP_EFFECT_FLIP_DISCARD,"flip-discard"}};
    bool ok=true;
    for (const auto &model:models) {
        Scene s;
        for (int i=0;i<Cases;++i) {
            bool passed=true;
            try { exercise(s,static_cast<Case>(i),!strcmp(argv[1],"d3d11"),model.effect); }
            catch (HRESULT) { passed=false; ok=false; }
            std::printf("RESULT %s %s %s %s\n",argv[1],model.name,names[i],passed?"PASS":"FAIL");
        }
    }
    return ok?0:1;
}
