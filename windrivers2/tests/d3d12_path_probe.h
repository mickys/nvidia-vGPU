// SPDX-License-Identifier: MIT
#pragma once
#include "native_harness/d3d.h"
#include <cstdio>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

static inline int run_probe(int argc, char **argv, const char *name, HRESULT (*check)(ID3D12Device *))
{
    const int identity = probe_reference_identity(argc, argv);
    if (identity >= 0)
        return identity;
    probe_options options{};
    if (!probe_parse(argc, argv, nullptr, nullptr, &options))
        return 2;
    ComPtr<ID3D12Device> device;
    HRESULT hr = probe_d3d12_create(options.adapter, D3D_FEATURE_LEVEL_11_0, &device, nullptr);
    if (SUCCEEDED(hr))
        hr = check(device.Get());
    std::printf("hr=0x%08lx\n", static_cast<unsigned long>(hr));
    probe_result(stdout, name, SUCCEEDED(hr));
    return probe_finish(stdout, FAILED(hr));
}

static inline HRESULT make_root(ID3D12Device *device, ID3D12RootSignature **root)
{
    D3D12_ROOT_PARAMETER param{};
    param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    param.Constants.Num32BitValues = 1;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
    desc.NumParameters = 1;
    desc.pParameters = &param;
    ComPtr<ID3DBlob> blob;
    HRESULT hr = D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr);
    return FAILED(hr) ? hr : device->CreateRootSignature(0, blob->GetBufferPointer(),
        blob->GetBufferSize(), IID_PPV_ARGS(root));
}
