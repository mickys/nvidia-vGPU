// SPDX-License-Identifier: MIT
// A BC1_UNORM_SRGB texture read by a pixel shader at several texture slots and
// sampler slots, and with no sampler (card #260), on the vGPU and on WARP in one
// process. Each case has a device of its own, so a refused draw, which removes
// the device, shows in that case only.
//
// The texture is one 4x4 block whose texels use only its two endpoint colours,
// so nothing is interpolated, by the decoder or by the point sampler. The
// endpoints are in the middle of the range, where an sRGB decode and a plain
// UNORM one give far different values. The 4x4 pixel RGBA8 target takes the
// linear value of one texel in each pixel. A channel passes when it is within 1
// of 255 times the sRGB-to-linear value of its endpoint, taken either as the
// 8-bit colour the bits replicate to or as the exact fraction of its 5 or 6
// bits, and the two devices' pictures are compared channel by channel.
//
// Exit 0 when every case drew, every channel of both devices was within 1 of the
// expected value and of the other device, and no device was removed; 1
// otherwise; 2 without the adapters.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

struct Case {
    const char *name;
    UINT texture, sampler; // sampler is ignored by a load
    bool load;
};
static const Case cases[] = {
    {"t0 with s0", 0, 0, false},
    {"t7 with s0", 7, 0, false},
    {"t7 with s3", 7, 3, false},
    {"t127 with s0", 127, 0, false},
    {"t5 Load, no sampler", 5, 0, true},
};

// The endpoints as RGB565 (16,32,8) and (8,16,24), and as the 8-bit colours the
// bit replication gives. The first is the greater word: the four-colour mode.
static const unsigned short endpoint[2] = {(16 << 11) | (32 << 5) | 8, (8 << 11) | (16 << 5) | 24};
static const int endpoint_rgb[2][3] = {{132, 130, 66}, {66, 65, 198}};
// The same endpoints as fractions of their 5, 6 and 5 bits.
static const double endpoint_exact[2][3] = {
    {16 / 31.0, 32 / 63.0, 8 / 31.0}, {8 / 31.0, 16 / 63.0, 24 / 31.0}};
// Which endpoint each texel takes, row by row: every row and column has both.
static const int pick[4][4] = {{0, 1, 0, 1}, {1, 0, 0, 1}, {0, 0, 1, 1}, {1, 1, 1, 0}};

static unsigned failures, checks;

static double linear_code(double v)
{
    return 255.0 * (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
}

static void check(bool ok, const char *what, HRESULT hr)
{
    if (ok) return;
    std::printf("setup failed at %s: 0x%08lx\n", what, static_cast<unsigned long>(hr));
    ++failures;
}

static ID3DBlob *compile(const char *source, const char *entry, const char *target)
{
    ID3DBlob *code = nullptr, *errors = nullptr;
    const HRESULT hr = D3DCompile(source, std::strlen(source), nullptr, nullptr, nullptr, entry,
        target, 0, 0, &code, &errors);
    check(SUCCEEDED(hr), entry, hr);
    if (errors) errors->Release();
    return code;
}

// Draws one case; the picture is empty when the draw gave none.
static std::vector<unsigned char> run(IDXGIAdapter *adapter, bool warp, const Case &c)
{
    const char *who = warp ? "WARP" : "vGPU";
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(warp ? nullptr : adapter,
        warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &device, nullptr, &context);
    check(SUCCEEDED(hr), "D3D11CreateDevice", hr);
    if (!device) return {};
    if (!warp && !osvgpu_test_adapter_identity(device, adapter)) ++failures;

    unsigned char block[8] = {};
    unsigned int indices = 0;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            indices |= static_cast<unsigned int>(pick[y][x]) << (2 * (4 * y + x));
    std::memcpy(block, endpoint, 4);
    std::memcpy(block + 4, &indices, 4);

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = 4;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_BC1_UNORM_SRGB;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA initial = {block, 8, 0};
    ID3D11Texture2D *texture = nullptr, *target = nullptr, *staging = nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    hr = device->CreateTexture2D(&desc, &initial, &texture);
    check(SUCCEEDED(hr), "CreateTexture2D BC1_UNORM_SRGB", hr);
    if (texture) {
        hr = device->CreateShaderResourceView(texture, nullptr, &view);
        check(SUCCEEDED(hr), "CreateShaderResourceView", hr);
    }
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = device->CreateTexture2D(&desc, nullptr, &target);
    check(SUCCEEDED(hr), "CreateTexture2D target", hr);
    if (target) {
        hr = device->CreateRenderTargetView(target, nullptr, &rtv);
        check(SUCCEEDED(hr), "CreateRenderTargetView", hr);
    }
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = device->CreateTexture2D(&desc, nullptr, &staging);
    check(SUCCEEDED(hr), "CreateTexture2D staging", hr);

    char pixel[600];
    if (c.load)
        std::snprintf(pixel, sizeof(pixel),
            "Texture2D image : register(t%u);\n"
            "float4 ps(float4 at : SV_Position) : SV_Target {\n"
            "    return image.Load(int3(int2(at.xy), 0)); }\n", c.texture);
    else
        std::snprintf(pixel, sizeof(pixel),
            "Texture2D image : register(t%u);\nSamplerState state : register(s%u);\n"
            "float4 ps(float4 at : SV_Position) : SV_Target {\n"
            "    return image.Sample(state, at.xy / 4.0); }\n", c.texture, c.sampler);
    ID3DBlob *vs_code = compile(
        "float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0, 1); }\n",
        "vs", "vs_4_0");
    ID3DBlob *ps_code = compile(pixel, "ps", "ps_4_0");
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *layout = nullptr;
    ID3D11Buffer *vertices = nullptr;
    ID3D11SamplerState *state = nullptr;
    if (vs_code && ps_code) {
        check(SUCCEEDED(device->CreateVertexShader(vs_code->GetBufferPointer(),
            vs_code->GetBufferSize(), nullptr, &vs)), "CreateVertexShader", S_OK);
        check(SUCCEEDED(device->CreatePixelShader(ps_code->GetBufferPointer(),
            ps_code->GetBufferSize(), nullptr, &ps)), "CreatePixelShader", S_OK);
        const D3D11_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
            D3D11_INPUT_PER_VERTEX_DATA, 0};
        hr = device->CreateInputLayout(&element, 1, vs_code->GetBufferPointer(),
            vs_code->GetBufferSize(), &layout);
        check(SUCCEEDED(hr), "CreateInputLayout", hr);
    }
    // One triangle over the whole target.
    const float corners[6] = {-1, -1, -1, 3, 3, -1};
    D3D11_BUFFER_DESC buffer = {};
    buffer.ByteWidth = sizeof(corners);
    buffer.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    const D3D11_SUBRESOURCE_DATA corner_data = {corners, 0, 0};
    hr = device->CreateBuffer(&buffer, &corner_data, &vertices);
    check(SUCCEEDED(hr), "CreateBuffer", hr);
    D3D11_SAMPLER_DESC sampling = {};
    sampling.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampling.AddressU = sampling.AddressV = sampling.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampling.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampling.MaxLOD = D3D11_FLOAT32_MAX;
    hr = device->CreateSamplerState(&sampling, &state);
    check(SUCCEEDED(hr), "CreateSamplerState", hr);

    std::vector<unsigned char> picture;
    if (view && rtv && staging && vs && ps && layout && vertices && state) {
        const UINT stride = 8, offset = 0;
        context->IASetInputLayout(layout);
        context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        context->VSSetShader(vs, nullptr, 0);
        context->PSSetShader(ps, nullptr, 0);
        context->PSSetShaderResources(c.texture, 1, &view);
        if (!c.load) context->PSSetSamplers(c.sampler, 1, &state);
        const D3D11_VIEWPORT viewport = {0, 0, 4, 4, 0, 1};
        context->RSSetViewports(1, &viewport);
        context->OMSetRenderTargets(1, &rtv, nullptr);
        // A colour no texel has, so a dropped draw is seen.
        const float untouched[4] = {1, 0, 1, 0};
        context->ClearRenderTargetView(rtv, untouched);
        context->Draw(3, 0);
        context->CopyResource(staging, target);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        hr = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
        check(SUCCEEDED(hr), "Map", hr);
        if (SUCCEEDED(hr)) {
            picture.resize(64);
            for (int y = 0; y < 4; ++y)
                std::memcpy(&picture[16 * y], static_cast<const unsigned char *>(mapped.pData) +
                    y * size_t(mapped.RowPitch), 16);
            context->Unmap(staging, 0);
        }
    }
    ++checks;
    unsigned outside = 0;
    double worst = 0;
    for (int y = 0; y < 4 && !picture.empty(); ++y)
        for (int x = 0; x < 4; ++x)
            for (int channel = 0; channel < 4; ++channel) {
                const int which = pick[y][x];
                const double got = picture[16 * y + 4 * x + channel];
                const double error = channel == 3 ? std::fabs(got - 255.0) : std::fmin(
                    std::fabs(got - linear_code(endpoint_rgb[which][channel] / 255.0)),
                    std::fabs(got - linear_code(endpoint_exact[which][channel])));
                worst = error > worst ? error : worst;
                outside += error > 1.0;
            }
    const HRESULT removed = device->GetDeviceRemovedReason();
    failures += picture.empty() || outside || removed != S_OK;
    std::printf("%s %s: %s, %u of 64 channels more than 1 from the sRGB decode, largest %.3f, "
        "device removed reason 0x%08lx\n", who, c.name, picture.empty() ? "no picture" : "drawn",
        outside, worst, static_cast<unsigned long>(removed));
    if (!picture.empty())
        for (int p = 0; p < 2; ++p) {
            // The first pixel of each endpoint.
            const int at = p == 0 ? 0 : 1;
            std::printf("%s %s: endpoint %d pixel %02x%02x%02x%02x\n", who, c.name, p,
                picture[4 * at], picture[4 * at + 1], picture[4 * at + 2], picture[4 * at + 3]);
        }
    context->ClearState();
    for (IUnknown *object : {static_cast<IUnknown *>(state), static_cast<IUnknown *>(vertices),
            static_cast<IUnknown *>(layout), static_cast<IUnknown *>(ps),
            static_cast<IUnknown *>(vs), static_cast<IUnknown *>(ps_code),
            static_cast<IUnknown *>(vs_code), static_cast<IUnknown *>(rtv),
            static_cast<IUnknown *>(view), static_cast<IUnknown *>(staging),
            static_cast<IUnknown *>(target), static_cast<IUnknown *>(texture),
            static_cast<IUnknown *>(context), static_cast<IUnknown *>(device)})
        if (object) object->Release();
    return picture;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory *factory = nullptr;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))))
        return 2;
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) {
        std::puts("Open Source vGPU adapter not found");
        return 2;
    }
    for (const Case &c : cases) {
        const std::vector<unsigned char> warp = run(adapter, true, c);
        const std::vector<unsigned char> vgpu = run(adapter, false, c);
        unsigned differing = 0;
        int worst = 0;
        for (size_t i = 0; i < warp.size() && i < vgpu.size(); ++i) {
            const int d = std::abs(static_cast<int>(warp[i]) - static_cast<int>(vgpu[i]));
            differing += d != 0;
            worst = d > worst ? d : worst;
        }
        const bool compared = warp.size() == 64 && vgpu.size() == 64;
        ++checks;
        failures += !compared || worst > 1;
        std::printf("vGPU against WARP, %s: %s, %u of 64 channels differ, largest %d\n", c.name,
            compared ? "compared" : "not compared", differing, worst);
    }
    std::printf("%s: checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
