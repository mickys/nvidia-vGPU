// SPDX-License-Identifier: MIT
// Port of test_d3d12_device.cpp. The queue/buffer failure expectations
// describe the trial driver, while the reference checks device lifetime.
#include "native_harness/d3d.h"

static bool check(bool passed, const char *name)
{
    probe_result(stdout, name, passed);
    return passed;
}

static bool check_trial_device(ID3D12Device *device)
{
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_12_1};
    D3D12_FEATURE_DATA_FEATURE_LEVELS highest = {4, levels, D3D_FEATURE_LEVEL_9_1};
    HRESULT hr = device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &highest, sizeof(highest));
    fprintf(stderr, "highest feature level=0x%04x hr=0x%08lx\n",
            static_cast<unsigned>(highest.MaxSupportedFeatureLevel), static_cast<unsigned long>(hr));
    bool ok = check(hr == S_OK && highest.MaxSupportedFeatureLevel == D3D_FEATURE_LEVEL_11_0,
                    "highest feature level is 11_0");

    const D3D12_COMMAND_QUEUE_DESC queue_desc = {};
    ID3D12CommandQueue *queue = nullptr;
    hr = device->CreateCommandQueue(&queue_desc, __uuidof(ID3D12CommandQueue),
                                    reinterpret_cast<void **>(&queue));
    fprintf(stderr, "CreateCommandQueue=0x%08lx\n", static_cast<unsigned long>(hr));
    ok &= check(FAILED(hr) && !queue, "command queue creation fails");
    if (queue)
        queue->Release();

    ID3D12Fence *fence = nullptr;
    hr = device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence),
                             reinterpret_cast<void **>(&fence));
    fprintf(stderr, "CreateFence=0x%08lx\n", static_cast<unsigned long>(hr));
    ok &= check(SUCCEEDED(hr) && fence, "fence creation");
    if (fence) {
        const UINT64 initial = fence->GetCompletedValue();
        const HRESULT signalled = fence->Signal(7);
        const UINT64 after = fence->GetCompletedValue();
        fprintf(stderr, "fence initial=%llu Signal=0x%08lx completed=%llu\n",
                static_cast<unsigned long long>(initial), static_cast<unsigned long>(signalled),
                static_cast<unsigned long long>(after));
        ok &= check(initial == 0 && signalled == S_OK && after == 7,
                    "fence takes a CPU signal");
        fence->Release();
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
    fprintf(stderr, "CreateCommittedResource=0x%08lx\n", static_cast<unsigned long>(hr));
    ok &= check(FAILED(hr) && !resource, "committed buffer creation fails");
    if (resource)
        resource->Release();
    const HRESULT removed = device->GetDeviceRemovedReason();
    fprintf(stderr, "device_removed_reason=0x%08lx\n", static_cast<unsigned long>(removed));
    ok &= check(removed == S_OK, "device survives the failures");
    return ok;
}

int main(int argc, char **argv)
{
    probe_options options;
    if (!probe_parse(argc, argv, nullptr, nullptr, &options)) {
        fputs("Usage: test_d3d12_device_harness [--reference warp|basic-render]\n", stderr);
        return probe_finish(stdout, 2);
    }

    bool ok = true;
    for (unsigned pass = 1; pass <= 2; ++pass) {
        ID3D12Device *device;
        bool setup_failed;
        const HRESULT hr = probe_d3d12_create(options.adapter, D3D_FEATURE_LEVEL_11_0,
                                              &device, &setup_failed);
        fprintf(stderr, "pass %u D3D12 device setup=0x%08lx\n",
                pass, static_cast<unsigned long>(hr));
        if (!check(hr == S_OK, "device creation at feature level 11_0"))
            return probe_finish(stdout, setup_failed ? 2 : 1);

        ok &= check(device->GetDeviceRemovedReason() == S_OK, "device is present");
        if (pass == 1 && options.adapter == PROBE_OURS)
            ok &= check_trial_device(device);
        const ULONG references = device->Release();
        fprintf(stderr, "pass %u references after release=%lu\n", pass, references);
        ok &= check(references == 0, "device is released");
    }
    return probe_finish(stdout, ok ? 0 : 1);
}
