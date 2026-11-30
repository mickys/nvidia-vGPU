// SPDX-License-Identifier: MIT
// UpdateSubresource of rectangles larger than one 512x256 upload surface
// (cards #118 and #139), on a default-usage texture the GPU is using. For each
// case: queued draws sample the texture for a while, one draw copies it to a
// "before" target, the large rectangle is uploaded, and one more draw copies it
// to an "after" target. Every texel of both targets and of the texture is
// compared: "before" must hold the old texels, "after" and the texture the new
// ones inside the rectangle and the old ones outside it.
//
// Each upload is also timed against the queued work. A driver that locks the
// texture has to wait the work out; one that queues copies does not. The time
// says which happened; it does not decide the result without
// --require-no-wait.
//
// Usage: test_d3d11_large_upload [--require-no-wait] [--warp]
// Exit 0: every texel correct (and, with --require-no-wait, no upload waited).
// Exit 1: wrong texels. Exit 3: an upload waited, or its load was too short to
// tell. Exit 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

static const UINT LOAD_SIZE = 2048, ROUNDS = 2;

static const char shader[] = R"(
Texture2D source : register(t0);
SamplerState point_sampler : register(s0);
struct V { float4 position : SV_Position; float2 at : TEXCOORD0; };
V vs(float2 p : POSITION)
{
    V v;
    v.position = float4(p, 0, 1);
    v.at = float2((p.x + 1) * 0.5, (1 - p.y) * 0.5);
    return v;
}
float4 copy(V v) : SV_Target { return source.Sample(point_sampler, v.at); }
// The load adds almost nothing per instance but reads the texture every pixel.
float4 load(V v) : SV_Target { return source.Sample(point_sampler, v.at) / 255.0; }
)";

static ID3D11Device *device;
static ID3D11DeviceContext *context;
static ID3D11Query *query;
static ID3D11VertexShader *vertex_shader;
static ID3D11PixelShader *copy_shader, *load_shader;
static ID3D11RenderTargetView *load_view;
static ID3D11BlendState *additive;
static unsigned wrong_total, waited_total;

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        std::exit(2);
    }
}

static double now_ms()
{
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart * 1e3 / frequency.QuadPart;
}

static void wait_idle()
{
    context->End(query);
    context->Flush();
    BOOL done = FALSE;
    HRESULT hr;
    while ((hr = context->GetData(query, &done, sizeof(done), 0)) == S_FALSE) Sleep(0);
    check(hr, "GetData");
}

static ID3D11Texture2D *texture(UINT width, UINT height, DXGI_FORMAT format,
    D3D11_USAGE usage, UINT bind, UINT access)
{
    const D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, format, {1, 0},
        usage, bind, access, 0};
    ID3D11Texture2D *result = nullptr;
    check(device->CreateTexture2D(&desc, nullptr, &result), "CreateTexture2D");
    return result;
}

// Neighbouring texels, pieces, rounds and cases all differ, so stale or
// misplaced bytes cannot pass.
static UINT32 texel(UINT seed, UINT x, UINT y)
{
    return 0xff000000u | ((seed * 29u + x) & 0xffu) | (((seed * 7u + y) & 0xffu) << 8) |
        (((seed * 3u + x / 7u + 5u * (y / 3u)) & 0xffu) << 16);
}

struct Rect { UINT x, y, width, height; };

static bool inside(const Rect &r, UINT x, UINT y)
{
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}

// Every texel of `source` against the old picture with `rect` replaced.
static unsigned compare(ID3D11Texture2D *source, ID3D11Texture2D *staging, UINT width,
    UINT height, UINT old_seed, const Rect *rect, UINT new_seed, const char *what)
{
    context->CopyResource(staging, source);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapReadback");
    unsigned wrong = 0;
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            UINT32 actual;
            std::memcpy(&actual, static_cast<char *>(mapped.pData) + y * mapped.RowPitch + x * 4, 4);
            const UINT32 want = rect && inside(*rect, x, y) ?
                texel(new_seed, x - rect->x, y - rect->y) : texel(old_seed, x, y);
            if (actual != want) {
                if (!wrong)
                    std::printf("first_wrong what=%s x=%u y=%u got=%08x want=%08x\n", what, x, y,
                        actual, want);
                ++wrong;
            }
        }
    context->Unmap(staging, 0);
    return wrong;
}

static void draw(ID3D11RenderTargetView *target, UINT width, UINT height,
    ID3D11PixelShader *pixel, ID3D11ShaderResourceView *source, UINT instances,
    ID3D11BlendState *blend)
{
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(width),
        static_cast<float>(height), 0, 1};
    context->OMSetRenderTargets(1, &target, nullptr);
    context->OMSetBlendState(blend, nullptr, ~0u);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vertex_shader, nullptr, 0);
    context->PSSetShader(pixel, nullptr, 0);
    context->PSSetShaderResources(0, 1, &source);
    context->DrawInstanced(3, instances, 0, 0);
    ID3D11ShaderResourceView *none = nullptr;
    context->PSSetShaderResources(0, 1, &none);
}

struct Case { const char *name; DXGI_FORMAT format; UINT width, height; Rect rect; };

static void run(const Case &c, UINT index)
{
    ID3D11Texture2D *subject = texture(c.width, c.height, c.format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0);
    ID3D11Texture2D *before = texture(c.width, c.height, c.format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_RENDER_TARGET, 0);
    ID3D11Texture2D *after = texture(c.width, c.height, c.format, D3D11_USAGE_DEFAULT,
        D3D11_BIND_RENDER_TARGET, 0);
    ID3D11Texture2D *staging = texture(c.width, c.height, c.format, D3D11_USAGE_STAGING, 0,
        D3D11_CPU_ACCESS_READ);
    ID3D11ShaderResourceView *view;
    ID3D11RenderTargetView *before_view, *after_view;
    check(device->CreateShaderResourceView(subject, nullptr, &view), "CreateSRV");
    check(device->CreateRenderTargetView(before, nullptr, &before_view), "CreateRTV");
    check(device->CreateRenderTargetView(after, nullptr, &after_view), "CreateRTV");

    std::vector<UINT32> old_bytes(c.width * c.height), new_bytes(c.rect.width * c.rect.height);
    const D3D11_BOX box = {c.rect.x, c.rect.y, 0, c.rect.x + c.rect.width,
        c.rect.y + c.rect.height, 1};

    // Scale the load to about 80 ms on this texture, well under the timeout.
    draw(load_view, LOAD_SIZE, LOAD_SIZE, load_shader, view, 1, additive);
    wait_idle();
    double start = now_ms();
    draw(load_view, LOAD_SIZE, LOAD_SIZE, load_shader, view, 64, additive);
    wait_idle();
    const double sample_ms = now_ms() - start;
    const UINT instances = static_cast<UINT>(std::min(8192.0,
        std::max(64.0, 64.0 * 80.0 / std::max(sample_ms, 0.5))));

    for (UINT round = 0; round < ROUNDS; ++round) {
        const UINT old_seed = 1 + index * 8 + round * 2, new_seed = old_seed + 1;
        for (UINT y = 0; y < c.height; ++y)
            for (UINT x = 0; x < c.width; ++x) old_bytes[y * c.width + x] = texel(old_seed, x, y);
        for (UINT y = 0; y < c.rect.height; ++y)
            for (UINT x = 0; x < c.rect.width; ++x)
                new_bytes[y * c.rect.width + x] = texel(new_seed, x, y);
        // The old picture is in place and the GPU is idle.
        context->UpdateSubresource(subject, 0, nullptr, old_bytes.data(), c.width * 4, 0);
        wait_idle();
        const unsigned seeded = compare(subject, staging, c.width, c.height, old_seed, nullptr,
            0, "seed");

        start = now_ms();
        draw(load_view, LOAD_SIZE, LOAD_SIZE, load_shader, view, instances, additive);
        draw(before_view, c.width, c.height, copy_shader, view, 1, nullptr);
        context->Flush();
        const double queued = now_ms();
        context->UpdateSubresource(subject, 0, &box, new_bytes.data(), c.rect.width * 4, 0);
        const double call_ms = now_ms() - queued;
        // The caller's rows are consumed by the call: spoil them.
        std::fill(new_bytes.begin(), new_bytes.end(), 0xdeadbeefu);
        draw(after_view, c.width, c.height, copy_shader, view, 1, nullptr);
        wait_idle();
        const double work_ms = now_ms() - start;

        const unsigned wrong_before = compare(before, staging, c.width, c.height, old_seed,
            nullptr, 0, "draw-before-upload");
        const unsigned wrong_after = compare(after, staging, c.width, c.height, old_seed,
            &c.rect, new_seed, "draw-after-upload");
        const unsigned wrong_texture = compare(subject, staging, c.width, c.height, old_seed,
            &c.rect, new_seed, "texture");
        const bool measurable = work_ms >= 20.0, waited = call_ms > work_ms / 4.0;
        std::printf("case name=%s format=%u texture=%ux%u rect=%u,%u,%ux%u round=%u "
            "call_ms=%.3f gpu_work_ms=%.1f result=%s wrong_seed=%u wrong_before=%u "
            "wrong_after=%u wrong_texture=%u\n", c.name, static_cast<unsigned>(c.format),
            c.width, c.height, c.rect.x, c.rect.y, c.rect.width, c.rect.height, round,
            call_ms, work_ms, !measurable ? "unmeasurable" : waited ? "waited" : "no-wait",
            seeded, wrong_before, wrong_after, wrong_texture);
        wrong_total += seeded + wrong_before + wrong_after + wrong_texture;
        if (!measurable || waited) ++waited_total;
        check(device->GetDeviceRemovedReason(), "DeviceRemovedReason");
    }
    view->Release();
    before_view->Release();
    after_view->Release();
    subject->Release();
    before->Release();
    after->Release();
    staging->Release();
}

int main(int argc, char **argv)
{
    bool require_no_wait = false, warp = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-no-wait")) require_no_wait = true;
        else if (!std::strcmp(argv[i], "--warp")) warp = true;
        else return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        IDXGIFactory *factory = nullptr;
        check(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)),
            "CreateDXGIFactory");
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC info = {};
            adapter->GetDesc(&info);
            if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
            adapter->Release();
            adapter = nullptr;
        }
        if (!adapter) { std::puts("Open Source vGPU adapter not found"); return 2; }
    }
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    D3D_FEATURE_LEVEL selected;
    check(D3D11CreateDevice(adapter, warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device, &selected, &context),
        "D3D11CreateDevice");
    if (!warp && !osvgpu_test_adapter_identity(device, adapter)) return 2;

    ID3DBlob *code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &code, nullptr), "CompileVS");
    check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &vertex_shader), "CreateVertexShader");
    const D3D11_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
        D3D11_INPUT_PER_VERTEX_DATA, 0};
    ID3D11InputLayout *layout;
    check(device->CreateInputLayout(&element, 1, code->GetBufferPointer(), code->GetBufferSize(),
        &layout), "CreateInputLayout");
    const char *const entries[] = {"copy", "load"};
    ID3D11PixelShader **pixel_shaders[] = {&copy_shader, &load_shader};
    for (UINT i = 0; i < 2; ++i) {
        ID3DBlob *pixel = nullptr;
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, entries[i],
            "ps_4_0", 0, 0, &pixel, nullptr), "CompilePS");
        check(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr,
            pixel_shaders[i]), "CreatePixelShader");
    }
    const float triangle[] = {-1, -1, -1, 3, 3, -1};
    const D3D11_BUFFER_DESC vertex_desc = {sizeof(triangle), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA vertex_data = {triangle, 0, 0};
    ID3D11Buffer *vertices;
    check(device->CreateBuffer(&vertex_desc, &vertex_data, &vertices), "CreateBuffer");
    const D3D11_SAMPLER_DESC sampler_desc = {D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP,
        0, 1, D3D11_COMPARISON_NEVER, {0, 0, 0, 0}, 0, D3D11_FLOAT32_MAX};
    ID3D11SamplerState *sampler;
    check(device->CreateSamplerState(&sampler_desc, &sampler), "CreateSamplerState");
    D3D11_BLEND_DESC blend_desc = {};
    blend_desc.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    check(device->CreateBlendState(&blend_desc, &additive), "CreateBlendState");
    const D3D11_RASTERIZER_DESC raster_desc = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0,
        TRUE, FALSE, FALSE, FALSE};
    ID3D11RasterizerState *raster;
    check(device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");
    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    check(device->CreateQuery(&query_desc, &query), "CreateQuery");
    ID3D11Texture2D *load_target = texture(LOAD_SIZE, LOAD_SIZE, DXGI_FORMAT_R8G8B8A8_UNORM,
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0);
    check(device->CreateRenderTargetView(load_target, nullptr, &load_view), "CreateLoadRTV");

    const UINT stride = 8, zero = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &zero);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->PSSetSamplers(0, 1, &sampler);
    context->RSSetState(raster);

    const Case cases[] = {
        // The whole of a 640x320 texture: 2 by 2 pieces.
        {"whole-640x320-rgba8", DXGI_FORMAT_R8G8B8A8_UNORM, 640, 320, {0, 0, 640, 320}},
        {"whole-640x320-bgra8", DXGI_FORMAT_B8G8R8A8_UNORM, 640, 320, {0, 0, 640, 320}},
        // An offset rectangle that spans 2 by 3 pieces, none of them aligned.
        {"offset-900x600-rgba8", DXGI_FORMAT_R8G8B8A8_UNORM, 1280, 800, {101, 57, 900, 600}},
        {"offset-900x600-bgra8", DXGI_FORMAT_B8G8R8A8_UNORM, 1280, 800, {101, 57, 900, 600}},
    };
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) run(cases[i], i);

    std::printf("summary wrong=%u uploads_waited=%u of %u\n", wrong_total, waited_total,
        static_cast<unsigned>(ARRAYSIZE(cases)) * ROUNDS);
    if (wrong_total) return 1;
    if (require_no_wait && waited_total) return 3;
    std::puts("PASS");
    return 0;
}
