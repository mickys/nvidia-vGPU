// SPDX-License-Identifier: MIT
// Creates and releases a feature level 11_0 Direct3D 12 device on the vGPU, built
// with OSVGPU_INTERNAL_D3D12, twice. Between the two, a command queue and a
// committed buffer must each fail without removing the device, as neither is
// implemented, and a fence, which the kernel provides, must work from the CPU.
// With --warp only creation and release are checked, as a control.
//
// Usage: test_d3d12_device [--warp]
// Exit 0: all as expected. Exit 1: a check failed. Exit 2: setup failure.
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <cstdio>
#include <cstring>

static int failures;
static void expect(bool condition, const char *what)
{
    std::printf("%s %s\n", condition ? "ok  " : "FAIL", what);
    failures += !condition;
}

int main(int argc, char **argv)
{
    const bool warp = argc == 2 && !std::strcmp(argv[1], "--warp");
    if (argc != 1 && !warp) return 2;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    IDXGIFactory4 *factory = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory4), reinterpret_cast<void **>(&factory))))
        return 2;
    if (warp) {
        if (FAILED(factory->EnumWarpAdapter(__uuidof(IDXGIAdapter1),
                reinterpret_cast<void **>(&adapter))))
            return 2;
    } else {
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 info = {};
            adapter->GetDesc1(&info);
            if (info.VendorId == 0x10de && wcsstr(info.Description, L"Open Source vGPU")) break;
            adapter->Release();
            adapter = nullptr;
        }
    }
    if (!adapter) { std::puts("Open Source vGPU adapter not found"); return 2; }
    DXGI_ADAPTER_DESC1 wanted = {};
    adapter->GetDesc1(&wanted);

    for (unsigned pass = 1; pass <= 2; ++pass) {
        ID3D12Device *device = nullptr;
        const HRESULT created = D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0,
            __uuidof(ID3D12Device), reinterpret_cast<void **>(&device));
        std::printf("pass %u D3D12CreateDevice(11_0)=0x%08lx\n", pass,
            static_cast<unsigned long>(created));
        expect(created == S_OK && device, "the device is created at feature level 11_0");
        if (!device) break;
        const LUID luid = device->GetAdapterLuid();
        expect(luid.LowPart == wanted.AdapterLuid.LowPart &&
            luid.HighPart == wanted.AdapterLuid.HighPart, "it is on the requested adapter");
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is present");

        if (!warp && pass == 1) {
            const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1,
                D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1};
            D3D12_FEATURE_DATA_FEATURE_LEVELS highest = {4, levels, D3D_FEATURE_LEVEL_9_1};
            HRESULT hr = device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &highest,
                sizeof(highest));
            std::printf("highest feature level=0x%04x hr=0x%08lx\n",
                static_cast<unsigned>(highest.MaxSupportedFeatureLevel),
                static_cast<unsigned long>(hr));
            expect(hr == S_OK && highest.MaxSupportedFeatureLevel == D3D_FEATURE_LEVEL_11_0,
                "the highest feature level is 11_0");

            const D3D12_COMMAND_QUEUE_DESC queue_desc = {};
            ID3D12CommandQueue *queue = nullptr;
            hr = device->CreateCommandQueue(&queue_desc, __uuidof(ID3D12CommandQueue),
                reinterpret_cast<void **>(&queue));
            std::printf("CreateCommandQueue=0x%08lx\n", static_cast<unsigned long>(hr));
            expect(FAILED(hr) && !queue, "a command queue fails");
            ID3D12Fence *fence = nullptr;
            hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence),
                reinterpret_cast<void **>(&fence));
            std::printf("CreateFence=0x%08lx\n", static_cast<unsigned long>(hr));
            if (SUCCEEDED(hr) && fence) {
                const UINT64 initial = fence->GetCompletedValue();
                const HRESULT signalled = fence->Signal(7);
                const UINT64 after = fence->GetCompletedValue();
                std::printf("fence initial=%llu Signal=0x%08lx completed=%llu\n",
                    static_cast<unsigned long long>(initial),
                    static_cast<unsigned long>(signalled), static_cast<unsigned long long>(after));
                expect(initial == 0 && signalled == S_OK && after == 7,
                    "a fence takes a signal from the CPU");
                fence->Release();
            } else {
                expect(false, "a fence is created");
            }
            const D3D12_HEAP_PROPERTIES heap = {D3D12_HEAP_TYPE_UPLOAD,
                D3D12_CPU_PAGE_PROPERTY_UNKNOWN, D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
            const D3D12_RESOURCE_DESC buffer = {D3D12_RESOURCE_DIMENSION_BUFFER, 0, 256, 1, 1, 1,
                DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
                D3D12_RESOURCE_FLAG_NONE};
            ID3D12Resource *resource = nullptr;
            hr = device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer,
                D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, __uuidof(ID3D12Resource),
                reinterpret_cast<void **>(&resource));
            std::printf("CreateCommittedResource=0x%08lx\n", static_cast<unsigned long>(hr));
            expect(FAILED(hr) && !resource, "a committed buffer fails");
            const HRESULT removed = device->GetDeviceRemovedReason();
            std::printf("device_removed_reason=0x%08lx\n", static_cast<unsigned long>(removed));
            expect(removed == S_OK, "the device is still present after the failures");
        }
        const ULONG references = device->Release();
        std::printf("pass %u references after release=%lu\n", pass, references);
        expect(references == 0, "the device is released");
    }
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
