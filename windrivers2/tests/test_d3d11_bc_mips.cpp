// SPDX-License-Identifier: MIT
// Samples every level of block-linear BC3_UNORM and BC1_UNORM_SRGB mip chains
// on the vGPU and on WARP in one process and compares every texel (card #329).
// The vGPU makes and samples these chains only in a build with
// OSVGPU_INTERNAL_BC3_MIP_SAMPLE, OSVGPU_INTERNAL_BC1_SRGB_MIP_SAMPLE and
// OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV set.
//
// Every compressed block of a chain holds one colour of its own (a permutation
// of the 16-bit colours numbers them), so a read from the wrong block, level or
// offset shows as another colour. Each level is drawn texel for texel with a
// point sampler, pixel stage, t0 with s0, twice: through a view of the whole
// chain with SampleLevel(level), and through a view of that level alone with
// SampleLevel(0). The target is cleared to a colour no texel decodes to, so a
// dropped draw shows. Each vGPU picture is compared with WARP's and with the
// block colours decoded here.
//
// Usage: test_d3d11_bc_mips [--warp-only | --decode <file>]
// --warp-only compares WARP with the colours decoded here, to check the test.
// --decode (card #366) judges nothing. It makes one 256x256 chain of nine
// levels in each format from pseudo-random blocks (unequal endpoints, mixed
// indices, both BC1 modes and both BC4 alpha modes), draws every level texel
// for texel on WARP and on the vGPU, BC3_UNORM into an RGBA8 target and
// BC1_UNORM_SRGB into an RGBA8 sRGB target (which puts the view's linear value
// back into sRGB space), and writes the blocks and both readings to <file> for
// tools/bc_decode_check.py. Exit 0: every level was drawn on both and no texel
// holds the clear colour on the vGPU's side more often than on WARP's.
// Exit 0: every level drawn and within the tolerance. 1: otherwise. 2: setup.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "native_harness/d3d.h"

static const char shaders[] = R"(
Texture2D image : register(t0);
SamplerState state : register(s0);
cbuffer Level : register(b0) { float2 extent; float lod; float unused; };
float4 vs(float2 p : POSITION) : SV_Position { return float4(p, 0, 1); }
float4 ps(float4 at : SV_Position) : SV_Target {
    return image.SampleLevel(state, at.xy / extent, lod); }
)";

// The largest per-channel difference accepted between two decodes of one texel.
static const unsigned TOLERANCE = 2;
static const UINT TARGET = 512, CLEARED = 0x00ff00ffu; /* magenta, alpha 0 */
static int failures;

struct Chain { DXGI_FORMAT format; const char *name; UINT width, height, levels; };
// 16x8 and 64x64 clamp the block height at once or a few levels down; 300x180 is
// not a power of two; 68x340 and 512x512 start at the largest block height.
static const Chain chains[] = {
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 16, 8, 3},
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 64, 64, 7},
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 300, 180, 9},
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 68, 340, 9},
    {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 512, 512, 10},
    {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 16, 8, 3},
    {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 64, 64, 7},
    {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 300, 180, 9},
    {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 68, 340, 9},
    {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 512, 512, 10},
};

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("%s failed: 0x%08lx\n", operation, static_cast<unsigned long>(hr));
        probe_result(stdout, "D3D11 operation", false);
        std::exit(probe_finish(stdout, 2));
    }
}

static UINT side(UINT base, UINT level) { return base >> level ? base >> level : 1; }

// Block number `index` of a chain: its 5:6:5 colour and, for BC3, its alpha.
static UINT colour_of(UINT index) { return (index * 40503u + 0x1234u) & 0xffffu; }
static UINT alpha_of(UINT index) { return (index * 37u + 11u) & 0xffu; }

// What a texel of that block reads as, written to an RGBA8_UNORM target.
static UINT expected(const Chain &chain, UINT index)
{
    const UINT c = colour_of(index);
    const double unit[3] = {(c >> 11) / 31.0, ((c >> 5) & 63u) / 63.0, (c & 31u) / 31.0};
    UINT out = (chain.format == DXGI_FORMAT_BC3_UNORM ? alpha_of(index) : 255u) << 24;
    for (UINT i = 0; i < 3; ++i) {
        double value = unit[i];
        if (chain.format == DXGI_FORMAT_BC1_UNORM_SRGB)
            value = value <= 0.04045 ? value / 12.92 : std::pow((value + 0.055) / 1.055, 2.4);
        out |= static_cast<UINT>(value * 255.0 + 0.5) << (8 * i);
    }
    return out;
}

static unsigned apart(UINT a, UINT b)
{
    unsigned largest = 0;
    for (UINT i = 0; i < 4; ++i) {
        const int d = static_cast<int>((a >> (8 * i)) & 255u) - static_cast<int>((b >> (8 * i)) & 255u);
        const unsigned size = static_cast<unsigned>(d < 0 ? -d : d);
        if (size > largest) largest = size;
    }
    return largest;
}

struct Level { bool drawn; std::vector<UINT> whole, alone; };
struct Result { bool made; HRESULT status; std::vector<UINT> first_block; std::vector<Level> levels; };

struct Side {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11Texture2D *target = nullptr, *copy = nullptr;
    ID3D11RenderTargetView *rtv = nullptr;
    ID3D11Texture2D *srgb_target = nullptr, *srgb_copy = nullptr;
    ID3D11RenderTargetView *srgb_rtv = nullptr;
    ID3D11Buffer *constants = nullptr, *vertices = nullptr;
    ID3D11VertexShader *vs = nullptr;
    ID3D11PixelShader *ps = nullptr;
    ID3D11InputLayout *layout = nullptr;
    ID3D11SamplerState *points = nullptr;
    ID3D11RasterizerState *raster = nullptr;
};

static void drain(const Side &side)
{
    if (FAILED(probe_d3d11_drain(side.device, side.context, 5000))) {
        probe_result(stdout, "context drain", false);
        std::exit(probe_finish(stdout, 1));
    }
}


static Side open_side(probe_adapter adapter)
{
    Side s;
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    if (FAILED(probe_d3d11_create(adapter, 0, &level, 1, &s.device, &s.context))) {
        probe_result(stdout, "device creation", false);
        std::exit(probe_finish(stdout, 2));
    }
    D3D11_TEXTURE2D_DESC desc = {TARGET, TARGET, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(s.device->CreateTexture2D(&desc, nullptr, &s.target), "CreateTarget");
    check(s.device->CreateRenderTargetView(s.target, nullptr, &s.rtv), "CreateRTV");
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(s.device->CreateTexture2D(&desc, nullptr, &s.copy), "CreateStaging");
    D3D11_TEXTURE2D_DESC srgb = {TARGET, TARGET, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, {1, 0},
        D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    check(s.device->CreateTexture2D(&srgb, nullptr, &s.srgb_target), "CreateSrgbTarget");
    check(s.device->CreateRenderTargetView(s.srgb_target, nullptr, &s.srgb_rtv), "CreateSrgbRTV");
    srgb.Usage = D3D11_USAGE_STAGING;
    srgb.BindFlags = 0;
    srgb.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(s.device->CreateTexture2D(&srgb, nullptr, &s.srgb_copy), "CreateSrgbStaging");
    const D3D11_BUFFER_DESC constant_desc = {16, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
    check(s.device->CreateBuffer(&constant_desc, nullptr, &s.constants), "CreateConstants");
    static const float triangle[3][2] = {{-1, -1}, {-1, 3}, {3, -1}};
    const D3D11_BUFFER_DESC vertex_desc = {sizeof(triangle), D3D11_USAGE_IMMUTABLE,
        D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA vertex_data = {triangle, 0, 0};
    check(s.device->CreateBuffer(&vertex_desc, &vertex_data, &s.vertices), "CreateVertices");
    ID3DBlob *code = nullptr;
    check(D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0,
        &code, nullptr), "CompileVS");
    check(s.device->CreateVertexShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &s.vs), "CreateVertexShader");
    const D3D11_INPUT_ELEMENT_DESC element = {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0,
        D3D11_INPUT_PER_VERTEX_DATA, 0};
    check(s.device->CreateInputLayout(&element, 1, code->GetBufferPointer(), code->GetBufferSize(),
        &s.layout), "CreateInputLayout");
    code->Release();
    check(D3DCompile(shaders, sizeof(shaders) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0,
        &code, nullptr), "CompilePS");
    check(s.device->CreatePixelShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr,
        &s.ps), "CreatePixelShader");
    code->Release();
    D3D11_SAMPLER_DESC sampler = {};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    check(s.device->CreateSamplerState(&sampler, &s.points), "CreateSampler");
    D3D11_RASTERIZER_DESC raster = {};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = TRUE;
    check(s.device->CreateRasterizerState(&raster, &s.raster), "CreateRasterizer");
    return s;
}

// The level's picture through `view`, reading its mip `lod`; empty if a call failed.
static std::vector<UINT> draw(Side &s, ID3D11ShaderResourceView *view, UINT width, UINT height,
    float lod, bool into_srgb = false)
{
    ID3D11RenderTargetView *const rtv = into_srgb ? s.srgb_rtv : s.rtv;
    ID3D11Texture2D *const target = into_srgb ? s.srgb_target : s.target;
    ID3D11Texture2D *const copy = into_srgb ? s.srgb_copy : s.copy;
    static const float clear[4] = {1, 0, 1, 0};
    const float constants[4] = {static_cast<float>(width), static_cast<float>(height), lod, 0};
    const UINT stride = 8, offset = 0;
    const D3D11_VIEWPORT viewport = {0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
    s.context->ClearState();
    s.context->UpdateSubresource(s.constants, 0, nullptr, constants, 0, 0);
    s.context->ClearRenderTargetView(rtv, clear);
    s.context->OMSetRenderTargets(1, &rtv, nullptr);
    s.context->RSSetViewports(1, &viewport);
    s.context->RSSetState(s.raster);
    s.context->IASetInputLayout(s.layout);
    s.context->IASetVertexBuffers(0, 1, &s.vertices, &stride, &offset);
    s.context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    s.context->VSSetShader(s.vs, nullptr, 0);
    s.context->PSSetShader(s.ps, nullptr, 0);
    s.context->PSSetConstantBuffers(0, 1, &s.constants);
    s.context->PSSetShaderResources(0, 1, &view);
    s.context->PSSetSamplers(0, 1, &s.points);
    s.context->Draw(3, 0);
    s.context->CopyResource(copy, target);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(s.context->Map(copy, 0, D3D11_MAP_READ, 0, &mapped)))
        return std::vector<UINT>();
    std::vector<UINT> pixels(static_cast<size_t>(width) * height);
    for (UINT y = 0; y < height; ++y)
        std::memcpy(&pixels[static_cast<size_t>(y) * width],
            static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch, width * 4);
    s.context->Unmap(copy, 0);
    return pixels;
}

static Result run(Side &s, const Chain &chain)
{
    Result result = {false, S_OK, {}, {}};
    const UINT block_bytes = chain.format == DXGI_FORMAT_BC3_UNORM ? 16 : 8;
    std::vector<std::vector<BYTE>> data(chain.levels);
    std::vector<D3D11_SUBRESOURCE_DATA> initial(chain.levels);
    UINT index = 0;
    for (UINT level = 0; level < chain.levels; ++level) {
        const UINT across = (side(chain.width, level) + 3) / 4;
        const UINT down = (side(chain.height, level) + 3) / 4;
        result.first_block.push_back(index);
        data[level].assign(static_cast<size_t>(across) * down * block_bytes, 0);
        for (UINT b = 0; b < across * down; ++b, ++index) {
            BYTE *block = &data[level][static_cast<size_t>(b) * block_bytes];
            if (block_bytes == 16) {
                // Both alpha ends equal, every alpha index 0.
                block[0] = block[1] = static_cast<BYTE>(alpha_of(index));
                block += 8;
            }
            // Both colour ends equal, every colour index 0.
            const UINT c = colour_of(index);
            block[0] = block[2] = static_cast<BYTE>(c);
            block[1] = block[3] = static_cast<BYTE>(c >> 8);
        }
        initial[level] = {data[level].data(), across * block_bytes, 0};
    }
    const D3D11_TEXTURE2D_DESC desc = {chain.width, chain.height, chain.levels, 1, chain.format,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *texture = nullptr;
    result.status = s.device->CreateTexture2D(&desc, initial.data(), &texture);
    if (FAILED(result.status)) return result;
    D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
    view_desc.Format = chain.format;
    view_desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    view_desc.Texture2D.MipLevels = chain.levels;
    ID3D11ShaderResourceView *whole = nullptr;
    result.status = s.device->CreateShaderResourceView(texture, &view_desc, &whole);
    if (FAILED(result.status)) { texture->Release(); return result; }
    result.made = true;
    for (UINT level = 0; level < chain.levels; ++level) {
        const UINT width = side(chain.width, level), height = side(chain.height, level);
        Level picture = {true, {}, {}};
        picture.whole = draw(s, whole, width, height, static_cast<float>(level));
        view_desc.Texture2D.MostDetailedMip = level;
        view_desc.Texture2D.MipLevels = 1;
        ID3D11ShaderResourceView *one = nullptr;
        const HRESULT made = s.device->CreateShaderResourceView(texture, &view_desc, &one);
        if (SUCCEEDED(made)) {
            picture.alone = draw(s, one, width, height, 0);
            one->Release();
        }
        picture.drawn = !picture.whole.empty() && !picture.alone.empty();
        result.levels.push_back(picture);
        if (FAILED(s.device->GetDeviceRemovedReason())) break;
    }
    whole->Release();
    texture->Release();
    return result;
}

// One picture against the block colours decoded here and, when given, WARP's.
static void judge(const Chain &chain, UINT level, const char *how, const Result &ours,
    const std::vector<UINT> &picture, const std::vector<UINT> *warp)
{
    const UINT width = side(chain.width, level), height = side(chain.height, level);
    const UINT across = (width + 3) / 4;
    unsigned cleared = 0, off_decode = 0, worst_decode = 0, off_warp = 0, worst_warp = 0;
    for (UINT y = 0; y < height; ++y)
        for (UINT x = 0; x < width; ++x) {
            const size_t at = static_cast<size_t>(y) * width + x;
            const UINT want = expected(chain, ours.first_block[level] + (y / 4) * across + x / 4);
            if (picture[at] == CLEARED) ++cleared;
            const unsigned from_decode = apart(picture[at], want);
            if (from_decode > TOLERANCE) ++off_decode;
            if (from_decode > worst_decode) worst_decode = from_decode;
            if (warp) {
                const unsigned from_warp = apart(picture[at], (*warp)[at]);
                if (from_warp > TOLERANCE) ++off_warp;
                if (from_warp > worst_warp) worst_warp = from_warp;
            }
        }
    const bool good = !cleared && !off_decode && !off_warp;
    if (!good) ++failures;
    std::printf("%s %ux%ux%u level=%u (%ux%u) %s: texels=%u clear=%u decode_off=%u decode_max=%u",
        chain.name, chain.width, chain.height, chain.levels, level, width, height, how,
        width * height, cleared, off_decode, worst_decode);
    if (warp)
        std::printf(" warp_off=%u warp_max=%u", off_warp, worst_warp);
    std::printf(" %s\n", good ? "ok" : "BAD");
}

// xorshift32; the file holds the blocks, so nothing else has to repeat it.
static BYTE next_byte(UINT &state)
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<BYTE>(state >> 11);
}

static void put(FILE *file, const void *data, size_t bytes)
{
    if (std::fwrite(data, 1, bytes, file) != bytes) {
        std::puts("writing the readings failed");
        std::exit(probe_finish(stdout, 2));
    }
}

// One side's readings of a chain: every level through a view of all of it.
static bool decode_side(Side &s, const Chain &chain, const std::vector<std::vector<BYTE>> &data,
    std::vector<std::vector<UINT>> &readings, HRESULT &status)
{
    const UINT block_bytes = chain.format == DXGI_FORMAT_BC3_UNORM ? 16 : 8;
    std::vector<D3D11_SUBRESOURCE_DATA> initial(chain.levels);
    for (UINT level = 0; level < chain.levels; ++level)
        initial[level] = {data[level].data(), (side(chain.width, level) + 3) / 4 * block_bytes, 0};
    const D3D11_TEXTURE2D_DESC desc = {chain.width, chain.height, chain.levels, 1, chain.format,
        {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ID3D11Texture2D *texture = nullptr;
    status = s.device->CreateTexture2D(&desc, initial.data(), &texture);
    if (FAILED(status)) return false;
    ID3D11ShaderResourceView *view = nullptr;
    status = s.device->CreateShaderResourceView(texture, nullptr, &view);
    if (FAILED(status)) { texture->Release(); return false; }
    for (UINT level = 0; level < chain.levels; ++level) {
        readings.push_back(draw(s, view, side(chain.width, level), side(chain.height, level),
            static_cast<float>(level), chain.format == DXGI_FORMAT_BC1_UNORM_SRGB));
        if (readings.back().empty() || FAILED(s.device->GetDeviceRemovedReason())) break;
    }
    view->Release();
    texture->Release();
    return readings.size() == chain.levels && !readings.back().empty();
}

static int decode(Side &reference, Side &ours, const char *path)
{
    static const Chain decoded[] = {
        {DXGI_FORMAT_BC3_UNORM, "BC3_UNORM", 256, 256, 9},
        {DXGI_FORMAT_BC1_UNORM_SRGB, "BC1_UNORM_SRGB", 256, 256, 9},
    };
    FILE *file = std::fopen(path, "wb");
    if (!file) { std::puts("cannot create the readings file"); return 2; }
    put(file, "BCDECOD1", 8);
    int bad = 0;
    UINT seed = 0x366u;
    for (const Chain &chain : decoded) {
        const UINT block_bytes = chain.format == DXGI_FORMAT_BC3_UNORM ? 16 : 8;
        std::vector<std::vector<BYTE>> data(chain.levels);
        for (UINT level = 0; level < chain.levels; ++level) {
            data[level].resize(static_cast<size_t>((side(chain.width, level) + 3) / 4) *
                ((side(chain.height, level) + 3) / 4) * block_bytes);
            for (BYTE &byte : data[level]) byte = next_byte(seed);
        }
        std::vector<std::vector<UINT>> theirs, mine;
        HRESULT their_status = S_OK, my_status = S_OK;
        const bool reference_drew = decode_side(reference, chain, data, theirs, their_status);
        const bool drew = reference_drew && decode_side(ours, chain, data, mine, my_status);
        std::printf("%s %ux%ux%u: warp %s 0x%08lx, vgpu %s 0x%08lx\n", chain.name, chain.width,
            chain.height, chain.levels, reference_drew ? "drawn" : "NOT drawn",
            static_cast<unsigned long>(their_status), drew ? "drawn" : "NOT drawn",
            static_cast<unsigned long>(my_status));
        if (!drew) { ++bad; continue; }
        const UINT head[4] = {static_cast<UINT>(chain.format), chain.width, chain.height, chain.levels};
        put(file, head, sizeof(head));
        for (UINT level = 0; level < chain.levels; ++level) {
            unsigned cleared = 0, reference_cleared = 0, different = 0, largest = 0;
            for (size_t at = 0; at < mine[level].size(); ++at) {
                cleared += mine[level][at] == CLEARED;
                reference_cleared += theirs[level][at] == CLEARED;
                const unsigned d = apart(mine[level][at], theirs[level][at]);
                different += d != 0;
                if (d > largest) largest = d;
            }
            if (cleared > reference_cleared) ++bad;
            std::printf("  level=%u texels=%zu clear=%u warp_clear=%u texels_differing_from_warp=%u largest=%u\n",
                level, mine[level].size(), cleared, reference_cleared, different, largest);
            put(file, data[level].data(), data[level].size());
            put(file, theirs[level].data(), theirs[level].size() * 4);
            put(file, mine[level].data(), mine[level].size() * 4);
        }
    }
    const HRESULT removed = ours.device->GetDeviceRemovedReason();
    if (FAILED(removed)) {
        std::printf("vGPU device removed: 0x%08lx\n", static_cast<unsigned long>(removed));
        ++bad;
    }
    if (std::fclose(file)) { std::puts("closing the readings file failed"); return 2; }
    std::printf("%s: decode readings written, failures=%d\n", bad ? "FAIL" : "PASS", bad);
    return bad ? 1 : 0;
}

struct bc_options {
    bool warp_only = false;
    const char *decode_path = nullptr;
};

static int parse_mode(int argc, char *const argv[], void *data)
{
    auto &mode = *static_cast<bc_options *>(data);
    if (mode.warp_only || mode.decode_path) return 0;
    if (!std::strcmp(argv[0], "--warp-only")) {
        mode.warp_only = true;
        return 1;
    }
    if (argc >= 2 && !std::strcmp(argv[0], "--decode") && argv[1][0] && argv[1][0] != '-') {
        mode.decode_path = argv[1];
        return 2;
    }
    return 0;
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    bc_options mode;
    probe_options options;
    if (!probe_parse(argc, argv, parse_mode, &mode, &options) ||
        ((mode.warp_only || mode.decode_path) && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    if (mode.warp_only) options.adapter = PROBE_WARP;
    const bool reference_only = options.adapter != PROBE_OURS;
    Side reference = open_side(reference_only ? options.adapter : PROBE_WARP);
    Side ours;
    if (!reference_only) ours = open_side(PROBE_OURS);
    if (mode.decode_path) {
        const int status = decode(reference, ours, mode.decode_path);
        drain(reference);
        drain(ours);
        probe_result(stdout, "BC mip decode", status == 0);
        return probe_finish(stdout, status);
    }
    unsigned drawn = 0, wanted = 0;
    for (const Chain &chain : chains) {
        const Result theirs = run(reference, chain);
        if (!theirs.made || theirs.levels.size() != chain.levels) {
            std::printf("%s %ux%ux%u: %s did not draw it (0x%08lx)\n", chain.name,
                chain.width, chain.height, chain.levels,
                options.adapter == PROBE_BASIC_RENDER ? "Basic Render" : "WARP",
                static_cast<unsigned long>(theirs.status));
            probe_result(stdout, "BC mip pictures", false);
            return probe_finish(stdout, 1);
        }
        wanted += 2 * chain.levels;
        const Result mine = reference_only ? theirs : run(ours, chain);
        if (!mine.made) {
            std::printf("%s %ux%ux%u: not made, 0x%08lx BAD\n", chain.name, chain.width,
                chain.height, chain.levels, static_cast<unsigned long>(mine.status));
            ++failures;
            continue;
        }
        for (UINT level = 0; level < chain.levels; ++level) {
            if (level >= mine.levels.size() || !mine.levels[level].drawn) {
                std::printf("%s %ux%ux%u level=%u: not run BAD\n", chain.name, chain.width,
                    chain.height, chain.levels, level);
                ++failures;
                continue;
            }
            drawn += 2;
            judge(chain, level, "whole-view", mine, mine.levels[level].whole,
                reference_only ? nullptr : &theirs.levels[level].whole);
            judge(chain, level, "level-view", mine, mine.levels[level].alone,
                reference_only ? nullptr : &theirs.levels[level].alone);
        }
        if (!reference_only) {
            const HRESULT removed = ours.device->GetDeviceRemovedReason();
            if (FAILED(removed)) {
                std::printf("vGPU device removed: 0x%08lx\n", static_cast<unsigned long>(removed));
                ++failures;
                break;
            }
        }
    }
    drain(reference);
    if (!reference_only) {
        drain(ours);
    }
    std::printf("%s: pictures=%u of %u failures=%d tolerance=%u%s\n",
        failures || drawn != wanted ? "FAIL" : "PASS", drawn, wanted, failures, TOLERANCE,
        options.adapter == PROBE_WARP ? " (WARP against the decode)" :
        options.adapter == PROBE_BASIC_RENDER ? " (Basic Render against the decode)" : "");
    const bool passed = failures == 0 && drawn == wanted;
    probe_result(stdout, "BC mip pictures", passed);
    return probe_finish(stdout, passed ? 0 : 1);
}
