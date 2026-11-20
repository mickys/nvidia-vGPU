// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

static constexpr UINT size = 64;
static constexpr DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT;

struct Vertex {
    float clip[4];
    float color[4];
};

// x and y are window coordinates before the clip-space transform.
static Vertex vertex(float x, float y, float w, float r, float g, float b)
{
    return {{(x / 32 - 1) * w, (1 - y / 32) * w, w / 2, w},
            {r, g, b, 1}};
}

static void check(HRESULT result, const char *operation)
{
    if (FAILED(result)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation,
                     static_cast<unsigned long>(result));
        std::exit(1);
    }
}

static std::vector<char> read_shader(const char *path)
{
    std::ifstream file(path, std::ios::binary);
    std::vector<char> bytes((std::istreambuf_iterator<char>(file)), {});
    if (bytes.empty()) {
        std::fprintf(stderr, "Cannot read shader %s\n", path);
        std::exit(1);
    }
    return bytes;
}

int main(int argc, char **argv)
{
    if (argc != 5) {
        std::fprintf(stderr, "usage: %s warp|wine-software vs.dxbc center.dxbc centroid.dxbc\n",
                     argv[0]);
        return 2;
    }
    const std::string backend = argv[1];
    const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
    D3D_DRIVER_TYPE driver;
    if (backend == "warp" && !wine)
        driver = D3D_DRIVER_TYPE_WARP;
    else if (backend == "wine-software" && wine)
        driver = D3D_DRIVER_TYPE_HARDWARE;
    else {
        std::fputs("Use warp on Windows or wine-software in an isolated software Wine session\n", stderr);
        return 2;
    }

    // WineD3D uses its regular adapter enum for GL and Vulkan. The replay
    // launchers restrict the renderer and check the backend trace.
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    D3D_FEATURE_LEVEL feature_level;
    check(D3D11CreateDevice(nullptr, driver, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, &device, &feature_level, &context),
          "D3D11CreateDevice");
    std::fprintf(stderr, "Feature level: %#x\n", static_cast<UINT>(feature_level));

    if (backend == "wine-software") {
        ComPtr<IDXGIDevice> dxgi;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc;
        check(device.As(&dxgi), "Query DXGI device");
        check(dxgi->GetAdapter(&adapter), "GetAdapter");
        check(adapter->GetDesc(&desc), "GetDesc");
        std::fprintf(stderr, "Adapter: %ls\n", desc.Description);
    }

    UINT levels = 0, support = 0;
    check(device->CheckMultisampleQualityLevels(format, 4, &levels), "CheckMultisampleQualityLevels");
    check(device->CheckFormatSupport(format, &support), "CheckFormatSupport");
    constexpr UINT required = D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
                              D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE;
    // Wine uses quality zero. The raster sweeps check its actual geometry.
    const UINT quality = wine ? 0u : static_cast<UINT>(D3D11_STANDARD_MULTISAMPLE_PATTERN);
    std::fprintf(stderr, "RGBA32_FLOAT 4x quality levels=%u using quality=%#x support=%#x\n",
                 levels, quality, support);
    if (!levels || (support & required) != required) {
        std::fputs("Backend lacks required 4x float rendering or resolve support\n", stderr);
        return 3;
    }

    const auto vs = read_shader(argv[2]);
    ComPtr<ID3D11VertexShader> vertex_shader;
    check(device->CreateVertexShader(vs.data(), vs.size(), nullptr, &vertex_shader),
          "CreateVertexShader");
    const D3D11_INPUT_ELEMENT_DESC inputs[] = {
        {"POSITION", 0, format, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, format, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ComPtr<ID3D11InputLayout> layout;
    check(device->CreateInputLayout(inputs, 2, vs.data(), vs.size(), &layout),
          "CreateInputLayout");
    const D3D11_BUFFER_DESC buffer_desc = {
        3 * sizeof(Vertex), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0,
    };
    ComPtr<ID3D11Buffer> buffer;
    check(device->CreateBuffer(&buffer_desc, nullptr, &buffer), "CreateBuffer");

    D3D11_TEXTURE2D_DESC texture = {size, size, 1, 1, format, {4, quality},
                                   D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> target, resolved, staging;
    check(device->CreateTexture2D(&texture, nullptr, &target), "CreateTexture2D(4x target)");
    texture.SampleDesc = {1, 0};
    texture.BindFlags = 0;
    check(device->CreateTexture2D(&texture, nullptr, &resolved), "CreateTexture2D(resolve)");
    texture.Usage = D3D11_USAGE_STAGING;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&texture, nullptr, &staging), "CreateTexture2D(staging)");
    ComPtr<ID3D11RenderTargetView> view;
    check(device->CreateRenderTargetView(target.Get(), nullptr, &view), "CreateRenderTargetView");

    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.MultisampleEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    check(device->CreateRasterizerState(&raster, &state), "CreateRasterizerState");
    context->RSSetState(state.Get());
    const UINT stride = sizeof(Vertex), offset = 0;
    const D3D11_VIEWPORT viewport = {0, 0, size, size, 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetInputLayout(layout.Get());
    context->IASetVertexBuffers(0, 1, buffer.GetAddressOf(), &stride, &offset);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vertex_shader.Get(), nullptr, 0);

    auto draw = [&](const Vertex (&vertices)[3], UINT mask) {
        constexpr float clear[4] = {};
        context->UpdateSubresource(buffer.Get(), 0, nullptr, vertices, 0, 0);
        context->OMSetBlendState(nullptr, nullptr, mask);
        context->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
        context->ClearRenderTargetView(view.Get(), clear);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->ResolveSubresource(resolved.Get(), 0, target.Get(), 0, format);
        context->CopyResource(staging.Get(), resolved.Get());
    };
    auto read = [&](const char *label, UINT tag, UINT x, UINT y) {
        D3D11_MAPPED_SUBRESOURCE mapped;
        check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map");
        const char *row = static_cast<const char *>(mapped.pData) + y * mapped.RowPitch;
        const float *pixel = reinterpret_cast<const float *>(row) + x * 4;
        std::printf("%s,%u,%u,%u,%.9g,%.9g,%.9g,%.9g\n", label, tag, x, y,
                    pixel[0], pixel[1], pixel[2], pixel[3]);
        context->Unmap(staging.Get(), 0);
    };

    const Vertex triangle[] = {
        vertex(8, 8, 1, 1, 0, 0), vertex(24.25f, 8, 2, 0, 1, 0),
        vertex(24.25f, 56, 4, 0, 0, 1),
    };
    const char *modes[] = {"center", "centroid"};
    for (UINT i = 0; i < 2; ++i) {
        const auto ps = read_shader(argv[3 + i]);
        ComPtr<ID3D11PixelShader> pixel_shader;
        check(device->CreatePixelShader(ps.data(), ps.size(), nullptr, &pixel_shader),
              "CreatePixelShader");
        context->PSSetShader(pixel_shader.Get(), nullptr, 0);
        if (i == 0) {
            // Sweep boundaries at odd 1/16 coordinates to bracket each
            // even 1/16 sample coordinate. Isolate sample bits in these draws.
            for (UINT sample = 0; sample < 4; ++sample) {
                for (UINT step = 1; step < 16; step += 2) {
                    const float edge = 24 + step / 16.0f;
                    const Vertex vertical[] = {
                        vertex(8, 8, 1, 0, 0, 0), vertex(edge, 8, 1, 0, 0, 0),
                        vertex(edge, 56, 1, 0, 0, 0),
                    };
                    const Vertex horizontal[] = {
                        vertex(8, 8, 1, 0, 0, 0), vertex(56, edge, 1, 0, 0, 0),
                        vertex(8, edge, 1, 0, 0, 0),
                    };
                    draw(vertical, 1u << sample);
                    read("sample-x", 16 * sample + step, 24, 24);
                    draw(horizontal, 1u << sample);
                    read("sample-y", 16 * sample + step, 24, 24);
                }
            }
        }
        draw(triangle, ~0u);
        for (const auto &point : {std::pair<UINT, UINT>{17, 19}, {21, 32}, {24, 24}, {25, 24}})
            read(modes[i], 0, point.first, point.second);
    }
}
