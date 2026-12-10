// SPDX-License-Identifier: MIT
#include "d3d12_path_probe.h"
#include <d3dcompiler.h>
static HRESULT check(ID3D12Device *device)
{
    ComPtr<ID3D12RootSignature> root;
    HRESULT hr = make_root(device, &root);
    if (FAILED(hr)) return hr;
    const char shader[] =
        "float4 vs(float2 p:POSITION):SV_Position { return float4(p,0,1); }"
        "float4 ps():SV_Target { return float4(1,0,0,1); }";
    ComPtr<ID3DBlob> vs, ps;
    hr = D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, nullptr);
    if (FAILED(hr)) return hr;
    hr = D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, nullptr);
    if (FAILED(hr)) return hr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root.Get();
    const D3D12_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,
        0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0};
    desc.InputLayout = {&element, 1};
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    auto &blend = desc.BlendState.RenderTarget[0];
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.SampleMask = UINT_MAX;
    ComPtr<ID3D12PipelineState> pipeline;
    hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline));
    if (FAILED(hr)) return hr;

    D3D12_COMMAND_QUEUE_DESC q{};
    ComPtr<ID3D12CommandQueue> queue;
    hr = device->CreateCommandQueue(&q, IID_PPV_ARGS(&queue));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12CommandAllocator> allocator;
    hr = device->CreateCommandAllocator(q.Type, IID_PPV_ARGS(&allocator));
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12GraphicsCommandList> list;
    hr = device->CreateCommandList(0, q.Type, allocator.Get(), pipeline.Get(), IID_PPV_ARGS(&list));
    if (FAILED(hr)) return hr;

    constexpr UINT extent = 64;
    const D3D12_RESOURCE_DESC target_desc = {D3D12_RESOURCE_DIMENSION_TEXTURE2D, 0, extent,
        extent, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D12_TEXTURE_LAYOUT_UNKNOWN,
        D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    heap.CreationNodeMask = heap.VisibleNodeMask = 1;
    ComPtr<ID3D12Resource> target;
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &target_desc,
        D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&target));
    if (FAILED(hr)) return hr;

    const float points[][2] = {{-.75f,-.75f}, {0,.75f}, {.75f,-.75f}};
    D3D12_RESOURCE_DESC buffer = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, sizeof(points),
        1, 1, 1, DXGI_FORMAT_UNKNOWN, {1,0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        D3D12_RESOURCE_FLAG_NONE};
    ComPtr<ID3D12Resource> vertices, readback;
    heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&vertices));
    if (FAILED(hr)) return hr;
    void *mapped;
    hr = vertices->Map(0, nullptr, &mapped);
    if (FAILED(hr)) return hr;
    memcpy(mapped, points, sizeof(points));
    vertices->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION dst{}, src{};
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    device->GetCopyableFootprints(&target_desc, 0, 1, 0, &dst.PlacedFootprint,
        nullptr, nullptr, &buffer.Width);
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
        D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback));
    if (FAILED(hr)) return hr;
    dst.pResource = readback.Get();
    src.pResource = target.Get();
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = 2;
    ComPtr<ID3D12DescriptorHeap> descriptors;
    hr = device->CreateDescriptorHeap(&rtv_desc, IID_PPV_ARGS(&descriptors));
    if (FAILED(hr)) return hr;
    auto rtv = descriptors->GetCPUDescriptorHandleForHeapStart();
    const UINT increment = device->GetDescriptorHandleIncrementSize(rtv_desc.Type);
    if (!rtv.ptr || !increment) return E_FAIL;
    rtv.ptr += increment;
    device->CreateRenderTargetView(target.Get(), nullptr, rtv);
    const float blue[] = {0,0,1,1};
    list->ClearRenderTargetView(rtv, blue, 0, nullptr);
    list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    list->SetGraphicsRootSignature(root.Get());
    const D3D12_VIEWPORT viewport = {0,0,extent,extent,0,1};
    const D3D12_RECT scissor = {0,0,extent,extent};
    list->RSSetViewports(1, &viewport);
    list->RSSetScissorRects(1, &scissor);
    list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D12_VERTEX_BUFFER_VIEW vb = {vertices->GetGPUVirtualAddress(), sizeof(points), sizeof(points[0])};
    list->IASetVertexBuffers(0, 1, &vb);
    list->DrawInstanced(3, 1, 0, 0);
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Transition = {target.Get(), 0, D3D12_RESOURCE_STATE_RENDER_TARGET,
        D3D12_RESOURCE_STATE_COPY_SOURCE};
    list->ResourceBarrier(1, &barrier);
    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    hr = list->Close();
    if (FAILED(hr)) return hr;
    ComPtr<ID3D12Fence> fence;
    hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    if (FAILED(hr)) return hr;
    ID3D12CommandList *submitted = list.Get();
    queue->ExecuteCommandLists(1, &submitted);
    hr = probe_d3d12_drain(queue.Get(), fence.Get(), 1, 5000);
    if (FAILED(hr)) {
        probe_result(stdout, "pipeline", false);
        ExitProcess(probe_finish(stdout, 1));
    }
    hr = readback->Map(0, nullptr, &mapped);
    if (FAILED(hr)) return hr;
    const BYTE *corner = static_cast<BYTE *>(mapped) + dst.PlacedFootprint.Offset;
    const BYTE *centre = corner + (extent / 2) * dst.PlacedFootprint.Footprint.RowPitch + 4 * (extent / 2);
    const BYTE red[] = {255,0,0,255}, background[] = {0,0,255,255};
    const bool match = !memcmp(centre, red, 4) && !memcmp(corner, background, 4);
    std::printf("centre=%u,%u,%u,%u corner=%u,%u,%u,%u\n",
        centre[0], centre[1], centre[2], centre[3], corner[0], corner[1], corner[2], corner[3]);
    readback->Unmap(0, nullptr);
    return match ? S_OK : E_FAIL;
}
int main(int argc, char **argv) { return run_probe(argc, argv, "pipeline", check); }
