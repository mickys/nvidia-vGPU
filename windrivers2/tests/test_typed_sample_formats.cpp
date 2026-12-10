// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

using Microsoft::WRL::ComPtr;

struct Vector {
    DXGI_FORMAT format;
    UINT bytes;
    std::array<BYTE, 16> data;
    std::array<float, 4> expected;
};

static float linear(float value)
{
    return value <= 0.04045f ? value / 12.92f :
        std::pow((value + 0.055f) / 1.055f, 2.4f);
}

static Vector srgb(Vector v, DXGI_FORMAT format)
{
    v.format = format;
    for (unsigned c = 0; c < 3; ++c) v.expected[c] = linear(v.expected[c]);
    return v;
}

static Vector bc7()
{
    // One-subset mode 6 with identical 7-bit endpoints and endpoint P-bits.
    // All indices are zero, so the exact colors are the expanded endpoints.
    Vector v = {DXGI_FORMAT_BC7_UNORM, 16, {}, {129.f/255, 65.f/255, 33.f/255, 193.f/255}};
    unsigned offset = 0;
    const auto put = [&](unsigned value, unsigned bits) {
        for (unsigned b = 0; b < bits; ++b, ++offset)
            v.data[offset / 8] |= BYTE(((value >> b) & 1u) << (offset % 8));
    };
    put(1u << 6, 7);
    for (unsigned endpoint : {64u, 32u, 16u, 96u}) {
        put(endpoint, 7);
        put(endpoint, 7);
    }
    put(3, 2);
    return v;
}

static Vector bc6h()
{
    // Unsigned mode 11. Mantissa code 495 unquantizes to 31712, then
    // finish_unquantize gives 15360 (binary16 1.0).
    Vector v = {DXGI_FORMAT_BC6H_UF16, 16, {}, {1, 0, 0, 1}};
    unsigned offset = 5;
    v.data[0] = 3;
    for (unsigned endpoint : {495u, 0u, 0u, 495u, 0u, 0u}) {
        for (unsigned b = 0; b < 10; ++b, ++offset)
            v.data[offset / 8] |= BYTE(((endpoint >> b) & 1u) << (offset % 8));
    }
    return v;
}

static Vector packed(DXGI_FORMAT format, UINT bytes, UINT word, std::array<float, 4> expected)
{
    Vector v = {format, bytes, {}, expected};
    for (unsigned i = 0; i < bytes; ++i) v.data[i] = BYTE(word >> (8u * i));
    return v;
}

static float from_half(UINT value)
{
    const int exponent = (value >> 10) & 31;
    const UINT significand = value & 1023;
    if (exponent == 31) return NAN;
    const float magnitude = std::ldexp(float(significand + (exponent ? 1024 : 0)),
                                      exponent ? exponent - 25 : -24);
    return value & 0x8000 ? -magnitude : magnitude;
}

static bool check(const char *step, HRESULT hr)
{
    if (FAILED(hr)) std::fprintf(stderr, "%s failed (0x%08lx)\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

static const char shaders[] = R"(
Texture2D<float4> tex : register(t0);
SamplerState state : register(s0);
float4 vs(float4 pos : POSITION) : SV_Position { return pos; }
float4 ps() : SV_Target { return tex.SampleLevel(state, float2(0.125, 0.125), 0); }
)";

int main(int argc, char **argv)
{
    const bool warp = argc == 2 && !std::strcmp(argv[1], "--warp");
    if (argc != 1 && !warp) return 2;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL level;
    CHECK(D3D11CreateDevice(nullptr, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_HARDWARE,
                            nullptr, 0, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                            &device, &level, &ctx));
    std::printf("feature-level=%#x\n", unsigned(level));

    ComPtr<ID3DBlob> vs_code, ps_code, errors;
    CHECK(D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
        "vs", "vs_4_0", 0, 0, &vs_code, &errors));
    CHECK(D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr,
        "ps", "ps_4_0", 0, 0, &ps_code, &errors));
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr, &vs));
    CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr, &ps));
    ComPtr<ID3D11InputLayout> layout;
    const D3D11_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,
        0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    CHECK(device->CreateInputLayout(&element, 1, vs_code->GetBufferPointer(), vs_code->GetBufferSize(), &layout));
    const float positions[3][4] = {{-1, 1, 0, 1}, {3, 1, 0, 1}, {-1, -3, 0, 1}};
    D3D11_BUFFER_DESC vb_desc = {};
    vb_desc.ByteWidth = sizeof(positions);
    vb_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA vertices = {positions, 0, 0};
    ComPtr<ID3D11Buffer> vb;
    CHECK(device->CreateBuffer(&vb_desc, &vertices, &vb));

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = 8;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<ID3D11RenderTargetView> rtv;
    CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &rtv));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));

    D3D11_SAMPLER_DESC sampler_desc = {};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.MaxAnisotropy = 1;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sampler_desc, &sampler));
    ctx->PSSetSamplers(0, 1, sampler.GetAddressOf());
    ctx->VSSetShader(vs.Get(), nullptr, 0);
    ctx->PSSetShader(ps.Get(), nullptr, 0);
    ctx->IASetInputLayout(layout.Get());
    const UINT stride = sizeof(positions[0]), offset = 0;
    ctx->IASetVertexBuffers(0, 1, vb.GetAddressOf(), &stride, &offset);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    const D3D11_VIEWPORT viewport = {0, 0, 8, 8, 0, 1};
    ctx->RSSetViewports(1, &viewport);

    // DXT color endpoint 0x8410 expands RGB565 to (132,130,132).
    const Vector bc1 = {DXGI_FORMAT_BC1_UNORM, 8, {0x10,0x84}, {132.f/255,130.f/255,132.f/255,1}};
    const Vector bc2 = {DXGI_FORMAT_BC2_UNORM, 16, {0x77,0x77,0x77,0x77,0x77,0x77,0x77,0x77,0x10,0x84},
        {132.f/255,130.f/255,132.f/255,7.f/15}};
    const Vector bc3 = {DXGI_FORMAT_BC3_UNORM, 16, {96,0,0,0,0,0,0,0,0x10,0x84},
        {132.f/255,130.f/255,132.f/255,96.f/255}};
    const Vector bc7_base = bc7();
    const Vector cases[] = {
        bc1, srgb(bc1, DXGI_FORMAT_BC1_UNORM_SRGB), bc2, srgb(bc2, DXGI_FORMAT_BC2_UNORM_SRGB),
        bc3, srgb(bc3, DXGI_FORMAT_BC3_UNORM_SRGB),
        {DXGI_FORMAT_BC4_UNORM, 8, {96}, {96.f/255,0,0,1}},
        {DXGI_FORMAT_BC4_SNORM, 8, {192}, {-64.f/127,0,0,1}},
        {DXGI_FORMAT_BC5_UNORM, 16, {96,0,0,0,0,0,0,0,192}, {96.f/255,192.f/255,0,1}},
        {DXGI_FORMAT_BC5_SNORM, 16, {192,0,0,0,0,0,0,0,32}, {-64.f/127,32.f/127,0,1}},
        bc6h(), {DXGI_FORMAT_BC6H_SF16, 16, {3}, {0,0,0,1}},
        bc7_base, srgb(bc7_base, DXGI_FORMAT_BC7_UNORM_SRGB),
        packed(DXGI_FORMAT_R11G11B10_FLOAT, 4, 0x3c0 | (0x400u<<11) | (0x1c0u<<22), {1,2,0.5f,1}),
        packed(DXGI_FORMAT_R9G9B9E5_SHAREDEXP, 4, 128 | (256u<<9) | (64u<<18) | (16u<<27),
            {0.5f,1,0.25f,1}),
        packed(DXGI_FORMAT_R10G10B10A2_UNORM, 4, 1023 | (256u<<10) | (512u<<20) | (1u<<30),
            {1,256.f/1023,512.f/1023,1.f/3}),
        packed(DXGI_FORMAT_B5G6R5_UNORM, 2, (31u<<11) | (16u<<5) | 3, {1,16.f/63,3.f/31,1}),
        packed(DXGI_FORMAT_B5G5R5A1_UNORM, 2, (1u<<15) | (31u<<10) | (11u<<5) | 3, {1,11.f/31,3.f/31,1}),
        packed(DXGI_FORMAT_B4G4R4A4_UNORM, 2, 0xba43, {10.f/15,4.f/15,3.f/15,11.f/15}),
    };

    unsigned passed = 0;
    for (const Vector &v : cases) {
        UINT support = 0;
        CHECK(device->CheckFormatSupport(v.format, &support));
        if (!(support & D3D11_FORMAT_SUPPORT_SHADER_SAMPLE)) {
            std::fprintf(stderr, "format=%u sample capability missing (%#x)\n", unsigned(v.format), support);
            continue;
        }
        const bool block = v.bytes >= 8;
        BYTE input[64] = {};
        for (unsigned i = 0; i < (block ? 1u : 16u); ++i)
            std::memcpy(input + i * v.bytes, v.data.data(), v.bytes);
        D3D11_TEXTURE2D_DESC texture_desc = {};
        texture_desc.Width = texture_desc.Height = 4;
        texture_desc.ArraySize = texture_desc.MipLevels = texture_desc.SampleDesc.Count = 1;
        texture_desc.Format = v.format;
        texture_desc.Usage = D3D11_USAGE_IMMUTABLE;
        texture_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA initial = {input, block ? v.bytes : v.bytes * 4, 0};
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> srv;
        if (!check("CreateTexture2D", device->CreateTexture2D(&texture_desc, &initial, &texture)) ||
            !check("CreateShaderResourceView", device->CreateShaderResourceView(texture.Get(), nullptr, &srv))) {
            std::fprintf(stderr, "format=%u\n", unsigned(v.format));
            continue;
        }
        const float clear[] = {-4, -4, -4, -4};
        ctx->ClearRenderTargetView(rtv.Get(), clear);
        ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr);
        ctx->PSSetShaderResources(0, 1, srv.GetAddressOf());
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
        ctx->CopyResource(staging.Get(), target.Get());
        D3D11_MAPPED_SUBRESOURCE map = {};
        CHECK(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &map));
        UINT16 pixel[4] = {};
        std::memcpy(pixel, static_cast<const BYTE *>(map.pData) + 4 * map.RowPitch + 4 * 8, sizeof(pixel));
        ctx->Unmap(staging.Get(), 0);
        bool match = true;
        for (unsigned c = 0; c < 4; ++c) {
            const float actual = from_half(pixel[c]);
            if (!(std::fabs(actual - v.expected[c]) <= 0.006f)) {
                std::fprintf(stderr, "format=%u channel=%u got=%g expected=%g\n", unsigned(v.format), c,
                             actual, v.expected[c]);
                match = false;
            }
        }
        passed += match;
    }
    CHECK(device->GetDeviceRemovedReason());
    const unsigned total = ARRAYSIZE(cases);
    std::printf("TYPED_SAMPLE_FORMATS=%s passed=%u total=%u\n", passed == total ? "PASS" : "FAIL", passed, total);
    return passed == total ? 0 : 1;
}
