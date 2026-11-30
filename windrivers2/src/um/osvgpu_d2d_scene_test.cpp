// SPDX-License-Identifier: MIT
// Direct2D, DirectWrite and a few plain Direct3D 11 scenes, each rendered on
// WARP and on the vGPU with the same calls, then compared pixel by pixel. WARP
// is the reference.
//
//   osvgpu-d2d-scene-test            all scenes
//   osvgpu-d2d-scene-test <name>     one scene
//   osvgpu-d2d-scene-test --warp     WARP against WARP (checks the test itself)
//   --dump <dir>                     write both images of each failing scene,
//                                    128x64 BGRA8, as <dir>\<scene>-{reference,actual}.bgra
//   --mirror                         replay every scene's draws on WARP (see below), print
//                                    each one and the context methods each side called
//
// Every draw that is watched (all scenes with --mirror, else the antialiased
// ones) also enters an account of depth and stencil for the Direct2D scenes,
// printed at the end: the states Direct2D created, how many draws had each
// bound, and how many had a depth view. The run fails if any had one.
//
// A scene fails when a call fails, when either device is removed, or when a
// pixel differs by more than TOLERANCE in any channel. "ink" is the number of
// reference pixels that differ from the clear colour; a scene with no ink proves
// nothing and fails.
//
// The antialiased Direct2D scenes need another reference, because Direct2D does
// not draw to WARP through Direct3D: the immediate context of a WARP device gets
// no Draw call from it, while the vGPU's gets ordinary triangle draws. The two
// images are two Direct2D renderings, not the same calls rendered twice, and
// their edge coverage differs by up to 36 of 255. So in those scenes each draw
// Direct2D makes on the vGPU is repeated alone on a WARP Direct3D device, from
// the same inputs and starting target (osvgpu_d3d11_draw_replay.hpp), and every
// pixel must then match within TOLERANCE: "replayed" draws, none "replay_failed".
// The replay trusts the buffers and textures as read back from the vGPU. Against
// Direct2D's own WARP image the result is still bounded: a pixel may differ only
// where that image has an edge, a neighbour differing from it by more than
// EDGE_STEP, and only up to the scene's edge limit.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <dwrite.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "osvgpu_test_adapter.hpp"
#include "osvgpu_d3d11_draw_replay.hpp"

using Microsoft::WRL::ComPtr;

static constexpr UINT WIDTH = 128, HEIGHT = 64;
static constexpr int TOLERANCE = 2, EDGE_STEP = 8, EDGE_LIMIT = 48;

struct stage {
    ID2D1DeviceContext *dc;
    ID2D1Factory1 *factory;
    IDWriteFactory *write;
    ID2D1SolidColorBrush *brush;
};

#define SCENE_CHECK(call) do { const HRESULT hr_ = (call); if (FAILED(hr_)) { \
    printf("  call failed line=%d hr=0x%08lx\n", __LINE__, \
        static_cast<unsigned long>(hr_)); return hr_; } } while (0)

static D2D1_COLOR_F color(float r, float g, float b, float a = 1.0f)
{
    D2D1_COLOR_F c = {r, g, b, a};
    return c;
}

static D2D1_RECT_F rect(float l, float t, float r, float b)
{
    D2D1_RECT_F out = {l, t, r, b};
    return out;
}

static void fill(const stage &s, D2D1_RECT_F area, D2D1_COLOR_F c)
{
    s.brush->SetColor(c);
    s.dc->FillRectangle(&area, s.brush);
}

// Translucent rectangles over each other: premultiplied source-over.
static HRESULT scene_source_over(const stage &s)
{
    s.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    fill(s, rect(4, 4, 90, 50), color(1, 0, 0, 0.5f));
    fill(s, rect(30, 14, 120, 60), color(0, 1, 0, 0.25f));
    fill(s, rect(50, 0, 70, 64), color(0, 0, 1, 0.75f));
    return S_OK;
}

static HRESULT primitive_blend(const stage &s, D2D1_PRIMITIVE_BLEND mode)
{
    s.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    fill(s, rect(4, 4, 90, 50), color(0.6f, 0.3f, 0.2f, 0.8f));
    s.dc->SetPrimitiveBlend(mode);
    fill(s, rect(30, 14, 120, 60), color(0.2f, 0.5f, 0.7f, 0.5f));
    s.dc->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    return S_OK;
}
static HRESULT scene_blend_copy(const stage &s) { return primitive_blend(s, D2D1_PRIMITIVE_BLEND_COPY); }
static HRESULT scene_blend_add(const stage &s) { return primitive_blend(s, D2D1_PRIMITIVE_BLEND_ADD); }
static HRESULT scene_blend_min(const stage &s) { return primitive_blend(s, D2D1_PRIMITIVE_BLEND_MIN); }

// Nested axis-aligned clips: Direct2D uses the scissor rectangle.
static HRESULT scene_clip(const stage &s)
{
    s.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    const D2D1_RECT_F outer = rect(10, 6, 100, 56), inner = rect(40, 20, 120, 40);
    s.dc->PushAxisAlignedClip(&outer, D2D1_ANTIALIAS_MODE_ALIASED);
    fill(s, rect(0, 0, 128, 64), color(0.8f, 0.7f, 0.1f));
    s.dc->PushAxisAlignedClip(&inner, D2D1_ANTIALIAS_MODE_ALIASED);
    fill(s, rect(0, 0, 128, 64), color(0.1f, 0.2f, 0.9f, 0.5f));
    s.dc->PopAxisAlignedClip();
    s.dc->PopAxisAlignedClip();
    fill(s, rect(112, 50, 126, 62), color(1, 1, 1));
    return S_OK;
}

// Antialiased geometry, filled and stroked.
static HRESULT scene_geometry(const stage &s)
{
    s.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    D2D1_ELLIPSE ellipse = {{40.3f, 31.7f}, 30.5f, 22.25f};
    s.brush->SetColor(color(0.9f, 0.4f, 0.1f, 0.9f));
    s.dc->FillEllipse(&ellipse, s.brush);
    D2D1_ROUNDED_RECT round = {rect(56.5f, 8.5f, 118.5f, 52.5f), 9, 9};
    s.brush->SetColor(color(0.1f, 0.6f, 0.9f, 0.6f));
    s.dc->FillRoundedRectangle(&round, s.brush);
    s.brush->SetColor(color(1, 1, 1));
    s.dc->DrawRoundedRectangle(&round, s.brush, 2.0f, nullptr);
    D2D1_POINT_2F from = {3.5f, 60.0f}, to = {124.0f, 3.0f};
    s.dc->DrawLine(from, to, s.brush, 1.5f, nullptr);
    return S_OK;
}

// A tessellated path: a concave polygon with curves.
static HRESULT scene_path(const stage &s)
{
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    SCENE_CHECK(static_cast<ID2D1Factory *>(s.factory)->CreatePathGeometry(&path));
    SCENE_CHECK(path->Open(&sink));
    D2D1_POINT_2F start = {10, 50}, points[] = {{40, 6}, {62, 40}, {90, 4}, {118, 56}};
    sink->BeginFigure(start, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLines(points, ARRAYSIZE(points));
    D2D1_BEZIER_SEGMENT curve = {{90, 66}, {50, 30}, {10, 50}};
    sink->AddBezier(&curve);
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    SCENE_CHECK(sink->Close());
    s.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    s.brush->SetColor(color(0.3f, 0.9f, 0.5f, 0.85f));
    s.dc->FillGeometry(path.Get(), s.brush, nullptr);
    return S_OK;
}

static HRESULT make_pattern(const stage &s, DXGI_FORMAT format, ID2D1Bitmap1 **bitmap)
{
    BYTE pixels[16 * 16 * 4];
    const bool alpha_only = format == DXGI_FORMAT_A8_UNORM;
    for (UINT y = 0; y < 16; ++y)
        for (UINT x = 0; x < 16; ++x) {
            const BYTE a = alpha_only ? static_cast<BYTE>(((x * 17) ^ (y * 29)) & 255)
                                      : static_cast<BYTE>(((x + y) & 1) ? 255 : 160);
            if (alpha_only) {
                pixels[y * 16 + x] = a;
            } else {
                BYTE *p = &pixels[(y * 16 + x) * 4];
                p[0] = static_cast<BYTE>((x * 16) * a / 255);
                p[1] = static_cast<BYTE>((y * 16) * a / 255);
                p[2] = static_cast<BYTE>(((x ^ y) * 16) * a / 255);
                p[3] = a;
            }
        }
    D2D1_SIZE_U size = {16, 16};
    D2D1_BITMAP_PROPERTIES1 properties = {};
    properties.pixelFormat.format = format;
    properties.pixelFormat.alphaMode = D2D1_ALPHA_MODE_PREMULTIPLIED;
    properties.dpiX = properties.dpiY = 96;
    SCENE_CHECK(s.dc->CreateBitmap(size, pixels, alpha_only ? 16 : 64, &properties, bitmap));
    return S_OK;
}

static HRESULT bitmap_scene(const stage &s, D2D1_INTERPOLATION_MODE mode,
    D2D1_ANTIALIAS_MODE edges = D2D1_ANTIALIAS_MODE_ALIASED)
{
    ComPtr<ID2D1Bitmap1> pattern;
    SCENE_CHECK(make_pattern(s, DXGI_FORMAT_B8G8R8A8_UNORM, &pattern));
    s.dc->SetAntialiasMode(edges);
    // The offsets keep every pixel centre off a texel boundary, where nearest
    // sampling may pick either neighbour.
    const D2D1_RECT_F large = rect(3.1f, 3.1f, 61.1f, 61.1f), small = rect(70.1f, 10.1f, 86.1f, 26.1f),
        moved = rect(92.35f, 30.35f, 124.35f, 62.35f);
    s.dc->DrawBitmap(pattern.Get(), &large, 1.0f, mode, nullptr, nullptr);
    s.dc->DrawBitmap(pattern.Get(), &small, 1.0f, mode, nullptr, nullptr);
    s.dc->DrawBitmap(pattern.Get(), &moved, 0.6f, mode, nullptr, nullptr);
    return S_OK;
}
static HRESULT scene_bitmap_nearest(const stage &s)
{ return bitmap_scene(s, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR); }
static HRESULT scene_bitmap_linear(const stage &s)
{ return bitmap_scene(s, D2D1_INTERPOLATION_MODE_LINEAR); }
// The same with antialiased bitmap edges.
static HRESULT scene_bitmap_edges(const stage &s)
{ return bitmap_scene(s, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE); }

// A bitmap brush that repeats and mirrors.
static HRESULT scene_bitmap_brush(const stage &s)
{
    ComPtr<ID2D1Bitmap1> pattern;
    ComPtr<ID2D1BitmapBrush> tiled;
    SCENE_CHECK(make_pattern(s, DXGI_FORMAT_B8G8R8A8_UNORM, &pattern));
    D2D1_BITMAP_BRUSH_PROPERTIES how = {D2D1_EXTEND_MODE_WRAP, D2D1_EXTEND_MODE_MIRROR,
        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR};
    SCENE_CHECK(static_cast<ID2D1RenderTarget *>(s.dc)->CreateBitmapBrush(pattern.Get(), &how, nullptr, &tiled));
    D2D1_MATRIX_3X2_F scale = D2D1::Matrix3x2F::Scale(1.5f, 1.25f);
    tiled->SetTransform(&scale);
    const D2D1_RECT_F area = rect(4, 4, 124, 60);
    s.dc->FillRectangle(&area, tiled.Get());
    return S_OK;
}

// An A8 mask filled with a brush, sampled with linear filtering.
static HRESULT scene_a8_mask(const stage &s)
{
    ComPtr<ID2D1Bitmap1> mask;
    SCENE_CHECK(make_pattern(s, DXGI_FORMAT_A8_UNORM, &mask));
    s.dc->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
    s.brush->SetColor(color(0.2f, 0.9f, 0.3f));
    const D2D1_RECT_F large = rect(3, 3, 61, 61), same = rect(80, 20, 96, 36);
    s.dc->FillOpacityMask(mask.Get(), s.brush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &large, nullptr);
    s.dc->FillOpacityMask(mask.Get(), s.brush, D2D1_OPACITY_MASK_CONTENT_GRAPHICS, &same, nullptr);
    return S_OK;
}

static HRESULT scene_gradients(const stage &s)
{
    const D2D1_GRADIENT_STOP stops[] = {
        {0.0f, color(1, 0, 0)}, {0.5f, color(0, 1, 0, 0.5f)}, {1.0f, color(0, 0, 1)}};
    ComPtr<ID2D1GradientStopCollection> collection;
    ComPtr<ID2D1LinearGradientBrush> linear;
    ComPtr<ID2D1RadialGradientBrush> radial;
    SCENE_CHECK(static_cast<ID2D1RenderTarget *>(s.dc)->CreateGradientStopCollection(stops, ARRAYSIZE(stops),
        D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &collection));
    D2D1_LINEAR_GRADIENT_BRUSH_PROPERTIES axis = {{4, 0}, {60, 0}};
    SCENE_CHECK(static_cast<ID2D1RenderTarget *>(s.dc)->CreateLinearGradientBrush(&axis, nullptr,
        collection.Get(), &linear));
    D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES centre = {{96, 32}, {0, 0}, 30, 28};
    SCENE_CHECK(static_cast<ID2D1RenderTarget *>(s.dc)->CreateRadialGradientBrush(&centre, nullptr,
        collection.Get(), &radial));
    const D2D1_RECT_F left = rect(4, 4, 60, 60), right = rect(66, 4, 126, 60);
    s.dc->FillRectangle(&left, linear.Get());
    s.dc->FillRectangle(&right, radial.Get());
    return S_OK;
}

// A layer with opacity and a geometric mask: an intermediate surface that is
// sampled back.
static HRESULT scene_layer(const stage &s)
{
    ComPtr<ID2D1EllipseGeometry> mask;
    D2D1_ELLIPSE ellipse = {{64, 32}, 50, 26};
    SCENE_CHECK(static_cast<ID2D1Factory *>(s.factory)->CreateEllipseGeometry(&ellipse, &mask));
    fill(s, rect(0, 0, 64, 64), color(0.5f, 0.5f, 0.1f));
    D2D1_LAYER_PARAMETERS1 parameters = {};
    parameters.contentBounds = rect(0, 0, 128, 64);
    parameters.geometricMask = mask.Get();
    parameters.maskAntialiasMode = D2D1_ANTIALIAS_MODE_PER_PRIMITIVE;
    parameters.maskTransform = D2D1::Matrix3x2F::Identity();
    parameters.opacity = 0.7f;
    s.dc->PushLayer(&parameters, nullptr);
    fill(s, rect(10, 10, 90, 54), color(0.9f, 0.1f, 0.2f));
    fill(s, rect(50, 0, 120, 40), color(0.1f, 0.3f, 0.9f, 0.5f));
    s.dc->PopLayer();
    return S_OK;
}

static HRESULT text_scene(const stage &s, D2D1_TEXT_ANTIALIAS_MODE mode)
{
    ComPtr<IDWriteTextFormat> large, small;
    SCENE_CHECK(s.write->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 20.0f, L"en-us", &large));
    SCENE_CHECK(s.write->CreateTextFormat(L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, 11.0f, L"en-us", &small));
    s.dc->SetTextAntialiasMode(mode);
    static const WCHAR first[] = L"Wavy Il1 @gm", second[] = L"quick brown fox 0123456789";
    D2D1_RECT_F top = rect(3, 2, 128, 30), bottom = rect(3, 32, 128, 48),
        third = rect(3, 47, 128, 64);
    s.brush->SetColor(color(0, 0, 0));
    s.dc->DrawText(first, ARRAYSIZE(first) - 1, large.Get(), &top, s.brush);
    s.dc->DrawText(second, ARRAYSIZE(second) - 1, small.Get(), &bottom, s.brush);
    s.brush->SetColor(color(0.8f, 0.1f, 0.5f, 0.7f));
    s.dc->DrawText(second, ARRAYSIZE(second) - 1, small.Get(), &third, s.brush);
    return S_OK;
}
static HRESULT scene_text_grayscale(const stage &s)
{ return text_scene(s, D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); }
// ClearType needs an opaque target. In the traced run Direct2D drew it with one
// pass per colour channel (write masks), not with dual-source blending.
static HRESULT scene_text_cleartype(const stage &s)
{ return text_scene(s, D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE); }
static HRESULT scene_text_aliased(const stage &s)
{ return text_scene(s, D2D1_TEXT_ANTIALIAS_MODE_ALIASED); }

// Plain Direct3D 11 scenes: blend states Direct2D relies on, and two probes of
// what its antialiasing depends on (rasterization at fractional coordinates and
// interpolation across thin triangles).
struct vertex {
    float x, y, r, g, b, a;
};

static const char shader_source[] =
    "struct V { float4 p : SV_Position; float4 c : COLOR; };\n"
    "V vs(float2 p : POSITION, float4 c : COLOR) {\n"
    "  V o; o.p = float4(p.x / 64.0 - 1.0, 1.0 - p.y / 32.0, 0, 1); o.c = c; return o; }\n"
    "float4 ps(V i) : SV_Target { return i.c; }\n"
    "struct D { float4 first : SV_Target0; float4 second : SV_Target1; };\n"
    "D dual(V i) { D o; o.first = i.c;\n"
    "  o.second = float4(0.75, 0.5, 0.25, 0.625) * float4(1, 1, 1, i.c.a + 0.25); return o; }\n"
    "Texture2D image : register(t0); SamplerState filter : register(s0);\n"
    "float4 textured(V i) : SV_Target { return image.Sample(filter, i.c.rg); }\n";

struct direct3d {
    ID3D11Device *device;
    ID3D11DeviceContext *context;
    ID3D11RenderTargetView *target;
    pD3DCompile compile;
    ComPtr<ID3D11VertexShader> vertex_shader;
    ComPtr<ID3D11PixelShader> plain, dual, textured;
    ComPtr<ID3D11InputLayout> layout;
};

static HRESULT compile_stage(const direct3d &d, const char *entry, const char *profile,
    ID3DBlob **code)
{
    ComPtr<ID3DBlob> errors;
    const HRESULT hr = d.compile(shader_source, sizeof(shader_source) - 1, nullptr, nullptr,
        nullptr, entry, profile, 0, 0, code, &errors);
    if (FAILED(hr) && errors)
        printf("  %s\n", static_cast<const char *>(errors->GetBufferPointer()));
    return hr;
}

static HRESULT prepare(direct3d &d)
{
    HMODULE library = LoadLibraryW(L"d3dcompiler_47.dll");
    if (!library)
        return HRESULT_FROM_WIN32(GetLastError());
    const FARPROC found = GetProcAddress(library, "D3DCompile");
    if (!found)
        return E_NOINTERFACE;
    memcpy(&d.compile, &found, sizeof(d.compile));
    ComPtr<ID3DBlob> vs, ps, dual, textured;
    SCENE_CHECK(compile_stage(d, "vs", "vs_4_0", &vs));
    SCENE_CHECK(compile_stage(d, "ps", "ps_4_0", &ps));
    SCENE_CHECK(compile_stage(d, "dual", "ps_4_0", &dual));
    SCENE_CHECK(compile_stage(d, "textured", "ps_4_0", &textured));
    SCENE_CHECK(d.device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(),
        nullptr, &d.vertex_shader));
    SCENE_CHECK(d.device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(),
        nullptr, &d.plain));
    SCENE_CHECK(d.device->CreatePixelShader(dual->GetBufferPointer(), dual->GetBufferSize(),
        nullptr, &d.dual));
    SCENE_CHECK(d.device->CreatePixelShader(textured->GetBufferPointer(),
        textured->GetBufferSize(), nullptr, &d.textured));
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0}};
    SCENE_CHECK(d.device->CreateInputLayout(elements, ARRAYSIZE(elements),
        vs->GetBufferPointer(), vs->GetBufferSize(), &d.layout));
    D3D11_VIEWPORT viewport = {0, 0, WIDTH, HEIGHT, 0, 1};
    d.context->RSSetViewports(1, &viewport);
    d.context->OMSetRenderTargets(1, &d.target, nullptr);
    d.context->IASetInputLayout(d.layout.Get());
    d.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    d.context->VSSetShader(d.vertex_shader.Get(), nullptr, 0);
    d.context->PSSetShader(d.plain.Get(), nullptr, 0);
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    SCENE_CHECK(d.device->CreateRasterizerState(&raster, &state));
    d.context->RSSetState(state.Get());
    return S_OK;
}

static HRESULT triangles(const direct3d &d, const vertex *vertices, UINT count)
{
    D3D11_BUFFER_DESC desc = {};
    desc.ByteWidth = count * sizeof(vertex);
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA data = {vertices, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    SCENE_CHECK(d.device->CreateBuffer(&desc, &data, &buffer));
    const UINT stride = sizeof(vertex), offset = 0;
    d.context->IASetVertexBuffers(0, 1, buffer.GetAddressOf(), &stride, &offset);
    d.context->Draw(count, 0);
    return S_OK;
}

static HRESULT quad(const direct3d &d, float left, float top, float right, float bottom,
    float r, float g, float b, float a)
{
    const vertex v[] = {{left, top, r, g, b, a}, {right, top, r, g, b, a},
        {left, bottom, r, g, b, a}, {left, bottom, r, g, b, a},
        {right, top, r, g, b, a}, {right, bottom, r, g, b, a}};
    return triangles(d, v, ARRAYSIZE(v));
}

static HRESULT blend(const direct3d &d, D3D11_BLEND source, D3D11_BLEND destination,
    D3D11_BLEND alpha_source, D3D11_BLEND alpha_destination, UINT8 mask = 15)
{
    D3D11_BLEND_DESC desc = {};
    desc.RenderTarget[0] = {TRUE, source, destination, D3D11_BLEND_OP_ADD, alpha_source,
        alpha_destination, D3D11_BLEND_OP_ADD, mask};
    ComPtr<ID3D11BlendState> state;
    SCENE_CHECK(d.device->CreateBlendState(&desc, &state));
    d.context->OMSetBlendState(state.Get(), nullptr, 0xffffffffu);
    return S_OK;
}

static HRESULT d3d_straight_alpha(const direct3d &d)
{
    SCENE_CHECK(blend(d, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_ONE, D3D11_BLEND_ZERO));
    SCENE_CHECK(quad(d, 4, 4, 90, 50, 0.9f, 0.4f, 0.2f, 0.6f));
    SCENE_CHECK(quad(d, 40, 20, 124, 60, 0.1f, 0.8f, 0.7f, 0.3f));
    return S_OK;
}

static HRESULT d3d_write_mask(const direct3d &d)
{
    const UINT8 masks[] = {1, 2, 4, 8, 7, 10, 0};
    for (UINT i = 0; i < ARRAYSIZE(masks); ++i) {
        SCENE_CHECK(blend(d, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
            D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, masks[i]));
        SCENE_CHECK(quad(d, 2.0f + 17 * i, 6, 18.0f + 17 * i, 58, 0.5f, 0.4f, 0.3f, 0.5f));
    }
    return S_OK;
}

static HRESULT d3d_scissor(const direct3d &d)
{
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.ScissorEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    SCENE_CHECK(d.device->CreateRasterizerState(&raster, &state));
    d.context->RSSetState(state.Get());
    const D3D11_RECT areas[] = {{7, 5, 33, 41}, {40, 0, 41, 64}, {50, 30, 128, 31},
        {90, 40, 200, 200}, {60, 10, 60, 20}};
    for (UINT i = 0; i < ARRAYSIZE(areas); ++i) {
        d.context->RSSetScissorRects(1, &areas[i]);
        SCENE_CHECK(quad(d, 0, 0, 128, 64, 0.2f * (i + 1), 1.0f - 0.2f * i, 0.5f, 1));
    }
    return S_OK;
}

// Both sources of one pixel shader, through all four second-source factors.
static HRESULT d3d_dual_source(const direct3d &d)
{
    d.context->PSSetShader(d.dual.Get(), nullptr, 0);
    SCENE_CHECK(blend(d, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_COLOR,
        D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC1_ALPHA));
    SCENE_CHECK(quad(d, 4, 4, 60, 30, 0.2f, 0.3f, 0.4f, 0.5f));
    SCENE_CHECK(blend(d, D3D11_BLEND_SRC1_COLOR, D3D11_BLEND_INV_SRC1_COLOR,
        D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA));
    SCENE_CHECK(quad(d, 68, 4, 124, 30, 0.9f, 0.7f, 0.5f, 0.4f));
    SCENE_CHECK(blend(d, D3D11_BLEND_SRC1_ALPHA, D3D11_BLEND_INV_SRC1_ALPHA,
        D3D11_BLEND_ONE, D3D11_BLEND_ZERO));
    SCENE_CHECK(quad(d, 4, 34, 60, 60, 0.8f, 0.2f, 0.6f, 0.35f));
    SCENE_CHECK(blend(d, D3D11_BLEND_ONE, D3D11_BLEND_SRC1_COLOR,
        D3D11_BLEND_ZERO, D3D11_BLEND_SRC1_ALPHA));
    SCENE_CHECK(quad(d, 68, 34, 124, 60, 0.15f, 0.1f, 0.05f, 0.5f));
    return S_OK;
}

// Thin triangles at fractional positions, no blending and no antialiasing:
// Direct3D fixes which pixels each covers, so any difference is an error.
static HRESULT d3d_slivers(const direct3d &d)
{
    vertex v[48 * 3];
    for (UINT i = 0; i < 48; ++i) {
        const float x = 1.3f + 2.61f * i, tilt = 0.173f * i - 4.1f;
        const float shade = 0.25f + 0.75f * (i % 4) / 3.0f;
        v[3 * i] = {x, 1.2f + 0.057f * i, 1, shade, 0, 1};
        v[3 * i + 1] = {x + 1.87f, 2.9f, 1, shade, 0, 1};
        v[3 * i + 2] = {x + tilt, 62.7f - 0.041f * i, 1, shade, 0, 1};
    }
    SCENE_CHECK(triangles(d, v, ARRAYSIZE(v)));
    return S_OK;
}

// Slanted strips two pixels wide whose alpha runs from one edge to the other,
// as in antialiasing by interpolated coverage.
static HRESULT d3d_edge_ramps(const direct3d &d)
{
    SCENE_CHECK(blend(d, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA,
        D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA));
    for (UINT i = 0; i < 12; ++i) {
        const float x = 3.35f + 10.19f * i, lean = 1.37f * i - 7.0f;
        const vertex v[] = {{x, 2.6f, 1, 1, 1, 1}, {x + 2.15f, 2.6f, 0, 0, 0, 0},
            {x + lean, 61.3f, 1, 1, 1, 1}, {x + lean, 61.3f, 1, 1, 1, 1},
            {x + 2.15f, 2.6f, 0, 0, 0, 0}, {x + lean + 2.15f, 61.3f, 0, 0, 0, 0}};
        SCENE_CHECK(triangles(d, v, ARRAYSIZE(v)));
    }
    return S_OK;
}

// The states Direct2D created on a feature level 10_1 device on this adapter, as
// recorded by a DDI trace (notes/d2d-states-20261130.md).
struct d2d_blend {
    BOOL enable;
    D3D11_BLEND source, destination;
    D3D11_BLEND_OP op;
    D3D11_BLEND alpha_source, alpha_destination;
    D3D11_BLEND_OP alpha_op;
    UINT8 mask;
};
#define OFF(mask) {FALSE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, \
    D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_OP_ADD, mask}
#define ON(s, d, o, sa, da, oa, mask) {TRUE, D3D11_BLEND_##s, D3D11_BLEND_##d, D3D11_BLEND_OP_##o, \
    D3D11_BLEND_##sa, D3D11_BLEND_##da, D3D11_BLEND_OP_##oa, mask}
#define SAME(s, d, o, mask) ON(s, d, o, s, d, o, mask)
static const d2d_blend d2d_blends[] = {
    OFF(7), OFF(8), OFF(15),
    SAME(ZERO, SRC_ALPHA, ADD, 7), SAME(ZERO, SRC_ALPHA, ADD, 15),
    ON(ZERO, SRC_ALPHA, ADD, ONE, ZERO, ADD, 15),
    SAME(ZERO, INV_SRC_ALPHA, ADD, 8), SAME(ZERO, INV_SRC_ALPHA, ADD, 15),
    SAME(ONE, ONE, ADD, 7), SAME(ONE, ONE, ADD, 8), SAME(ONE, ONE, ADD, 15),
    ON(ONE, ONE, MIN, ONE, ZERO, ADD, 15), SAME(ONE, ONE, MIN, 7), SAME(ONE, ONE, MAX, 15),
    SAME(ONE, INV_SRC_ALPHA, ADD, 1), SAME(ONE, INV_SRC_ALPHA, ADD, 2),
    SAME(ONE, INV_SRC_ALPHA, ADD, 4), SAME(ONE, INV_SRC_ALPHA, ADD, 7),
    SAME(ONE, INV_SRC_ALPHA, ADD, 15),
    SAME(INV_DEST_ALPHA, ONE, ADD, 7), SAME(INV_DEST_ALPHA, ONE, ADD, 15),
    ON(INV_DEST_COLOR, INV_SRC_ALPHA, ADD, ZERO, ONE, ADD, 15),
    ON(BLEND_FACTOR, INV_SRC_COLOR, ADD, BLEND_FACTOR, INV_SRC_ALPHA, ADD, 7),
    SAME(BLEND_FACTOR, INV_SRC_ALPHA, ADD, 7), SAME(BLEND_FACTOR, INV_SRC_ALPHA, ADD, 15),
    SAME(SRC1_ALPHA, INV_SRC1_ALPHA, ADD, 15),
};
#undef SAME
#undef ON
#undef OFF

static HRESULT d3d_d2d_blends(const direct3d &d)
{
    const FLOAT factor[] = {0.25f, 0.5f, 0.75f, 0.625f};
    for (UINT i = 0; i < ARRAYSIZE(d2d_blends); ++i) {
        const d2d_blend &b = d2d_blends[i];
        const float x = 1.0f + 18 * (i % 7), y = 1.0f + 16 * (i / 7);
        // A destination with distinct channels, then the state under test.
        d.context->PSSetShader(d.plain.Get(), nullptr, 0);
        d.context->OMSetBlendState(nullptr, nullptr, 0xffffffffu);
        SCENE_CHECK(quad(d, x, y, x + 16, y + 14, 0.7f, 0.3f, 0.5f, 0.6f));
        D3D11_BLEND_DESC desc = {};
        desc.RenderTarget[0] = {b.enable, b.source, b.destination, b.op, b.alpha_source,
            b.alpha_destination, b.alpha_op, b.mask};
        ComPtr<ID3D11BlendState> state;
        SCENE_CHECK(d.device->CreateBlendState(&desc, &state));
        d.context->OMSetBlendState(state.Get(), factor, 0xffffffffu);
        if (b.source == D3D11_BLEND_SRC1_ALPHA)
            d.context->PSSetShader(d.dual.Get(), nullptr, 0);
        SCENE_CHECK(quad(d, x + 3, y + 2, x + 13, y + 12, 0.4f, 0.8f, 0.2f, 0.35f));
    }
    return S_OK;
}

// Point and linear filtering, each address mode on U and on V, clamp on W,
// transparent black border. Coordinates run from -1 to 2.
static HRESULT d3d_d2d_samplers(const direct3d &d)
{
    UINT texels[16];
    for (UINT i = 0; i < 16; ++i)
        texels[i] = 0xff000000u | ((i * 16 + 7) << 16) | ((255 - i * 13) << 8) | (i % 4 * 80);
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = desc.Height = 4;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    const D3D11_SUBRESOURCE_DATA data = {texels, 16, 0};
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    SCENE_CHECK(d.device->CreateTexture2D(&desc, &data, &texture));
    SCENE_CHECK(d.device->CreateShaderResourceView(texture.Get(), nullptr, &view));
    d.context->PSSetShader(d.textured.Get(), nullptr, 0);
    d.context->PSSetShaderResources(0, 1, view.GetAddressOf());
    const D3D11_TEXTURE_ADDRESS_MODE modes[] = {D3D11_TEXTURE_ADDRESS_WRAP,
        D3D11_TEXTURE_ADDRESS_MIRROR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_BORDER};
    for (UINT i = 0; i < 32; ++i) {
        D3D11_SAMPLER_DESC sampler = {};
        sampler.Filter = i < 16 ? D3D11_FILTER_MIN_MAG_MIP_POINT : D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = modes[i % 4];
        sampler.AddressV = modes[i / 4 % 4];
        sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sampler.MaxLOD = D3D11_FLOAT32_MAX;
        ComPtr<ID3D11SamplerState> state;
        SCENE_CHECK(d.device->CreateSamplerState(&sampler, &state));
        d.context->PSSetSamplers(0, 1, state.GetAddressOf());
        // 15 by 15 pixels over three texture widths: no centre on a texel edge.
        const float x = 16.0f * (i % 8) + 0.75f, y = 16.0f * (i / 8) + 0.75f;
        const vertex v[] = {{x, y, -1.01f, -1.01f, 0, 1}, {x + 15, y, 1.99f, -1.01f, 0, 1},
            {x, y + 15, -1.01f, 1.99f, 0, 1}, {x, y + 15, -1.01f, 1.99f, 0, 1},
            {x + 15, y, 1.99f, -1.01f, 0, 1}, {x + 15, y + 15, 1.99f, 1.99f, 0, 1}};
        SCENE_CHECK(triangles(d, v, ARRAYSIZE(v)));
    }
    return S_OK;
}

// The rasterizer states, with two triangles of opposite winding in a cell.
// Direct2D also creates three wireframe states. This driver refuses the two with
// MultisampleEnable, so only the third is drawn here (d2d-wireframe).
struct raster_values { D3D11_FILL_MODE fill; D3D11_CULL_MODE cull; BOOL scissor, multisample; };

static HRESULT draw_raster_states(const direct3d &d, const raster_values *values, UINT count)
{
    for (UINT i = 0; i < count; ++i) {
        D3D11_RASTERIZER_DESC desc = {};
        desc.FillMode = values[i].fill;
        desc.CullMode = values[i].cull;
        desc.DepthClipEnable = TRUE;
        desc.ScissorEnable = values[i].scissor;
        desc.MultisampleEnable = values[i].multisample;
        ComPtr<ID3D11RasterizerState> state;
        SCENE_CHECK(d.device->CreateRasterizerState(&desc, &state));
        d.context->RSSetState(state.Get());
        const float x = 2.0f + 31 * (i % 4), y = 2.0f + 31 * (i / 4);
        const D3D11_RECT cell = {static_cast<LONG>(x) + 3, static_cast<LONG>(y) + 3,
            static_cast<LONG>(x) + 26, static_cast<LONG>(y) + 24};
        d.context->RSSetScissorRects(1, &cell);
        const vertex v[] = {
            {x, y, 1, 0.5f, 0, 1}, {x + 13, y + 1, 1, 0.5f, 0, 1}, {x + 1, y + 28, 1, 0.5f, 0, 1},
            {x + 29, y + 28, 0, 0.5f, 1, 1}, {x + 28, y, 0, 0.5f, 1, 1}, {x + 15, y + 27, 0, 0.5f, 1, 1}};
        const vertex reversed[] = {v[0], v[2], v[1], v[3], v[4], v[5]};
        SCENE_CHECK(triangles(d, i % 2 ? reversed : v, ARRAYSIZE(v)));
    }
    return S_OK;
}

static HRESULT d3d_d2d_raster(const direct3d &d)
{
    const raster_values solid[] = {
        {D3D11_FILL_SOLID, D3D11_CULL_NONE, TRUE, FALSE},
        {D3D11_FILL_SOLID, D3D11_CULL_NONE, TRUE, TRUE},
        {D3D11_FILL_SOLID, D3D11_CULL_FRONT, TRUE, FALSE},
        {D3D11_FILL_SOLID, D3D11_CULL_FRONT, TRUE, TRUE},
        {D3D11_FILL_SOLID, D3D11_CULL_BACK, FALSE, FALSE},
        {D3D11_FILL_SOLID, D3D11_CULL_BACK, TRUE, FALSE},
        {D3D11_FILL_SOLID, D3D11_CULL_BACK, TRUE, TRUE},
    };
    return draw_raster_states(d, solid, ARRAYSIZE(solid));
}

static HRESULT d3d_d2d_wireframe(const direct3d &d)
{
    const raster_values wireframe[] = {{D3D11_FILL_WIREFRAME, D3D11_CULL_NONE, TRUE, FALSE}};
    return draw_raster_states(d, wireframe, ARRAYSIZE(wireframe));
}

// Wireframe edges without multisampling, which Direct3D draws as aliased lines,
// at fractional positions: a fan with every slope, shared edges and both
// windings, a strip, two thin triangles and one that leaves the target.
static HRESULT d3d_wireframe(const direct3d &d)
{
    D3D11_RASTERIZER_DESC desc = {};
    desc.FillMode = D3D11_FILL_WIREFRAME;
    desc.CullMode = D3D11_CULL_NONE;
    desc.DepthClipEnable = TRUE;
    ComPtr<ID3D11RasterizerState> state;
    SCENE_CHECK(d.device->CreateRasterizerState(&desc, &state));
    d.context->RSSetState(state.Get());
    static const float rim[16][2] = {
        {29.3f, 0.2f}, {27.1f, 11.4f}, {20.6f, 20.9f}, {11.3f, 27.2f},
        {0.1f, 29.2f}, {-11.4f, 26.9f}, {-20.8f, 20.5f}, {-27.2f, 11.1f},
        {-29.1f, -0.3f}, {-26.9f, -11.5f}, {-20.5f, -20.6f}, {-11.1f, -27.3f},
        {0.3f, -29.4f}, {11.6f, -27.0f}, {20.9f, -20.4f}, {27.0f, -11.2f}};
    const float cx = 32.3f, cy = 31.7f;
    vertex fan[16 * 3];
    for (UINT i = 0; i < 16; ++i) {
        const float r = 0.25f + 0.25f * (i % 4), g = 1.0f - 0.2f * (i % 5);
        const vertex centre = {cx, cy, r, g, 0.5f, 1},
            from = {cx + rim[i][0], cy + rim[i][1], r, g, 0.5f, 1},
            to = {cx + rim[(i + 1) % 16][0], cy + rim[(i + 1) % 16][1], r, g, 0.5f, 1};
        fan[3 * i] = centre;
        fan[3 * i + 1] = i % 2 ? to : from;
        fan[3 * i + 2] = i % 2 ? from : to;
    }
    SCENE_CHECK(triangles(d, fan, ARRAYSIZE(fan)));
    const vertex others[] = {
        {68.2f, 36.4f, 1, 1, 0, 1}, {99.7f, 37.9f, 1, 1, 0, 1}, {68.9f, 38.8f, 1, 1, 0, 1},
        {68.3f, 44.2f, 0, 1, 1, 1}, {99.8f, 61.3f, 0, 1, 1, 1}, {69.6f, 45.1f, 0, 1, 1, 1},
        {104.3f, -12.6f, 1, 0, 1, 1}, {151.8f, 41.2f, 1, 0, 1, 1}, {101.1f, 70.4f, 1, 0, 1, 1}};
    SCENE_CHECK(triangles(d, others, ARRAYSIZE(others)));
    const vertex strip[] = {
        {66.4f, 5.3f, 1, 0.5f, 0, 1}, {69.9f, 24.8f, 0, 1, 0.5f, 1}, {77.2f, 4.1f, 0.5f, 0, 1, 1},
        {81.6f, 27.4f, 1, 1, 1, 1}, {88.8f, 8.9f, 1, 0, 0, 1}, {92.1f, 22.2f, 0, 1, 0, 1},
        {98.6f, 3.7f, 0, 0, 1, 1}};
    d.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    SCENE_CHECK(triangles(d, strip, ARRAYSIZE(strip)));
    d.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    return S_OK;
}

struct scene {
    const char *name;
    HRESULT (*draw)(const stage &);
    D2D1_COLOR_F clear;
    D2D1_ALPHA_MODE alpha;
    // Zero: exact. Otherwise the largest difference accepted on an edge.
    int edge_limit;
    // Set instead of draw for a plain Direct3D 11 scene.
    HRESULT (*direct)(const direct3d &) = nullptr;
};

static const scene scenes[] = {
    {"source-over", scene_source_over, {0.1f, 0.1f, 0.1f, 0.5f}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"blend-copy", scene_blend_copy, {0.1f, 0.1f, 0.1f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"blend-add", scene_blend_add, {0.1f, 0.1f, 0.1f, 0.5f}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"blend-min", scene_blend_min, {0.9f, 0.9f, 0.9f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"clip", scene_clip, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"geometry", scene_geometry, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, EDGE_LIMIT},
    {"path", scene_path, {0, 0, 0, 0}, D2D1_ALPHA_MODE_PREMULTIPLIED, EDGE_LIMIT},
    {"bitmap-nearest", scene_bitmap_nearest, {0.2f, 0.2f, 0.2f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"bitmap-linear", scene_bitmap_linear, {0.2f, 0.2f, 0.2f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"bitmap-edges", scene_bitmap_edges, {0.2f, 0.2f, 0.2f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, EDGE_LIMIT},
    {"bitmap-brush", scene_bitmap_brush, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"a8-mask", scene_a8_mask, {0.1f, 0.1f, 0.3f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"gradients", scene_gradients, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"layer", scene_layer, {1, 1, 1, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, EDGE_LIMIT},
    {"text-aliased", scene_text_aliased, {1, 1, 1, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"text-grayscale", scene_text_grayscale, {1, 1, 1, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0},
    {"text-cleartype", scene_text_cleartype, {1, 1, 1, 1}, D2D1_ALPHA_MODE_IGNORE, 0},
    {"d3d-straight-alpha", nullptr, {0.2f, 0.4f, 0.6f, 0.8f}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_straight_alpha},
    {"d3d-write-mask", nullptr, {0.2f, 0.4f, 0.6f, 0.8f}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_write_mask},
    {"d3d-scissor", nullptr, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0, d3d_scissor},
    {"d3d-dual-source", nullptr, {0.2f, 0.4f, 0.6f, 0.8f}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_dual_source},
    {"d3d-slivers", nullptr, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0, d3d_slivers},
    {"d3d-edge-ramps", nullptr, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0, d3d_edge_ramps},
    {"d2d-blend-states", nullptr, {0.2f, 0.4f, 0.6f, 0.8f}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_d2d_blends},
    {"d2d-sampler-states", nullptr, {0.1f, 0.2f, 0.3f, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_d2d_samplers},
    {"d2d-raster-states", nullptr, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_d2d_raster},
    {"d2d-wireframe", nullptr, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_d2d_wireframe},
    {"d3d-wireframe", nullptr, {0, 0, 0, 1}, D2D1_ALPHA_MODE_PREMULTIPLIED, 0,
        d3d_wireframe},
};

static bool watch_draws = false;

static HRESULT render(const scene &test, IDXGIAdapter *adapter, bool report_identity,
    UINT *pixels, bool *hardware_target)
{
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_10_1};
    HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_WARP,
        nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
        &device, nullptr, &context);
    if (FAILED(hr)) {
        printf("  D3D11CreateDevice hr=0x%08lx\n", static_cast<unsigned long>(hr));
        return hr;
    }
    if (report_identity && !osvgpu_test_adapter_identity(device.Get(), adapter))
        return E_FAIL;
    if (watch_draws && !draw_replay::attach(device.Get(), context.Get()))
        return E_FAIL;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<ID2D1Factory1> factory;
    ComPtr<ID2D1Device> d2d;
    ComPtr<ID2D1DeviceContext> dc;
    ComPtr<IDWriteFactory> write;
    SCENE_CHECK(device.As(&dxgi));
    D2D1_FACTORY_OPTIONS options = {};
    SCENE_CHECK(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
        &options, reinterpret_cast<void **>(factory.GetAddressOf())));
    SCENE_CHECK(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown **>(write.GetAddressOf())));
    SCENE_CHECK(factory->CreateDevice(dxgi.Get(), &d2d));
    SCENE_CHECK(d2d->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &dc));

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = WIDTH;
    desc.Height = HEIGHT;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> target, staging;
    ComPtr<IDXGISurface> surface;
    ComPtr<ID2D1Bitmap1> bitmap;
    SCENE_CHECK(device->CreateTexture2D(&desc, nullptr, &target));
    SCENE_CHECK(target.As(&surface));
    D2D1_BITMAP_PROPERTIES1 properties = {};
    properties.pixelFormat.format = desc.Format;
    properties.pixelFormat.alphaMode = test.alpha;
    properties.dpiX = properties.dpiY = 96;
    properties.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    SCENE_CHECK(dc->CreateBitmapFromDxgiSurface(surface.Get(), &properties, &bitmap));
    // Direct2D's own answer to "is this a hardware render target".
    D2D1_RENDER_TARGET_PROPERTIES hardware = {};
    hardware.type = D2D1_RENDER_TARGET_TYPE_HARDWARE;
    hardware.pixelFormat = properties.pixelFormat;
    ComPtr<ID2D1RenderTarget> probe;
    const HRESULT hardware_hr =
        factory->CreateDxgiSurfaceRenderTarget(surface.Get(), &hardware, &probe);
    dc->SetTarget(bitmap.Get());
    *hardware_target = SUCCEEDED(hardware_hr) && dc->IsSupported(&hardware);
    probe.Reset();

    ComPtr<ID2D1SolidColorBrush> brush;
    const D2D1_COLOR_F black = {0, 0, 0, 1};
    SCENE_CHECK(static_cast<ID2D1RenderTarget *>(dc.Get())->CreateSolidColorBrush(&black, nullptr, &brush));
    const stage s = {dc.Get(), factory.Get(), write.Get(), brush.Get()};
    HRESULT drawn = S_OK, ended = S_OK;
    if (test.direct) {
        dc->SetTarget(nullptr);
        ComPtr<ID3D11RenderTargetView> view;
        SCENE_CHECK(device->CreateRenderTargetView(target.Get(), nullptr, &view));
        const FLOAT clear[] = {test.clear.r, test.clear.g, test.clear.b, test.clear.a};
        context->ClearRenderTargetView(view.Get(), clear);
        direct3d d = {device.Get(), context.Get(), view.Get(), nullptr, {}, {}, {}, {}, {}};
        drawn = prepare(d);
        if (SUCCEEDED(drawn))
            drawn = test.direct(d);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        context->Flush();
    } else {
        dc->BeginDraw();
        dc->Clear(&test.clear);
        drawn = test.draw(s);
        ended = dc->EndDraw();
        dc->SetTarget(nullptr);
    }
    const HRESULT after_draw = device->GetDeviceRemovedReason();
    if (FAILED(after_draw))
        printf("  device removed during the draw calls, reason=0x%08lx\n",
            static_cast<unsigned long>(after_draw));
    SCENE_CHECK(drawn);
    SCENE_CHECK(ended);

    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    SCENE_CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
    context->CopyResource(staging.Get(), target.Get());
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    SCENE_CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));
    for (UINT y = 0; y < HEIGHT; ++y)
        memcpy(pixels + y * WIDTH,
            static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch, WIDTH * 4);
    context->Unmap(staging.Get(), 0);
    SCENE_CHECK(device->GetDeviceRemovedReason());
    // An opaque target's alpha channel is not defined by Direct2D.
    if (test.alpha == D2D1_ALPHA_MODE_IGNORE)
        for (UINT i = 0; i < WIDTH * HEIGHT; ++i)
            pixels[i] |= 0xff000000u;
    return S_OK;
}

static int channel_delta(UINT a, UINT b)
{
    int worst = 0;
    for (UINT shift = 0; shift < 32; shift += 8) {
        const int d = abs(static_cast<int>((a >> shift) & 255) - static_cast<int>((b >> shift) & 255));
        if (d > worst)
            worst = d;
    }
    return worst;
}

static bool on_edge(const UINT *reference, UINT index)
{
    const int x = index % WIDTH, y = index / WIDTH;
    for (int ny = y - 1; ny <= y + 1; ++ny)
        for (int nx = x - 1; nx <= x + 1; ++nx)
            if (nx >= 0 && ny >= 0 && nx < static_cast<int>(WIDTH) && ny < static_cast<int>(HEIGHT) &&
                channel_delta(reference[index], reference[ny * WIDTH + nx]) > EDGE_STEP)
                return true;
    return false;
}

static void dump(const char *directory, const char *scene_name, const char *side,
    const UINT *pixels)
{
    char path[MAX_PATH];
    snprintf(path, sizeof(path), "%s\\%s-%s.bgra", directory, scene_name, side);
    FILE *file = fopen(path, "wb");
    if (!file || fwrite(pixels, 4, WIDTH * HEIGHT, file) != WIDTH * HEIGHT)
        printf("  could not write %s\n", path);
    if (file)
        fclose(file);
}


int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool warp_only = false;
    bool mirror_draws = false;
    const char *only = nullptr, *dump_directory = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--warp"))
            warp_only = true;
        else if (!strcmp(argv[i], "--mirror"))
            mirror_draws = true;
        else if (!strcmp(argv[i], "--dump") && i + 1 < argc)
            dump_directory = argv[++i];
        else
            only = argv[i];
    }
    ComPtr<IDXGIAdapter> adapter;
    if (!warp_only) {
        ComPtr<IDXGIFactory1> factory;
        if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),
                reinterpret_cast<void **>(factory.GetAddressOf()))))
            return 1;
        for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10de && desc.DeviceId == 0x26b1)
                break;
            adapter.Reset();
        }
        if (!adapter) {
            printf("NVIDIA 10de:26b1 adapter missing.\n");
            return 1;
        }
    }
    static UINT reference[WIDTH * HEIGHT], actual[WIDTH * HEIGHT];
    UINT run = 0, failed = 0;
    bool identity = !warp_only;
    for (const scene &test : scenes) {
        if (only && strcmp(only, test.name))
            continue;
        ++run;
        bool reference_hardware = false, actual_hardware = false;
        // The antialiased scenes replay their draws on WARP (see the top of
        // this file). Not with --warp: Direct2D issues no draws to WARP.
        watch_draws = test.edge_limit || mirror_draws;
        const bool replayed_scene = !warp_only && test.edge_limit;
        draw_replay::scene_name = test.name;
        draw_replay::printing = mirror_draws;
        draw_replay::mirroring = false;
        draw_replay::draw_number = 0;
        HRESULT hr = render(test, nullptr, false, reference, &reference_hardware);
        const UINT reference_draws = draw_replay::draw_number;
        if (mirror_draws)
            draw_replay::report_methods("reference");
        if (FAILED(hr)) {
            printf("scene %s FAIL reference hr=0x%08lx\n", test.name, static_cast<unsigned long>(hr));
            ++failed;
            continue;
        }
        draw_replay::draw_number = 0;
        draw_replay::mirroring = !warp_only && watch_draws;
        draw_replay::replay_draws = draw_replay::replay_failed = 0;
        draw_replay::replay_worst = 0;
        draw_replay::replay_tolerance = TOLERANCE;
        hr = render(test, adapter.Get(), identity, actual, &actual_hardware);
        if (mirror_draws)
            draw_replay::report_methods("actual");
        identity = false;
        if (FAILED(hr)) {
            printf("scene %s FAIL hr=0x%08lx\n", test.name, static_cast<unsigned long>(hr));
            ++failed;
            continue;
        }
        UINT ink = 0, actual_ink = 0, different = 0, interior = 0, fringes = 0, first = 0;
        int worst = 0;
        for (UINT i = 0; i < WIDTH * HEIGHT; ++i) {
            // The first pixel of every scene is untouched clear colour.
            ink += channel_delta(reference[i], reference[0]) > TOLERANCE;
            actual_ink += channel_delta(actual[i], actual[0]) > TOLERANCE;
            const int delta = channel_delta(reference[i], actual[i]);
            if (delta > worst)
                worst = delta;
            if (delta > TOLERANCE) {
                if (!different++)
                    first = i;
                interior += !on_edge(reference, i);
            }
            const int red = static_cast<int>((reference[i] >> 16) & 255),
                blue = static_cast<int>(reference[i] & 255);
            fringes += abs(red - blue) > 24;
        }
        const bool pixels_ok = test.edge_limit ?
            !interior && worst <= test.edge_limit : !different;
        const bool replay_ok = !replayed_scene ||
            (draw_replay::replay_draws && !draw_replay::replay_failed);
        const bool ok = ink && pixels_ok && replay_ok && (warp_only || actual_hardware);
        printf("scene %s %s ink=%u actual_ink=%u different=%u max_delta=%d hardware_target=%u",
            test.name, ok ? "PASS" : "FAIL", ink, actual_ink, different, worst,
            actual_hardware ? 1 : 0);
        if (test.edge_limit)
            printf(" interior_different=%u edge_limit=%d", interior, test.edge_limit);
        if (watch_draws && !warp_only)
            printf(" reference_draws=%u replayed=%u replay_failed=%u replay_max_delta=%d",
                reference_draws, draw_replay::replay_draws, draw_replay::replay_failed,
                draw_replay::replay_worst);
        if (!strncmp(test.name, "text-", 5))
            printf(" reference_colour_fringes=%u", fringes);
        if (different)
            printf(" first=(%u,%u) reference=%08x actual=%08x", first % WIDTH, first / WIDTH,
                reference[first], actual[first]);
        printf("\n");
        failed += !ok;
        if (!ok && dump_directory) {
            dump(dump_directory, test.name, "reference", reference);
            dump(dump_directory, test.name, "actual", actual);
        }
    }
    // Direct2D's depth states can change a pixel only on a draw with a depth view.
    if (!warp_only && draw_replay::depth_draws && !draw_replay::report_depth()) {
        printf("depth FAIL a Direct2D draw had a depth view bound: its depth state needs a scene\n");
        ++failed;
    }
    printf("d2d scenes=%u failed=%u reference=WARP target=%s tolerance=%d\n", run, failed,
        warp_only ? "WARP" : "10de:26b1", TOLERANCE);
    return run && !failed ? 0 : 1;
}
