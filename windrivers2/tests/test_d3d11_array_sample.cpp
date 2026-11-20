// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "array_sample_pattern.h"

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, (unsigned long)hr);
        std::exit(1);
    }
}

static ID3DBlob *compile(const char *entry, const char *profile, const char *path)
{
    ID3DBlob *code = nullptr, *errors = nullptr;
    HRESULT hr = D3DCompile(array_sample_hlsl, std::strlen(array_sample_hlsl),
        nullptr, nullptr, nullptr, entry, profile, 0, 0, &code, &errors);
    if (errors) {
        std::fputs(static_cast<const char *>(errors->GetBufferPointer()), stderr);
        errors->Release();
    }
    check(hr, entry);
    std::FILE *file = std::fopen(path, "wb");
    if (!file || std::fwrite(code->GetBufferPointer(), 1, code->GetBufferSize(), file)
        != code->GetBufferSize() || std::fclose(file))
        std::exit(2);
    return code;
}

int main()
{
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_1;
    D3D_FEATURE_LEVEL actual;
    check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, &requested, 1,
        D3D11_SDK_VERSION, &device, &actual, &context), "D3D11CreateDevice");
    std::printf("FeatureLevel=0x%x\n", actual);

    uint32_t pixels[ARRAY_SAMPLE_LAYERS * ARRAY_SAMPLE_MIPS][ARRAY_SAMPLE_HEIGHT][ARRAY_SAMPLE_WIDTH];
    D3D11_SUBRESOURCE_DATA data[ARRAY_SAMPLE_LAYERS * ARRAY_SAMPLE_MIPS]{};
    for (unsigned layer = 0; layer < ARRAY_SAMPLE_LAYERS; ++layer) {
        for (unsigned mip = 0; mip < ARRAY_SAMPLE_MIPS; ++mip) {
            unsigned sub = D3D11CalcSubresource(mip, layer, ARRAY_SAMPLE_MIPS);
            for (auto &row : pixels[sub])
                for (auto &pixel : row)
                    pixel = array_sample_color(layer, mip);
            data[sub] = {pixels[sub], sizeof(pixels[sub][0]), 0};
        }
    }
    D3D11_TEXTURE2D_DESC desc{ARRAY_SAMPLE_WIDTH, ARRAY_SAMPLE_HEIGHT, ARRAY_SAMPLE_MIPS,
        ARRAY_SAMPLE_LAYERS, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *source;
    check(device->CreateTexture2D(&desc, data, &source), "CreateTexture2D(array)");
    D3D11_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = desc.Format;
    view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    view.Texture2DArray = {ARRAY_SAMPLE_FIRST_MIP, ARRAY_SAMPLE_MIP_COUNT,
        ARRAY_SAMPLE_FIRST_LAYER, ARRAY_SAMPLE_LAYER_COUNT};
    ID3D11ShaderResourceView *srv;
    check(device->CreateShaderResourceView(source, &view, &srv), "CreateShaderResourceView");
    context->PSSetShaderResources(3, 1, &srv);

    D3D11_SAMPLER_DESC sampler_desc{};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.MaxAnisotropy = 1;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11SamplerState *sampler;
    check(device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState");
    context->PSSetSamplers(5, 1, &sampler);

    ID3DBlob *vs_code = compile("vs", "vs_4_0", "public-vs.dxbc");
    ID3DBlob *ps_code = compile("ps", "ps_4_0", "public-ps.dxbc");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
        nullptr, &vs), "CreateVertexShader");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
        nullptr, &ps), "CreatePixelShader");
    context->VSSetShader(vs, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);

    desc.MipLevels = desc.ArraySize = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D *target, *staging;
    ID3D11RenderTargetView *rtv;
    check(device->CreateTexture2D(&desc, nullptr, &target), "CreateTexture2D(target)");
    check(device->CreateRenderTargetView(target, nullptr, &rtv), "CreateRenderTargetView");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&desc, nullptr, &staging), "CreateTexture2D(staging)");

    const float clear[4] = {};
    context->ClearRenderTargetView(rtv, clear);
    context->OMSetRenderTargets(1, &rtv, nullptr);
    const D3D11_VIEWPORT viewport{0, 0, ARRAY_SAMPLE_WIDTH, ARRAY_SAMPLE_HEIGHT, 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->Draw(3, 0);
    context->CopyResource(staging, target);
    D3D11_MAPPED_SUBRESOURCE map;
    check(context->Map(staging, 0, D3D11_MAP_READ, 0, &map), "Map(staging)");
    unsigned mismatches = 0;
    for (unsigned y = 0; y < ARRAY_SAMPLE_HEIGHT; ++y) {
        const auto *row = static_cast<const unsigned char *>(map.pData) + y * map.RowPitch;
        for (unsigned x = 0; x < ARRAY_SAMPLE_WIDTH; ++x) {
            uint32_t pixel;
            std::memcpy(&pixel, row + x * sizeof(pixel), sizeof(pixel));
            const uint32_t expected = array_sample_color(
                ARRAY_SAMPLE_FIRST_LAYER + array_sample_expected_layer(x),
                ARRAY_SAMPLE_FIRST_MIP + array_sample_expected_mip(y));
            std::printf("ArrayPixel %u %u %08x %08x\n", x, y, pixel, expected);
            mismatches += pixel != expected;
        }
    }
    context->Unmap(staging, 0);
    std::printf("D3D11 array Sample mismatches=%u/%u\n", mismatches,
        ARRAY_SAMPLE_HEIGHT * ARRAY_SAMPLE_WIDTH);
    staging->Release();
    rtv->Release();
    target->Release();
    ps->Release();
    vs->Release();
    ps_code->Release();
    vs_code->Release();
    sampler->Release();
    srv->Release();
    source->Release();
    context->Release();
    device->Release();
    return mismatches ? 3 : 0;
}
