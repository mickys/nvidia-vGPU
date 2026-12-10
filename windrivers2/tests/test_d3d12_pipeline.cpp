// SPDX-License-Identifier: MIT
#include "d3d12_path_probe.h"
#include <d3dcompiler.h>
static HRESULT check(ID3D12Device *device)
{
    ComPtr<ID3D12RootSignature> root;
    HRESULT hr = make_root(device, &root);
    if (FAILED(hr)) return hr;
    const char shader[] =
        "float4 vs(uint id:SV_VertexID):SV_Position { return float4(id&1,id>>1,0,1); }"
        "float4 ps():SV_Target { return float4(1,0,0,1); }";
    ComPtr<ID3DBlob> vs, ps;
    hr = D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "vs", "vs_5_0", 0, 0, &vs, nullptr);
    if (FAILED(hr)) return hr;
    hr = D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "ps", "ps_5_0", 0, 0, &ps, nullptr);
    if (FAILED(hr)) return hr;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = root.Get();
    desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
    desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
    desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    desc.RasterizerState.DepthClipEnable = TRUE;
    desc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    desc.NumRenderTargets = 1;
    desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.SampleMask = UINT_MAX;
    ComPtr<ID3D12PipelineState> pipeline;
    return device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipeline));
}
int main(int argc, char **argv) { return run_probe(argc, argv, "pipeline", check); }
