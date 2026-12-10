// SPDX-License-Identifier: MIT
#pragma once
#include <d3d11_4.h>
#include <dxgi1_2.h>

template<class T> struct ComObject {
    T *ptr{};
    ~ComObject() { if (ptr) ptr->Release(); }
    T *operator->() const { return ptr; }
};

static void check_hr(HRESULT result, const char *name)
{
    std::printf("%s HRESULT=0x%08lx\n", name, static_cast<unsigned long>(result));
    require(SUCCEEDED(result), name);
}

#define HR(call) check_hr((call), #call)

class ForeignInterop {
    ComObject<ID3D11Device> device;
    ComObject<ID3D11Device1> device1;
    ComObject<ID3D11Device5> device5;
    ComObject<ID3D11DeviceContext> context;
    ComObject<ID3D11DeviceContext4> context4;
    ComObject<ID3D11Texture2D> input, output;
    ComObject<IDXGIKeyedMutex> input_mutex, output_mutex;
    ComObject<ID3D11Fence> input_fence, output_fence;
    bool input_locked{}, output_locked{};

    static D3D11_TEXTURE2D_DESC texture_desc()
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        return desc;
    }
public:
    ~ForeignInterop()
    {
        if (input_locked) input_mutex->ReleaseSync(0);
        if (output_locked) output_mutex->ReleaseSync(0);
    }

    void open(LUID luid)
    {
        ComObject<IDXGIFactory1> factory;
        HR(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void **>(&factory.ptr)));
        ComObject<IDXGIAdapter1> adapter;
        for (UINT index = 0; factory->EnumAdapters1(index, &adapter.ptr) == S_OK; ++index) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && desc.AdapterLuid.LowPart == luid.LowPart &&
                desc.AdapterLuid.HighPart == luid.HighPart) break;
            adapter->Release();
            adapter.ptr = nullptr;
        }
        require(adapter.ptr, "matching D3D11 adapter LUID");
        HR(D3D11CreateDevice(adapter.ptr, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &device.ptr, nullptr, &context.ptr));
        HR(device->QueryInterface(__uuidof(ID3D11Device1), reinterpret_cast<void **>(&device1.ptr)));
        HR(device->QueryInterface(__uuidof(ID3D11Device5), reinterpret_cast<void **>(&device5.ptr)));
        HR(context->QueryInterface(__uuidof(ID3D11DeviceContext4), reinterpret_cast<void **>(&context4.ptr)));
    }

    HANDLE make_input()
    {
        auto desc = texture_desc();
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        uint32_t pixels[height][width];
        for (auto &row : pixels)
            for (unsigned x = 0; x < width; ++x)
                row[x] = interop_pixel(x);
        const D3D11_SUBRESOURCE_DATA pattern{pixels, sizeof(pixels[0]), 0};
        HR(device->CreateTexture2D(&desc, &pattern, &input.ptr));
        HR(input->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&input_mutex.ptr)));
        require(input_mutex->AcquireSync(0, 3000) == S_OK, "input keyed mutex");
        input_locked = true;
        ComObject<IDXGIResource1> resource;
        HR(input->QueryInterface(__uuidof(IDXGIResource1), reinterpret_cast<void **>(&resource.ptr)));
        HANDLE handle{};
        HR(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            nullptr, &handle));
        return handle;
    }

    HANDLE make_input_fence()
    {
        HR(device5->CreateFence(0, D3D11_FENCE_FLAG_SHARED, __uuidof(ID3D11Fence),
            reinterpret_cast<void **>(&input_fence.ptr)));
        HANDLE handle{};
        HR(input_fence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle));
        return handle;
    }

    void open_output(HANDLE texture, HANDLE fence)
    {
        HR(device1->OpenSharedResource1(texture, __uuidof(ID3D11Texture2D),
            reinterpret_cast<void **>(&output.ptr)));
        HR(device5->OpenSharedFence(fence, __uuidof(ID3D11Fence),
            reinterpret_cast<void **>(&output_fence.ptr)));
        HR(output->QueryInterface(__uuidof(IDXGIKeyedMutex), reinterpret_cast<void **>(&output_mutex.ptr)));
        require(output_mutex->AcquireSync(0, 3000) == S_OK, "output keyed mutex");
        output_locked = true;
    }

    void signal_input(uint64_t value)
    {
        HR(context4->Signal(input_fence.ptr, value));
        context->Flush();
    }

    void verify_output(uint64_t value)
    {
        require(output_fence->GetCompletedValue() >= value, "D3D11 sees Vulkan fence signal");
        auto desc = texture_desc();
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ComObject<ID3D11Texture2D> staging;
        HR(device->CreateTexture2D(&desc, nullptr, &staging.ptr));
        context->CopyResource(staging.ptr, output.ptr);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HR(context->Map(staging.ptr, 0, D3D11_MAP_READ, 0, &mapped));
        bool match = true;
        for (unsigned y = 0; y < height; ++y) {
            const auto *row = reinterpret_cast<const uint32_t *>(
                static_cast<const uint8_t *>(mapped.pData) + y * mapped.RowPitch);
            for (unsigned x = 0; x < width; ++x) match &= row[x] == interop_pixel(x);
        }
        context->Unmap(staging.ptr, 0);
        require(match, "D3D11 output pattern mismatch");
    }
};
