// SPDX-License-Identifier: MIT
#include "d3d12_render_probe.h"
#include <dxgi1_4.h>

static void step(const char *s) { std::printf("STEP %s\n", s); std::fflush(stdout); }
#define HR(expr) do { step(#expr); HRESULT result_=(expr); std::printf("hr=%08lx\n",(unsigned long)result_); if (FAILED(result_)) return result_; } while (0)
#define CMD(expr) do { step(#expr); expr; } while (0)
struct Event {
    HANDLE value;
    ~Event() { if (value) CloseHandle(value); }
};
static HRESULT startup_caps(ID3D12Device *dev, bool hardware)
{
    D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
    D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
    D3D_FEATURE_LEVEL levels[]={D3D_FEATURE_LEVEL_12_1,D3D_FEATURE_LEVEL_12_0,D3D_FEATURE_LEVEL_11_1,D3D_FEATURE_LEVEL_11_0};
    D3D12_FEATURE_DATA_FEATURE_LEVELS fl={4,levels,D3D_FEATURE_LEVEL_11_0};
    D3D12_FEATURE_DATA_SHADER_MODEL sm={D3D_SHADER_MODEL_6_0};
    D3D12_FEATURE_DATA_ROOT_SIGNATURE root={D3D_ROOT_SIGNATURE_VERSION_1_1};
    D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT va{};
#define QUERY(key,v) HR(dev->CheckFeatureSupport(D3D12_FEATURE_##key,&v,sizeof(v)))
    QUERY(D3D12_OPTIONS,options); QUERY(ARCHITECTURE1,arch); QUERY(FEATURE_LEVELS,fl);
    QUERY(SHADER_MODEL,sm); QUERY(ROOT_SIGNATURE,root); QUERY(GPU_VIRTUAL_ADDRESS_SUPPORT,va);
    std::printf("binding=%d heap=%d UMA=%d coherentUMA=%d isolatedMMU=%d level=%x shader=%x root=%x GPUVA=%u/%u\n",
        options.ResourceBindingTier,options.ResourceHeapTier,arch.UMA,arch.CacheCoherentUMA,arch.IsolatedMMU,
        fl.MaxSupportedFeatureLevel,sm.HighestShaderModel,root.HighestVersion,va.MaxGPUVirtualAddressBitsPerResource,
        va.MaxGPUVirtualAddressBitsPerProcess);
    if ((arch.CacheCoherentUMA && !arch.UMA) || options.ResourceBindingTier<1 || options.ResourceHeapTier<1 ||
        fl.MaxSupportedFeatureLevel<D3D_FEATURE_LEVEL_11_0 || sm.HighestShaderModel<D3D_SHADER_MODEL_5_1 ||
        root.HighestVersion<D3D_ROOT_SIGNATURE_VERSION_1_1 || !va.MaxGPUVirtualAddressBitsPerResource ||
        !va.MaxGPUVirtualAddressBitsPerProcess) return E_FAIL;
    const DXGI_FORMAT formats[]={DXGI_FORMAT_R8G8B8A8_UNORM,DXGI_FORMAT_B8G8R8A8_UNORM,DXGI_FORMAT_D32_FLOAT};
    for (auto format : formats) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT f{}; f.Format=format;
        QUERY(FORMAT_SUPPORT,f);
        UINT need=format==DXGI_FORMAT_D32_FLOAT ? D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL :
            D3D12_FORMAT_SUPPORT1_RENDER_TARGET|D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE|D3D12_FORMAT_SUPPORT1_BLENDABLE;
        if (hardware && format!=DXGI_FORMAT_D32_FLOAT) need |= D3D12_FORMAT_SUPPORT1_DISPLAY;
        std::printf("format=%d support=%x/%x\n",format,f.Support1,f.Support2);
        if ((f.Support1 & need)!=need) return E_FAIL;
    }
#undef QUERY
    return S_OK;
}

static HRESULT pipeline(ID3D12Device *dev,ID3D12RootSignature **root,ID3D12PipelineState **pso)
{
    D3D12_DESCRIPTOR_RANGE range={D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0};
    D3D12_ROOT_PARAMETER params[2]{};
    params[0].ParameterType=D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    params[0].Constants={0,0,16}; params[0].ShaderVisibility=D3D12_SHADER_VISIBILITY_VERTEX;
    params[1].DescriptorTable={1,&range}; params[1].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samp{};
    samp.AddressU=samp.AddressV=samp.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    samp.Filter=D3D12_FILTER_MIN_MAG_MIP_LINEAR; samp.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
    samp.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature={2,params,1,&samp,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> blob,vs,ps;
    HR(D3D12SerializeRootSignature(&signature,D3D_ROOT_SIGNATURE_VERSION_1,&blob,nullptr));
    HR(dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(root)));
    const char hlsl[]="cbuffer C:register(b0){float4x4 M;}; Texture2D tex:register(t0);SamplerState s:register(s0);"
        "struct V{float4 p:SV_Position;float4 c:COLOR0;float2 uv:TEXCOORD0;};"
        "V vs(float2 p:POSITION,float2 uv:TEXCOORD0,float4 c:COLOR0){V o;o.p=mul(M,float4(p,0,1));o.uv=uv;o.c=c;return o;}"
        "float4 ps(V i):SV_Target{return i.c*tex.Sample(s,i.uv);}";
    HR(D3DCompile(hlsl,sizeof(hlsl)-1,nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&vs,nullptr));
    HR(D3DCompile(hlsl,sizeof(hlsl)-1,nullptr,nullptr,nullptr,"ps","ps_5_0",0,0,&ps,nullptr));
    D3D12_INPUT_ELEMENT_DESC elements[]={{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,0,8,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R8G8B8A8_UNORM,0,16,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC d{};
    d.pRootSignature=*root; d.VS={vs->GetBufferPointer(),vs->GetBufferSize()}; d.PS={ps->GetBufferPointer(),ps->GetBufferSize()};
    d.InputLayout={elements,3}; d.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    d.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID; d.RasterizerState.CullMode=D3D12_CULL_MODE_NONE;
    d.RasterizerState.DepthClipEnable=TRUE; d.SampleDesc.Count=1; d.SampleMask=UINT_MAX;
    d.NumRenderTargets=1; d.RTVFormats[0]=DXGI_FORMAT_R8G8B8A8_UNORM;
    auto &b=d.BlendState.RenderTarget[0]; b.BlendEnable=TRUE; b.RenderTargetWriteMask=15;
    b.SrcBlend=D3D12_BLEND_SRC_ALPHA; b.SrcBlendAlpha=D3D12_BLEND_ONE;
    b.DestBlend=b.DestBlendAlpha=D3D12_BLEND_INV_SRC_ALPHA; b.BlendOp=b.BlendOpAlpha=D3D12_BLEND_OP_ADD;
    HR(dev->CreateGraphicsPipelineState(&d,IID_PPV_ARGS(pso))); return S_OK;
}

static HRESULT check(ID3D12Device *dev, probe_adapter expected_adapter)
{
    step("CreateWindowExW");
    struct Window {
        HWND value=CreateWindowExW(0,L"STATIC",L"D3D12 ImGui sequence",WS_POPUP|WS_VISIBLE,60,60,64,64,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        ~Window(){if (value) DestroyWindow(value);}
    } w;
    if (!w.value) return HRESULT_FROM_WIN32(GetLastError());
    ComPtr<ID3D12DescriptorHeap> rtvs,srvs;
    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc={D3D12_DESCRIPTOR_HEAP_TYPE_RTV,2,D3D12_DESCRIPTOR_HEAP_FLAG_NONE,1};
    HR(dev->CreateDescriptorHeap(&rtv_desc,IID_PPV_ARGS(&rtvs)));
    step("GetDescriptorHandleIncrementSize RTV");
    UINT rtv_stride=dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    if (!rtv_stride || !rtvs->GetCPUDescriptorHandleForHeapStart().ptr) return E_FAIL;
    HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,64,true,&srvs));
    D3D12_COMMAND_QUEUE_DESC q{};
    ComPtr<ID3D12CommandQueue> queue;
    HR(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> alloc[3];
    for (auto &a:alloc) { HR(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&a))); }
    ComPtr<ID3D12GraphicsCommandList> list;
    HR(dev->CreateCommandList(0,q.Type,alloc[0].Get(),nullptr,IID_PPV_ARGS(&list)));
    HR(list->Close());
    ComPtr<ID3D12Fence> fence;
    HR(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    step("CreateEvent"); Event done{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
    if (!done.value) return HRESULT_FROM_WIN32(GetLastError());
    ComPtr<IDXGIFactory4> factory; ComPtr<IDXGISwapChain1> base; ComPtr<IDXGISwapChain3> swap;
    HR(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter1> adapter;
    HR(factory->EnumAdapterByLuid(dev->GetAdapterLuid(),IID_PPV_ARGS(&adapter)));
    DXGI_ADAPTER_DESC1 desc{};
    HR(adapter->GetDesc1(&desc));
    std::printf("adapter=%ls PCI=%04x:%04x\n",desc.Description,desc.VendorId,desc.DeviceId);
    if (!probe_adapter_matches(expected_adapter,desc.Description,desc.VendorId,desc.DeviceId,
            !!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))) return E_FAIL;
    DXGI_SWAP_CHAIN_DESC1 sd{}; sd.BufferCount=2; sd.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count=1; sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD; sd.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    HR(factory->CreateSwapChainForHwnd(queue.Get(),w.value,&sd,nullptr,nullptr,&base));
    HR(base.As(&swap)); HR(swap->SetMaximumFrameLatency(2));
    step("GetFrameLatencyWaitableObject"); Event latency{swap->GetFrameLatencyWaitableObject()};
    if (!latency.value) return E_FAIL;
    auto make_views=[&](UINT count) -> HRESULT {
        for (UINT i=0;i<count;++i) {
            ComPtr<ID3D12Resource> back;
            HR(swap->GetBuffer(i,IID_PPV_ARGS(&back)));
            CMD(dev->CreateRenderTargetView(back.Get(),nullptr,{rtvs->GetCPUDescriptorHandleForHeapStart().ptr+i*rtv_stride}));
        }
        return S_OK;
    };
    HR(make_views(2));
    ComPtr<ID3D12RootSignature> root; ComPtr<ID3D12PipelineState> pso;
    HR(pipeline(dev,&root,&pso));
    ComPtr<ID3D12Resource> font,upload,vb,ib,rb;
    HR(texture(dev,2,sd.Format,D3D12_RESOURCE_FLAG_NONE,D3D12_RESOURCE_STATE_COPY_DEST,&font));
    D3D12_TEXTURE_COPY_LOCATION footprint{},fontloc{}; footprint.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    auto fd=font->GetDesc(); UINT64 size;
    CMD(dev->GetCopyableFootprints(&fd,0,1,0,&footprint.PlacedFootprint,nullptr,nullptr,&size));
    HR(buffer(dev,size,D3D12_HEAP_TYPE_UPLOAD,&upload)); void *data;
    HR(upload->Map(0,nullptr,&data)); memset(data,255,size); CMD(upload->Unmap(0,nullptr));
    footprint.pResource=upload.Get(); fontloc.pResource=font.Get();
    HR(list->Reset(alloc[2].Get(),nullptr));
    CMD(list->CopyTextureRegion(&fontloc,0,0,0,&footprint,nullptr));
    CMD(transition(list.Get(),font.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
    HR(list->Close());
    ID3D12CommandList *submitted=list.Get();
    CMD(queue->ExecuteCommandLists(1,&submitted)); HR(queue->Signal(fence.Get(),1));
    HR(fence->SetEventOnCompletion(1,done.value));
    step("font fence wait"); if (WaitForSingleObject(done.value,5000)!=WAIT_OBJECT_0) return E_FAIL;
    CMD(dev->CreateShaderResourceView(font.Get(),nullptr,srvs->GetCPUDescriptorHandleForHeapStart()));
    struct Vertex {float x,y,u,v; UINT color;};
    const Vertex vertices[]={{0,0,0,0,0xff00ff00},{-1,-1,0,0,0xff00ff00},{-1,3,0,1,0xff00ff00},{3,-1,1,0,0xff00ff00}};
    const UINT16 indices[]={0,0,0,0,1,2};
    HR(buffer(dev,sizeof(vertices),D3D12_HEAP_TYPE_UPLOAD,&vb));
    HR(buffer(dev,sizeof(indices),D3D12_HEAP_TYPE_UPLOAD,&ib));
    HR(vb->Map(0,nullptr,&data)); memcpy(data,vertices,sizeof(vertices)); CMD(vb->Unmap(0,nullptr));
    HR(ib->Map(0,nullptr,&data)); memcpy(data,indices,sizeof(indices)); CMD(ib->Unmap(0,nullptr));
    const D3D12_VERTEX_BUFFER_VIEW v={vb->GetGPUVirtualAddress(),sizeof(vertices),sizeof(Vertex)};
    const D3D12_INDEX_BUFFER_VIEW ind={ib->GetGPUVirtualAddress(),sizeof(indices),DXGI_FORMAT_R16_UINT};
    const float matrix[]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    for (UINT frame=0;frame<2;++frame) {
        if (frame) {
            HR(swap->ResizeBuffers(3,80,80,sd.Format,sd.Flags));
            rtvs.Reset();
            rtv_desc.NumDescriptors=3;
            HR(dev->CreateDescriptorHeap(&rtv_desc,IID_PPV_ARGS(&rtvs)));
            HR(make_views(3));
        }
        step("frame latency wait"); if (WaitForSingleObject(latency.value,5000)!=WAIT_OBJECT_0) return E_FAIL;
        UINT i=swap->GetCurrentBackBufferIndex(); ComPtr<ID3D12Resource> back;
        HR(swap->GetBuffer(i,IID_PPV_ARGS(&back))); auto desc=back->GetDesc();
        CMD(dev->GetCopyableFootprints(&desc,0,1,0,&footprint.PlacedFootprint,nullptr,nullptr,&size));
        rb.Reset(); HR(buffer(dev,size,D3D12_HEAP_TYPE_READBACK,&rb)); footprint.pResource=rb.Get();
        HR(alloc[frame]->Reset()); HR(list->Reset(alloc[frame].Get(),nullptr));
        CMD(transition(list.Get(),back.Get(),D3D12_RESOURCE_STATE_PRESENT,D3D12_RESOURCE_STATE_RENDER_TARGET));
        D3D12_CPU_DESCRIPTOR_HANDLE rtv={rtvs->GetCPUDescriptorHandleForHeapStart().ptr+i*rtv_stride};
        const float black[]={0,0,0,1}; CMD(list->ClearRenderTargetView(rtv,black,0,nullptr));
        CMD(list->OMSetRenderTargets(1,&rtv,FALSE,nullptr));
        ID3D12DescriptorHeap *visible=srvs.Get(); CMD(list->SetDescriptorHeaps(1,&visible));
        D3D12_VIEWPORT vp={0,0,float(desc.Width),float(desc.Height),0,1}; D3D12_RECT rect={4,4,40,40};
        CMD(list->RSSetViewports(1,&vp)); CMD(list->IASetVertexBuffers(0,1,&v)); CMD(list->IASetIndexBuffer(&ind));
        CMD(list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST)); CMD(list->SetPipelineState(pso.Get()));
        CMD(list->SetGraphicsRootSignature(root.Get())); CMD(list->SetGraphicsRoot32BitConstants(0,16,matrix,0));
        CMD(list->OMSetBlendFactor(black)); CMD(list->SetGraphicsRootDescriptorTable(1,srvs->GetGPUDescriptorHandleForHeapStart()));
        for (UINT draw=0;draw<12;++draw) { CMD(list->RSSetScissorRects(1,&rect)); CMD(list->DrawIndexedInstanced(3,1,3,1,0)); }
        CMD(transition(list.Get(),back.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE));
        D3D12_TEXTURE_COPY_LOCATION src{}; src.pResource=back.Get();
        CMD(list->CopyTextureRegion(&footprint,0,0,0,&src,nullptr));
        CMD(transition(list.Get(),back.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_PRESENT));
        HR(list->Close()); CMD(queue->ExecuteCommandLists(1,&submitted)); HR(swap->Present(1,0));
        HR(queue->Signal(fence.Get(),frame+2)); HR(fence->SetEventOnCompletion(frame+2,done.value));
        step("frame fence wait"); if (WaitForSingleObject(done.value,5000)!=WAIT_OBJECT_0) return E_FAIL;
        HR(rb->Map(0,nullptr,&data)); auto pixel=static_cast<BYTE *>(data);
        UINT32 inside,corner; memcpy(&inside,pixel+16*footprint.PlacedFootprint.Footprint.RowPitch+16*4,4);
        memcpy(&corner,pixel,4); CMD(rb->Unmap(0,nullptr));
        std::printf("PIXELS inside=%08x corner=%08x\n",inside,corner);
        if (inside!=0xff00ff00 || corner!=0xff000000) return E_FAIL;
    }
    return S_OK;
}
int main(int argc,char **argv)
{
    setvbuf(stdout,nullptr,_IONBF,0);
    int identity=probe_reference_identity(argc,argv);
    if (identity>=0) return identity;
    probe_options options{};
    if (!probe_parse(argc,argv,nullptr,nullptr,&options)) return 2;
    ComPtr<ID3D12Device> device;
    step("D3D12CreateDevice FL11_0");
    HRESULT hr=options.adapter==PROBE_OURS ?
        D3D12CreateDevice(nullptr,D3D_FEATURE_LEVEL_11_0,IID_PPV_ARGS(&device)) :
        probe_d3d12_create(options.adapter,D3D_FEATURE_LEVEL_11_0,&device,nullptr);
    std::printf("hr=%08lx\n",(unsigned long)hr);
    if (SUCCEEDED(hr)) {
        auto id=device->GetAdapterLuid();
        std::printf("adapter LUID=%08lx:%08lx\n",(unsigned long)id.HighPart,(unsigned long)id.LowPart);
        HRESULT caps=startup_caps(device.Get(),options.adapter==PROBE_OURS);
        hr=check(device.Get(),options.adapter);
        if (SUCCEEDED(hr)) hr=caps;
    }
    std::printf("hr=%08lx\n",(unsigned long)hr);
    probe_result(stdout,"d3d12 ImGui sequence",SUCCEEDED(hr));
    return probe_finish(stdout,FAILED(hr));
}
