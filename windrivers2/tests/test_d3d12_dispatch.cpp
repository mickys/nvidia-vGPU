// SPDX-License-Identifier: MIT
#include "d3d12_render_probe.h"

static HRESULT check(ID3D12Device *dev)
{
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC signature = {1, &param, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE};
    ComPtr<ID3DBlob> blob, cs;
    ComPtr<ID3D12RootSignature> root;
    CHECK_HR(D3D12SerializeRootSignature(&signature, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr));
    CHECK_HR(dev->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    const char shader[] = "RWByteAddressBuffer outbuf:register(u0);"
        "[numthreads(1,1,1)] void main(){outbuf.Store(12,0x76543210u);}";
    CHECK_HR(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &cs, nullptr));
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root.Get();
    desc.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
    ComPtr<ID3D12PipelineState> pso;
    CHECK_HR(dev->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pso)));
    UINT32 zeros[8]{};
    ComPtr<ID3D12Resource> target, upload, readback;
    CHECK_HR(buffer(dev,sizeof(zeros),D3D12_HEAP_TYPE_DEFAULT,&target,nullptr,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS));
    CHECK_HR(buffer(dev,sizeof(zeros),D3D12_HEAP_TYPE_UPLOAD,&upload,zeros));
    CHECK_HR(buffer(dev,sizeof(zeros),D3D12_HEAP_TYPE_READBACK,&readback));
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC q{};
    CHECK_HR(dev->CreateCommandQueue(&q, IID_PPV_ARGS(&queue)));
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    CHECK_HR(dev->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator)));
    CHECK_HR(dev->CreateCommandList(0, q.Type, allocator.Get(), pso.Get(), IID_PPV_ARGS(&list)));
    list->CopyBufferRegion(target.Get(),0,upload.Get(),0,sizeof(zeros));
    transition(list.Get(),target.Get(),D3D12_RESOURCE_STATE_COPY_DEST,D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->SetPipelineState(pso.Get());
    list->SetComputeRootSignature(root.Get());
    list->SetComputeRootUnorderedAccessView(0,target->GetGPUVirtualAddress());
    list->Dispatch(1,1,1);
    transition(list.Get(),target.Get(),D3D12_RESOURCE_STATE_UNORDERED_ACCESS,D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->CopyBufferRegion(readback.Get(),0,target.Get(),0,sizeof(zeros));
    CHECK_HR(list->Close());
    ID3D12CommandList *submitted = list.Get();
    queue->ExecuteCommandLists(1,&submitted);
    ComPtr<ID3D12Fence> fence;
    CHECK_HR(dev->CreateFence(0,D3D12_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)));
    CHECK_HR(probe_d3d12_drain(queue.Get(),fence.Get(),1,5000));
    void *data;
    CHECK_HR(readback->Map(0,nullptr,&data));
    zeros[3] = 0x76543210;
    bool ok = memcmp(zeros,data,sizeof(zeros)) == 0;
    readback->Unmap(0,nullptr);
    return ok ? S_OK : E_FAIL;
}
int main(int argc, char **argv) { return run_probe(argc,argv,"d3d12 UAV dispatch",check); }
