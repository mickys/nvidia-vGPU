// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include "d3d11-0-test.hpp"
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstring>
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    printf("%s failed 0x%08lx\n", #call, (unsigned long)hr); return 1; } } while (0)

static int run(int argc, char **argv)
{
    bool warp = false, indirect = false, fl11 = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--warp")) warp = true;
        else if (!strcmp(argv[i], "--fl11-u7")) fl11 = true;
        else if (!strcmp(argv[i], "--indirect")) indirect = true;
        else return 2;
    }
    if (indirect && !select_11_0()) return 1;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    if (warp) {
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else {
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC desc = {};
            CHECK(adapter->GetDesc(&desc));
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
    }
    if (!adapter) return 2;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL level = fl11 ? D3D_FEATURE_LEVEL_11_0 : D3D_FEATURE_LEVEL_10_1;
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        &level, 1, D3D11_SDK_VERSION, &device, nullptr, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 2;
    if (!fl11) {
        D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS caps = {};
        CHECK(device->CheckFeatureSupport(D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS, &caps, sizeof(caps)));
        if (!caps.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x) return 1;
    }
    const D3D_SHADER_MACRO defines[] = {{"OUTPUT_SLOT", fl11 ? "u7" : "u0"}, {nullptr, nullptr}};
    const UINT slot = fl11 ? 7 : 0;
    const char source[] = "RWStructuredBuffer<uint> output : register(OUTPUT_SLOT);"
        "[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID) {"
        "output[id.x] = id.x * id.x; }";
    ComPtr<ID3DBlob> code;
    CHECK(D3DCompile(source, sizeof(source)-1, nullptr, defines, nullptr, "main", fl11 ? "cs_5_0" : "cs_4_0",
        D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, nullptr));
    ComPtr<ID3D11ComputeShader> shader;
    CHECK(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = 256 * sizeof(UINT);
    desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
    desc.StructureByteStride = sizeof(UINT);
    ComPtr<ID3D11Buffer> output, staging;
    CHECK(device->CreateBuffer(&desc, nullptr, &output));
    D3D11_UNORDERED_ACCESS_VIEW_DESC view = {};
    view.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
    view.Buffer.NumElements = 256;
    ComPtr<ID3D11UnorderedAccessView> uav;
    CHECK(device->CreateUnorderedAccessView(output.Get(), &view, &uav));
    ctx->CSSetShader(shader.Get(), nullptr, 0);
    ctx->CSSetUnorderedAccessViews(slot, 1, uav.GetAddressOf(), nullptr);
    if (indirect) {
        if (!using_11_0()) return 1;
        const UINT words[] = {0, 4, 1, 1};
        D3D11_BUFFER_DESC args = {};
        args.ByteWidth = sizeof(words);
        args.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
        D3D11_SUBRESOURCE_DATA init = {words, 0, 0};
        ComPtr<ID3D11Buffer> buffer;
        CHECK(device->CreateBuffer(&args, &init, &buffer));
        ctx->DispatchIndirect(buffer.Get(), sizeof(UINT));
    } else ctx->Dispatch(4, 1, 1);
    ID3D11UnorderedAccessView *none = nullptr;
    ctx->CSSetUnorderedAccessViews(slot, 1, &none, nullptr);
    desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateBuffer(&desc, nullptr, &staging));
    ctx->CopyResource(staging.Get(), output.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    UINT wrong = 0;
    for (UINT i = 0; i < 256; ++i)
        if (static_cast<const UINT *>(map.pData)[i] != i*i) ++wrong;
    ctx->Unmap(staging.Get(), 0);
    CHECK(device->GetDeviceRemovedReason());
    printf("compute square mismatches=%u/256\n", wrong);
    return wrong != 0;
}

int main(int argc, char **argv)
{
    const int status = run(argc, argv);
    if (argc == 2 && !strcmp(argv[1], "--indirect"))
        puts(status ? "RESULT dispatch-indirect FAIL" : "RESULT dispatch-indirect PASS");
    return status;
}
