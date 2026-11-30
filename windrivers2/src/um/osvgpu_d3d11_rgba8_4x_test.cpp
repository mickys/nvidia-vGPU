// SPDX-License-Identifier: MIT
#include <algorithm>
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"
#include "osvgpu_rgba8_4x_shader.h"

using Microsoft::WRL::ComPtr;

static constexpr UINT width = 9, height = 5;
/* --bgra8 runs the same cases with BGRA8 targets. Expected colours stay in R,
 * G, B, A order; channel_byte says where each is in a read-back texel. */
static DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
static const char *format_name = "RGBA8";
static UINT channel_byte[4] = {0, 1, 2, 3};
/* --dump-all prints every row of every readback, not only the middle one. */
static bool dump_all = false;

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}
#define CHECK(call) do { if (!check(#call, (call))) return 1; } while (0)

struct Color {
    UINT rgba[4];
};

static constexpr Color blue = {{0, 0, 255, 255}};
static constexpr Color red = {{255, 0, 0, 255}};
static constexpr float clear_blue[] = {0, 0, 1, 1};

struct Sweep {
    UINT axis;
    bool covered;
};

/* A result that differs by column around the centre column: left of it, in it
 * and right of it, each a sum over `divisor` samples. */
struct Columns {
    Color left, centre, right;
    UINT divisor;
};

static constexpr Color one_red_sample = {{255, 0, 765, 1020}};

static bool readback(ID3D11Device *device, ID3D11DeviceContext *ctx,
    ID3D11Texture2D *source, ID3D11Texture2D *resolved, ID3D11Texture2D *staging,
    const char *label, Color expected, UINT samples = 1, bool edge = false, Sweep *sweep = nullptr,
    bool *oracle_mismatch = nullptr, const Columns *columns = nullptr)
{
    if (resolved) {
        ctx->ResolveSubresource(resolved, 0, source, 0, format);
        ctx->Flush();
        if (!check("ResolveSubresource submission device status", device->GetDeviceRemovedReason()))
            return false;
    }
    ctx->CopyResource(staging, resolved ? resolved : source);
    D3D11_MAPPED_SUBRESOURCE map = {};
    if (!check("Readback Map", ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map)))
        return false;
    bool ok = map.pData && map.RowPitch >= width * 4;
    if (ok && sweep) {
        const auto *center = static_cast<const BYTE *>(map.pData) +
            height / 2 * map.RowPitch + width / 2 * 4;
        sweep->covered = center[channel_byte[0]] != 0;
    }
    bool pixel_mismatch = false;
    for (UINT y = 0; ok && y < height; ++y) {
        const auto *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
        for (UINT x = 0; x < width; ++x) {
            const BYTE *pixel = row + x * 4;
            UINT divisor = samples;
            Color value = expected;
            if (edge && x >= width / 2) {
                value = blue;
                if (x == width / 2) {
                    value = {{255, 0, 255, 510}};
                    divisor = 2;
                }
            }
            if (columns) {
                value = x < width / 2 ? columns->left :
                    x == width / 2 ? columns->centre : columns->right;
                divisor = columns->divisor;
            }
            if (sweep) {
                const UINT coordinate = sweep->axis ? y : x;
                const UINT midpoint = (sweep->axis ? height : width) / 2;
                const bool covered = coordinate < midpoint ||
                    (coordinate == midpoint && sweep->covered);
                value = covered ? one_red_sample : blue;
                divisor = covered ? 4 : 1;
            }
            for (UINT c = 0; c < 4; ++c) {
                const BYTE got = pixel[channel_byte[c]];
                if (got < value.rgba[c] / divisor ||
                    got > (value.rgba[c] + divisor - 1) / divisor) {
                    printf("%s mismatch (%u,%u) channel %u: got %u expected %u/%u\n",
                        label, x, y, c, got, value.rgba[c], divisor);
                    pixel_mismatch = true;
                    ok = false;
                    break;
                }
            }
            if (!ok) break;
        }
    }
    if (map.pData && map.RowPitch >= width * 4) {
        /* The bytes as they came back, to compare one adapter's run with
         * another's: the middle row, which crosses the half-covered column. */
        printf("%s row:", label);
        const auto *middle = static_cast<const BYTE *>(map.pData) +
            height / 2 * map.RowPitch;
        for (UINT x = 0; x < width * 4; ++x) printf("%s%02x", x % 4 ? "" : " ", middle[x]);
        printf("\n");
        for (UINT y = 0; dump_all && y < height; ++y) {
            const auto *row = static_cast<const BYTE *>(map.pData) + y * map.RowPitch;
            printf("%s all y=%u:", label, y);
            for (UINT x = 0; x < width * 4; ++x) printf("%s%02x", x % 4 ? "" : " ", row[x]);
            printf("\n");
        }
    }
    ctx->Unmap(staging, 0);
    const bool healthy = check("GetDeviceRemovedReason", device->GetDeviceRemovedReason());
    if (oracle_mismatch)
        *oracle_mismatch = healthy && pixel_mismatch;
    printf("%s match=%u\n", label, ok);
    return ok && healthy;
}

// Match test_d3d11_centroid.{cpp,py}: odd sixteenth-pixel edges bracket
// the standard positions, measured from the top left of the pixel.
static constexpr UINT sample_position[4][2] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};

static UINT sweep_signature(UINT coordinate)
{
    UINT signature = 0;
    for (UINT step = 1; step < 16; step += 2)
        if (coordinate < step)
            signature |= 1u << (step / 2);
    return signature;
}

static bool matches_identity(const UINT (&observed)[4][2], const UINT (&rows)[4])
{
    for (UINT bit = 0; bit < 4; ++bit)
        for (UINT axis = 0; axis < 2; ++axis)
            if (observed[rows[bit]][axis] != sweep_signature(sample_position[bit][axis]))
                return false;
    return true;
}

static HRESULT compile_shader(const char *entry, const char *profile,
    const D3D_SHADER_MACRO *macros, ID3DBlob **code)
{
    return D3DCompile(osvgpu_rgba8_4x_shader, sizeof(osvgpu_rgba8_4x_shader) - 1,
        nullptr, macros, nullptr, entry, profile, 0, 0, code, nullptr);
}

static bool report_module(const wchar_t *name)
{
    wchar_t path[4096];
    const HMODULE module = GetModuleHandleW(name);
    const DWORD length = module ? GetModuleFileNameW(module, path, ARRAYSIZE(path)) : 0;
    if (!length || length >= ARRAYSIZE(path)) {
        fprintf(stderr, "Missing loaded module %ls\n", name);
        return false;
    }
    printf("%ls=%ls\n", name, path);
    return true;
}

/* --device-levels: what D3D11CreateDevice answers for each request, on the
 * chosen adapter. */
static int device_levels(IDXGIAdapter *adapter)
{
    static const D3D_FEATURE_LEVEL all[] = {D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
    static const struct { const char *name; UINT first, count; } requests[] = {
        {"11_0 only", 0, 1}, {"11_0,10_1,10_0", 0, 3}, {"10_1 only", 1, 1},
        {"10_0 only", 2, 1},
    };
    for (const auto &request : requests) {
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> ctx;
        D3D_FEATURE_LEVEL actual = {};
        const HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            all + request.first, request.count, D3D11_SDK_VERSION, &device, &actual, &ctx);
        UINT rgba = 0, typeless = 0, uint4 = 0;
        if (SUCCEEDED(hr)) {
            device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, 4, &rgba);
            device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_TYPELESS, 4, &typeless);
            device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UINT, 4, &uint4);
        }
        printf("device request=%s hr=0x%08lx level=0x%x 4x unorm=%u typeless=%u uint=%u\n",
            request.name, static_cast<unsigned long>(hr),
            SUCCEEDED(hr) ? static_cast<UINT>(actual) : 0, rgba, typeless, uint4);
    }
    return 0;
}

/* --refusals: 4x resources of formats that answer 4x only for the runtime's
 * sake. Each creation must fail and leave the device usable. */
static bool refusals(ID3D11Device *device)
{
    static const struct { DXGI_FORMAT format; const char *name; UINT bind; } cases[] = {
        {DXGI_FORMAT_R8G8B8A8_UINT, "R8G8B8A8_UINT", D3D11_BIND_RENDER_TARGET},
        {DXGI_FORMAT_R8G8B8A8_SNORM, "R8G8B8A8_SNORM", D3D11_BIND_RENDER_TARGET},
        {DXGI_FORMAT_R8G8B8A8_SINT, "R8G8B8A8_SINT", D3D11_BIND_RENDER_TARGET},
        {DXGI_FORMAT_R8G8B8A8_TYPELESS, "R8G8B8A8_TYPELESS", D3D11_BIND_RENDER_TARGET},
        {DXGI_FORMAT_B8G8R8A8_TYPELESS, "B8G8R8A8_TYPELESS", D3D11_BIND_RENDER_TARGET},
        {DXGI_FORMAT_R24G8_TYPELESS, "R24G8_TYPELESS", D3D11_BIND_DEPTH_STENCIL},
    };
    bool ok = true;
    for (const auto &it : cases) {
        UINT levels = 0, support = 0;
        device->CheckMultisampleQualityLevels(it.format, 4, &levels);
        device->CheckFormatSupport(it.format, &support);
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = it.format;
        desc.SampleDesc.Count = 4;
        desc.BindFlags = it.bind;
        ComPtr<ID3D11Texture2D> texture;
        const HRESULT hr = device->CreateTexture2D(&desc, nullptr, &texture);
        const HRESULT removed = device->GetDeviceRemovedReason();
        printf("refusal %s levels=%u support=0x%x CreateTexture2D=0x%08lx removed=0x%08lx\n",
            it.name, levels, support, static_cast<unsigned long>(hr),
            static_cast<unsigned long>(removed));
        ok &= FAILED(hr) && !texture && removed == S_OK;
    }
    return ok;
}

/* --depth: 4x colour with 4x D24S8. Every case has one expected result per
 * sample, so a depth or stencil value shared between samples, or one that the
 * clear missed, changes the resolved pixels. `colour` is the bound 4x texture's
 * description. */
static bool depth_cases(ID3D11Device *device, ID3D11DeviceContext *ctx,
    ID3D11RenderTargetView *rtv, ID3D11Texture2D *source, ID3D11Texture2D *resolved,
    ID3D11Texture2D *staging, const D3D11_TEXTURE2D_DESC &colour)
{
    UINT levels = 0;
    if (!check("D24S8 4x quality levels",
            device->CheckMultisampleQualityLevels(DXGI_FORMAT_D24_UNORM_S8_UINT, 4, &levels)))
        return false;
    printf("D24S8 4x levels=%u\n", levels);
    D3D11_TEXTURE2D_DESC desc = colour;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> buffer;
    ComPtr<ID3D11DepthStencilView> view;
    D3D11_DEPTH_STENCIL_VIEW_DESC view_desc = {};
    view_desc.Format = desc.Format;
    view_desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    if (!check("Create 4x D24S8", device->CreateTexture2D(&desc, nullptr, &buffer)) ||
        !check("Create 4x DSV", device->CreateDepthStencilView(buffer.Get(), &view_desc, &view)))
        return false;

    struct Program { ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps; };
    const auto vertex_shader = [&](const char *z, const char *edge,
                                   ComPtr<ID3D11VertexShader> &out) {
        const D3D_SHADER_MACRO macros[] = {{"RIGHT_EDGE", edge}, {"DEPTH_Z", z},
            {nullptr, nullptr}};
        ComPtr<ID3DBlob> code;
        return check("Compile depth vs", compile_shader("vs", "vs_4_0", macros, &code)) &&
            check("Create depth vs", device->CreateVertexShader(code->GetBufferPointer(),
                code->GetBufferSize(), nullptr, &out));
    };
    const auto pixel_shader = [&](const char *rgba, ComPtr<ID3D11PixelShader> &out) {
        const D3D_SHADER_MACRO macros[] = {{"DRAW_COLOR", rgba}, {nullptr, nullptr}};
        ComPtr<ID3DBlob> code;
        return check("Compile depth ps", compile_shader("ps", "ps_4_0", macros, &code)) &&
            check("Create depth ps", device->CreatePixelShader(code->GetBufferPointer(),
                code->GetBufferSize(), nullptr, &out));
    };
    ComPtr<ID3D11VertexShader> middle, farther, nearer, middle_left;
    ComPtr<ID3D11PixelShader> red_ps, green_ps;
    if (!vertex_shader("0.5", "2", middle) || !vertex_shader("0.7", "2", farther) ||
        !vertex_shader("0.3", "2", nearer) || !vertex_shader("0.5", "0", middle_left) ||
        !pixel_shader("float4(1,0,0,1)", red_ps) || !pixel_shader("float4(0,1,0,1)", green_ps))
        return false;

    const auto state = [&](bool depth, bool write, bool stencil, D3D11_COMPARISON_FUNC func,
                           D3D11_STENCIL_OP pass, ComPtr<ID3D11DepthStencilState> &out) {
        D3D11_DEPTH_STENCIL_DESC d = {};
        d.DepthEnable = depth;
        d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = D3D11_COMPARISON_LESS;
        d.StencilEnable = stencil;
        d.StencilReadMask = d.StencilWriteMask = 0xff;
        d.FrontFace.StencilFailOp = d.FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
        d.FrontFace.StencilPassOp = pass;
        d.FrontFace.StencilFunc = func;
        d.BackFace = d.FrontFace;
        return check("Create depth state", device->CreateDepthStencilState(&d, &out));
    };
    ComPtr<ID3D11DepthStencilState> less, less_no_write, stencil_write, stencil_equal;
    if (!state(true, true, false, D3D11_COMPARISON_ALWAYS, D3D11_STENCIL_OP_KEEP, less) ||
        !state(true, false, false, D3D11_COMPARISON_ALWAYS, D3D11_STENCIL_OP_KEEP,
            less_no_write) ||
        !state(false, false, true, D3D11_COMPARISON_ALWAYS, D3D11_STENCIL_OP_REPLACE,
            stencil_write) ||
        !state(false, false, true, D3D11_COMPARISON_EQUAL, D3D11_STENCIL_OP_KEEP,
            stencil_equal))
        return false;

    const auto draw = [&](ID3D11VertexShader *vs, ID3D11PixelShader *ps, UINT mask,
                          ID3D11DepthStencilState *depth_state, UINT reference) {
        ctx->OMSetRenderTargets(1, &rtv, view.Get());
        ctx->OMSetDepthStencilState(depth_state, reference);
        ctx->OMSetBlendState(nullptr, nullptr, mask);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    };
    const auto clear = [&](float depth) {
        ctx->ClearRenderTargetView(rtv, clear_blue);
        ctx->ClearDepthStencilView(view.Get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, depth, 0);
    };
    /* Sums over four samples, in R, G, B, A order. */
    static constexpr Color two_red_two_green = {{510, 510, 0, 1020}};
    static constexpr Color all_green = {{0, 1020, 0, 1020}};
    static constexpr Color all_red = {{1020, 0, 0, 1020}};
    static constexpr Color all_blue = {{0, 0, 1020, 1020}};
    bool all = true;
    const auto expect = [&](const char *label, Color sum, const Columns *columns = nullptr) {
        const bool ok = readback(device, ctx, source, resolved, staging, label, sum, 4, false,
            nullptr, nullptr, columns);
        printf("depth case %s=%s\n", label, ok ? "pass" : "fail");
        all &= ok;
    };

    clear(1.0f);
    draw(middle.Get(), red_ps.Get(), 0x5, less.Get(), 0);
    draw(farther.Get(), green_ps.Get(), 0xf, less.Get(), 0);
    expect("4x depth: farther draw takes the untouched samples", two_red_two_green);

    clear(1.0f);
    draw(middle.Get(), red_ps.Get(), 0x5, less.Get(), 0);
    draw(nearer.Get(), green_ps.Get(), 0xf, less.Get(), 0);
    expect("4x depth: nearer draw takes every sample", all_green);

    /* The edge puts samples 0 and 2 of the centre pixel inside the first draw. */
    static constexpr Columns split = {all_red, two_red_two_green, all_green, 4};
    clear(1.0f);
    draw(middle_left.Get(), red_ps.Get(), 0xf, less.Get(), 0);
    draw(farther.Get(), green_ps.Get(), 0xf, less.Get(), 0);
    expect("4x depth: edge kept per sample", two_red_two_green, &split);

    clear(1.0f);
    draw(middle.Get(), red_ps.Get(), 0x3, stencil_write.Get(), 1);
    draw(middle.Get(), green_ps.Get(), 0xf, stencil_equal.Get(), 0);
    expect("4x stencil: equal passes the unwritten samples", two_red_two_green);

    clear(1.0f);
    draw(middle.Get(), red_ps.Get(), 0xf, less_no_write.Get(), 0);
    draw(farther.Get(), green_ps.Get(), 0xf, less.Get(), 0);
    expect("4x depth: no depth write", all_green);

    clear(0.25f);
    draw(middle.Get(), red_ps.Get(), 0xf, less.Get(), 0);
    expect("4x depth: cleared to 0.25 on every sample", all_blue);

    ctx->OMSetDepthStencilState(nullptr, 0);
    return all;
}

static int run(bool warp, bool qualify, bool wine_software, bool matrix, bool levels_only,
    bool refusals_only, bool depth_only)
{
    ComPtr<IDXGIFactory1> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    if (warp) {
        ComPtr<IDXGIFactory4> factory4;
        CHECK(factory.As(&factory4));
        CHECK(factory4->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else if (wine_software) {
        CHECK(factory->EnumAdapters(0, &adapter));
    } else {
        for (UINT index = 0; factory->EnumAdapters(index, &adapter) == S_OK; ++index) {
            DXGI_ADAPTER_DESC desc = {};
            if (SUCCEEDED(adapter->GetDesc(&desc)) && desc.VendorId == 0x10de &&
                desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
    }
    if (!adapter) {
        fprintf(stderr, "Requested adapter missing\n");
        return 1;
    }

    if (levels_only)
        return device_levels(adapter.Get());
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> ctx;
    const D3D_FEATURE_LEVEL requested = D3D_FEATURE_LEVEL_10_1;
    D3D_FEATURE_LEVEL actual = {};
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
        &requested, 1, D3D11_SDK_VERSION, &device, &actual, &ctx));
    if (!osvgpu_test_adapter_identity(device.Get(), adapter.Get()) || actual != requested)
        return 1;
    printf("FeatureLevel=0x%x\n", static_cast<UINT>(actual));
    if (!report_module(L"d3d11.dll") || !report_module(L"dxgi.dll") ||
        !report_module(L"d3dcompiler_47.dll"))
        return 1;
    if (qualify && !report_module(L"osvgpu-wddm-umd.dll"))
        return 1;
    UINT support = 0, levels = 0;
    CHECK(device->CheckFormatSupport(format, &support));
    CHECK(device->CheckMultisampleQualityLevels(format, 4, &levels));
    printf("%s support=0x%x 4x levels=%u\n", format_name, support, levels);
    const UINT required = D3D11_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET |
        D3D11_FORMAT_SUPPORT_MULTISAMPLE_RESOLVE;
    const bool has_4x = levels && (support & required) == required;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> single, staging;
    ComPtr<ID3D11RenderTargetView> single_rtv;
    CHECK(device->CreateTexture2D(&desc, nullptr, &single));
    CHECK(device->CreateRenderTargetView(single.Get(), nullptr, &single_rtv));
    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.CPUAccessFlags = 0;

    const D3D_SHADER_MACRO full_macros[] = {{"RIGHT_EDGE", "2"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> vs_code, ps_code;
    ComPtr<ID3D11VertexShader> full_vs;
    ComPtr<ID3D11PixelShader> red_ps;
    CHECK(compile_shader("vs", "vs_4_0", full_macros, &vs_code));
    CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), nullptr, &full_vs));
    CHECK(compile_shader("ps", "ps_4_0", nullptr, &ps_code));
    CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(),
        ps_code->GetBufferSize(), nullptr, &red_ps));
    if (qualify && !report_module(L"osvgpu-shader-compiler.dll"))
        return 1;
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    raster.MultisampleEnable = TRUE;
    ComPtr<ID3D11RasterizerState> rs;
    CHECK(device->CreateRasterizerState(&raster, &rs));
    D3D11_VIEWPORT vp = {0, 0, float(width), float(height), 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(rs.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    auto draw = [&](ID3D11RenderTargetView *view, ID3D11VertexShader *vs,
                    ID3D11PixelShader *ps, UINT mask) {
        ctx->OMSetRenderTargets(1, &view, nullptr);
        ctx->OMSetBlendState(nullptr, nullptr, mask);
        ctx->VSSetShader(vs, nullptr, 0);
        ctx->PSSetShader(ps, nullptr, 0);
        ctx->Draw(3, 0);
        ctx->OMSetRenderTargets(0, nullptr, nullptr);
    };
    auto single_control = [&]() {
        ctx->ClearRenderTargetView(single_rtv.Get(), clear_blue);
        draw(single_rtv.Get(), full_vs.Get(), red_ps.Get(), UINT_MAX);
        return readback(device.Get(), ctx.Get(), single.Get(), nullptr, staging.Get(),
            "1x full-mask control", red);
    };
    if (!single_control())
        return 1;
    if (refusals_only) {
        const bool refused = refusals(device.Get());
        const bool after = single_control();
        printf("refusals all failed cleanly=%u device usable after=%u\n", refused, after);
        return refused && after ? 0 : 1;
    }
    if (matrix) {
        static constexpr const char *colors[] = {
            "float4(1,0,0,1)", "float4(0,1,0,1)",
            "float4(0,0,1,1)", "float4(1,1,1,1)",
        };
        ComPtr<ID3D11PixelShader> shaders[ARRAYSIZE(colors)];
        for (UINT i = 0; i < ARRAYSIZE(colors); ++i) {
            const D3D_SHADER_MACRO macros[] = {{"DRAW_COLOR", colors[i]}, {nullptr, nullptr}};
            CHECK(compile_shader("ps", "ps_4_0", macros, ps_code.ReleaseAndGetAddressOf()));
            CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(),
                ps_code->GetBufferSize(), nullptr, &shaders[i]));
        }

        auto run_case = [&](UINT bind_flags, UINT quality) {
            printf("Case bind=0x%x count=4 quality=0x%08x\n", bind_flags, quality);
            D3D11_TEXTURE2D_DESC source_desc = desc;
            source_desc.SampleDesc = {4, quality};
            source_desc.BindFlags = bind_flags;
            ComPtr<ID3D11Texture2D> source, resolved;
            ComPtr<ID3D11RenderTargetView> rtv;
            ComPtr<ID3D11ShaderResourceView> srv;
            if (!check("Create 4x source", device->CreateTexture2D(&source_desc, nullptr, &source))) {
                puts("Views, render, resolve and readback skipped");
                return false;
            }
            D3D11_TEXTURE2D_DESC reported = {};
            source->GetDesc(&reported);
            printf("Created source bind=0x%x count=%u quality=0x%08x\n",
                reported.BindFlags, reported.SampleDesc.Count, reported.SampleDesc.Quality);
            if (reported.BindFlags != bind_flags || reported.SampleDesc.Count != 4 ||
                reported.SampleDesc.Quality != quality)
                return false;

            D3D11_RENDER_TARGET_VIEW_DESC rt_desc = {};
            rt_desc.Format = format;
            rt_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
            if (!check("Create 4x RTV", device->CreateRenderTargetView(source.Get(), &rt_desc, &rtv)))
                return false;
            if (bind_flags & D3D11_BIND_SHADER_RESOURCE) {
                D3D11_SHADER_RESOURCE_VIEW_DESC sr_desc = {};
                sr_desc.Format = format;
                sr_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
                if (!check("Create 4x SRV", device->CreateShaderResourceView(source.Get(), &sr_desc, &srv)))
                    return false;
            }

            D3D11_TEXTURE2D_DESC dest_desc = desc;
            dest_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            if (!check("Create 1x resolve destination",
                    device->CreateTexture2D(&dest_desc, nullptr, &resolved)))
                return false;

            auto render = [&](bool replicated) {
                ctx->ClearRenderTargetView(rtv.Get(), clear_blue);
                for (UINT i = 0; i < ARRAYSIZE(colors); ++i)
                    draw(rtv.Get(), full_vs.Get(), shaders[i].Get(), replicated ? UINT_MAX : 1u << i);
                ctx->Flush();
                return check("Render submission device status", device->GetDeviceRemovedReason());
            };
            static constexpr Color unique_sum = {{510, 510, 510, 1020}};
            static constexpr Color white = {{255, 255, 255, 255}};
            const bool unique = render(false) && readback(device.Get(), ctx.Get(), source.Get(),
                resolved.Get(), staging.Get(), "Unique samples oracle", unique_sum, 4);
            const bool replicated = render(true) && readback(device.Get(), ctx.Get(), source.Get(),
                resolved.Get(), staging.Get(), "Replicated white control", white);
            // The second readback uses the same comparator and already-resolved pixels.
            bool rejected = false;
            if (replicated)
                readback(device.Get(), ctx.Get(), resolved.Get(), nullptr, staging.Get(),
                    "Unique samples oracle on replicated input", unique_sum, 4, false, nullptr, &rejected);
            printf("Case result unique=%u replicated=%u oracle_rejected_replication=%u\n",
                unique, replicated, rejected);
            return unique && replicated && rejected;
        };

        bool all_passed = true;
        for (UINT bind : {UINT(D3D11_BIND_RENDER_TARGET),
                UINT(D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)}) {
            for (UINT quality : {0u, UINT(D3D11_STANDARD_MULTISAMPLE_PATTERN),
                    UINT(D3D11_CENTER_MULTISAMPLE_PATTERN)}) {
                const bool passed = run_case(bind, quality);
                printf("Case outcome=%s\n", passed ? "pass" : "fail");
                all_passed &= passed;
            }
        }
        const bool final_control = single_control();
        return all_passed && final_control ? 0 : 1;
    }
    if (!has_4x) {
        puts("SKIP: 4x unavailable. 1x control passed.");
        return 2;
    }
    if (!warp && !qualify && !wine_software) {
        fputs("Unexpected public 4x capability in the NVIDIA control.\n", stderr);
        return 1;
    }

    ComPtr<ID3D11Texture2D> source, resolved;
    ComPtr<ID3D11RenderTargetView> rtv;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    CHECK(device->CreateTexture2D(&desc, nullptr, &resolved));
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    desc.SampleDesc.Count = 4;
    if (warp)
        desc.SampleDesc.Quality = static_cast<UINT>(D3D11_STANDARD_MULTISAMPLE_PATTERN);
    const UINT requested_quality = desc.SampleDesc.Quality;
    printf("%s 4x requested quality=0x%x\n", format_name, requested_quality);
    CHECK(device->CreateTexture2D(&desc, nullptr, &source));
    source->GetDesc(&desc);
    printf("%s texture reports count=%u quality=0x%x\n", format_name,
        desc.SampleDesc.Count, desc.SampleDesc.Quality);
    if (desc.SampleDesc.Count != 4 || desc.SampleDesc.Quality != requested_quality)
        return 1;
    CHECK(device->CreateRenderTargetView(source.Get(), nullptr, &rtv));

    if (depth_only) {
        const bool passed = depth_cases(device.Get(), ctx.Get(), rtv.Get(), source.Get(),
            resolved.Get(), staging.Get(), desc);
        const bool after = single_control();
        printf("depth cases all passed=%u device usable after=%u\n", passed, after);
        return passed && after ? 0 : 1;
    }

    ctx->ClearRenderTargetView(rtv.Get(), clear_blue);
    if (!readback(device.Get(), ctx.Get(), source.Get(), resolved.Get(), staging.Get(),
            "4x clear resolve", blue))
        return 1;

    // Keep the original geometry check for the partially covered center column.
    ComPtr<ID3D11VertexShader> edge_vs;
    CHECK(compile_shader("vs", "vs_4_0", nullptr, vs_code.ReleaseAndGetAddressOf()));
    CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(),
        vs_code->GetBufferSize(), nullptr, &edge_vs));
    draw(rtv.Get(), edge_vs.Get(), red_ps.Get(), UINT_MAX);
    if (!readback(device.Get(), ctx.Get(), source.Get(), resolved.Get(), staging.Get(),
            "4x edge resolve", red, 1, true))
        return 1;

    ComPtr<ID3D11PixelShader> single_sample_ps[4];
    UINT single_sample_count = 0;
    Color single_sample_sum = {};
    for (UINT mask = 0; mask < 16; ++mask) {
        // Each mask uses a distinct RGBA color. Red is always set so each
        // covered sample contributes a measurable increment over the clear.
        const Color color = {{255, (mask & 1) * 255, ((mask >> 1) & 1) * 255,
            (mask >> 2) * 85}};
        char expression[64];
        snprintf(expression, sizeof(expression), "float4(1, %u, %u, %u.0/255.0)",
            color.rgba[1] / 255, color.rgba[2] / 255, color.rgba[3]);
        const D3D_SHADER_MACRO macros[] = {{"DRAW_COLOR", expression}, {nullptr, nullptr}};
        ComPtr<ID3D11PixelShader> ps;
        CHECK(compile_shader("ps", "ps_4_0", macros, ps_code.ReleaseAndGetAddressOf()));
        CHECK(device->CreatePixelShader(ps_code->GetBufferPointer(),
            ps_code->GetBufferSize(), nullptr, &ps));

        ctx->ClearRenderTargetView(rtv.Get(), clear_blue);
        draw(rtv.Get(), full_vs.Get(), ps.Get(), mask == 15 ? UINT_MAX : mask);
        UINT covered = 0;
        for (UINT bit = 1; bit < 16; bit <<= 1)
            if (mask & bit) ++covered;
        Color sum = {};
        for (UINT c = 0; c < 4; ++c)
            sum.rgba[c] = covered * color.rgba[c] + (4 - covered) * blue.rgba[c];
        char label[32];
        snprintf(label, sizeof(label), "4x mask 0x%x", mask);
        if (!readback(device.Get(), ctx.Get(), source.Get(), resolved.Get(), staging.Get(),
                label, sum, 4))
            return 1;
        if (covered == 1) {
            single_sample_ps[single_sample_count++] = ps;
            for (UINT c = 0; c < 4; ++c)
                single_sample_sum.rgba[c] += color.rgba[c];
        }
    }

    // A mask whose singleton bit aliases another would leave clear samples.
    ctx->ClearRenderTargetView(rtv.Get(), clear_blue);
    for (UINT i = 0; i < 4; ++i)
        draw(rtv.Get(), full_vs.Get(), single_sample_ps[i].Get(), 1u << i);
    if (!readback(device.Get(), ctx.Get(), source.Get(), resolved.Get(), staging.Get(),
            "4x accumulated singletons", single_sample_sum, 4))
        return 1;
    UINT observed[4][2] = {};
    for (UINT axis = 0; axis < 2; ++axis) {
        for (UINT step = 1; step < 16; step += 2) {
            // Viewport center is the center of the probed pixel. Convert
            // (step/16 - 1/2) from pixel space to clip space.
            char edge_position[32];
            snprintf(edge_position, sizeof(edge_position), "(%d.0/%u.0)",
                static_cast<int>(step) - 8, 8 * (axis ? height : width));
            const D3D_SHADER_MACRO macros[] = {
                {"RIGHT_EDGE", edge_position}, {"SWAP_AXES", axis ? "1" : "0"},
                {nullptr, nullptr},
            };
            ComPtr<ID3D11VertexShader> sweep_vs;
            CHECK(compile_shader("vs", "vs_4_0", macros, vs_code.ReleaseAndGetAddressOf()));
            CHECK(device->CreateVertexShader(vs_code->GetBufferPointer(),
                vs_code->GetBufferSize(), nullptr, &sweep_vs));
            for (UINT bit = 0; bit < 4; ++bit) {
                ctx->ClearRenderTargetView(rtv.Get(), clear_blue);
                draw(rtv.Get(), sweep_vs.Get(), red_ps.Get(), 1u << bit);
                Sweep sweep = {axis, false};
                char label[64];
                snprintf(label, sizeof(label), "4x sample-%c bit=%u edge=%u/16",
                    axis ? 'y' : 'x', bit, step);
                if (!readback(device.Get(), ctx.Get(), source.Get(), resolved.Get(), staging.Get(),
                        label, blue, 1, false, &sweep))
                    return 1;
                if (sweep.covered)
                    observed[bit][axis] |= 1u << (step / 2);
            }
        }
    }

    for (UINT bit = 0; bit < 4; ++bit)
        printf("4x bit %u sweep x=0x%02x y=0x%02x expected x=0x%02x y=0x%02x\n",
            bit, observed[bit][0], observed[bit][1],
            sweep_signature(sample_position[bit][0]), sweep_signature(sample_position[bit][1]));

    UINT rows[] = {0, 1, 2, 3};
    if (!matches_identity(observed, rows)) {
        fputs("4x sample identity mismatch against the standard position order.\n", stderr);
        return 1;
    }
    // Each capture row is a draw with a singleton mask under identical
    // geometry. Selecting a different row replays a permuted mask input.
    UINT rejected = 0;
    while (std::next_permutation(rows, rows + 4)) {
        if (matches_identity(observed, rows)) {
            fprintf(stderr, "4x identity accepted permuted bits %u%u%u%u.\n",
                rows[0], rows[1], rows[2], rows[3]);
            return 1;
        }
        ++rejected;
    }
    printf("4x standard sample identity matched; rejected %u permuted mappings\n", rejected);
    return single_control() ? 0 : 1;
}

int main(int argc, char **argv)
{
    bool levels_only = false, refusals_only = false, depth_only = false;
    while (argc > 2) {
        if (!strcmp(argv[argc - 1], "--dump-all")) dump_all = true;
        else if (!strcmp(argv[argc - 1], "--device-levels")) levels_only = true;
        else if (!strcmp(argv[argc - 1], "--refusals")) refusals_only = true;
        else if (!strcmp(argv[argc - 1], "--depth")) depth_only = true;
        else break;
        --argc;
    }
    if (argc > 2 && !strcmp(argv[argc - 1], "--bgra8")) {
        format = DXGI_FORMAT_B8G8R8A8_UNORM;
        format_name = "BGRA8";
        channel_byte[0] = 2;
        channel_byte[2] = 0;
        --argc;
    }
    const bool matrix = argc == 3 && !strcmp(argv[2], "--matrix");
    if ((argc != 2 && !matrix) || (strcmp(argv[1], "--warp") && strcmp(argv[1], "--nvidia") &&
        strcmp(argv[1], "--qualify-nvidia") && strcmp(argv[1], "--wine-software"))) {
        fprintf(stderr, "Usage: %s --warp|--nvidia|--qualify-nvidia|--wine-software "
            "[--matrix] [--bgra8] [--dump-all|--device-levels|--refusals|--depth]\n", argv[0]);
        return 1;
    }
    setvbuf(stdout, nullptr, _IONBF, 0);
    const bool qualify = !strcmp(argv[1], "--qualify-nvidia");
    if (!check("Set process qualification opt-in", SetEnvironmentVariableW(
            L"OSVGPU_RGBA8_4X_QUALIFY", qualify ? L"1" : L"0") ?
                S_OK : HRESULT_FROM_WIN32(GetLastError())))
        return 1;
    const bool wine_software = !strcmp(argv[1], "--wine-software");
    const bool wine = GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "wine_get_version") != nullptr;
    if (wine_software != wine) {
        fputs("Use --wine-software in an isolated software Wine session.\n", stderr);
        return 1;
    }
    return run(!strcmp(argv[1], "--warp"), qualify, wine_software, matrix, levels_only,
        refusals_only, depth_only);
}
