// SPDX-License-Identifier: MIT
// What the GPU fetches for each vertex format. A vertex shader compares the
// fetched attribute with the value Direct3D defines for the stored bytes,
// including the defaults for missing components, and colours the triangle green
// or red. The last case is the layout of LogonUI's indexed instanced draw:
// R8_UINT and R16_UINT attributes, instances starting at 42.
//
// Every case uses its own device, so a refused draw does not hide the rest.
// Exit 0: all cases matched. Exit 1: a case did not. Exit 2: setup failure.
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "../src/um/osvgpu_test_adapter.hpp"

static const char source[] = R"(
cbuffer Expected : register(b0) { float4 expected_float; uint4 expected_bits; };
struct Out { float4 position : SV_Position; float4 colour : COLOR; };
Out result(float2 position, bool same)
{
    Out o;
    o.position = float4(position, 0, 1);
    o.colour = same ? float4(0, 1, 0, 1) : float4(1, 0, 0, 1);
    return o;
}
Out vs_float(float2 position : POSITION, float4 value : VALUE)
{
    return result(position, all(abs(value - expected_float) <= float4(0.00002, 0.00002, 0.00002, 0.00002)));
}
Out vs_uint(float2 position : POSITION, uint4 value : VALUE)
{
    return result(position, all(value == expected_bits));
}
Out vs_sint(float2 position : POSITION, int4 value : VALUE)
{
    return result(position, all(value == asint(expected_bits)));
}
Out vs_logon(uint a : BYTES0, uint b : BYTES1, uint c : BYTES2, float2 column : OFFSET,
    uint number : NUMBER0, uint triple : NUMBER1, uint fivefold : NUMBER2,
    uint low : SHORT0, uint high : SHORT1, float2 position : POSITION)
{
    bool same = a == 7 && b == 200 && c == 255 && triple == number * 3 + 1 &&
        fivefold == number * 5 + 2 && low == number + 0x1234 && high == 0xfffe - number;
    return result(position + column, same);
}
float4 ps(Out input) : SV_Target { return input.colour; }
)";

enum Kind { Float, Uint, Sint };
struct Case {
    const char *name;
    DXGI_FORMAT format;
    Kind kind;
    unsigned bytes;
    unsigned char data[16];
    float expected_float[4];
    unsigned expected_bits[4];
};

static const unsigned width = 96, height = 16;

static void check(HRESULT hr, const char *operation)
{
    if (FAILED(hr)) {
        std::printf("%s failed (0x%08lx)\n", operation, static_cast<unsigned long>(hr));
        std::exit(2);
    }
}

struct Device {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D11Texture2D *target = nullptr, *staging = nullptr;
    ID3D11RenderTargetView *view = nullptr;
    ID3D11RasterizerState *raster = nullptr;

    explicit Device(IDXGIAdapter *adapter)
    {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
        D3D_FEATURE_LEVEL selected;
        check(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
            D3D11_SDK_VERSION, &device, &selected, &context), "D3D11CreateDevice");
        D3D11_TEXTURE2D_DESC d = {};
        d.Width = width; d.Height = height; d.MipLevels = d.ArraySize = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        d.BindFlags = D3D11_BIND_RENDER_TARGET;
        check(device->CreateTexture2D(&d, nullptr, &target), "CreateTexture2D");
        d.BindFlags = 0; d.Usage = D3D11_USAGE_STAGING; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        check(device->CreateTexture2D(&d, nullptr, &staging), "CreateStaging");
        check(device->CreateRenderTargetView(target, nullptr, &view), "CreateRenderTargetView");
        D3D11_RASTERIZER_DESC r = {};
        r.FillMode = D3D11_FILL_SOLID; r.CullMode = D3D11_CULL_NONE; r.DepthClipEnable = TRUE;
        check(device->CreateRasterizerState(&r, &raster), "CreateRasterizerState");
        const D3D11_VIEWPORT vp = {0, 0, static_cast<float>(width), static_cast<float>(height), 0, 1};
        context->RSSetViewports(1, &vp);
        context->RSSetState(raster);
        context->OMSetRenderTargets(1, &view, nullptr);
        const float black[4] = {0, 0, 0, 0};
        context->ClearRenderTargetView(view, black);
        context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    }

    ID3D11Buffer *buffer(const void *data, unsigned bytes, UINT bind)
    {
        D3D11_BUFFER_DESC d = {};
        d.ByteWidth = bytes; d.BindFlags = bind;
        const D3D11_SUBRESOURCE_DATA init = {data, 0, 0};
        ID3D11Buffer *out = nullptr;
        check(device->CreateBuffer(&d, &init, &out), "CreateBuffer");
        return out;
    }

    // The shaders and the input layout of one case.
    void program(ID3DBlob *vs_code, ID3DBlob *ps_code, const D3D11_INPUT_ELEMENT_DESC *elements, UINT count)
    {
        ID3D11VertexShader *vs = nullptr;
        ID3D11PixelShader *ps = nullptr;
        ID3D11InputLayout *layout = nullptr;
        check(device->CreateVertexShader(vs_code->GetBufferPointer(), vs_code->GetBufferSize(), nullptr, &vs),
            "CreateVertexShader");
        check(device->CreatePixelShader(ps_code->GetBufferPointer(), ps_code->GetBufferSize(), nullptr, &ps),
            "CreatePixelShader");
        check(device->CreateInputLayout(elements, count, vs_code->GetBufferPointer(),
            vs_code->GetBufferSize(), &layout), "CreateInputLayout");
        context->VSSetShader(vs, nullptr, 0);
        context->PSSetShader(ps, nullptr, 0);
        context->IASetInputLayout(layout);
        vs->Release(); ps->Release(); layout->Release();
    }

    // The colour in the middle of one of six columns, as 0xAABBGGRR.
    bool columns(unsigned *out, HRESULT *removed)
    {
        context->CopyResource(staging, target);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const HRESULT hr = context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
        *removed = device->GetDeviceRemovedReason();
        if (FAILED(hr)) { if (SUCCEEDED(*removed)) *removed = hr; return false; }
        for (unsigned i = 0; i < 6; ++i)
            std::memcpy(&out[i], static_cast<const char *>(mapped.pData) + (height / 2) * mapped.RowPitch +
                (i * (width / 6) + width / 12) * 4, 4);
        context->Unmap(staging, 0);
        return SUCCEEDED(*removed);
    }

    ~Device()
    {
        context->ClearState();
        raster->Release(); view->Release(); staging->Release(); target->Release();
        context->Release(); device->Release();
    }
};

static ID3DBlob *compile(const char *entry, const char *profile)
{
    ID3DBlob *code = nullptr, *errors = nullptr;
    const HRESULT hr = D3DCompile(source, sizeof(source) - 1, nullptr, nullptr, nullptr, entry, profile,
        0, 0, &code, &errors);
    if (FAILED(hr) && errors) std::puts(static_cast<const char *>(errors->GetBufferPointer()));
    check(hr, entry);
    return code;
}

static bool format_case(IDXGIAdapter *adapter, const Case &c, ID3DBlob *const *vs, ID3DBlob *ps_code)
{
    Device d(adapter);
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"VALUE", 0, c.format, 1, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    d.program(vs[c.kind], ps_code, elements, 2);
    const float positions[] = {-1, -1, -1, 3, 3, -1};
    unsigned char values[3 * 16] = {};
    for (unsigned i = 0; i < 3; ++i) std::memcpy(values + i * c.bytes, c.data, c.bytes);
    ID3D11Buffer *streams[2] = {d.buffer(positions, sizeof(positions), D3D11_BIND_VERTEX_BUFFER),
        d.buffer(values, 3 * c.bytes, D3D11_BIND_VERTEX_BUFFER)};
    const UINT strides[2] = {8, c.bytes}, offsets[2] = {0, 0};
    d.context->IASetVertexBuffers(0, 2, streams, strides, offsets);
    unsigned constants[8];
    std::memcpy(constants, c.expected_float, 16);
    std::memcpy(constants + 4, c.expected_bits, 16);
    ID3D11Buffer *cb = d.buffer(constants, sizeof(constants), D3D11_BIND_CONSTANT_BUFFER);
    d.context->VSSetConstantBuffers(0, 1, &cb);
    d.context->Draw(3, 0);
    unsigned pixels[6] = {};
    HRESULT removed = S_OK;
    const bool read = d.columns(pixels, &removed);
    bool match = read;
    for (unsigned i = 0; i < 6; ++i) match = match && pixels[i] == 0xff00ff00u;
    std::printf("%s %-20s (%2d) pixel %08x device 0x%08lx\n", match ? "PASS" : "FAIL", c.name,
        static_cast<int>(c.format), pixels[0], static_cast<unsigned long>(removed));
    cb->Release(); streams[0]->Release(); streams[1]->Release();
    return match;
}

static bool logon_case(IDXGIAdapter *adapter, ID3DBlob *vs_code, ID3DBlob *ps_code)
{
    Device d(adapter);
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"BYTES", 0, DXGI_FORMAT_R8_UINT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"BYTES", 1, DXGI_FORMAT_R8_UINT, 0, 1, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"BYTES", 2, DXGI_FORMAT_R8_UINT, 0, 2, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"OFFSET", 0, DXGI_FORMAT_R32G32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"NUMBER", 0, DXGI_FORMAT_R32_UINT, 1, 8, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"NUMBER", 1, DXGI_FORMAT_R32_UINT, 1, 12, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"NUMBER", 2, DXGI_FORMAT_R32_UINT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"SHORT", 0, DXGI_FORMAT_R16_UINT, 1, 20, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"SHORT", 1, DXGI_FORMAT_R16_UINT, 1, 22, D3D11_INPUT_PER_INSTANCE_DATA, 1},
        {"POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 2, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    d.program(vs_code, ps_code, elements, 10);
    const unsigned char bytes[9] = {7, 200, 255, 7, 200, 255, 7, 200, 255};
    struct Instance { float column[2]; unsigned number, triple, fivefold; unsigned short low, high; };
    static_assert(sizeof(Instance) == 24, "instance stride");
    Instance instances[48] = {};
    for (unsigned n = 0; n < 48; ++n) {
        // Instances 42..47 fill the six columns; the earlier ones are off screen.
        instances[n].column[0] = n >= 42 ? (n - 42) / 3.0f : 10.0f;
        instances[n].number = n;
        instances[n].triple = n * 3 + 1;
        instances[n].fivefold = n * 5 + 2;
        instances[n].low = static_cast<unsigned short>(n + 0x1234);
        instances[n].high = static_cast<unsigned short>(0xfffe - n);
    }
    // One triangle over the first of the six columns.
    const float positions[] = {-1, -3, -1, 3, -2.0f / 3.0f - 0.001f, 0};
    ID3D11Buffer *streams[3] = {d.buffer(bytes, sizeof(bytes), D3D11_BIND_VERTEX_BUFFER),
        d.buffer(instances, sizeof(instances), D3D11_BIND_VERTEX_BUFFER),
        d.buffer(positions, sizeof(positions), D3D11_BIND_VERTEX_BUFFER)};
    const UINT strides[3] = {3, 24, 8}, offsets[3] = {0, 0, 0};
    d.context->IASetVertexBuffers(0, 3, streams, strides, offsets);
    const unsigned short indices[3] = {0, 1, 2};
    ID3D11Buffer *index = d.buffer(indices, sizeof(indices), D3D11_BIND_INDEX_BUFFER);
    d.context->IASetIndexBuffer(index, DXGI_FORMAT_R16_UINT, 0);
    d.context->DrawIndexedInstanced(3, 6, 0, 0, 42);
    unsigned pixels[6] = {};
    HRESULT removed = S_OK;
    bool match = d.columns(pixels, &removed);
    for (unsigned i = 0; i < 6; ++i) match = match && pixels[i] == 0xff00ff00u;
    std::printf("%s LogonUI indexed layout  columns %08x %08x %08x %08x %08x %08x device 0x%08lx\n",
        match ? "PASS" : "FAIL", pixels[0], pixels[1], pixels[2], pixels[3], pixels[4], pixels[5],
        static_cast<unsigned long>(removed));
    index->Release();
    for (ID3D11Buffer *s : streams) s->Release();
    return match;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // Values are exact in the format where they can be; the bytes are little endian.
#define F(a, b, c, d) {a, b, c, d}, {0, 0, 0, 0}
#define U(a, b, c, d) {0, 0, 0, 0}, {a, b, c, d}
#define I(a, b, c, d) {0, 0, 0, 0}, {static_cast<unsigned>(a), static_cast<unsigned>(b), \
    static_cast<unsigned>(c), static_cast<unsigned>(d)}
    static const Case cases[] = {
        {"R16G16B16A16_FLOAT", DXGI_FORMAT_R16G16B16A16_FLOAT, Float, 8,
            {0x00,0x3e, 0x80,0xc0, 0x00,0x38, 0x40,0x56}, F(1.5f, -2.25f, 0.5f, 100.0f)},
        {"R16G16B16A16_UNORM", DXGI_FORMAT_R16G16B16A16_UNORM, Float, 8,
            {0xff,0xff, 0x00,0x00, 0x33,0x33, 0xcc,0xcc}, F(1.0f, 0.0f, 0.2f, 0.8f)},
        {"R16G16B16A16_UINT", DXGI_FORMAT_R16G16B16A16_UINT, Uint, 8,
            {0x34,0x12, 0xfe,0xff, 0x01,0x00, 0x00,0x80}, U(0x1234u, 0xfffeu, 1u, 0x8000u)},
        {"R16G16B16A16_SNORM", DXGI_FORMAT_R16G16B16A16_SNORM, Float, 8,
            {0xff,0x7f, 0x00,0x80, 0x00,0x00, 0x01,0x80}, F(1.0f, -1.0f, 0.0f, -1.0f)},
        {"R16G16B16A16_SINT", DXGI_FORMAT_R16G16B16A16_SINT, Sint, 8,
            {0xff,0xff, 0x00,0x80, 0xff,0x7f, 0x05,0x00}, I(-1, -32768, 32767, 5)},
        {"R10G10B10A2_UNORM", DXGI_FORMAT_R10G10B10A2_UNORM, Float, 4,
            {0xff,0x03,0x00,0x80}, F(1.0f, 0.0f, 0.0f, 2.0f / 3.0f)},
        {"R10G10B10A2_UINT", DXGI_FORMAT_R10G10B10A2_UINT, Uint, 4,
            {0x01,0x08,0x30,0x40}, U(1u, 2u, 3u, 1u)},
        {"R11G11B10_FLOAT", DXGI_FORMAT_R11G11B10_FLOAT, Float, 4,
            {0xe0,0x03,0x1a,0x80}, F(1.5f, 0.25f, 2.0f, 1.0f)},
        {"R8G8B8A8_UNORM", DXGI_FORMAT_R8G8B8A8_UNORM, Float, 4,
            {255,0,51,204}, F(1.0f, 0.0f, 0.2f, 0.8f)},
        {"R8G8B8A8_UINT", DXGI_FORMAT_R8G8B8A8_UINT, Uint, 4, {1,200,255,7}, U(1u, 200u, 255u, 7u)},
        {"R8G8B8A8_SNORM", DXGI_FORMAT_R8G8B8A8_SNORM, Float, 4,
            {127,128,0,129}, F(1.0f, -1.0f, 0.0f, -1.0f)},
        {"R8G8B8A8_SINT", DXGI_FORMAT_R8G8B8A8_SINT, Sint, 4, {0xff,0x80,0x7f,5}, I(-1, -128, 127, 5)},
        {"R16G16_FLOAT", DXGI_FORMAT_R16G16_FLOAT, Float, 4,
            {0x00,0x3e, 0x80,0xc0}, F(1.5f, -2.25f, 0.0f, 1.0f)},
        {"R16G16_UNORM", DXGI_FORMAT_R16G16_UNORM, Float, 4,
            {0xff,0xff, 0x33,0x33}, F(1.0f, 0.2f, 0.0f, 1.0f)},
        {"R16G16_UINT", DXGI_FORMAT_R16G16_UINT, Uint, 4, {0x34,0x12, 0xfe,0xff}, U(0x1234u, 0xfffeu, 0u, 1u)},
        {"R16G16_SNORM", DXGI_FORMAT_R16G16_SNORM, Float, 4,
            {0xff,0x7f, 0x00,0x80}, F(1.0f, -1.0f, 0.0f, 1.0f)},
        {"R16G16_SINT", DXGI_FORMAT_R16G16_SINT, Sint, 4, {0xff,0xff, 0x00,0x80}, I(-1, -32768, 0, 1)},
        {"R32_FLOAT", DXGI_FORMAT_R32_FLOAT, Float, 4, {0x00,0x00,0xc0,0x3f}, F(1.5f, 0.0f, 0.0f, 1.0f)},
        {"R32_UINT", DXGI_FORMAT_R32_UINT, Uint, 4, {0x78,0x56,0x34,0x12}, U(0x12345678u, 0u, 0u, 1u)},
        {"R32_SINT", DXGI_FORMAT_R32_SINT, Sint, 4, {0xfb,0xff,0xff,0xff}, I(-5, 0, 0, 1)},
        {"R8G8_UNORM", DXGI_FORMAT_R8G8_UNORM, Float, 2, {255,51}, F(1.0f, 0.2f, 0.0f, 1.0f)},
        {"R8G8_UINT", DXGI_FORMAT_R8G8_UINT, Uint, 2, {200,7}, U(200u, 7u, 0u, 1u)},
        {"R8G8_SNORM", DXGI_FORMAT_R8G8_SNORM, Float, 2, {127,128}, F(1.0f, -1.0f, 0.0f, 1.0f)},
        {"R8G8_SINT", DXGI_FORMAT_R8G8_SINT, Sint, 2, {0xff,0x80}, I(-1, -128, 0, 1)},
        {"R16_FLOAT", DXGI_FORMAT_R16_FLOAT, Float, 2, {0x00,0x3e}, F(1.5f, 0.0f, 0.0f, 1.0f)},
        {"R16_UNORM", DXGI_FORMAT_R16_UNORM, Float, 2, {0x33,0x33}, F(0.2f, 0.0f, 0.0f, 1.0f)},
        {"R16_UINT", DXGI_FORMAT_R16_UINT, Uint, 2, {0x34,0x12}, U(0x1234u, 0u, 0u, 1u)},
        {"R16_SNORM", DXGI_FORMAT_R16_SNORM, Float, 2, {0x00,0x80}, F(-1.0f, 0.0f, 0.0f, 1.0f)},
        {"R16_SINT", DXGI_FORMAT_R16_SINT, Sint, 2, {0x00,0x80}, I(-32768, 0, 0, 1)},
        {"R8_UNORM", DXGI_FORMAT_R8_UNORM, Float, 1, {51}, F(0.2f, 0.0f, 0.0f, 1.0f)},
        {"R8_UINT", DXGI_FORMAT_R8_UINT, Uint, 1, {200}, U(200u, 0u, 0u, 1u)},
        {"R8_SNORM", DXGI_FORMAT_R8_SNORM, Float, 1, {128}, F(-1.0f, 0.0f, 0.0f, 1.0f)},
        {"R8_SINT", DXGI_FORMAT_R8_SINT, Sint, 1, {0x80}, I(-128, 0, 0, 1)},
    };
#undef F
#undef U
#undef I
    ID3DBlob *vs[3] = {compile("vs_float", "vs_4_0"), compile("vs_uint", "vs_4_0"),
        compile("vs_sint", "vs_4_0")};
    ID3DBlob *logon_vs = compile("vs_logon", "vs_4_0"), *ps = compile("ps", "ps_4_0");
    IDXGIFactory *factory = nullptr;
    IDXGIAdapter *adapter = nullptr;
    check(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory)), "CreateDXGIFactory");
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) { std::puts("Open Source vGPU adapter not found"); return 2; }
    {
        Device first(adapter);
        if (!osvgpu_test_adapter_identity(first.device, adapter)) return 2;
    }
    unsigned passed = 0, total = 0;
    for (const Case &c : cases) { ++total; passed += format_case(adapter, c, vs, ps); }
    ++total;
    passed += logon_case(adapter, logon_vs, ps);
    std::printf("%s: %u of %u cases matched\n", passed == total ? "PASS" : "FAIL", passed, total);
    return passed == total ? 0 : 1;
}
