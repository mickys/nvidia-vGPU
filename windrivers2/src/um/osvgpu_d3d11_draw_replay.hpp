// SPDX-License-Identifier: MIT
// Repeats on WARP what a library such as Direct2D draws on another Direct3D 11
// device. It replaces the four Draw calls of that device's immediate context, and
// its shader and input layout creation methods. The runtime keeps rewriting
// entries of the context's method table, so the context gets a second table
// instead: its Draw entries lead here, every other entry counts the call and
// jumps through the runtime's live one, and each hook calls what the live table
// holds at that moment. x64 only, single threaded.
//
// It also keeps account of depth and stencil: the states the library creates, and
// at each of its draws the state bound and whether a depth view is. Without a
// depth view neither test runs, so a state alone cannot change a pixel.
//
// With mirroring on, each draw is repeated alone on a WARP device: the same
// shaders, state, buffer and texture bytes (as read back from the first device)
// and the target as it was before the draw. The two targets are compared after
// that one draw, and the replay_* counters add up the result.
#ifndef OSVGPU_D3D11_DRAW_REPLAY_HPP
#define OSVGPU_D3D11_DRAW_REPLAY_HPP
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace draw_replay {

using Microsoft::WRL::ComPtr;

static const char *scene_name = "";
static unsigned draw_number = 0; // draws seen since the caller cleared it
static bool printing = false;    // a line for every replayed draw
static bool mirroring = false;
static bool creating_mirror = false; // objects made for the mirror are not kept
// The account of depth and stencil, over every watched draw of the scenes whose
// names do not start with "d3d-" (those draw with Direct3D themselves).
struct depth_record {
    D3D11_DEPTH_STENCIL_DESC desc;
    bool created;
    unsigned long long bound_at_draws;
};
static depth_record depth_states[32];
static unsigned depth_state_count = 0;
static bool depth_states_overflowed = false;
static unsigned long long depth_draws = 0, depth_view_draws = 0, depth_unset_draws = 0;
static unsigned long long depth_views_created = 0;

static bool library_scene() { return strncmp(scene_name, "d3d-", 4) != 0; }

static depth_record *depth_entry(const D3D11_DEPTH_STENCIL_DESC &desc)
{
    for (unsigned i = 0; i < depth_state_count; ++i)
        if (!memcmp(&depth_states[i].desc, &desc, sizeof(desc)))
            return &depth_states[i];
    if (depth_state_count == sizeof(depth_states) / sizeof(depth_states[0])) {
        depth_states_overflowed = true;
        return nullptr;
    }
    depth_states[depth_state_count].desc = desc;
    return &depth_states[depth_state_count++];
}

static void account_depth(ID3D11DeviceContext *context)
{
    if (!library_scene())
        return;
    ++depth_draws;
    ComPtr<ID3D11DepthStencilView> view;
    context->OMGetRenderTargets(0, nullptr, &view);
    depth_view_draws += view != nullptr;
    ComPtr<ID3D11DepthStencilState> state;
    UINT reference = 0;
    context->OMGetDepthStencilState(&state, &reference);
    if (!state) {
        ++depth_unset_draws;
        return;
    }
    D3D11_DEPTH_STENCIL_DESC desc;
    memset(&desc, 0, sizeof(desc));
    state->GetDesc(&desc);
    if (depth_record *entry = depth_entry(desc))
        ++entry->bound_at_draws;
}

// Prints the account. False if one of the library's draws had a depth view bound:
// its depth state then matters and needs a pixel test of its own.
static bool report_depth()
{
    for (unsigned i = 0; i < depth_state_count; ++i) {
        const depth_record &r = depth_states[i];
        const D3D11_DEPTH_STENCIL_DESC &d = r.desc;
        printf("depth-state %u depth=%d write=%d func=%d stencil=%d read_mask=%u write_mask=%u "
            "front=%d,%d,%d,%d back=%d,%d,%d,%d created=%d bound_at_draws=%llu\n", i, d.DepthEnable,
            d.DepthWriteMask, d.DepthFunc, d.StencilEnable, d.StencilReadMask, d.StencilWriteMask,
            d.FrontFace.StencilFailOp, d.FrontFace.StencilDepthFailOp, d.FrontFace.StencilPassOp,
            d.FrontFace.StencilFunc, d.BackFace.StencilFailOp, d.BackFace.StencilDepthFailOp,
            d.BackFace.StencilPassOp, d.BackFace.StencilFunc, r.created, r.bound_at_draws);
    }
    printf("depth library_draws=%llu with_depth_view=%llu with_no_state_set=%llu "
        "depth_views_created=%llu states=%u%s\n",
        depth_draws, depth_view_draws, depth_unset_draws, depth_views_created, depth_state_count,
        depth_states_overflowed ? " (more states than the table holds)" : "");
    return !depth_view_draws && !depth_states_overflowed;
}
// Draws replayed and compared, draws that differed or could not be replayed, and
// the largest channel difference of any replayed draw. The caller clears them.
static unsigned replay_draws = 0, replay_failed = 0;
static int replay_worst = 0;
// A texel differs when a channel is further apart than this.
static int replay_tolerance = 2;
// For a draw that differs, this many of its differing texels are printed.
static unsigned print_texels = 0;
// A control: the mirror's draw is left out, so every draw that changed its
// target by more than the tolerance has to be reported as differing.
static bool omit_mirror_draw = false;

// Shader bytecode and input layouts, kept to rebuild them on the mirror.
struct shader_record {
    uint64_t hash;
    void *code;
    size_t size;
};
static shader_record shaders[128];
static unsigned shader_count = 0;
struct layout_record {
    uint64_t hash;
    D3D11_INPUT_ELEMENT_DESC elements[16];
    char names[16][32];
    UINT count;
    void *signature;
    size_t size;
};
static layout_record layouts[32];
static unsigned layout_count = 0;

static void *copy_of(const void *data, size_t size)
{
    void *copy = malloc(size ? size : 1);
    if (copy)
        memcpy(copy, data, size);
    return copy;
}

static uint64_t fnv(const void *data, size_t bytes, uint64_t h = 1469598103934665603ull)
{
    const uint8_t *p = static_cast<const uint8_t *>(data);
    for (size_t i = 0; i < bytes; ++i)
        h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

// Each shader and input layout carries the hash it is looked up by.
static const GUID tag = {0x6c1f3a52, 0x2d94, 0x4c3e,
    {0x9a, 0x11, 0x52, 0x0e, 0x7b, 0x63, 0xd1, 0x4f}};

static void mark(ID3D11DeviceChild *object, uint64_t hash)
{
    object->SetPrivateData(tag, sizeof(hash), &hash);
}

static uint64_t read_tag(ID3D11DeviceChild *object)
{
    uint64_t hash = 0;
    UINT size = sizeof(hash);
    if (object && FAILED(object->GetPrivateData(tag, &size, &hash)))
        hash = 1; // created before the hooks
    return hash;
}

static unsigned texel_bytes(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    case DXGI_FORMAT_R16G16B16A16_FLOAT: return 8;
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_A8_UNORM: return 1;
    default: return 4;
    }
}

// One set of original methods per device method table that was patched.
struct table {
    void **methods;
    void *original[24]; // indexed by method number
};
static table tables[4];
static unsigned table_count = 0;

static table *find(void *object)
{
    void **methods = *static_cast<void ***>(object);
    for (unsigned i = 0; i < table_count; ++i)
        if (tables[i].methods == methods)
            return &tables[i];
    return nullptr;
}

static bool replace(void *object, unsigned slot, void *replacement)
{
    table *entry = find(object);
    if (!entry) {
        if (table_count == sizeof(tables) / sizeof(tables[0]))
            return false;
        entry = &tables[table_count++];
        entry->methods = *static_cast<void ***>(object);
    }
    if (entry->methods[slot] == replacement)
        return true;
    DWORD previous = 0;
    if (!VirtualProtect(&entry->methods[slot], sizeof(void *), PAGE_EXECUTE_READWRITE, &previous))
        return false;
    entry->original[slot] = entry->methods[slot];
    entry->methods[slot] = replacement;
    VirtualProtect(&entry->methods[slot], sizeof(void *), previous, &previous);
    return true;
}

#define REPLAY_ORIGINAL(object, slot, type) reinterpret_cast<type>(find(object)->original[slot])

// More than ID3D11DeviceContext4 has; entries past the end are never called.
static const unsigned CONTEXT_SLOTS = 160, THUNK_BYTES = 32;
static uint64_t slot_calls[CONTEXT_SLOTS];
struct redirected {
    void *methods[CONTEXT_SLOTS];
    void **live;
};

// The runtime's table for a context that has the second one.
static void **live_methods(ID3D11DeviceContext *context)
{
    return reinterpret_cast<redirected *>(*reinterpret_cast<void ***>(context))->live;
}

#define REPLAY_LIVE(object, slot, type) reinterpret_cast<type>(live_methods(object)[slot])

// Gives the context its second table, with the replacements in it. Neither
// allocation is freed: the context may outlive the caller.
static bool redirect(ID3D11DeviceContext *context, const unsigned *slots, void *const *hooks,
    unsigned count)
{
    redirected *table = static_cast<redirected *>(VirtualAlloc(nullptr, sizeof(redirected),
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    uint8_t *code = static_cast<uint8_t *>(VirtualAlloc(nullptr, CONTEXT_SLOTS * THUNK_BYTES,
        MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!table || !code)
        return false;
    table->live = *reinterpret_cast<void ***>(context);
    for (unsigned i = 0; i < CONTEXT_SLOTS; ++i) {
        uint8_t *thunk = code + i * THUNK_BYTES;
        const uint64_t entry = reinterpret_cast<uint64_t>(&table->live[i]);
        const uint64_t counter = reinterpret_cast<uint64_t>(&slot_calls[i]);
        thunk[0] = 0x48; thunk[1] = 0xb8;   // mov rax, &slot_calls[i]
        memcpy(thunk + 2, &counter, sizeof(counter));
        thunk[10] = 0x48; thunk[11] = 0xff; thunk[12] = 0x00; // inc qword ptr [rax]
        thunk[13] = 0x48; thunk[14] = 0xb8; // mov rax, &live[i]
        memcpy(thunk + 15, &entry, sizeof(entry));
        thunk[23] = 0xff; thunk[24] = 0x20; // jmp qword ptr [rax]
        table->methods[i] = thunk;
    }
    for (unsigned i = 0; i < count; ++i)
        table->methods[slots[i]] = hooks[i];
    FlushInstructionCache(GetCurrentProcess(), code, CONTEXT_SLOTS * THUNK_BYTES);
    *reinterpret_cast<void ***>(context) = table->methods;
    return true;
}

// A texture's subresources, read through a staging copy.
struct pixels {
    D3D11_TEXTURE2D_DESC desc;
    D3D11_SUBRESOURCE_DATA data[16];
    unsigned count;
};

static void release(pixels &p)
{
    for (unsigned i = 0; i < p.count; ++i)
        free(const_cast<void *>(p.data[i].pSysMem));
    p.count = 0;
}

static bool read_pixels(ID3D11DeviceContext *context, ID3D11Texture2D *texture, pixels &out)
{
    out.count = 0;
    texture->GetDesc(&out.desc);
    const unsigned total = out.desc.MipLevels * out.desc.ArraySize;
    if (total > 16 || out.desc.SampleDesc.Count != 1)
        return false;
    D3D11_TEXTURE2D_DESC desc = out.desc;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(device->CreateTexture2D(&desc, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), texture);
    for (unsigned i = 0; i < total; ++i) {
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        if (FAILED(context->Map(staging.Get(), i, D3D11_MAP_READ, 0, &mapped)))
            return false;
        const unsigned level = i % out.desc.MipLevels;
        const unsigned height = out.desc.Height >> level ? out.desc.Height >> level : 1;
        out.data[i].pSysMem = copy_of(mapped.pData, static_cast<size_t>(mapped.RowPitch) * height);
        out.data[i].SysMemPitch = mapped.RowPitch;
        out.data[i].SysMemSlicePitch = 0;
        context->Unmap(staging.Get(), i);
        ++out.count;
    }
    return true;
}

static ComPtr<ID3D11Texture2D> target_texture(ID3D11DeviceContext *context)
{
    ComPtr<ID3D11RenderTargetView> view;
    context->OMGetRenderTargets(1, &view, nullptr);
    ComPtr<ID3D11Texture2D> texture;
    if (view) {
        ComPtr<ID3D11Resource> resource;
        view->GetResource(&resource);
        resource.As(&texture);
    }
    return texture;
}

static ID3D11Device *mirror_device = nullptr;
static ID3D11DeviceContext *mirror_context = nullptr;

// The whole of a buffer, through a staging copy.
static bool read_buffer(ID3D11DeviceContext *context, ID3D11Buffer *buffer, void *bytes)
{
    D3D11_BUFFER_DESC desc = {};
    buffer->GetDesc(&desc);
    const UINT size = desc.ByteWidth;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = desc.StructureByteStride = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Device> device;
    context->GetDevice(&device);
    ComPtr<ID3D11Buffer> staging;
    if (FAILED(device->CreateBuffer(&desc, nullptr, &staging)))
        return false;
    context->CopyResource(staging.Get(), buffer);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
        return false;
    memcpy(bytes, mapped.pData, size);
    context->Unmap(staging.Get(), 0);
    return true;
}

static ComPtr<ID3D11Buffer> mirror_buffer(ID3D11DeviceContext *context, ID3D11Buffer *source,
    UINT bind)
{
    ComPtr<ID3D11Buffer> result;
    if (!source)
        return result;
    D3D11_BUFFER_DESC desc = {};
    source->GetDesc(&desc);
    uint8_t *bytes = static_cast<uint8_t *>(malloc(desc.ByteWidth));
    if (bytes) {
        if (read_buffer(context, source, bytes)) {
            const D3D11_BUFFER_DESC copy = {desc.ByteWidth, D3D11_USAGE_DEFAULT, bind, 0, 0, 0};
            const D3D11_SUBRESOURCE_DATA initial = {bytes, 0, 0};
            mirror_device->CreateBuffer(&copy, &initial, &result);
        }
        free(bytes);
    }
    return result;
}

static const shader_record *shader_of(ID3D11DeviceChild *shader)
{
    const uint64_t hash = read_tag(shader);
    for (unsigned i = 0; i < shader_count; ++i)
        if (shaders[i].hash == hash)
            return &shaders[i];
    return nullptr;
}

struct draw_call {
    UINT count, first, instances, first_instance;
    INT base_vertex;
    bool indexed, instanced;
};

static const char *replay(ID3D11DeviceContext *context, const draw_call &call,
    const pixels &before, ComPtr<ID3D11Texture2D> &result)
{
    ID3D11DeviceContext *to = mirror_context;
    to->ClearState();
    ComPtr<ID3D11GeometryShader> gs;
    context->GSGetShader(&gs, nullptr, nullptr);
    ComPtr<ID3D11DepthStencilView> depth;
    context->OMGetRenderTargets(0, nullptr, &depth);
    if (gs || depth)
        return "geometry shader or depth view";

    ComPtr<ID3D11VertexShader> vs, mirror_vs;
    ComPtr<ID3D11PixelShader> ps, mirror_ps;
    context->VSGetShader(&vs, nullptr, nullptr);
    context->PSGetShader(&ps, nullptr, nullptr);
    const shader_record *vs_code = shader_of(vs.Get()), *ps_code = shader_of(ps.Get());
    if (!vs_code || !ps_code ||
        FAILED(mirror_device->CreateVertexShader(vs_code->code, vs_code->size, nullptr,
            &mirror_vs)) ||
        FAILED(mirror_device->CreatePixelShader(ps_code->code, ps_code->size, nullptr,
            &mirror_ps)))
        return "shaders";
    to->VSSetShader(mirror_vs.Get(), nullptr, 0);
    to->PSSetShader(mirror_ps.Get(), nullptr, 0);

    ComPtr<ID3D11InputLayout> layout, mirror_layout;
    context->IAGetInputLayout(&layout);
    const uint64_t layout_hash = read_tag(layout.Get());
    for (unsigned i = 0; i < layout_count; ++i)
        if (layouts[i].hash == layout_hash) {
            mirror_device->CreateInputLayout(layouts[i].elements, layouts[i].count,
                layouts[i].signature, layouts[i].size, &mirror_layout);
            break;
        }
    if (layout && !mirror_layout)
        return "input layout";
    to->IASetInputLayout(mirror_layout.Get());
    D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
    context->IAGetPrimitiveTopology(&topology);
    to->IASetPrimitiveTopology(topology);

    ID3D11Buffer *buffers[4] = {};
    UINT strides[4] = {}, offsets[4] = {};
    context->IAGetVertexBuffers(0, 4, buffers, strides, offsets);
    for (unsigned slot = 0; slot < 4; ++slot) {
        ComPtr<ID3D11Buffer> copy = mirror_buffer(context, buffers[slot],
            D3D11_BIND_VERTEX_BUFFER);
        to->IASetVertexBuffers(slot, 1, copy.GetAddressOf(), &strides[slot], &offsets[slot]);
        if (buffers[slot]) buffers[slot]->Release();
    }
    if (call.indexed) {
        ID3D11Buffer *indices = nullptr;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        UINT offset = 0;
        context->IAGetIndexBuffer(&indices, &format, &offset);
        ComPtr<ID3D11Buffer> copy = mirror_buffer(context, indices, D3D11_BIND_INDEX_BUFFER);
        to->IASetIndexBuffer(copy.Get(), format, offset);
        if (indices) indices->Release();
    }
    for (unsigned stage = 0; stage < 2; ++stage) {
        ID3D11Buffer *constants[4] = {};
        if (stage)
            context->PSGetConstantBuffers(0, 4, constants);
        else
            context->VSGetConstantBuffers(0, 4, constants);
        for (unsigned slot = 0; slot < 4; ++slot) {
            ComPtr<ID3D11Buffer> copy = mirror_buffer(context, constants[slot],
                D3D11_BIND_CONSTANT_BUFFER);
            if (stage)
                to->PSSetConstantBuffers(slot, 1, copy.GetAddressOf());
            else
                to->VSSetConstantBuffers(slot, 1, copy.GetAddressOf());
            if (constants[slot]) constants[slot]->Release();
        }
    }

    ID3D11ShaderResourceView *views[4] = {};
    context->PSGetShaderResources(0, 4, views);
    const char *failed = nullptr;
    for (unsigned slot = 0; slot < 4; ++slot) {
        if (!views[slot])
            continue;
        ComPtr<ID3D11Resource> resource;
        views[slot]->GetResource(&resource);
        ComPtr<ID3D11Texture2D> texture, copy;
        ComPtr<ID3D11ShaderResourceView> copy_view;
        pixels contents = {};
        D3D11_SHADER_RESOURCE_VIEW_DESC view_desc = {};
        views[slot]->GetDesc(&view_desc);
        if (FAILED(resource.As(&texture)) || !read_pixels(context, texture.Get(), contents)) {
            failed = "shader resource";
        } else {
            contents.desc.Usage = D3D11_USAGE_DEFAULT;
            contents.desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            contents.desc.CPUAccessFlags = contents.desc.MiscFlags = 0;
            if (FAILED(mirror_device->CreateTexture2D(&contents.desc, contents.data, &copy)) ||
                FAILED(mirror_device->CreateShaderResourceView(copy.Get(), &view_desc,
                    &copy_view)))
                failed = "shader resource copy";
            to->PSSetShaderResources(slot, 1, copy_view.GetAddressOf());
        }
        release(contents);
        views[slot]->Release();
    }
    if (failed)
        return failed;
    ID3D11SamplerState *samplers[4] = {};
    context->PSGetSamplers(0, 4, samplers);
    for (unsigned slot = 0; slot < 4; ++slot) {
        if (!samplers[slot])
            continue;
        D3D11_SAMPLER_DESC desc = {};
        samplers[slot]->GetDesc(&desc);
        ComPtr<ID3D11SamplerState> copy;
        mirror_device->CreateSamplerState(&desc, &copy);
        to->PSSetSamplers(slot, 1, copy.GetAddressOf());
        samplers[slot]->Release();
    }

    ComPtr<ID3D11RasterizerState> raster, mirror_raster;
    context->RSGetState(&raster);
    if (raster) {
        D3D11_RASTERIZER_DESC desc = {};
        raster->GetDesc(&desc);
        if (FAILED(mirror_device->CreateRasterizerState(&desc, &mirror_raster)))
            return "rasterizer state";
    }
    to->RSSetState(mirror_raster.Get());
    UINT viewports = 1, scissors = 1;
    D3D11_VIEWPORT viewport = {};
    context->RSGetViewports(&viewports, &viewport);
    to->RSSetViewports(viewports, &viewport);
    D3D11_RECT scissor = {};
    context->RSGetScissorRects(&scissors, &scissor);
    if (scissors)
        to->RSSetScissorRects(scissors, &scissor);
    ComPtr<ID3D11BlendState> blend, mirror_blend;
    FLOAT factor[4] = {};
    UINT sample_mask = 0;
    context->OMGetBlendState(&blend, factor, &sample_mask);
    if (blend) {
        D3D11_BLEND_DESC desc = {};
        blend->GetDesc(&desc);
        if (FAILED(mirror_device->CreateBlendState(&desc, &mirror_blend)))
            return "blend state";
    }
    to->OMSetBlendState(mirror_blend.Get(), factor, sample_mask);

    D3D11_TEXTURE2D_DESC desc = before.desc;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    desc.CPUAccessFlags = desc.MiscFlags = 0;
    ComPtr<ID3D11RenderTargetView> view;
    if (FAILED(mirror_device->CreateTexture2D(&desc, before.data, &result)) ||
        FAILED(mirror_device->CreateRenderTargetView(result.Get(), nullptr, &view)))
        return "render target";
    to->OMSetRenderTargets(1, view.GetAddressOf(), nullptr);
    if (omit_mirror_draw)
        return nullptr;
    if (call.indexed && call.instanced)
        to->DrawIndexedInstanced(call.count, call.instances, call.first, call.base_vertex,
            call.first_instance);
    else if (call.indexed)
        to->DrawIndexed(call.count, call.first, call.base_vertex);
    else if (call.instanced)
        to->DrawInstanced(call.count, call.instances, call.first, call.first_instance);
    else
        to->Draw(call.count, call.first);
    return nullptr;
}

// Largest channel difference of the first subresources, and how many texels
// differ by more than replay_tolerance.
static void compare(const pixels &a, const pixels &b, unsigned &different, int &worst)
{
    const unsigned bytes = texel_bytes(a.desc.Format);
    different = 0;
    worst = 0;
    for (UINT y = 0; y < a.desc.Height; ++y) {
        const uint8_t *p = static_cast<const uint8_t *>(a.data[0].pSysMem) +
            static_cast<size_t>(y) * a.data[0].SysMemPitch;
        const uint8_t *q = static_cast<const uint8_t *>(b.data[0].pSysMem) +
            static_cast<size_t>(y) * b.data[0].SysMemPitch;
        for (UINT x = 0; x < a.desc.Width; ++x) {
            int texel = 0;
            for (unsigned i = 0; i < bytes; ++i) {
                const int d = abs(static_cast<int>(p[x * bytes + i]) -
                    static_cast<int>(q[x * bytes + i]));
                if (d > texel)
                    texel = d;
            }
            if (texel > worst)
                worst = texel;
            different += texel > replay_tolerance;
        }
    }
}

// The first `print_texels` texels of the first subresources that differ by more
// than replay_tolerance, as bytes: the watched device's, then the mirror's.
static void print_differing(const pixels &a, const pixels &b, unsigned draw)
{
    const unsigned bytes = texel_bytes(a.desc.Format);
    unsigned shown = 0;
    for (UINT y = 0; y < a.desc.Height && shown < print_texels; ++y) {
        const uint8_t *p = static_cast<const uint8_t *>(a.data[0].pSysMem) +
            static_cast<size_t>(y) * a.data[0].SysMemPitch;
        const uint8_t *q = static_cast<const uint8_t *>(b.data[0].pSysMem) +
            static_cast<size_t>(y) * b.data[0].SysMemPitch;
        for (UINT x = 0; x < a.desc.Width && shown < print_texels; ++x) {
            int texel = 0;
            for (unsigned i = 0; i < bytes; ++i) {
                const int d = abs(static_cast<int>(p[x * bytes + i]) -
                    static_cast<int>(q[x * bytes + i]));
                if (d > texel)
                    texel = d;
            }
            if (texel <= replay_tolerance)
                continue;
            ++shown;
            printf("replay-texel %s draw %u x=%u y=%u watched=", scene_name, draw, x, y);
            for (unsigned i = 0; i < bytes; ++i)
                printf("%02x", p[x * bytes + i]);
            printf(" mirror=");
            for (unsigned i = 0; i < bytes; ++i)
                printf("%02x", q[x * bytes + i]);
            printf("\n");
        }
    }
}

static void replay_and_compare(ID3D11DeviceContext *context, const draw_call &call, pixels &before)
{
    const ComPtr<ID3D11Texture2D> target = target_texture(context);
    pixels after = {}, mirrored = {};
    const char *failed = nullptr;
    ComPtr<ID3D11Texture2D> result;
    if (!mirror_device) {
        creating_mirror = true;
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
        if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, &level, 1,
                D3D11_SDK_VERSION, &mirror_device, nullptr, &mirror_context)))
            failed = "WARP device";
        creating_mirror = false;
    }
    if (!failed && (!before.count || !target || !read_pixels(context, target.Get(), after)))
        failed = "target";
    if (!failed) {
        creating_mirror = true;
        failed = replay(context, call, before, result);
        creating_mirror = false;
    }
    if (!failed && !read_pixels(mirror_context, result.Get(), mirrored))
        failed = "mirror readback";
    if (failed) {
        ++replay_failed;
        if (printing)
            printf("replay %s draw %u unsupported: %s\n", scene_name, draw_number, failed);
    } else {
        unsigned changed = 0, different = 0;
        int largest_change = 0, worst = 0;
        compare(before, after, changed, largest_change);
        compare(after, mirrored, different, worst);
        ++replay_draws;
        replay_failed += different != 0;
        if (worst > replay_worst)
            replay_worst = worst;
        if (printing || different)
            printf("replay %s draw %u changed=%u different=%u max_delta=%d\n", scene_name,
                draw_number, changed, different, worst);
        if (different && print_texels)
            print_differing(after, mirrored, draw_number);
    }
    release(before);
    release(after);
    release(mirrored);
}

// ID3D11DeviceContext method numbers, in d3d11.h order.
enum { DRAW_INDEXED = 12, DRAW = 13, DRAW_INDEXED_INSTANCED = 20, DRAW_INSTANCED = 21 };
// ID3D11Device method numbers.
enum { CREATE_INPUT_LAYOUT = 11, CREATE_VERTEX_SHADER = 12, CREATE_GEOMETRY_SHADER = 13,
    CREATE_PIXEL_SHADER = 15, CREATE_DEPTH_STENCIL_VIEW = 10, CREATE_DEPTH_STENCIL_STATE = 21 };

typedef void (STDMETHODCALLTYPE *draw_t)(ID3D11DeviceContext *, UINT, UINT);
typedef void (STDMETHODCALLTYPE *draw_indexed_t)(ID3D11DeviceContext *, UINT, UINT, INT);
typedef void (STDMETHODCALLTYPE *draw_instanced_t)(ID3D11DeviceContext *, UINT, UINT, UINT, UINT);
typedef void (STDMETHODCALLTYPE *draw_indexed_instanced_t)(ID3D11DeviceContext *, UINT, UINT,
    UINT, INT, UINT);

static void before_draw(ID3D11DeviceContext *context, pixels &before)
{
    ++draw_number;
    account_depth(context);
    before.count = 0;
    if (!mirroring)
        return;
    const ComPtr<ID3D11Texture2D> target = target_texture(context);
    if (target)
        read_pixels(context, target.Get(), before);
}

static void STDMETHODCALLTYPE draw(ID3D11DeviceContext *c, UINT count, UINT first)
{
    pixels before;
    before_draw(c, before);
    REPLAY_LIVE(c, DRAW, draw_t)(c, count, first);
    if (mirroring)
        replay_and_compare(c, {count, first, 1, 0, 0, false, false}, before);
}
static void STDMETHODCALLTYPE draw_indexed(ID3D11DeviceContext *c, UINT count, UINT first,
    INT base)
{
    pixels before;
    before_draw(c, before);
    REPLAY_LIVE(c, DRAW_INDEXED, draw_indexed_t)(c, count, first, base);
    if (mirroring)
        replay_and_compare(c, {count, first, 1, 0, base, true, false}, before);
}
static void STDMETHODCALLTYPE draw_instanced(ID3D11DeviceContext *c, UINT count, UINT instances,
    UINT first, UINT first_instance)
{
    pixels before;
    before_draw(c, before);
    REPLAY_LIVE(c, DRAW_INSTANCED, draw_instanced_t)(c, count, instances, first,
        first_instance);
    if (mirroring)
        replay_and_compare(c, {count, first, instances, first_instance, 0, false, true}, before);
}
static void STDMETHODCALLTYPE draw_indexed_instanced(ID3D11DeviceContext *c, UINT count,
    UINT instances, UINT first, INT base, UINT first_instance)
{
    pixels before;
    before_draw(c, before);
    REPLAY_LIVE(c, DRAW_INDEXED_INSTANCED, draw_indexed_instanced_t)(c, count, instances,
        first, base, first_instance);
    if (mirroring)
        replay_and_compare(c, {count, first, instances, first_instance, base, true, true},
            before);
}

static void remember_shader(const void *code, SIZE_T size, ID3D11DeviceChild *shader)
{
    const uint64_t hash = fnv(code, size);
    mark(shader, hash);
    if (creating_mirror)
        return;
    for (unsigned i = 0; i < shader_count; ++i)
        if (shaders[i].hash == hash)
            return;
    if (shader_count < sizeof(shaders) / sizeof(shaders[0]))
        shaders[shader_count++] = {hash, copy_of(code, size), size};
}

#define REPLAY_SHADER(function, type, slot) \
typedef HRESULT (STDMETHODCALLTYPE *function##_t)(ID3D11Device *, const void *, SIZE_T, \
    ID3D11ClassLinkage *, type **); \
static HRESULT STDMETHODCALLTYPE function(ID3D11Device *d, const void *code, SIZE_T size, \
    ID3D11ClassLinkage *linkage, type **shader) \
{ \
    const HRESULT hr = REPLAY_ORIGINAL(d, slot, function##_t)(d, code, size, linkage, shader); \
    if (hr == S_OK && shader && *shader) \
        remember_shader(code, size, *shader); \
    return hr; \
}
REPLAY_SHADER(create_vs, ID3D11VertexShader, CREATE_VERTEX_SHADER)
REPLAY_SHADER(create_gs, ID3D11GeometryShader, CREATE_GEOMETRY_SHADER)
REPLAY_SHADER(create_ps, ID3D11PixelShader, CREATE_PIXEL_SHADER)
#undef REPLAY_SHADER

typedef HRESULT (STDMETHODCALLTYPE *create_layout_t)(ID3D11Device *,
    const D3D11_INPUT_ELEMENT_DESC *, UINT, const void *, SIZE_T, ID3D11InputLayout **);
static HRESULT STDMETHODCALLTYPE create_layout(ID3D11Device *d,
    const D3D11_INPUT_ELEMENT_DESC *elements, UINT count, const void *code, SIZE_T size,
    ID3D11InputLayout **layout)
{
    const HRESULT hr = REPLAY_ORIGINAL(d, CREATE_INPUT_LAYOUT, create_layout_t)(d, elements,
        count, code, size, layout);
    if (hr != S_OK || !layout || !*layout || creating_mirror || count > 16)
        return hr;
    uint64_t hash = fnv(code, size);
    for (UINT i = 0; i < count; ++i) {
        const D3D11_INPUT_ELEMENT_DESC &e = elements[i];
        const UINT values[] = {e.SemanticIndex, static_cast<UINT>(e.Format), e.InputSlot,
            e.AlignedByteOffset, static_cast<UINT>(e.InputSlotClass), e.InstanceDataStepRate};
        hash = fnv(e.SemanticName, strlen(e.SemanticName), fnv(values, sizeof(values), hash));
    }
    mark(*layout, hash);
    for (unsigned i = 0; i < layout_count; ++i)
        if (layouts[i].hash == hash)
            return hr;
    if (layout_count < sizeof(layouts) / sizeof(layouts[0])) {
        layout_record &kept = layouts[layout_count++];
        kept.hash = hash;
        kept.count = count;
        kept.signature = copy_of(code, size);
        kept.size = size;
        for (UINT i = 0; i < count; ++i) {
            kept.elements[i] = elements[i];
            snprintf(kept.names[i], sizeof(kept.names[i]), "%s", elements[i].SemanticName);
            kept.elements[i].SemanticName = kept.names[i];
        }
    }
    return hr;
}

typedef HRESULT (STDMETHODCALLTYPE *create_depth_view_t)(ID3D11Device *, ID3D11Resource *,
    const D3D11_DEPTH_STENCIL_VIEW_DESC *, ID3D11DepthStencilView **);
static HRESULT STDMETHODCALLTYPE create_depth_view(ID3D11Device *d, ID3D11Resource *resource,
    const D3D11_DEPTH_STENCIL_VIEW_DESC *desc, ID3D11DepthStencilView **view)
{
    if (view && !creating_mirror && library_scene())
        ++depth_views_created;
    return REPLAY_ORIGINAL(d, CREATE_DEPTH_STENCIL_VIEW, create_depth_view_t)(d, resource, desc,
        view);
}

typedef HRESULT (STDMETHODCALLTYPE *create_depth_state_t)(ID3D11Device *,
    const D3D11_DEPTH_STENCIL_DESC *, ID3D11DepthStencilState **);
static HRESULT STDMETHODCALLTYPE create_depth_state(ID3D11Device *d,
    const D3D11_DEPTH_STENCIL_DESC *desc, ID3D11DepthStencilState **state)
{
    const HRESULT hr = REPLAY_ORIGINAL(d, CREATE_DEPTH_STENCIL_STATE, create_depth_state_t)(d,
        desc, state);
    if (hr == S_OK && state && *state && !creating_mirror && library_scene()) {
        D3D11_DEPTH_STENCIL_DESC kept;
        memset(&kept, 0, sizeof(kept));
        (*state)->GetDesc(&kept);
        if (depth_record *entry = depth_entry(kept))
            entry->created = true;
    }
    return hr;
}

// Call once for each new device, before the library under study uses it.
static bool attach(ID3D11Device *device, ID3D11DeviceContext *context)
{
    const unsigned slots[] = {DRAW, DRAW_INDEXED, DRAW_INSTANCED, DRAW_INDEXED_INSTANCED};
    void *const hooks[] = {reinterpret_cast<void *>(draw),
        reinterpret_cast<void *>(draw_indexed), reinterpret_cast<void *>(draw_instanced),
        reinterpret_cast<void *>(draw_indexed_instanced)};
    return replace(device, CREATE_INPUT_LAYOUT, reinterpret_cast<void *>(create_layout)) &&
        replace(device, CREATE_VERTEX_SHADER, reinterpret_cast<void *>(create_vs)) &&
        replace(device, CREATE_GEOMETRY_SHADER, reinterpret_cast<void *>(create_gs)) &&
        replace(device, CREATE_PIXEL_SHADER, reinterpret_cast<void *>(create_ps)) &&
        replace(device, CREATE_DEPTH_STENCIL_VIEW,
            reinterpret_cast<void *>(create_depth_view)) &&
        replace(device, CREATE_DEPTH_STENCIL_STATE,
            reinterpret_cast<void *>(create_depth_state)) &&
        redirect(context, slots, hooks, 4);
}

// Prints, for the render just made, the Draw calls and every other context method
// (d3d11.h numbers) that ran, and starts the method counts again.
static void report_methods(const char *side)
{
    printf("methods %s %s draws=%u", scene_name, side, draw_number);
    for (unsigned i = 0; i < CONTEXT_SLOTS; ++i)
        if (slot_calls[i])
            printf(" %u:%llu", i, static_cast<unsigned long long>(slot_calls[i]));
    printf("\n");
    memset(slot_calls, 0, sizeof(slot_calls));
}

} // namespace draw_replay
#endif
