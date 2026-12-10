// SPDX-License-Identifier: MIT
#include <windows.h>
#include <dxgi1_5.h>
#include <d3d11.h>
#include <d3d12.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
struct Failure { HRESULT hr; const char *call; };
static void check(HRESULT hr,const char* call) { if (FAILED(hr)) throw Failure{hr,call}; }
#define HR(call) check((call),#call)
static void wincheck(BOOL okay,const char* name) {
    if (!okay) { DWORD e=GetLastError(); throw Failure{e?HRESULT_FROM_WIN32(e):E_FAIL,name}; }
}
static void pump() {
    MSG msg;
    while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) {
        TranslateMessage(&msg); DispatchMessageW(&msg);
    }
}
struct Handle {
    HANDLE value=nullptr;
    ~Handle() { if(value) CloseHandle(value); }
    void wait() const {
        DWORD rc=WaitForSingleObject(value,5000);
        if(rc!=WAIT_OBJECT_0) throw Failure{HRESULT_FROM_WIN32(rc==WAIT_FAILED?GetLastError():ERROR_TIMEOUT),"wait"};
    }
};
struct Window {
    HWND h;
    explicit Window(RECT area,bool hidden=false) {
        h=CreateWindowExW(WS_EX_TOPMOST,L"STATIC",L"Swapchain 661",WS_OVERLAPPEDWINDOW|(hidden?0:WS_VISIBLE),
            area.left+24,area.top+24,hidden?640:320,hidden?480:240,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        wincheck(h!=nullptr,"CreateWindowExW"); UpdateWindow(h); pump();
    }
    ~Window() { DestroyWindow(h); pump(); }
};
static HRESULT make11(IDXGIAdapter1 *a,ID3D11Device **d,ID3D11DeviceContext **ictx) {
    return D3D11CreateDevice(a,D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,d,nullptr,ictx);
}
struct Device {
    int api;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    ComPtr<ID3D11Device> d11;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D12Device> d12;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12Fence> fence;
    ComPtr<ID3D12DescriptorHeap> views;
    ComPtr<ID3D12GraphicsCommandList> list;
    std::array<ComPtr<ID3D12CommandAllocator>,3> alloc;
    UINT64 last[3]{}, serial=0;
    Handle event;
    RECT monitor{};
    Device(int a,bool warp):api(a) {
        HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        if(warp) { HR(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter))); }
        else for(UINT i=0;;++i) {
            HR(factory->EnumAdapters1(i,&adapter));
            DXGI_ADAPTER_DESC1 desc{}; HR(adapter->GetDesc1(&desc));
            if(!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) && desc.VendorId==0x10de &&
                wcsstr(desc.Description,L"Open Source vGPU")) break;
            adapter.Reset();
        }
        DXGI_ADAPTER_DESC1 ad{}; HR(adapter->GetDesc1(&ad));
        printf("RENDER adapter=%ls luid=%08lx:%08lx\n",ad.Description,(unsigned long)ad.AdapterLuid.HighPart,ad.AdapterLuid.LowPart);
        if(api==11) { HR(make11(adapter.Get(),&d11,&ctx)); printf("D3D11 feature_level=%04x\n",d11->GetFeatureLevel()); }
        else {
            HR(D3D12CreateDevice(adapter.Get(),D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&d12)));
            D3D12_COMMAND_QUEUE_DESC q{};
            HR(d12->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));

        }
        MONITORINFO mi{sizeof(mi),{},{},0};
        HMONITOR display=MonitorFromPoint({0,0},MONITOR_DEFAULTTOPRIMARY);
        ComPtr<IDXGIOutput> out;
        if(SUCCEEDED(adapter->EnumOutputs(0,&out))) {
            DXGI_OUTPUT_DESC d{}; HR(out->GetDesc(&d));
            if(d.AttachedToDesktop) display=d.Monitor;
        }
        wincheck(GetMonitorInfoW(display,&mi),"GetMonitorInfoW"); monitor=mi.rcMonitor;
    }
    void commands() {
        if(fence) return;
        for(auto& slot:alloc) HR(d12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,IID_PPV_ARGS(&slot)));
        HR(d12->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT,alloc[0].Get(),nullptr,IID_PPV_ARGS(&list)));
        HR(list->Close());
        event.value=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        wincheck(event.value!=nullptr,"CreateEventW");
        HR(d12->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    }
    IUnknown *source() { return api==11?static_cast<IUnknown*>(d11.Get()):static_cast<IUnknown*>(queue.Get()); }
    void wait(UINT64 n) {
        UINT64 done=fence->GetCompletedValue();
        if(done==UINT64_MAX) { HR(d12->GetDeviceRemovedReason()); throw Failure{DXGI_ERROR_DEVICE_REMOVED,"fence"}; }
        if(done<n) { HR(fence->SetEventOnCompletion(n,event.value)); event.wait(); }
    }
    void drain() {
        if(api==12) { commands(); HR(queue->Signal(fence.Get(),++serial)); wait(serial); }
        else { ctx->ClearState(); ctx->Flush(); }
    }
    void draw(IDXGISwapChain3 *sc,const float color[4]) {
        if(api==11) {
            ComPtr<ID3D11Texture2D> back; ComPtr<ID3D11RenderTargetView> view;
            HR(sc->GetBuffer(0,IID_PPV_ARGS(&back)));
            HR(d11->CreateRenderTargetView(back.Get(),nullptr,&view));
            ctx->ClearRenderTargetView(view.Get(),color); HR(d11->GetDeviceRemovedReason()); return;
        }
        commands();
        if(!views) {
            D3D12_DESCRIPTOR_HEAP_DESC hd={D3D12_DESCRIPTOR_HEAP_TYPE_RTV,3,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,1};
            HR(d12->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&views)));
        }
        UINT i=sc->GetCurrentBackBufferIndex();
        if(i>=alloc.size()) throw Failure{E_UNEXPECTED,"GetCurrentBackBufferIndex"};
        wait(last[i]); HR(alloc[i]->Reset()); HR(list->Reset(alloc[i].Get(),nullptr));
        ComPtr<ID3D12Resource> back; HR(sc->GetBuffer(i,IID_PPV_ARGS(&back)));
        auto view=views->GetCPUDescriptorHandleForHeapStart();
        view.ptr+=i*d12->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        d12->CreateRenderTargetView(back.Get(),nullptr,view);
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={back.Get(),0,D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET};
        list->ResourceBarrier(1,&b); list->ClearRenderTargetView(view,color,0,nullptr);
        std::swap(b.Transition.StateBefore,b.Transition.StateAfter);
        list->ResourceBarrier(1,&b); HR(list->Close());
        ID3D12CommandList *commands=list.Get(); queue->ExecuteCommandLists(1,&commands);
        HR(queue->Signal(fence.Get(),++serial)); last[i]=serial;
    }
};
using Color=std::array<float,4>;
constexpr Color red={1,0,0,1}, green={0,1,0,1}, blue={0,0,1,1};
struct Chain {
    Device& dev;
    Window window;
    ComPtr<IDXGISwapChain3> sc;
    DXGI_SWAP_CHAIN_DESC1 desc{};
    Chain(Device& d,DXGI_SWAP_EFFECT effect=DXGI_SWAP_EFFECT_FLIP_DISCARD,UINT count=2,
          DXGI_FORMAT fmt=DXGI_FORMAT_B8G8R8A8_UNORM,UINT flags=0):dev(d),window(d.monitor) {
        desc.Width=224; desc.Height=128; desc.Format=fmt; desc.SampleDesc.Count=1;
        desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT; desc.BufferCount=count;
        desc.SwapEffect=effect; desc.Flags=flags;
        ComPtr<IDXGISwapChain1> base;
        HR(d.factory->CreateSwapChainForHwnd(d.source(),window.h,&desc,nullptr,nullptr,&base));
        HR(base.As(&sc));
    }
    void frame(UINT interval,const Color& c,UINT flags=0) {
        pump(); dev.draw(sc.Get(),c.data());
        HRESULT hr=sc->Present(interval,flags);
        if(hr!=S_OK) throw Failure{hr,"Present"};
    }
    void resize(UINT w,UINT h) {
        dev.drain();
        HR(sc->ResizeBuffers(desc.BufferCount,w,h,desc.Format,desc.Flags));
        DXGI_SWAP_CHAIN_DESC1 actual{}; HR(sc->GetDesc1(&actual));
        if(actual.Width!=w || actual.Height!=h) throw Failure{E_FAIL,"resized dimensions"};
    }
};
struct Results {
    int api; unsigned pass=0,fail=0;
    template<class F> void step(const std::string& name,F action) {
        HRESULT hr=S_OK; bool ok=true;
        try { hr=action(); ok=SUCCEEDED(hr); }
        catch(Failure e) { printf("CALL %s\n",e.call); hr=e.hr; ok=false; }
        if(ok) ++pass; else ++fail;
        printf("RESULT swap661 api=%d step=%s %s hr=0x%08lx\n",api,name.c_str(),ok?"PASS":"FAIL",(unsigned long)hr);
    }
    int finish() {
        printf("RESULT swap661 api=%d pass=%u fail=%u\n",api,pass,fail);
        return fail?1:0;
    }
};

struct Capture {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<IDXGIOutputDuplication> duplication;
    DXGI_OUTPUT_DESC output{};
    explicit Capture(Device& render,HWND window) {
        HMONITOR mon=MonitorFromWindow(window,MONITOR_DEFAULTTONEAREST);
        for(UINT i=0;;++i) {
            ComPtr<IDXGIAdapter1> adapter; HR(render.factory->EnumAdapters1(i,&adapter));
            for(UINT j=0;;++j) {
                ComPtr<IDXGIOutput> out;
                HRESULT hr=adapter->EnumOutputs(j,&out);
                if(hr==DXGI_ERROR_NOT_FOUND) break;
                HR(hr); HR(out->GetDesc(&output));
                if(!output.AttachedToDesktop || output.Monitor!=mon) continue;
                DXGI_ADAPTER_DESC1 ad{}; HR(adapter->GetDesc1(&ad));
                printf("CAPTURE output=%ls adapter=%ls rotation=%d\n",output.DeviceName,ad.Description,output.Rotation);
                HR(make11(adapter.Get(),&device,&context));
                ComPtr<IDXGIOutput1> out1; HR(out.As(&out1));
                HR(out1->DuplicateOutput(device.Get(),&duplication)); return;
            }
        }
    }
    void expect(HWND window,BYTE r,BYTE g,BYTE b) {
        RECT client{}; wincheck(GetClientRect(window,&client),"GetClientRect");
        POINT pt{client.right/2,client.bottom/2}; wincheck(ClientToScreen(window,&pt),"ClientToScreen");
        LONG x=pt.x-output.DesktopCoordinates.left,y=pt.y-output.DesktopCoordinates.top;
        ULONGLONG deadline=GetTickCount64()+4000;
        HRESULT last=DXGI_ERROR_WAIT_TIMEOUT;
        while(GetTickCount64()<deadline) {
            pump();
            DXGI_OUTDUPL_FRAME_INFO info{};
            ComPtr<IDXGIResource> frame;
            HRESULT hr=duplication->AcquireNextFrame(150,&info,&frame);
            if(hr==DXGI_ERROR_WAIT_TIMEOUT) continue;
            HR(hr);
            struct Lease { IDXGIOutputDuplication* d; ~Lease(){if(d)d->ReleaseFrame();} } lease{duplication.Get()};
            ComPtr<ID3D11Texture2D> tex,stage;
            HR(frame.As(&tex)); D3D11_TEXTURE2D_DESC desc{}; tex->GetDesc(&desc);
            LONG sx=x,sy=y;
            switch(output.Rotation) {
            case DXGI_MODE_ROTATION_ROTATE90: sx=y; sy=LONG(desc.Height)-1-x; break;
            case DXGI_MODE_ROTATION_ROTATE180: sx=LONG(desc.Width)-1-x; sy=LONG(desc.Height)-1-y; break;
            case DXGI_MODE_ROTATION_ROTATE270: sx=LONG(desc.Width)-1-y; sy=x; break;
            default: break;
            }
            if(sx<0 || sy<0 || UINT(sx)>=desc.Width || UINT(sy)>=desc.Height ||
               desc.Format!=DXGI_FORMAT_B8G8R8A8_UNORM) throw Failure{E_UNEXPECTED,"duplicated surface geometry"};
            desc.Usage=D3D11_USAGE_STAGING; desc.BindFlags=desc.MiscFlags=0;
            desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
            HR(device->CreateTexture2D(&desc,nullptr,&stage));
            context->CopyResource(stage.Get(),tex.Get());
            D3D11_MAPPED_SUBRESOURCE mapped{}; HR(context->Map(stage.Get(),0,D3D11_MAP_READ,0,&mapped));
            const BYTE* p=static_cast<const BYTE*>(mapped.pData)+size_t(sy)*mapped.RowPitch+4*sx;
            const bool match=p[0]==b && p[1]==g && p[2]==r;
            printf("PIXEL xy=%ld,%ld rgb=%u,%u,%u expected=%u,%u,%u\n",pt.x,pt.y,p[2],p[1],p[0],r,g,b);
            context->Unmap(stage.Get(),0);
            hr=duplication->ReleaseFrame(); lease.d=nullptr; HR(hr);
            if(match) return;
            last=HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
        }
        throw Failure{last,"desktop pixel deadline"};
    }
};

static void pace(Chain& chain,UINT interval) {
    std::vector<double> samples;
    LARGE_INTEGER freq{},previous{},now{};
    wincheck(QueryPerformanceFrequency(&freq),"QPC frequency");
    chain.frame(interval,blue);
    QueryPerformanceCounter(&previous);
    for(UINT i=0;i<120;++i) {
        chain.frame(interval,(i&1)?red:green);
        QueryPerformanceCounter(&now);
        samples.push_back(1000.*(now.QuadPart-previous.QuadPart)/freq.QuadPart);
        previous=now;
    }
    std::sort(samples.begin(),samples.end());
    printf("PACING interval=%u frames=120 p50_ms=%.3f p95_ms=%.3f\n",interval,samples[59],samples[113]);
    chain.dev.drain();
}

static HRESULT statistics(Chain& chain) {
    DXGI_FRAME_STATISTICS stats{};
    HRESULT hr=DXGI_ERROR_FRAME_STATISTICS_DISJOINT;
    for(UINT i=0;i<8;++i) {
        chain.frame(1,(i&1)?red:blue);
        HR(DwmFlush());
        hr=chain.sc->GetFrameStatistics(&stats);
        if(hr==DXGI_ERROR_FRAME_STATISTICS_DISJOINT) continue;
        HR(hr); if(stats.PresentCount && stats.SyncQPCTime.QuadPart) break;
    }
    printf("STATS presents=%u refresh=%u sync_refresh=%u sync_qpc=%lld\n",stats.PresentCount,
        stats.PresentRefreshCount,stats.SyncRefreshCount,stats.SyncQPCTime.QuadPart);
    chain.dev.drain();
    if(SUCCEEDED(hr) && (!stats.PresentCount || !stats.SyncQPCTime.QuadPart)) return E_FAIL;
    return hr;
}

static HRESULT bgfx_chain(Device& d) {
    Window hidden(d.monitor,true);
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width=640; sd.Height=480; sd.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count=1; sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount=2; sd.Scaling=DXGI_SCALING_NONE; sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode=DXGI_ALPHA_MODE_IGNORE; sd.Flags=DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    ComPtr<IDXGIFactory5> f;
    BOOL tearing=FALSE;
    if(SUCCEEDED(d.factory.As(&f)) && SUCCEEDED(f->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,
        &tearing,sizeof(tearing))) && tearing) sd.Flags|=DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    DXGI_SWAP_CHAIN_FULLSCREEN_DESC fs{}; fs.Windowed=TRUE;
    ComPtr<IDXGISwapChain1> sc;
    printf("BGFX hidden=1 size=640x480 format=%u flags=%x scaling=%u\n",sd.Format,sd.Flags,sd.Scaling);
    return d.factory->CreateSwapChainForHwnd(d.source(),hidden.h,&sd,&fs,nullptr,&sc);
}

static HRESULT query(Device& d,D3D12_QUERY_HEAP_TYPE ht,D3D12_QUERY_TYPE qt) {
    D3D12_QUERY_HEAP_DESC desc={ht,256,1};
    ComPtr<ID3D12QueryHeap> heap;
    HR(d.d12->CreateQueryHeap(&desc,IID_PPV_ARGS(&heap)));
    UINT stride=qt==D3D12_QUERY_TYPE_PIPELINE_STATISTICS?sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS):8;
    UINT bytes=16+2*stride;
    D3D12_RESOURCE_DESC bd={D3D12_RESOURCE_DIMENSION_BUFFER,0,bytes,1,1,1,DXGI_FORMAT_UNKNOWN,
        {1,0},D3D12_TEXTURE_LAYOUT_ROW_MAJOR,D3D12_RESOURCE_FLAG_NONE};
    D3D12_HEAP_PROPERTIES props{}; props.CreationNodeMask=props.VisibleNodeMask=1;
    ComPtr<ID3D12Resource> readback,upload;
    props.Type=D3D12_HEAP_TYPE_UPLOAD;
    HR(d.d12->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&bd,D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,IID_PPV_ARGS(&upload)));
    props.Type=D3D12_HEAP_TYPE_READBACK;
    HR(d.d12->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&bd,D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,IID_PPV_ARGS(&readback)));
    void *p=nullptr; D3D12_RANGE empty{};
    HR(upload->Map(0,&empty,&p)); memset(p,0xa5,bytes); upload->Unmap(0,nullptr);
    d.drain();
    HR(d.alloc[0]->Reset()); HR(d.list->Reset(d.alloc[0].Get(),nullptr));
    d.list->CopyBufferRegion(readback.Get(),0,upload.Get(),0,bytes);
    for(UINT i=254;i<256;++i) {
        if(qt!=D3D12_QUERY_TYPE_TIMESTAMP) d.list->BeginQuery(heap.Get(),qt,i);
        d.list->EndQuery(heap.Get(),qt,i);
    }
    d.list->ResolveQueryData(heap.Get(),qt,254,2,readback.Get(),8);
    HR(d.list->Close()); ID3D12CommandList* commands=d.list.Get();
    d.queue->ExecuteCommandLists(1,&commands); d.drain();
    HR(readback->Map(0,nullptr,&p));
    const BYTE* result=static_cast<const BYTE*>(p);
    bool valid=true;
    for(UINT i=0;i<bytes;++i) {
        if(i<8 || i>=bytes-8) valid &= result[i]==0xa5;
        else if(qt!=D3D12_QUERY_TYPE_TIMESTAMP) valid &= result[i]==0;
    }
    UINT64 timestamps[2]; memcpy(timestamps,result+8,sizeof(timestamps));
    if(qt==D3D12_QUERY_TYPE_TIMESTAMP)
        valid &= timestamps[0]!=0xa5a5a5a5a5a5a5a5ull && timestamps[1]!=0xa5a5a5a5a5a5a5a5ull &&
            timestamps[1]>=timestamps[0];
    printf("QUERY type=%u count=256 first=254 resolved=2 stride=%u values=%llu,%llu guards=%s\n",
        qt,stride,timestamps[0],timestamps[1],valid?"ok":"failed");
    readback->Unmap(0,&empty);
    return valid?S_OK:E_FAIL;
}

static void scenarios(Device& d,Results& res) {
    if(d.api==12) {
        res.step("query-pipeline-statistics-256",[&](){return query(d,D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS,D3D12_QUERY_TYPE_PIPELINE_STATISTICS);});
        res.step("bgfx-hidden-640x480",[&](){return bgfx_chain(d);});
        res.step("query-occlusion",[&](){return query(d,D3D12_QUERY_HEAP_TYPE_OCCLUSION,D3D12_QUERY_TYPE_OCCLUSION);});
        res.step("query-timestamp",[&](){return query(d,D3D12_QUERY_HEAP_TYPE_TIMESTAMP,D3D12_QUERY_TYPE_TIMESTAMP);});
    }
    for(auto effect:{DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL,DXGI_SWAP_EFFECT_FLIP_DISCARD})
        for(UINT buffers:{2u,3u})
            for(auto format:{DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_R8G8B8A8_UNORM}) {
                std::string name=std::string(effect==DXGI_SWAP_EFFECT_FLIP_DISCARD?"discard":"sequential")+
                    "-"+std::to_string(buffers)+(format==DXGI_FORMAT_B8G8R8A8_UNORM?"-bgra":"-rgba");
                res.step(name,[&](){
                    Chain chain(d,effect,buffers,format);
                    for(UINT i=0;i<buffers+1;++i) {
                        UINT old=chain.sc->GetCurrentBackBufferIndex();
                        chain.frame(1,(i&1)?red:blue);
                        if(d.api==12 && old==chain.sc->GetCurrentBackBufferIndex()) return E_FAIL;
                    }
                    d.drain(); return S_OK;
                });
            }
    if(d.api==11) res.step("blt-discard",[&](){
        Chain chain(d,DXGI_SWAP_EFFECT_DISCARD,1);
        chain.frame(0,red); chain.frame(1,green); d.drain(); return S_OK;
    });
    for(UINT interval:{0u,1u}) res.step("pacing-"+std::to_string(interval),[&](){
        Chain chain(d); pace(chain,interval); return S_OK;
    });
    BOOL tearing=FALSE;
    HRESULT queried=E_FAIL;
    res.step("tearing-query",[&](){
        ComPtr<IDXGIFactory5> f;
        queried=d.factory.As(&f);
        if(SUCCEEDED(queried)) queried=f->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING,&tearing,sizeof(tearing));
        printf("TEARING supported=%d\n",tearing); return queried;
    });
    res.step("tearing-present",[&](){
        if(FAILED(queried)) return queried;
        if(!tearing) return DXGI_ERROR_UNSUPPORTED;
        Chain chain(d,DXGI_SWAP_EFFECT_FLIP_DISCARD,2,DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
        chain.frame(0,green,DXGI_PRESENT_ALLOW_TEARING); d.drain(); return S_OK;
    });
    res.step("frame-latency",[&](){
        Chain chain(d,DXGI_SWAP_EFFECT_FLIP_DISCARD,2,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
        HR(chain.sc->SetMaximumFrameLatency(1));
        Handle h{chain.sc->GetFrameLatencyWaitableObject()}; if(!h.value) return E_HANDLE;
        for(UINT i=0;i<4;++i) { h.wait(); chain.frame(1,(i&1)?red:blue); }
        d.drain(); return S_OK;
    });
    res.step("resize-three",[&](){
        Chain chain(d); chain.frame(1,green);
        for(UINT width:{180u,300u,228u}) { chain.resize(width,width-40); chain.frame(1,red); }
        d.drain(); return S_OK;
    });
    res.step("borderless-monitor",[&](){
        Chain chain(d); chain.frame(1,blue);
        SetLastError(0);
        auto old=SetWindowLongPtrW(chain.window.h,GWL_STYLE,WS_POPUP|WS_VISIBLE);
        if(!old && GetLastError()) return HRESULT_FROM_WIN32(GetLastError());
        LONG w=d.monitor.right-d.monitor.left,h=d.monitor.bottom-d.monitor.top;
        wincheck(SetWindowPos(chain.window.h,HWND_TOPMOST,d.monitor.left,d.monitor.top,w,h,
            SWP_FRAMECHANGED|SWP_SHOWWINDOW),"SetWindowPos");
        pump(); chain.resize(w,h); chain.frame(1,green);
        RECT pos{}; wincheck(GetWindowRect(chain.window.h,&pos),"GetWindowRect");
        BOOL exclusive=TRUE; HR(chain.sc->GetFullscreenState(&exclusive,nullptr));
        d.drain(); return !exclusive && EqualRect(&pos,&d.monitor)?S_OK:E_FAIL;
    });
    auto visibility=[&](DXGI_SWAP_EFFECT effect,bool minimize) {
        Chain chain(d,effect,effect==DXGI_SWAP_EFFECT_DISCARD?1:2);
        chain.frame(1,red); Window cover(d.monitor);
        if(minimize) { ShowWindow(cover.h,SW_HIDE); ShowWindow(chain.window.h,SW_MINIMIZE); }
        else {
            RECT rect{}; wincheck(GetWindowRect(chain.window.h,&rect),"GetWindowRect");
            wincheck(SetWindowPos(cover.h,HWND_TOPMOST,rect.left,rect.top,rect.right-rect.left,
                rect.bottom-rect.top,SWP_SHOWWINDOW),"cover window");
        }
        pump(); HR(DwmFlush());
        HRESULT hr=chain.sc->Present(0,DXGI_PRESENT_TEST);
        printf("VISIBILITY minimized=%u test_hr=%08lx\n",unsigned(minimize),(unsigned long)hr);
        ShowWindow(cover.h,SW_HIDE);
        if(minimize) ShowWindow(chain.window.h,SW_RESTORE);
        pump(); HR(DwmFlush()); chain.frame(1,green); d.drain();
        if(hr==DXGI_STATUS_OCCLUDED && effect!=DXGI_SWAP_EFFECT_DISCARD)
            throw Failure{hr,"unexpected flip-model occlusion status"};
        return hr;
    };
    for(bool minimize:{false,true}) {
        res.step(minimize?"minimize-flip":"occlude-flip",[&](){return visibility(DXGI_SWAP_EFFECT_FLIP_DISCARD,minimize);});
        if(d.api==11) res.step(minimize?"minimize-blt":"occlude-blt",[&](){return visibility(DXGI_SWAP_EFFECT_DISCARD,minimize);});
    }
    res.step("frame-statistics",[&](){Chain chain(d); return statistics(chain);});
    res.step("duplication-pixels",[&](){
        Chain chain(d); Capture capture(d,chain.window.h);
        chain.frame(1,red); capture.expect(chain.window.h,255,0,0);
        chain.frame(1,blue); capture.expect(chain.window.h,0,0,255);
        d.drain(); return S_OK;
    });
}
int main(int argc,char **argv) {
    int api=0; bool warp=false;
    for(int i=1;i<argc;++i) {
        if(!strcmp(argv[i],"--warp")) warp=true;
        else if(!strcmp(argv[i],"--api") && i+1<argc) {
            const char* a=argv[++i]; api=!strcmp(a,"11")?11:!strcmp(a,"12")?12:0;
        } else return 2;
    }
    if(!api) {puts("usage: swapchain_661.exe --api 11|12 [--warp]"); return 2;}
    setvbuf(stdout,nullptr,_IONBF,0); SetProcessDPIAware();
    Results results{api};
    try {
        Device d(api,warp);
        results.step("device",[](){return S_OK;});
        scenarios(d,results);
    } catch(Failure e) {
        results.step("device",[&]()->HRESULT{throw e;});
    }
    return results.finish();
}
