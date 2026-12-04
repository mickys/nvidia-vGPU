// SPDX-License-Identifier: MIT
#include "native_harness/d3d.h"
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "array_sample_pattern.h"

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, (unsigned long)hr);
        probe_result(stdout, "D3D11 operation", false);
        std::exit(probe_finish(stdout, 1));
    }
}

static ID3DBlob *compile(const char *hlsl, const char *entry, const char *profile,
    const char *out_dir, const char *name)
{
    ID3DBlob *code = nullptr, *errors = nullptr;
    HRESULT hr = D3DCompile(hlsl, std::strlen(hlsl),
        nullptr, nullptr, nullptr, entry, profile, 0, 0, &code, &errors);
    if (errors) {
        std::fputs(static_cast<const char *>(errors->GetBufferPointer()), stderr);
        errors->Release();
    }
    check(hr, entry);
    const std::string path = out_dir ? std::string(out_dir) + "/" + name : name;
    std::FILE *file = std::fopen(path.c_str(), "wb");
    bool saved = false;
    if (file) {
        const size_t written = std::fwrite(code->GetBufferPointer(), 1, code->GetBufferSize(), file);
        saved = std::fclose(file) == 0 && written == code->GetBufferSize();
    }
    if (!saved) {
        probe_result(stdout, "shader capture", false);
        std::exit(probe_finish(stdout, 2));
    }
    return code;
}

static int parse_deferred(int, char *const argv[], void *data)
{
    auto &deferred = *static_cast<bool *>(data);
    if (deferred || std::strcmp(argv[0], "--deferred")) return 0;
    deferred = true;
    return 1;
}

int main(int argc, char **argv)
{
    bool deferred = false;
    probe_options options;
    if (!probe_parse(argc, argv, parse_deferred, &deferred, &options)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_1;
    if (FAILED(probe_d3d11_create(options.adapter, 0, &requested, 1, &device, &context))) {
        probe_result(stdout, "device creation", false);
        return probe_finish(stdout, 2);
    }
    std::printf("FeatureLevel=0x%x deferred=%u\n", device->GetFeatureLevel(), deferred);
    ID3D11DeviceContext *record = context;
    if (deferred) {
        const HRESULT hr = device->CreateDeferredContext(0, &record);
        if (hr == E_NOTIMPL || hr == DXGI_ERROR_UNSUPPORTED) {
            std::printf("DeferredContext unsupported (0x%08lx)\n", (unsigned long)hr);
            probe_result(stdout, "deferred context", false);
            return probe_finish(stdout, 1);
        }
        check(hr, "CreateDeferredContext");
    }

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
    ID3D11ShaderResourceView *views[3];
    check(device->CreateShaderResourceView(source, &view, &views[0]), "CreateShaderResourceView(A)");
    view.Texture2DArray = {ARRAY_SAMPLE_B_MIP, 1, ARRAY_SAMPLE_B_LAYER, 1};
    check(device->CreateShaderResourceView(source, &view, &views[1]), "CreateShaderResourceView(B)");
    source->Release();

    desc.MipLevels = desc.ArraySize = 1;
    ID3D11Texture2D *flat;
    for (auto &row : pixels[0])
        for (auto &pixel : row)
            pixel = ARRAY_SAMPLE_FLAT_COLOR;
    check(device->CreateTexture2D(&desc, data, &flat), "CreateTexture2D(flat)");
    check(device->CreateShaderResourceView(flat, nullptr, &views[2]), "CreateShaderResourceView(flat)");
    flat->Release();

    D3D11_SAMPLER_DESC sampler_desc{};
    sampler_desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler_desc.AddressU = sampler_desc.AddressV = sampler_desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler_desc.MaxAnisotropy = 1;
    sampler_desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler_desc.MaxLOD = D3D11_FLOAT32_MAX;
    ID3D11SamplerState *sampler;
    check(device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState");
    record->PSSetSamplers(5, 1, &sampler);

    ID3DBlob *vs_code = compile(array_sample_hlsl, "vs", "vs_4_0", options.out_dir, "public-vs.dxbc");
    ID3DBlob *ps_code = compile(array_sample_hlsl, "ps", "ps_4_0", options.out_dir, "public-ps.dxbc");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
        nullptr, &vs), "CreateVertexShader");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
        nullptr, &ps), "CreatePixelShader");
    record->VSSetShader(vs, nullptr, 0);
    record->PSSetShader(ps, nullptr, 0);

    desc.MipLevels = desc.ArraySize = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3DBlob *flat_code = compile(flat_sample_hlsl, "ps", "ps_4_0", options.out_dir, "public-flat-ps.dxbc");
    ID3D11PixelShader *flat_ps;
    check(device->CreatePixelShader(flat_code->GetBufferPointer(), flat_code->GetBufferSize(),
        nullptr, &flat_ps), "CreatePixelShader(flat)");

    ID3D11Texture2D *target, *staging[sizeof(array_sample_sequence) - 1]{};
    ID3D11RenderTargetView *rtv;
    check(device->CreateTexture2D(&desc, nullptr, &target), "CreateTexture2D(target)");
    check(device->CreateRenderTargetView(target, nullptr, &rtv), "CreateRenderTargetView");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    record->OMSetRenderTargets(1, &rtv, nullptr);
    const D3D11_VIEWPORT viewport{0, 0, ARRAY_SAMPLE_WIDTH, ARRAY_SAMPLE_HEIGHT, 0, 1};
    record->RSSetViewports(1, &viewport);
    record->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11ShaderResourceView *null_view = nullptr;
    const float clear[4] = {};
    for (unsigned i = 0; i < sizeof(staging) / sizeof(staging[0]); ++i) {
        const char step = array_sample_sequence[i];
        if (step == ' ') {
            record->PSSetShaderResources(3, 1, &null_view);
            views[0]->Release();
            continue;
        }
        if (step == 'F') {
            record->PSSetShaderResources(3, 1, &null_view);
            views[1]->Release();
            record->PSSetShader(flat_ps, nullptr, 0);
        }
        record->PSSetShaderResources(3, 1, &views[step == 'A' ? 0 : step == 'B' ? 1 : 2]);
        record->ClearRenderTargetView(rtv, clear);
        record->Draw(3, 0);
        check(device->CreateTexture2D(&desc, nullptr, &staging[i]), "CreateTexture2D(staging)");
        record->CopyResource(staging[i], target);
    }
    record->PSSetShaderResources(3, 1, &null_view);
    views[2]->Release();
    if (deferred) {
        ID3D11CommandList *list;
        check(record->FinishCommandList(FALSE, &list), "FinishCommandList");
        record->Release();
        context->ExecuteCommandList(list, FALSE);
        list->Release();
    }

    unsigned mismatches = 0, compared = 0;
    for (unsigned i = 0; i < sizeof(staging) / sizeof(staging[0]); ++i) {
        if (!staging[i]) continue;
        D3D11_MAPPED_SUBRESOURCE map;
        check(context->Map(staging[i], 0, D3D11_MAP_READ, 0, &map), "Map(staging)");
        for (unsigned y = 0; y < ARRAY_SAMPLE_HEIGHT; ++y) {
            const auto *row = static_cast<const unsigned char *>(map.pData) + y * map.RowPitch;
            for (unsigned x = 0; x < ARRAY_SAMPLE_WIDTH; ++x) {
                uint32_t pixel;
                std::memcpy(&pixel, row + x * sizeof(pixel), sizeof(pixel));
                const char step = array_sample_sequence[i];
                const uint32_t expected = step == 'F' ? ARRAY_SAMPLE_FLAT_COLOR :
                    step == 'B' ? array_sample_color(ARRAY_SAMPLE_B_LAYER, ARRAY_SAMPLE_B_MIP) :
                    array_sample_color(ARRAY_SAMPLE_FIRST_LAYER + array_sample_expected_layer(x),
                        ARRAY_SAMPLE_FIRST_MIP + array_sample_expected_mip(y));
                std::printf("SequencePixel %u %u %u %08x %08x\n", i, x, y, pixel, expected);
                mismatches += pixel != expected;
                ++compared;
            }
        }
        context->Unmap(staging[i], 0);
        staging[i]->Release();
    }
    std::printf("D3D11 sequence mismatches=%u/%u deferred=%u\n", mismatches, compared, deferred);
    if (FAILED(probe_d3d11_drain(device, context, 5000))) {
        probe_result(stdout, "context drain", false);
        std::exit(probe_finish(stdout, 1));
    }
    flat_ps->Release();
    flat_code->Release();
    rtv->Release();
    target->Release();
    ps->Release();
    vs->Release();
    ps_code->Release();
    vs_code->Release();
    sampler->Release();
    context->Release();
    device->Release();
    const bool passed = mismatches == 0;
    probe_result(stdout, "array sample", passed);
    return probe_finish(stdout, passed ? 0 : 1);
}
