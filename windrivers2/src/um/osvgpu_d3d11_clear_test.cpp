#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdio.h>
#include <string.h>
#include "native_harness/d3d.h"

static bool check(const char *name, HRESULT result)
{
    printf("%s=0x%08lx\n", name, static_cast<unsigned long>(result));
    return SUCCEEDED(result);
}

static bool bind_draw_pipeline(ID3D11Device *device, ID3D11DeviceContext *context,
    bool sample_mip, bool mrt, bool textured_mrt, bool indexed, bool budget_mrt = false)
{
    const char shader[] = R"(
struct Vertex { float4 position : SV_Position; float4 color : COLOR0; };
Vertex vs(float4 p : POSITION, float4 c : COLOR0)
{
    Vertex v;
    v.position = p;
    v.color = c;
    return v;
}
float4 ps(Vertex v) : SV_Target { return v.color; }
struct Targets { float4 first : SV_Target0; float4 second : SV_Target1; };
Targets mrt_ps(Vertex v)
{
    Targets targets;
    targets.first = v.color;
    targets.second = float4(1,1,0,1);
    return targets;
}
struct BudgetTargets {
    float4 a : SV_Target0; float4 b : SV_Target1;
    float4 c : SV_Target2; float4 d : SV_Target3;
    float4 e : SV_Target4; float4 f : SV_Target5;
    float4 g : SV_Target6; float4 h : SV_Target7;
};
BudgetTargets budget_ps(Vertex v)
{
    BudgetTargets t;
    t.a = t.b = t.c = t.d = t.e = t.f = t.g = t.h = v.color;
    return t;
}
Texture2D source : register(t0);
SamplerState point_sampler : register(s0);
float4 sample_ps(Vertex v) : SV_Target
{
    return source.SampleLevel(point_sampler, float2(0.5,0.5), 0);
}
Targets textured_mrt_ps(Vertex v)
{
    float4 color = source.SampleLevel(point_sampler, float2(0.5,0.5), 0);
    Targets targets;
    targets.first = color;
    targets.second = color.brga;
    return targets;
}
)";
    const FLOAT vertices[][8] = {
        {-1,-1,0,1,1,0,0,1}, {-1,3,0,1,1,0,0,1}, {3,-1,0,1,1,0,0,1},
        {-1,-1,0,1,0,1,0,1}, {-1,3,0,1,0,1,0,1}, {3,-1,0,1,0,1,0,1},
    };
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,0,D3D11_INPUT_PER_VERTEX_DATA,0},
        {"COLOR",0,DXGI_FORMAT_R32G32B32A32_FLOAT,0,16,D3D11_INPUT_PER_VERTEX_DATA,0},
    };
    const D3D11_BUFFER_DESC desc = {
        sizeof(vertices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0,
    };
    const D3D11_SUBRESOURCE_DATA data = {vertices, 0, 0};
    // The bound range skips the first element. Each draw also skips one or
    // four elements inside that range before applying its signed base vertex.
    const UINT16 indices[] = {4, 3, 2, 3, 4, 1, 2, 3};
    const D3D11_BUFFER_DESC index_desc = {
        sizeof(indices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_INDEX_BUFFER, 0, 0, 0,
    };
    const D3D11_SUBRESOURCE_DATA index_data = {indices, 0, 0};
    const UINT stride = sizeof(vertices[0]), offset = 0;
    ID3DBlob *vs_code = nullptr, *ps_code = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *layout = nullptr;
    ID3D11Buffer *vertices_gpu = nullptr;
    ID3D11Buffer *indices_gpu = nullptr;
    bool success = false;
    if (!check("CompileVS", D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,
            "vs","vs_4_0",0,0,&vs_code,nullptr))) goto cleanup;
    if (!check("CompilePS", D3DCompile(shader,sizeof(shader)-1,nullptr,nullptr,nullptr,
            budget_mrt ? "budget_ps" : textured_mrt ? "textured_mrt_ps" : mrt ? "mrt_ps" : sample_mip ? "sample_ps" : "ps","ps_4_0",0,0,&ps_code,nullptr))) goto cleanup;
    if (!check("CreateVS", device->CreateVertexShader(vs_code->GetBufferPointer(),
            vs_code->GetBufferSize(),nullptr,&vs))) goto cleanup;
    if (!check("CreatePS", device->CreatePixelShader(ps_code->GetBufferPointer(),
            ps_code->GetBufferSize(),nullptr,&ps))) goto cleanup;
    if (!check("CreateInputLayout", device->CreateInputLayout(elements,ARRAYSIZE(elements),
            vs_code->GetBufferPointer(),vs_code->GetBufferSize(),&layout))) goto cleanup;
    if (!check("CreateVertexBuffer", device->CreateBuffer(&desc,&data,&vertices_gpu))) goto cleanup;
    if (indexed && !check("CreateIndexBuffer",
            device->CreateBuffer(&index_desc,&index_data,&indices_gpu))) goto cleanup;
    context->IASetInputLayout(layout);
    context->IASetVertexBuffers(0,1,&vertices_gpu,&stride,&offset);
    if (indexed) context->IASetIndexBuffer(indices_gpu,DXGI_FORMAT_R16_UINT,sizeof(indices[0]));
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->VSSetShader(vs,nullptr,0);
    context->PSSetShader(ps,nullptr,0);
    success = true;
cleanup:
    if (indices_gpu) indices_gpu->Release();
    if (vertices_gpu) vertices_gpu->Release();
    if (layout) layout->Release();
    if (vs) vs->Release();
    if (ps) ps->Release();
    if (vs_code) vs_code->Release();
    if (ps_code) ps_code->Release();
    return success;
}

static bool test_mrt_word_budget(ID3D11Device *device, ID3D11DeviceContext *context, bool warp)
{
    constexpr UINT width = 64, height = 32, count = 8;
    ID3D11Texture2D *targets[count] = {}, *staging = nullptr, *depth = nullptr;
    ID3D11RenderTargetView *views[count] = {};
    ID3D11DepthStencilView *dsv = nullptr;
    ID3D11DepthStencilState *stencil = nullptr;
    ID3D11BlendState *blend = nullptr;
    D3D11_TEXTURE2D_DESC desc = {width, height, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    D3D11_DEPTH_STENCIL_DESC depth_state = {};
    depth_state.DepthFunc = D3D11_COMPARISON_ALWAYS;
    depth_state.StencilEnable = TRUE;
    depth_state.StencilReadMask = depth_state.StencilWriteMask = 0xff;
    depth_state.FrontFace = depth_state.BackFace = {D3D11_STENCIL_OP_KEEP,
        D3D11_STENCIL_OP_KEEP, D3D11_STENCIL_OP_KEEP, D3D11_COMPARISON_ALWAYS};
    D3D11_BLEND_DESC blend_desc = {};
    auto &rt = blend_desc.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = rt.DestBlend = rt.SrcBlendAlpha = rt.DestBlendAlpha = D3D11_BLEND_ONE;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    const D3D11_VIEWPORT viewport = {0, 0, width, height, 0, 1};
    const UINT draws[] = {5, 6, 8, 5};
    const FLOAT initial[] = {0, 0, 1, 1};
    bool success = false;
    for (UINT i = 0; i < count; ++i)
        if (!check("Create MRT texture", device->CreateTexture2D(&desc, nullptr, &targets[i])) ||
            !check("Create RTV", device->CreateRenderTargetView(targets[i], nullptr, &views[i])))
            goto cleanup;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!check("Create readback", device->CreateTexture2D(&desc, nullptr, &staging))) goto cleanup;
    desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    desc.CPUAccessFlags = 0;
    if (!check("Create D24S8", device->CreateTexture2D(&desc, nullptr, &depth)) ||
        !check("Create DSV", device->CreateDepthStencilView(depth, nullptr, &dsv)) ||
        !check("Create stencil state", device->CreateDepthStencilState(&depth_state, &stencil)) ||
        !check("Create blend state", device->CreateBlendState(&blend_desc, &blend)) ||
        !bind_draw_pipeline(device, context, false, false, false, false, true)) goto cleanup;

    context->RSSetViewports(1, &viewport);
    context->OMSetBlendState(blend, nullptr, UINT_MAX);
    context->OMSetDepthStencilState(stencil, 1);
    context->ClearDepthStencilView(dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1, 0);
    for (UINT active : draws) {
        const UINT expected = warp || active == 5 ? 0xffff00ffu : 0xffff0000u;
        for (UINT i = 0; i < count; ++i) context->ClearRenderTargetView(views[i], initial);
        context->OMSetRenderTargets(active, views, dsv);
        context->Draw(3, 0);
        context->OMSetRenderTargets(0, nullptr, nullptr);
        for (UINT i = 0; i < count; ++i) {
            const UINT wanted = i < active ? expected : 0xffff0000u;
            D3D11_MAPPED_SUBRESOURCE mapped = {};
            context->CopyResource(staging, targets[i]);
            if (!check("Map MRT readback", context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped)))
                goto cleanup;
            UINT mismatches = 0;
            for (UINT y = 0; y < height; ++y) {
                const auto *row = reinterpret_cast<const UINT *>(
                    static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch);
                for (UINT x = 0; x < width; ++x) mismatches += row[x] != wanted;
            }
            context->Unmap(staging, 0);
            printf("MRT=%u slot=%u expected=%08x mismatches=%u/%u\n",
                active, i, wanted, mismatches, width * height);
            if (mismatches) goto cleanup;
        }
        if (!check("GetDeviceRemovedReason", device->GetDeviceRemovedReason())) goto cleanup;
    }
    puts("PASS: blended 1x MRT word-budget and same-device recovery");
    success = true;
cleanup:
    if (blend) blend->Release();
    if (stencil) stencil->Release();
    if (dsv) dsv->Release();
    if (depth) depth->Release();
    if (staging) staging->Release();
    for (UINT i = 0; i < count; ++i) {
        if (views[i]) views[i]->Release();
        if (targets[i]) targets[i]->Release();
    }
    return success;
}

enum class mode {
    clear, budget, fractional, viewport, sample_mip, mip, typeless, d24s8, d32s8,
    depth, indexed_mrt, mixed_mrt, srgb_mrt, textured_mrt, mrt, indexed, draw
};

struct arguments {
    mode selected = mode::clear;
    bool warp_alias = false;
};

static int parse_mode(int, char *const argv[], void *data)
{
    auto &args = *static_cast<arguments *>(data);
    if (!strcmp(argv[0], "--warp") && !args.warp_alias) {
        args.warp_alias = true;
        return 1;
    }
    if (args.selected != mode::clear) return 0;
    static const struct { const char *flag; mode value; } modes[] = {
        {"--mrt-word-budget", mode::budget},
        {"--draw-mip-fractional", mode::fractional},
        {"--draw-mip-viewport", mode::viewport},
        {"--sample-mip", mode::sample_mip},
        {"--draw-mip", mode::mip},
        {"--copy-d24s8-typeless", mode::typeless},
        {"--copy-d24s8", mode::d24s8},
        {"--copy-d32s8", mode::d32s8},
        {"--copy-depth", mode::depth},
        {"--draw-indexed-mrt", mode::indexed_mrt},
        {"--draw-textured-mrt-rgb10a2", mode::mixed_mrt},
        {"--draw-textured-mrt-srgb", mode::srgb_mrt},
        {"--draw-textured-mrt", mode::textured_mrt},
        {"--draw-mrt", mode::mrt},
        {"--draw-indexed", mode::indexed},
        {"--draw", mode::draw},
    };
    for (const auto &entry : modes) {
        if (!strcmp(argv[0], entry.flag)) {
            args.selected = entry.value;
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    arguments args;
    probe_options options;
    if (!probe_parse(argc, argv, parse_mode, &args, &options) ||
        (args.warp_alias && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    if (args.warp_alias) options.adapter = PROBE_WARP;
    const bool budget_mrt = args.selected == mode::budget;
    const bool fractional = args.selected == mode::fractional;
    const bool viewport_only = fractional || args.selected == mode::viewport;
    const bool sample_mip = args.selected == mode::sample_mip;
    const bool mip_draw = sample_mip || viewport_only || args.selected == mode::mip;
    const bool typeless = args.selected == mode::typeless;
    const bool d24s8 = typeless || args.selected == mode::d24s8;
    const bool d32s8 = args.selected == mode::d32s8;
    const bool packed = d24s8 || d32s8;
    const bool depth_copy = packed || args.selected == mode::depth;
    const bool indexed_mrt = args.selected == mode::indexed_mrt;
    const bool mixed_mrt = args.selected == mode::mixed_mrt;
    const bool srgb_mrt = mixed_mrt || args.selected == mode::srgb_mrt;
    const bool textured_mrt = srgb_mrt || args.selected == mode::textured_mrt;
    const bool mrt = textured_mrt || indexed_mrt || args.selected == mode::mrt;
    const bool indexed = indexed_mrt || args.selected == mode::indexed;
    const bool draw = args.selected != mode::clear;
    const D3D11_VIEWPORT viewport = fractional ?
        D3D11_VIEWPORT{8.75f,4.25f,23.5f,19.5f,0,1} :
        D3D11_VIEWPORT{0,0,mip_draw ? 32.0f : 64.0f,32,0,1};
    D3D11_RENDER_TARGET_VIEW_DESC rtv = {};
    setvbuf(stdout, nullptr, _IONBF, 0);
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr, *second_view = nullptr;
    ID3D11Texture2D *second_target = nullptr, *second_staging = nullptr;
    ID3D11BlendState *mrt_blend = nullptr;
    ID3D11RasterizerState *scissor_state = nullptr;
    ID3D11Texture2D *sample_texture = nullptr;
    ID3D11RenderTargetView *source_rtv = nullptr;
    ID3D11ShaderResourceView *source_srv = nullptr;
    ID3D11SamplerState *sampler = nullptr;
    ID3D11Texture2D *depth_src = nullptr, *depth_dst = nullptr;
    ID3D11DepthStencilView *depth_src_view = nullptr, *depth_dst_view = nullptr;
    ID3D11DepthStencilState *depth_equal = nullptr;
    D3D11_TEXTURE2D_DESC desc = {};
    const D3D_FEATURE_LEVEL levels[] = {depth_copy || mrt || budget_mrt ? D3D_FEATURE_LEVEL_10_1 : D3D_FEATURE_LEVEL_10_0};
    int result = 1;
    const HRESULT status = probe_d3d11_create(options.adapter,
        D3D11_CREATE_DEVICE_SINGLETHREADED | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels, 1, &device, &context);
    if (FAILED(status)) {
        fprintf(stderr, "D3D11CreateDevice failed hr=0x%08lx\n", static_cast<unsigned long>(status));
        probe_result(stdout, "device creation", false);
        return probe_finish(stdout, 2);
    }
    printf("FeatureLevel=0x%x\n", static_cast<UINT>(device->GetFeatureLevel()));
    if (budget_mrt) {
        result = test_mrt_word_budget(device, context, options.adapter != PROBE_OURS) ? 0 : 1;
        goto cleanup;
    }
    desc.Width = 64; desc.Height = 32; desc.MipLevels = 1; desc.ArraySize = 1;
    desc.Format = mixed_mrt ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT; desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (mip_draw) {
        desc.Width *= 2; desc.Height *= 2; desc.MipLevels = 2;
        desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    }
    if (!check("CreateTexture2D", device->CreateTexture2D(&desc, nullptr, &target))) goto cleanup;
    rtv.Format = desc.Format;
    rtv.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    rtv.Texture2D.MipSlice = mip_draw ? 1 : 0;
    if (!check("CreateRTV", device->CreateRenderTargetView(target, &rtv, &view))) goto cleanup;
    if (mrt) {
        D3D11_BLEND_DESC blend = {};
        blend.IndependentBlendEnable = TRUE;
        blend.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        blend.RenderTarget[1].RenderTargetWriteMask = textured_mrt ?
            D3D11_COLOR_WRITE_ENABLE_ALL : D3D11_COLOR_WRITE_ENABLE_GREEN;
        D3D11_TEXTURE2D_DESC second_desc = desc;
        D3D11_RENDER_TARGET_VIEW_DESC second_rtv = rtv;
        if (srgb_mrt) {
            second_desc.Format = mixed_mrt ? DXGI_FORMAT_B8G8R8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS;
            second_rtv.Format = mixed_mrt ? DXGI_FORMAT_B8G8R8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        }
        if (!check("CreateSecondTarget",device->CreateTexture2D(&second_desc,nullptr,&second_target)) ||
            !check("CreateSecondRTV",device->CreateRenderTargetView(second_target,&second_rtv,&second_view)) ||
            !check("CreateMrtBlend",device->CreateBlendState(&blend,&mrt_blend))) goto cleanup;
        context->OMSetBlendState(mrt_blend,nullptr,UINT_MAX);
    }
    if (sample_mip || textured_mrt) {
        ID3D11Texture2D *source = target;
        if (textured_mrt) {
            D3D11_TEXTURE2D_DESC source_desc = desc;
            source_desc.Width = source_desc.Height = 4;
            source_desc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
            if (!check("CreateSampleTexture",device->CreateTexture2D(&source_desc,nullptr,&sample_texture)))
                goto cleanup;
            source = sample_texture;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC srv = {};
        srv.Format = desc.Format;
        srv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels = 1;
        if (!check("CreateSourceSRV", device->CreateShaderResourceView(source,&srv,&source_srv)))
            goto cleanup;
        rtv.Texture2D.MipSlice = 0;
        if (!check("CreateSourceRTV", device->CreateRenderTargetView(source,&rtv,&source_rtv)))
            goto cleanup;
        D3D11_SAMPLER_DESC point = {};
        point.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        point.AddressU = point.AddressV = point.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        point.ComparisonFunc = D3D11_COMPARISON_NEVER;
        point.MaxAnisotropy = 1;
        point.MaxLOD = D3D11_FLOAT32_MAX;
        if (!check("CreatePointSampler", device->CreateSamplerState(&point,&sampler)))
            goto cleanup;
        context->PSSetSamplers(0,1,&sampler);
    }
    desc.Width = 64; desc.Height = 32; desc.MipLevels = 1;
    desc.MiscFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING; desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (!check("CreateStaging", device->CreateTexture2D(&desc, nullptr, &staging))) goto cleanup;
    if (mixed_mrt) {
        D3D11_TEXTURE2D_DESC second_desc = desc;
        second_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        if (!check("CreateStagingTarget1", device->CreateTexture2D(&second_desc, nullptr, &second_staging)))
            goto cleanup;
    }
    if (depth_copy) {
        D3D11_TEXTURE2D_DESC depth = desc;
        depth.Format = d24s8 ? DXGI_FORMAT_D24_UNORM_S8_UINT :
            d32s8 ? DXGI_FORMAT_D32_FLOAT_S8X24_UINT : DXGI_FORMAT_D32_FLOAT;
        depth.Usage = D3D11_USAGE_DEFAULT;
        depth.CPUAccessFlags = 0;
        depth.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        if (typeless) {
            depth.Format = DXGI_FORMAT_R24G8_TYPELESS;
            depth.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
        }
        // A typeless resource needs the view's format spelled out.
        D3D11_DEPTH_STENCIL_VIEW_DESC typed = {};
        typed.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
        typed.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
        const D3D11_DEPTH_STENCIL_VIEW_DESC *typed_view = typeless ? &typed : nullptr;
        D3D11_DEPTH_STENCIL_DESC equal = {};
        equal.DepthEnable = TRUE;
        equal.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        equal.DepthFunc = D3D11_COMPARISON_EQUAL;
        equal.StencilEnable = packed;
        equal.StencilReadMask = 0xff;
        equal.FrontFace = equal.BackFace = {
            D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,D3D11_STENCIL_OP_KEEP,
            D3D11_COMPARISON_EQUAL,
        };
        if (!check("CreateDepthSrc", device->CreateTexture2D(&depth,nullptr,&depth_src)) ||
            !check("CreateDepthDst", device->CreateTexture2D(&depth,nullptr,&depth_dst)) ||
            !check("CreateDepthSrcView", device->CreateDepthStencilView(depth_src,typed_view,&depth_src_view)) ||
            !check("CreateDepthDstView", device->CreateDepthStencilView(depth_dst,typed_view,&depth_dst_view)) ||
            !check("CreateDepthEqual", device->CreateDepthStencilState(&equal,&depth_equal)))
            goto cleanup;
        context->OMSetDepthStencilState(depth_equal,0x35);
        if (typeless) {
            // Created only: sampling depth storage is not offered.
            D3D11_SHADER_RESOURCE_VIEW_DESC sampled = {};
            sampled.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            sampled.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sampled.Texture2D.MipLevels = 1;
            ID3D11ShaderResourceView *depth_read = nullptr;
            if (!check("CreateDepthShaderView",
                    device->CreateShaderResourceView(depth_src,&sampled,&depth_read)))
                goto cleanup;
            depth_read->Release();
        }
    }
    if (draw) {
        if (!bind_draw_pipeline(device,context,sample_mip,mrt,textured_mrt,indexed || textured_mrt)) goto cleanup;
        context->RSSetViewports(1,&viewport);
        ID3D11RenderTargetView *views[] = {view,second_view};
        context->OMSetRenderTargets(mrt ? 2 : 1,views,nullptr);
        if (mip_draw && !viewport_only) {
            D3D11_RASTERIZER_DESC raster = {};
            raster.FillMode = D3D11_FILL_SOLID;
            raster.CullMode = D3D11_CULL_BACK;
            raster.DepthClipEnable = TRUE;
            raster.ScissorEnable = TRUE;
            const D3D11_RECT left = {0,0,32,32};
            if (!check("CreateScissorState", device->CreateRasterizerState(&raster,&scissor_state)))
                goto cleanup;
            context->RSSetState(scissor_state);
            context->RSSetScissorRects(1,&left);
        }
    }
    for (UINT frame = 0; frame < 32; ++frame) {
        const FLOAT overwritten[4] = {0, 0, 1, 1};
        const FLOAT untouched[4] = {0, 0, 0, 0};
        // UNORM stores 0.25 as 64. Encoding the sampled 64/255 as sRGB gives 137.
        const UINT expected_second = mixed_mrt ?
            (frame & 1 ? 0xff000089u : 0xff008900u) : srgb_mrt ?
            (frame & 1 ? 0xff890000u : 0xff008900u) : textured_mrt ?
            (frame & 1 ? 0xffff0000u : 0xff00ff00u) : 0xffffff00u;
        const FLOAT intensity = srgb_mrt ? 0.25f : 1.0f;
        const FLOAT color[4] = {frame & 1 ? 0.0f : intensity, frame & 1 ? intensity : 0.0f, 0, 1};
        const UINT expected = mixed_mrt ?
            (frame & 1 ? 0xc0040000u : 0xc0000100u) : srgb_mrt ?
            (frame & 1 ? 0xff004000u : 0xff000040u) : packed ? (frame % 4 == 0 ? 0xff0000ffu : 0xffff0000u) :
            frame & 1 ? (depth_copy ? 0xffff0000u : 0xff00ff00u) : 0xff0000ffu;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        UINT bad = 0;
        context->ClearRenderTargetView(view, textured_mrt ? untouched : overwritten);
        if (mrt) context->ClearRenderTargetView(second_view,textured_mrt ? untouched : overwritten);
        if (sample_mip || textured_mrt) {
            ID3D11ShaderResourceView *unbound = nullptr;
            context->PSSetShaderResources(0,1,&unbound);
            context->ClearRenderTargetView(source_rtv,color);
            context->PSSetShaderResources(0,1,&source_srv);
        }
        if (depth_copy) {
            const FLOAT source = frame & 1 ? 0.5f : 0.0f;
            const FLOAT other = 0.5f - source;
            const UINT8 stencil = frame & 2 ? 0xa6 : 0x35;
            const UINT8 other_stencil = stencil == 0x35 ? 0xa6 : 0x35;
            const UINT aspects = D3D11_CLEAR_DEPTH | (packed ? D3D11_CLEAR_STENCIL : 0);
            context->OMSetRenderTargets(1,&view,nullptr);
            context->ClearDepthStencilView(depth_src_view,aspects,source,stencil);
            context->ClearDepthStencilView(depth_dst_view,aspects,other,other_stencil);
            context->CopySubresourceRegion(depth_dst,0,0,0,0,depth_src,0,nullptr);
            if (!check("DepthCopyStatus",device->GetDeviceRemovedReason())) goto cleanup;
            context->ClearDepthStencilView(depth_src_view,aspects,other,other_stencil);
            context->OMSetRenderTargets(1,&view,depth_dst_view);
        }
        if (draw) {
            if (indexed || (textured_mrt && (frame & 1))) {
                const bool green = (frame & 1) != 0;
                context->DrawIndexed(3,green ? 4 : 1,green ? 2 : -2);
            } else {
                context->Draw(3, packed ? 0 : (frame & 1) * 3);
            }
            if (!check("DrawDeviceStatus", device->GetDeviceRemovedReason())) goto cleanup;
        } else {
            context->ClearRenderTargetView(view, color);
        }
        if (mip_draw) context->CopySubresourceRegion(staging,0,0,0,0,target,1,nullptr);
        else context->CopyResource(staging, target);
        context->Flush();
        if (!check("Map", context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped))) goto cleanup;
        if (!mapped.pData || mapped.RowPitch < desc.Width * sizeof(UINT)) {
            context->Unmap(staging, 0); goto cleanup;
        }
        for (UINT y = 0; y < desc.Height; ++y) {
            const UINT *row = reinterpret_cast<const UINT *>(
                static_cast<const BYTE *>(mapped.pData) + static_cast<SIZE_T>(y) * mapped.RowPitch);
            for (UINT x = 0; x < desc.Width; ++x) {
                const bool covered = fractional ? x >= 8 && x < 31 && y >= 4 && y < 23 :
                    !mip_draw || x < 32;
                const UINT wanted = covered ? expected : 0xffff0000u;
                if (row[x] != wanted) {
                    if (bad < 64)
                        printf("Mismatch x=%u y=%u got=%08x expected=%08x\n",x,y,row[x],wanted);
                    ++bad;
                }
            }
        }
        context->Unmap(staging, 0);
        printf("Frame=%u Operation=%s Expected=%08x Mismatches=%u/2048\n",
            frame, textured_mrt ? (frame & 1 ? "textured-mrt-indexed" : "textured-mrt") :
            indexed ? "draw-indexed" : mip_draw ? "draw-mip" : draw ? "draw" : "clear", expected, bad);
        if (bad) goto cleanup;
        if (mrt) {
            ID3D11Texture2D *readback = second_staging ? second_staging : staging;
            context->CopyResource(readback,second_target);
            if (!check("MapTarget1",context->Map(readback,0,D3D11_MAP_READ,0,&mapped)))
                goto cleanup;
            if (!mapped.pData || mapped.RowPitch < desc.Width * sizeof(UINT)) {
                context->Unmap(readback,0);
                goto cleanup;
            }
            for (UINT y=0;y<desc.Height;y++) {
                const auto *row = reinterpret_cast<const UINT *>(
                    static_cast<const BYTE *>(mapped.pData)+static_cast<SIZE_T>(y)*mapped.RowPitch);
                for (UINT x=0;x<desc.Width;x++) {
                    if (row[x] == expected_second) continue;
                    if (bad < 8)
                        printf("Mismatch Target=1 x=%u y=%u got=%08x expected=%08x\n",x,y,row[x],expected_second);
                    ++bad;
                }
            }
            context->Unmap(readback,0);
            printf("Frame=%u Target=1 Expected=%08x Mismatches=%u/2048\n",frame,expected_second,bad);
            if (bad) goto cleanup;
        }
    }
    if (mixed_mrt) puts("RGB10A2 sampled texture and target 0, BGRA8 sRGB target 1");
    if (srgb_mrt) puts("Second MRT attachment uses an sRGB view");
    puts(textured_mrt ? "PASS: D3D11 16 Draw + 16 DrawIndexed with texture sampling and two targets, 131072 exact pixels" :
        indexed_mrt ? "PASS: D3D11 32 indexed draws to two targets, 131072 exact pixels" :
        indexed ? "PASS: D3D11 32 indexed draws, 65536 exact pixels, no device removal" :
        draw ? "PASS: D3D11 32 shader draws, exact runtime-map readback" :
        "PASS: D3D11 32 frames, 64 vGPU clears, exact runtime-map readback");
    result = 0;
cleanup:
    if (SUCCEEDED(device->GetDeviceRemovedReason()) &&
        !check("drain", probe_d3d11_drain(device, context, 5000))) {
        probe_result(stdout, "drain", false);
        return probe_finish(stdout, 2);
    }
    if (mrt_blend) mrt_blend->Release();
    if (second_view) second_view->Release();
    if (second_target) second_target->Release();
    if (depth_equal) depth_equal->Release();
    if (depth_dst_view) depth_dst_view->Release();
    if (depth_src_view) depth_src_view->Release();
    if (depth_dst) depth_dst->Release();
    if (depth_src) depth_src->Release();
    if (sampler) sampler->Release();
    if (source_srv) source_srv->Release();
    if (source_rtv) source_rtv->Release();
    if (sample_texture) sample_texture->Release();
    if (scissor_state) scissor_state->Release();
    if (view) view->Release();
    if (second_staging) second_staging->Release();
    if (staging) staging->Release();
    if (target) target->Release();
    if (context) context->Release();
    if (device) device->Release();
    probe_result(stdout, budget_mrt ? "mrt word budget" : "clear and draw", result == 0);
    return probe_finish(stdout, result);
}
