// Offscreen qualification for tests/shaders/geometry-passthrough.hlsl.
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"

#define CHECK(call) do { \
    const HRESULT status = (call); \
    if (FAILED(status)) { \
        printf("%s failed: 0x%08lx\n", #call, static_cast<unsigned long>(status)); \
        return 1; \
    } \
} while (0)

static constexpr UINT extent = 32;
static constexpr float vertices[3][4] = {
    {-0.5f, -0.5f, 0.5f, 1.0f}, {0.0f, 0.5f, 0.5f, 1.0f}, {0.5f, -0.5f, 0.5f, 1.0f},
};

struct shader_bytecode {
    BYTE data[4096];
    size_t size;
};

static bool read_shader(const wchar_t *path, shader_bytecode &shader)
{
    FILE *file = _wfopen(path, L"rb");
    if (!file) return false;
    shader.size = fread(shader.data, 1, sizeof(shader.data), file);
    const bool valid = shader.size >= 32 && !memcmp(shader.data, "DXBC", 4) &&
        feof(file) && !ferror(file);
    return fclose(file) == 0 && valid;
}

static bool check_pixels(const char *name, const D3D10_MAPPED_TEXTURE2D &map,
    const BYTE (&background)[4])
{
    if (!map.pData || map.RowPitch < extent * 4) return false;
    const BYTE foreground[] = {255, 64, 0, 255};
    UINT mismatches = 0, covered = 0;
    for (int y = 0; y < static_cast<int>(extent); ++y) {
        const BYTE *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
        for (int x = 0; x < static_cast<int>(extent); ++x) {
            // Screen vertices are (8,24), (16,8), (24,24). Work in
            // doubled coordinates so no pixel center lies on an edge.
            const int dx = 2 * x + 1 - 32;
            const int dy = 2 * y + 1 - 16;
            const bool inside = y < 24 && 2 * (dx < 0 ? -dx : dx) < dy;
            covered += inside;
            const BYTE *expected = inside ? foreground : background;
            const BYTE *pixel = row + 4 * x;
            if (!memcmp(pixel, expected, 4)) continue;
            if (mismatches++ < 4)
                printf("%s (%d,%d) got %u,%u,%u,%u expected %u,%u,%u,%u\n",
                    name, x, y, pixel[0], pixel[1], pixel[2], pixel[3],
                    expected[0], expected[1], expected[2], expected[3]);
        }
    }
    printf("%s pixels=%u expected_covered=%u mismatches=%u\n",
        name, extent * extent, covered, mismatches);
    return covered == 128 && mismatches == 0;
}

int wmain(int argc, wchar_t **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 5 || (wcscmp(argv[1], L"--hardware") && wcscmp(argv[1], L"--warp"))) {
        fputs("Usage: osvgpu-d3d10-geometry-probe --hardware|--warp VS.dxbc GS.dxbc PS.dxbc\n", stderr);
        return 2;
    }
    const bool warp = !wcscmp(argv[1], L"--warp");
    shader_bytecode vs_code{}, gs_code{}, ps_code{};
    if (!read_shader(argv[2], vs_code) || !read_shader(argv[3], gs_code) ||
        !read_shader(argv[4], ps_code)) {
        fputs("Could not read fixture DXBC files\n", stderr);
        return 2;
    }

    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        IDXGIFactory *factory = nullptr;
        CHECK(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)));
        for (UINT i = 0;; ++i) {
            IDXGIAdapter *candidate = nullptr;
            const HRESULT enum_status = factory->EnumAdapters(i, &candidate);
            if (enum_status == DXGI_ERROR_NOT_FOUND) break;
            CHECK(enum_status);
            DXGI_ADAPTER_DESC desc{};
            CHECK(candidate->GetDesc(&desc));
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) {
                adapter = candidate;
                break;
            }
            candidate->Release();
        }
        factory->Release();
        if (!adapter) {
            fputs("OSVGPU adapter 10de:26b1 not found\n", stderr);
            return 1;
        }
    }
    ID3D10Device *device = nullptr;
    CHECK(D3D10CreateDevice(adapter, warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE,
        nullptr, D3D10_CREATE_DEVICE_SINGLETHREADED, D3D10_SDK_VERSION, &device));
    if (adapter) {
        const bool matches = osvgpu_test_adapter_identity(device, adapter);
        adapter->Release();
        if (!matches || !GetModuleHandleW(L"osvgpu-wddm-umd.dll")) return 1;
    }

    ID3D10VertexShader *vs = nullptr;
    ID3D10GeometryShader *gs = nullptr;
    ID3D10PixelShader *ps = nullptr;
    ID3D10InputLayout *layout = nullptr;
    CHECK(device->CreateVertexShader(vs_code.data, vs_code.size, &vs));
    CHECK(device->CreateGeometryShader(gs_code.data, gs_code.size, &gs));
    CHECK(device->CreatePixelShader(ps_code.data, ps_code.size, &ps));
    const D3D10_INPUT_ELEMENT_DESC position = {
        "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0,
    };
    CHECK(device->CreateInputLayout(&position, 1, vs_code.data, vs_code.size, &layout));

    D3D10_BUFFER_DESC buffer_desc{};
    buffer_desc.ByteWidth = sizeof(vertices);
    buffer_desc.Usage = D3D10_USAGE_IMMUTABLE;
    buffer_desc.BindFlags = D3D10_BIND_VERTEX_BUFFER;
    D3D10_SUBRESOURCE_DATA data{vertices, 0, 0};
    ID3D10Buffer *buffer = nullptr;
    CHECK(device->CreateBuffer(&buffer_desc, &data, &buffer));
    D3D10_TEXTURE2D_DESC texture{};
    texture.Width = texture.Height = extent;
    texture.MipLevels = texture.ArraySize = texture.SampleDesc.Count = 1;
    texture.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture.BindFlags = D3D10_BIND_RENDER_TARGET;
    ID3D10Texture2D *target = nullptr, *staging = nullptr;
    ID3D10RenderTargetView *view = nullptr;
    CHECK(device->CreateTexture2D(&texture, nullptr, &target));
    CHECK(device->CreateRenderTargetView(target, nullptr, &view));
    texture.BindFlags = 0;
    texture.Usage = D3D10_USAGE_STAGING;
    texture.CPUAccessFlags = D3D10_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&texture, nullptr, &staging));

    D3D10_RASTERIZER_DESC raster_desc{};
    raster_desc.FillMode = D3D10_FILL_SOLID;
    raster_desc.CullMode = D3D10_CULL_NONE;
    raster_desc.DepthClipEnable = TRUE;
    ID3D10RasterizerState *raster = nullptr;
    CHECK(device->CreateRasterizerState(&raster_desc, &raster));
    const UINT stride = sizeof(vertices[0]), offset = 0;
    const D3D10_VIEWPORT viewport{0, 0, extent, extent, 0.0f, 1.0f};
    device->RSSetState(raster);
    device->RSSetViewports(1, &viewport);
    device->IASetInputLayout(layout);
    device->IASetVertexBuffers(0, 1, &buffer, &stride, &offset);
    device->IASetPrimitiveTopology(D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    device->VSSetShader(vs);
    device->PSSetShader(ps);

    const char *names[] = {"control", "geometry", "after-unbind"};
    const BYTE backgrounds[][4] = {{0, 0, 255, 255}, {0, 255, 0, 255}, {255, 0, 255, 255}};
    bool passed = true;
    for (UINT i = 0; i < ARRAYSIZE(names); ++i) {
        float clear[4];
        for (UINT c = 0; c < 4; ++c) clear[c] = backgrounds[i][c] / 255.0f;
        device->OMSetRenderTargets(1, &view, nullptr);
        device->GSSetShader(i == 1 ? gs : nullptr);
        device->ClearRenderTargetView(view, clear);
        device->Draw(3, 0);
        CHECK(device->GetDeviceRemovedReason());
        device->OMSetRenderTargets(0, nullptr, nullptr);
        device->CopyResource(staging, target);
        D3D10_MAPPED_TEXTURE2D map{};
        CHECK(staging->Map(0, D3D10_MAP_READ, 0, &map));
        passed = check_pixels(names[i], map, backgrounds[i]) && passed;
        staging->Unmap(0);
        CHECK(device->GetDeviceRemovedReason());
    }
    device->ClearState();
    raster->Release();
    staging->Release();
    view->Release();
    target->Release();
    buffer->Release();
    layout->Release();
    ps->Release();
    gs->Release();
    vs->Release();
    device->Release();
    return passed ? 0 : 3;
}
