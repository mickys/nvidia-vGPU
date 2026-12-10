// SPDX-License-Identifier: MIT
#pragma once
#define OSVGPU_TEST_GDI_PRESENT
extern "C" {
#include "osvgpu/spirv_graphics.h"
}
#include "vulkan_image_fake_kmt.hpp"
#include "osvgpu/texture.h"
#include "../src/um/vulkan/win32_interop_calls.hpp"

namespace interop_fixture {
constexpr uint64_t fence_magic = 0x564b46454e434531ull;
constexpr uint32_t pitch = 256;
constexpr uint32_t texture_bytes = pitch * height;
constexpr uint32_t padded_bytes = (texture_bytes + 4095u) & ~4095u;
static unsigned sample_draws;

struct FencePage {
    uint64_t magic;
    volatile LONG64 value;
};
struct Sync {
    HANDLE mapping{};
    FencePage *page{};
};
static Sync syncs[16];
static void *texture_views[osvgpu_fake_kmt::max_allocations];

static HANDLE new_mapping(DWORD bytes)
{
    return CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, bytes, nullptr);
}

static HANDLE create_texture()
{
    const HANDLE handle = new_mapping(4096 + padded_bytes);
    if (!handle) return nullptr;
    auto *base = static_cast<uint8_t *>(MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!base) {
        CloseHandle(handle);
        return nullptr;
    }
    osvgpu_umd_resource_desc desc{};
    desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    desc.size = sizeof(desc);
    desc.width = width;
    desc.height = height;
    desc.pitch = pitch;
    desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    desc.allocation_bytes = padded_bytes;
    std::memcpy(base, &desc, sizeof(desc));
    UnmapViewOfFile(base);
    return handle;
}

static NTSTATUS APIENTRY query_texture(D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE *args)
{
    const auto *meta = static_cast<const osvgpu_umd_resource_desc *>(
        MapViewOfFile(args->hNtHandle, FILE_MAP_READ, 0, 0, 0));
    if (!meta) return STATUS_INVALID_HANDLE;
    const bool valid = meta->magic == OSVGPU_UMD_RESOURCE_MAGIC;
    UnmapViewOfFile(meta);
    if (!valid) return STATUS_INVALID_HANDLE;
    args->NumAllocations = 1;
    args->TotalPrivateDriverDataSize = sizeof(osvgpu_umd_resource_desc);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY open_texture(D3DKMT_OPENRESOURCEFROMNTHANDLE *args)
{
    using namespace osvgpu_fake_kmt;
    auto *base = static_cast<uint8_t *>(MapViewOfFile(args->hNtHandle, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    const auto *meta = reinterpret_cast<const osvgpu_umd_resource_desc *>(base);
    if (!base) return STATUS_INVALID_HANDLE;
    if (meta->magic != OSVGPU_UMD_RESOURCE_MAGIC) {
        UnmapViewOfFile(base);
        return STATUS_INVALID_HANDLE;
    }
    for (D3DKMT_HANDLE slot = 1; slot < max_allocations; ++slot) {
        if (allocations[slot].backing) continue;
        texture_views[slot] = base;
        allocations[slot] = {base + 4096, meta->allocation_bytes, false, meta->width,
            meta->height, meta->pitch, false, meta->flags, meta->format};
        std::memcpy(args->pTotalPrivateDriverDataBuffer, meta, sizeof(*meta));
        args->pOpenAllocationInfo2[0].hAllocation = slot;
        args->pOpenAllocationInfo2[0].PrivateDriverDataSize = sizeof(*meta);
        args->hResource = slot;
        ++live_allocations;
        return STATUS_SUCCESS;
    }
    UnmapViewOfFile(base);
    return STATUS_NO_MEMORY;
}

static NTSTATUS close_texture(D3DKMT_HANDLE resource)
{
    using namespace osvgpu_fake_kmt;
    if (resource >= max_allocations || !texture_views[resource]) return STATUS_INVALID_HANDLE;
    UnmapViewOfFile(texture_views[resource]);
    texture_views[resource] = nullptr;
    allocations[resource] = {};
    --live_allocations;
    return STATUS_SUCCESS;
}

static HANDLE new_fence(uint64_t initial)
{
    const HANDLE handle = new_mapping(sizeof(FencePage));
    if (!handle) return nullptr;
    auto *page = static_cast<FencePage *>(MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!page) {
        CloseHandle(handle);
        return nullptr;
    }
    page->magic = fence_magic;
    page->value = static_cast<LONG64>(initial);
    UnmapViewOfFile(page);
    return handle;
}

static NTSTATUS open_fence(HANDLE handle, D3DKMT_HANDLE &id, void *&address)
{
    auto *page = static_cast<FencePage *>(MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, 0));
    if (!page) return STATUS_INVALID_HANDLE;
    if (page->magic != fence_magic) {
        UnmapViewOfFile(page);
        return STATUS_INVALID_HANDLE;
    }
    for (D3DKMT_HANDLE slot = 1; slot < ARRAYSIZE(syncs); ++slot) {
        if (syncs[slot].page) continue;
        HANDLE copy{};
        if (!DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &copy, 0, FALSE,
                DUPLICATE_SAME_ACCESS)) break;
        syncs[slot] = {copy, page};
        id = slot;
        address = const_cast<LONG64 *>(&page->value);
        return STATUS_SUCCESS;
    }
    UnmapViewOfFile(page);
    return STATUS_NO_MEMORY;
}

static NTSTATUS APIENTRY create_sync(D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *create)
{
    if (create->Info.Type != D3DDDI_MONITORED_FENCE) return STATUS_INVALID_PARAMETER;
    const HANDLE handle = new_fence(create->Info.MonitoredFence.InitialFenceValue);
    if (!handle) return STATUS_NO_MEMORY;
    const auto result = open_fence(handle, create->hSyncObject,
        create->Info.MonitoredFence.FenceValueCPUVirtualAddress);
    CloseHandle(handle);
    return result;
}

static NTSTATUS APIENTRY open_sync(D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 *open)
{
    return open_fence(open->hNtHandle, open->hSyncObject,
        open->MonitoredFence.FenceValueCPUVirtualAddress);
}

static NTSTATUS APIENTRY destroy_sync(const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *arg)
{
    auto &sync = syncs[arg->hSyncObject];
    UnmapViewOfFile(sync.page);
    CloseHandle(sync.mapping);
    sync = {};
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY signal_sync(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *arg)
{
    if (arg->ObjectCount != 1) return STATUS_INVALID_PARAMETER;
    auto *page = syncs[arg->ObjectHandleArray[0]].page;
    if (!page) return STATUS_INVALID_HANDLE;
    InterlockedExchange64(&page->value, static_cast<LONG64>(arg->FenceValueArray[0]));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY share_sync(UINT count, const D3DKMT_HANDLE *objects,
    OBJECT_ATTRIBUTES *, DWORD, HANDLE *out)
{
    if (count != 1) return STATUS_INVALID_PARAMETER;
    return DuplicateHandle(GetCurrentProcess(), syncs[objects[0]].mapping, GetCurrentProcess(),
        out, 0, FALSE, DUPLICATE_SAME_ACCESS) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
}

extern const osvgpu_win32_texture_calls fixture_win32_texture_calls{
    interop_fixture::query_texture, interop_fixture::open_texture, nullptr, nullptr, nullptr,
    [](D3DKMT_HANDLE, D3DKMT_HANDLE) -> NTSTATUS { return STATUS_SUCCESS; },
    [](D3DKMT_EVICT *) -> NTSTATUS { return STATUS_SUCCESS; }
};
extern const osvgpu_win32_fence_calls fixture_win32_fence_calls{
    interop_fixture::create_sync, interop_fixture::destroy_sync, interop_fixture::open_sync,
    interop_fixture::signal_sync, interop_fixture::share_sync, nullptr
};

VkResult fixture_create_d3d11_shared_texture(LUID, VkExtent3D extent,
    const VkExportMemoryWin32HandleInfoKHR *, HANDLE &handle)
{
    if (extent.width != width || extent.height != height) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    handle = interop_fixture::create_texture();
    return handle ? VK_SUCCESS : VK_ERROR_OUT_OF_HOST_MEMORY;
}

namespace osvgpu_fake_kmt {
static NTSTATUS APIENTRY present_render(D3DKMT_RENDER *args)
{
    using namespace interop_fixture;
    uint32_t operation = 0;
    if (args->CommandLength >= 16) std::memcpy(&operation, command_buffer + 12, 4);
    if (operation != OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW) return render(args);
    osvgpu_wddm_spirv_sampled_draw packet{};
    if (args->CommandLength != sizeof(packet) || args->AllocationCount != 5)
        return STATUS_INVALID_PARAMETER;
    std::memcpy(&packet, command_buffer, sizeof(packet));
    osvgpu_draw_allocation refs[5]{};
    uint64_t writes = 0;
    for (unsigned i = 0; i < ARRAYSIZE(refs); ++i) {
        const auto handle = allocation_list[i].hAllocation;
        if (!handle || handle >= max_allocations || !allocations[handle].backing)
            return STATUS_INVALID_HANDLE;
        const auto &allocation = allocations[handle];
        refs[i] = {0x100000000ull + (uint64_t{handle} << 24), allocation.bytes,
            allocation.flags, allocation.width, allocation.height, allocation.pitch, allocation.format};
        writes |= uint64_t{allocation_list[i].WriteOperation} << i;
    }
    const auto texture = allocation_list[4].hAllocation;
    const auto target = allocation_list[0].hAllocation;
    if (!texture_views[texture] || !texture_views[target] || texture == target ||
        packet.sampled.textures[0].allocation != 4 ||
        packet.draw.draw.draw.work.pass.draw.state.vertex_count != 6)
        return STATUS_INVALID_PARAMETER;

    uint32_t push[4096]{};
    size_t words{};
    osvgpu_texture_pools pools{};
    if (osvgpu_encode_c997_spirv_sampled_submission(&packet, sizeof(packet), refs, ARRAYSIZE(refs),
            writes, 0x200000000ull, &pools, push, ARRAYSIZE(push), &words) || !words)
        return STATUS_INVALID_PARAMETER;
    // The pinned quad samples the two bands without changing their values.
    // Model its pixels after the real packet encoder accepts all bindings.
    for (unsigned y = 0; y < height; ++y)
        std::memcpy(allocations[target].backing + y * pitch,
            allocations[texture].backing + y * pitch, width * sizeof(uint32_t));
    ++sample_draws;
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = ARRAYSIZE(allocation_list);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY present_lock(D3DKMT_LOCK *args) { return lock(args); }
static NTSTATUS APIENTRY present_unlock(const D3DKMT_UNLOCK *args) { return unlock(args); }
}

class ForeignInterop {
    unsigned char *texture{};
    interop_fixture::FencePage *input{}, *output{};
public:
    ~ForeignInterop()
    {
        if (texture) UnmapViewOfFile(texture);
        if (input) UnmapViewOfFile(input);
        if (output) UnmapViewOfFile(output);
    }
    void open(LUID) {}
    HANDLE make_input()
    {
        const HANDLE handle = interop_fixture::create_texture();
        auto *base = static_cast<unsigned char *>(MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, 0));
        require(base, "map modeled D3D11 input");
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                reinterpret_cast<uint32_t *>(base + 4096 + y * interop_fixture::pitch)[x] = interop_pixel(x);
        UnmapViewOfFile(base);
        return handle;
    }
    HANDLE make_input_fence()
    {
        const HANDLE handle = interop_fixture::new_fence(0);
        input = static_cast<interop_fixture::FencePage *>(MapViewOfFile(handle, FILE_MAP_ALL_ACCESS, 0, 0, 0));
        require(input, "map modeled D3D11 input fence");
        return handle;
    }
    void open_output(HANDLE image, HANDLE fence)
    {
        texture = static_cast<unsigned char *>(MapViewOfFile(image, FILE_MAP_READ, 0, 0, 0));
        output = static_cast<interop_fixture::FencePage *>(MapViewOfFile(fence, FILE_MAP_READ, 0, 0, 0));
        require(texture && output && output->magic == interop_fixture::fence_magic, "open modeled D3D11 exports");
    }
    void signal_input(uint64_t value)
    {
        InterlockedExchange64(&input->value, static_cast<LONG64>(value));
    }
    void verify_output(uint64_t value)
    {
        require(output->value == static_cast<LONG64>(value), "modeled D3D11 sees Vulkan fence signal");
        require(interop_fixture::sample_draws == 1, "one encoded sampled draw");
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                require(reinterpret_cast<const uint32_t *>(texture + 4096 + y * interop_fixture::pitch)[x] ==
                    interop_pixel(x), "modeled D3D11 output pattern mismatch");
    }
};

extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);

static bool fixture_adapter_identity(void *, LUID, unsigned char *device, unsigned char *driver)
{
    device[0] = 4;
    driver[0] = 5;
    return true;
}

static VkResult vkCreateInstance(const VkInstanceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkInstance *out)
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(vk_icdGetInstanceProcAddr(nullptr,
        "vkCreateInstance"));
    const auto result = create(info, allocator, out);
    if (result != VK_SUCCESS) return result;
    using namespace osvgpu_fake_kmt;
    graphics_capable = depth_capable = graphics_uniform_capable = true;
    readable_locks = true;
    extra_adapter_bits = OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
        OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE | OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED;
    destroy_shared_resource = interop_fixture::close_texture;
    static const osvgpu_vulkan_discovery_backend backend{nullptr, adapter_at, probe,
        fixture_adapter_identity};
    osvgpu_vulkan_set_discovery_backend(*out, &backend);
#define CUBE_ENTRY(name) name = reinterpret_cast<PFN_##name>(vk_icdGetInstanceProcAddr(*out, #name));
#include "vk653/cube_dispatch.inc"
    CUBE_ENTRY(vkGetDeviceProcAddr)
    CUBE_ENTRY(vkCreateSemaphore)
#undef CUBE_ENTRY
    return result;
}
