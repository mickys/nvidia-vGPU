// SPDX-License-Identifier: MIT
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu_test_adapter.hpp"

using Microsoft::WRL::ComPtr;

static bool check(const char *step, HRESULT hr)
{
    printf("%s=0x%08lx\n", step, static_cast<unsigned long>(hr));
    return hr == S_OK;
}

#define CHECK(call) do { if (!check(#call, (call))) return false; } while (0)

static constexpr BYTE expected[] = {191, 128, 64, 255};

static bool verify_pixels(const char *role, ID3D11Device *device, ID3D11DeviceContext *context,
    ID3D11Texture2D *texture, D3D11_TEXTURE2D_DESC desc)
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

    UINT matches = 0;
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto *row = static_cast<const BYTE *>(mapped.pData) + y * mapped.RowPitch;
        for (UINT x = 0; x < desc.Width; ++x) {
            const BYTE *pixel = row + x * sizeof(expected);
            if (memcmp(pixel, expected, sizeof(expected)) == 0) {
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
        role, matches, total, expected[0], expected[1], expected[2], expected[3]);
    CHECK(device->GetDeviceRemovedReason());
    return matches == total;
}

static bool finish_with_event(ID3D11DeviceContext *context, ID3D11Query *query)
{
    printf("Producer End(event)\n");
    context->End(query);
    context->Flush();
    const ULONGLONG deadline = GetTickCount64() + 5000;
    do {
        BOOL complete = FALSE;
        const HRESULT status = context->GetData(query, &complete, sizeof(complete),
            D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (status != S_FALSE)
            return check("GetData(event)", status) && complete;
        Sleep(1);
    } while (GetTickCount64() < deadline);
    fprintf(stderr, "Producer event query timed out\n");
    return false;
}

static bool run(bool warp, bool use_event)
{
    ComPtr<IDXGIFactory4> factory;
    CHECK(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
    ComPtr<IDXGIAdapter> adapter;
    if (warp) {
        CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
    } else {
        for (UINT index = 0;; ++index) {
            CHECK(factory->EnumAdapters(index, &adapter));
            DXGI_ADAPTER_DESC desc = {};
            CHECK(adapter->GetDesc(&desc));
            if (desc.VendorId == 0x10de && desc.DeviceId == 0x26b1) break;
            adapter.Reset();
        }
    }

    constexpr D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_1;
    constexpr UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    ComPtr<ID3D11Device> producer, consumer;
    ComPtr<ID3D11DeviceContext> producer_context, consumer_context;
    printf("Role=producer\n");
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        flags, &level, 1, D3D11_SDK_VERSION, &producer, nullptr, &producer_context));
    if (!osvgpu_test_adapter_identity(producer.Get(), adapter.Get())) return false;
    printf("Role=consumer\n");
    CHECK(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr,
        flags, &level, 1, D3D11_SDK_VERSION, &consumer, nullptr, &consumer_context));
    if (!osvgpu_test_adapter_identity(consumer.Get(), adapter.Get())) return false;
    ComPtr<IUnknown> producer_identity, consumer_identity;
    CHECK(producer.As(&producer_identity));
    CHECK(consumer.As(&consumer_identity));
    const bool distinct = producer_identity.Get() != consumer_identity.Get();
    printf("DistinctDevices=%u\n", distinct);
    if (!distinct) return false;

    D3D11_TEXTURE2D_DESC desc = {};
    desc.Width = 64;
    desc.Height = 32;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    ComPtr<ID3D11Texture2D> source;
    CHECK(producer->CreateTexture2D(&desc, nullptr, &source));

    ComPtr<IDXGIResource> resource;
    CHECK(source.As(&resource));
    HANDLE shared = nullptr;
    CHECK(resource->GetSharedHandle(&shared));
    if (!shared) {
        fprintf(stderr, "GetSharedHandle returned a null handle\n");
        return false;
    }
    // This legacy shared handle stays valid while the resource is alive.
    ComPtr<ID3D11RenderTargetView> target;
    CHECK(producer->CreateRenderTargetView(source.Get(), nullptr, &target));
    constexpr FLOAT rgba[] = {expected[2] / 255.f, expected[1] / 255.f,
        expected[0] / 255.f, expected[3] / 255.f};
    ComPtr<ID3D11Query> query;
    if (use_event) {
        const D3D11_QUERY_DESC query_desc = {D3D11_QUERY_EVENT, 0};
        CHECK(producer->CreateQuery(&query_desc, &query));
        constexpr FLOAT first_clear[] = {1, 0, 0, 1};
        producer_context->ClearRenderTargetView(target.Get(), first_clear);
        if (!finish_with_event(producer_context.Get(), query.Get()))
            return false;
    }
    printf("Producer ClearRenderTargetView\n");
    producer_context->ClearRenderTargetView(target.Get(), rgba);
    // Keep the producer's blocking map out of the event-based handoff.
    const bool producer_ready = use_event ?
        finish_with_event(producer_context.Get(), query.Get()) :
        verify_pixels("Producer", producer.Get(), producer_context.Get(), source.Get(), desc);
    if (!producer_ready)
        return false;

    ComPtr<ID3D11Texture2D> opened;
    printf("Consumer OpenSharedResource begin\n");
    CHECK(consumer->OpenSharedResource(shared, IID_PPV_ARGS(&opened)));
    D3D11_TEXTURE2D_DESC actual = {};
    opened->GetDesc(&actual);
    if (actual.Width != desc.Width || actual.Height != desc.Height ||
        actual.Format != desc.Format || actual.SampleDesc.Count != 1 ||
        actual.SampleDesc.Quality != 0 || actual.MipLevels != 1 || actual.ArraySize != 1) {
        fprintf(stderr, "Opened texture description mismatch\n");
        return false;
    }

    return verify_pixels("Consumer", consumer.Get(), consumer_context.Get(), opened.Get(), desc);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2 || argc > 3 || (strcmp(argv[1], "hardware") && strcmp(argv[1], "warp")) ||
        (argc == 3 && strcmp(argv[2], "event"))) {
        fprintf(stderr, "Usage: %s <hardware|warp> [event]\n", argv[0]);
        return 2;
    }
    printf("Backend=%s\n", argv[1]);
    return run(!strcmp(argv[1], "warp"), argc == 3) ? 0 : 1;
}
