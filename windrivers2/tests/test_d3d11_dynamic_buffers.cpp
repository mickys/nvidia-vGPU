// SPDX-License-Identifier: MIT
// Direct2D-style streaming through small buffers: thousands of map/draw pairs
// per frame. Reports the cost of each Map and UpdateSubresource, checks every
// pixel, and times one call on a buffer that queued GPU work is still reading.
// It also times a single draw followed by a wait. With --latency-rounds N it then
// times three bursts of 4096 draws (the time inside Draw, and until the GPU is
// idle) and N rounds of 200 single draws, each followed by a wait, printing per
// round the percentiles and how many samples took more than 1.5 ms. --pause-ms M
// sleeps before each of those samples.
//
// Usage: test_d3d11_dynamic_buffers [--frames N] [--draws N] [--require-no-wait]
//        [--warp] [--latency-rounds N] [--pause-ms M]
// --draws limits the pairs per frame (default 4096, one per cell), for a driver
// too slow to finish the full frame.
// Exit 0: pixels correct (and, with --require-no-wait, no probe call waited for
// the GPU). Exit 1: wrong pixels. Exit 3: a probe call waited. Exit 2: setup
// failure. The per-call figures of the frame phases are reported, not gated.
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

static const UINT CELL = 4, GRID = 64, EXTENT = CELL * GRID, DRAWS = GRID * GRID;
static const UINT APPEND_QUADS = 256, LOAD_SIZE = 2048;

static const char shader[] = R"(
cbuffer Draw : register(b0) { float4 tint; float4 offset; };
struct Vertex { float4 position : SV_Position; float4 color : COLOR0; };
Vertex vs(float2 p : POSITION, float4 c : COLOR0)
{
    Vertex v;
    v.position = float4(p + offset.xy, 0, 1);
    v.color = c * tint;
    return v;
}
float4 ps(Vertex v) : SV_Target { return v.color; }
)";

struct Vertex { float x, y, r, g, b, a; };
struct Constants { float tint[4]; float offset[4]; };

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        std::exit(2);
    }
}

static double now_us()
{
    static LARGE_INTEGER frequency;
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    LARGE_INTEGER value;
    QueryPerformanceCounter(&value);
    return value.QuadPart * 1e6 / frequency.QuadPart;
}

struct Timings {
    std::vector<double> us;
    void add(double value) { us.push_back(value); }
    void report(const char *phase, const char *call)
    {
        std::sort(us.begin(), us.end());
        double total = 0;
        size_t slow = 0;
        for (double value : us) { total += value; slow += value > 500.0; }
        if (us.empty()) return;
        std::printf("calls phase=%s call=%s count=%zu mean_us=%.2f p50_us=%.2f p99_us=%.2f max_us=%.1f over_500us=%zu\n",
            phase, call, us.size(), total / us.size(), us[us.size() / 2],
            us[us.size() * 99 / 100], us.back(), slow);
        us.clear();
    }
};

static ID3D11Device *device;
static ID3D11DeviceContext *context;
static Timings map_times, update_times;

static ID3D11Buffer *buffer(UINT bytes, D3D11_USAGE usage, UINT bind, const void *data = nullptr)
{
    D3D11_BUFFER_DESC desc = {bytes, usage, bind,
        usage == D3D11_USAGE_DYNAMIC ? static_cast<UINT>(D3D11_CPU_ACCESS_WRITE) : 0u, 0, 0};
    D3D11_SUBRESOURCE_DATA initial = {data, 0, 0};
    ID3D11Buffer *result = nullptr;
    check(device->CreateBuffer(&desc, data ? &initial : nullptr, &result), "CreateBuffer");
    return result;
}

static void fill(ID3D11Buffer *target, D3D11_MAP type, size_t offset, const void *data, size_t bytes,
    Timings *times = &map_times)
{
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    const double start = now_us();
    const HRESULT hr = context->Map(target, 0, type, 0, &mapped);
    if (times) times->add(now_us() - start);
    check(hr, "Map");
    std::memcpy(static_cast<char *>(mapped.pData) + offset, data, bytes);
    context->Unmap(target, 0);
}

static void update(ID3D11Buffer *target, const D3D11_BOX *box, const void *data)
{
    const double start = now_us();
    context->UpdateSubresource(target, 0, box, data, 0, 0);
    update_times.add(now_us() - start);
}

// Cell colours differ between neighbours, frames and phases, and are exact in UNORM8.
static void cell_color(UINT phase, UINT frame, UINT cell, unsigned char out[4])
{
    out[0] = static_cast<unsigned char>(cell * 37u + frame * 11u);
    out[1] = static_cast<unsigned char>((cell >> 8) * 16u + frame * 3u + 1u);
    out[2] = static_cast<unsigned char>(phase * 40u + (cell >> 4));
    out[3] = 255;
}

static void quad(UINT cell, const float color[4], Vertex out[4])
{
    const float x0 = (cell % GRID) * 2.0f / GRID - 1.0f, x1 = x0 + 2.0f / GRID;
    const float y0 = 1.0f - (cell / GRID) * 2.0f / GRID, y1 = y0 - 2.0f / GRID;
    const float corners[4][2] = {{x0, y0}, {x1, y0}, {x0, y1}, {x1, y1}};
    for (UINT i = 0; i < 4; ++i)
        out[i] = {corners[i][0], corners[i][1], color[0], color[1], color[2], color[3]};
}

static const UINT16 QUAD_INDICES[6] = {0, 1, 2, 2, 1, 3};

static void quad_list(UINT cell, const float color[4], Vertex out[6])
{
    Vertex corners[4];
    quad(cell, color, corners);
    for (UINT i = 0; i < 6; ++i) out[i] = corners[QUAD_INDICES[i]];
}

static void wait_idle(ID3D11Query *query)
{
    context->End(query);
    context->Flush();
    BOOL done = FALSE;
    HRESULT hr;
    while ((hr = context->GetData(query, &done, sizeof(done), 0)) == S_FALSE) Sleep(0);
    check(hr, "GetData");
}

int main(int argc, char **argv)
{
    UINT frames = 6, draws = DRAWS;
    bool require_no_wait = false, warp = false;
    UINT latency_rounds = 0, pause_ms = 0;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-no-wait")) require_no_wait = true;
        else if (!std::strcmp(argv[i], "--warp")) warp = true;
        else if (!std::strcmp(argv[i], "--latency-rounds") && i + 1 < argc) latency_rounds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--pause-ms") && i + 1 < argc) pause_ms = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--frames") && i + 1 < argc) frames = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--draws") && i + 1 < argc) draws = std::atoi(argv[++i]);
        else return 2;
    }
    if (!frames || !draws || draws > DRAWS) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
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

    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &vs_code, nullptr), "CompileVS");
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0,
        &ps_code, nullptr), "CompilePS");
    ID3D11VertexShader *vs;
    ID3D11PixelShader *ps;
    ID3D11InputLayout *layout;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr,
        &vs), "CreateVertexShader");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr,
        &ps), "CreatePixelShader");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    check(device->CreateInputLayout(elements, 2, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateInputLayout");

    D3D11_TEXTURE2D_DESC texture = {EXTENT, EXTENT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *target, *staging, *load_target;
    check(device->CreateTexture2D(&texture, nullptr, &target), "CreateTarget");
    texture.Usage = D3D11_USAGE_STAGING;
    texture.BindFlags = 0;
    texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&texture, nullptr, &staging), "CreateStaging");
    texture = {LOAD_SIZE, LOAD_SIZE, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(device->CreateTexture2D(&texture, nullptr, &load_target), "CreateLoadTarget");
    ID3D11RenderTargetView *view, *load_view;
    check(device->CreateRenderTargetView(target, nullptr, &view), "CreateRTV");
    check(device->CreateRenderTargetView(load_target, nullptr, &load_view), "CreateLoadRTV");

    // Additive blending keeps the load draws from being discarded early.
    D3D11_BLEND_DESC blend_desc = {};
    blend_desc.RenderTarget[0] = {TRUE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD,
        D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_OP_ADD, D3D11_COLOR_WRITE_ENABLE_ALL};
    ID3D11BlendState *additive;
    check(device->CreateBlendState(&blend_desc, &additive), "CreateBlendState");
    D3D11_RASTERIZER_DESC raster_desc = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE,
        FALSE, FALSE, FALSE};
    ID3D11RasterizerState *raster;
    check(device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");
    D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    ID3D11Query *query;
    check(device->CreateQuery(&query_desc, &query), "CreateQuery");

    context->IASetInputLayout(layout);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    context->RSSetState(raster);

    const Constants identity = {{1, 1, 1, 1}, {0, 0, 0, 0}};
    ID3D11Buffer *fixed_constants = buffer(sizeof(Constants), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_CONSTANT_BUFFER, &identity);
    ID3D11Buffer *append_vertices = buffer(APPEND_QUADS * 4 * sizeof(Vertex), D3D11_USAGE_DYNAMIC,
        D3D11_BIND_VERTEX_BUFFER);
    ID3D11Buffer *append_indices = buffer(APPEND_QUADS * 6 * sizeof(UINT16), D3D11_USAGE_DYNAMIC,
        D3D11_BIND_INDEX_BUFFER);
    ID3D11Buffer *one_quad = buffer(6 * sizeof(Vertex), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER);
    const float white[4] = {1, 1, 1, 1};
    Vertex origin[6];
    quad_list(0, white, origin);
    ID3D11Buffer *origin_quad = buffer(sizeof(origin), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, origin);
    ID3D11Buffer *dynamic_constants = buffer(sizeof(Constants), D3D11_USAGE_DYNAMIC,
        D3D11_BIND_CONSTANT_BUFFER);
    ID3D11Buffer *default_constants = buffer(sizeof(Constants), D3D11_USAGE_DEFAULT,
        D3D11_BIND_CONSTANT_BUFFER);
    const UINT VB_SLOTS = 16;
    ID3D11Buffer *default_vertices = buffer(VB_SLOTS * 6 * sizeof(Vertex), D3D11_USAGE_DEFAULT,
        D3D11_BIND_VERTEX_BUFFER);

    static const char *const phases[] = {"append-nooverwrite", "vertex-discard", "constant-discard",
        "constant-update", "vertex-update-partial"};
    const UINT stride = sizeof(Vertex), zero = 0;
    unsigned long long wrong_total = 0;
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(EXTENT), static_cast<float>(EXTENT), 0, 1};

    for (UINT phase = 0; phase < 5; ++phase) {
        unsigned long long wrong = 0, hash = 1469598103934665603ull;
        double record_ms = 0, total_ms = 0;
        double warmup_ms = 0;
        for (UINT frame = 0; frame < frames + 1; ++frame) {  // Frame 0 warms up.
            const float clear[4] = {};
            context->ClearRenderTargetView(view, clear);
            context->OMSetRenderTargets(1, &view, nullptr);
            context->OMSetBlendState(nullptr, nullptr, ~0u);
            context->RSSetViewports(1, &viewport);
            if (frame == 1) { map_times.us.clear(); update_times.us.clear(); }
            const double start = now_us();
            for (UINT cell = 0; cell < draws; ++cell) {
                unsigned char bytes[4];
                cell_color(phase, frame, cell, bytes);
                const float color[4] = {bytes[0] / 255.0f, bytes[1] / 255.0f, bytes[2] / 255.0f, 1.0f};
                Constants constants = {{color[0], color[1], color[2], 1.0f},
                    {(cell % GRID) * 2.0f / GRID, -((cell / GRID) * 2.0f / GRID), 0, 0}};
                if (phase == 0) {
                    const UINT slot = cell % APPEND_QUADS;
                    const D3D11_MAP type = slot ? D3D11_MAP_WRITE_NO_OVERWRITE : D3D11_MAP_WRITE_DISCARD;
                    Vertex corners[4];
                    quad(cell, color, corners);
                    fill(append_vertices, type, slot * sizeof(corners), corners, sizeof(corners));
                    fill(append_indices, type, slot * sizeof(QUAD_INDICES), QUAD_INDICES,
                        sizeof(QUAD_INDICES));
                    context->IASetVertexBuffers(0, 1, &append_vertices, &stride, &zero);
                    context->IASetIndexBuffer(append_indices, DXGI_FORMAT_R16_UINT, 0);
                    context->VSSetConstantBuffers(0, 1, &fixed_constants);
                    context->DrawIndexed(6, slot * 6, slot * 4);
                } else if (phase == 1) {
                    Vertex list[6];
                    quad_list(cell, color, list);
                    fill(one_quad, D3D11_MAP_WRITE_DISCARD, 0, list, sizeof(list));
                    context->IASetVertexBuffers(0, 1, &one_quad, &stride, &zero);
                    context->VSSetConstantBuffers(0, 1, &fixed_constants);
                    context->Draw(6, 0);
                } else if (phase == 2 || phase == 3) {
                    ID3D11Buffer *used = phase == 2 ? dynamic_constants : default_constants;
                    if (phase == 2)
                        fill(used, D3D11_MAP_WRITE_DISCARD, 0, &constants, sizeof(constants));
                    else
                        update(used, nullptr, &constants);
                    context->IASetVertexBuffers(0, 1, &origin_quad, &stride, &zero);
                    context->VSSetConstantBuffers(0, 1, &used);
                    context->Draw(6, 0);
                } else {
                    const UINT slot = cell % VB_SLOTS;
                    Vertex list[6];
                    quad_list(cell, color, list);
                    const D3D11_BOX box = {static_cast<UINT>(slot * sizeof(list)), 0, 0,
                        static_cast<UINT>((slot + 1) * sizeof(list)), 1, 1};
                    update(default_vertices, &box, list);
                    context->IASetVertexBuffers(0, 1, &default_vertices, &stride, &zero);
                    context->VSSetConstantBuffers(0, 1, &fixed_constants);
                    context->Draw(6, slot * 6);
                }
            }
            const double recorded = now_us();
            context->CopyResource(staging, target);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            check(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapStaging");
            const double finished = now_us();
            for (UINT y = 0; y < EXTENT; ++y)
                for (UINT x = 0; x < EXTENT; ++x) {
                    unsigned char expected[4] = {};
                    const UINT cell = (y / CELL) * GRID + x / CELL;
                    if (cell < draws) cell_color(phase, frame, cell, expected);
                    const unsigned char *actual = static_cast<unsigned char *>(mapped.pData) +
                        y * mapped.RowPitch + x * 4;
                    if (std::memcmp(actual, expected, 4)) {
                        if (!wrong)
                            std::printf("first_wrong phase=%s frame=%u x=%u y=%u got=%02x%02x%02x%02x want=%02x%02x%02x%02x\n",
                                phases[phase], frame, x, y, actual[0], actual[1], actual[2], actual[3],
                                expected[0], expected[1], expected[2], expected[3]);
                        ++wrong;
                    }
                    for (UINT c = 0; c < 4; ++c) hash = (hash ^ actual[c]) * 1099511628211ull;
                }
            context->Unmap(staging, 0);
            if (frame) {
                record_ms += (recorded - start) / 1000.0;
                total_ms += (finished - start) / 1000.0;
            } else {
                warmup_ms = (finished - start) / 1000.0;
            }
        }
        std::printf("frame phase=%s draws=%u frames=%u warmup_ms=%.1f record_ms=%.1f complete_ms=%.1f wrong_pixels=%llu hash=%016llx\n",
            phases[phase], draws, frames, warmup_ms, record_ms / frames, total_ms / frames, wrong, hash);
        map_times.report(phases[phase], "Map");
        update_times.report(phases[phase], "UpdateSubresource");
        wrong_total += wrong;
        check(device->GetDeviceRemovedReason(), "DeviceRemovedReason");
    }

    // One small draw and a wait for it with nothing else queued: what a caller
    // that reads back or synchronizes pays. The last phase left the state bound.
    {
        std::vector<double> round_trip(200);
        wait_idle(query);
        for (double &us : round_trip) {
            const double begun = now_us();
            context->Draw(6, 0);
            wait_idle(query);
            us = now_us() - begun;
        }
        std::sort(round_trip.begin(), round_trip.end());
        std::printf("latency one_draw_and_wait samples=%zu p50_us=%.1f p90_us=%.1f max_us=%.1f\n",
            round_trip.size(), round_trip[round_trip.size() / 2],
            round_trip[round_trip.size() * 9 / 10], round_trip.back());
    }

    // Many small draws back to back, then many rounds of one draw and a wait:
    // the long tail comes and goes, so one round does not show how often.
    if (latency_rounds) {
        for (UINT burst = 0; burst < 3; ++burst) {
            wait_idle(query);
            const double begun = now_us();
            for (UINT i = 0; i < 4096; ++i) context->Draw(6, 0);
            const double issued = now_us();
            wait_idle(query);
            std::printf("burst draws=4096 draw_call_us=%.1f until_idle_us_per_draw=%.1f\n",
                (issued - begun) / 4096, (now_us() - begun) / 4096);
        }
        for (UINT round = 0; round < latency_rounds; ++round) {
            std::vector<double> samples(200);
            for (double &us : samples) {
                if (pause_ms) Sleep(pause_ms);
                const double begun = now_us();
                context->Draw(6, 0);
                wait_idle(query);
                us = now_us() - begun;
            }
            std::sort(samples.begin(), samples.end());
            UINT slow = 0;
            for (double us : samples) slow += us > 1500.0;
            std::printf("round=%u pause_ms=%u p50_us=%.0f p90_us=%.0f p99_us=%.0f slow_over_1500us=%u\n",
                round, pause_ms, samples[100], samples[180], samples[198], slow);
        }
    }

    // One call on a buffer that queued work is still reading. A driver that
    // waits for the GPU takes about as long as that work.
    static const char *const probes[] = {"map-discard-vertex", "map-nooverwrite-vertex",
        "map-discard-constant", "update-constant", "update-vertex-partial"};
    Vertex full[VB_SLOTS * 6] = {};
    const float faint[4] = {1.0f / 255.0f, 0, 0, 0};
    const float corners[3][2] = {{-1, -1}, {-1, 3}, {3, -1}};
    for (UINT i = 0; i < 3; ++i)
        full[i] = {corners[i][0], corners[i][1], faint[0], faint[1], faint[2], faint[3]};
    ID3D11Buffer *probe_default_vertices = buffer(sizeof(full), D3D11_USAGE_DEFAULT,
        D3D11_BIND_VERTEX_BUFFER, full);
    ID3D11Buffer *probe_vertices = buffer(sizeof(full), D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER);
    ID3D11Buffer *full_vertices = buffer(sizeof(full), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER,
        full);
    const D3D11_VIEWPORT load_viewport = {0, 0, static_cast<float>(LOAD_SIZE),
        static_cast<float>(LOAD_SIZE), 0, 1};
    UINT waited = 0;
    auto load = [&](ID3D11Buffer *vertices, ID3D11Buffer *constants, UINT instances) {
        context->OMSetRenderTargets(1, &load_view, nullptr);
        context->OMSetBlendState(additive, nullptr, ~0u);
        context->RSSetViewports(1, &load_viewport);
        context->IASetVertexBuffers(0, 1, &vertices, &stride, &zero);
        context->VSSetConstantBuffers(0, 1, &constants);
        context->DrawInstanced(3, instances, 0, 0);
        context->Flush();
    };
    // Scale the load to about 60 ms, well under the two second timeout.
    load(full_vertices, fixed_constants, 1);
    wait_idle(query);
    double start = now_us();
    load(full_vertices, fixed_constants, 256);
    wait_idle(query);
    const double sample_ms = (now_us() - start) / 1000.0;
    const UINT instances = static_cast<UINT>(std::min(16384.0,
        std::max(256.0, 256.0 * 60.0 / std::max(sample_ms, 0.5))));
    std::printf("load instances=%u sample_256_ms=%.2f\n", instances, sample_ms);
    for (UINT probe = 0; probe < 5; ++probe) {
        double call_ms[3], load_ms[3];
        for (UINT round = 0; round < 3; ++round) {
            ID3D11Buffer *vertices = full_vertices, *constants = fixed_constants;
            if (probe <= 1) {
                fill(probe_vertices, D3D11_MAP_WRITE_DISCARD, 0, full, sizeof(full), nullptr);
                vertices = probe_vertices;
            } else if (probe == 2) {
                fill(dynamic_constants, D3D11_MAP_WRITE_DISCARD, 0, &identity, sizeof(identity), nullptr);
                constants = dynamic_constants;
            } else if (probe == 3) {
                context->UpdateSubresource(default_constants, 0, nullptr, &identity, 0, 0);
                constants = default_constants;
            } else {
                vertices = probe_default_vertices;
            }
            wait_idle(query);
            start = now_us();
            load(vertices, constants, instances);
            const double queued = now_us();
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            const D3D11_BOX box = {0, 0, 0, static_cast<UINT>(3 * sizeof(Vertex)), 1, 1};
            if (probe <= 2) {
                ID3D11Buffer *used = probe == 2 ? dynamic_constants : probe_vertices;
                check(context->Map(used, 0, probe == 1 ? D3D11_MAP_WRITE_NO_OVERWRITE :
                    D3D11_MAP_WRITE_DISCARD, 0, &mapped), "ProbeMap");
            } else if (probe == 3) {
                context->UpdateSubresource(default_constants, 0, nullptr, &identity, 0, 0);
            } else {
                context->UpdateSubresource(probe_default_vertices, 0, &box, full, 0, 0);
            }
            const double returned = now_us();
            if (probe <= 2) {
                ID3D11Buffer *used = probe == 2 ? dynamic_constants : probe_vertices;
                context->Unmap(used, 0);
            }
            wait_idle(query);
            call_ms[round] = (returned - queued) / 1000.0;
            load_ms[round] = (now_us() - start) / 1000.0;
        }
        std::sort(call_ms, call_ms + 3);
        std::sort(load_ms, load_ms + 3);
        // A load too short to tell apart from call overhead proves nothing.
        const bool measurable = load_ms[1] >= 20.0;
        const bool blocked = call_ms[1] > load_ms[1] / 4.0;
        std::printf("probe name=%s call_ms=%.3f gpu_work_ms=%.1f result=%s\n", probes[probe],
            call_ms[1], load_ms[1], !measurable ? "unmeasurable" : blocked ? "waited" : "no-wait");
        if (!measurable || blocked) ++waited;
    }
    check(device->GetDeviceRemovedReason(), "DeviceRemovedReason");
    std::printf("summary wrong_pixels=%llu probes_waited=%u\n", wrong_total, waited);
    if (wrong_total) return 1;
    if (require_no_wait && waited) return 3;
    std::puts("PASS");
    return 0;
}
