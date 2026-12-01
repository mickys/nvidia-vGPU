// SPDX-License-Identifier: MIT
// 1D R32G32B32A32_FLOAT staging textures (cards #218 and #256), at widths 1, 16,
// 17, 4096 and 8192: created with and without initial data; filled from a
// default 1D texture by CopyResource and by a boxed region copy; written through
// Map and copied back, whole and, after a read/write edit, in part. Each data
// check compares every byte of the texels read through a staging Map; the
// creation checks (15 of the 55) judge only that the creation succeeds.
//
// Also recorded, not judged: what a read or read/write Map of a write-only
// staging texture answers. Compare those lines between the two adapters.
//
// Usage: test_d3d11_staging_1d [--d3d10] [--warp]
// Exit 0: every judged check correct and the device still there. 1: a call
// failed, bytes differed or the device was removed. 2: setup failure.
#include <windows.h>
#include <d3d10.h>
#include <d3d11.h>
#include <dxgi.h>
#include <cstdio>
#include <cstring>
#include <vector>
#include "../src/um/osvgpu_test_adapter.hpp"

static unsigned checks, failures;

// The calls the test needs, through either runtime. Access flags and Map types
// have the same values in both.
struct runtime {
    ID3D11Device *device = nullptr;
    ID3D11DeviceContext *context = nullptr;
    ID3D10Device *ten = nullptr;

    // staging: CPU access `access`. Otherwise a default texture to sample.
    HRESULT create(UINT width, bool staging, UINT access, const void *data, IUnknown **out)
    {
        *out = nullptr;
        if (ten) {
            const D3D10_TEXTURE1D_DESC desc = {width, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT,
                staging ? D3D10_USAGE_STAGING : D3D10_USAGE_DEFAULT,
                staging ? 0u : UINT(D3D10_BIND_SHADER_RESOURCE), access, 0};
            const D3D10_SUBRESOURCE_DATA initial = {data, 0, 0};
            ID3D10Texture1D *texture = nullptr;
            const HRESULT status = ten->CreateTexture1D(&desc, data ? &initial : nullptr,
                &texture);
            *out = texture;
            return status;
        }
        const D3D11_TEXTURE1D_DESC desc = {width, 1, 1, DXGI_FORMAT_R32G32B32A32_FLOAT,
            staging ? D3D11_USAGE_STAGING : D3D11_USAGE_DEFAULT,
            staging ? 0u : UINT(D3D11_BIND_SHADER_RESOURCE), access, 0};
        const D3D11_SUBRESOURCE_DATA initial = {data, 0, 0};
        ID3D11Texture1D *texture = nullptr;
        const HRESULT status = device->CreateTexture1D(&desc, data ? &initial : nullptr,
            &texture);
        *out = texture;
        return status;
    }
    void copy(IUnknown *to, IUnknown *from)
    {
        if (ten)
            ten->CopyResource(static_cast<ID3D10Texture1D *>(to),
                static_cast<ID3D10Texture1D *>(from));
        else
            context->CopyResource(static_cast<ID3D11Texture1D *>(to),
                static_cast<ID3D11Texture1D *>(from));
    }
    // Texels [left, left + count) of `from` to texel x of `to`.
    void copy_box(IUnknown *to, UINT x, IUnknown *from, UINT left, UINT count)
    {
        if (ten) {
            const D3D10_BOX box = {left, 0, 0, left + count, 1, 1};
            ten->CopySubresourceRegion(static_cast<ID3D10Texture1D *>(to), 0, x, 0, 0,
                static_cast<ID3D10Texture1D *>(from), 0, &box);
        } else {
            const D3D11_BOX box = {left, 0, 0, left + count, 1, 1};
            context->CopySubresourceRegion(static_cast<ID3D11Texture1D *>(to), 0, x, 0, 0,
                static_cast<ID3D11Texture1D *>(from), 0, &box);
        }
    }
    HRESULT map(IUnknown *texture, D3D11_MAP type, void **data)
    {
        *data = nullptr;
        if (ten)
            return static_cast<ID3D10Texture1D *>(texture)->Map(0,
                static_cast<D3D10_MAP>(type), 0, data);
        D3D11_MAPPED_SUBRESOURCE mapped = {};
        const HRESULT status = context->Map(static_cast<ID3D11Texture1D *>(texture), 0, type,
            0, &mapped);
        if (SUCCEEDED(status)) *data = mapped.pData;
        return status;
    }
    void unmap(IUnknown *texture)
    {
        if (ten)
            static_cast<ID3D10Texture1D *>(texture)->Unmap(0);
        else
            context->Unmap(static_cast<ID3D11Texture1D *>(texture), 0);
    }
    HRESULT removed()
    {
        return ten ? ten->GetDeviceRemovedReason() : device->GetDeviceRemovedReason();
    }
};

static void report(UINT width, const char *what, size_t wrong, size_t total)
{
    ++checks;
    if (wrong || !total) ++failures;
    printf("check width %u, %s: wrong=%zu of %zu\n", width, what, wrong, total);
}

static bool made(UINT width, const char *what, HRESULT status)
{
    if (SUCCEEDED(status)) return true;
    ++checks;
    ++failures;
    printf("check width %u, %s: create hr=0x%08lx\n", width, what,
        static_cast<unsigned long>(status));
    return false;
}

// Maps the staging texture for reading and compares all its bytes with `want`.
static void compare(runtime &r, UINT width, IUnknown *staging,
    const std::vector<BYTE> &want, const char *what)
{
    void *data = nullptr;
    const HRESULT status = r.map(staging, D3D11_MAP_READ, &data);
    if (FAILED(status)) {
        ++checks;
        ++failures;
        printf("check width %u, %s: Map hr=0x%08lx\n", width, what,
            static_cast<unsigned long>(status));
        return;
    }
    size_t wrong = 0;
    for (size_t i = 0; i < want.size(); ++i)
        wrong += static_cast<const BYTE *>(data)[i] != want[i];
    r.unmap(staging);
    report(width, what, wrong, want.size());
}

static std::vector<BYTE> pattern(size_t bytes, unsigned salt)
{
    std::vector<BYTE> out(bytes);
    for (size_t i = 0; i < bytes; ++i)
        out[i] = static_cast<BYTE>(i * 7u + i / 251u * 13u + salt);
    return out;
}

static void run(runtime &r, UINT width)
{
    const size_t row = size_t(width) * 16;
    const std::vector<BYTE> first = pattern(row, 3), written = pattern(row, 91),
        zeros(row, 0);
    const UINT read = D3D11_CPU_ACCESS_READ, write = D3D11_CPU_ACCESS_WRITE;
    IUnknown *source = nullptr, *reader = nullptr, *writer = nullptr, *editor = nullptr;

    // Without data: only the creation is judged.
    const struct { UINT access; const char *name; } empties[] = {
        {read, "staging without data, read"}, {write, "staging without data, write"},
        {read | write, "staging without data, read and write"}};
    for (const auto &e : empties) {
        IUnknown *texture = nullptr;
        const HRESULT status = r.create(width, true, e.access, nullptr, &texture);
        ++checks;
        if (FAILED(status)) ++failures;
        printf("check width %u, %s: create hr=0x%08lx\n", width, e.name,
            static_cast<unsigned long>(status));
        if (texture) texture->Release();
    }

    const struct { UINT access; const char *name; } filled[] = {
        {read, "staging with initial data, read"},
        {read | write, "staging with initial data, read and write"}};
    for (const auto &f : filled) {
        IUnknown *texture = nullptr;
        if (!made(width, f.name, r.create(width, true, f.access, first.data(), &texture)))
            continue;
        compare(r, width, texture, first, f.name);
        texture->Release();
    }

    if (!made(width, "default with data", r.create(width, false, 0, first.data(), &source)) ||
        !made(width, "read staging", r.create(width, true, read, nullptr, &reader)) ||
        !made(width, "write staging", r.create(width, true, write, nullptr, &writer)) ||
        !made(width, "read and write staging",
              r.create(width, true, read | write, nullptr, &editor)))
        return;
    r.copy(reader, source);
    compare(r, width, reader, first, "default with data, CopyResource to staging");

    // A part of the default texture into a staging texture that holds zeros.
    const UINT count = width > 1 ? width / 2 : 1, left = width > 1 ? width / 4 : 0,
        to = width > 7 ? width / 8 : 0;
    IUnknown *part = nullptr;
    if (made(width, "zeroed staging", r.create(width, true, read, zeros.data(), &part))) {
        r.copy_box(part, to, source, left, count);
        std::vector<BYTE> want = zeros;
        memcpy(&want[size_t(to) * 16], &first[size_t(left) * 16], size_t(count) * 16);
        compare(r, width, part, want, "boxed copy from default to staging");
        part->Release();
    }

    // Written through Map of the write-only one, copied into the default one.
    void *data = nullptr;
    HRESULT status = r.map(writer, D3D11_MAP_WRITE, &data);
    if (SUCCEEDED(status)) {
        memcpy(data, written.data(), row);
        r.unmap(writer);
        r.copy(source, writer);
        r.copy(reader, source);
        compare(r, width, reader, written, "mapped write-only staging, copied to default");
    } else {
        ++checks;
        ++failures;
        printf("check width %u, write Map: hr=0x%08lx\n", width,
            static_cast<unsigned long>(status));
    }

    // One texel changed through a read/write Map, then a part copied back.
    r.copy(editor, source);
    status = r.map(editor, D3D11_MAP_READ_WRITE, &data);
    if (SUCCEEDED(status)) {
        size_t wrong = 0;
        for (size_t i = 0; i < row; ++i)
            wrong += static_cast<const BYTE *>(data)[i] != written[i];
        report(width, "read/write Map before the edit", wrong, row);
        const UINT edited = left;
        std::vector<BYTE> after = written;
        for (UINT i = 0; i < 16; ++i) {
            after[size_t(edited) * 16 + i] ^= 0xff;
            static_cast<BYTE *>(data)[size_t(edited) * 16 + i] ^= 0xff;
        }
        r.unmap(editor);
        compare(r, width, editor, after, "read/write staging after the edit");
        r.copy_box(source, to, editor, left, count);
        std::vector<BYTE> want = written;
        memcpy(&want[size_t(to) * 16], &after[size_t(left) * 16], size_t(count) * 16);
        r.copy(reader, source);
        compare(r, width, reader, want, "boxed copy from edited staging to default");
    } else {
        ++checks;
        ++failures;
        printf("check width %u, read/write Map: hr=0x%08lx\n", width,
            static_cast<unsigned long>(status));
    }

    const struct { D3D11_MAP type; const char *name; } refused[] = {
        {D3D11_MAP_READ, "read"}, {D3D11_MAP_READ_WRITE, "read/write"}};
    for (const auto &m : refused) {
        status = r.map(writer, m.type, &data);
        printf("recorded width %u, %s Map of write-only staging: hr=0x%08lx\n", width, m.name,
            static_cast<unsigned long>(status));
        if (SUCCEEDED(status)) r.unmap(writer);
    }
    source->Release();
    reader->Release();
    writer->Release();
    editor->Release();
}

int main(int argc, char **argv)
{
    bool warp = false, ten = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--warp"))
            warp = true;
        else if (!std::strcmp(argv[i], "--d3d10"))
            ten = true;
        else
            return 2;
    }
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    IDXGIAdapter *adapter = nullptr;
    if (!warp) {
        IDXGIFactory *factory = nullptr;
        if (FAILED(CreateDXGIFactory(__uuidof(IDXGIFactory),
                reinterpret_cast<void **>(&factory))))
            return 2;
        for (UINT i = 0; factory->EnumAdapters(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC info = {};
            adapter->GetDesc(&info);
            if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
            adapter->Release();
            adapter = nullptr;
        }
        if (!adapter) {
            puts("Open Source vGPU adapter not found");
            return 2;
        }
    }
    runtime r;
    HRESULT status;
    if (ten) {
        status = D3D10CreateDevice(adapter,
            warp ? D3D10_DRIVER_TYPE_WARP : D3D10_DRIVER_TYPE_HARDWARE, nullptr, 0,
            D3D10_SDK_VERSION, &r.ten);
    } else {
        const D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
        D3D_FEATURE_LEVEL selected;
        status = D3D11CreateDevice(adapter,
            warp ? D3D_DRIVER_TYPE_WARP : D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, &level, 1,
            D3D11_SDK_VERSION, &r.device, &selected, &r.context);
    }
    if (FAILED(status)) {
        printf("device 0x%08lx\n", static_cast<unsigned long>(status));
        return 2;
    }
    printf("runtime: Direct3D %s, %s\n", ten ? "10" : "11", warp ? "WARP" : "vGPU");
    if (!warp && !osvgpu_test_adapter_identity(
            ten ? static_cast<IUnknown *>(r.ten) : static_cast<IUnknown *>(r.device), adapter))
        return 2;
    const UINT widths[] = {1, 16, 17, 4096, 8192};
    for (UINT width : widths) run(r, width);
    const HRESULT removed = r.removed();
    printf("device at the end: 0x%08lx\n", static_cast<unsigned long>(removed));
    if (removed != S_OK) ++failures;
    printf("%s checks=%u failures=%u\n", failures ? "FAIL" : "PASS", checks, failures);
    return failures ? 1 : 0;
}
