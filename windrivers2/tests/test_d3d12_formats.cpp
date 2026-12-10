// SPDX-License-Identifier: MIT
#include "d3d12_render_probe.h"

static HRESULT verify(ID3D12Device *dev, DXGI_FORMAT format, const void *expected, UINT texel)
{
    D3D12_HEAP_PROPERTIES props{};
    props.Type=D3D12_HEAP_TYPE_DEFAULT;
    props.CreationNodeMask=props.VisibleNodeMask=1;
    D3D12_RESOURCE_DESC desc={D3D12_RESOURCE_DIMENSION_TEXTURE2D,0,29,17,1,3,format,{1,0},
        D3D12_TEXTURE_LAYOUT_UNKNOWN,D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    ComPtr<ID3D12Resource> target,upload,readback;
    CHECK_HR(dev->CreateCommittedResource(&props,D3D12_HEAP_FLAG_NONE,&desc,D3D12_RESOURCE_STATE_COPY_DEST,
        nullptr,IID_PPV_ARGS(&target)));
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprints[3];
    UINT64 total;
    dev->GetCopyableFootprints(&desc,0,3,0,footprints,nullptr,nullptr,&total);
    CHECK_HR(buffer(dev,total,D3D12_HEAP_TYPE_UPLOAD,&upload));
    CHECK_HR(buffer(dev,total,D3D12_HEAP_TYPE_READBACK,&readback));
    void *data;
    CHECK_HR(upload->Map(0,nullptr,&data));
    for (UINT mip=1; mip<3; ++mip) {
        const auto &f=footprints[mip];
        for (UINT y=0;y<f.Footprint.Height;++y)
            memset(static_cast<BYTE *>(data)+f.Offset+y*f.Footprint.RowPitch,0x33*mip,f.Footprint.Width*texel);
    }
    upload->Unmap(0,nullptr);
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    D3D12_COMMAND_QUEUE_DESC q{};
    CHECK_HR(dev->CreateCommandQueue(&q,IID_PPV_ARGS(&queue)));
    CHECK_HR(dev->CreateCommandAllocator(q.Type,IID_PPV_ARGS(&allocator)));
    CHECK_HR(dev->CreateCommandList(0,q.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&list)));
    ComPtr<ID3D12DescriptorHeap> rtvs;
    CHECK_HR(heap(dev,D3D12_DESCRIPTOR_HEAP_TYPE_RTV,1,false,&rtvs));
    auto rtv=rtvs->GetCPUDescriptorHandleForHeapStart();
    dev->CreateRenderTargetView(target.Get(),nullptr,rtv);
    for (UINT mip=0; mip<3; ++mip) {
        D3D12_TEXTURE_COPY_LOCATION loc{};
        loc.pResource=target.Get(); loc.SubresourceIndex=mip;
        D3D12_TEXTURE_COPY_LOCATION placed{};
        placed.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; placed.PlacedFootprint=footprints[mip];
        D3D12_RESOURCE_BARRIER b{};
        b.Transition={target.Get(),mip,D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_COPY_SOURCE};
        if (mip) {
            placed.pResource=upload.Get();
            list->CopyTextureRegion(&loc,0,0,0,&placed,nullptr);
        } else {
            transition(list.Get(),target.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_RENDER_TARGET);
            const float color[]={1,.5f,0,1};
            list->ClearRenderTargetView(rtv,color,0,nullptr);
            b.Transition.StateBefore=D3D12_RESOURCE_STATE_RENDER_TARGET;
        }
        list->ResourceBarrier(1,&b);
        placed.pResource=readback.Get();
        list->CopyTextureRegion(&placed,0,0,0,&loc,nullptr);
    }
    CHECK_HR(list->Close());
    ID3D12CommandList *submitted=list.Get(); queue->ExecuteCommandLists(1,&submitted);
    ComPtr<ID3D12Fence> fence;
    CHECK_HR(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    CHECK_HR(probe_d3d12_drain(queue.Get(),fence.Get(),1,5000));
    CHECK_HR(readback->Map(0,nullptr,&data));
    bool ok=true;
    for (UINT mip=0;mip<3;++mip) {
        const auto &f=footprints[mip];
        BYTE fill[8]; memset(fill,0x33*mip,sizeof(fill));
        for (UINT y=0;y<f.Footprint.Height;++y)
            for (UINT x=0;x<f.Footprint.Width;++x)
                ok &= !memcmp(static_cast<BYTE *>(data)+f.Offset+y*f.Footprint.RowPitch+x*texel,
                    mip ? fill : expected,texel);
    }
    readback->Unmap(0,nullptr);
    return ok ? S_OK : E_FAIL;
}
static HRESULT check(ID3D12Device *dev)
{
    const BYTE bgra[]={0,128,255,255};
    const UINT16 half[]={0x3c00,0x3800,0,0x3c00};
    const float one=1;
    CHECK_HR(verify(dev,DXGI_FORMAT_B8G8R8A8_UNORM,bgra,4));
    CHECK_HR(verify(dev,DXGI_FORMAT_R16G16B16A16_FLOAT,half,8));
    return verify(dev,DXGI_FORMAT_R32_FLOAT,&one,4);
}
int main(int argc,char **argv) { return run_probe(argc,argv,"d3d12 typed mip readback",check); }
