// SPDX-License-Identifier: MIT
#include <windows.h>
#include <tlhelp32.h>
#include <wincrypt.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>
#include <wchar.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return hr == S_OK;
}

#define CHECK(call) do { if (!check(#call, (call))) return false; } while (0)

struct Bgra {
    BYTE blue, green, red, alpha;
};
static_assert(sizeof(Bgra) == 4);
static constexpr Bgra expected = {191, 128, 64, 255};

static bool verify_pixels(const char *role, ID3D11Device *device, ID3D11DeviceContext *context,
    ID3D11Texture2D *texture, D3D11_TEXTURE2D_DESC desc, const Bgra &wanted = expected,
    const Bgra *rejected = nullptr)
{
    printf("Readback=%s\n", role);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = desc.MiscFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    CHECK(device->CreateTexture2D(&desc, nullptr, &staging));
    printf("%s CopyResource\n", role);
    context->CopyResource(staging.Get(), texture);
    printf("%s Flush\n", role);
    context->Flush();

    printf("%s Map begin\n", role);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    CHECK(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped));

    UINT matches = 0, rejected_matches = 0;
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto *row = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
        for (UINT x = 0; x < desc.Width; ++x) {
            const BYTE *pixel = row + x * sizeof(expected);
            if (rejected && memcmp(pixel, rejected, sizeof(*rejected)) == 0)
                ++rejected_matches;
            if (memcmp(pixel, &wanted, sizeof(wanted)) == 0) {
                ++matches;
            } else if (matches == y * desc.Width + x) {
                fprintf(stderr, "%s first mismatch at (%u,%u): BGRA=%u,%u,%u,%u\n",
                    role, x, y, pixel[0], pixel[1], pixel[2], pixel[3]);
            }
        }
    }
    context->Unmap(staging.Get(), 0);
    const UINT total = desc.Width * desc.Height;
    printf("Exact%sPixels=%u/%u ExpectedBGRA=%u,%u,%u,%u\n",
        role, matches, total, wanted.blue, wanted.green, wanted.red, wanted.alpha);
    if (rejected)
        printf("RejectedCurrentPixels=%u/%u BGRA=%u,%u,%u,%u\n", rejected_matches, total,
            rejected->blue, rejected->green, rejected->red, rejected->alpha);
    CHECK(device->GetDeviceRemovedReason());
    return matches == total && rejected_matches == 0;
}

static bool finish_with_event(ID3D11DeviceContext *context, ID3D11Query *query,
    const char *role = "Producer")
{
    printf("%s End(event)\n", role);
    context->End(query);
    printf("%s End(event) returned\n", role);
    printf("%s Flush(event)\n", role);
    context->Flush();
    printf("%s Flush(event) returned\n", role);
    const ULONGLONG deadline = GetTickCount64() + 5000;
    bool first_poll = true;
    do {
        BOOL complete = FALSE;
        if (first_poll) printf("%s GetData(event) first poll\n", role);
        const HRESULT status = context->GetData(query, &complete, sizeof(complete),
            D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (first_poll) {
            printf("%s GetData(event) first poll returned 0x%08lx\n", role,
                static_cast<unsigned long>(status));
            first_poll = false;
        }
        if (status != S_FALSE)
            return check("GetData(event)", status) && complete;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    fprintf(stderr, "%s event query timed out\n", role);
    return false;
}

enum class AdapterMode { hardware, warp, local };

static bool capture_umd_identity()
{
    WCHAR value[2] = {};
    return GetEnvironmentVariableW(L"OSVGPU_SHARED_CAPTURE_UMD", value, 2) == 1 &&
        value[0] == L'1';
}

static const char *adapter_name(AdapterMode mode)
{
    switch (mode) {
    case AdapterMode::hardware: return "hardware";
    case AdapterMode::warp: return "warp";
    case AdapterMode::local: return "local";
    }
    abort();
}

static bool select_adapter(AdapterMode mode, ComPtr<IDXGIAdapter> &adapter)
{
    ComPtr<IDXGIFactory4> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    if (mode == AdapterMode::warp) {
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else if (mode == AdapterMode::local) {
        CHECK(factory->EnumAdapters(0, &adapter));
    } else {
        const bool require_unique = capture_umd_identity();
        for (UINT index = 0;; ++index) {
            ComPtr<IDXGIAdapter> candidate;
            const HRESULT status = factory->EnumAdapters(index, &candidate);
            if (require_unique && status == DXGI_ERROR_NOT_FOUND && adapter) break;
            if (!check("EnumAdapters", status)) return false;
            DXGI_ADAPTER_DESC desc = {};
            CHECK(candidate->GetDesc(&desc));
            if (desc.VendorId != 0x10de || desc.DeviceId != 0x26b1) continue;
            if (require_unique && desc.SubSysId != 0x170e10de) continue;
            if (adapter) {
                fprintf(stderr, "Multiple adapters match the G01 PCI identity\n");
                return false;
            }
            adapter = candidate;
            if (!require_unique) break;
        }
    }

    return true;
}

static bool find_unique_umd_path(WCHAR (&path)[MAX_PATH])
{
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
    if (snapshot == INVALID_HANDLE_VALUE) return false;

    MODULEENTRY32W entry = {};
    entry.dwSize = sizeof(entry);
    HMODULE match = nullptr;
    for (BOOL more = Module32FirstW(snapshot, &entry); more;
            more = Module32NextW(snapshot, &entry)) {
        const int comparison = CompareStringOrdinal(entry.szModule, -1,
            L"osvgpu-wddm-umd.dll", -1, TRUE);
        if (!comparison || (comparison == CSTR_EQUAL && match)) {
            if (comparison)
                fprintf(stderr, "Multiple loaded modules match osvgpu-wddm-umd.dll\n");
            CloseHandle(snapshot);
            return false;
        }
        if (comparison == CSTR_EQUAL) match = entry.hModule;
    }
    const bool complete = GetLastError() == ERROR_NO_MORE_FILES;
    CloseHandle(snapshot);
    if (!complete || !match) return false;

    const DWORD length = GetModuleFileNameW(match, path, MAX_PATH);
    return length && length < MAX_PATH;
}

static bool read_sha256(const WCHAR *path, BYTE (&digest)[32])
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;

    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    bool ok = CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
        CryptCreateHash(provider, CALG_SHA_256, 0, 0, &hash);
    BYTE buffer[16384];
    while (ok) {
        DWORD count = 0;
        ok = ReadFile(file, buffer, sizeof(buffer), &count, nullptr) != FALSE;
        if (!ok || !count) break;
        ok = CryptHashData(hash, buffer, count, 0) != FALSE;
    }
    DWORD size = sizeof(digest);
    if (ok) ok = CryptGetHashParam(hash, HP_HASHVAL, digest, &size, 0) && size == sizeof(digest);

    if (hash) CryptDestroyHash(hash);
    if (provider) CryptReleaseContext(provider, 0);
    CloseHandle(file);
    return ok;
}

static bool create_device(IDXGIAdapter *adapter, const char *role,
    ComPtr<ID3D11Device> &device, ComPtr<ID3D11DeviceContext> &context)
{
    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    printf("Role=%s PID=%lu\n", role, GetCurrentProcessId());
    CHECK(D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1, D3D11_SDK_VERSION, &device, nullptr, &context));
    const bool capture = capture_umd_identity();
    if (!osvgpu_test_adapter_identity(device.Get(), adapter, !capture))
        return false;
    if (!capture) return true;

    WCHAR path[MAX_PATH] = {};
    BYTE digest[32];
    const DWORD pid = GetCurrentProcessId();
    if (!find_unique_umd_path(path) || !read_sha256(path, digest)) {
        fprintf(stderr, "UMD identity unavailable Role=%s PID=%lu\n", role, pid);
        return false;
    }
    printf("LoadedUmdPath=%ls\n", path);
    constexpr char hex[] = "0123456789abcdef";
    char sha256[65] = {};
    for (size_t index = 0; index < sizeof(digest); ++index) {
        sha256[2 * index] = hex[digest[index] >> 4];
        sha256[2 * index + 1] = hex[digest[index] & 0xf];
    }
    printf("UmdIdentity Role=%s PID=%lu SHA256=%s Path=%ls\n", role, pid, sha256, path);
    fflush(stdout);
    return true;
}

static D3D11_TEXTURE2D_DESC shared_desc()
{
    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = 64;
    desc.Height = 32;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    return desc;
}

static bool create_shared(ID3D11Device *device, const D3D11_TEXTURE2D_DESC &desc,
    ComPtr<ID3D11Texture2D> &source, ComPtr<ID3D11RenderTargetView> &target, HANDLE &shared)
{
    CHECK(device->CreateTexture2D(&desc, nullptr, &source));
    ComPtr<IDXGIResource> resource;
    CHECK(source.As(&resource));
    CHECK(resource->GetSharedHandle(&shared));
    if (!shared) {
        fprintf(stderr, "GetSharedHandle returned a null handle\n");
        return false;
    }
    // The legacy DXGI handle stays valid while the resource is alive.
    CHECK(device->CreateRenderTargetView(source.Get(), nullptr, &target));
    return true;
}

static bool open_shared(ID3D11Device *device, HANDLE shared, const D3D11_TEXTURE2D_DESC &desc,
    ComPtr<ID3D11Texture2D> &opened)
{
    printf("Consumer OpenSharedResource begin\n");
    CHECK(device->OpenSharedResource(shared, IID_PPV_ARGS(&opened)));
    D3D11_TEXTURE2D_DESC actual = {};
    opened->GetDesc(&actual);
    if (actual.Width != desc.Width || actual.Height != desc.Height ||
        actual.Format != desc.Format || actual.SampleDesc.Count != 1 ||
        actual.SampleDesc.Quality != 0 || actual.MipLevels != 1 || actual.ArraySize != 1) {
        fprintf(stderr, "Opened texture description mismatch\n");
        return false;
    }
    return true;
}

static void clear(ID3D11DeviceContext *context, ID3D11RenderTargetView *target, Bgra color,
    const char *role = "Producer")
{
    const FLOAT rgba[] = {color.red / 255.f, color.green / 255.f,
        color.blue / 255.f, color.alpha / 255.f};
    printf("%s ClearRenderTargetView\n", role);
    context->ClearRenderTargetView(target, rgba);
}

static bool run(AdapterMode mode, bool use_event)
{
    ComPtr<IDXGIAdapter> adapter;
    if (!select_adapter(mode, adapter)) return false;
    ComPtr<ID3D11Device> producer, consumer;
    ComPtr<ID3D11DeviceContext> producer_context, consumer_context;
    if (!create_device(adapter.Get(), "producer", producer, producer_context) ||
        !create_device(adapter.Get(), "consumer", consumer, consumer_context))
        return false;
    ComPtr<IUnknown> producer_identity, consumer_identity;
    CHECK(producer.As(&producer_identity));
    CHECK(consumer.As(&consumer_identity));
    const bool distinct = producer_identity.Get() != consumer_identity.Get();
    printf("DistinctDevices=%u\n", distinct);
    if (!distinct) return false;

    const auto desc = shared_desc();
    ComPtr<ID3D11Texture2D> source;
    ComPtr<ID3D11RenderTargetView> target;
    HANDLE shared = nullptr;
    if (!create_shared(producer.Get(), desc, source, target, shared)) return false;
    ComPtr<ID3D11Query> query;
    if (use_event) {
        const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
        puts("Producer CreateQuery(event) begin");
        CHECK(producer->CreateQuery(&query_desc, &query));
        constexpr FLOAT first_clear[] = {1, 0, 0, 1};
        puts("Producer first ClearRenderTargetView begin");
        producer_context->ClearRenderTargetView(target.Get(), first_clear);
        puts("Producer first ClearRenderTargetView returned");
        if (!finish_with_event(producer_context.Get(), query.Get()))
            return false;
    }
    clear(producer_context.Get(), target.Get(), expected);
    // Keep the producer's blocking map out of the event-based handoff.
    const bool producer_ready = use_event ?
        finish_with_event(producer_context.Get(), query.Get()) :
        verify_pixels("Producer", producer.Get(), producer_context.Get(), source.Get(), desc);
    if (!producer_ready)
        return false;

    ComPtr<ID3D11Texture2D> opened;
    if (!open_shared(consumer.Get(), shared, desc, opened)) return false;
    return verify_pixels("Consumer", consumer.Get(), consumer_context.Get(), opened.Get(), desc);
}

static bool verify_format_desc(const char *role, ID3D11Texture2D *texture,
    const D3D11_TEXTURE2D_DESC &desc)
{
    D3D11_TEXTURE2D_DESC actual = {};
    texture->GetDesc(&actual);
    printf("%s Desc format=%u size=%ux%u mips=%u array=%u sample=%u:%u usage=%u bind=%#x cpu=%#x misc=%#x\n",
        role, actual.Format, actual.Width, actual.Height, actual.MipLevels, actual.ArraySize,
        actual.SampleDesc.Count, actual.SampleDesc.Quality, actual.Usage, actual.BindFlags,
        actual.CPUAccessFlags, actual.MiscFlags);
    return actual.Format == desc.Format && actual.Width == desc.Width &&
        actual.Height == desc.Height && actual.MipLevels == desc.MipLevels &&
        actual.ArraySize == desc.ArraySize && actual.SampleDesc.Count == desc.SampleDesc.Count &&
        actual.SampleDesc.Quality == desc.SampleDesc.Quality && actual.Usage == desc.Usage &&
        actual.BindFlags == desc.BindFlags && actual.CPUAccessFlags == desc.CPUAccessFlags &&
        actual.MiscFlags == desc.MiscFlags;
}

static bool format_views(ID3D11Device *device, ID3D11Texture2D *texture, DXGI_FORMAT format,
    ComPtr<ID3D11RenderTargetView> &rtv, ComPtr<ID3D11ShaderResourceView> &srv)
{
    D3D11_RENDER_TARGET_VIEW_DESC target = {};
    target.Format = format;
    target.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
    CHECK(device->CreateRenderTargetView(texture, &target, &rtv));
    rtv->GetDesc(&target);
    D3D11_SHADER_RESOURCE_VIEW_DESC sampled = {};
    sampled.Format = format;
    sampled.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sampled.Texture2D.MipLevels = 1;
    CHECK(device->CreateShaderResourceView(texture, &sampled, &srv));
    srv->GetDesc(&sampled);
    printf("Views requested=%u RTV=%u SRV=%u\n", format, target.Format, sampled.Format);
    return target.Format == format && target.ViewDimension == D3D11_RTV_DIMENSION_TEXTURE2D &&
        target.Texture2D.MipSlice == 0 && sampled.Format == format &&
        sampled.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D &&
        sampled.Texture2D.MostDetailedMip == 0 && sampled.Texture2D.MipLevels == 1;
}

static bool verify_sample(ID3D11Device *device, ID3D11DeviceContext *context,
    ID3D11ShaderResourceView *srv, const Bgra &wanted)
{
    const char shader[] =
        "float4 vs(float4 p : POSITION) : SV_Position { return p; }"
        "Texture2D tex : register(t0); SamplerState point_sampler : register(s0);"
        "float4 ps() : SV_Target { return tex.Sample(point_sampler, float2(0.5,0.5)); }";
    ComPtr<ID3DBlob> vc, pc;
    CHECK(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "vs", "vs_4_0", 0, 0, &vc, nullptr));
    CHECK(D3DCompile(shader, sizeof(shader) - 1, nullptr, nullptr, nullptr, "ps", "ps_4_0", 0, 0, &pc, nullptr));
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    CHECK(device->CreateVertexShader(vc->GetBufferPointer(), vc->GetBufferSize(), nullptr, &vs));
    CHECK(device->CreatePixelShader(pc->GetBufferPointer(), pc->GetBufferSize(), nullptr, &ps));
    const D3D11_INPUT_ELEMENT_DESC pos = {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT,
        0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0};
    ComPtr<ID3D11InputLayout> layout;
    CHECK(device->CreateInputLayout(&pos, 1, vc->GetBufferPointer(), vc->GetBufferSize(), &layout));
    const float vertices[][4] = {{-1, 1, 0, 1}, {3, 1, 0, 1}, {-1, -3, 0, 1}};
    const D3D11_BUFFER_DESC bd = {sizeof(vertices), D3D11_USAGE_IMMUTABLE, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    const D3D11_SUBRESOURCE_DATA data = {vertices, 0, 0};
    ComPtr<ID3D11Buffer> buffer;
    CHECK(device->CreateBuffer(&bd, &data, &buffer));

    D3D11_SAMPLER_DESC sd = {};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sd.MaxAnisotropy = 1;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    ComPtr<ID3D11SamplerState> sampler;
    CHECK(device->CreateSamplerState(&sd, &sampler));

    auto desc = shared_desc();
    desc.MiscFlags = 0;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    desc.Width = desc.Height = 16;
    ComPtr<ID3D11Texture2D> output;
    ComPtr<ID3D11RenderTargetView> target;
    CHECK(device->CreateTexture2D(&desc, nullptr, &output));
    CHECK(device->CreateRenderTargetView(output.Get(), nullptr, &target));
    const UINT stride = sizeof(vertices[0]), offset = 0;
    const D3D11_VIEWPORT viewport = {0, 0, 16, 16, 0, 1};
    context->IASetVertexBuffers(0, 1, buffer.GetAddressOf(), &stride, &offset);
    context->IASetInputLayout(layout.Get());
    context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    context->RSSetViewports(1, &viewport);
    context->VSSetShader(vs.Get(), nullptr, 0);
    context->PSSetShader(ps.Get(), nullptr, 0);
    context->PSSetSamplers(0, 1, sampler.GetAddressOf());
    context->PSSetShaderResources(0, 1, &srv);
    context->OMSetRenderTargets(1, target.GetAddressOf(), nullptr);
    const float zero[4] = {};
    context->ClearRenderTargetView(target.Get(), zero);
    context->Draw(3, 0);
    context->OMSetRenderTargets(0, nullptr, nullptr);
    ID3D11ShaderResourceView *unbound = nullptr;
    context->PSSetShaderResources(0, 1, &unbound);
    return verify_pixels("Sample", device, context, output.Get(), desc, wanted);
}

static constexpr Bgra format_raw = {225, 188, 137, 96};
// IEC sRGB decode of the stored RGB bytes rounded to UNORM8. Alpha stays linear.
static constexpr Bgra format_decoded = {192, 128, 64, 96};

static bool verify_format_samples(const char *role, ID3D11Device *device,
    ID3D11DeviceContext *context, ID3D11Texture2D *texture, DXGI_FORMAT format,
    ID3D11ShaderResourceView *srv)
{
    printf("SampleRole=%s ResourceFormat=%u\n", role, format);
    const bool srgb = format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
    const bool sampled = verify_sample(device, context, srv, srgb ? format_decoded : format_raw);
    if (format != DXGI_FORMAT_B8G8R8A8_TYPELESS) return sampled;
    ComPtr<ID3D11RenderTargetView> encoded_rtv;
    ComPtr<ID3D11ShaderResourceView> decoded_srv;
    if (!format_views(device, texture, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, encoded_rtv, decoded_srv))
        return false;
    return verify_sample(device, context, decoded_srv.Get(), format_decoded) && sampled;
}

static bool run_format(AdapterMode mode, DXGI_FORMAT format, bool reference)
{
    const bool typeless = format == DXGI_FORMAT_B8G8R8A8_TYPELESS;
    const auto write_format = typeless ? DXGI_FORMAT_B8G8R8A8_UNORM : format;
    printf("FormatProbe=%s ResourceFormat=%u\n",
        reference ? "public-private-reference" : "legacy-share", format);

    ComPtr<IDXGIAdapter> adapter;
    if (!select_adapter(mode, adapter)) return false;
    ComPtr<ID3D11Device> producer, consumer;
    ComPtr<ID3D11DeviceContext> producer_context, consumer_context;
    if (!create_device(adapter.Get(), "producer", producer, producer_context))
        return false;
    auto desc = shared_desc();
    if (reference) desc.MiscFlags = 0;
    desc.Format = format;
    ComPtr<ID3D11Texture2D> source, opened;
    CHECK(producer->CreateTexture2D(&desc, nullptr, &source));
    if (!verify_format_desc("Creator", source.Get(), desc)) return false;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11ShaderResourceView> srv;
    if (!format_views(producer.Get(), source.Get(), write_format, rtv, srv))
        return false;
    HANDLE shared = nullptr;
    if (!reference) {
        ComPtr<IDXGIResource> resource;
        CHECK(source.As(&resource));
        CHECK(resource->GetSharedHandle(&shared));
        if (!shared) {
            fprintf(stderr, "GetSharedHandle returned a null handle\n");
            return false;
        }
    }
    if (write_format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        const FLOAT rgba[] = {0.25f, 0.5f, 0.75f, format_raw.alpha / 255.f};
        producer_context->ClearRenderTargetView(rtv.Get(), rgba);
    } else {
        clear(producer_context.Get(), rtv.Get(), format_raw);
    }
    const bool creator_raw = verify_pixels("CreatorRaw", producer.Get(), producer_context.Get(),
        source.Get(), desc, format_raw);
    const bool creator_sample = verify_format_samples("creator", producer.Get(), producer_context.Get(),
        source.Get(), format, srv.Get());
    if (reference) return creator_raw && creator_sample;

    if (!create_device(adapter.Get(), "consumer", consumer, consumer_context))
        return false;
    if (producer.Get() == consumer.Get()) return false;
    CHECK(consumer->OpenSharedResource(shared, IID_PPV_ARGS(&opened)));
    if (!verify_format_desc("Opener", opened.Get(), desc)) return false;
    const bool opener_raw = verify_pixels("OpenerRaw", consumer.Get(), consumer_context.Get(),
        opened.Get(), desc, format_raw);
    ComPtr<ID3D11RenderTargetView> opener_rtv;
    ComPtr<ID3D11ShaderResourceView> opener_srv;
    if (!format_views(consumer.Get(), opened.Get(), write_format, opener_rtv, opener_srv))
        return false;
    const bool opener_sample = verify_format_samples("opener", consumer.Get(), consumer_context.Get(),
        opened.Get(), format, opener_srv.Get());
    return creator_raw && creator_sample && opener_raw && opener_sample;
}

// Frame 0 and 1 initialize A and B. The same aliases stay open for 2 through 5.
static constexpr Bgra frames[] = {
    {17, 61, 103, 255}, {31, 79, 127, 255}, {47, 97, 149, 255},
    {67, 113, 167, 255}, {83, 137, 193, 255}, {101, 157, 223, 255},
};
static constexpr UINT frame_count = sizeof(frames) / sizeof(frames[0]);
static constexpr bool unique_frame_colors()
{
    for (UINT frame = 1; frame < frame_count; ++frame) {
        // A different blue byte is enough to disambiguate the full BGRA pixels.
        if (frames[frame - 1].blue >= frames[frame].blue) return false;
    }
    return true;
}
static_assert(unique_frame_colors());
static constexpr DWORD handoff_timeout = 15000;

struct KernelHandle {
    HANDLE value = nullptr;
    ~KernelHandle() { if (value) CloseHandle(value); }
};

static bool win_check(const char *step, bool ok)
{
    if (!ok) fprintf(stderr, "%s failed: Win32Error=%lu\n", step, GetLastError());
    return ok;
}

static bool wait_for(const char *step, DWORD status)
{
    if (status == WAIT_OBJECT_0) return true;
    if (status == WAIT_FAILED) return win_check(step, false);
    fprintf(stderr, "%s failed: WaitStatus=0x%08lx\n", step, status);
    return false;
}

static bool get_luid(IDXGIAdapter *adapter, uint64_t &luid)
{
    DXGI_ADAPTER_DESC desc = {};
    CHECK(adapter->GetDesc(&desc));
    luid = (static_cast<uint64_t>(static_cast<DWORD>(desc.AdapterLuid.HighPart)) << 32)
        | desc.AdapterLuid.LowPart;
    return true;
}

static bool run_consumer(AdapterMode mode, HANDLE ready, HANDLE ack, const HANDLE (&shared)[2],
    uint64_t producer_luid)
{
    ComPtr<IDXGIAdapter> adapter;
    uint64_t luid = 0;
    if (!select_adapter(mode, adapter) || !get_luid(adapter.Get(), luid)) return false;
    if (luid != producer_luid) {
        fprintf(stderr, "Cross-process adapter LUID mismatch: consumer=%016llx producer=%016llx\n",
            static_cast<unsigned long long>(luid), static_cast<unsigned long long>(producer_luid));
        return false;
    }

    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    if (!create_device(adapter.Get(), "consumer", device, context)) return false;
    const auto desc = shared_desc();
    ComPtr<ID3D11Texture2D> alias[2];
    for (UINT slot = 0; slot < 2; ++slot) {
        printf("ImportSlot=%u LegacyHandle=%p\n", slot, shared[slot]);
        if (!open_shared(device.Get(), shared[slot], desc, alias[slot])) return false;
    }

    // Producer holds A at frame 0 until this read and acknowledgement complete.
    printf("Control=stale Slot=0 ActualFrame=0 RejectedFrame=2\n");
    if (!verify_pixels("Stale", device.Get(), context.Get(), alias[0].Get(), desc,
            frames[0], &frames[2]) || !win_check("Signal stale ack", SetEvent(ack)))
        return false;

    for (UINT frame = 2; frame < frame_count; ++frame) {
        if (!wait_for("Wait for producer frame", WaitForSingleObject(ready, handoff_timeout)))
            return false;
        const UINT slot = frame % 2;
        printf("Control=current Slot=%u ExpectedFrame=%u\n", slot, frame);
        if (!verify_pixels("Current", device.Get(), context.Get(), alias[slot].Get(), desc,
                frames[frame]))
            return false;
        if (frame == 2) {
            printf("Control=wrong-allocation Slot=1 ActualFrame=1 RejectedFrame=2\n");
            if (!verify_pixels("WrongAllocation", device.Get(), context.Get(), alias[1].Get(),
                    desc, frames[1], &frames[2]))
                return false;
        }
        if (!win_check("Signal frame ack", SetEvent(ack))) return false;
    }
    return true;
}

static bool exchange_frames(HANDLE child, HANDLE ready, HANDLE ack,
    ID3D11DeviceContext *context, ID3D11Query *query,
    const ComPtr<ID3D11RenderTargetView> (&target)[2])
{
    // Prefer the acknowledgement if the child has already acknowledged and exited.
    const HANDLE waits[] = {ack, child};
    if (!wait_for("Wait for stale control ack", WaitForMultipleObjects(2, waits, FALSE,
            handoff_timeout)))
        return false;
    for (UINT frame = 2; frame < frame_count; ++frame) {
        printf("ProducerFrame=%u Slot=%u\n", frame, frame % 2);
        clear(context, target[frame % 2].Get(), frames[frame]);
        if (!finish_with_event(context, query) || !win_check("Signal frame ready", SetEvent(ready)) ||
            !wait_for("Wait for frame ack", WaitForMultipleObjects(2, waits, FALSE, handoff_timeout)))
            return false;
    }
    return wait_for("Wait for consumer exit", WaitForSingleObject(child, handoff_timeout));
}

static bool record_consumer_exit(HANDLE child, bool exchanged)
{
    const DWORD status = WaitForSingleObject(child, 0);
    bool forced = false;
    if (!exchanged && status == WAIT_TIMEOUT) {
        forced = win_check("Stop consumer", TerminateProcess(child, 125));
        if (!wait_for("Wait for consumer after cleanup", WaitForSingleObject(child, 5000))) {
            printf("ConsumerExitKind=unobserved\n");
            return false;
        }
    } else if (!wait_for("Observe consumer exit", status)) {
        printf("ConsumerExitKind=unobserved\n");
        return false;
    }
    DWORD exit_code = 0;
    if (!win_check("Get consumer exit code", GetExitCodeProcess(child, &exit_code))) {
        printf("ConsumerExitKind=unobserved\n");
        return false;
    }
    printf("ConsumerExitKind=%s ConsumerExit=%lu\n", forced ? "parent-forced" : "child-exit",
        exit_code);
    return exchanged && !forced && exit_code == 0;
}

static bool spawn_consumer(AdapterMode mode, HANDLE ready, HANDLE ack,
    const HANDLE (&shared)[2], uint64_t luid, KernelHandle &child)
{
    WCHAR path[32768] = {};
    const DWORD size = GetModuleFileNameW(nullptr, path, sizeof(path) / sizeof(path[0]));
    if (!win_check("Get executable path", size && size < sizeof(path) / sizeof(path[0]))) return false;
    WCHAR command[32768] = {};
    // DXGI legacy handles are passed as values, never inherited as kernel handles.
    const int length = swprintf(command, sizeof(command) / sizeof(command[0]),
        L"\"%ls\" %hs consumer %llu %llu %llu %llu %llu", path, adapter_name(mode),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(ready)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(ack)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(shared[0])),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(shared[1])),
        static_cast<unsigned long long>(luid));
    if (length < 0 || static_cast<size_t>(length) >= sizeof(command) / sizeof(command[0])) {
        fprintf(stderr, "Consumer command line too long\n");
        return false;
    }
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    if (!win_check("Create consumer process", CreateProcessW(path, command, nullptr, nullptr, TRUE,
            0, nullptr, nullptr, &startup, &process)))
        return false;
    child.value = process.hProcess;
    CloseHandle(process.hThread);
    printf("SpawnedConsumerPID=%lu\n", process.dwProcessId);
    return true;
}

static bool run_producer(AdapterMode mode)
{
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    uint64_t luid = 0;
    if (!select_adapter(mode, adapter) || !get_luid(adapter.Get(), luid) ||
        !create_device(adapter.Get(), "producer", device, context))
        return false;

    const auto desc = shared_desc();
    ComPtr<ID3D11Texture2D> source[2];
    ComPtr<ID3D11RenderTargetView> target[2];
    HANDLE shared[2] = {};
    ComPtr<ID3D11Query> query;
    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    CHECK(device->CreateQuery(&query_desc, &query));
    for (UINT slot = 0; slot < 2; ++slot) {
        if (!create_shared(device.Get(), desc, source[slot], target[slot], shared[slot])) return false;
        printf("ExportSlot=%u LegacyHandle=%p\n", slot, shared[slot]);
        printf("ProducerFrame=%u Slot=%u\n", slot, slot);
        clear(context.Get(), target[slot].Get(), frames[slot]);
        if (!finish_with_event(context.Get(), query.Get())) return false;
    }
    if (shared[0] == shared[1]) {
        fprintf(stderr, "Producer exports have identical legacy handles\n");
        return false;
    }

    SECURITY_ATTRIBUTES inheritable = {sizeof(inheritable), nullptr, TRUE};
    KernelHandle ready{CreateEventW(&inheritable, FALSE, FALSE, nullptr)};
    if (!win_check("Create ready event", ready.value != nullptr)) return false;
    KernelHandle ack{CreateEventW(&inheritable, FALSE, FALSE, nullptr)};
    if (!win_check("Create ack event", ack.value != nullptr)) return false;

    KernelHandle child;
    if (!spawn_consumer(mode, ready.value, ack.value, shared, luid, child)) return false;
    const bool exchanged = exchange_frames(child.value, ready.value, ack.value, context.Get(),
        query.Get(), target);
    const bool child_ok = record_consumer_exit(child.value, exchanged);
    const bool producer_ok = check("Producer GetDeviceRemovedReason", device->GetDeviceRemovedReason());
    const bool pass = child_ok && producer_ok;
    printf("CrossProcessHandoff=%s\n", pass ? "PASS" : "FAIL");
    return pass;
}

// Only the coordinator owns the process deadlines. It never calls D3D.
enum class ExitProbe : uint64_t { graceful, rundown, sequence };

struct ExitExport {
    uint64_t luid;
    uintptr_t legacy_handle;
};

struct ExportView {
    ExitExport *data;
    explicit ExportView(HANDLE mapping) : data(static_cast<ExitExport *>(
        MapViewOfFile(mapping, FILE_MAP_WRITE, 0, 0, sizeof(ExitExport)))) {}
    ~ExportView() { if (data) UnmapViewOfFile(data); }
};

static bool run_exit_producer(AdapterMode mode, ExitProbe probe, HANDLE mapping,
    HANDLE ready, HANDLE imported)
{
    printf("Role=exit-producer PID=%lu\n", GetCurrentProcessId());
    ExportView view(mapping);
    if (!win_check("Map producer export", view.data != nullptr)) return false;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> source;
    ComPtr<ID3D11RenderTargetView> target;
    ComPtr<ID3D11Query> query;
    if (probe != ExitProbe::sequence) {
        HANDLE shared = nullptr;
        const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
        if (!select_adapter(mode, adapter) || !get_luid(adapter.Get(), view.data->luid) ||
            !create_device(adapter.Get(), "producer", device, context) ||
            !create_shared(device.Get(), shared_desc(), source, target, shared))
            return false;
        CHECK(device->CreateQuery(&query_desc, &query));
        clear(context.Get(), target.Get(), frames[0]);
        if (!finish_with_event(context.Get(), query.Get())) return false;
        view.data->legacy_handle = reinterpret_cast<uintptr_t>(shared);
        printf("ExitExport LegacyHandle=%p Luid=%016llx\n", shared,
            static_cast<unsigned long long>(view.data->luid));
    } else {
        // Offline control for the Win32 handoff only.
        view.data->legacy_handle = 1;
    }

    if (!win_check("Signal exit export ready", SetEvent(ready)) ||
        !wait_for("Wait for original import", WaitForSingleObject(imported, handoff_timeout)))
        return false;
    puts("ProducerImportAck=observed");
    if (device && !check("Producer final GetDeviceRemovedReason", device->GetDeviceRemovedReason()))
        return false;
    if (probe == ExitProbe::graceful) {
        puts("ProducerExitPath=graceful-release");
        return true;
    }
    puts("ProducerExitPath=process-rundown");
    // Leave COM references live when entering process rundown.
    ExitProcess(0);
}

static bool verify_exit_pixels(const char *role, ID3D11Device *device,
    ID3D11DeviceContext *context, ID3D11Query *query, ID3D11Texture2D *alias,
    D3D11_TEXTURE2D_DESC desc,
    const Bgra &wanted, const Bgra &rejected)
{
    // The UMD's copy packet requires mixed layouts and two DEFAULT resources.
    // Stage from consumer-owned linear storage so no CPU lock targets the import.
    desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> tiled, linear;
    CHECK(device->CreateTexture2D(&desc, nullptr, &tiled));
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    CHECK(device->CreateTexture2D(&desc, nullptr, &linear));
    printf("%s CopyResource alias-to-tiled\n", role);
    context->CopyResource(tiled.Get(), alias);
    printf("%s CopyResource tiled-to-linear\n", role);
    context->CopyResource(linear.Get(), tiled.Get());
    return finish_with_event(context, query, role) &&
        verify_pixels(role, device, context, linear.Get(), desc, wanted, &rejected);
}

static bool run_exit_consumer(AdapterMode mode, ExitProbe probe, HANDLE mapping,
    HANDLE imported, HANDLE producer)
{
    printf("Role=exit-consumer PID=%lu\n", GetCurrentProcessId());
    const auto desc = shared_desc();
    if (mode == AdapterMode::hardware &&
        !win_check("Enable process-local GPU color copy",
            SetEnvironmentVariableW(L"OSVGPU_GPU_COLOR_COPY", L"1")))
        return false;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    ComPtr<ID3D11Texture2D> alias;
    {
        ExportView view(mapping);
        if (!win_check("Map consumer export", view.data != nullptr)) return false;
        if (probe != ExitProbe::sequence) {
            uint64_t luid = 0;
            if (!select_adapter(mode, adapter) || !get_luid(adapter.Get(), luid)) return false;
            const bool same = luid == view.data->luid;
            printf("ExitSameAdapter=%u ProducerLuid=%016llx ConsumerLuid=%016llx\n", same,
                static_cast<unsigned long long>(view.data->luid), static_cast<unsigned long long>(luid));
            if (!same || !create_device(adapter.Get(), "consumer", device, context) ||
                !open_shared(device.Get(), reinterpret_cast<HANDLE>(view.data->legacy_handle),
                    desc, alias))
                return false;
        } else if (view.data->legacy_handle != 1) {
            return false;
        }
    }

    // Producer can exit successfully only after this acknowledgement.
    puts(probe == ExitProbe::sequence ? "SequenceExportReceived=1" : "OriginalImportHeld=1");
    const DWORD before_ack = WaitForSingleObject(producer, 0);
    if (before_ack != WAIT_TIMEOUT) {
        fprintf(stderr, "Producer unavailable before import ack: WaitStatus=0x%08lx\n", before_ack);
        return false;
    }
    puts("ProducerRunningAtImportAck=1");
    if (!win_check("Signal original import", SetEvent(imported)) ||
        !wait_for("Wait for producer process termination", WaitForSingleObject(producer, handoff_timeout)))
        return false;
    DWORD exit_code = 0;
    if (!win_check("Read producer exit code", GetExitCodeProcess(producer, &exit_code))) return false;
    printf("ConsumerObservedProducerTermination=%lu\n", exit_code);
    if (exit_code != 0) return false;
    if (probe == ExitProbe::sequence) return true;

    ComPtr<ID3D11Query> query;
    const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
    const bool read_ok = check("Consumer CreateQuery(event)", device->CreateQuery(&query_desc, &query)) &&
        verify_exit_pixels("PostExitProducerSentinel", device.Get(), context.Get(),
            query.Get(), alias.Get(), desc, frames[0], frames[1]);
    bool write_ok = false;
    if (read_ok) {
        ComPtr<ID3D11RenderTargetView> target;
        if (check("Consumer CreateRenderTargetView", device->CreateRenderTargetView(alias.Get(),
                nullptr, &target))) {
            clear(context.Get(), target.Get(), frames[1], "Consumer");
            write_ok = finish_with_event(context.Get(), query.Get(), "Consumer") &&
                verify_exit_pixels("PostExitConsumerSentinel", device.Get(), context.Get(),
                    query.Get(), alias.Get(), desc, frames[1], frames[0]);
        }
    }
    alias.Reset();
    puts("OriginalImportReleased=1");
    context->Flush();
    const bool healthy = check("Consumer final GetDeviceRemovedReason", device->GetDeviceRemovedReason());
    return read_ok && write_ok && healthy;
}

static bool spawn_exit_child(AdapterMode mode, const wchar_t *role, ExitProbe probe,
    HANDLE mapping, HANDLE event, HANDLE peer, KernelHandle &child)
{
    WCHAR path[32768] = {};
    const DWORD size = GetModuleFileNameW(nullptr, path, sizeof(path) / sizeof(path[0]));
    if (!win_check("Get executable path", size && size < sizeof(path) / sizeof(path[0]))) return false;
    WCHAR command[32768] = {};
    const int length = swprintf(command, sizeof(command) / sizeof(command[0]),
        L"\"%ls\" %hs %ls %llu %llu %llu %llu", path, adapter_name(mode), role,
        static_cast<unsigned long long>(probe),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(mapping)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(event)),
        static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(peer)));
    if (length < 0 || static_cast<size_t>(length) >= sizeof(command) / sizeof(command[0])) {
        fprintf(stderr, "Exit probe command line too long\n");
        return false;
    }
    STARTUPINFOW startup = {};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process = {};
    if (!win_check("Create exit probe child", CreateProcessW(path, command, nullptr, nullptr, TRUE,
            0, nullptr, nullptr, &startup, &process)))
        return false;
    child.value = process.hProcess;
    CloseHandle(process.hThread);
    printf("Spawned %ls PID=%lu\n", role, process.dwProcessId);
    return true;
}

static bool record_exit_child(const char *role, HANDLE child, bool deadline_expired)
{
    if (!child) {
        printf("%sExitKind=not-started\n", role);
        return false;
    }
    DWORD status = WaitForSingleObject(child, 0);
    const char *kind = "child-exit";
    if (status == WAIT_TIMEOUT) {
        if (win_check("Stop exit probe child", TerminateProcess(child, deadline_expired ? 124 : 125)))
            kind = deadline_expired ? "watchdog" : "coordinator-cleanup";
        status = WaitForSingleObject(child, 5000);
    }
    DWORD code = 0;
    if (!wait_for("Observe exit probe child termination", status) ||
        !win_check("Read exit probe child status", GetExitCodeProcess(child, &code))) {
        printf("%sExitKind=unobserved\n", role);
        return false;
    }
    printf("%sExitKind=%s %sExit=%lu\n", role, kind, role, code);
    return !strcmp(kind, "child-exit") && code == 0;
}

static bool run_exit_probe(AdapterMode mode, ExitProbe probe)
{
    printf("Role=coordinator PID=%lu ExitProbe=%s\n", GetCurrentProcessId(),
        probe == ExitProbe::sequence ? "sequence-only" :
        probe == ExitProbe::rundown ? "rundown" : "graceful");
    SECURITY_ATTRIBUTES inheritable = {sizeof(inheritable), nullptr, TRUE};
    KernelHandle mapping{CreateFileMappingW(INVALID_HANDLE_VALUE, &inheritable, PAGE_READWRITE,
        0, sizeof(ExitExport), nullptr)};
    KernelHandle ready{CreateEventW(&inheritable, TRUE, FALSE, nullptr)};
    KernelHandle imported{CreateEventW(&inheritable, TRUE, FALSE, nullptr)};
    if (!win_check("Create exit probe IPC", mapping.value && ready.value && imported.value))
        return false;

    KernelHandle producer, consumer, producer_wait;
    DWORD status = WAIT_FAILED;
    if (spawn_exit_child(mode, L"exit-producer", probe, mapping.value, ready.value,
            imported.value, producer)) {
        const HANDLE waits[] = {producer.value, ready.value};
        status = WaitForMultipleObjects(2, waits, FALSE, handoff_timeout);
        if (status == WAIT_OBJECT_0 + 1) {
            if (win_check("Duplicate producer wait handle", DuplicateHandle(GetCurrentProcess(),
                    producer.value, GetCurrentProcess(), &producer_wait.value,
                    SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, TRUE, 0)) &&
                spawn_exit_child(mode, L"exit-consumer", probe, mapping.value, imported.value,
                    producer_wait.value, consumer))
                status = WaitForSingleObject(consumer.value, 2 * handoff_timeout);
            else
                status = WAIT_FAILED;
        } else if (status == WAIT_OBJECT_0) {
            puts("ProducerExitedBeforeExport=1");
            status = WAIT_FAILED;
        }
    }
    const bool timed_out = status == WAIT_TIMEOUT;
    if (timed_out) puts("CoordinatorDeadline=expired");
    const bool completed = consumer.value && wait_for("Wait for exit consumer", status);
    const bool producer_ok = record_exit_child("Producer", producer.value, timed_out);
    const bool consumer_ok = record_exit_child("Consumer", consumer.value, timed_out);
    const bool pass = completed && producer_ok && consumer_ok;
    printf("%s=%s\n", probe == ExitProbe::sequence ? "ProcessExitSequence" : "ProducerExitProbe",
        pass ? "PASS" : "FAIL");
    return pass;
}

static DWORD WINAPI watchdog(void *)
{
    // Covers driver calls that can block inside D3D, including staging Map.
    Sleep(60000);
    // Avoid waiting on a CRT stream lock owned by the stalled thread.
    TerminateProcess(GetCurrentProcess(), 124);
    return 0;
}

static bool parse_u64(const char *text, uint64_t &value)
{
    if (*text < '0' || *text > '9') return false;
    char *end = nullptr;
    errno = 0;
    value = strtoull(text, &end, 10);
    return errno == 0 && *end == '\0';
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    AdapterMode mode;
    if (argc >= 2 && !strcmp(argv[1], "hardware"))
        mode = AdapterMode::hardware;
    else if (argc >= 2 && !strcmp(argv[1], "warp"))
        mode = AdapterMode::warp;
    else if (argc >= 2 && !strcmp(argv[1], "local"))
        mode = AdapterMode::local;
    else {
        fprintf(stderr, "Usage: %s <hardware|warp|local> [event|format-share <unorm|srgb|typeless>|format-reference <unorm|srgb|typeless>|cross-process|producer-exit|producer-exit-rundown|producer-exit-sequence]\n", argv[0]);
        return 2;
    }
    if (argc == 4 && (!strcmp(argv[2], "format-share") || !strcmp(argv[2], "format-reference"))) {
        DXGI_FORMAT format;
        if (!strcmp(argv[3], "unorm")) format = DXGI_FORMAT_B8G8R8A8_UNORM;
        else if (!strcmp(argv[3], "srgb")) format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
        else if (!strcmp(argv[3], "typeless")) format = DXGI_FORMAT_B8G8R8A8_TYPELESS;
        else return 2;
        const bool reference = !strcmp(argv[2], "format-reference");
        if (reference && mode == AdapterMode::hardware) return 2;
        KernelHandle timer{CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr)};
        if (!win_check("Start watchdog", timer.value != nullptr)) return 1;
        printf("Backend=%s\n", argv[1]);
        const bool ok = run_format(mode, format, reference);
        printf("FormatResult=%s\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    }
    const bool producer = argc == 3 && !strcmp(argv[2], "cross-process");
    const bool consumer = argc == 8 && !strcmp(argv[2], "consumer");
    printf("Backend=%s\n", argv[1]);
    if (argc == 2 || (argc == 3 && !strcmp(argv[2], "event")))
        return run(mode, argc == 3) ? 0 : 1;
    if (argc == 3 && !strcmp(argv[2], "producer-exit"))
        return run_exit_probe(mode, ExitProbe::graceful) ? 0 : 1;
    if (argc == 3 && !strcmp(argv[2], "producer-exit-rundown"))
        return run_exit_probe(mode, ExitProbe::rundown) ? 0 : 1;
    if (argc == 3 && mode == AdapterMode::local && !strcmp(argv[2], "producer-exit-sequence"))
        return run_exit_probe(mode, ExitProbe::sequence) ? 0 : 1;
    if (argc == 7 && (!strcmp(argv[2], "exit-producer") || !strcmp(argv[2], "exit-consumer"))) {
        uint64_t probe = 0;
        if (!parse_u64(argv[3], probe) || probe > static_cast<uint64_t>(ExitProbe::sequence) ||
            (probe == static_cast<uint64_t>(ExitProbe::sequence) && mode != AdapterMode::local))
            return 2;
        HANDLE handles[3] = {};
        for (UINT index = 0; index < 3; ++index) {
            uint64_t value = 0;
            if (!parse_u64(argv[index + 4], value) || !value || value > UINTPTR_MAX) return 2;
            handles[index] = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
        }
        const auto variant = static_cast<ExitProbe>(probe);
        const bool ok = !strcmp(argv[2], "exit-producer") ?
            run_exit_producer(mode, variant, handles[0], handles[1], handles[2]) :
            run_exit_consumer(mode, variant, handles[0], handles[1], handles[2]);
        return ok ? 0 : 1;
    }
    if (!producer && !consumer) {
        fprintf(stderr, "Usage: %s <hardware|warp|local> [event|format-share <unorm|srgb|typeless>|format-reference <unorm|srgb|typeless>|cross-process|producer-exit|producer-exit-rundown|producer-exit-sequence]\n", argv[0]);
        return 2;
    }
    KernelHandle timer{CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr)};
    if (!win_check("Start watchdog", timer.value != nullptr)) return 1;
    if (producer) return run_producer(mode) ? 0 : 1;

    HANDLE handles[4] = {};
    for (UINT index = 0; index < 4; ++index) {
        uint64_t value = 0;
        if (!parse_u64(argv[index + 3], value) || !value || value > UINTPTR_MAX) return 2;
        handles[index] = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
    }
    uint64_t luid = 0;
    if (!parse_u64(argv[7], luid)) return 2;
    const HANDLE shared[] = {handles[2], handles[3]};
    printf("ConsumerStartedPID=%lu\n", GetCurrentProcessId());
    return run_consumer(mode, handles[0], handles[1], shared, luid) ? 0 : 1;
}
