// SPDX-License-Identifier: MIT
#include "native_harness/d3d.h"
#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <vector>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

static ID3D12Device *active_device;
static ComPtr<ID3D12InfoQueue> info_queue;
static UINT64 debug_messages_printed;
static void print_debug_messages();

static bool step(const char *name, HRESULT status)
{
    std::printf("%s=0x%08lx\n", name, static_cast<unsigned long>(status));
    if (FAILED(status)) {
        if (active_device)
            std::printf("failed_step=%s GetDeviceRemovedReason=0x%08lx\n", name,
                static_cast<unsigned long>(active_device->GetDeviceRemovedReason()));
        print_debug_messages();
    }
    return SUCCEEDED(status);
}

static bool submit(ID3D12Device *device, ID3D12CommandQueue *queue,
    ID3D12GraphicsCommandList *list, ID3D12Fence *fence, UINT64 value)
{
    if (!step("Close", list->Close()))
        return false;
    ID3D12CommandList *lists[] = {list};
    queue->ExecuteCommandLists(1, lists);
    if (!step("ExecuteCommandLists.device_removed_reason", device->GetDeviceRemovedReason()))
        return false;
    if (!step("WaitForFence", probe_d3d12_drain(queue, fence, value, 5000))) {
        probe_result(stdout, "device drain", false);
        std::exit(probe_finish(stdout, 2));
    }
    return true;
}

static bool make_queue(ID3D12Device *device, D3D12_COMMAND_LIST_TYPE type,
    ComPtr<ID3D12CommandQueue> &queue, ComPtr<ID3D12CommandAllocator> &allocator,
    ComPtr<ID3D12Fence> &fence)
{
    D3D12_COMMAND_QUEUE_DESC desc = {};
    desc.Type = type;
    return step("CreateCommandQueue", device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue))) &&
        step("CreateCommandAllocator", device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator))) &&
        step("CreateFence", device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)));
}

static bool empty_gate(ID3D12Device *device)
{
    const D3D12_COMMAND_LIST_TYPE types[] = {D3D12_COMMAND_LIST_TYPE_DIRECT,
        D3D12_COMMAND_LIST_TYPE_COMPUTE, D3D12_COMMAND_LIST_TYPE_COPY};
    const char *names[] = {"DIRECT", "COMPUTE", "COPY"};
    for (unsigned i = 0; i < ARRAYSIZE(types); ++i) {
        std::printf("queue_gate=%s\n", names[i]);
        ComPtr<ID3D12CommandQueue> queue;
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> list;
        ComPtr<ID3D12Fence> fence;
        if (!make_queue(device, types[i], queue, allocator, fence) ||
            !step("CreateCommandList", device->CreateCommandList(0, types[i], allocator.Get(),
                nullptr, IID_PPV_ARGS(&list))) ||
            !submit(device, queue.Get(), list.Get(), fence.Get(), 1))
            return false;
    }
    return true;
}

static constexpr UINT buffer_bytes = 65536;

static D3D12_RESOURCE_DESC buffer_desc()
{
    return {D3D12_RESOURCE_DIMENSION_BUFFER, 0, buffer_bytes, 1, 1, 1,
        DXGI_FORMAT_UNKNOWN, {1, 0}, D3D12_TEXTURE_LAYOUT_ROW_MAJOR, D3D12_RESOURCE_FLAG_NONE};
}

static void print_device_caps(ID3D12Device *device)
{
    D3D12_FEATURE_DATA_ARCHITECTURE architecture = {};
    if (step("CheckFeatureSupport.ARCHITECTURE", device->CheckFeatureSupport(
            D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture))))
        std::printf("architecture node=%u tile_based=%d uma=%d cache_coherent_uma=%d\n",
            architecture.NodeIndex, architecture.TileBasedRenderer, architecture.UMA,
            architecture.CacheCoherentUMA);

    D3D12_FEATURE_DATA_ARCHITECTURE1 architecture1 = {};
    if (step("CheckFeatureSupport.ARCHITECTURE1", device->CheckFeatureSupport(
            D3D12_FEATURE_ARCHITECTURE1, &architecture1, sizeof(architecture1))))
        std::printf("architecture1 node=%u tile_based=%d uma=%d cache_coherent_uma=%d isolated_mmu=%d\n",
            architecture1.NodeIndex, architecture1.TileBasedRenderer, architecture1.UMA,
            architecture1.CacheCoherentUMA, architecture1.IsolatedMMU);

    D3D12_FEATURE_DATA_D3D12_OPTIONS options = {};
    if (step("CheckFeatureSupport.D3D12_OPTIONS", device->CheckFeatureSupport(
            D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))))
        std::printf("options resource_heap_tier=%u resource_binding_tier=%u gpuva_resource_bits=%u\n",
            static_cast<unsigned>(options.ResourceHeapTier),
            static_cast<unsigned>(options.ResourceBindingTier), options.MaxGPUVirtualAddressBitsPerResource);

    D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT va = {};
    if (step("CheckFeatureSupport.GPU_VIRTUAL_ADDRESS_SUPPORT", device->CheckFeatureSupport(
            D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &va, sizeof(va))))
        std::printf("gpuva resource_bits=%u process_bits=%u\n",
            va.MaxGPUVirtualAddressBitsPerResource, va.MaxGPUVirtualAddressBitsPerProcess);
}

static void print_memory_budget(IDXGIAdapter1 *adapter)
{
    ComPtr<IDXGIAdapter3> budget_adapter;
    if (!step("QueryInterface.IDXGIAdapter3", adapter->QueryInterface(IID_PPV_ARGS(&budget_adapter))))
        return;

    for (const auto group : {DXGI_MEMORY_SEGMENT_GROUP_LOCAL, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL}) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
        const char *name = group == DXGI_MEMORY_SEGMENT_GROUP_LOCAL ? "local" : "nonlocal";
        if (step(name, budget_adapter->QueryVideoMemoryInfo(0, group, &info)))
            std::printf("memory_segment=%s budget=%llu usage=%llu available_for_reservation=%llu\n",
                name, info.Budget, info.CurrentUsage, info.AvailableForReservation);
    }
}

static bool make_buffer(ID3D12Device *device, const char *label, D3D12_HEAP_TYPE type,
    D3D12_RESOURCE_STATES state, ComPtr<ID3D12Resource> &buffer)
{
    D3D12_HEAP_PROPERTIES heap = {type, D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        D3D12_MEMORY_POOL_UNKNOWN, 1, 1};
    if (type == D3D12_HEAP_TYPE_CUSTOM) {
        heap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
        heap.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
    }
    const D3D12_RESOURCE_DESC desc = buffer_desc();
    return step(label, device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &desc, state, nullptr, IID_PPV_ARGS(&buffer)));
}

static BYTE pattern(UINT i)
{
    return static_cast<BYTE>((i * 13u) ^ (i >> 8));
}

static bool resource_copy(ID3D12Device *device, bool custom, UINT &wrong_bytes)
{
    ComPtr<ID3D12Resource> upload, intermediate, readback;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (!make_buffer(device, custom ? "CreateCommittedResource.CUSTOM_WRITE_BACK" :
            "CreateCommittedResource.UPLOAD", custom ? D3D12_HEAP_TYPE_CUSTOM :
            D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ, upload) ||
        !make_buffer(device, "CreateCommittedResource.DEFAULT", D3D12_HEAP_TYPE_DEFAULT,
            D3D12_RESOURCE_STATE_COMMON, intermediate) ||
        !make_buffer(device, "CreateCommittedResource.READBACK", D3D12_HEAP_TYPE_READBACK,
            D3D12_RESOURCE_STATE_COPY_DEST, readback))
        return false;

    const D3D12_RANGE empty = {0, 0}, whole = {0, buffer_bytes};
    void *mapped = nullptr;
    if (!step("Map.upload", upload->Map(0, &empty, &mapped)) ||
        !step("Map.upload.pointer", mapped ? S_OK : E_POINTER))
        return false;
    for (UINT i = 0; i < buffer_bytes; ++i)
        static_cast<volatile BYTE *>(mapped)[i] = pattern(i);
    upload->Unmap(0, &whole);
    step("Unmap.upload.device_removed_reason", device->GetDeviceRemovedReason());

    if (!make_queue(device, type, queue, allocator, fence) ||
        !step("CreateCommandList", device->CreateCommandList(0, type, allocator.Get(),
            nullptr, IID_PPV_ARGS(&list))))
        return false;

    // COMMON promotes to COPY_DEST for the first submission. The fence
    // confirms completion and buffer decay before the second promotion.
    list->CopyBufferRegion(intermediate.Get(), 0, upload.Get(), 0, buffer_bytes);
    if (!step("CopyBufferRegion.upload_to_default.device_removed_reason", device->GetDeviceRemovedReason()) ||
        !submit(device, queue.Get(), list.Get(), fence.Get(), 1) ||
        !step("Reset.command_allocator", allocator->Reset()) ||
        !step("Reset.command_list", list->Reset(allocator.Get(), nullptr)))
        return false;

    list->CopyBufferRegion(readback.Get(), 0, intermediate.Get(), 0, buffer_bytes);
    if (!step("CopyBufferRegion.default_to_readback.device_removed_reason", device->GetDeviceRemovedReason()) ||
        !submit(device, queue.Get(), list.Get(), fence.Get(), 2))
        return false;

    mapped = nullptr;
    if (!step("Map.readback", readback->Map(0, &whole, &mapped)) ||
        !step("Map.readback.pointer", mapped ? S_OK : E_POINTER))
        return false;
    wrong_bytes = 0;
    for (UINT i = 0; i < buffer_bytes; ++i)
        wrong_bytes += static_cast<const BYTE *>(mapped)[i] != pattern(i);
    readback->Unmap(0, &empty);
    return step("Unmap.readback.device_removed_reason", device->GetDeviceRemovedReason()) &&
        wrong_bytes == 0;
}

static void print_debug_messages()
{
    if (!info_queue)
        return;

    const UINT64 count = info_queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    for (; debug_messages_printed < count; ++debug_messages_printed) {
        const UINT64 i = debug_messages_printed;
        SIZE_T bytes = 0;
        if (FAILED(info_queue->GetMessage(i, nullptr, &bytes))) {
            std::printf("debug_message[%llu] size query failed\n", i);
            continue;
        }
        std::vector<char> storage(bytes);
        auto *message = reinterpret_cast<D3D12_MESSAGE *>(storage.data());
        if (SUCCEEDED(info_queue->GetMessage(i, message, &bytes)))
            std::printf("debug_message[%llu] severity=%u id=%u %s\n", i,
                static_cast<unsigned>(message->Severity), static_cast<unsigned>(message->ID),
                message->pDescription);
        else
            std::printf("debug_message[%llu] retrieval failed\n", i);
    }
}

struct modes {
    bool warp = false;
    bool custom = false;
};

static int parse_mode(int, char *const argv[], void *data)
{
    auto &mode = *static_cast<modes *>(data);
    if (!std::strcmp(argv[0], "--warp") && !mode.warp) {
        mode.warp = true;
        return 1;
    }
    if (!std::strcmp(argv[0], "--custom") && !mode.custom) {
        mode.custom = true;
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
    if (options.adapter != PROBE_OURS && probe_running_under_wine()) {
        probe_result(stdout, "device creation", false);
        return probe_finish(stdout, 2);
    }
    ComPtr<ID3D12Debug> debug;
    if (step("D3D12GetDebugInterface", D3D12GetDebugInterface(IID_PPV_ARGS(&debug))))
        debug->EnableDebugLayer();

    ComPtr<ID3D12Device> device;
    const HRESULT created = probe_d3d12_create(options.adapter, D3D_FEATURE_LEVEL_11_0,
        device.GetAddressOf(), nullptr);
    if (FAILED(created)) {
        std::fprintf(stderr, "D3D12CreateDevice failed: 0x%08lx\n",
            static_cast<unsigned long>(created));
        probe_result(stdout, "device creation", false);
        return probe_finish(stdout, 2);
    }
    active_device = device.Get();
    if (debug)
        step("QueryInterface.ID3D12InfoQueue", device.As(&info_queue));
    print_device_caps(device.Get());
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    if (step("CreateDXGIFactory1", CreateDXGIFactory1(IID_PPV_ARGS(&factory))) &&
        step("EnumAdapterByLuid", factory->EnumAdapterByLuid(device->GetAdapterLuid(),
            IID_PPV_ARGS(&adapter))))
        print_memory_budget(adapter.Get());

    UINT wrong_bytes = buffer_bytes;
    bool passed = false;
    if (empty_gate(device.Get())) {
        const auto desc = buffer_desc();
        std::puts("GetResourceAllocationInfo.enter width=65536");
        const auto allocation = device->GetResourceAllocationInfo(0, 1, &desc);
        std::printf("GetResourceAllocationInfo.exit bytes=%llu alignment=%llu\n",
            allocation.SizeInBytes, allocation.Alignment);
        if (step("GetResourceAllocationInfo.valid",
                allocation.SizeInBytes != UINT64_MAX ? S_OK : E_FAIL)) {
            std::printf("resource_copy_variant=%s\n", mode.custom ? "custom_write_back" : "standard");
            passed = resource_copy(device.Get(), mode.custom, wrong_bytes);
        }
    }
    print_debug_messages();
    info_queue.Reset();
    std::printf("case=resource-copy %s wrong_bytes=%u device=%s\n",
        passed ? "PASS" : "FAIL", wrong_bytes, options.adapter == PROBE_OURS ? "osvgpu" :
        options.adapter == PROBE_WARP ? "warp" : "basic-render");
    probe_result(stdout, "resource copy", passed);
    return probe_finish(stdout, passed ? 0 : 1);
}
