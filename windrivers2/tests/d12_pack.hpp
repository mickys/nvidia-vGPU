// SPDX-License-Identifier: MIT
#pragma once
#include "native_harness/d3d.h"
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

using Microsoft::WRL::ComPtr;
inline const char *test_name;
[[noreturn]] inline void fail(const char *operation, HRESULT hr, int line)
{
    printf("line=%d operation=%s hr=%08lx\nRESULT %s FAIL\n",line,operation,(DWORD)hr,test_name);
    fflush(stdout);
    // A failed signal or wait can leave GPU work outstanding.
    ExitProcess(1);
}
#define CHECK_HR(expr) do { HRESULT status=(expr); if(FAILED(status)) fail(#expr,status,__LINE__); } while(0)
#define REQUIRE(expr) do { if(!(expr)) fail(#expr,E_FAIL,__LINE__); } while(0)

struct Gpu {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE event=nullptr;
    UINT64 serial=0;
    ~Gpu(){if(event) CloseHandle(event);}
    void commands() {
        D3D12_COMMAND_QUEUE_DESC desc={};
        desc.Type=D3D12_COMMAND_LIST_TYPE_DIRECT;
        CHECK_HR(device->CreateCommandQueue(&desc,IID_PPV_ARGS(&queue)));
        CHECK_HR(device->CreateCommandAllocator(desc.Type,IID_PPV_ARGS(&allocator)));
        CHECK_HR(device->CreateCommandList(0,desc.Type,allocator.Get(),nullptr,IID_PPV_ARGS(&list)));
        CHECK_HR(device->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
        event=CreateEventW(nullptr,FALSE,FALSE,nullptr);
        REQUIRE(event);
    }
    void drain() {
        CHECK_HR(queue->Signal(fence.Get(),++serial));
        CHECK_HR(fence->SetEventOnCompletion(serial,event));
        REQUIRE(WaitForSingleObject(event,5000)==WAIT_OBJECT_0);
        const UINT64 completed=fence->GetCompletedValue();
        REQUIRE(completed!=UINT64_MAX && completed>=serial);
        CHECK_HR(device->GetDeviceRemovedReason());
    }
    void submit() {
        CHECK_HR(list->Close());
        ID3D12CommandList *batch[]={list.Get()};
        queue->ExecuteCommandLists(1,batch);
        drain();
    }
    void reset() {
        CHECK_HR(allocator->Reset());
        CHECK_HR(list->Reset(allocator.Get(),nullptr));
    }
    ComPtr<ID3D12Resource> resource(D3D12_HEAP_TYPE type,const D3D12_RESOURCE_DESC &desc,D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap={};
        heap.Type=type; heap.CreationNodeMask=heap.VisibleNodeMask=1;
        ComPtr<ID3D12Resource> res;
        CHECK_HR(device->CreateCommittedResource(&heap,D3D12_HEAP_FLAG_NONE,&desc,state,nullptr,IID_PPV_ARGS(&res)));
        return res;
    }
    ComPtr<ID3D12Resource> buffer(D3D12_HEAP_TYPE type,UINT64 bytes) {
        D3D12_RESOURCE_DESC desc={};
        desc.Dimension=D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width=bytes; desc.Height=desc.DepthOrArraySize=desc.MipLevels=desc.SampleDesc.Count=1;
        desc.Layout=D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return resource(type,desc,type==D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COPY_DEST);
    }
    // A packed RGBA8 buffer supplies pixels even before texture copies work.
    void copy_pixels(UINT count,UINT seed) {
        const UINT bytes=count*sizeof(UINT);
        auto upload=buffer(D3D12_HEAP_TYPE_UPLOAD,bytes+16);
        auto readback=buffer(D3D12_HEAP_TYPE_READBACK,bytes+32);
        void *mapped;
        D3D12_RANGE empty={0,0};
        CHECK_HR(upload->Map(0,&empty,&mapped));
        for(UINT i=0;i<count;++i) static_cast<UINT*>(mapped)[4+i]=seed^(0x1020305u*i);
        D3D12_RANGE written={16,16+bytes};
        upload->Unmap(0,&written);
        CHECK_HR(readback->Map(0,&empty,&mapped));
        memset(mapped,0xa5,bytes+32);
        readback->Unmap(0,nullptr);
        list->CopyBufferRegion(readback.Get(),16,upload.Get(),16,bytes);
        submit();
        D3D12_RANGE inspect={0,bytes+32};
        CHECK_HR(readback->Map(0,&inspect,&mapped));
        for(UINT i=0;i<count+8;++i) {
            UINT expected=(i<4 || i>=count+4) ? 0xa5a5a5a5u : seed^(0x1020305u*(i-4));
            UINT got=static_cast<const UINT*>(mapped)[i];
            if(got!=expected) printf("word=%u expected=%08x actual=%08x\n",i,expected,got);
            REQUIRE(got==expected);
        }
        readback->Unmap(0,&empty);
    }
    void barrier(ID3D12Resource *res,D3D12_RESOURCE_STATES before,D3D12_RESOURCE_STATES after) {
        D3D12_RESOURCE_BARRIER b={};
        b.Type=D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition={res,D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,before,after};
        list->ResourceBarrier(1,&b);
    }
    // Microsoft readback contract: https://learn.microsoft.com/windows/win32/direct3d12/readback-data-using-heaps
    // Precondition: RGBA8 target in RENDER_TARGET. Restore requested final state.
    void clear_readback(ID3D12Resource *target,D3D12_RESOURCE_STATES finalState) {
        ComPtr<ID3D12DescriptorHeap> heap;
        D3D12_DESCRIPTOR_HEAP_DESC hd={};
        hd.Type=D3D12_DESCRIPTOR_HEAP_TYPE_RTV; hd.NumDescriptors=1;
        CHECK_HR(device->CreateDescriptorHeap(&hd,IID_PPV_ARGS(&heap)));
        auto rtv=heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateRenderTargetView(target,nullptr,rtv);
        const float blue[]={0,0,1,1},green[]={0,1,0,1};
        D3D12_RECT rect={2,1,6,3};
        list->ClearRenderTargetView(rtv,blue,0,nullptr);
        list->ClearRenderTargetView(rtv,green,1,&rect);
        barrier(target,D3D12_RESOURCE_STATE_RENDER_TARGET,D3D12_RESOURCE_STATE_COPY_SOURCE);
        const auto desc=target->GetDesc();
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout={};
        UINT64 bytes=0;
        device->GetCopyableFootprints(&desc,0,1,0,&layout,nullptr,nullptr,&bytes);
        REQUIRE(bytes && bytes<1024*1024 && layout.Footprint.RowPitch>=desc.Width*4);
        auto readback=buffer(D3D12_HEAP_TYPE_READBACK,bytes);
        D3D12_TEXTURE_COPY_LOCATION dst={},src={};
        dst.pResource=readback.Get(); dst.Type=D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT; dst.PlacedFootprint=layout;
        src.pResource=target; src.Type=D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dst,0,0,0,&src,nullptr);
        if(finalState!=D3D12_RESOURCE_STATE_COPY_SOURCE) barrier(target,D3D12_RESOURCE_STATE_COPY_SOURCE,finalState);
        submit();
        void *mapped;
        D3D12_RANGE range={0,(SIZE_T)bytes};
        CHECK_HR(readback->Map(0,&range,&mapped));
        for(UINT y=0;y<desc.Height;++y) for(UINT x=0;x<desc.Width;++x) {
            const BYTE *p=static_cast<BYTE*>(mapped)+layout.Offset+y*layout.Footprint.RowPitch+x*4;
            const bool inside=x>=2 && x<6 && y>=1 && y<3;
            if(p[0] || p[1]!=(inside?255:0) || p[2]!=(inside?0:255) || p[3]!=255) {
                printf("pixel (%u,%u) rgba=%u,%u,%u,%u\n",x,y,p[0],p[1],p[2],p[3]);
                fail("clear readback",E_FAIL,__LINE__);
            }
        }
        D3D12_RANGE empty={0,0};
        readback->Unmap(0,&empty);
    }
};
inline int run(const char *name,void (*test)(Gpu&)) {
    test_name=name;
    Gpu gpu;
    CHECK_HR(probe_d3d12_create(PROBE_OURS,D3D_FEATURE_LEVEL_11_0,gpu.device.GetAddressOf(),nullptr));
    test(gpu);
    printf("RESULT %s PASS\n",name);
    return 0;
}
