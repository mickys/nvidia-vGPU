// SPDX-License-Identifier: MIT
// Colours read through B8G8R8A8_UNORM and B8G8R8X8_UNORM input elements, on the
// vGPU and on WARP in one process, every pixel compared (card #363, after
// #350). An R8G8B8A8_UNORM element in the same probe is the control.
//
// 128 triangles fill a 64x64 R8G8B8A8_UNORM target. Each has its own four bytes
// (all different from each other), written to all three of its vertices, so a
// fetch from another vertex or at another offset shows as another colour or as
// a blend. In a B8G8R8X8 element the fourth byte is 0x40, 0x00 or 0xFF; the
// picture must read alpha as one. Each format is drawn twice: with the colours
// in a stream of their own with stride 4, whose buffer ends on the last
// element's last byte, and interleaved after the position with stride 12.
//
// Usage: test_d3d11_bgra_vertex [--reference warp|basic-render | --warp-only]
// --warp-only judges WARP against the expected colours alone, to check the test.
// Exit 0: every picture drawn, equal to WARP's in every pixel and to the
// expected colour in every pixel off the quads' diagonals. 1: otherwise. 2: setup.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "d3d11_picture_probe.hpp"

static const char shaders[] = R"(
struct Out { float4 position : SV_Position; float4 colour : COLOR; };
Out vs(float2 position : POSITION, float4 colour : COLOR)
{
    Out o;
    o.position = float4(position, 0, 1);
    o.colour = colour;
    return o;
}
float4 ps(Out input) : SV_Target { return input.colour; }
)";

static const UINT TARGET = 64, QUADS = 8, CELL = TARGET / QUADS, TRIANGLES = 128;
static const UINT VERTICES = TRIANGLES * 3;
// Clear colour (51, 102, 153, 204): no expected picture holds it (checked).
static const UINT CLEARED = 0xcc996633u;
static int failures;

struct Format { DXGI_FORMAT format; const char *name; bool swapped, opaque; };
static const Format formats[] = {
    {DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", false, false},
    {DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", true, false},
    {DXGI_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8_UNORM", true, true},
};

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed: 0x%08lx\n", operation, static_cast<unsigned long>(hr));
        probe_result(stdout, operation, false);
        std::exit(probe_finish(stdout, 2));
    }
}

// The four stored bytes of triangle t's colour element, lowest address first.
static void element(const Format &f, UINT t, BYTE out[4])
{
    out[0] = static_cast<BYTE>(t * 37 + 11);
    out[1] = static_cast<BYTE>(t * 91 + 84);
    out[2] = static_cast<BYTE>(t * 149 + 201);
    out[3] = static_cast<BYTE>(t * 59 + 147);
    if (f.opaque)
        out[3] = t % 16 == 0 ? 0x00 : t % 16 == 1 ? 0xff : 0x40;
    else
        while (out[3] == out[0] || out[3] == out[1] || out[3] == out[2])
            ++out[3];
}

// What Direct3D reads from that element, as an RGBA8 texel.
static UINT expected(const Format &f, UINT t)
{
    BYTE b[4];
    element(f, t, b);
    const UINT red = f.swapped ? b[2] : b[0], blue = f.swapped ? b[0] : b[2];
    const UINT alpha = f.opaque ? 255u : b[3];
    return red | (static_cast<UINT>(b[1]) << 8) | (blue << 16) | (alpha << 24);
}

// Corner `corner` of triangle t, in pixels: two triangles to a cell, split from
// its lower-left to its upper-right corner.
static void corner_of(UINT t, UINT corner, float &x, float &y)
{
    const UINT cell = t / 2, upper = t % 2 == 0;
    static const UINT first[3][2] = {{0, 0}, {1, 0}, {0, 1}};
    static const UINT second[3][2] = {{0, 1}, {1, 0}, {1, 1}};
    const UINT (*at)[2] = upper ? first : second;
    x = static_cast<float>((cell % QUADS + at[corner][0]) * CELL);
    y = static_cast<float>((cell / QUADS + at[corner][1]) * CELL);
}

struct Side {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11Texture2D *target = nullptr, *copy = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11RasterizerState *raster = nullptr;
    ID3DBlob *vs_code = nullptr;
};

static Side open_side(probe_adapter adapter)
{
    Side s;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    const HRESULT created = probe_d3d11_create(adapter, 0, &level, 1, &s.device, &s.context);
    if (SUCCEEDED(created)) probe_result(stdout, "device creation", true);
    check(created, "device creation");
    D3D11_TEXTURE2D_DESC desc = {TARGET, TARGET, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(s.device->CreateTexture2D(&desc, nullptr, &s.target), "CreateTarget");
    check(s.device->CreateRenderTargetView(s.target, nullptr, &s.rtv), "CreateRTV");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(s.device->CreateTexture2D(&desc, nullptr, &s.copy), "CreateStaging");
    check(D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &s.vs_code, nullptr), "CompileVS");
    check(s.device->CreateVertexShader(s.vs_code->GetBufferPointer(), s.vs_code->GetBufferSize(),
        nullptr, &s.vs), "CreateVertexShader");
    ID3DBlob *code = nullptr;
    check(D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0,
        &code, nullptr), "CompilePS");
    check(s.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &s.ps), "CreatePixelShader");
    code->Release();
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    check(s.device->CreateRasterizerState(&raster, &s.raster), "CreateRasterizer");
    return s;
}

static void release_side(Side &s)
{
    s.vs_code->Release();
    s.raster->Release();
    s.ps->Release();
    s.vs->Release();
    s.copy->Release();
    s.rtv->Release();
    s.target->Release();
    s.context->Release();
    s.device->Release();
}

static ID3D11Buffer *vertex_buffer(Side &s, const std::vector<BYTE> &data)
{
    const D3D11_BUFFER_DESC desc = {static_cast<UINT>(data.size()), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA initial = {data.data(), 0, 0};
    ID3D11Buffer *buffer = nullptr;
    check(s.device->CreateBuffer(&desc, &initial, &buffer), "CreateVertexBuffer");
    return buffer;
}

// The picture, or nothing if a call failed; `layout_status` is CreateInputLayout's.
static std::vector<UINT> draw(Side &s, const Format &f, bool interleaved, HRESULT &layout_status,
    UINT &colour_bytes)
{
    const D3D11_INPUT_ELEMENT_DESC elements[2] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, f.format, interleaved ? 0u : 1u, interleaved ? 8u : 0u,
            D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11InputLayout *layout = nullptr;
    layout_status = s.device->CreateInputLayout(elements, 2, s.vs_code->GetBufferPointer(),
        s.vs_code->GetBufferSize(), &layout);
    if (FAILED(layout_status)) return std::vector<UINT>();
    const UINT position_stride = interleaved ? 12u : 8u;
    std::vector<BYTE> positions(static_cast<size_t>(VERTICES) * position_stride, 0);
    std::vector<BYTE> colours(interleaved ? 0 : static_cast<size_t>(VERTICES) * 4, 0);
    for (UINT v = 0; v < VERTICES; ++v) {
        float x, y;
        corner_of(v / 3, v % 3, x, y);
        const float at[2] = {x / (TARGET / 2.0f) - 1.0f, 1.0f - y / (TARGET / 2.0f)};
        std::memcpy(&positions[static_cast<size_t>(v) * position_stride], at, 8);
        BYTE bytes[4];
        element(f, v / 3, bytes);
        std::memcpy(interleaved ? &positions[static_cast<size_t>(v) * 12 + 8] :
            &colours[static_cast<size_t>(v) * 4], bytes, 4);
    }
    ID3D11Buffer *buffers[2] = {vertex_buffer(s, positions),
        interleaved ? nullptr : vertex_buffer(s, colours)};
    colour_bytes = static_cast<UINT>(interleaved ? positions.size() : colours.size());
    static const float clear[4] = {51 / 255.0f, 102 / 255.0f, 153 / 255.0f, 204 / 255.0f};
    const UINT strides[2] = {position_stride, interleaved ? 0u : 4u}, offsets[2] = {0, 0};
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(TARGET), static_cast<float>(TARGET), 0, 1};
    s.context->ClearState();
    s.context->ClearRenderTargetView(s.rtv, clear);
    s.context->OMSetRenderTargets(1, &s.rtv, nullptr);
    s.context->RSSetViewports(1, &viewport);
    s.context->RSSetState(s.raster);
    s.context->IASetInputLayout(layout);
    s.context->IASetVertexBuffers(0, interleaved ? 1u : 2u, buffers, strides, offsets);
    s.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    s.context->VSSetShader(s.vs, nullptr, 0);
    s.context->PSSetShader(s.ps, nullptr, 0);
    s.context->Draw(VERTICES, 0);
    s.context->CopyResource(s.copy, s.target);
    std::vector<UINT> pixels;
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(s.context->Map(s.copy, 0, D3D11_MAP_READ, 0, &mapped))) {
        pixels.resize(static_cast<size_t>(TARGET) * TARGET);
        for (UINT y = 0; y < TARGET; ++y)
            std::memcpy(&pixels[static_cast<size_t>(y) * TARGET],
                static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch, TARGET * 4);
        s.context->Unmap(s.copy, 0);
    }
    const HRESULT drained = probe_d3d11_drain(s.device, s.context, 5000);
    if (FAILED(drained)) {
        std::fprintf(stderr, "D3D11 drain failed: 0x%08lx\n", static_cast<unsigned long>(drained));
        probe_result(stdout, "bgra pictures", false);
        std::exit(probe_finish(stdout, 2));
    }
    s.context->ClearState();
    for (ID3D11Buffer *buffer : buffers)
        if (buffer) buffer->Release();
    layout->Release();
    return pixels;
}

// The expected colour of a pixel, or false on a cell's diagonal, where the
// rasterization rule decides which triangle owns the centre.
static bool expected_at(const Format &f, UINT x, UINT y, UINT &out)
{
    const UINT cell = (y / CELL) * QUADS + x / CELL, sum = x % CELL + y % CELL;
    if (sum == CELL - 1) return false;
    out = expected(f, cell * 2 + (sum > CELL - 1 ? 1 : 0));
    return true;
}

static void judge(const Format &f, const char *how, UINT colour_bytes,
    const std::vector<UINT> &picture, const std::vector<UINT> *warp, bool report_samples)
{
    unsigned cleared = 0, checked = 0, wrong = 0, differs = 0, alpha_not_one = 0, shown = 0;
    for (UINT y = 0; y < TARGET; ++y)
        for (UINT x = 0; x < TARGET; ++x) {
            const size_t at = static_cast<size_t>(y) * TARGET + x;
            if (picture[at] == CLEARED) ++cleared;
            if (f.opaque && (picture[at] >> 24) != 255u) ++alpha_not_one;
            if (warp && picture[at] != (*warp)[at]) ++differs;
            UINT want = 0;
            if (!expected_at(f, x, y, want)) continue;
            ++checked;
            if (picture[at] != want) {
                ++wrong;
                if (shown++ < 4)
                    std::printf("  wrong pixel (%u,%u): got %08x expected %08x warp %08x\n", x, y,
                        picture[at], want, warp ? (*warp)[at] : 0);
            }
        }
    const bool good = !cleared && !wrong && !differs && !alpha_not_one;
    if (!good) ++failures;
    if (report_samples) {
        // Triangle 0 and triangle 3, as stored and as read (RGBA, low byte red).
        for (UINT t : {0u, 3u}) {
            BYTE b[4];
            element(f, t, b);
            float cx = 0, cy = 0;
            for (UINT c = 0; c < 3; ++c) {
                float x, y;
                corner_of(t, c, x, y);
                cx += x / 3;
                cy += y / 3;
            }
            const size_t at = static_cast<size_t>(static_cast<UINT>(cy)) * TARGET + static_cast<UINT>(cx);
            std::printf("  triangle %u bytes %02x %02x %02x %02x read %08x\n", t, b[0], b[1], b[2], b[3],
                picture[at]);
        }
    }
    std::printf("%s %s colour_buffer=%u bytes: pixels=%u clear=%u checked=%u wrong=%u", f.name, how,
        colour_bytes, TARGET * TARGET, cleared, checked, wrong);
    if (f.opaque) std::printf(" alpha_not_255=%u", alpha_not_one);
    if (warp) std::printf(" differ_from_warp=%u", differs);
    std::printf(" %s\n", good ? "ok" : "BAD");
}

int main(int argc, char **argv)
{
    probe_options options;
    if (!parse_picture_probe(argc, argv, options))
        return probe_finish(stdout, 2);
    const bool reference_only = options.adapter != PROBE_OURS;
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    for (const Format &f : formats)
        for (UINT t = 0; t < TRIANGLES; ++t)
            if (expected(f, t) == CLEARED) {
                std::fputs("an expected colour equals the clear colour\n", stderr);
                return probe_finish(stdout, 2);
            }
    Side reference = open_side(reference_only ? options.adapter : PROBE_WARP);
    Side ours;
    if (!reference_only) ours = open_side(PROBE_OURS);
    for (const Format &f : formats) {
        UINT reference_support = 0, support = 0;
        const HRESULT reference_asked = reference.device->CheckFormatSupport(f.format, &reference_support);
        const HRESULT asked = reference_only ? S_OK : ours.device->CheckFormatSupport(f.format, &support);
        std::printf("%s IA_VERTEX_BUFFER: warp hr=0x%08lx bit=%u", f.name,
            static_cast<unsigned long>(reference_asked),
            (reference_support & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER) != 0);
        if (!reference_only)
            std::printf(" vgpu hr=0x%08lx bit=%u", static_cast<unsigned long>(asked),
                (support & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER) != 0);
        std::printf("\n");
    }
    unsigned drawn = 0, wanted = 0;
    for (const Format &f : formats) {
        for (int interleaved = 0; interleaved < 2; ++interleaved) {
            const char *how = interleaved ? "interleaved-stride-12" : "own-stream-stride-4";
            ++wanted;
            HRESULT reference_layout = S_OK, our_layout = S_OK;
            UINT reference_bytes = 0, our_bytes = 0;
            const std::vector<UINT> theirs =
                draw(reference, f, interleaved != 0, reference_layout, reference_bytes);
            if (theirs.empty()) {
                std::printf("%s %s: WARP did not draw it (CreateInputLayout 0x%08lx) BAD\n", f.name, how,
                    static_cast<unsigned long>(reference_layout));
                ++failures;
                if (reference_only) continue;
            } else if (reference_only) {
                ++drawn;
                judge(f, how, reference_bytes, theirs, nullptr, !interleaved);
                continue;
            }
            // Where WARP gave no picture, the vGPU's is judged against the
            // expected colours alone.
            const std::vector<UINT> mine = draw(ours, f, interleaved != 0, our_layout, our_bytes);
            if (mine.empty()) {
                std::printf("%s %s: not run on the vGPU (CreateInputLayout 0x%08lx) BAD\n", f.name, how,
                    static_cast<unsigned long>(our_layout));
                ++failures;
                continue;
            }
            ++drawn;
            judge(f, how, our_bytes, mine, theirs.empty() ? nullptr : &theirs, !interleaved);
            const HRESULT removed = ours.device->GetDeviceRemovedReason();
            if (FAILED(removed)) {
                std::printf("vGPU device removed: 0x%08lx\n", static_cast<unsigned long>(removed));
                std::printf("FAIL: pictures=%u of 6 failures=%d\n", drawn, failures + 1);
                probe_result(stdout, "bgra pictures", false);
                return probe_finish(stdout, 1);
            }
        }
    }
    release_side(reference);
    if (!reference_only) release_side(ours);
    const bool pass = failures == 0 && drawn == wanted;
    std::printf("%s: pictures=%u of %u failures=%d%s\n", pass ? "PASS" : "FAIL",
        drawn, wanted, failures, reference_only ? (options.adapter == PROBE_WARP ? " (WARP against the expected colours)" : " (Basic Render against the expected colours)") : "");
    probe_result(stdout, "bgra pictures", pass);
    return probe_finish(stdout, pass ? 0 : 1);
}
