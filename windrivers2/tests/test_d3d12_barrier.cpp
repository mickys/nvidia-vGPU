// SPDX-License-Identifier: MIT
#include "d3d12_path_probe.h"
static HRESULT check(ID3D12Device *device)
{
    ComPtr<ID3D12CommandQueue> queue;
    D3D12_COMMAND_QUEUE_DESC q{};
    HRESULT hr = device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12CommandAllocator> alloc;
    hr = device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&alloc));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12GraphicsCommandList> list;
    hr = device->CreateCommandList(0, q.Type, alloc.Get(), nullptr, IID_PPV_ARGS(&list));
    if (FAILED(hr)) return hr;
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, 256, 1, 1, 1,
        DXGI_FORMAT_UNKNOWN, {1,0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
    ComPtr<ID3D12Resource> buffer;
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&buffer));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12Resource> upload, readback;
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&upload));
    if (FAILED(hr)) return hr;
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    if (FAILED(hr)) return hr;
    void *mapped;
    hr = upload->Map(0, nullptr, &mapped);
    if (FAILED(hr)) return hr;
    for (unsigned i = 0; i < 256; ++i)
        static_cast<BYTE *>(mapped)[i] = static_cast<BYTE>(i ^ 0xa5);
    upload->Unmap(0, nullptr);
    list->CopyBufferRegion(buffer.Get(), 0, upload.Get(), 0, 256);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {buffer.Get(), 0, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    list->CopyBufferRegion(readback.Get(), 0, buffer.Get(), 0, 256);
    hr = list->Close();
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12Fence> fence;
    hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (FAILED(hr)) return hr;
    ID3D12CommandList *submitted = list.Get();
    queue->ExecuteCommandLists(1, &submitted);
    hr = probe_d3d12_drain(queue.Get(), fence.Get(), 1, 5000);
    if (FAILED(hr)) {
        probe_result(stdout, "barrier", false);
        ExitProcess(probe_finish(stdout, 1));
    }
    hr = readback->Map(0, nullptr, &mapped);
    if (FAILED(hr)) return hr;
    for (unsigned i = 0; i < 256; ++i)
        if (static_cast<const BYTE *>(mapped)[i] != static_cast<BYTE>(i ^ 0xa5))
            hr = E_FAIL;
    readback->Unmap(0, nullptr);
    return hr;
}
int main(int argc, char **argv) { return run_probe(argc, argv, "barrier", check); }
