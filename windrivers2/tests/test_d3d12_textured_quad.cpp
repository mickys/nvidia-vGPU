// SPDX-License-Identifier: MIT
#include "d3d12_render_probe.h"

static UINT frames = 1;
static HRESULT pipeline(ID3D12Device *dev, bool dynamic, ID3D12RootSignature **root,
    ID3D12PipelineState **pso)
{
    D3D12_DESCRIPTOR_RANGE ranges[] = {
        {D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0, 0, 0},
        {D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, 0}};
    D3D12_ROOT_PARAMETER params[3]{};
    for (UINT i = 0; i < 3; ++i) {
        params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[i].DescriptorTable = {1, ranges+i};
        params[i].ShaderVisibility = i == 1 ? D3D12_SHADER_VISIBILITY_VERTEX : D3D12_SHADER_VISIBILITY_PIXEL;
    }
    if (!dynamic) {
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
        params[1].Descriptor = {0,0};
    }
    D3D12_STATIC_SAMPLER_DESC sampler{};
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    D3D12_ROOT_SIGNATURE_DESC signature = {dynamic ? 3u : 2u, params, dynamic ? 0u : 1u,
        dynamic ? nullptr : &sampler, D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT};
    ComPtr<ID3DBlob> blob, vs, ps;
    CHECK_HR(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
    CHECK_HR(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(root)));
    const char shader[] =
        "cbuffer C:register(b0){ row_major float4x4 M; }; Texture2D tex:register(t0); SamplerState smp:register(s0);"
        "struct V {float4 pos:SV_Position;float2 uv:TEXCOORD0;};"
        "V vs(float2 p:POSITION){V o;o.pos=mul(float4(p,0,1),M);o.uv=p*float2(.5,-.5)+.5;return o;}"
        "float4 ps(V i):SV_Target{return tex.Sample(smp,i.uv);}";
    CHECK_HR(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, nullptr));
    CHECK_HR(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, nullptr));
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = *root;
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    const D3D12_INPUT_ELEMENT_DESC element = {"POSITION",0,DXGI_FORMAT_R32G32_FLOAT,0,0,
        D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA,0};
    desc.InputLayout = {&element,1};
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.DepthStencilState.DepthEnable = TRUE;
    desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_LESS;
    auto &blend = desc.BlendState.RenderTarget[0];
    blend.RenderTargetWriteMask = 15;
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
    desc.SampleDesc.Count = 1;
    desc.SampleMask = UINT_MAX;
    return dev->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(pso));
}

static HRESULT check(ID3D12Device *dev)
{
    const bool dynamic = frames > 1;
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC q{};
    CHECK_HR(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pso;
    CHECK_HR(pipeline(dev, dynamic, &root, &pso));
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK_HR(dev->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)));
    CHECK_HR(dev->CreateCommandList(0, q.Type, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)));
    ComPtr<ID3D12Resource> target, depth, sampled, vb, ib, constants, upload, readback;
    CHECK_HR(texture(dev, 64, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
        D3D12_RESOURCE_STATE_RENDER_TARGET, &target));
    CHECK_HR(texture(dev, 64, DXGI_FORMAT_D32_FLOAT, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL,
        D3D12_RESOURCE_STATE_DEPTH_WRITE, &depth));
    CHECK_HR(texture(dev, 2, DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_NONE,
        D3D12_RESOURCE_STATE_COPY_DEST, &sampled));
    const float points[][2] = {{-.75f,-.75f},{-.75f,.75f},{.75f,.75f},{.75f,-.75f}};
    const UINT16 indices[] = {0,1,2,2,3,0};
    CHECK_HR(buffer(dev,sizeof(points),D3D12_HEAP_TYPE_UPLOAD,&vb,points));
    CHECK_HR(buffer(dev,sizeof(indices),D3D12_HEAP_TYPE_UPLOAD,&ib,indices));
    float matrices[4][64]{};
    for (UINT i=0; i<4; ++i) {
        matrices[i][0] = ((i & 1) ^ (i >> 1)) ? -1.f : 1.f;
        matrices[i][5] = matrices[i][10] = matrices[i][15] = 1;
        matrices[i][14] = (i & 1) ? .75f : .25f;
    }
    CHECK_HR(buffer(dev,sizeof(matrices),D3D12_HEAP_TYPE_UPLOAD,&constants,matrices));
    const UINT32 colours[] = {0xff0000ff,0xff00ff00,0xffff0000,0xff00ffff};
    D3D12_TEXTURE_COPY_LOCATION src{}, dst{}, gpu_tex{}, gpu_rt{};
    src.Type = dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    auto td = sampled->GetDesc(), rd = target->GetDesc();
    UINT64 src_bytes, dst_bytes;
    dev->GetCopyableFootprints(&td,0,1,0,&src.PlacedFootprint,nullptr,nullptr,&src_bytes);
    dev->GetCopyableFootprints(&rd,0,1,0,&dst.PlacedFootprint,nullptr,nullptr,&dst_bytes);
    CHECK_HR(buffer(dev,src_bytes,D3D12_HEAP_TYPE_UPLOAD,&upload));
    CHECK_HR(buffer(dev,dst_bytes,D3D12_HEAP_TYPE_READBACK,&readback));
    void *data;
    CHECK_HR(upload->Map(0,nullptr,&data));
    BYTE *texels = static_cast<BYTE *>(data) + src.PlacedFootprint.Offset;
    memcpy(texels,colours,8);
    memcpy(texels+src.PlacedFootprint.Footprint.RowPitch,colours+2,8);
    upload->Unmap(0,nullptr);
    src.pResource=upload.Get(); dst.pResource=readback.Get();
    gpu_tex.pResource=sampled.Get(); gpu_rt.pResource=target.Get();
    ComPtr<ID3D12DescriptorHeap> rtv_heap, dsv_heap, cpu_heap, visible_heap, samplers;
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_RTV,1,false,&rtv_heap));
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_DSV,1,false,&dsv_heap));
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,5,false,&cpu_heap));
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,5,true,&visible_heap));
    auto rtv=rtv_heap->GetCPUDescriptorHandleForHeapStart(), dsv=dsv_heap->GetCPUDescriptorHandleForHeapStart();
    dev->CreateRenderTargetView(target.Get(),nullptr,rtv);
    dev->CreateDepthStencilView(depth.Get(),nullptr,dsv);
    const auto type=D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    const UINT stride=dev->GetDescriptorHandleIncrementSize(type);
    const auto cpu=cpu_heap->GetCPUDescriptorHandleForHeapStart(), visible=visible_heap->GetCPUDescriptorHandleForHeapStart();
    dev->CreateShaderResourceView(sampled.Get(),nullptr,cpu);
    for (UINT i=0; i<4; ++i) {
        D3D12_CONSTANT_BUFFER_VIEW_DESC cb={constants->GetGPUVirtualAddress()+256*i,256};
        dev->CreateConstantBufferView(&cb,{cpu.ptr+(i+1)*stride});
    }
    const D3D12_CPU_DESCRIPTOR_HANDLE from[]={{cpu.ptr},{cpu.ptr+stride}};
    const UINT sizes[]={1,4}, total=5;
    dev->CopyDescriptors(1,&visible,&total,2,from,sizes,type);
    if (dynamic) {
        CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER,1,true,&samplers));
        D3D12_SAMPLER_DESC s{};
        s.AddressU=s.AddressV=s.AddressW=D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        s.ComparisonFunc=D3D12_COMPARISON_FUNC_ALWAYS;
        s.MaxLOD=D3D12_FLOAT32_MAX;
        dev->CreateSampler(&s,samplers->GetCPUDescriptorHandleForHeapStart());
    }
    const D3D12_VERTEX_BUFFER_VIEW vertices={vb->GetGPUVirtualAddress(),sizeof(points),sizeof(points[0])};
    const D3D12_INDEX_BUFFER_VIEW index={ib->GetGPUVirtualAddress(),sizeof(indices),DXGI_FORMAT_R16_UINT};
    const D3D12_VIEWPORT viewport={0,0,64,64,0,1};
    const D3D12_RECT scissor={0,0,64,64};
    const FLOAT black[]={0,0,0,1};
    ComPtr<ID3D12Fence> fence;
    CHECK_HR(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    for (UINT frame=0; frame<frames; ++frame) {
        if (frame) {
            CHECK_HR(allocator->Reset());
            CHECK_HR(list->Reset(allocator.Get(),pso.Get()));
            transition(list.Get(),target.Get(),D3D12_RESOURCE_STATE_COPY_SOURCE,D3D12_RESOURCE_STATE_RENDER_TARGET);
        } else {
            list->CopyTextureRegion(&gpu_tex,0,0,0,&src,nullptr);
            transition(list.Get(),sampled.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        list->ClearRenderTargetView(rtv,black,0,nullptr);
        list->ClearDepthStencilView(dsv,D3D12_CLEAR_FLAG_DEPTH,1,0,0,nullptr);
        list->OMSetRenderTargets(1,&rtv,FALSE,&dsv);
        list->SetGraphicsRootSignature(root.Get());
        ID3D12DescriptorHeap *heaps[]={visible_heap.Get(),samplers.Get()};
        list->SetDescriptorHeaps(dynamic?2:1,heaps);
        const auto start=visible_heap->GetGPUDescriptorHandleForHeapStart();
        list->SetGraphicsRootDescriptorTable(0,start);
        if (dynamic) list->SetGraphicsRootDescriptorTable(2,samplers->GetGPUDescriptorHandleForHeapStart());
        list->RSSetViewports(1,&viewport); list->RSSetScissorRects(1,&scissor);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->IASetVertexBuffers(0,1,&vertices); list->IASetIndexBuffer(&index);
        for (UINT pass=0; pass<2; ++pass) {
            const UINT i=2*(frame&1)+((frame&1)^pass);
            if (dynamic) list->SetGraphicsRootDescriptorTable(1,{start.ptr+(1+i)*stride});
            else list->SetGraphicsRootConstantBufferView(1,constants->GetGPUVirtualAddress()+256*i);
            list->DrawIndexedInstanced(6,1,0,0,0);
        }
        transition(list.Get(),target.Get(),D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
        list->CopyTextureRegion(&dst,0,0,0,&gpu_rt,nullptr);
        CHECK_HR(list->Close());
        ID3D12CommandList *submitted=list.Get();
        queue->ExecuteCommandLists(1,&submitted);
        HRESULT drained=probe_d3d12_drain(queue.Get(),fence.Get(),frame+1,5000);
        if (FAILED(drained)) {
            std::printf("frame %u fence hr=0x%08lx\n",frame,static_cast<unsigned long>(drained));
            ExitProcess(probe_finish(stdout,1));
        }
        CHECK_HR(readback->Map(0,nullptr,&data));
        const BYTE *base=static_cast<const BYTE *>(data)+dst.PlacedFootprint.Offset;
        const UINT pitch=dst.PlacedFootprint.Footprint.RowPitch;
        bool ok=true;
        const UINT xy[][2]={{16,16},{48,16},{16,48},{48,48},{1,1}};
        for (UINT i=0;i<5;++i) {
            UINT32 actual;
            memcpy(&actual,base+xy[i][1]*pitch+4*xy[i][0],4);
            UINT32 expected=i<4?colours[i^(frame&1)]:0xff000000;
            if (actual!=expected) {
                std::printf("frame %u pixel %u,%u got %08x expected %08x\n",
                    frame,xy[i][0],xy[i][1],actual,expected);
                ok=false;
            }
        }
        readback->Unmap(0,nullptr);
        if (!ok) return E_FAIL;
    }
    std::printf("validated %u fenced frames\n",frames);
    return S_OK;
}

int main(int argc, char **argv)
{
    for (int i=1;i<argc;++i) {
        if (!strcmp(argv[i],"--100-frames")) {
            frames=100;
            memmove(argv+i,argv+i+1,static_cast<size_t>(argc-i)*sizeof(*argv));
            --argc;
            break;
        }
    }
    return run_probe(argc,argv,"textured indexed depth",check);
}
