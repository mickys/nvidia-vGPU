// SPDX-License-Identifier: MIT
#include <d3d11.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static constexpr UINT size = 64;
static constexpr DXGI_FORMAT format = DXGI_FORMAT_R32G32B32A32_FLOAT;

struct Vertex {
    float clip[4];
    float color[2][4];
};

static constexpr Vertex triangle[] = {
    {{-0.75f, 0.75f, 0.5f, 1.0f},
     {{0.125f, 0.75f, 0.25f, 0.875f}, {0.875f, 0.25f, 0.625f, 0.125f}}},
    {{ 1.50f, 1.50f, 1.0f, 2.0f},
     {{0.625f, 0.125f, 0.875f, 0.25f}, {0.25f, 0.875f, 0.125f, 0.75f}}},
    {{-3.00f, -3.00f, 2.0f, 4.0f},
     {{0.375f, 0.5f, 0.125f, 0.625f}, {0.75f, 0.375f, 0.5f, 0.375f}}},
};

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
    if (argc != 6) {
        std::fprintf(stderr, "usage: %s warp|wine-software forward-vs.dxbc forward-ps.dxbc "
                             "reverse-vs.dxbc reverse-ps.dxbc\n",
                     argv[0]);
        return 2;
    }
    D3D_DRIVER_TYPE driver;
    const std::string backend = argv[1];
    if (backend == "warp")
        driver = D3D_DRIVER_TYPE_WARP;
    else if (backend == "wine-software" &&
             GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version"))
        driver = D3D_DRIVER_TYPE_HARDWARE;
    else
        return 2;

    // WineD3D's default adapter is software under the isolated llvmpipe
    // launcher. Its HARDWARE enum selects the GL-backed D3D11 device.
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    check(D3D11CreateDevice(nullptr, driver, nullptr, 0, nullptr, 0,
                            D3D11_SDK_VERSION, &device, nullptr, &context),
          "D3D11CreateDevice");

    const D3D11_INPUT_ELEMENT_DESC inputs[] = {
        {"POSITION", 0, format, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, format, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 1, format, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    const D3D11_BUFFER_DESC buffer_desc = {
        sizeof(triangle), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0,
    };
    const D3D11_SUBRESOURCE_DATA vertices = {triangle, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    check(device->CreateBuffer(&buffer_desc, &vertices, &buffer), "CreateBuffer");

    D3D11_TEXTURE2D_DESC texture = {size, size, 1, 1, format, {1, 0},
                                  D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ComPtr<ID3D11Texture2D> targets[2], staging;
    ComPtr<ID3D11RenderTargetView> views[2];
    ID3D11RenderTargetView *render_views[2];
    for (UINT i = 0; i < 2; ++i) {
        check(device->CreateTexture2D(&texture, nullptr, &targets[i]), "CreateTexture2D(target)");
        check(device->CreateRenderTargetView(targets[i].Get(), nullptr, &views[i]),
              "CreateRenderTargetView");
        render_views[i] = views[i].Get();
    }
    texture.Usage = D3D11_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&texture, nullptr, &staging), "CreateTexture2D(staging)");

    const UINT stride = sizeof(Vertex), offset = 0;
    const D3D11_VIEWPORT viewport = {0, 0, size, size, 0, 1};
    context->RSSetViewports(1, &viewport);
    context->IASetVertexBuffers(0, 1, buffer.GetAddressOf(), &stride, &offset);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    const char *orders[] = {"forward", "reverse"};
    constexpr UINT samples[][2] = {{17, 19}, {35, 15}, {11, 38}, {52, 52}};
    constexpr float clear[] = {-1, -1, -1, -1};
    for (int i = 0; i < 2; ++i) {
        const auto vs = read_shader(argv[2 + 2 * i]);
        const auto ps = read_shader(argv[3 + 2 * i]);
        ComPtr<ID3D11VertexShader> vertex_shader;
        ComPtr<ID3D11PixelShader> pixel_shader;
        ComPtr<ID3D11InputLayout> layout;
        check(device->CreateVertexShader(vs.data(), vs.size(), nullptr, &vertex_shader),
              "CreateVertexShader");
        check(device->CreatePixelShader(ps.data(), ps.size(), nullptr, &pixel_shader),
              "CreatePixelShader");
        check(device->CreateInputLayout(inputs, 3, vs.data(), vs.size(), &layout),
              "CreateInputLayout");
        context->IASetInputLayout(layout.Get());
        context->VSSetShader(vertex_shader.Get(), nullptr, 0);
        context->PSSetShader(pixel_shader.Get(), nullptr, 0);
        context->OMSetRenderTargets(2, render_views, nullptr);
        for (auto *view : render_views)
            context->ClearRenderTargetView(view, clear);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);

        for (UINT target = 0; target < 2; ++target) {
            context->CopyResource(staging.Get(), targets[target].Get());
            D3D11_MAPPED_SUBRESOURCE mapped;
            check(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped), "Map");
            for (const auto &sample : samples) {
                const char *row = static_cast<const char *>(mapped.pData) + sample[1] * mapped.RowPitch;
                const float *pixel = reinterpret_cast<const float *>(row) + sample[0] * 4;
                std::printf("%s,%u,%u,%u,%.9g,%.9g,%.9g,%.9g\n", orders[i], target,
                            sample[0], sample[1], pixel[0], pixel[1], pixel[2], pixel[3]);
            }
            context->Unmap(staging.Get(), 0);
        }
    }
}
