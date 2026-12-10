// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

struct Pixel { BYTE rgba[4]; };
struct Direction { float axis[3]; };
static constexpr Direction directions[] = {
    {{  2, 0.6f, -0.8f }}, {{ -2, 0.6f, -0.8f }},
    {{ 0.6f,  2, -0.8f }}, {{ 0.6f, -2, -0.8f }},
    {{ 0.6f, -0.8f,  2 }}, {{ 0.6f, -0.8f, -2 }},
};
static constexpr UINT tile = 8, size = 8, mip_count = 2, face_count = 6;
static constexpr UINT width = face_count * tile, height = 3 * tile;
static_assert(sizeof(directions) / sizeof(*directions) == face_count);

static const char shaders[] = R"(
cbuffer Parameters : register(b0) { float3 direction; float mode; };
TextureCube<float4> tex : register(t0);
SamplerState state : register(s0);

float4 vs(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3 : -1, id == 2 ? -3 : 1, 0, 1);
}
float4 ps(float4 pos : SV_Position) : SV_Target
{
    if (mode == 0) return tex.Sample(state, direction);
    if (mode == 1) return tex.SampleLevel(state, direction, mode);
    return tex.SampleGrad(state, direction, float3(1, 1, 1), float3(0, 0, 0));
}
)";

static Pixel texel(UINT face, UINT mip, UINT x, UINT y)
{
    return {{BYTE(32 * face + 17), BYTE(16 * x + 3), BYTE(16 * y + 5), BYTE(255 - 64 * mip)}};
}

// D3D11.3 sections 5.3.8 and 7.18.7. Face order is +X,-X,+Y,-Y,+Z,-Z.
static Pixel expected(Direction direction, UINT mip)
{
    const float *v = direction.axis;
    UINT major = 0;
    for (UINT i = 1; i < 3; ++i)
        if (std::fabs(v[i]) >= std::fabs(v[major]))
            major = i;
    const UINT face = 2 * major + (v[major] < 0);
    const float s[] = {-v[2], v[2], v[0], v[0], v[0], -v[0]};
    const float t[] = {-v[1], -v[1], v[2], -v[2], -v[1], -v[1]};
    const float scale = 0.5f / std::fabs(v[major]);
    const UINT side = size >> mip;
    const auto index = [&](float coord) {
        return std::min(side - 1, UINT((0.5f + coord * scale) * side));
    };
    return texel(face, mip, index(s[face]), index(t[face]));
}

static bool check(const char *step, HRESULT hr)
{
    if (FAILED(hr))
        std::fprintf(stderr, "%s failed (0x%08lx)\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

static HRESULT compile(const char *entry, const char *profile, ID3DBlob **code)
{
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
                                  entry, profile, D3DCOMPILE_ENABLE_STRICTNESS, 0,
                                  code, &errors);
    if (errors)
        std::fputs(static_cast<const char *>(errors->GetBufferPointer()), stderr);
    return hr;
}

int main()
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_11_0;
    CHECK(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE,
                            nullptr, 0, &requested, 1, D3D11_SDK_VERSION,
                            &device, nullptr, &ctx));
    ComPtr<ID3DBlob> code;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(compile("vs", "vs_5_0", &code));
    CHECK(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &vs));
    CHECK(compile("ps", "ps_5_0", &code));
    CHECK(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &ps));

    Pixel pixels[face_count][mip_count][size * size];
    D3D11_SUBRESOURCE_DATA data[face_count * mip_count] = {};
    for (UINT face = 0; face < face_count; ++face)
        for (UINT mip = 0; mip < mip_count; ++mip) {
            const UINT side = size >> mip;
            for (UINT y = 0; y < side; ++y)
                for (UINT x = 0; x < side; ++x)
                    pixels[face][mip][y * side + x] = texel(face, mip, x, y);
            data[D3D11CalcSubresource(mip, face, mip_count)] =
                {pixels[face][mip], UINT(side * sizeof(Pixel)), 0};
        }
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = size;
    desc.MipLevels = mip_count;
    desc.ArraySize = face_count;
    desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE;
    ComPtr<ID3D11Texture2D> texture, target, staging;
    ComPtr<ID3D11ShaderResourceView> view;
    CHECK(device->CreateTexture2D(&desc, data, &texture));
    CHECK(device->CreateShaderResourceView(texture.Get(), nullptr, &view));
    desc.ArraySize = 1;
    desc.MiscFlags = 0;
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &rtv));
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    const D3D11_BUFFER_DESC buffer_desc = {16, D3D11_USAGE_DEFAULT,
                                          D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    ComPtr<ID3D11Buffer> params;
    CHECK(device->CreateBuffer(&buffer_desc, nullptr, &params));
    const float clear[] = {0, 0, 1, 1};
    ctx->ClearRenderTargetView(rtv.Get(), clear);
    ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, view.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, params.GetAddressOf());


    D3D11_SAMPLER_DESC sampler_desc = {};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.MaxAnisotropy = 1;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD = float(mip_count - 1);
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sampler_desc, &sampler));
    ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());

    for (UINT mode = 0; mode < 3; ++mode)
        for (UINT i = 0; i < face_count; ++i) {
            const auto &v = directions[i].axis;
            const float values[] = {v[0], v[1], v[2], float(mode)};
            const D3D11_VIEWPORT viewport = {float(i * tile), float(mode * tile), tile, tile, 0, 1};
            ctx->UpdateSubresource(params.Get(), 0, nullptr, values, 0, 0);
            ctx->RSSetViewports(1, &viewport);
            ctx->Draw(3, 0);
        }

    ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ctx->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE map = {};
    CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
    bool pass = map.pData && map.RowPitch >= width * sizeof(Pixel);
    if (pass) {
        for (UINT mode = 0; mode < 3; ++mode) {
            // Zero implicit gradients select mip 0. Explicit level and
            // the projected gradient's footprint both select mip 1.
            const auto *row = static_cast<const BYTE *>(map.pData) + (mode * tile + tile / 2) * map.RowPitch;
            for (UINT i = 0; i < face_count; ++i) {
                const Pixel want = expected(directions[i], mode != 0);
                const auto *got = row + (i * tile + tile / 2) * sizeof(Pixel);
                if (std::memcmp(got, &want, sizeof(want))) {
                    std::fprintf(stderr, "mode=%u direction=%u got=%u,%u,%u,%u expected=%u,%u,%u,%u\n",
                                 mode, i, got[0], got[1], got[2], got[3],
                                 want.rgba[0], want.rgba[1], want.rgba[2], want.rgba[3]);
                    pass = false;
                }
            }
        }
    }
    ctx->Unmap(staging.Get(), 0);
    CHECK(device->GetDeviceRemovedReason());
    std::puts(pass ? "CUBE_SAMPLING=PASS cases=18" : "CUBE_SAMPLING=FAIL");
    return pass ? 0 : 1;
}
