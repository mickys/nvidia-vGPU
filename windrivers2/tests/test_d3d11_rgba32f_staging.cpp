// SPDX-License-Identifier: MIT
// A 2D R32G32B32A32_FLOAT texture read back through a 2D staging texture (card
// #257), on the vGPU and on WARP in one process: staging textures with and
// without creation data, a copy of a sampled texture, a boxed copy, a mapped
// write that travels into a sampled texture and back, and UpdateSubresource on a
// sampled one. Every read is compared byte for byte with the expected texels, and
// the two devices' reads with each other. Nothing is drawn or sampled.
//
// Exit 0 when every call succeeded, every read matched, both devices read the
// same bytes and neither was removed; 1 otherwise; 2 without the adapters.
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

using Bytes = std::vector<unsigned char>;
constexpr UINT TEXEL = 16;
constexpr DXGI_FORMAT FORMAT = DXGI_FORMAT_R32G32B32A32_FLOAT;

static unsigned failures, checks;

// Tightly packed texels; arbitrary bits, so every byte is told apart.
static Bytes pattern(UINT width, UINT height, UINT seed)
{
    Bytes bytes(size_t(width) * height * TEXEL);
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<unsigned char>(seed + i * 13 + i / 251);
    return bytes;
}

static void paste(Bytes &to, UINT to_width, UINT x, UINT y, const unsigned char *from,
    size_t from_pitch, UINT width, UINT height)
{
    for (UINT row = 0; row < height; ++row)
        std::memcpy(&to[((y + row) * size_t(to_width) + x) * TEXEL],
            from + row * from_pitch, size_t(width) * TEXEL);
}

struct Device {
    explicit Device(const char *named) : name(named) {}
    const char *name;
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    std::vector<Bytes> reads; // every read, for the comparison of the devices

    // data: tightly packed, or null. It is handed over with a pitch of its own.
    ID3D11Texture2D *create(const char *what, UINT width, UINT height, D3D11_USAGE usage,
        UINT bind, UINT access, const Bytes *data)
    {
        D3D11_TEXTURE2D_DESC desc = {};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
        desc.Format = FORMAT;
        desc.Usage = usage;
        desc.BindFlags = bind;
        desc.CPUAccessFlags = access;
        const size_t row = size_t(width) * TEXEL, pitch = row + 20;
        Bytes padded;
        D3D11_SUBRESOURCE_DATA initial = {};
        if (data) {
            padded.assign(pitch * height, 0xee);
            for (UINT y = 0; y < height; ++y)
                std::memcpy(&padded[y * pitch], &(*data)[y * row], row);
            initial = {padded.data(), UINT(pitch), 0};
        }
        ID3D11Texture2D *texture = nullptr;
        const HRESULT hr = device->CreateTexture2D(&desc, data ? &initial : nullptr, &texture);
        ++checks;
        failures += FAILED(hr);
        std::printf("%s %ux%u create %s: 0x%08lx\n", name, width, height, what,
            static_cast<unsigned long>(hr));
        return texture;
    }

    // Maps a staging texture for reading and compares its rows.
    void read(const char *what, ID3D11Texture2D *texture, const Bytes &expected,
        UINT width, UINT height)
    {
        ++checks;
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const HRESULT hr = texture ?
            context->Map(texture, 0, D3D11_MAP_READ, 0, &mapped) : E_POINTER;
        Bytes got(expected.size());
        size_t different = expected.size();
        if (SUCCEEDED(hr)) {
            paste(got, width, 0, 0, static_cast<const unsigned char *>(mapped.pData),
                mapped.RowPitch, width, height);
            context->Unmap(texture, 0);
            different = 0;
            for (size_t i = 0; i < got.size(); ++i)
                different += got[i] != expected[i];
        }
        failures += different != 0;
        std::printf("%s %ux%u read %s: map 0x%08lx, row pitch %u, %zu of %zu bytes differ\n",
            name, width, height, what, static_cast<unsigned long>(hr), mapped.RowPitch,
            different, expected.size());
        reads.push_back(got);
    }

    void run(UINT width, UINT height)
    {
        const Bytes first = pattern(width, height, 5), second = pattern(width, height, 91),
            third = pattern(width, height, 177);
        const UINT both = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        ID3D11Texture2D *empty = create("staging without data", width, height,
            D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, nullptr);
        ID3D11Texture2D *filled = create("staging with data", width, height,
            D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, &second);
        ID3D11Texture2D *edited = create("staging read and write", width, height,
            D3D11_USAGE_STAGING, 0, both, nullptr);
        ID3D11Texture2D *sampled = create("sampled with data", width, height,
            D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, &first);
        if (empty && filled && edited && sampled) {
            read("creation data of the staging texture", filled, second, width, height);

            context->CopyResource(empty, sampled);
            read("copy of the sampled texture", empty, first, width, height);

            // Texels (3,2)..(11,7) of the sampled texture to (2,1).
            const D3D11_BOX box = {3, 2, 0, 11, 7, 1};
            context->CopySubresourceRegion(filled, 0, 2, 1, 0, sampled, 0, &box);
            Bytes composite = second;
            paste(composite, width, 2, 1, &first[(2 * size_t(width) + 3) * TEXEL],
                size_t(width) * TEXEL, 8, 5);
            read("boxed copy", filled, composite, width, height);

            D3D11_MAPPED_SUBRESOURCE mapped = {};
            const HRESULT hr = context->Map(edited, 0, D3D11_MAP_WRITE, 0, &mapped);
            ++checks;
            failures += FAILED(hr);
            if (SUCCEEDED(hr)) {
                for (UINT y = 0; y < height; ++y)
                    std::memcpy(static_cast<unsigned char *>(mapped.pData) +
                        y * size_t(mapped.RowPitch), &third[y * size_t(width) * TEXEL],
                        size_t(width) * TEXEL);
                context->Unmap(edited, 0);
            }
            std::printf("%s %ux%u map for write: 0x%08lx\n", name, width, height,
                static_cast<unsigned long>(hr));
            context->CopyResource(sampled, edited);
            context->CopyResource(empty, sampled);
            read("mapped write through the sampled texture", empty, third, width, height);

            // UpdateSubresource: a box at (1,1), 3 by 2, with a wider source pitch.
            const Bytes patch = pattern(4, 2, 33);
            const D3D11_BOX updated = {1, 1, 0, 4, 3, 1};
            context->UpdateSubresource(sampled, 0, &updated, patch.data(), 4 * TEXEL, 0);
            context->CopyResource(empty, sampled);
            Bytes patched = third;
            paste(patched, width, 1, 1, patch.data(), 4 * TEXEL, 3, 2);
            read("boxed UpdateSubresource", empty, patched, width, height);

            context->UpdateSubresource(sampled, 0, nullptr, first.data(), width * TEXEL, 0);
            context->CopyResource(empty, sampled);
            read("whole UpdateSubresource", empty, first, width, height);
        }
        for (ID3D11Texture2D *texture : {empty, filled, edited, sampled})
            if (texture) texture->Release();
        ++checks;
        const HRESULT removed = device->GetDeviceRemovedReason();
        failures += removed != S_OK;
        std::printf("%s %ux%u device removed reason: 0x%08lx\n", name, width, height,
            static_cast<unsigned long>(removed));
    }
};

static bool open(Device &d, IDXGIAdapter *adapter, D3D_DRIVER_TYPE type)
{
    const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    const HRESULT hr = D3D11CreateDevice(adapter, type, nullptr, 0, &level, 1,
        D3D11_SDK_VERSION, &d.device, nullptr, &d.context);
    std::printf("%s device: 0x%08lx\n", d.name, static_cast<unsigned long>(hr));
    return SUCCEEDED(hr);
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIAdapter *adapter = nullptr;
    IDXGIFactory *factory = nullptr;
    if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory), reinterpret_cast<void **>(&factory))))
        return 2;
    for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC info = {};
        adapter->GetDesc(&info);
        if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) {
        std::puts("Open Source vGPU adapter not found");
        return 2;
    }
    Device vgpu{"vGPU"}, warp{"WARP"};
    if (!open(vgpu, adapter, D3D_DRIVER_TYPE_UNKNOWN) ||
        !open(warp, nullptr, D3D_DRIVER_TYPE_WARP) ||
        !osvgpu_test_adapter_identity(vgpu.device, adapter))
        return 2;
    const UINT sizes[][2] = {{17, 9}, {256, 64}};
    for (const auto &size : sizes) {
        warp.run(size[0], size[1]);
        vgpu.run(size[0], size[1]);
    }
    size_t same = 0;
    for (size_t i = 0; i < vgpu.reads.size() && i < warp.reads.size(); ++i)
        same += vgpu.reads[i] == warp.reads[i];
    ++checks;
    const bool equal = !vgpu.reads.empty() && vgpu.reads.size() == warp.reads.size() &&
        same == warp.reads.size();
    failures += !equal;
    std::printf("vGPU and WARP read the same bytes in %zu of %zu reads (WARP made %zu)\n",
        same, vgpu.reads.size(), warp.reads.size());
    std::printf("%s: checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
