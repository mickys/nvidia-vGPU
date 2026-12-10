// SPDX-License-Identifier: MIT
#pragma once
#include "d3d12_path_probe.h"
#include <d3dcompiler.h>
#include <cstring>

#define CHECK_HR(call) do { HRESULT hr_ = (call); if (FAILED(hr_)) { \
    std::printf("%s failed hr=0x%08lx\n", #call, static_cast<unsigned long>(hr_)); return hr_; } } while (0)

static inline HRESULT buffer(ID3D12Device *dev, UINT64 bytes, D3D12_HEAP_TYPE type,
    ID3D12Resource **out, const void *data = nullptr, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE,
    D3D12_RESOURCE_STATES initial = D3D12_RESOURCE_STATE_COPY_DEST)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, bytes, 1, 1, 1,
        DXGI_FORMAT_UNKNOWN, {1,0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, flags};
    CHECK_HR(dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
        type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : initial,
        nullptr, IID_PPV_ARGS(out)));
    if (data) {
        void *mapped;
        CHECK_HR((*out)->Map(0, nullptr, &mapped));
        memcpy(mapped, data, static_cast<size_t>(bytes));
        (*out)->Unmap(0, nullptr);
    }
    return S_OK;
}

static inline HRESULT texture(ID3D12Device *dev, UINT extent, DXGI_FORMAT format,
    D3D12_RESOURCE_FLAGS flags, D3D12_RESOURCE_STATES state, ID3D12Resource **out)
{
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    D3D12_RESOURCE_DESC desc = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, extent, extent,
        1, 1, format, {1,0}, D3D12_TEXTURE_LAYOUT_UNKNOWN, flags};
    return dev->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(out));
}

static inline HRESULT heap(ID3D12Device *dev, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count,
    bool visible, ID3D12DescriptorHeap **out)
{
    D3D12_DESCRIPTOR_HEAP_DESC desc{};
    desc.Type = type;
    desc.NumDescriptors = count;
    desc.Flags = visible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    return dev->CreateDescriptorHeap(&desc, IID_PPV_ARGS(out));
}

static inline void transition(ID3D12GraphicsCommandList *list, ID3D12Resource *resource,
    D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER b{};
    b.Transition = {resource, 0, before, after};
    list->ResourceBarrier(1, &b);
}
