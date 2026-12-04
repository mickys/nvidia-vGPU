// SPDX-License-Identifier: MIT
// A shader that samples through an empty sampler slot must get Direct3D's
// default state: linear filtering, clamp addressing and every mip level. Each
// picture drawn with the slot empty is compared byte for byte with one drawn
// with that state bound explicitly, and checked against the texels.
//
// Usage: test_d3d11_default_sampler [--warp | --dropped-draw | --mirror-once [--warp] |
//                                    --unbound-texture [--warp] | --unbound-buffer [--warp] |
//                                    --border [--warp] | --border-compare | --border-dump |
//                                    --empty-slots [--warp] | --empty-rest [--warp] |
//                                    --array-size [--warp] | --vertex-bc | --bc-values |
//                                    --bc3-alpha]
// Reference-capable modes also accept --reference warp or --reference basic-render.
// --vertex-bc draws, on the vGPU and on WARP in one process, what a vs_4_0
// shader reads from one-level RGBA8 (control), BC1_UNORM, BC1_UNORM_SRGB and
// BC3_UNORM views with Load and with point and linear SampleLevel, and the same
// reads from a pixel shader (card #310; see vertex_bc()).
// --array-size asks a 16x8 RGBA8 array of 4 layers and 3 mips for its size through
// two views (all of it, and mips 1..2 of layers 1..2), for the view's mip 0 and 1,
// the mip given at run time, and checks width, height, layers and mip count.
// --empty-rest covers what --empty-slots leaves out: empty raw and structured
// buffer slots, multisampled textures, the vertex and compute stages, and a null
// slot under a custom BORDER colour. Each case runs on its own device, once with a
// view bound (a control, where one can be made) and once with the slot empty, and
// prints one line: what was drawn or computed, or why nothing was. It judges
// nothing: run it on the vGPU and with --warp and compare the lines.
// --empty-slots draws with nothing bound to t0 declared as each shape, once reading
// it and once asking for its size (a Texture3D also by SampleBias, SampleLevel,
// SampleGrad, Load, a sample with a texel offset and CalculateLevelOfDetail), each case on its own device (a shader the vGPU
// cannot compile removes the device): every pixel of every drawn case must read
// (0, 0, 0, 0). A case whose shader is rejected or whose draw is dropped is listed
// and not counted. A control with a view bound must report its size. A bound
// Texture1D must be read by WARP and its draw dropped by the vGPU. Run it on the
// vGPU and with --warp and compare the lines.
// --unbound-buffer is the same as --unbound-texture for an empty Buffer<float4> slot.
// --border samples from -0.5 to 1.5 with point filtering and BORDER addressing, with a
// transparent black, opaque black and opaque white border colour and two others
// (grey, and a half-transparent orange): pixels outside 0..1 must read that colour,
// the others their texel. The same are then drawn from an sRGB texture, checking
// only the pixels outside 0..1.
// --unbound-texture draws with nothing bound to the sampled Texture2D slot, after
// a draw with a texture bound: every pixel must read (0, 0, 0, 0).
// --mirror-once instead samples from -2 to 2 with point filtering and MIRROR_ONCE
// addressing and checks every pixel: the coordinate is mirrored about zero once,
// then clamped to the edge. It prints a hash to compare between adapters.
// --dropped-draw instead draws five times with 4x anisotropic filtering and a
// minimum LOD, which this driver refuses: each draw must be dropped (the target
// keeps its clear colour)
// and the device kept. The driver reports the drops at counts 1, 2 and 4: capture
// its ETW provider {bf351d43-6f0d-405a-9355-fa1f390dd3c9} while this runs.
// --border-compare draws each border case on the vGPU and on WARP in this process
// and compares every pixel: an orange and an out-of-range border colour, point and
// linear filtering, on textures of eleven formats. The out-of-range cases go through
// a shader that returns sample * 0.25 + 0.5, so values from -2 to 2 stay visible in
// the 8-bit target. A format the vGPU does not admit is listed as such. Each format
// also draws a linear CLAMP control, reported and not counted.
// Exit 0: all pixels as expected. Exit 1: wrong pixels. Exit 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cfloat>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "native_harness/d3d.h"

static const char shader[] = R"(
Texture2D image : register(t0);
SamplerState state : register(s0);
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
Vertex vs(float2 p : POSITION, float2 uv : TEXCOORD0)
{
    Vertex v;
    v.position = float4(p, 0, 1);
    v.uv = uv;
    return v;
}
float4 ps(Vertex v) : SV_Target { return image.Sample(state, v.uv); }
float4 ps_scaled(Vertex v) : SV_Target { return image.Sample(state, v.uv) * 0.25 + 0.5; }
Buffer<float4> values : register(t1);
float4 ps_buffer(Vertex v) : SV_Target { return values.Load(int(v.uv.x * 4)); }
)";

// Red is 1 when any value read is not zero; green, blue and alpha are size queries,
// each as value/255. An empty slot gives (0, 0, 0, 0).
static const char empty_shader[] = R"(
SamplerState state : register(s0);
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
float4 read_of(float4 value) { return float4(any(value != 0) ? 1 : 0, 0, 0, 0); }
float4 size_of(uint a, uint b, uint c) { return float4(0, a / 255.0, b / 255.0, c / 255.0); }
#if SHAPE == 0
Texture2D image : register(t0);
float4 read(Vertex v) : SV_Target { return read_of(image.Sample(state, v.uv) + image.Load(int3(1, 1, 0))); }
float4 size(Vertex v) : SV_Target { uint w, h, m; image.GetDimensions(0, w, h, m); return size_of(w, h, m); }
#elif SHAPE == 1
Texture2DArray image : register(t0);
float4 read(Vertex v) : SV_Target { return read_of(image.Sample(state, float3(v.uv, 1))); }
float4 size(Vertex v) : SV_Target { uint w, h, e, m; image.GetDimensions(0, w, h, e, m); return size_of(w, e, m); }
#elif SHAPE == 2
TextureCube image : register(t0);
float4 read(Vertex v) : SV_Target { return read_of(image.Sample(state, float3(v.uv * 2 - 1, 1))); }
float4 size(Vertex v) : SV_Target { uint w, h, m; image.GetDimensions(0, w, h, m); return size_of(w, h, m); }
#elif SHAPE == 3
Texture3D image : register(t0);
float4 read(Vertex v) : SV_Target { return read_of(image.Sample(state, float3(v.uv, 0.5))); }
float4 size(Vertex v) : SV_Target { uint w, h, d, m; image.GetDimensions(0, w, h, d, m); return size_of(w, d, m); }
float4 bias(Vertex v) : SV_Target { return read_of(image.SampleBias(state, float3(v.uv, 0.5), 1)); }
float4 level(Vertex v) : SV_Target { return read_of(image.SampleLevel(state, float3(v.uv, 0.5), 1)); }
float4 grad(Vertex v) : SV_Target {
    return read_of(image.SampleGrad(state, float3(v.uv, 0.5), float3(0.25, 0, 0), float3(0, 0.25, 0))); }
float4 load(Vertex v) : SV_Target { return read_of(image.Load(int4(1, 1, 0, 0))); }
float4 shifted(Vertex v) : SV_Target { return read_of(image.Sample(state, float3(v.uv, 0.5), int3(1, 1, 0))); }
#ifdef SHADER_MODEL_4_1
// Red: the clamped level is not 0. Green: the unclamped one is not 0.
float4 lod(Vertex v) : SV_Target {
    float3 at = float3(v.uv, 0.5);
    return float4(image.CalculateLevelOfDetail(state, at) != 0,
        image.CalculateLevelOfDetailUnclamped(state, at) != 0, 0, 0); }
#endif
#elif SHAPE == 4
Texture1D image : register(t0);
float4 read(Vertex v) : SV_Target { return read_of(image.Sample(state, v.uv.x)); }
float4 size(Vertex v) : SV_Target { uint w, m; image.GetDimensions(0, w, m); return size_of(w, m, 0); }
#else
Buffer<float4> image : register(t0);
float4 read(Vertex v) : SV_Target { return read_of(image.Load(int(v.uv.x * 4))); }
#endif
)";
static const char *const empty_shapes[] = {
    "Texture2D", "Texture2DArray", "TextureCube", "Texture3D", "Texture1D", "Buffer"};
static const UINT EMPTY_BUFFER = 5; // read only: ps_4_0 has no size query for a buffer
// The other Texture3D reads that compile to zero (card #216); "shifted" samples with a texel offset.
// "lod" (card #271) is CalculateLevelOfDetail, which needs ps_4_1 and feature level 10_1.
static const char *const volume_reads[] = {"bias", "level", "grad", "load", "shifted", "lod"};

static const UINT EXTENT = 64, TEXELS = 4, MIP_EXTENT = 64, MIP_LEVELS = 7;
static ID3D11Device *device;
static ID3D11DeviceContext *context;

struct ProbeError { const char *operation; };

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::fprintf(stderr, "%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        throw ProbeError{operation};
    }
}

// R, G, B, A in memory order, as DXGI_FORMAT_R8G8B8A8_UNORM stores them.
static UINT rgba(UINT r, UINT g, UINT b) { return r | (g << 8) | (b << 16) | 0xff000000u; }
static UINT texel(UINT x, UINT y) { return rgba(20 + x * 70, 20 + y * 70, 40 + (x ^ y) * 50); }
static UINT level_color(UINT level) { return rgba(10 + level * 35, 250 - level * 35, 90 + level * 20); }

static ID3D11ShaderResourceView *texture(UINT extent, UINT levels, bool by_level,
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM)
{
    std::vector<std::vector<UINT>> pixels(levels);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(levels);
    for (UINT level = 0; level < levels; ++level) {
        const UINT size = extent >> level;
        for (UINT y = 0; y < size; ++y)
            for (UINT x = 0; x < size; ++x)
                pixels[level].push_back(by_level ? level_color(level) : texel(x, y));
        initial[level] = {pixels[level].data(), size * 4, 0};
    }
    D3D11_TEXTURE2D_DESC desc = {extent, extent, levels, 1, format, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *resource = nullptr;
    check(device->CreateTexture2D(&desc, initial.data(), &resource), "CreateTexture");
    ID3D11ShaderResourceView *view = nullptr;
    check(device->CreateShaderResourceView(resource, nullptr, &view), "CreateSRV");
    resource->Release();
    return view;
}

static ID3D11SamplerState *sampler(D3D11_FILTER filter, D3D11_TEXTURE_ADDRESS_MODE address,
    const float *border = nullptr, UINT anisotropy = 1, float minimum_lod = -FLT_MAX)
{
    static const float white[4] = {1, 1, 1, 1};
    const float *colour = border ? border : white;
    D3D11_SAMPLER_DESC desc = {filter, address, address, address, 0, anisotropy,
        D3D11_COMPARISON_NEVER, {colour[0], colour[1], colour[2], colour[3]},
        minimum_lod, FLT_MAX};
    ID3D11SamplerState *result = nullptr;
    check(device->CreateSamplerState(&desc, &result), "CreateSamplerState");
    return result;
}

struct Canvas {
    ID3D11Texture2D *target, *staging;
    ID3D11RenderTargetView *view;
};

// One quad over the whole target with texture coordinates from low to high.
// With set_sampler false the sampler slot is left as it is.
static std::vector<UINT> draw(const Canvas &canvas, ID3D11Buffer *vertices,
    ID3D11ShaderResourceView *image, ID3D11SamplerState *state, UINT viewport, float low, float high,
    bool set_sampler = true)
{
    const float quad[6][4] = {
        {-1, 1, low, low}, {1, 1, high, low}, {-1, -1, low, high},
        {-1, -1, low, high}, {1, 1, high, low}, {1, -1, high, high},
    };
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    check(context->Map(vertices, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped), "MapVertices");
    std::memcpy(mapped.pData, quad, sizeof(quad));
    context->Unmap(vertices, 0);
    const float magenta[4] = {1, 0, 1, 1};
    context->ClearRenderTargetView(canvas.view, magenta);
    context->OMSetRenderTargets(1, &canvas.view, nullptr);
    const D3D11_VIEWPORT port = {0, 0, static_cast<float>(viewport), static_cast<float>(viewport), 0, 1};
    context->RSSetViewports(1, &port);
    context->PSSetShaderResources(0, 1, &image);
    if (set_sampler) context->PSSetSamplers(0, 1, &state);
    context->Draw(6, 0);
    context->CopyResource(canvas.staging, canvas.target);
    check(context->Map(canvas.staging, 0, D3D11_MAP_READ, 0, &mapped), "MapReadback");
    std::vector<UINT> out(viewport * viewport);
    for (UINT y = 0; y < viewport; ++y)
        std::memcpy(&out[y * viewport], static_cast<const char *>(mapped.pData) + y * mapped.RowPitch,
            viewport * 4);
    context->Unmap(canvas.staging, 0);
    return out;
}

static unsigned long long hash(const std::vector<UINT> &pixels)
{
    unsigned long long h = 1469598103934665603ull;
    for (UINT value : pixels) h = (h ^ value) * 1099511628211ull;
    return h;
}

static bool close_to(UINT a, UINT b)
{
    for (UINT shift = 0; shift < 32; shift += 8)
        if (std::abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255)) > 1)
            return false;
    return true;
}

static int failures;
static void expect(bool condition, const char *what)
{
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what);
    failures += !condition;
}

// One 4x4 texture of a format, with data both adapters get unchanged.
struct BorderFormat {
    DXGI_FORMAT format;
    const char *name;
    UINT texel_bytes; // 0 for a block format
    UINT block_bytes;
};
static const BorderFormat border_formats[] = {
    {DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM", 4, 0},
    {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "R8G8B8A8_SRGB", 4, 0},
    {DXGI_FORMAT_B8G8R8A8_UNORM, "B8G8R8A8_UNORM", 4, 0},
    {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, "B8G8R8A8_SRGB", 4, 0},
    {DXGI_FORMAT_B8G8R8X8_UNORM, "B8G8R8X8_UNORM", 4, 0},
    {DXGI_FORMAT_R8_UNORM, "R8_UNORM", 1, 0},
    {DXGI_FORMAT_A8_UNORM, "A8_UNORM", 1, 0},
    {DXGI_FORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT", 8, 0},
    {DXGI_FORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT", 16, 0},
    {DXGI_FORMAT_BC1_UNORM, "BC1_UNORM", 0, 8},
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 0, 16},
};

static ID3D11ShaderResourceView *border_texture(const BorderFormat &f, HRESULT *refused)
{
    unsigned char data[4 * 4 * 16] = {};
    UINT pitch = 4 * f.texel_bytes;
    for (UINT y = 0; y < 4; ++y)
        for (UINT x = 0; x < 4; ++x) {
            unsigned char *at = data + y * pitch + x * f.texel_bytes;
            if (f.texel_bytes == 4) {
                const UINT value = texel(x, y);
                std::memcpy(at, &value, 4);
            } else if (f.texel_bytes == 1) {
                *at = static_cast<unsigned char>(30 + 14 * (y * 4 + x));
            } else if (f.texel_bytes == 8) {
                // 0.25, 0.5, 0.75 and 1 as binary16, varied by position.
                const unsigned short half[4] = {0x3400, 0x3800, 0x3a00, 0x3c00};
                for (UINT c = 0; c < 4; ++c)
                    std::memcpy(at + 2 * c, &half[(x + y + c) & 3], 2);
            } else if (f.texel_bytes == 16) {
                for (UINT c = 0; c < 4; ++c) {
                    const float value = 0.25f * (1 + ((x + y + c) & 3));
                    std::memcpy(at + 4 * c, &value, 4);
                }
            }
        }
    if (f.block_bytes) {
        // One block: red and blue endpoints (BC3: with an alpha ramp before it).
        const unsigned char colour[8] = {0x00, 0xf8, 0x1f, 0x00, 0xe4, 0x4e, 0x93, 0x39};
        const unsigned char alpha[8] = {0xf0, 0x20, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa};
        std::memset(data, 0, sizeof(data));
        if (f.block_bytes == 16) std::memcpy(data, alpha, 8);
        std::memcpy(data + f.block_bytes - 8, colour, 8);
        pitch = f.block_bytes;
    }
    D3D11_TEXTURE2D_DESC desc = {4, 4, 1, 1, f.format, {1, 0}, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_SUBRESOURCE_DATA initial = {data, pitch, 0};
    ID3D11Texture2D *resource = nullptr;
    *refused = device->CreateTexture2D(&desc, &initial, &resource);
    if (FAILED(*refused)) return nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    *refused = device->CreateShaderResourceView(resource, nullptr, &view);
    resource->Release();
    return view;
}

static const struct { float rgba[4]; const char *name; bool scaled; } border_colours[] = {
    {{1, 0.25f, 0, 0.5f}, "orange", false},
    {{2.0f, -1.0f, 0.5f, 1.5f}, "out-of-range", true},
};

struct BorderPicture {
    HRESULT refused; // the texture or view the adapter did not make
    std::vector<UINT> pixels;
};

// A new device with the quad's vertex shader, layout and a 64x64 target.
static void open_scene(probe_adapter adapter, Canvas &canvas, ID3D11Buffer *&vertices,
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0)
{
    check(probe_d3d11_create(adapter, 0, &level, 1, &device, &context), "device creation");
    ID3DBlob *vs_code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &vs_code, nullptr), "CompileVS");
    ID3D11VertexShader *vs;
    ID3D11InputLayout *layout;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr,
        &vs), "CreateVertexShader");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    check(device->CreateInputLayout(elements, 2, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateInputLayout");
    D3D11_BUFFER_DESC vertex_desc = {96, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER,
        D3D11_CPU_ACCESS_WRITE, 0, 0};
    check(device->CreateBuffer(&vertex_desc, nullptr, &vertices), "CreateVertices");
    D3D11_TEXTURE2D_DESC desc = {EXTENT, EXTENT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(device->CreateTexture2D(&desc, nullptr, &canvas.target), "CreateTarget");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&desc, nullptr, &canvas.staging), "CreateStaging");
    check(device->CreateRenderTargetView(canvas.target, nullptr, &canvas.view), "CreateRTV");
    D3D11_RASTERIZER_DESC raster_desc = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE,
        FALSE, FALSE, FALSE};
    ID3D11RasterizerState *raster;
    check(device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");
    const UINT stride = 16, offset = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs, nullptr, 0);
    context->RSSetState(raster);
}

// All cases on one new device, in a fixed order.
static std::vector<BorderPicture> border_pictures(probe_adapter adapter)
{
    Canvas canvas;
    ID3D11Buffer *vertices;
    open_scene(adapter, canvas, vertices);
    ID3DBlob *ps_code = nullptr, *scaled_code = nullptr;
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0,
        &ps_code, nullptr), "CompilePS");
    check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps_scaled",
        "ps_4_0", 0, 0, &scaled_code, nullptr), "CompileScaledPS");
    ID3D11PixelShader *ps, *scaled;
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr,
        &ps), "CreatePixelShader");
    check(device->CreatePixelShader(scaled_code->GetBufferPointer(), scaled_code->GetBufferSize(),
        nullptr, &scaled), "CreateScaledPixelShader");

    std::vector<BorderPicture> out;
    for (const auto &format : border_formats) {
        HRESULT refused = S_OK;
        ID3D11ShaderResourceView *view = border_texture(format, &refused);
        for (const auto &colour : border_colours)
            for (int linear = 0; linear < 2; ++linear) {
                BorderPicture picture = {refused, {}};
                if (view) {
                    ID3D11SamplerState *state = sampler(linear ?
                        D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT,
                        D3D11_TEXTURE_ADDRESS_BORDER, colour.rgba);
                    context->PSSetShader(colour.scaled ? scaled : ps, nullptr, 0);
                    picture.pixels = draw(canvas, vertices, view, state, EXTENT, -0.5f, 1.5f);
                    state->Release();
                }
                out.push_back(picture);
            }
        BorderPicture control = {refused, {}};
        if (view) {
            ID3D11SamplerState *state =
                sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
            context->PSSetShader(ps, nullptr, 0);
            control.pixels = draw(canvas, vertices, view, state, EXTENT, -0.5f, 1.5f);
            state->Release();
        }
        out.push_back(control);
        if (view) view->Release();
    }
    if (device->GetDeviceRemovedReason() != S_OK) {
        std::printf("%s device removed 0x%08lx\n", adapter != PROBE_OURS ? "warp" : "vgpu",
            static_cast<unsigned long>(device->GetDeviceRemovedReason()));
        ++failures;
    }
    check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
    return out;
}

// A pixel whose linear footprint holds texels only: half a texel (1/8 of 0..1)
// inside every edge.
static bool texels_only(size_t pixel)
{
    const float u = -0.5f + 2.0f * (pixel % EXTENT + 0.5f) / EXTENT;
    const float v = -0.5f + 2.0f * (pixel / EXTENT + 0.5f) / EXTENT;
    return u >= 0.125f && u <= 0.875f && v >= 0.125f && v <= 0.875f;
}

// A 4-texel R32G32B32A32_FLOAT 1D view, every component 1.
static ID3D11ShaderResourceView *line_view()
{
    const float ones[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    const D3D11_SUBRESOURCE_DATA data = {ones, sizeof(ones), 0};
    const D3D11_TEXTURE1D_DESC desc = {4, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT,
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture1D *line = nullptr;
    check(device->CreateTexture1D(&desc, &data, &line), "CreateTexture1D");
    ID3D11ShaderResourceView *view = nullptr;
    check(device->CreateShaderResourceView(line, nullptr, &view), "CreateLineView");
    line->Release();
    return view;
}

// One empty-slot case on a new device. Returns the picture, or nothing when the
// shader is rejected. With bound set, a 4x4 view is drawn first and then removed:
// the first picture goes to *with_view, the returned one is drawn empty.
static std::vector<UINT> empty_picture(probe_adapter adapter, UINT shape,
    const char *entry, UINT mode, std::vector<UINT> *with_view)
{
    const bool newer = !std::strcmp(entry, "lod");
    Canvas canvas;
    ID3D11Buffer *vertices;
    open_scene(adapter, canvas, vertices,
        newer ? D3D_FEATURE_LEVEL_10_1 : D3D_FEATURE_LEVEL_10_0);
    std::vector<UINT> pixels;
    const char digit[2] = {static_cast<char>('0' + shape), 0};
    const D3D_SHADER_MACRO macros[] = {{"SHAPE", digit},
        {newer ? "SHADER_MODEL_4_1" : nullptr, newer ? "1" : nullptr}, {nullptr, nullptr}};
    ID3DBlob *code = nullptr;
    HRESULT hr = D3DCompile(empty_shader, sizeof(empty_shader) - 1, nullptr, macros, nullptr,
        entry, newer ? "ps_4_1" : "ps_4_0", 0, 0, &code, nullptr);
    ID3D11PixelShader *pixel = nullptr;
    if (SUCCEEDED(hr))
        hr = device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
            &pixel);
    if (FAILED(hr)) {
        std::printf("empty %s %s %u: shader rejected 0x%08lx\n", empty_shapes[shape], entry, mode,
            static_cast<unsigned long>(hr));
    } else {
        // Mode 0: linear clamp; 1: 16x anisotropic; 2: point, white BORDER outside 0..1.
        ID3D11SamplerState *state = mode == 1 ?
            sampler(D3D11_FILTER_ANISOTROPIC, D3D11_TEXTURE_ADDRESS_CLAMP, nullptr, 16) :
            mode == 2 ? sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER) :
            sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
        const float low = mode == 2 ? -0.5f : 0.0f, high = mode == 2 ? 1.5f : 1.0f;
        context->PSSetShader(pixel, nullptr, 0);
        if (with_view) {
            ID3D11ShaderResourceView *view = shape == 4 ? line_view() : texture(TEXELS, 1, false);
            *with_view = draw(canvas, vertices, view, state, EXTENT, low, high);
            view->Release();
        }
        pixels = draw(canvas, vertices, nullptr, state, EXTENT, low, high);
        if (device->GetDeviceRemovedReason() != S_OK) {
            std::printf("empty %s %s %u: device removed 0x%08lx\n", empty_shapes[shape], entry,
                mode, static_cast<unsigned long>(device->GetDeviceRemovedReason()));
            ++failures;
        }
        state->Release();
        pixel->Release();
    }
    check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
    return pixels;
}

// Texture2DArray.GetDimensions with a view bound (card #171). Pixel x of the
// 2x2 target asks for the view's mip x.
static const char array_size_shader[] = R"(
Texture2DArray image : register(t0);
float4 ps(float4 position : SV_Position) : SV_Target {
    uint width, height, elements, mips;
    image.GetDimensions(uint(position.x), width, height, elements, mips);
    return float4(width, height, elements, mips) / 255.0;
}
)";

static int array_size(probe_adapter adapter)
{
    Canvas canvas;
    ID3D11Buffer *vertices;
    open_scene(adapter, canvas, vertices);
    ID3DBlob *code = nullptr;
    check(D3DCompile(array_size_shader, sizeof(array_size_shader) - 1, nullptr, nullptr, nullptr,
        "ps", "ps_4_0", 0, 0, &code, nullptr), "CompileArraySize");
    ID3D11PixelShader *pixel = nullptr;
    check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &pixel), "CreatePixelShader(array size)");
    context->PSSetShader(pixel, nullptr, 0);

    const UINT width = 16, height = 8, mips = 3, layers = 4;
    std::vector<UINT> zeros(width * height, 0);
    std::vector<D3D11_SUBRESOURCE_DATA> data(mips * layers);
    for (UINT i = 0; i < mips * layers; ++i)
        data[i] = {zeros.data(), (width >> (i % mips)) * 4, 0};
    D3D11_TEXTURE2D_DESC desc = {width, height, mips, layers, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *source = nullptr;
    check(device->CreateTexture2D(&desc, data.data(), &source), "CreateTexture2D(array)");

    // {first mip, mip count, first layer, layer count}; a size is w | h<<8 | layers<<16 | mips<<24.
    const UINT views[2][4] = {{0, 3, 0, 4}, {1, 2, 1, 2}};
    for (const UINT *v : views) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
        view_desc.Format = desc.Format;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        view_desc.Texture2DArray = {v[0], v[1], v[2], v[3]};
        ID3D11ShaderResourceView *view = nullptr;
        check(device->CreateShaderResourceView(source, &view_desc, &view), "CreateArrayView");
        const auto pixels = draw(canvas, vertices, view, nullptr, 2, 0, 1, false);
        for (UINT mip = 0; mip < 2; ++mip) {
            const UINT base = v[0] + mip;
            const UINT expected = (width >> base) | (height >> base) << 8 | v[3] << 16 |
                v[1] << 24;
            std::printf("array size view mips %u+%u layers %u+%u, mip %u: %08x, expected %08x\n",
                v[0], v[1], v[2], v[3], mip, pixels[mip], expected);
            expect(pixels[mip] == expected && pixels[mip + 2] == expected,
                "the array view reports its size");
        }
        view->Release();
    }
    expect(device->GetDeviceRemovedReason() == S_OK, "the device is not removed");
    source->Release();
    pixel->Release();
    check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

static int empty_slots(probe_adapter adapter)
{
    const UINT magenta = 0xffff00ffu;
    UINT drawn = 0, not_drawn = 0;
    auto judge = [&](const std::vector<UINT> &pixels, const char *shape, const char *entry,
                     UINT mode) {
        if (pixels.empty()) { ++not_drawn; return; }
        UINT cleared = 0, wrong = 0;
        for (UINT value : pixels) { cleared += value == magenta; wrong += value != 0; }
        if (cleared == pixels.size()) {
            ++not_drawn;
            std::printf("empty %s %s %u: draw dropped\n", shape, entry, mode);
            return;
        }
        ++drawn;
        std::printf("empty %s %s %u: picture=%016llx nonzero=%u first=%08x\n", shape, entry, mode,
            hash(pixels), wrong, pixels[0]);
        expect(wrong == 0, "an empty slot reads zero and reports size zero");
    };
    for (UINT shape = 0; shape <= EMPTY_BUFFER; ++shape)
        for (const char *entry : {"read", "size"})
            if (shape != EMPTY_BUFFER || entry[0] == 'r')
                judge(empty_picture(adapter, shape, entry, 0, nullptr), empty_shapes[shape],
                    entry, 0);
    for (const char *entry : volume_reads)
        judge(empty_picture(adapter, 3, entry, 0, nullptr), empty_shapes[3], entry, 0);
    for (UINT mode = 1; mode <= 2; ++mode)
        for (UINT shape : {0u, 2u}) // Texture2D, and TextureCube (card #293)
            judge(empty_picture(adapter, shape, "read", mode, nullptr),
                empty_shapes[shape], "read", mode);
    // 4x4 with one level while the view is bound, zero after it is removed.
    std::vector<UINT> bound;
    const auto after = empty_picture(adapter, 0, "size", 0, &bound);
    std::printf("bound Texture2D size=%08x, then empty=%08x\n", bound.empty() ? magenta : bound[0],
        after.empty() ? magenta : after[0]);
    expect(!bound.empty() && bound[0] == 0x01040400u, "a bound view reports its size");
    expect(!after.empty() && after[0] == 0, "the slot reports size zero once the view is removed");
    // The vGPU's shader reads zero from a Texture1D slot whatever is bound there, so
    // its driver drops a draw with a view bound; WARP reads the texels (card #343).
    std::vector<UINT> bound_line;
    const auto after_line = empty_picture(adapter, 4, "read", 0, &bound_line);
    UINT line_cleared = 0, line_read = 0, line_zero = 0;
    for (UINT value : bound_line) {
        line_cleared += value == magenta;
        line_read += value != 0 && value != magenta;
    }
    for (UINT value : after_line) line_zero += value == 0;
    std::printf("bound Texture1D read: first=%08x dropped=%u read=%u, then empty zero=%u of %zu\n",
        bound_line.empty() ? 0 : bound_line[0], line_cleared, line_read, line_zero,
        after_line.size());
    expect(!bound_line.empty() && (adapter != PROBE_OURS ? line_read == bound_line.size() :
        line_cleared == bound_line.size()),
        "a bound Texture1D is read by WARP and its draw dropped by the vGPU");
    expect(!after_line.empty() && line_zero == after_line.size(),
        "the Texture1D slot reads zero once the view is removed");
    std::printf("empty slots: %u drawn, %u not drawn\n", drawn, not_drawn);
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

// What --empty-slots leaves out. A case's shaders share one source, chosen by CASE.
static const char rest_shader[] = R"(
SamplerState state : register(s0);
struct Vertex { float4 position : SV_Position; float2 uv : TEXCOORD0; };
struct Colored { float4 position : SV_Position; float4 color : COLOR0; };
float4 flag(bool set) { return float4(set ? 1 : 0, 0, 0, 0); }
#if CASE == 0
ByteAddressBuffer image : register(t0);
float4 read(Vertex v) : SV_Target { return flag(any(image.Load4(int(v.uv.x * 4) * 16) != 0)); }
#elif CASE == 1
StructuredBuffer<float4> image : register(t0);
float4 read(Vertex v) : SV_Target { return flag(any(image[int(v.uv.x * 4)] != 0)); }
#elif CASE == 2
Texture2DMS<float4, 4> image : register(t0);
float4 read(Vertex v) : SV_Target { return flag(any(image.Load(int2(1, 1), 0) != 0)); }
#elif CASE == 3
Texture2DMS<float4> image : register(t0);
float4 read(Vertex v) : SV_Target { return flag(any(image.Load(int2(1, 1), 0) != 0)); }
float4 size(Vertex v) : SV_Target
{
    uint w, h, s;
    image.GetDimensions(w, h, s);
    return float4(0, w / 255.0, h / 255.0, s / 255.0);
}
#elif CASE == 4
Texture2D image : register(t0);
float4 read(Vertex v) : SV_Target { return image.Sample(state, v.uv); }
#elif CASE == 5
Texture2D image : register(t0);
Colored vsread(float2 p : POSITION, float2 uv : TEXCOORD0)
{
    Colored o;
    o.position = float4(p, 0, 1);
    uint w, h, m;
    image.GetDimensions(0, w, h, m);
    o.color = float4(any(image.Load(int3(1, 1, 0)) != 0) ? 1 : 0, w / 255.0, h / 255.0, m / 255.0);
    return o;
}
float4 read(Colored o) : SV_Target { return o.color; }
#elif CASE == 6
Buffer<float4> image : register(t0);
Colored vsread(float2 p : POSITION, float2 uv : TEXCOORD0)
{
    Colored o;
    o.position = float4(p, 0, 1);
    o.color = flag(any(image.Load(1) != 0));
    return o;
}
float4 read(Colored o) : SV_Target { return o.color; }
#elif CASE == 7
Texture2D image : register(t0);
RWStructuredBuffer<uint> result : register(u0);
[numthreads(1, 1, 1)] void cs(uint3 id : SV_DispatchThreadID)
{
    uint w, h, m;
    image.GetDimensions(0, w, h, m);
    result[0] = any(image.Load(int3(1, 1, 0)) != 0) ? 1 : 0;
    result[1] = any(image.SampleLevel(state, float2(0.5, 0.5), 0) != 0) ? 1 : 0;
    result[2] = w * 65536 + h;
    result[3] = 0x600d0000 + m;
}
#else
Buffer<float4> values : register(t0);
ByteAddressBuffer raw : register(t1);
StructuredBuffer<float4> records : register(t2);
RWStructuredBuffer<uint> result : register(u0);
[numthreads(1, 1, 1)] void cs(uint3 id : SV_DispatchThreadID)
{
    result[0] = any(values.Load(1) != 0) ? 1 : 0;
    result[1] = any(raw.Load4(16) != 0) ? 1 : 0;
    result[2] = any(records[1] != 0) ? 1 : 0;
    result[3] = 0x600d0000;
}
#endif
)";

enum RestView { VIEW_TEXTURE, VIEW_TYPED_BUFFER, VIEW_RAW_BUFFER, VIEW_STRUCTURED_BUFFER, VIEW_NONE };

// A bound view of nonzero data, for the control. Null with the failing HRESULT
// when the adapter does not make it.
static ID3D11ShaderResourceView *rest_view(RestView kind, HRESULT *refused)
{
    *refused = S_OK;
    if (kind == VIEW_TEXTURE)
        return texture(TEXELS, 1, false);
    const float ones[16] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    D3D11_BUFFER_DESC desc = {sizeof(ones), D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
    if (kind == VIEW_RAW_BUFFER) {
        desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
        view_desc.Format = DXGI_FORMAT_R32_TYPELESS;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        view_desc.BufferEx.NumElements = 16;
        view_desc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
    } else {
        if (kind == VIEW_STRUCTURED_BUFFER) {
            desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
            desc.StructureByteStride = 16;
        }
        view_desc.Format = kind == VIEW_STRUCTURED_BUFFER ? DXGI_FORMAT_UNKNOWN :
            DXGI_FORMAT_R32G32B32A32_FLOAT;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view_desc.Buffer.NumElements = 4;
    }
    const D3D11_SUBRESOURCE_DATA initial = {ones, 0, 0};
    ID3D11Buffer *buffer = nullptr;
    *refused = device->CreateBuffer(&desc, &initial, &buffer);
    if (FAILED(*refused)) return nullptr;
    ID3D11ShaderResourceView *view = nullptr;
    *refused = device->CreateShaderResourceView(buffer, &view_desc, &view);
    buffer->Release();
    return view;
}

struct RestCase {
    const char *name;
    int number;
    const char *entry, *profile;
    D3D_FEATURE_LEVEL level;
    RestView view;
    int sampling; // 0 linear clamp, 1 point custom border, 2 linear custom border
};

static const RestCase rest_cases[] = {
    {"raw buffer, pixel", 0, "read", "ps_5_0", D3D_FEATURE_LEVEL_11_0, VIEW_RAW_BUFFER, 0},
    {"structured buffer, pixel", 1, "read", "ps_5_0", D3D_FEATURE_LEVEL_11_0, VIEW_STRUCTURED_BUFFER, 0},
    {"Texture2DMS<4> load, ps_4_0", 2, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_NONE, 0},
    {"Texture2DMS<4> load, ps_4_1", 2, "read", "ps_4_1", D3D_FEATURE_LEVEL_10_1, VIEW_NONE, 0},
    {"Texture2DMS load, ps_5_0", 3, "read", "ps_5_0", D3D_FEATURE_LEVEL_11_0, VIEW_NONE, 0},
    {"Texture2DMS size, ps_5_0", 3, "size", "ps_5_0", D3D_FEATURE_LEVEL_11_0, VIEW_NONE, 0},
    {"custom border, point", 4, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_TEXTURE, 1},
    {"custom border, linear", 4, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_TEXTURE, 2},
    {"vertex Texture2D load and size", 5, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_TEXTURE, 0},
    {"vertex Buffer load", 6, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_TYPED_BUFFER, 0},
    {"compute Texture2D", 7, "cs", "cs_5_0", D3D_FEATURE_LEVEL_11_0, VIEW_TEXTURE, 0},
    {"compute Buffer, raw, structured", 8, "cs", "cs_5_0", D3D_FEATURE_LEVEL_11_0, VIEW_NONE, 0},
    // The same through shader model 4, which Direct3D allows on a feature level
    // 10 device that reports raw and structured buffers there.
    {"raw buffer, pixel, ps_4_0", 0, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_RAW_BUFFER, 0},
    {"structured buffer, pixel, ps_4_0", 1, "read", "ps_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_STRUCTURED_BUFFER, 0},
    {"compute Texture2D, cs_4_0", 7, "cs", "cs_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_TEXTURE, 0},
    {"compute Buffer, raw, structured, cs_4_0", 8, "cs", "cs_4_0", D3D_FEATURE_LEVEL_10_0, VIEW_NONE, 0},
};

static HRESULT rest_compile(const RestCase &c, const char *entry, const char *profile, ID3DBlob **code)
{
    const char digit[2] = {static_cast<char>('0' + c.number), 0};
    const D3D_SHADER_MACRO macros[] = {{"CASE", digit}, {nullptr, nullptr}};
    ID3DBlob *errors = nullptr;
    const HRESULT hr = D3DCompile(rest_shader, sizeof(rest_shader) - 1, nullptr, macros, nullptr,
        entry, profile, 0, 0, code, &errors);
    if (errors) {
        if (FAILED(hr))
            std::printf("  compiler: %.200s\n", static_cast<const char *>(errors->GetBufferPointer()));
        errors->Release();
    }
    return hr;
}

static void rest_line(const RestCase &c, bool bound, const char *what, unsigned long detail)
{
    std::printf("case %s [%s]: %s 0x%08lx\n", c.name, bound ? "bound" : "empty", what, detail);
}

// One case on a new device, with the control's view bound or the slot empty.
static void rest_run(probe_adapter adapter, const RestCase &c, bool bound)
{
    ID3D11Device *probe = nullptr;
    ID3D11DeviceContext *probe_context = nullptr;
    HRESULT hr = probe_d3d11_create(adapter, 0, &c.level, 1, &probe, &probe_context);
    if (FAILED(hr)) {
        rest_line(c, bound, "no device at the feature level", hr);
        return;
    }
    probe_context->Release();
    probe->Release();
    Canvas canvas;
    ID3D11Buffer *vertices;
    open_scene(adapter, canvas, vertices, c.level);
    const bool compute = c.profile[0] == 'c';
    const bool vertex = c.number == 5 || c.number == 6;
    ID3DBlob *code = nullptr, *vs_code = nullptr;
    ID3D11PixelShader *pixel = nullptr;
    ID3D11VertexShader *reader = nullptr;
    ID3D11ComputeShader *kernel = nullptr;
    hr = rest_compile(c, c.entry, c.profile, &code);
    if (SUCCEEDED(hr) && vertex)
        hr = rest_compile(c, "vsread", "vs_4_0", &vs_code);
    if (FAILED(hr)) {
        rest_line(c, bound, "HLSL not compiled", hr);
    } else {
        if (compute)
            hr = device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, &kernel);
        else
            hr = device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, &pixel);
        if (SUCCEEDED(hr) && vertex)
            hr = device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
                nullptr, &reader);
        HRESULT refused = S_OK;
        ID3D11ShaderResourceView *view = bound && SUCCEEDED(hr) ? rest_view(c.view, &refused) : nullptr;
        if (FAILED(hr)) {
            rest_line(c, bound, "shader rejected", hr);
        } else if (FAILED(refused)) {
            rest_line(c, bound, "control view not made", refused);
        } else {
            static const float custom[4] = {1, 0.25f, 0, 0.5f};
            ID3D11SamplerState *sampling = c.sampling ?
                sampler(c.sampling == 2 ? D3D11_FILTER_MIN_MAG_MIP_LINEAR :
                    D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_BORDER, custom) :
                sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
            if (compute) {
                D3D11_BUFFER_DESC desc = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0,
                    D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 4};
                const UINT sentinel[4] = {0xdeadbeef, 0xdeadbeef, 0xdeadbeef, 0xdeadbeef};
                const D3D11_SUBRESOURCE_DATA initial = {sentinel, 0, 0};
                ID3D11Buffer *output = nullptr, *copy = nullptr;
                ID3D11UnorderedAccessView *uav = nullptr;
                hr = device->CreateBuffer(&desc, &initial, &output);
                if (SUCCEEDED(hr)) hr = device->CreateUnorderedAccessView(output, nullptr, &uav);
                desc.Usage = D3D11_USAGE_STAGING;
                desc.BindFlags = 0;
                desc.MiscFlags = 0;
                desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                if (SUCCEEDED(hr)) hr = device->CreateBuffer(&desc, nullptr, &copy);
                if (FAILED(hr)) {
                    rest_line(c, bound, "compute output not made", hr);
                } else {
                    context->CSSetShader(kernel, nullptr, 0);
                    context->CSSetShaderResources(0, 1, &view);
                    context->CSSetSamplers(0, 1, &sampling);
                    context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
                    context->Dispatch(1, 1, 1);
                    context->CopyResource(copy, output);
                    D3D11_MAPPED_SUBRESOURCE mapped = {};
                    hr = context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped);
                    if (FAILED(hr)) {
                        rest_line(c, bound, "compute result not mapped", hr);
                    } else {
                        const UINT *v = static_cast<const UINT *>(mapped.pData);
                        std::printf("case %s [%s]: computed %08x %08x %08x %08x\n", c.name,
                            bound ? "bound" : "empty", v[0], v[1], v[2], v[3]);
                        context->Unmap(copy, 0);
                    }
                }
                if (uav) uav->Release();
                if (output) output->Release();
                if (copy) copy->Release();
            } else {
                context->PSSetShader(pixel, nullptr, 0);
                if (vertex) {
                    context->VSSetShader(reader, nullptr, 0);
                    context->VSSetShaderResources(0, 1, &view);
                }
                const float low = c.sampling ? -0.5f : 0.0f, high = c.sampling ? 1.5f : 1.0f;
                const auto pixels = draw(canvas, vertices, vertex ? nullptr : view, sampling,
                    EXTENT, low, high);
                UINT cleared = 0, nonzero = 0;
                for (UINT value : pixels) { cleared += value == 0xffff00ffu; nonzero += value != 0; }
                if (cleared == pixels.size())
                    std::printf("case %s [%s]: draw dropped\n", c.name, bound ? "bound" : "empty");
                else
                    std::printf("case %s [%s]: drawn picture=%016llx nonzero=%u first=%08x\n",
                        c.name, bound ? "bound" : "empty", hash(pixels), nonzero, pixels[0]);
            }
            sampling->Release();
        }
        if (view) view->Release();
    }
    const HRESULT removed = device->GetDeviceRemovedReason();
    if (removed != S_OK)
        rest_line(c, bound, "device removed", removed);
    else
        check(probe_d3d11_drain(device, context, 5000), "device drain");
    if (pixel) pixel->Release();
    if (reader) reader->Release();
    if (kernel) kernel->Release();
    if (code) code->Release();
    if (vs_code) vs_code->Release();
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
}

static int empty_rest(probe_adapter adapter)
{
    const D3D_FEATURE_LEVEL ten = D3D_FEATURE_LEVEL_10_0;
    ID3D11Device *probe = nullptr;
    ID3D11DeviceContext *probe_context = nullptr;
    check(probe_d3d11_create(adapter, 0, &ten, 1, &probe, &probe_context), "device creation");
    D3D11_FEATURE_DATA_D3D10_X_HARDWARE_OPTIONS options = {};
    const HRESULT hr = probe->CheckFeatureSupport(D3D11_FEATURE_D3D10_X_HARDWARE_OPTIONS,
        &options, sizeof(options));
    std::printf("feature level 10_0: ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x=%d "
        "(0x%08lx)\n", options.ComputeShaders_Plus_RawAndStructuredBuffers_Via_Shader_4_x,
        static_cast<unsigned long>(hr));
    probe_context->Release();
    probe->Release();
    for (const RestCase &c : rest_cases) {
        if (c.view != VIEW_NONE) rest_run(adapter, c, true);
        rest_run(adapter, c, false);
    }
    puts("empty rest: done");
    return 0;
}

static void print_picture(const char *side, const char *format, const char *name,
    const std::vector<UINT> &pixels)
{
    std::printf("dump %s %s %s:\n", side, format, name);
    for (size_t i = 0; i < pixels.size(); ++i)
        std::printf("%s%08x", i % 16 ? " " : (i ? "\n" : ""), pixels[i]);
    std::printf("\n");
}

static int compare_borders(bool dump)
{
    const auto vgpu = border_pictures(PROBE_OURS);
    const auto reference = border_pictures(PROBE_WARP);
    size_t at = 0;
    unsigned matched = 0, differing = 0, dropped = 0, not_admitted = 0;
    for (const auto &format : border_formats) {
        for (const auto &colour : border_colours)
            for (int linear = 0; linear < 2; ++linear, ++at) {
                const char *filter = linear ? "linear" : "point";
                const BorderPicture &a = vgpu[at], &b = reference[at];
                if (b.pixels.empty()) {
                    std::printf("skip %s %s %s: WARP made no view (0x%08lx)\n", format.name,
                        colour.name, filter, static_cast<unsigned long>(b.refused));
                    ++failures;
                    continue;
                }
                if (a.pixels.empty()) {
                    std::printf("none %s %s %s: the vGPU made no texture or view (0x%08lx)\n",
                        format.name, colour.name, filter, static_cast<unsigned long>(a.refused));
                    ++not_admitted;
                    continue;
                }
                UINT wrong = 0, worst = 0, clear = 0, inner = 0;
                for (size_t i = 0; i < a.pixels.size(); ++i) {
                    wrong += !close_to(a.pixels[i], b.pixels[i]);
                    inner += !close_to(a.pixels[i], b.pixels[i]) && texels_only(i);
                    clear += a.pixels[i] == rgba(255, 0, 255);
                    for (UINT shift = 0; shift < 32; shift += 8) {
                        const UINT d = static_cast<UINT>(std::abs(
                            static_cast<int>((a.pixels[i] >> shift) & 255) -
                            static_cast<int>((b.pixels[i] >> shift) & 255)));
                        if (d > worst) worst = d;
                    }
                }
                const bool all_clear = clear == a.pixels.size();
                // Outside the texture, on its left edge, and at the centre.
                const size_t probes[] = {0, 32 * EXTENT + 16, 32 * EXTENT + 32};
                std::printf("%s %s %s %s: differ=%u maxdiff=%u differ_texels_only=%u "
                    "vgpu=%08x,%08x,%08x warp=%08x,%08x,%08x\n",
                    all_clear ? "drop" : wrong ? "FAIL" : "ok  ",
                    format.name, colour.name, filter, wrong, worst, inner, a.pixels[probes[0]],
                    a.pixels[probes[1]], a.pixels[probes[2]], b.pixels[probes[0]],
                    b.pixels[probes[1]], b.pixels[probes[2]]);
                if (all_clear) ++dropped;
                else if (wrong) ++differing;
                else ++matched;
                // --border-dump: the two BC pictures in full (card #299).
                if (dump && format.block_bytes) {
                    char name[64];
                    std::snprintf(name, sizeof(name), "%s %s BORDER", colour.name, filter);
                    print_picture("vgpu", format.name, name, a.pixels);
                    print_picture("warp", format.name, name, b.pixels);
                }
            }
        // The control: not counted, it only says how ordinary linear filtering compares.
        const BorderPicture &a = vgpu[at], &b = reference[at];
        ++at;
        if (a.pixels.empty() || b.pixels.empty()) continue;
        UINT wrong = 0, worst = 0;
        for (size_t i = 0; i < a.pixels.size(); ++i) {
            wrong += !close_to(a.pixels[i], b.pixels[i]);
            for (UINT shift = 0; shift < 32; shift += 8) {
                const UINT d = static_cast<UINT>(std::abs(
                    static_cast<int>((a.pixels[i] >> shift) & 255) -
                    static_cast<int>((b.pixels[i] >> shift) & 255)));
                if (d > worst) worst = d;
            }
        }
        std::printf("ctrl %s linear CLAMP (no border): differ=%u maxdiff=%u\n", format.name,
            wrong, worst);
    }
    failures += static_cast<int>(differing + dropped);
    std::printf("border-compare: %u match, %u differ, %u dropped, %u not admitted of %u\n",
        matched, differing, dropped, not_admitted, matched + differing + dropped + not_admitted);
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

// --bc-dump: the point and linear CLAMP pictures of each BC UNORM format on
// the vGPU and on WARP, printed in full, so the source of a difference can be
// read per pixel (card #195).
static int bc_dump()
{
    for (int w = 0; w < 2; ++w) {
        const bool warp = w == 1;
        Canvas canvas;
        ID3D11Buffer *vertices;
        open_scene(warp ? PROBE_WARP : PROBE_OURS, canvas, vertices);
        ID3DBlob *ps_code = nullptr;
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0",
            0, 0, &ps_code, nullptr), "CompilePS");
        ID3D11PixelShader *ps;
        check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
            nullptr, &ps), "CreatePixelShader");
        context->PSSetShader(ps, nullptr, 0);
        for (const auto &format : border_formats) {
            if (!format.block_bytes) continue;
            HRESULT refused = S_OK;
            ID3D11ShaderResourceView *view = border_texture(format, &refused);
            if (!view) {
                std::printf("dump %s %s: no texture or view 0x%08lx\n", warp ? "warp" : "vgpu",
                    format.name, static_cast<unsigned long>(refused));
                continue;
            }
            for (int linear = 0; linear < 2; ++linear) {
                ID3D11SamplerState *state = sampler(
                    linear ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT,
                    D3D11_TEXTURE_ADDRESS_CLAMP);
                const std::vector<UINT> pixels =
                    draw(canvas, vertices, view, state, EXTENT, -0.5f, 1.5f);
                state->Release();
                print_picture(warp ? "warp" : "vgpu", format.name,
                    linear ? "linear CLAMP" : "point CLAMP", pixels);
            }
            view->Release();
        }
        ps->Release();
        ps_code->Release();
        if (device->GetDeviceRemovedReason() != S_OK) {
            std::printf("%s device removed 0x%08lx\n", warp ? "warp" : "vgpu",
                static_cast<unsigned long>(device->GetDeviceRemovedReason()));
            ++failures;
        }
        check(probe_d3d11_drain(device, context, 5000), "device drain");
        context->ClearState();
        context->Release();
        device->Release();
        device = nullptr;
    }
    std::printf("bc-dump: done\n");
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

// --vertex-bc (card #310): a vertex shader reads the one-level BC views that
// card #294 admitted. The 64x64 target is an 8x8 grid of quads; each quad's
// colour is what the vertex shader read for one texel of an 8x8 texture (four
// different blocks). The same read in a pixel shader, whose path ran on a GPU
// before, is the vGPU's own reference.
static const char vertex_bc_shader[] = R"(
Texture2D image : register(t0);
SamplerState state : register(s0);
struct Point { float2 position : POSITION; float2 texel : TEXCOORD0; };
struct Colour { float4 position : SV_Position; float4 colour : COLOR0; };
struct Where { float4 position : SV_Position; float2 texel : TEXCOORD0; };
float4 loaded(float2 t) { return image.Load(int3(t, 0)); }
// The texel's centre, and a place between texels, also across block edges.
float4 pointed(float2 t) { return image.SampleLevel(state, (t + 0.5) / 8.0, 0); }
float4 blended(float2 t) { return image.SampleLevel(state, (t + float2(0.8, 0.3)) / 8.0, 0); }
Colour make(Point v, float4 c) { Colour o; o.position = float4(v.position, 0, 1); o.colour = c; return o; }
Colour vs_load(Point v) { return make(v, loaded(v.texel)); }
Colour vs_point(Point v) { return make(v, pointed(v.texel)); }
Colour vs_linear(Point v) { return make(v, blended(v.texel)); }
float4 ps_colour(Colour v) : SV_Target { return v.colour; }
Where vs_where(Point v) { Where o; o.position = float4(v.position, 0, 1); o.texel = v.texel; return o; }
float4 ps_load(Where v) : SV_Target { return loaded(floor(v.texel + 0.5)); }
// --bc3-alpha: the loaded alpha around 128/255, magnified: red spans 127.5 to
// 128.5 steps of 1/255, green 128 to 128.25.
float4 ps_window(Where v) : SV_Target {
    float steps = loaded(floor(v.texel + 0.5)).a * 255.0;
    return float4(saturate(steps - 127.5), saturate((steps - 128.0) * 4.0), 0, 1);
}
float4 ps_point(Where v) : SV_Target { return pointed(floor(v.texel + 0.5)); }
float4 ps_linear(Where v) : SV_Target { return blended(floor(v.texel + 0.5)); }
)";

// An 8x8 texture: RGBA8 texels as the control, or four BC blocks.
static ID3D11ShaderResourceView *vertex_bc_texture(DXGI_FORMAT format, UINT block_bytes)
{
    static const unsigned char colour[4][8] = {
        {0x00, 0xf8, 0x1f, 0x00, 0xe4, 0x4e, 0x93, 0x39},
        {0xe0, 0x07, 0x00, 0x00, 0x1b, 0xe4, 0x6c, 0xb1},
        // The first endpoint below the second: BC1's three colours and
        // transparent black.
        {0x1f, 0x00, 0xff, 0xff, 0xe4, 0x1b, 0xe4, 0x1b},
        {0x34, 0x92, 0x0b, 0x21, 0x55, 0xaa, 0xff, 0x00},
    };
    // BC3's alpha halves; the second and fourth use the six-value form.
    static const unsigned char alpha[4][8] = {
        {0xf0, 0x20, 0x88, 0xc6, 0xfa, 0x88, 0xc6, 0xfa},
        {0x10, 0xd0, 0x77, 0x39, 0x05, 0x77, 0x39, 0x05},
        {0xff, 0x00, 0xe4, 0x4e, 0x93, 0x39, 0x1b, 0x6c},
        {0x80, 0x81, 0x92, 0x24, 0x49, 0x92, 0x24, 0x49},
    };
    unsigned char data[8 * 8 * 4] = {};
    UINT pitch = 8 * 4;
    if (block_bytes) {
        pitch = 2 * block_bytes;
        for (UINT block = 0; block < 4; ++block) {
            unsigned char *at = data + block * block_bytes;
            if (block_bytes == 16) std::memcpy(at, alpha[block], 8);
            std::memcpy(at + block_bytes - 8, colour[block], 8);
        }
    } else {
        for (UINT y = 0; y < 8; ++y)
            for (UINT x = 0; x < 8; ++x) {
                const UINT value = rgba(10 + x * 33, 20 + y * 31, 40 + ((x ^ y) & 7) * 29);
                std::memcpy(data + y * pitch + x * 4, &value, 4);
            }
    }
    const D3D11_TEXTURE2D_DESC desc = {8, 8, 1, 1, format, {1, 0}, D3D11_USAGE_DEFAULT,
        D3D11_BIND_SHADER_RESOURCE, 0, 0};
    const D3D11_SUBRESOURCE_DATA initial = {data, pitch, 0};
    ID3D11Texture2D *resource = nullptr;
    check(device->CreateTexture2D(&desc, &initial, &resource), "CreateVertexTexture");
    ID3D11ShaderResourceView *view = nullptr;
    check(device->CreateShaderResourceView(resource, nullptr, &view), "CreateVertexView");
    resource->Release();
    return view;
}

static const struct { DXGI_FORMAT format; const char *name; UINT block_bytes; } vertex_formats[] = {
    {DXGI_FORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM (control)", 0},
    {DXGI_FORMAT_BC1_UNORM, "BC1_UNORM", 8},
    {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 8},
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 16},
};
static const char *const vertex_reads[3] = {"Load", "point SampleLevel", "linear SampleLevel"};

// On one adapter, for each format and read: the vertex shader's picture, then
// the pixel shader's.
static std::vector<std::vector<UINT>> vertex_bc_pictures(probe_adapter adapter)
{
    Canvas canvas;
    ID3D11Buffer *unused;
    open_scene(adapter, canvas, unused);
    float quads[64 * 6][4];
    static const float corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}};
    for (UINT quad = 0; quad < 64; ++quad)
        for (UINT v = 0; v < 6; ++v) {
            float *at = quads[quad * 6 + v];
            at[0] = -1.0f + (quad % 8 + corner[v][0]) / 4.0f;
            at[1] = 1.0f - (quad / 8 + corner[v][1]) / 4.0f;
            at[2] = static_cast<float>(quad % 8);
            at[3] = static_cast<float>(quad / 8);
        }
    const D3D11_BUFFER_DESC buffer_desc = {sizeof(quads), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA buffer_data = {quads, 0, 0};
    ID3D11Buffer *vertices = nullptr;
    check(device->CreateBuffer(&buffer_desc, &buffer_data, &vertices), "CreateGrid");
    const char *const vs_names[4] = {"vs_load", "vs_point", "vs_linear", "vs_where"};
    const char *const ps_names[4] = {"ps_load", "ps_point", "ps_linear", "ps_colour"};
    ID3D11VertexShader *vs[4] = {};
    ID3D11PixelShader *ps[4] = {};
    ID3D11InputLayout *layout = nullptr;
    for (UINT i = 0; i < 8; ++i) {
        const bool vertex = i < 4;
        const char *name = vertex ? vs_names[i] : ps_names[i - 4];
        ID3DBlob *code = nullptr;
        check(D3DCompile(vertex_bc_shader, sizeof(vertex_bc_shader) - 1, nullptr, nullptr,
            nullptr, name, vertex ? "vs_4_0" : "ps_4_0", 0, 0, &code, nullptr), name);
        if (vertex)
            check(device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, &vs[i]), name);
        else
            check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(),
                nullptr, &ps[i - 4]), name);
        if (!i) {
            const D3D11_INPUT_ELEMENT_DESC elements[] = {
                {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
                {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
            };
            check(device->CreateInputLayout(elements, 2, code->GetBufferPointer(),
                code->GetBufferSize(), &layout), "CreateGridLayout");
        }
        code->Release();
    }
    const UINT stride = 16, offset = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    ID3D11SamplerState *points = sampler(D3D11_FILTER_MIN_MAG_MIP_POINT,
        D3D11_TEXTURE_ADDRESS_CLAMP);
    ID3D11SamplerState *linear = sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR,
        D3D11_TEXTURE_ADDRESS_CLAMP);
    std::vector<std::vector<UINT>> pictures;
    for (const auto &format : vertex_formats) {
        ID3D11ShaderResourceView *view = vertex_bc_texture(format.format, format.block_bytes);
        for (UINT read = 0; read < 3; ++read)
            for (UINT stage = 0; stage < 2; ++stage) { // 0: the vertex shader reads
                ID3D11SamplerState *state = read == 2 ? linear : points;
                ID3D11ShaderResourceView *none = nullptr;
                context->VSSetShaderResources(0, 1, stage ? &none : &view);
                context->PSSetShaderResources(0, 1, stage ? &view : &none);
                context->VSSetSamplers(0, 1, &state);
                context->PSSetSamplers(0, 1, &state);
                context->VSSetShader(stage ? vs[3] : vs[read], nullptr, 0);
                context->PSSetShader(stage ? ps[read] : ps[3], nullptr, 0);
                const float magenta[4] = {1, 0, 1, 1};
                context->ClearRenderTargetView(canvas.view, magenta);
                context->OMSetRenderTargets(1, &canvas.view, nullptr);
                const D3D11_VIEWPORT port = {0, 0, static_cast<float>(EXTENT),
                    static_cast<float>(EXTENT), 0, 1};
                context->RSSetViewports(1, &port);
                context->Draw(64 * 6, 0);
                context->CopyResource(canvas.staging, canvas.target);
                D3D11_MAPPED_SUBRESOURCE mapped = {};
                check(context->Map(canvas.staging, 0, D3D11_MAP_READ, 0, &mapped), "MapGrid");
                std::vector<UINT> out(EXTENT * EXTENT);
                for (UINT y = 0; y < EXTENT; ++y)
                    std::memcpy(&out[y * EXTENT], static_cast<const char *>(mapped.pData) +
                        y * mapped.RowPitch, EXTENT * 4);
                context->Unmap(canvas.staging, 0);
                pictures.push_back(out);
            }
        view->Release();
    }
    expect(device->GetDeviceRemovedReason() == S_OK,
        adapter != PROBE_OURS ? "WARP's device is not removed" : "the vGPU's device is not removed");
    check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
    return pictures;
}

// --bc-values (card #327): all 64 texels of each --vertex-bc texture as a pixel
// shader's Load gives them, on the vGPU and on WARP, to be compared with the
// D3D11.3 spec's reference decode. Each is drawn into an RGBA8 target and into
// an RGBA8 sRGB one, which puts an sRGB view's linear result back into sRGB
// space. A value is printed as the target's bytes, alpha first (AABBGGRR).
static void bc_values_on(probe_adapter adapter)
{
    const char *const who = adapter != PROBE_OURS ? "warp" : "vgpu";
    Canvas canvas;
    ID3D11Buffer *unused;
    open_scene(adapter, canvas, unused);
    float quads[64 * 6][4];
    static const float corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}};
    for (UINT quad = 0; quad < 64; ++quad)
        for (UINT v = 0; v < 6; ++v) {
            float *at = quads[quad * 6 + v];
            at[0] = -1.0f + (quad % 8 + corner[v][0]) / 4.0f;
            at[1] = 1.0f - (quad / 8 + corner[v][1]) / 4.0f;
            at[2] = static_cast<float>(quad % 8);
            at[3] = static_cast<float>(quad / 8);
        }
    const D3D11_BUFFER_DESC buffer_desc = {sizeof(quads), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA buffer_data = {quads, 0, 0};
    ID3D11Buffer *vertices = nullptr;
    check(device->CreateBuffer(&buffer_desc, &buffer_data, &vertices), "CreateGrid");
    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    check(D3DCompile(vertex_bc_shader, sizeof(vertex_bc_shader) - 1, nullptr, nullptr,
        nullptr, "vs_where", "vs_4_0", 0, 0, &vs_code, nullptr), "vs_where");
    check(D3DCompile(vertex_bc_shader, sizeof(vertex_bc_shader) - 1, nullptr, nullptr,
        nullptr, "ps_load", "ps_4_0", 0, 0, &ps_code, nullptr), "ps_load");
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
        nullptr, &vs), "vs_where");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
        nullptr, &ps), "ps_load");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11InputLayout *layout = nullptr;
    check(device->CreateInputLayout(elements, 2, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateGridLayout");
    vs_code->Release();
    ps_code->Release();
    const UINT stride = 16, offset = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->VSSetShader(vs, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    const struct { DXGI_FORMAT format; const char *name; } targets[2] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, "unorm"}, {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, "srgb"}};
    for (const auto &target : targets) {
        D3D11_TEXTURE2D_DESC desc = {EXTENT, EXTENT, 1, 1, target.format, {1, 0},
            D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        ID3D11Texture2D *image = nullptr, *staging = nullptr;
        ID3D11RenderTargetView *output = nullptr;
        HRESULT made = device->CreateTexture2D(&desc, nullptr, &image);
        if (SUCCEEDED(made)) made = device->CreateRenderTargetView(image, nullptr, &output);
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(made)) made = device->CreateTexture2D(&desc, nullptr, &staging);
        if (FAILED(made)) {
            std::printf("bcv %s %s target: not made 0x%08lx\n", who, target.name,
                static_cast<unsigned long>(made));
            ++failures;
            if (output) output->Release();
            if (image) image->Release();
            continue;
        }
        for (const auto &format : vertex_formats) {
            ID3D11ShaderResourceView *view = vertex_bc_texture(format.format, format.block_bytes);
            context->PSSetShaderResources(0, 1, &view);
            const float magenta[4] = {1, 0, 1, 1};
            context->ClearRenderTargetView(output, magenta);
            context->OMSetRenderTargets(1, &output, nullptr);
            const D3D11_VIEWPORT port = {0, 0, static_cast<float>(EXTENT),
                static_cast<float>(EXTENT), 0, 1};
            context->RSSetViewports(1, &port);
            context->Draw(64 * 6, 0);
            context->CopyResource(staging, image);
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            check(context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped), "MapValues");
            const UINT cell = EXTENT / 8;
            UINT uneven = 0;
            for (UINT y = 0; y < 8; ++y) {
                std::printf("bcv %s %s %s row %u:", who, format.name, target.name, y);
                for (UINT x = 0; x < 8; ++x) {
                    UINT value = 0;
                    for (UINT py = 0; py < cell; ++py)
                        for (UINT px = 0; px < cell; ++px) {
                            UINT here;
                            std::memcpy(&here, static_cast<const char *>(mapped.pData) +
                                (y * cell + py) * mapped.RowPitch + (x * cell + px) * 4, 4);
                            if (!py && !px) value = here;
                            else uneven += here != value;
                        }
                    std::printf(" %08x", value);
                }
                std::printf("\n");
            }
            std::printf("bcv %s %s %s: %u pixels differ within their texel's square\n",
                who, format.name, target.name, uneven);
            failures += uneven != 0;
            context->Unmap(staging, 0);
            ID3D11ShaderResourceView *none = nullptr;
            context->PSSetShaderResources(0, 1, &none);
            view->Release();
        }
        context->OMSetRenderTargets(0, nullptr, nullptr);
        staging->Release();
        output->Release();
        image->Release();
    }
    expect(device->GetDeviceRemovedReason() == S_OK,
        adapter != PROBE_OURS ? "WARP's device is not removed" : "the vGPU's device is not removed");
    check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
}

static int bc_values()
{
    bc_values_on(PROBE_OURS);
    bc_values_on(PROBE_WARP);
    std::printf("bc-values: done\n");
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

// --bc3-alpha (card #347): the fourth BC3 block of --bc-values, whose sixteen
// alphas the reference decodes to 128.2/255, read by a pixel shader's Load and
// magnified in the shader (ps_window) into an RGBA8 target, on the vGPU and on
// WARP. One step of the green byte is about 0.001/255 of the loaded alpha, where
// the plain RGBA8 target of --bc-values resolves 1/255. The control is an RGBA8
// texture whose alphas run 126 to 129 along each row.
static void bc3_alpha_on(probe_adapter adapter)
{
    const char *const who = adapter != PROBE_OURS ? "warp" : "vgpu";
    Canvas canvas;
    ID3D11Buffer *unused;
    open_scene(adapter, canvas, unused);
    float quads[64 * 6][4];
    static const float corner[6][2] = {{0, 0}, {1, 0}, {0, 1}, {0, 1}, {1, 0}, {1, 1}};
    for (UINT quad = 0; quad < 64; ++quad)
        for (UINT v = 0; v < 6; ++v) {
            float *at = quads[quad * 6 + v];
            at[0] = -1.0f + (quad % 8 + corner[v][0]) / 4.0f;
            at[1] = 1.0f - (quad / 8 + corner[v][1]) / 4.0f;
            at[2] = static_cast<float>(quad % 8);
            at[3] = static_cast<float>(quad / 8);
        }
    const D3D11_BUFFER_DESC buffer_desc = {sizeof(quads), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA buffer_data = {quads, 0, 0};
    ID3D11Buffer *vertices = nullptr;
    check(device->CreateBuffer(&buffer_desc, &buffer_data, &vertices), "CreateGrid");
    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    check(D3DCompile(vertex_bc_shader, sizeof(vertex_bc_shader) - 1, nullptr, nullptr,
        nullptr, "vs_where", "vs_4_0", 0, 0, &vs_code, nullptr), "vs_where");
    check(D3DCompile(vertex_bc_shader, sizeof(vertex_bc_shader) - 1, nullptr, nullptr,
        nullptr, "ps_window", "ps_4_0", 0, 0, &ps_code, nullptr), "ps_window");
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(),
        nullptr, &vs), "vs_where");
    check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(),
        nullptr, &ps), "ps_window");
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ID3D11InputLayout *layout = nullptr;
    check(device->CreateInputLayout(elements, 2, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateGridLayout");
    vs_code->Release();
    ps_code->Release();
    const UINT stride = 16, offset = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->VSSetShader(vs, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    for (int bc3 = 0; bc3 < 2; ++bc3) {
        ID3D11ShaderResourceView *view = nullptr;
        if (bc3) {
            view = vertex_bc_texture(DXGI_FORMAT_BC3_UNORM, 16);
        } else {
            UINT texels[64];
            for (UINT i = 0; i < 64; ++i)
                texels[i] = (126u + i % 4u) << 24;
            const D3D11_TEXTURE2D_DESC desc = {8, 8, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
                {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
            const D3D11_SUBRESOURCE_DATA initial = {texels, 32, 0};
            ID3D11Texture2D *resource = nullptr;
            check(device->CreateTexture2D(&desc, &initial, &resource), "CreateControl");
            check(device->CreateShaderResourceView(resource, nullptr, &view), "ControlView");
            resource->Release();
        }
        const char *const name = bc3 ? "BC3_UNORM" : "RGBA8-control";
        context->PSSetShaderResources(0, 1, &view);
        const float magenta[4] = {1, 0, 1, 1};
        context->ClearRenderTargetView(canvas.view, magenta);
        context->OMSetRenderTargets(1, &canvas.view, nullptr);
        const D3D11_VIEWPORT port = {0, 0, static_cast<float>(EXTENT),
            static_cast<float>(EXTENT), 0, 1};
        context->RSSetViewports(1, &port);
        context->Draw(64 * 6, 0);
        context->CopyResource(canvas.staging, canvas.target);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        check(context->Map(canvas.staging, 0, D3D11_MAP_READ, 0, &mapped), "MapWindow");
        const UINT cell = EXTENT / 8;
        UINT uneven = 0;
        for (UINT y = 0; y < 8; ++y) {
            std::printf("bc3a %s %s row %u:", who, name, y);
            for (UINT x = 0; x < 8; ++x) {
                UINT value = 0;
                for (UINT py = 0; py < cell; ++py)
                    for (UINT px = 0; px < cell; ++px) {
                        UINT here;
                        std::memcpy(&here, static_cast<const char *>(mapped.pData) +
                            (y * cell + py) * mapped.RowPitch + (x * cell + px) * 4, 4);
                        if (!py && !px) value = here;
                        else uneven += here != value;
                    }
                std::printf(" %08x", value);
            }
            std::printf("\n");
        }
        std::printf("bc3a %s %s: %u pixels differ within their texel's square\n", who, name,
            uneven);
        failures += uneven != 0;
        context->Unmap(canvas.staging, 0);
        ID3D11ShaderResourceView *none = nullptr;
        context->PSSetShaderResources(0, 1, &none);
        view->Release();
    }
    expect(device->GetDeviceRemovedReason() == S_OK,
        adapter != PROBE_OURS ? "WARP's device is not removed" : "the vGPU's device is not removed");
    check(probe_d3d11_drain(device, context, 5000), "device drain");
    context->ClearState();
    context->Release();
    device->Release();
    device = nullptr;
}

static int bc3_alpha()
{
    bc3_alpha_on(PROBE_OURS);
    bc3_alpha_on(PROBE_WARP);
    std::printf("bc3-alpha: done\n");
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

// The largest difference of any channel, and the pixels with one above `limit`.
static unsigned apart(const std::vector<UINT> &a, const std::vector<UINT> &b, unsigned limit,
    UINT &above)
{
    unsigned largest = 0;
    above = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned worst = 0;
        for (UINT shift = 0; shift < 32; shift += 8) {
            const unsigned d = std::abs(static_cast<int>((a[i] >> shift) & 255) -
                static_cast<int>((b[i] >> shift) & 255));
            if (d > worst) worst = d;
        }
        if (worst > largest) largest = worst;
        above += worst > limit;
    }
    return largest;
}

static int vertex_bc()
{
    const auto ours = vertex_bc_pictures(PROBE_OURS);
    const auto theirs = vertex_bc_pictures(PROBE_WARP);
    size_t at = 0;
    for (const auto &format : vertex_formats)
        for (UINT read = 0; read < 3; ++read, at += 2) {
            const std::vector<UINT> &vertex = ours[at];
            UINT cleared = 0;
            std::vector<UINT> distinct;
            for (UINT value : theirs[at]) {
                bool seen = false;
                for (UINT other : distinct) seen |= other == value;
                if (!seen) distinct.push_back(value);
            }
            for (UINT value : vertex) cleared += value == 0xffff00ffu;
            // Filter weights are not exact: 2 for the blend, 1 otherwise.
            const unsigned limit = read == 2 ? 2 : 1;
            UINT own_above = 0, warp_above = 0, pixel_above = 0;
            const unsigned own = apart(vertex, ours[at + 1], 0, own_above);
            const unsigned warp = apart(vertex, theirs[at], limit, warp_above);
            const unsigned pixel = apart(ours[at + 1], theirs[at + 1], limit, pixel_above);
            std::printf("vertex-bc %s, %s: clear pixels %u, WARP's distinct colours %zu; "
                "vGPU vertex read from its pixel read %u (%u differ); from WARP's vertex read %u "
                "(%u above %u); the pixel read from WARP's %u (%u above %u)\n", format.name,
                vertex_reads[read], cleared, distinct.size(), own, own_above, warp, warp_above,
                limit, pixel, pixel_above, limit);
            expect(!cleared && distinct.size() > 4 && own <= 1 && !warp_above,
                "drawn, the vertex read as the pixel read, and as WARP");
        }
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}

// Record runtime announcements separately from the functional shader cases.
static int format_support(probe_adapter adapter, D3D_FEATURE_LEVEL level)
{
    ID3D11Device *query = nullptr;
    ID3D11DeviceContext *query_context = nullptr;
    const HRESULT created = probe_d3d11_create(adapter, 0, &level, 1, &query, &query_context);
    const auto selected = query ? query->GetFeatureLevel() : D3D_FEATURE_LEVEL{};
    std::printf("format-query: requested=%04x selected=%04x warp=%u hr=%08lx adapter=%s\n",
        static_cast<unsigned>(level), static_cast<unsigned>(selected),
        static_cast<unsigned>(adapter == PROBE_WARP), static_cast<unsigned long>(created),
        adapter == PROBE_WARP ? "warp" : adapter == PROBE_BASIC_RENDER ? "basic-render" : "vgpu");
    if (FAILED(created)) return 3;
    query_context->Release();
    if (selected != level) {
        query->Release();
        return 2;
    }

    D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};
    HRESULT hr = query->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options));
    std::printf("options: hr=%08lx forced-one=%d uav-only-forced=%d logic-op=%d extended-sharing=%d\n",
        static_cast<unsigned long>(hr), options.MultisampleRTVWithForcedSampleCountOne,
        options.UAVOnlyRenderingForcedSampleCount, options.OutputMergerLogicOp,
        options.ExtendedResourceSharing);
    D3D11_FEATURE_DATA_D3D11_OPTIONS1 options1 = {};
    hr = query->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS1, &options1, sizeof(options1));
    std::printf("options1: hr=%08lx tiled=%u\n",
        static_cast<unsigned long>(hr), static_cast<unsigned>(options1.TiledResourcesTier));

    std::puts("format,flags_hr,flags,support2_hr,support2");
    // All format IDs appearing in the three Microsoft 10_0 through 11_0 tables.
    // Reserved enum holes remain in the output as explicit query controls.
    for (unsigned id = 0; id <= 132; ++id) {
        const auto format = static_cast<DXGI_FORMAT>(id);
        UINT flags = 0;
        const HRESULT flags_hr = query->CheckFormatSupport(format, &flags);
        D3D11_FEATURE_DATA_FORMAT_SUPPORT2 extra = {format, 0};
        const HRESULT extra_hr = query->CheckFeatureSupport(
            D3D11_FEATURE_FORMAT_SUPPORT2, &extra, sizeof(extra));
        std::printf("%u,%08lx,%08x,%08lx,%08x\n", id,
            static_cast<unsigned long>(flags_hr), flags,
            static_cast<unsigned long>(extra_hr), extra.OutFormatSupport2);
    }
    const HRESULT removed = query->GetDeviceRemovedReason();
    query->Release();
    std::printf("format-query: complete device-status=%08lx\n",
        static_cast<unsigned long>(removed));
    return FAILED(removed) ? 4 : 0;
}

enum class SamplerMode {
    defaults,
    mirror_once,
    unbound_texture,
    unbound_buffer,
    border,
    border_compare,
    border_dump,
    bc_dump,
    vertex_bc,
    bc_values,
    bc3_alpha,
    empty_slots,
    empty_rest,
    array_size,
    formats_10_0,
    formats_10_1,
    formats_11_0,
    dropped_draw,
};

struct SamplerArgs {
    SamplerMode mode = SamplerMode::defaults;
    bool allows_reference = true;
    bool warp_alias = false;
};

static int parse_sampler_arg(int, char *const argv[], void *data)
{
    auto &args = *static_cast<SamplerArgs *>(data);
    if (!args.warp_alias && !std::strcmp(argv[0], "--warp")) {
        args.warp_alias = true;
        return 1;
    }
    if (args.mode != SamplerMode::defaults) return 0;
    static const struct {
        const char *flag;
        SamplerMode mode;
        bool allows_reference;
    } modes[] = {
        {"--mirror-once", SamplerMode::mirror_once, true},
        {"--unbound-texture", SamplerMode::unbound_texture, true},
        {"--unbound-buffer", SamplerMode::unbound_buffer, true},
        {"--border", SamplerMode::border, true},
        {"--border-compare", SamplerMode::border_compare, false},
        {"--border-dump", SamplerMode::border_dump, false},
        {"--bc-dump", SamplerMode::bc_dump, false},
        {"--vertex-bc", SamplerMode::vertex_bc, false},
        {"--bc-values", SamplerMode::bc_values, false},
        {"--bc3-alpha", SamplerMode::bc3_alpha, false},
        {"--empty-slots", SamplerMode::empty_slots, true},
        {"--empty-rest", SamplerMode::empty_rest, true},
        {"--array-size", SamplerMode::array_size, true},
        {"--formats-10-0", SamplerMode::formats_10_0, true},
        {"--formats-10-1", SamplerMode::formats_10_1, true},
        {"--formats-11-0", SamplerMode::formats_11_0, true},
        {"--dropped-draw", SamplerMode::dropped_draw, false},
    };
    for (const auto &mode : modes) {
        if (!std::strcmp(argv[0], mode.flag)) {
            args.mode = mode.mode;
            args.allows_reference = mode.allows_reference;
            return 1;
        }
    }
    return 0;
}

static int run_sampler(probe_adapter adapter, SamplerMode mode)
{
    switch (mode) {
    case SamplerMode::formats_10_0: return format_support(adapter, D3D_FEATURE_LEVEL_10_0);
    case SamplerMode::formats_10_1: return format_support(adapter, D3D_FEATURE_LEVEL_10_1);
    case SamplerMode::formats_11_0: return format_support(adapter, D3D_FEATURE_LEVEL_11_0);
    case SamplerMode::border_compare: return compare_borders(false);
    case SamplerMode::border_dump: return compare_borders(true);
    case SamplerMode::bc_dump: return bc_dump();
    case SamplerMode::vertex_bc: return vertex_bc();
    case SamplerMode::bc_values: return bc_values();
    case SamplerMode::bc3_alpha: return bc3_alpha();
    case SamplerMode::empty_slots: return empty_slots(adapter);
    case SamplerMode::empty_rest: return empty_rest(adapter);
    case SamplerMode::array_size: return array_size(adapter);
    default: break;
    }

    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    check(probe_d3d11_create(adapter, 0, &level, 1, &device, &context), "device creation");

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
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    check(device->CreateInputLayout(elements, 2, vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), &layout), "CreateInputLayout");
    D3D11_BUFFER_DESC vertex_desc = {96, D3D11_USAGE_DYNAMIC, D3D11_BIND_VERTEX_BUFFER,
        D3D11_CPU_ACCESS_WRITE, 0, 0};
    ID3D11Buffer *vertices;
    check(device->CreateBuffer(&vertex_desc, nullptr, &vertices), "CreateVertices");

    Canvas canvas;
    D3D11_TEXTURE2D_DESC desc = {EXTENT, EXTENT, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(device->CreateTexture2D(&desc, nullptr, &canvas.target), "CreateTarget");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device->CreateTexture2D(&desc, nullptr, &canvas.staging), "CreateStaging");
    check(device->CreateRenderTargetView(canvas.target, nullptr, &canvas.view), "CreateRTV");
    D3D11_RASTERIZER_DESC raster_desc = {D3D11_FILL_SOLID, D3D11_CULL_NONE, FALSE, 0, 0, 0, TRUE,
        FALSE, FALSE, FALSE};
    ID3D11RasterizerState *raster;
    check(device->CreateRasterizerState(&raster_desc, &raster), "CreateRasterizerState");

    const UINT stride = 16, offset = 0;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    context->RSSetState(raster);

    ID3D11SamplerState *explicit_default =
        sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
    ID3D11SamplerState *point_wrap =
        sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_WRAP);
    ID3D11ShaderResourceView *colors = texture(TEXELS, 1, false);

    if (mode == SamplerMode::unbound_texture) {
        ID3D11SamplerState *linear =
            sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP);
        const auto bound = draw(canvas, vertices, colors, linear, EXTENT, -0.5f, 1.5f);
        const auto empty = draw(canvas, vertices, nullptr, linear, EXTENT, -0.5f, 1.5f);
        const auto again = draw(canvas, vertices, colors, linear, EXTENT, -0.5f, 1.5f);
        UINT wrong = 0;
        for (UINT value : empty) wrong += value != 0;
        std::printf("unbound picture=%016llx wrong=%u of %u first=%08x\n", hash(empty), wrong,
            EXTENT * EXTENT, empty[0]);
        expect(wrong == 0, "an empty texture slot reads zero in every channel");
        expect(bound != empty && again == bound, "the bound texture draws before and after");
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is still present");
        std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
        return failures ? 1 : 0;
    }

    if (mode == SamplerMode::unbound_buffer) {
        ID3DBlob *code = nullptr;
        check(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps_buffer",
            "ps_4_0", 0, 0, &code, nullptr), "CompileBufferPS");
        ID3D11PixelShader *buffer_ps;
        check(device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
            &buffer_ps), "CreateBufferPS");
        const float elements_data[4][4] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 0, 1}};
        D3D11_BUFFER_DESC buffer_desc = {sizeof(elements_data), D3D11_USAGE_DEFAULT,
            D3D11_BIND_SHADER_RESOURCE, 0, 0, 0};
        const D3D11_SUBRESOURCE_DATA initial = {elements_data, 0, 0};
        ID3D11Buffer *buffer;
        check(device->CreateBuffer(&buffer_desc, &initial, &buffer), "CreateTypedBuffer");
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
        view_desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
        view_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view_desc.Buffer.NumElements = 4;
        ID3D11ShaderResourceView *values;
        check(device->CreateShaderResourceView(buffer, &view_desc, &values), "CreateBufferSRV");
        context->PSSetShader(buffer_ps, nullptr, 0);
        // draw() only sets t0, so t1 holds whatever is set here.
        auto with = [&](ID3D11ShaderResourceView *view) {
            context->PSSetShaderResources(1, 1, &view);
            return draw(canvas, vertices, nullptr, nullptr, EXTENT, 0.0f, 1.0f);
        };
        const auto full = with(values);
        const auto empty = with(nullptr);
        const auto refilled = with(values);
        UINT wrong = 0;
        for (UINT value : empty) wrong += value != 0;
        std::printf("unbound_buffer picture=%016llx wrong=%u of %u first=%08x bound_first=%08x\n",
            hash(empty), wrong, EXTENT * EXTENT, empty[0], full[0]);
        expect(wrong == 0, "an empty typed buffer slot reads zero in every channel");
        expect(full != empty && refilled == full && full[0] == rgba(255, 0, 0),
            "the bound buffer draws before and after");
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is still present");
        std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
        return failures ? 1 : 0;
    }

    if (mode == SamplerMode::border) {
        static const struct { float rgba[4]; UINT pixel; const char *name; } colours[] = {
            {{0, 0, 0, 0}, 0x00000000u, "transparent black"},
            {{0, 0, 0, 1}, 0xff000000u, "opaque black"},
            {{1, 1, 1, 1}, 0xffffffffu, "opaque white"},
            // The target stores R, G, B, A from the low byte.
            {{0.5f, 0.5f, 0.5f, 1}, 0xff808080u, "grey"},
            {{1, 0.25f, 0, 0.5f}, 0x800040ffu, "half-transparent orange"},
        };
        for (const auto &colour : colours) {
            ID3D11SamplerState *border = sampler(D3D11_FILTER_MIN_MAG_MIP_POINT,
                D3D11_TEXTURE_ADDRESS_BORDER, colour.rgba);
            const auto pixels = draw(canvas, vertices, colors, border, EXTENT, -0.5f, 1.5f);
            UINT wrong = 0, outside = 0;
            for (UINT y = 0; y < EXTENT; ++y)
                for (UINT x = 0; x < EXTENT; ++x) {
                    const float u = -0.5f + 2.0f * (x + 0.5f) / EXTENT;
                    const float v = -0.5f + 2.0f * (y + 0.5f) / EXTENT;
                    const bool out = u < 0 || u >= 1 || v < 0 || v >= 1;
                    const UINT want = out ? colour.pixel :
                        texel(static_cast<UINT>(u * TEXELS), static_cast<UINT>(v * TEXELS));
                    outside += out;
                    wrong += !close_to(pixels[y * EXTENT + x], want);
                }
            std::printf("border %s picture=%016llx wrong=%u of %u outside=%u first=%08x\n",
                colour.name, hash(pixels), wrong, EXTENT * EXTENT, outside, pixels[0]);
            expect(wrong == 0, colour.name);
            border->Release();
        }
        ID3D11ShaderResourceView *srgb =
            texture(TEXELS, 1, false, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB);
        for (const auto &colour : colours) {
            ID3D11SamplerState *border = sampler(D3D11_FILTER_MIN_MAG_MIP_POINT,
                D3D11_TEXTURE_ADDRESS_BORDER, colour.rgba);
            const auto pixels = draw(canvas, vertices, srgb, border, EXTENT, -0.5f, 1.5f);
            UINT wrong = 0, outside = 0;
            for (UINT y = 0; y < EXTENT; ++y)
                for (UINT x = 0; x < EXTENT; ++x) {
                    const float u = -0.5f + 2.0f * (x + 0.5f) / EXTENT;
                    const float v = -0.5f + 2.0f * (y + 0.5f) / EXTENT;
                    if (u >= 0 && u < 1 && v >= 0 && v < 1) continue;
                    ++outside;
                    wrong += !close_to(pixels[y * EXTENT + x], colour.pixel);
                }
            std::printf("srgb border %s picture=%016llx wrong=%u of %u inside_centre=%08x\n",
                colour.name, hash(pixels), wrong, outside, pixels[EXTENT * EXTENT / 2 + EXTENT / 2]);
            expect(wrong == 0, colour.name);
            border->Release();
        }
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is still present");
        std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
        return failures ? 1 : 0;
    }

    if (mode == SamplerMode::mirror_once) {
        ID3D11SamplerState *mirror_once =
            sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_MIRROR_ONCE);
        const auto pixels = draw(canvas, vertices, colors, mirror_once, EXTENT, -2.0f, 2.0f);
        // Pixel centres are 1/32 of a texel from every texel boundary or more.
        auto expected = [](UINT pixel) {
            float u = -2.0f + 4.0f * (pixel + 0.5f) / EXTENT;
            if (u < 0) u = -u;
            const UINT index = static_cast<UINT>(u * TEXELS);
            return index >= TEXELS ? TEXELS - 1 : index;
        };
        UINT wrong = 0;
        for (UINT y = 0; y < EXTENT; ++y)
            for (UINT x = 0; x < EXTENT; ++x)
                wrong += !close_to(pixels[y * EXTENT + x], texel(expected(x), expected(y)));
        std::printf("mirror_once picture=%016llx wrong=%u of %u\n", hash(pixels), wrong,
            EXTENT * EXTENT);
        expect(wrong == 0, "every pixel mirrors once about zero, then clamps to the edge");
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is still present");
        std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
        return failures ? 1 : 0;
    }

    if (mode == SamplerMode::dropped_draw) {
        ID3D11SamplerState *refused =
            sampler(D3D11_FILTER_ANISOTROPIC, D3D11_TEXTURE_ADDRESS_CLAMP, nullptr, 4, 1.0f);
        bool cleared_only = true;
        for (UINT i = 0; i < 5; ++i)
            for (UINT value : draw(canvas, vertices, colors, refused, EXTENT, -0.5f, 1.5f))
                cleared_only &= value == rgba(255, 0, 255);
        expect(cleared_only, "five refused draws leave the clear colour");
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is still present");
        std::printf("%s: %d check(s) failed pid=%lu\n", failures ? "FAIL" : "PASS", failures,
            GetCurrentProcessId());
        return failures ? 1 : 0;
    }

    // Magnified, with coordinates well outside 0..1 on every side. The first
    // draw is made before this device has ever set a sampler.
    const auto untouched = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f, false);
    const auto bound = draw(canvas, vertices, colors, explicit_default, EXTENT, -0.5f, 1.5f);
    const auto empty = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f);
    const auto other = draw(canvas, vertices, colors, point_wrap, EXTENT, -0.5f, 1.5f);
    const auto again = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f);
    context->ClearState();
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0, 1, &vertices, &stride, &offset);
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs, nullptr, 0);
    context->PSSetShader(ps, nullptr, 0);
    context->RSSetState(raster);
    const auto cleared = draw(canvas, vertices, colors, nullptr, EXTENT, -0.5f, 1.5f, false);
    std::printf("magnified bound=%016llx empty=%016llx point_wrap=%016llx empty_again=%016llx "
        "never_set=%016llx after_clear_state=%016llx\n",
        hash(bound), hash(empty), hash(other), hash(again), hash(untouched), hash(cleared));
    expect(untouched == bound, "slot never set draws the default picture");
    expect(cleared == bound, "slot reset by ClearState draws the default picture");
    expect(empty == bound, "empty slot draws the same picture as the default state bound");
    expect(again == bound, "slot emptied after another sampler draws the default picture");
    expect(other != bound, "the sampler state changes the picture (control)");
    const UINT last = EXTENT - 1, side = TEXELS - 1;
    expect(close_to(empty[0], texel(0, 0)) && close_to(empty[last], texel(side, 0)) &&
        close_to(empty[last * EXTENT], texel(0, side)) &&
        close_to(empty[last * EXTENT + last], texel(side, side)),
        "corners hold the edge texels (clamp)");
    UINT blended = 0;
    for (UINT value : empty) {
        bool exact = false;
        for (UINT i = 0; i < TEXELS * TEXELS; ++i)
            exact |= close_to(value, texel(i % TEXELS, i / TEXELS));
        blended += !exact;
    }
    std::printf("magnified pixels between texel colours: %u of %u\n", blended, EXTENT * EXTENT);
    expect(blended > 200, "pixels between texel centres are blends (linear)");

    // Eight texels per pixel: the default state must reach mip level 3.
    ID3D11ShaderResourceView *mips = texture(MIP_EXTENT, MIP_LEVELS, true);
    const auto mip_bound = draw(canvas, vertices, mips, explicit_default, 8, 0.0f, 1.0f);
    const auto mip_empty = draw(canvas, vertices, mips, nullptr, 8, 0.0f, 1.0f);
    std::printf("minified bound=%016llx empty=%016llx first=%08x expected=%08x\n",
        hash(mip_bound), hash(mip_empty), mip_empty[0], level_color(3));
    expect(mip_empty == mip_bound, "minified: empty slot matches the default state bound");
    bool level_three = true;
    for (UINT value : mip_empty) level_three &= close_to(value, level_color(3));
    expect(level_three, "minified: every pixel comes from mip level 3 (full level range)");

    const HRESULT removed = device->GetDeviceRemovedReason();
    std::printf("device_removed_reason=0x%08lx\n", static_cast<unsigned long>(removed));
    expect(removed == S_OK, "the device is still present");
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}


int main(int argc, char **argv)
{
    SamplerArgs args;
    probe_options options;
    if (!probe_parse(argc, argv, parse_sampler_arg, &args, &options) ||
        (args.warp_alias && options.adapter != PROBE_OURS) ||
        (!args.allows_reference && (args.warp_alias || options.adapter != PROBE_OURS))) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const auto adapter = args.warp_alias ? PROBE_WARP : options.adapter;
    try {
        const int code = run_sampler(adapter, args.mode);
        if (device) check(probe_d3d11_drain(device, context, 5000), "device drain");
        probe_result(stdout, "sampler", code == 0);
        return probe_finish(stdout, code);
    } catch (const ProbeError &error) {
        probe_result(stdout, error.operation, false);
        return probe_finish(stdout, 2);
    }
}
