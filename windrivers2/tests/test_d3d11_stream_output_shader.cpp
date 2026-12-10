// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <cstring>
#include "../src/um/osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;
#define CHECK(call) do { HRESULT hr = (call); if (FAILED(hr)) { \
    printf("%s failed 0x%08lx\n", #call, (unsigned long)hr); return 1; } } while (0)

int main(int argc, char **argv)
{
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "--warp"))) return 2;
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    if (argc == 2) {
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
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        nullptr, 0, D3D11_SDK_VERSION, &device, nullptr, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get())) return 2;

    const char shader[] =
        "struct V { float4 p : SV_Position; };"
        "[maxvertexcount(3)] void main(triangle V v[3], inout TriangleStream<V> s) {"
        "s.Append(v[0]); s.Append(v[1]); s.Append(v[2]); }";
    ComPtr<ID3DBlob> code;
    CHECK(D3DCompile(shader, sizeof(shader)-1, nullptr, nullptr, nullptr, "main", "gs_4_0",
        0, 0, &code, nullptr));
    const D3D11_SO_DECLARATION_ENTRY decl = {0, "SV_Position", 0, 0, 4, 0};
    const UINT stride = 16;
    ComPtr<ID3D11GeometryShader> gs;
    CHECK(device->CreateGeometryShaderWithStreamOutput(code->GetBufferPointer(),
        code->GetBufferSize(), &decl, 1, &stride, 1, 0, nullptr, &gs));
    ctx->GSSetShader(gs.Get(), nullptr, 0);
    ctx->GSSetShader(nullptr, nullptr, 0);
    CHECK(device->GetDeviceRemovedReason());
    puts("PASS stream output shader");
    return 0;
}
