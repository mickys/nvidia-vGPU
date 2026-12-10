// SPDX-License-Identifier: MIT
#include "d3d12_render_probe.h"

static HRESULT check(ID3D12Device *dev)
{
    D3D12_DESCRIPTOR_RANGE ranges[]={{D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,0,0,0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV,1,7,0,1}};
    D3D12_ROOT_PARAMETER params[3]{};
    params[0].DescriptorTable={2,ranges}; params[0].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
    params[1].ParameterType=params[2].ParameterType=D3D12_ROOT_PARAMETER_TYPE_CBV;
    params[1].Descriptor={3,0}; params[1].ShaderVisibility=D3D12_SHADER_VISIBILITY_VERTEX;
    params[2].Descriptor={2,0}; params[2].ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_STATIC_SAMPLER_DESC samplers[2]{};
    for (UINT i=0;i<2;++i) {
        auto &s=samplers[i]; s.ShaderRegister=i*3;
        s.AddressU=s.AddressV=s.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s.MaxLOD=D3D12_FLOAT32_MAX; s.ShaderVisibility=D3D12_SHADER_VISIBILITY_PIXEL;
        s.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
    }
    D3D12_ROOT_SIGNATURE_DESC signature={3,params,2,samplers,D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> blob,vs,ps;
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(D3D12SerializeRootSignature(&signature,D3D_ROOT_SIGNATURE_VERSION_1,&blob,nullptr));
    CHECK_HR(dev->CreateRootSignature(0,blob->GetBufferPointer(),blob->GetBufferSize(),IID_PPV_ARGS(&root)));
    const char shader[]="cbuffer V:register(b3){float4 delta;};cbuffer P:register(b2){float4 tint;};"
        "Texture2D a:register(t0);Texture2D b:register(t7);SamplerState s:register(s0);SamplerState t:register(s3);"
        "float4 vs(float2 p:POSITION,float2 o:TEXCOORD0):SV_Position{return float4(p+o+delta.xy,0,1);}"
        "struct Out{float4 x:SV_Target0;float4 y:SV_Target1;};"
        "Out ps(float4 p:SV_Position){Out v;v.x=a.Sample(s,p.xy)*tint;v.y=b.Sample(t,p.xy)*tint;return v;}";
    CHECK_HR(D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"vs","vs_5_0",0,0,&vs,nullptr));
    CHECK_HR(D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,"ps","ps_5_0",0,0,&ps,nullptr));
    D3D12_INPUT_ELEMENT_DESC elements[]={{"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0},
        {"TEXCOORD",0,DXGI_FORMAT_R32G32_FLOAT,1,0,D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA,1}};
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature=root.Get(); desc.VS={vs->GetBufferPointer(),vs->GetBufferSize()};
    desc.PS={ps->GetBufferPointer(),ps->GetBufferSize()}; desc.InputLayout={elements,2};
    desc.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.RasterizerState.FillMode=D3D12_FILL_MODE_SOLID; desc.RasterizerState.CullMode=D3D12_CULL_MODE_BACK;
    desc.RasterizerState.DepthClipEnable=TRUE; desc.SampleDesc.Count=1; desc.SampleMask=UINT_MAX;
    desc.NumRenderTargets=2; desc.RTVFormats[0]=DXGI_FORMAT_R8G8B8A8_UNORM; desc.RTVFormats[1]=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BlendState.IndependentBlendEnable=TRUE;
    for (UINT i=0;i<2;++i) {
        auto &b=desc.BlendState.RenderTarget[i]; b.BlendEnable=TRUE; b.RenderTargetWriteMask=15;
        b.SrcBlend=i?D3D12_BLEND_ONE:D3D12_BLEND_SRC_ALPHA;
        b.DestBlend=i?D3D12_BLEND_ONE:D3D12_BLEND_INV_SRC_ALPHA;
        b.SrcBlendAlpha=D3D12_BLEND_ONE; b.DestBlendAlpha=D3D12_BLEND_ZERO;
        b.BlendOp=b.BlendOpAlpha=D3D12_BLEND_OP_ADD; b.LogicOp=D3D12_LOGIC_OP_NOOP;
    }
    ComPtr<ID3D12PipelineState> pso;
    CHECK_HR(dev->CreateGraphicsPipelineState(&desc,IID_PPV_ARGS(&pso)));
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC q{};
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK_HR(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));
    CHECK_HR(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&allocator)));
    CHECK_HR(dev->CreateCommandList(0,q.Type,allocator.Get(),pso.Get(),IID_PPV_ARGS(&list)));
    ComPtr<ID3D12Resource> images[4],vertices,instances,constants,readbacks[2];
    ComPtr<ID3D12DescriptorHeap> rtvs,srvs;
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_RTV,4,false,&rtvs));
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,2,true,&srvs));
    const auto rtv=rtvs->GetCPUDescriptorHandleForHeapStart();
    const float colors[][4]={{0,0,0,1},{0,0,1,1},{1,0,0,1},{0,1,0,1}};
    for (UINT i=0;i<4;++i) {
        CHECK_HR(texture(dev,32,desc.RTVFormats[i&1],D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,D3D12_RESOURCE_STATE_RENDER_TARGET,&images[i]));
        D3D12_CPU_DESCRIPTOR_HANDLE view={rtv.ptr+i*dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)};
        dev->CreateRenderTargetView(images[i].Get(),nullptr,view); list->ClearRenderTargetView(view,colors[i],0,nullptr);
        if (i>=2) {
            D3D12_CPU_DESCRIPTOR_HANDLE srv={srvs->GetCPUDescriptorHandleForHeapStart().ptr+
                (i-2)*dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)};
            dev->CreateShaderResourceView(images[i].Get(),nullptr,srv);
            transition(list.Get(),images[i].Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
    }
    const float points[][2]={{-1,-1},{-1,3},{3,-1}}, shifts[][2]={{8,8},{0,0}};
    float cb[128]{}; cb[64]=cb[65]=cb[66]=1; cb[67]=.5f;
    CHECK_HR(buffer(dev,sizeof(cb),D3D12_HEAP_TYPE_UPLOAD,&constants,cb));
    CHECK_HR(buffer(dev,sizeof(points),D3D12_HEAP_TYPE_UPLOAD,&vertices,points));
    CHECK_HR(buffer(dev,sizeof(shifts),D3D12_HEAP_TYPE_UPLOAD,&instances,shifts));
    const D3D12_VERTEX_BUFFER_VIEW vbs[]={{vertices->GetGPUVirtualAddress(),sizeof(points),8},
        {instances->GetGPUVirtualAddress(),sizeof(shifts),8}};
    const D3D12_VIEWPORT viewport={0,0,32,32,0,1}; const D3D12_RECT clip={4,4,26,26};
    list->SetGraphicsRootSignature(root.Get()); list->OMSetRenderTargets(2,&rtv,TRUE,nullptr);
    ID3D12DescriptorHeap *visible=srvs.Get(); list->SetDescriptorHeaps(1,&visible);
    list->SetGraphicsRootDescriptorTable(0,srvs->GetGPUDescriptorHandleForHeapStart());
    list->SetGraphicsRootConstantBufferView(1,constants->GetGPUVirtualAddress());
    list->SetGraphicsRootConstantBufferView(2,constants->GetGPUVirtualAddress()+256);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    list->IASetVertexBuffers(0,2,vbs); list->RSSetViewports(1,&viewport); list->RSSetScissorRects(1,&clip);
    list->DrawInstanced(3,2,0,0);
    UINT pitches[2];
    for (UINT i=0;i<2;++i) {
        transition(list.Get(),images[i].Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION src{},dst{};
        src.pResource=images[i].Get(); dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        auto d=images[i]->GetDesc(); UINT64 size;
        dev->GetCopyableFootprints(&d,0,1,0,&dst.PlacedFootprint,nullptr,nullptr,&size);
        CHECK_HR(buffer(dev,size,D3D12_HEAP_TYPE_READBACK,&readbacks[i]));
        dst.pResource=readbacks[i].Get(); pitches[i]=dst.PlacedFootprint.Footprint.RowPitch;
        list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
    }
    CHECK_HR(list->Close());
    ID3D12CommandList *submitted=list.Get(); queue->ExecuteCommandLists(1,&submitted);
    ComPtr<ID3D12Fence> fence;
    CHECK_HR(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    CHECK_HR(probe_d3d12_drain(queue.Get(),fence.Get(),1,5000));
    for (UINT i=0;i<2;++i) {
        void *ptr; CHECK_HR(readbacks[i]->Map(0,nullptr,&ptr));
        BYTE *corner=static_cast<BYTE *>(ptr),*center=corner+16*pitches[i]+16*4;
        bool ok=i ? corner[0]==255 && corner[1]==0 && center[0]==255 && center[1]==255 && center[2]==0 :
            corner[0]==0 && center[0]>=127 && center[0]<=128 && center[1]==0 && center[2]==0;
        readbacks[i]->Unmap(0,nullptr); if (!ok) return E_FAIL;
    }
    return S_OK;
}
int main(int argc,char **argv) { return run_probe(argc,argv,"d3d12 instanced MRT",check); }
