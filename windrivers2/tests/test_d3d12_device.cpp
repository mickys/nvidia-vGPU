// SPDX-License-Identifier: MIT
// Checks two FL11_0 create/release cycles and native queue, CPU fence and
// committed upload buffer creation. Software reference modes check the cycles.
#include "native_harness/d3d.h"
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

struct modes {
    bool warp = false;
};

static int parse_mode(int, char *const argv[], void *data)
{
    auto &mode = *static_cast<modes *>(data);
    if (!std::strcmp(argv[0], "--warp") && !mode.warp) {
        mode.warp = true;
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    modes mode;
    probe_options options{};
    if (!probe_parse(argc, argv, parse_mode, &mode, &options) ||
        (mode.warp && options.adapter != PROBE_OURS)) {
        probe_result(stdout, "arguments", false);
        return probe_finish(stdout, 2);
    }
    if (mode.warp)
        options.adapter = PROBE_WARP;
    std::setvbuf(stdout, nullptr, _IONBF, 0);

    for (unsigned pass = 1; pass <= 2; ++pass) {
        ID3D12Device *device = nullptr;
        const HRESULT created = probe_d3d12_create(options.adapter, D3D_FEATURE_LEVEL_11_0,
            &device, nullptr);
        if (FAILED(created)) {
            std::fprintf(stderr, "pass %u D3D12CreateDevice(11_0)=0x%08lx\n", pass,
                static_cast<unsigned long>(created));
            probe_result(stdout, "device creation", false);
            return probe_finish(stdout, 2);
        }
        std::printf("pass %u D3D12CreateDevice(11_0)=0x%08lx\n", pass,
            static_cast<unsigned long>(created));
        expect(device->GetDeviceRemovedReason() == S_OK, "the device is present");

        if (options.adapter == PROBE_OURS && pass == 1) {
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
            expect(hr == S_OK && queue, "a direct command queue is created");
            if (queue) queue->Release();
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
            expect(hr == S_OK && resource, "a committed upload buffer is created");
            if (resource) resource->Release();
            const HRESULT removed = device->GetDeviceRemovedReason();
            std::printf("device_removed_reason=0x%08lx\n", static_cast<unsigned long>(removed));
            expect(removed == S_OK, "the device is still present after queue and buffer creation");
        }
        const ULONG references = device->Release();
        std::printf("pass %u references after release=%lu\n", pass, references);
        expect(references == 0, "the device is released");
    }
    std::printf("%s: %d check(s) failed\n", failures ? "FAIL" : "PASS", failures);
    probe_result(stdout, "device checks", failures == 0);
    return probe_finish(stdout, failures ? 1 : 0);
}
