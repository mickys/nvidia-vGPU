// SPDX-License-Identifier: MIT
//
// vkCmdCopyQueryPoolResults, vkCmdWriteBufferMarkerAMD,
// vkSetDeviceMemoryPriorityEXT (VK_EXT_memory_priority and
// VK_EXT_pageable_device_local_memory) and
// vkGetPhysicalDeviceExternalImageFormatPropertiesNV.
//
//   test_vulkan_query_marker_priority.exe <vulkan-1.dll> <icd.dll>
//       <transfer-only|graphics|compute|both> [--icd-direct|--installed]
//   test_vulkan_query_marker_priority_fixture.exe
//       <transfer-only|graphics|compute|both> [--released]
//
// The native form gives the loader the ICD with
// VK_LUNARG_direct_driver_loading in exclusive mode. --icd-direct takes every
// command from the ICD's own entry points: the loader refuses unlisted
// extensions itself and can answer the NV query for a driver that lacks it, so
// only that path shows what the ICD does. "graphics" needs an adapter whose
// miniport was built with the internal SPIR-V submit and buffer copy switches.
// On the stock released miniport use "transfer-only": every GPU copy here
// starts at offset zero and has a shape that miniport can run.
//
// The buffer contents are the evidence: GPU copies run before and after each
// command in the same submission, and a second buffer reads the result back
// through the GPU. Priorities are read back from the Windows video memory
// manager through the ICD's diagnostic export.
//
// Every call in the native form is valid usage. The fixture links the ICD with
// a fake KMT and adds a section with INVALID usage that shows how the driver
// defends itself; no command is claimed from that section.
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_WDDM_FIXTURE
#define _WIN32_WINNT 0x0A00
#include "vulkan_image_fake_kmt.hpp"
#else
#define VK_NO_PROTOTYPES
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <string>
#include <vector>

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(
    VkInstance, const char *);
extern "C" void osvgpu_vulkan_fixture_set_priority_calls(
    decltype(&D3DKMTSetAllocationPriority), decltype(&D3DKMTGetAllocationPriority));
extern "C" VkResult WINAPI osvgpu_vulkan_query_memory_priority(
    VkDevice, VkDeviceMemory, uint32_t *, uint32_t *);
#endif

namespace {

struct Tally { unsigned checks = 0, failed = 0; };
std::map<std::string, Tally> tallies;
unsigned total_failures = 0;

__attribute__((format(printf, 1, 2))) void say(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    std::vprintf(format, arguments);
    va_end(arguments);
    std::fflush(stdout);
}

bool check(const char *command, bool ok, const char *what, int line)
{
    Tally &t = tallies[command];
    ++t.checks;
    if (!ok) {
        ++t.failed;
        if (t.failed <= 12) say("FAIL command=%s line=%d: %s\n", command, line, what);
        ++total_failures;
    }
    return ok;
}
#define CHECK(command, condition) check(command, !!(condition), #condition, __LINE__)
#define NEED(command, condition) \
    do { if (!CHECK(command, condition)) finish(); } while (0)

[[noreturn]] void finish()
{
    for (const auto &item : tallies)
        say("command=%s checks=%u failed=%u result=%s\n", item.first.c_str(),
            item.second.checks, item.second.failed, item.second.failed ? "FAIL" : "pass");
    say("summary commands=%u failures=%u result=%s\n",
        static_cast<unsigned>(tallies.size()), total_failures,
        total_failures ? "FAIL" : "pass");
    // Skip DLL unload: a failed run can leave driver objects live.
    TerminateProcess(GetCurrentProcess(), total_failures ? 1u : 0u);
    std::abort();
}

void section(const char *name) { say("section=%s\n", name); }

constexpr const char *copy_name = "vkCmdCopyQueryPoolResults";
// Host reads, which is where results of unavailable queries are checked.
constexpr const char *get_name = "vkGetQueryPoolResults";
constexpr const char *marker_name = "vkCmdWriteBufferMarkerAMD";
constexpr const char *priority_name = "vkSetDeviceMemoryPriorityEXT";
constexpr const char *nv_name = "vkGetPhysicalDeviceExternalImageFormatPropertiesNV";

// WDDM allocation priorities (D3DDDI_ALLOCATIONPRIORITY_*).
constexpr uint32_t wddm_minimum = 0x28000000u, wddm_low = 0x50000000u,
    wddm_normal = 0x78000000u, wddm_high = 0xa0000000u, wddm_maximum = 0xc8000000u;

// The queue combinations a miniport can report; both has graphics and compute.
enum class Profile { transfer_only, graphics, compute, both };
Profile profile = Profile::transfer_only;
bool graphics() { return profile == Profile::graphics || profile == Profile::both; }
bool compute() { return profile == Profile::compute || profile == Profile::both; }

PFN_vkGetInstanceProcAddr app_gipa, icd_gipa;
PFN_vkVoidFunction (VKAPI_CALL *icd_physical_proc)(VkInstance, const char *);
bool through_loader = false;
// --installed: the loader finds the installed driver itself. <icd.dll> names
// the file it must have loaded.
bool installed_icd = false;
typedef VkResult (WINAPI *PFN_query_priority)(VkDevice, VkDeviceMemory, uint32_t *, uint32_t *);
PFN_query_priority query_priority;

template <class T> T cast(PFN_vkVoidFunction raw)
{
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

using Names = std::vector<const char *>;

// A structure no registry defines, standing for one that an enabled layer adds
// to a create info for its own use. A driver skips what it does not know.
struct LayerPrivate {
    VkStructureType sType;
    const void *pNext;
    uint64_t payload;
};
constexpr VkStructureType layer_private_stype = static_cast<VkStructureType>(0x7ffff001);

// Hands a freed block to the next request of the same size, so an object made
// after a destroy gets the same address and with it the same handle value.
struct Recycler {
    std::map<size_t, std::vector<void *>> cache;
    std::map<void *, size_t> sizes;
    VkAllocationCallbacks callbacks{};
    Recycler()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Recycler *>(user);
        auto &list = self->cache[size];
        void *out = nullptr;
        if (!list.empty()) {
            out = list.back();
            list.pop_back();
        } else {
            out = _aligned_malloc(size, 64);
        }
        if (out) self->sizes[out] = size;
        return out;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t,
        VkSystemAllocationScope) { return nullptr; }
    static void VKAPI_CALL release(void *user, void *pointer)
    {
        if (!pointer) return;
        auto *self = static_cast<Recycler *>(user);
        self->cache[self->sizes[pointer]].push_back(pointer);
    }
};

struct Instance {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    template <class T> T get(const char *name) const { return cast<T>(gipa(handle, name)); }
};

#define IGET(instance, name) auto name = (instance).get<PFN_vk##name>("vk" #name)

Instance open_instance(const Names &requested)
{
    Instance out;
    out.gipa = through_loader ? app_gipa : icd_gipa;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
        reinterpret_cast<void *>(icd_gipa));
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    Names extensions = requested;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    if (through_loader && !installed_icd) {
        extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        info.pNext = &list;
    }
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const VkResult result = cast<PFN_vkCreateInstance>(
        out.gipa(VK_NULL_HANDLE, "vkCreateInstance"))(&info, nullptr, &out.handle);
    if (result != VK_SUCCESS) say("vkCreateInstance returned %d\n", result);
    NEED("setup", result == VK_SUCCESS && out.handle);
#ifdef OSVGPU_WDDM_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr,
        osvgpu_fake_kmt::adapter_at, osvgpu_fake_kmt::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out.handle, &backend);
#endif
    IGET(out, EnumeratePhysicalDevices);
    uint32_t count = 1;
    NEED("setup", EnumeratePhysicalDevices &&
        EnumeratePhysicalDevices(out.handle, &count, &out.physical) == VK_SUCCESS &&
        count == 1 && out.physical);
    return out;
}

void close_instance(Instance &instance)
{
    IGET(instance, DestroyInstance);
    DestroyInstance(instance.handle, nullptr);
    instance.handle = VK_NULL_HANDLE;
}

VkResult try_create_device(const Instance &instance, const Names &extensions,
    const void *chain, VkDevice *out)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    IGET(instance, CreateDevice);
    return CreateDevice(instance.physical, &info, nullptr, out);
}

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(QueueWaitIdle) X(CreateFence) \
    X(DestroyFence) X(ResetFences) X(WaitForFences) X(CreateCommandPool) \
    X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(ResetCommandBuffer) X(CmdExecuteCommands) X(CmdCopyBuffer) \
    X(CmdPipelineBarrier) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CmdCopyQueryPoolResults)
#define GRAPHICS_FUNCTIONS(X) \
    X(CreateQueryPool) X(DestroyQueryPool) X(GetQueryPoolResults) X(CmdResetQueryPool) \
    X(CmdBeginQuery) X(CmdEndQuery) X(CreateImageView) X(DestroyImageView) \
    X(CreateRenderPass) X(DestroyRenderPass) X(CreateFramebuffer) X(DestroyFramebuffer) \
    X(CmdBeginRenderPass) X(CmdEndRenderPass)

// Executed resource gates, over the whole run.
unsigned gated_binds, gated_images;
size_t peak_allocations;

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    // What the allocation, bind and image gates below read.
    uint32_t max_allocations = 0;
    struct Allocation { VkDeviceSize size; uint32_t type; };
    std::map<VkDeviceMemory, Allocation> allocations; // live
    VkPhysicalDeviceMemoryProperties memory{};
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    PFN_vkGetPhysicalDeviceImageFormatProperties image_format = nullptr;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr proc = nullptr;
#define MEMBER(name) PFN_vk##name name = nullptr;
    DEVICE_FUNCTIONS(MEMBER)
    GRAPHICS_FUNCTIONS(MEMBER)
#undef MEMBER
    PFN_vkCmdWriteBufferMarkerAMD CmdWriteBufferMarkerAMD = nullptr;
    PFN_vkSetDeviceMemoryPriorityEXT SetDeviceMemoryPriorityEXT = nullptr;

    VkCommandBuffer allocate(VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
    {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = level;
        info.commandBufferCount = 1;
        VkCommandBuffer out = VK_NULL_HANDLE;
        NEED("setup", AllocateCommandBuffers(handle, &info, &out) == VK_SUCCESS && out);
        return out;
    }
    void begin(VkCommandBuffer buffer)
    {
        VkCommandBufferInheritanceInfo inheritance{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.pInheritanceInfo = &inheritance;
        NEED("setup", BeginCommandBuffer(buffer, &info) == VK_SUCCESS);
    }
    VkCommandBuffer record(const std::function<void(VkCommandBuffer)> &body,
        const char *command, VkCommandBuffer reuse = VK_NULL_HANDLE)
    {
        VkCommandBuffer buffer = reuse ? reuse : allocate();
        if (reuse) NEED("setup", ResetCommandBuffer(buffer, 0) == VK_SUCCESS);
        begin(buffer);
        body(buffer);
        NEED(command, EndCommandBuffer(buffer) == VK_SUCCESS);
        return buffer;
    }
    VkResult try_submit(const std::vector<VkCommandBuffer> &buffers)
    {
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = static_cast<uint32_t>(buffers.size());
        info.pCommandBuffers = buffers.data();
        return QueueSubmit(queue, 1, &info, fence);
    }
    void wait(const char *command)
    {
        NEED(command, WaitForFences(handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
        NEED("setup", ResetFences(handle, 1, &fence) == VK_SUCCESS);
    }
    // Submits, waits for the fence and rearms it.
    void submit(const std::vector<VkCommandBuffer> &buffers, const char *command)
    {
        NEED(command, try_submit(buffers) == VK_SUCCESS);
        wait(command);
    }
    VkCommandBuffer scratch = VK_NULL_HANDLE;
    // Records into one reused command buffer, so thousands of cases fit.
    void run(const std::function<void(VkCommandBuffer)> &body, const char *command)
    {
        if (!scratch) scratch = allocate();
        record(body, command, scratch);
        submit({scratch}, command);
    }
    void barrier(VkCommandBuffer cb)
    {
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        memory.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
        CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
    }
    void host_barrier(VkCommandBuffer cb)
    {
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        memory.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        CmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
    }
    void copy(VkCommandBuffer cb, VkBuffer from, VkBuffer to, VkDeviceSize bytes)
    {
        const VkBufferCopy region{0, 0, bytes};
        CmdCopyBuffer(cb, from, to, 1, &region);
    }
};

Device open_device(const Instance &instance, const Names &extensions,
    const void *chain = nullptr)
{
    Device device;
    const VkResult created = try_create_device(instance, extensions, chain, &device.handle);
    if (created != VK_SUCCESS) say("vkCreateDevice returned %d\n", created);
    NEED("setup", created == VK_SUCCESS && device.handle);
    IGET(instance, GetDeviceProcAddr);
    device.proc = GetDeviceProcAddr;
    IGET(instance, GetPhysicalDeviceProperties);
    IGET(instance, GetPhysicalDeviceMemoryProperties);
    IGET(instance, GetPhysicalDeviceImageFormatProperties);
    NEED("setup", GetPhysicalDeviceProperties && GetPhysicalDeviceMemoryProperties &&
        GetPhysicalDeviceImageFormatProperties);
    VkPhysicalDeviceProperties properties{};
    GetPhysicalDeviceProperties(instance.physical, &properties);
    device.max_allocations = properties.limits.maxMemoryAllocationCount;
    GetPhysicalDeviceMemoryProperties(instance.physical, &device.memory);
    device.physical = instance.physical;
    device.image_format = GetPhysicalDeviceImageFormatProperties;
#define LOAD(name) device.name = cast<PFN_vk##name>(GetDeviceProcAddr(device.handle, "vk" #name)); \
    NEED("vk" #name, device.name);
    DEVICE_FUNCTIONS(LOAD)
    if (graphics()) { GRAPHICS_FUNCTIONS(LOAD) }
#undef LOAD
    device.CmdWriteBufferMarkerAMD = cast<PFN_vkCmdWriteBufferMarkerAMD>(
        GetDeviceProcAddr(device.handle, marker_name));
    device.SetDeviceMemoryPriorityEXT = cast<PFN_vkSetDeviceMemoryPriorityEXT>(
        GetDeviceProcAddr(device.handle, priority_name));
    device.GetDeviceQueue(device.handle, 0, 0, &device.queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    NEED("setup", device.CreateCommandPool(device.handle, &pool_info, nullptr,
        &device.pool) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NEED("setup", device.CreateFence(device.handle, &fence_info, nullptr,
        &device.fence) == VK_SUCCESS);
    return device;
}

void close_device(Device &device)
{
    CHECK("setup", device.QueueWaitIdle(device.queue) == VK_SUCCESS);
    device.DestroyFence(device.handle, device.fence, nullptr);
    device.DestroyCommandPool(device.handle, device.pool, nullptr);
    device.DestroyDevice(device.handle, nullptr);
    device.handle = VK_NULL_HANDLE;
}

// The first memory type that "bits" (memoryTypeBits of what will be bound)
// allows and that is host-visible and host-coherent: the runner maps its memory
// and writes and reads it without flushes or invalidations.
uint32_t memory_type(const Device &device, uint32_t bits)
{
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    while (type < device.memory.memoryTypeCount && (!(bits & (1u << type)) ||
        (device.memory.memoryTypes[type].propertyFlags & wanted) != wanted))
        ++type;
    NEED("setup", type < device.memory.memoryTypeCount);
    NEED("setup", (bits & (1u << type)) &&
        (device.memory.memoryTypes[type].propertyFlags & wanted) == wanted);
    return type;
}

VkDeviceMemory allocate_memory(Device &device, VkDeviceSize size, uint32_t type_bits,
    const void *chain = nullptr)
{
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, chain};
    info.allocationSize = size;
    info.memoryTypeIndex = memory_type(device, type_bits);
    VkDeviceMemory out = VK_NULL_HANDLE;
    NEED("setup", device.allocations.size() < device.max_allocations);
    NEED("setup", device.AllocateMemory(device.handle, &info, nullptr, &out) ==
        VK_SUCCESS && out);
    device.allocations[out] = {size, info.memoryTypeIndex};
    peak_allocations = std::max(peak_allocations, device.allocations.size());
    return out;
}

void free_memory(Device &device, VkDeviceMemory memory)
{
    device.FreeMemory(device.handle, memory, nullptr);
    device.allocations.erase(memory);
}

// What a bind relies on: the requirements allow the allocation's memory type,
// the offset is aligned and the required size fits in the allocation.
void need_bindable(Device &device, const VkMemoryRequirements &requirements,
    VkDeviceMemory memory, VkDeviceSize offset)
{
    const auto found = device.allocations.find(memory);
    NEED("setup", found != device.allocations.end());
    NEED("setup", (requirements.memoryTypeBits & (1u << found->second.type)) &&
        requirements.alignment && offset % requirements.alignment == 0 &&
        offset <= found->second.size &&
        requirements.size <= found->second.size - offset);
    ++gated_binds;
}

uint32_t buffer_type_bits(Device &device, VkBuffer buffer)
{
    VkMemoryRequirements requirements{};
    device.GetBufferMemoryRequirements(device.handle, buffer, &requirements);
    return requirements.memoryTypeBits;
}

void bind_buffer(Device &device, VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
    VkMemoryRequirements requirements{};
    device.GetBufferMemoryRequirements(device.handle, buffer, &requirements);
    need_bindable(device, requirements, memory, offset);
    NEED("setup", device.BindBufferMemory(device.handle, buffer, memory, offset) ==
        VK_SUCCESS);
}

void bind_image(Device &device, VkImage image, VkDeviceMemory memory, VkDeviceSize offset)
{
    VkMemoryRequirements requirements{};
    device.GetImageMemoryRequirements(device.handle, image, &requirements);
    need_bindable(device, requirements, memory, offset);
    NEED("setup", device.BindImageMemory(device.handle, image, memory, offset) ==
        VK_SUCCESS);
}

// The format properties of the exact tuple, before the image is created, and the
// resource size after.
VkImage make_image(Device &device, const VkImageCreateInfo &info)
{
    VkImageFormatProperties properties{};
    NEED("setup", device.image_format(device.physical, info.format, info.imageType,
        info.tiling, info.usage, info.flags, &properties) == VK_SUCCESS);
    NEED("setup", info.extent.width <= properties.maxExtent.width &&
        info.extent.height <= properties.maxExtent.height &&
        info.extent.depth <= properties.maxExtent.depth &&
        info.mipLevels <= properties.maxMipLevels &&
        info.arrayLayers <= properties.maxArrayLayers &&
        (properties.sampleCounts & info.samples));
    VkImage out = VK_NULL_HANDLE;
    NEED("setup", device.CreateImage(device.handle, &info, nullptr, &out) == VK_SUCCESS &&
        out);
    VkMemoryRequirements requirements{};
    device.GetImageMemoryRequirements(device.handle, out, &requirements);
    NEED("setup", requirements.size <= properties.maxResourceSize);
    ++gated_images;
    return out;
}

VkBuffer make_buffer(Device &device, VkDeviceSize size, VkBufferUsageFlags usage,
    const VkAllocationCallbacks *allocator = nullptr)
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    VkBuffer out = VK_NULL_HANDLE;
    NEED("setup", device.CreateBuffer(device.handle, &info, allocator, &out) ==
        VK_SUCCESS && out);
    return out;
}

// A buffer bound at "offset" of its own mapped memory, with guard bytes around
// it: "whole" is the mapping of the memory, "data" the buffer's first byte.
struct HostBuffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *data = nullptr, *whole = nullptr;
    VkDeviceSize size = 0, memory_size = 0, offset = 0;
};

constexpr unsigned char guard_byte = 0x3c;

HostBuffer host_buffer(Device &device, VkDeviceSize size, VkBufferUsageFlags usage,
    VkDeviceSize offset = 0)
{
    HostBuffer out;
    out.size = size;
    out.offset = offset;
    out.handle = make_buffer(device, size, usage);
    VkMemoryRequirements requirements{};
    device.GetBufferMemoryRequirements(device.handle, out.handle, &requirements);
    out.memory_size = offset + requirements.size + 4096;
    out.memory = allocate_memory(device, out.memory_size, requirements.memoryTypeBits);
    void *mapped = nullptr;
    NEED("setup", device.MapMemory(device.handle, out.memory, 0, VK_WHOLE_SIZE, 0,
        &mapped) == VK_SUCCESS);
    out.whole = static_cast<unsigned char *>(mapped);
    std::memset(out.whole, guard_byte, out.memory_size);
    bind_buffer(device, out.handle, out.memory, offset);
    out.data = out.whole + offset;
    return out;
}

bool guards_intact(const HostBuffer &buffer)
{
    for (VkDeviceSize i = 0; i < buffer.memory_size; ++i)
        if ((i < buffer.offset || i >= buffer.offset + buffer.size) &&
            buffer.whole[i] != guard_byte) return false;
    return true;
}

void destroy_buffer(Device &device, HostBuffer &buffer)
{
    device.UnmapMemory(device.handle, buffer.memory);
    device.DestroyBuffer(device.handle, buffer.handle, nullptr);
    free_memory(device, buffer.memory);
}

using Bytes = std::vector<unsigned char>;
Bytes pattern(size_t size, unsigned seed)
{
    Bytes out(size);
    for (size_t i = 0; i < size; ++i)
        out[i] = static_cast<unsigned char>(i * 7 + seed + (i >> 8) * 3);
    return out;
}
void put(HostBuffer &buffer, const Bytes &bytes)
{ std::memcpy(buffer.data, bytes.data(), bytes.size()); }
void fill(HostBuffer &buffer, unsigned char value)
{ std::memset(buffer.data, value, buffer.size); }
bool equals(const HostBuffer &buffer, const Bytes &bytes)
{ return !std::memcmp(buffer.data, bytes.data(), bytes.size()); }
void word(Bytes &bytes, size_t offset, uint32_t value)
{ std::memcpy(bytes.data() + offset, &value, 4); }

constexpr VkBufferUsageFlags both = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
    VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr VkDeviceSize page = 4096;

// ---------------------------------------------------------------- premise ---

bool listed(const std::vector<VkExtensionProperties> &list, const char *name,
    uint32_t version = 0)
{
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name))
            return !version || item.specVersion == version;
    return false;
}

void premise_checks()
{
    section("premise");
    Instance instance = open_instance({VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
    IGET(instance, GetPhysicalDeviceProperties);
    IGET(instance, GetPhysicalDeviceQueueFamilyProperties);
    IGET(instance, EnumerateDeviceExtensionProperties);
    IGET(instance, GetPhysicalDeviceFeatures2KHR);
    VkPhysicalDeviceProperties properties{};
    GetPhysicalDeviceProperties(instance.physical, &properties);
    uint32_t families = 4;
    VkQueueFamilyProperties family[4] = {};
    GetPhysicalDeviceQueueFamilyProperties(instance.physical, &families, family);
    say("device=\"%s\" api=%u.%u queue-families=%u family0-flags=0x%x\n",
        properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), families, family[0].queueFlags);
    const VkQueueFlags wanted = VK_QUEUE_TRANSFER_BIT |
        (graphics() ? VK_QUEUE_GRAPHICS_BIT : 0) |
        (compute() ? VK_QUEUE_COMPUTE_BIT : 0);
    NEED("setup", properties.apiVersion == VK_API_VERSION_1_0 && families == 1 &&
        family[0].queueFlags == wanted);

    uint32_t count = 0;
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr,
        &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr,
        &count, list.data()) == VK_SUCCESS);
    CHECK(priority_name, listed(list, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME, 1) &&
        listed(list, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME, 1));
    CHECK(marker_name, listed(list, VK_AMD_BUFFER_MARKER_EXTENSION_NAME, 1));
    // VK_KHR_synchronization2 is offered with graphics.
    CHECK(marker_name, listed(list, "VK_KHR_synchronization2") == graphics());

    // The features, in a chain with a structure the driver does not know.
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    LayerPrivate unknown{layer_private_stype, &pageable, 77};
    VkPhysicalDeviceMemoryPriorityFeaturesEXT priority{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, &unknown};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        &priority};
    NEED(priority_name, GetPhysicalDeviceFeatures2KHR);
    GetPhysicalDeviceFeatures2KHR(instance.physical, &features);
    CHECK(priority_name, priority.memoryPriority == VK_TRUE &&
        pageable.pageableDeviceLocalMemory == VK_TRUE && unknown.payload == 77 &&
        unknown.pNext == &pageable && priority.pNext == &unknown);
    close_instance(instance);
}

// ------------------------------------------------ the instance dependency ---

// The full list, after checking that a count query, and every shorter
// capacity, agree with it.
std::vector<std::string> extension_names(const Instance &instance)
{
    IGET(instance, EnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        list.data()) == VK_SUCCESS);
    CHECK(priority_name, count == list.size());
    std::vector<std::string> names;
    for (const auto &item : list) names.emplace_back(item.extensionName);
    for (uint32_t capacity = 0; capacity < count; ++capacity) {
        std::vector<VkExtensionProperties> part(count);
        uint32_t written = capacity;
        CHECK(priority_name, EnumerateDeviceExtensionProperties(instance.physical, nullptr,
            &written, part.data()) == VK_INCOMPLETE && written == capacity);
        for (uint32_t i = 0; i < written && i < capacity; ++i)
            CHECK(priority_name, names[i] == part[i].extensionName);
    }
    return names;
}

// VK_EXT_memory_priority and VK_EXT_pageable_device_local_memory depend on
// VK_KHR_get_physical_device_properties2 on this 1.0 device; VK_AMD_buffer_marker
// depends on no instance extension.
void instance_dependency_checks()
{
    section("instance-dependency");
    Instance with = open_instance({VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
    Instance without = open_instance({});
    const std::vector<std::string> full = extension_names(with);
    const std::vector<std::string> bare = extension_names(without);
    const auto has = [](const std::vector<std::string> &names, const char *name) {
        for (const auto &item : names)
            if (item == name) return true;
        return false;
    };
    for (const char *dependent : {VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME,
             VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME}) {
        say("%s listed with the dependency=%d without=%d\n", dependent,
            has(full, dependent), has(bare, dependent));
        CHECK(priority_name, has(full, dependent));
        CHECK(priority_name, !has(bare, dependent));
    }
    CHECK(marker_name, has(full, VK_AMD_BUFFER_MARKER_EXTENSION_NAME) &&
        has(bare, VK_AMD_BUFFER_MARKER_EXTENSION_NAME));
    // What the instance without the dependency sees is part of the full list, in
    // the same order.
    size_t at = 0;
    for (const auto &name : bare) {
        while (at < full.size() && full[at] != name) ++at;
        CHECK(priority_name, at < full.size());
        ++at;
    }
    // The loader answers instance lookups of device commands itself.
    if (!through_loader) {
        CHECK(priority_name, with.gipa(with.handle, priority_name));
        CHECK(priority_name, !without.gipa(without.handle, priority_name));
        CHECK(marker_name, without.gipa(without.handle, marker_name));
    }
    close_instance(without);
    close_instance(with);
}

// ------------------------------------------- command lookup and extensions ---

void lookup_checks(const Instance &instance)
{
    section("lookup");
    struct Case { Names extensions; bool marker, priority; };
    const Case cases[] = {
        {{}, false, false},
        {{VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME}, false, false},
        {{VK_AMD_BUFFER_MARKER_EXTENSION_NAME}, true, false},
        {{VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME,
          VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME}, false, true},
        {{VK_AMD_BUFFER_MARKER_EXTENSION_NAME, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME,
          VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME}, true, true},
    };
    for (const auto &item : cases) {
        Device device = open_device(instance, item.extensions);
        const auto resolves = [&](const char *name) {
            return device.proc(device.handle, name) != nullptr;
        };
        CHECK(marker_name, resolves(marker_name) == item.marker);
        CHECK(priority_name, resolves(priority_name) == item.priority);
        // Needs synchronization2 or Vulkan 1.3 as well.
        CHECK(marker_name, !resolves("vkCmdWriteBufferMarker2AMD"));
        // Core 1.0: every device has it, whatever its queue can do.
        CHECK(copy_name, resolves(copy_name));
        // A physical-device command is not a device command.
        CHECK(nv_name, !resolves(nv_name));
        close_device(device);
    }
}

// ------------------------------------- VK_NV_external_memory_capabilities ---

void nv_checks()
{
    section("nv-external-image-format");
    if (!through_loader) {
        // Without the extension the ICD does not hand the command out. (The
        // loader wraps instances, so only its own answer is visible there.)
        Instance without = open_instance({});
        CHECK(nv_name, !without.gipa(without.handle, nv_name) &&
            !icd_physical_proc(without.handle, nv_name));
        close_instance(without);
    }
    Instance instance = open_instance({VK_NV_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME});
    IGET(instance, GetPhysicalDeviceImageFormatProperties);
    const auto query = instance.get<PFN_vkGetPhysicalDeviceExternalImageFormatPropertiesNV>(nv_name);
    NEED(nv_name, query && GetPhysicalDeviceImageFormatProperties);
    if (!through_loader)
        CHECK(nv_name, icd_physical_proc(instance.handle, nv_name) ==
            instance.gipa(instance.handle, nv_name));
    {
        // The ICD's own list: the loader's global list describes the installed
        // drivers, not one given to it with direct driver loading.
        const auto enumerate = cast<PFN_vkEnumerateInstanceExtensionProperties>(
            icd_gipa(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
        uint32_t count = 0;
        NEED(nv_name, enumerate && enumerate(nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> list(count);
        NEED(nv_name, enumerate(nullptr, &count, list.data()) == VK_SUCCESS);
        CHECK(nv_name, listed(list, VK_NV_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME, 1));
    }
    const VkFormat formats[] = {VK_FORMAT_UNDEFINED, VK_FORMAT_R8_UNORM,
        VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_R32_SFLOAT,
        VK_FORMAT_D16_UNORM, VK_FORMAT_BC1_RGB_UNORM_BLOCK};
    const VkImageType types[] = {VK_IMAGE_TYPE_1D, VK_IMAGE_TYPE_2D, VK_IMAGE_TYPE_3D};
    const VkImageTiling tilings[] = {VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_TILING_LINEAR};
    const VkImageUsageFlags usages[] = {VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
        VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_USAGE_STORAGE_BIT,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    const VkImageCreateFlags create_flags[] = {0, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT};
    const VkExternalMemoryHandleTypeFlagsNV handles[] = {
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT_NV,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT_NV,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_IMAGE_BIT_NV,
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_IMAGE_KMT_BIT_NV};
    unsigned cases = 0, supported = 0, unsupported = 0, wrong = 0;
    for (VkFormat format : formats) {
        if (format == VK_FORMAT_UNDEFINED) continue; // not a valid format value here
        for (VkImageType type : types)
        for (VkImageTiling tiling : tilings)
        for (VkImageUsageFlags usage : usages)
        for (VkImageCreateFlags flags : create_flags) {
            VkImageFormatProperties base;
            std::memset(&base, 0x5a, sizeof(base));
            const VkResult expected = GetPhysicalDeviceImageFormatProperties(
                instance.physical, format, type, tiling, usage, flags, &base);
            VkExternalImageFormatPropertiesNV out;
            std::memset(&out, 0xa5, sizeof(out));
            const VkResult got = query(instance.physical, format, type, tiling, usage,
                flags, 0, &out);
            ++cases;
            bool ok = got == expected && !out.externalMemoryFeatures &&
                !out.exportFromImportedHandleTypes && !out.compatibleHandleTypes;
            if (expected == VK_SUCCESS) {
                ++supported;
                ok = ok && !std::memcmp(&base, &out.imageFormatProperties, sizeof(base)) &&
                    out.imageFormatProperties.maxExtent.width &&
                    out.imageFormatProperties.maxResourceSize;
            } else {
                ++unsupported;
            }
            // No handle type can be exported or imported.
            for (VkExternalMemoryHandleTypeFlagsNV handle : handles) {
                std::memset(&out, 0xa5, sizeof(out));
                ok = ok && query(instance.physical, format, type, tiling, usage, flags,
                    handle, &out) == VK_ERROR_FORMAT_NOT_SUPPORTED &&
                    !out.externalMemoryFeatures && !out.exportFromImportedHandleTypes &&
                    !out.compatibleHandleTypes;
            }
            if (!ok && wrong++ < 8)
                say("nv format=%d type=%d tiling=%d usage=0x%x flags=0x%x got=%d want=%d\n",
                    format, type, tiling, usage, flags, got, expected);
            CHECK(nv_name, ok);
        }
    }
    say("nv-external-image-format cases=%u supported=%u unsupported=%u mismatches=%u "
        "handle-types-per-case=%u\n", cases, supported, unsupported, wrong, 4u);
    CHECK(nv_name, supported && unsupported);
    close_instance(instance);
}

// -------------------------------------------------------- vkCmdWriteBufferMarkerAMD ---

void marker_checks(Device &device)
{
    section("buffer-marker");
    NEED(marker_name, device.CmdWriteBufferMarkerAMD);
    const auto mark = [&](VkCommandBuffer cb, const HostBuffer &to, VkDeviceSize offset,
        uint32_t value, VkPipelineStageFlagBits stage = VK_PIPELINE_STAGE_TRANSFER_BIT) {
        device.CmdWriteBufferMarkerAMD(cb, stage, to.handle, offset, value);
    };
    HostBuffer source = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    HostBuffer target = host_buffer(device, page, both, page);
    HostBuffer readback = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const Bytes original = pattern(page, 11);
    put(source, original);

    // After an earlier GPU write of the same bytes and before a later GPU read.
    const VkDeviceSize offsets[] = {0, 4, 60, 64, 124, 128, 132, 2048, 4092};
    Bytes expected = original;
    for (size_t i = 0; i < 9; ++i) word(expected, offsets[i], 0xc0de0100u + static_cast<uint32_t>(i));
    fill(target, 0xee);
    fill(readback, 0x11);
    VkCommandBuffer ordered = device.record([&](VkCommandBuffer cb) {
        device.copy(cb, source.handle, target.handle, page);
        device.barrier(cb);
        for (size_t i = 0; i < 9; ++i)
            mark(cb, target, offsets[i], 0xc0de0100u + static_cast<uint32_t>(i));
        device.barrier(cb);
        device.copy(cb, target.handle, readback.handle, page);
        device.host_barrier(cb);
    }, marker_name);
    // Recording writes nothing.
    CHECK(marker_name, equals(target, Bytes(page, 0xee)));
    for (int round = 0; round < 2; ++round) {
        fill(target, 0xee);
        fill(readback, 0x11);
        device.submit({ordered}, marker_name);
        CHECK(marker_name, equals(target, expected));
        CHECK(marker_name, equals(readback, expected));
        CHECK(marker_name, equals(source, original));
    }
    CHECK(marker_name, guards_intact(target));

    // Not postponed: a later GPU write replaces the marker.
    fill(target, 0xee);
    device.run([&](VkCommandBuffer cb) {
        mark(cb, target, 8, 0xdeadbeefu);
        device.barrier(cb);
        device.copy(cb, source.handle, target.handle, page);
        device.barrier(cb);
        device.copy(cb, target.handle, readback.handle, page);
        device.host_barrier(cb);
    }, marker_name);
    CHECK(marker_name, equals(target, original) && equals(readback, original));

    // Later markers win, and markers cross command buffers, batches and
    // secondary command buffers in submission order.
    fill(target, 0xee);
    fill(readback, 0x11);
    VkCommandBuffer secondary = device.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    device.record([&](VkCommandBuffer cb) {
        mark(cb, target, 16, 3);
        mark(cb, target, 20, 4);
    }, marker_name, secondary);
    VkCommandBuffer first = device.record([&](VkCommandBuffer cb) {
        device.copy(cb, source.handle, target.handle, page);
        device.barrier(cb);
        mark(cb, target, 12, 1);
        mark(cb, target, 16, 2);
        device.barrier(cb);
        device.CmdExecuteCommands(cb, 1, &secondary);
        device.barrier(cb);
        mark(cb, target, 20, 5);
    }, marker_name);
    VkCommandBuffer second = device.record([&](VkCommandBuffer cb) {
        device.barrier(cb);
        device.copy(cb, target.handle, readback.handle, page);
        device.barrier(cb); // the marker waits for the copy that reads the bytes
        mark(cb, target, 24, 6);
        device.host_barrier(cb);
    }, marker_name);
    {
        VkSubmitInfo batches[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO},
            {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
        batches[0].commandBufferCount = batches[1].commandBufferCount = 1;
        batches[0].pCommandBuffers = &first;
        batches[1].pCommandBuffers = &second;
        NEED(marker_name, device.QueueSubmit(device.queue, 2, batches, device.fence) ==
            VK_SUCCESS);
        device.wait(marker_name);
        Bytes seen = original;
        word(seen, 12, 1);
        word(seen, 16, 3);
        word(seen, 20, 5);
        CHECK(marker_name, equals(readback, seen));
        word(seen, 24, 6);
        CHECK(marker_name, equals(target, seen));
    }

    // Every pipeline stage a queue of this device has.
    std::vector<VkPipelineStageFlagBits> stages = {VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    if (graphics())
        for (VkPipelineStageFlagBits stage : {VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, VK_PIPELINE_STAGE_VERTEX_SHADER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT})
            stages.push_back(stage);
    if (compute()) {
        stages.push_back(VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT);
        stages.push_back(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }
    fill(target, 0xee);
    device.run([&](VkCommandBuffer cb) {
        for (size_t i = 0; i < stages.size(); ++i)
            mark(cb, target, 4 * i, 0x57a90000u + static_cast<uint32_t>(i), stages[i]);
        device.host_barrier(cb);
    }, marker_name);
    {
        Bytes seen(page, 0xee);
        for (size_t i = 0; i < stages.size(); ++i)
            word(seen, 4 * i, 0x57a90000u + static_cast<uint32_t>(i));
        CHECK(marker_name, equals(target, seen));
    }
    say("buffer-marker stages=%u\n", static_cast<unsigned>(stages.size()));

    // Every word of a buffer in one command buffer.
    fill(target, 0xee);
    device.run([&](VkCommandBuffer cb) {
        for (uint32_t i = 0; i < page / 4; ++i) mark(cb, target, 4 * i, i * 2654435761u);
        device.barrier(cb);
        device.copy(cb, target.handle, readback.handle, page);
        device.host_barrier(cb);
    }, marker_name);
    {
        Bytes seen(page);
        for (uint32_t i = 0; i < page / 4; ++i) word(seen, 4 * i, i * 2654435761u);
        CHECK(marker_name, equals(readback, seen) && guards_intact(target));
    }

    // A buffer whose size is not a multiple of four: the last whole word.
    HostBuffer odd = host_buffer(device, 10, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    fill(odd, 0x55);
    device.run([&](VkCommandBuffer cb) {
        mark(cb, odd, 4, 0x01020304u);
        device.host_barrier(cb);
    }, marker_name);
    {
        Bytes seen(10, 0x55);
        word(seen, 4, 0x01020304u);
        CHECK(marker_name, equals(odd, seen) && guards_intact(odd));
    }
    destroy_buffer(device, odd);

    // A marker right behind a long GPU copy to the same bytes. A CPU write that
    // did not wait for the GPU would be overwritten by the end of the copy.
    constexpr VkDeviceSize large = 8u * 1024u * 1024u;
    HostBuffer big_source = host_buffer(device, large, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    HostBuffer big_target = host_buffer(device, large, both);
    HostBuffer big_readback = host_buffer(device, large, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    Bytes big = pattern(large, 23);
    put(big_source, big);
    unsigned lost = 0;
    constexpr unsigned rounds = 8;
    VkCommandBuffer long_copy = device.record([&](VkCommandBuffer cb) {
        device.copy(cb, big_source.handle, big_target.handle, large);
        device.barrier(cb);
        mark(cb, big_target, large - 4, 0x600dc0deu);
        mark(cb, big_target, 0, 0x600dc0dfu);
        device.barrier(cb);
        device.copy(cb, big_target.handle, big_readback.handle, large);
        device.host_barrier(cb);
    }, marker_name);
    word(big, large - 4, 0x600dc0deu);
    word(big, 0, 0x600dc0dfu);
    for (unsigned round = 0; round < rounds; ++round) {
        fill(big_target, 0);
        fill(big_readback, 0);
        device.submit({long_copy}, marker_name);
        if (!equals(big_target, big) || !equals(big_readback, big)) ++lost;
    }
    CHECK(marker_name, lost == 0);
    say("buffer-marker long-copy rounds=%u bytes=%llu wrong=%u\n", rounds,
        static_cast<unsigned long long>(large), lost);
    destroy_buffer(device, big_source);
    destroy_buffer(device, big_target);
    destroy_buffer(device, big_readback);
    destroy_buffer(device, source);
    destroy_buffer(device, target);
    destroy_buffer(device, readback);
}

// ------------------------------------------------ render pass (graphics) ---

struct Pass {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    static constexpr uint32_t width = 32, height = 24;
};

Pass make_pass(Device &device)
{
    Pass out;
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8G8B8A8_UNORM;
    image.tiling = VK_IMAGE_TILING_LINEAR;
    image.extent = {Pass::width, Pass::height, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    out.image = make_image(device, image);
    VkMemoryRequirements requirements{};
    device.GetImageMemoryRequirements(device.handle, out.image, &requirements);
    out.memory = allocate_memory(device, requirements.size, requirements.memoryTypeBits);
    bind_image(device, out.image, out.memory, 0);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = out.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = image.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    NEED("setup", device.CreateImageView(device.handle, &view, nullptr, &out.view) == VK_SUCCESS);
    VkAttachmentDescription attachment{};
    attachment.format = image.format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    const VkSubpassDependency leave{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    pass.dependencyCount = 1;
    pass.pDependencies = &leave;
    NEED("setup", device.CreateRenderPass(device.handle, &pass, nullptr, &out.pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = out.pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &out.view;
    framebuffer.width = Pass::width;
    framebuffer.height = Pass::height;
    framebuffer.layers = 1;
    NEED("setup", device.CreateFramebuffer(device.handle, &framebuffer, nullptr,
        &out.framebuffer) == VK_SUCCESS);
    return out;
}

void begin_pass(Device &device, VkCommandBuffer cb, const Pass &pass)
{
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass.pass;
    begin.framebuffer = pass.framebuffer;
    begin.renderArea = {{0, 0}, {Pass::width, Pass::height}};
    VkClearValue clear{};
    clear.color.float32[0] = clear.color.float32[3] = 1;
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    device.CmdBeginRenderPass(cb, &begin, VK_SUBPASS_CONTENTS_INLINE);
}

void destroy_pass(Device &device, Pass &pass)
{
    device.DestroyFramebuffer(device.handle, pass.framebuffer, nullptr);
    device.DestroyRenderPass(device.handle, pass.pass, nullptr);
    device.DestroyImageView(device.handle, pass.view, nullptr);
    device.DestroyImage(device.handle, pass.image, nullptr);
    free_memory(device, pass.memory);
}

void marker_render_pass_checks(Device &device)
{
    section("buffer-marker-render-pass");
    Pass pass = make_pass(device);
    HostBuffer source = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    HostBuffer target = host_buffer(device, page, both);
    HostBuffer readback = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const Bytes original = pattern(page, 41);
    put(source, original);
    fill(target, 0xee);
    fill(readback, 0x11);
#ifdef OSVGPU_WDDM_FIXTURE
    // The fake KMT counts render packets and draws nothing.
    osvgpu_fake_kmt::accept_other_packets = true;
    const unsigned long packets = osvgpu_fake_kmt::other_packets;
#endif
    device.run([&](VkCommandBuffer cb) {
        device.copy(cb, source.handle, target.handle, page);
        device.barrier(cb);
        begin_pass(device, cb, pass);
        device.CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            target.handle, 32, 0x1157a9eu);
        device.CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            target.handle, 36, 0x2157a9eu);
        device.CmdEndRenderPass(cb);
        device.CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            target.handle, 40, 0x3157a9eu);
        device.barrier(cb);
        device.copy(cb, target.handle, readback.handle, page);
        device.host_barrier(cb);
    }, marker_name);
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(marker_name, osvgpu_fake_kmt::other_packets > packets);
    osvgpu_fake_kmt::accept_other_packets = false;
#endif
    Bytes expected = original;
    word(expected, 32, 0x1157a9eu);
    word(expected, 36, 0x2157a9eu);
    word(expected, 40, 0x3157a9eu);
    CHECK(marker_name, equals(target, expected) && equals(readback, expected));
    destroy_pass(device, pass);
    destroy_buffer(device, source);
    destroy_buffer(device, target);
    destroy_buffer(device, readback);
}

// ------------------------------------------- vkCmdCopyQueryPoolResults ---

// What the command writes into a buffer holding "before". Every available
// result of this driver is zero (an occlusion query around no rendering).
void expect_results(Bytes &bytes, size_t at, const std::vector<bool> &available,
    uint32_t first, uint32_t count, VkDeviceSize stride, VkQueryResultFlags flags)
{
    const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
    for (uint32_t i = 0; i < count; ++i) {
        const bool ready = available[first + i];
        unsigned char *out = bytes.data() + at + stride * i;
        if (ready || (flags & VK_QUERY_RESULT_PARTIAL_BIT)) std::memset(out, 0, element);
        if (flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) {
            const uint64_t value = ready ? 1 : 0;
            std::memcpy(out + element, &value, element);
        }
    }
}

struct QueryBuffers {
    HostBuffer source, target, readback;
};

VkQueryPool make_pool(Device &device, VkQueryType type, uint32_t count,
    const VkAllocationCallbacks *allocator = nullptr)
{
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = type;
    info.queryCount = count;
    VkQueryPool out = VK_NULL_HANDLE;
    NEED("setup", device.CreateQueryPool(device.handle, &info, allocator, &out) ==
        VK_SUCCESS && out);
    return out;
}

void end_queries(Device &device, VkCommandBuffer cb, VkQueryPool pool,
    std::initializer_list<uint32_t> queries)
{
    for (uint32_t query : queries) {
        device.CmdBeginQuery(cb, pool, query, 0);
        device.CmdEndQuery(cb, pool, query);
    }
}

// The strides tried for one range and flag combination. A single result has no
// distance to the next one, so without an availability word any multiple of the
// element is valid.
std::vector<VkDeviceSize> query_strides(uint32_t count, VkQueryResultFlags flags)
{
    const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
    const size_t query_bytes = element *
        ((flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) ? 2 : 1);
    if (count == 1 && !(flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT))
        return {0, element, query_bytes + element, 256};
    return {query_bytes, query_bytes + element, query_bytes + 3 * element, 256};
}

// Every range, flag combination, stride and offset through vkGetQueryPoolResults,
// for ranges that name a query no command has made available. That is valid on
// the host. A GPU copy may name only available queries
// (VUID-vkCmdCopyQueryPoolResults-None-08752), so these never reach it.
void query_host_matrix(Device &device, VkQueryPool pool,
    const std::vector<bool> &available, VkQueryResultFlags usable, const char *label)
{
    const uint32_t size = static_cast<uint32_t>(available.size());
    const Bytes poison(page, 0xa5);
    unsigned cases = 0, wrong = 0;
    for (VkQueryResultFlags flags = 0; flags < 16; ++flags) {
        if (flags & ~usable) continue;
        // A wait for a query that nothing ends would never finish.
        if (flags & VK_QUERY_RESULT_WAIT_BIT) continue;
        const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
        const size_t query_bytes = element *
            ((flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) ? 2 : 1);
        for (uint32_t first = 0; first < size; ++first)
        for (uint32_t count = 1; count <= size - first; ++count) {
            bool all = true;
            for (uint32_t i = 0; i < count; ++i) all = all && available[first + i];
            if (all) continue;
            for (VkDeviceSize stride : query_strides(count, flags)) {
                const size_t needed = static_cast<size_t>(stride) * (count - 1) + query_bytes;
                for (size_t at : {size_t(0), element, size_t(page) - needed}) {
                    Bytes expected = poison, host = poison;
                    expect_results(expected, at, available, first, count, stride, flags);
                    const VkResult result = device.GetQueryPoolResults(device.handle, pool,
                        first, count, page - at, host.data() + at,
                        count == 1 ? 256 : stride, flags);
                    const bool ok = result == VK_NOT_READY && host == expected;
                    ++cases;
                    if (!ok && wrong++ < 8)
                        say("%s first=%u count=%u stride=%llu offset=%u flags=0x%x result=%d\n",
                            label, first, count, static_cast<unsigned long long>(stride),
                            static_cast<unsigned>(at), static_cast<unsigned>(flags), result);
                    CHECK(get_name, ok);
                }
            }
        }
    }
    say("%s cases=%u mismatches=%u\n", label, cases, wrong);
}

// Every range, flag combination, stride and offset of vkCmdCopyQueryPoolResults
// on a pool whose queries have all been made available by earlier, completed
// submissions.
void query_copy_matrix(Device &device, QueryBuffers &buffers, VkQueryPool pool,
    const std::vector<bool> &available, VkQueryResultFlags usable, const char *label)
{
    const uint32_t size = static_cast<uint32_t>(available.size());
    for (uint32_t i = 0; i < size; ++i) NEED("setup", available[i]);
    const Bytes poison(page, 0xa5);
    unsigned cases = 0, wrong = 0;
    for (VkQueryResultFlags flags = 0; flags < 16; ++flags) {
        if (flags & ~usable) continue;
        const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
        const size_t query_bytes = element *
            ((flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) ? 2 : 1);
        for (uint32_t first = 0; first < size; ++first)
        for (uint32_t count = 1; count <= size - first; ++count) {
            for (VkDeviceSize stride : query_strides(count, flags)) {
                const size_t needed = static_cast<size_t>(stride) * (count - 1) + query_bytes;
                // At the start, one element in, and flush with the end.
                for (size_t at : {size_t(0), element, size_t(page) - needed}) {
                    put(buffers.target, poison);
                    fill(buffers.readback, 0x11);
                    device.run([&](VkCommandBuffer cb) {
                        device.CmdCopyQueryPoolResults(cb, pool, first, count,
                            buffers.target.handle, at, stride, flags);
                        device.barrier(cb);
                        device.copy(cb, buffers.target.handle, buffers.readback.handle, page);
                        device.host_barrier(cb);
                    }, copy_name);
                    Bytes expected = poison;
                    expect_results(expected, at, available, first, count, stride, flags);
                    const bool ok = equals(buffers.readback, expected) &&
                        equals(buffers.target, expected) && guards_intact(buffers.target);
                    // The same bytes as vkGetQueryPoolResults writes.
                    Bytes host = poison;
                    const VkResult result = device.GetQueryPoolResults(device.handle, pool,
                        first, count, page - at, host.data() + at,
                        count == 1 ? 256 : stride, flags);
                    const bool same = result == VK_SUCCESS && host == expected;
                    ++cases;
                    if ((!ok || !same) && wrong++ < 8)
                        say("%s first=%u count=%u stride=%llu offset=%u flags=0x%x copy=%d host=%d\n",
                            label, first, count, static_cast<unsigned long long>(stride),
                            static_cast<unsigned>(at), static_cast<unsigned>(flags), ok, same);
                    CHECK(copy_name, ok && same);
                }
            }
        }
    }
    // An empty range writes nothing.
    for (VkQueryResultFlags flags = 0; flags < 16; ++flags) {
        if (flags & ~usable) continue;
        const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
        const bool with_availability = flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
        for (size_t at : {size_t(0), size_t(page) - element})
        for (VkDeviceSize stride : {VkDeviceSize(with_availability ? 2 * element : 0),
                VkDeviceSize(256)}) {
            put(buffers.target, poison);
            device.run([&](VkCommandBuffer cb) {
                device.CmdCopyQueryPoolResults(cb, pool, size - 1, 0,
                    buffers.target.handle, at, stride, flags);
            }, copy_name);
            ++cases;
            CHECK(copy_name, equals(buffers.target, poison));
        }
    }
    say("%s cases=%u mismatches=%u\n", label, cases, wrong);
}

void query_copy_checks(Device &device)
{
    section("query-copy-matrix");
    QueryBuffers buffers{host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT),
        host_buffer(device, page, both, page),
        host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT)};
    const Bytes original = pattern(page, 59);
    put(buffers.source, original);

    VkQueryPool pool = make_pool(device, VK_QUERY_TYPE_OCCLUSION, 5);
    device.run([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, 5);
        end_queries(device, cb, pool, {0, 1, 2, 4});
    }, "vkCmdEndQuery");
    // Query 3 is unavailable: its ranges are read from the host.
    query_host_matrix(device, pool, {true, true, true, false, true}, 15,
        "occlusion-unavailable-host-matrix");
    // With it ended too, every range can be copied.
    device.run([&](VkCommandBuffer cb) { end_queries(device, cb, pool, {3}); },
        "vkCmdEndQuery");
    query_copy_matrix(device, buffers, pool, {true, true, true, true, true}, 15,
        "occlusion-copy-matrix");
    // Timestamp queries never become available on this driver, so they cannot
    // be copied by the GPU at all; PARTIAL is invalid for them.
    VkQueryPool timestamps = make_pool(device, VK_QUERY_TYPE_TIMESTAMP, 3);
    device.run([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, timestamps, 0, 3);
    }, "vkCmdResetQueryPool");
    query_host_matrix(device, timestamps, {false, false, false},
        15 & ~(VK_QUERY_RESULT_PARTIAL_BIT | VK_QUERY_RESULT_WAIT_BIT),
        "timestamp-unavailable-host-matrix");

    section("query-copy-order");
    const VkQueryResultFlags wide = VK_QUERY_RESULT_64_BIT |
        VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    // One command buffer: the copies see the reset and the queries ended before
    // them without a barrier, come after an earlier GPU write of the same bytes
    // and before a later GPU read of them. They name only queries 0 and 2,
    // ended earlier in this command buffer, and wait for them.
    fill(buffers.target, 0xee);
    fill(buffers.readback, 0x11);
    VkCommandBuffer ordered = device.record([&](VkCommandBuffer cb) {
        device.copy(cb, buffers.source.handle, buffers.target.handle, page);
        device.barrier(cb);
        device.CmdResetQueryPool(cb, pool, 0, 5);
        end_queries(device, cb, pool, {0, 2});
        for (uint32_t query : {0u, 2u})
            device.CmdCopyQueryPoolResults(cb, pool, query, 1, buffers.target.handle,
                64 + 32 * query, 32, wide | VK_QUERY_RESULT_WAIT_BIT);
        // These are ended later; the copies after this submission read them.
        end_queries(device, cb, pool, {1, 3});
        device.barrier(cb);
        device.copy(cb, buffers.target.handle, buffers.readback.handle, page);
        device.host_barrier(cb);
    }, copy_name);
    CHECK(copy_name, equals(buffers.target, Bytes(page, 0xee))); // recording writes nothing
    Bytes expected = original;
    for (uint32_t query : {0u, 2u})
        expect_results(expected, 64 + 32 * query, {true}, 0, 1, 32, wide);
    for (int round = 0; round < 2; ++round) {
        fill(buffers.target, 0xee);
        fill(buffers.readback, 0x11);
        device.submit({ordered}, copy_name);
        CHECK(copy_name, equals(buffers.target, expected) &&
            equals(buffers.readback, expected));
    }
    // Not postponed: a later GPU write replaces the results.
    device.run([&](VkCommandBuffer cb) {
        device.CmdCopyQueryPoolResults(cb, pool, 0, 4, buffers.target.handle, 0, 16, wide);
        device.barrier(cb);
        device.copy(cb, buffers.source.handle, buffers.target.handle, page);
        device.barrier(cb);
        device.copy(cb, buffers.target.handle, buffers.readback.handle, page);
        device.host_barrier(cb);
    }, copy_name);
    CHECK(copy_name, equals(buffers.target, original) && equals(buffers.readback, original));

    // Across submissions and batches: a query ended by an earlier submission is
    // copied in the batch before the one that ends query 3, and query 3 in the
    // batch after it. Before that, the host sees query 3 as unavailable.
    device.run([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, 5);
        end_queries(device, cb, pool, {0});
    }, "vkCmdEndQuery");
    {
        Bytes host(page, 0xa5), seen(page, 0xa5);
        expect_results(seen, 0, {true, false, false, false}, 0, 4, 16, wide);
        CHECK(get_name, device.GetQueryPoolResults(device.handle, pool, 0, 4, page,
            host.data(), 16, wide) == VK_NOT_READY && host == seen);
    }
    put(buffers.target, original);
    VkCommandBuffer before = device.record([&](VkCommandBuffer cb) {
        device.CmdCopyQueryPoolResults(cb, pool, 0, 1, buffers.target.handle, 0, 16, wide);
    }, copy_name);
    VkCommandBuffer ends = device.record([&](VkCommandBuffer cb) {
        end_queries(device, cb, pool, {3});
    }, "vkCmdEndQuery");
    VkCommandBuffer after = device.record([&](VkCommandBuffer cb) {
        device.CmdCopyQueryPoolResults(cb, pool, 3, 1, buffers.target.handle, 16, 16,
            wide | VK_QUERY_RESULT_WAIT_BIT);
        device.host_barrier(cb);
    }, copy_name);
    {
        VkSubmitInfo batches[3] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO},
            {VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
        const VkCommandBuffer list[3] = {before, ends, after};
        for (int i = 0; i < 3; ++i) {
            batches[i].commandBufferCount = 1;
            batches[i].pCommandBuffers = &list[i];
        }
        NEED(copy_name, device.QueueSubmit(device.queue, 3, batches, device.fence) ==
            VK_SUCCESS);
        device.wait(copy_name);
        Bytes seen = original;
        expect_results(seen, 0, {true}, 0, 1, 16, wide);
        expect_results(seen, 16, {true}, 0, 1, 16, wide);
        CHECK(copy_name, equals(buffers.target, seen));
    }
    // From a secondary command buffer, and from the primary while another query
    // is active.
    put(buffers.target, original);
    VkCommandBuffer secondary = device.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    device.record([&](VkCommandBuffer cb) {
        device.CmdCopyQueryPoolResults(cb, pool, 3, 1, buffers.target.handle, 8, 8,
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
    }, copy_name, secondary);
    device.run([&](VkCommandBuffer cb) {
        device.CmdExecuteCommands(cb, 1, &secondary);
        device.CmdBeginQuery(cb, pool, 4, 0);
        device.CmdCopyQueryPoolResults(cb, pool, 3, 1, buffers.target.handle, 24, 8,
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        device.CmdEndQuery(cb, pool, 4);
        device.host_barrier(cb);
    }, copy_name);
    {
        Bytes seen = original;
        expect_results(seen, 8, {true}, 0, 1, 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        expect_results(seen, 24, {true}, 0, 1, 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        CHECK(copy_name, equals(buffers.target, seen));
    }
    // A pool larger than a page of slots, filling the whole destination.
    constexpr uint32_t many = 512;
    VkQueryPool large = make_pool(device, VK_QUERY_TYPE_OCCLUSION, many);
    std::vector<bool> ready(many, false);
    put(buffers.target, original);
    device.run([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, large, 0, many);
        for (uint32_t i = 0; i < many; i += 3) {
            end_queries(device, cb, large, {i});
            ready[i] = true;
        }
    }, "vkCmdEndQuery");
    {
        Bytes host(page, 0xa5), seen(page, 0xa5);
        expect_results(seen, 0, ready, 0, many, 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        CHECK(get_name, device.GetQueryPoolResults(device.handle, large, 0, many, page,
            host.data(), 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY &&
            host == seen);
    }
    device.run([&](VkCommandBuffer cb) {
        for (uint32_t i = 0; i < many; ++i)
            if (!ready[i]) end_queries(device, cb, large, {i});
    }, "vkCmdEndQuery");
    ready.assign(many, true);
    put(buffers.target, original);
    device.run([&](VkCommandBuffer cb) {
        device.CmdCopyQueryPoolResults(cb, large, 0, many, buffers.target.handle, 0, 8,
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        device.barrier(cb);
        device.copy(cb, buffers.target.handle, buffers.readback.handle, page);
        device.host_barrier(cb);
    }, copy_name);
    {
        Bytes seen = original;
        expect_results(seen, 0, ready, 0, many, 8, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT);
        CHECK(copy_name, equals(buffers.readback, seen) && guards_intact(buffers.target));
    }
    device.DestroyQueryPool(device.handle, large, nullptr);
    device.DestroyQueryPool(device.handle, timestamps, nullptr);
    device.DestroyQueryPool(device.handle, pool, nullptr);
    destroy_buffer(device, buffers.source);
    destroy_buffer(device, buffers.target);
    destroy_buffer(device, buffers.readback);
}

// ---------------------------------------------------- memory priority ---

// What the video memory manager reports for the allocations bound to "memory".
std::vector<uint32_t> os_priorities(Device &device, VkDeviceMemory memory)
{
    uint32_t count = 0;
    if (query_priority(device.handle, memory, &count, nullptr) != VK_SUCCESS)
        NEED(priority_name, !"the priority query failed");
    std::vector<uint32_t> values(count, 0);
    if (query_priority(device.handle, memory, &count, values.data()) != VK_SUCCESS ||
        count != values.size())
        NEED(priority_name, !"the priority query failed");
    return values;
}

// The video memory manager applies a new priority a moment after
// D3DKMTSetAllocationPriority returns, so an expected value is waited for.
constexpr DWORD priority_deadline_ms = 3000;
// How long to wait before saying that a value did not change.
constexpr DWORD priority_quiet_ms = 500;
DWORD slowest_priority_ms = 0;
unsigned late_priorities = 0, awaited_priorities = 0;

bool all_are(const std::vector<uint32_t> &values, size_t count, uint32_t expected);

// Waits until "done" accepts what Windows reports; returns the last report.
std::vector<uint32_t> await_priorities(Device &device, VkDeviceMemory memory,
    const std::function<bool(const std::vector<uint32_t> &)> &done)
{
    const DWORD begin = GetTickCount();
    for (unsigned reads = 0;; ++reads) {
        auto values = os_priorities(device, memory);
        const DWORD spent = GetTickCount() - begin;
        if (done(values)) {
            ++awaited_priorities;
            if (reads) ++late_priorities;
            if (spent > slowest_priority_ms) slowest_priority_ms = spent;
            return values;
        }
        if (spent > priority_deadline_ms) return values;
        Sleep(1);
    }
}

bool reaches(Device &device, VkDeviceMemory memory, size_t count, uint32_t expected)
{
    return all_are(await_priorities(device, memory, [&](const std::vector<uint32_t> &v) {
        return all_are(v, count, expected);
    }), count, expected);
}

bool stays(Device &device, VkDeviceMemory memory, size_t count, uint32_t expected)
{
    Sleep(priority_quiet_ms);
    return all_are(os_priorities(device, memory), count, expected);
}

bool all_are(const std::vector<uint32_t> &values, size_t count, uint32_t expected)
{
    if (values.size() != count) return false;
    for (uint32_t value : values)
        if (value != expected) return false;
    return true;
}

void report(const char *label, const std::vector<uint32_t> &values)
{
    say("priority %s allocations=%u os=", label, static_cast<unsigned>(values.size()));
    for (uint32_t value : values) say("0x%08x ", value);
    say("\n");
}

// One memory with two buffers and an image bound to separate parts of it.
struct Shared {
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkBuffer first = VK_NULL_HANDLE, second = VK_NULL_HANDLE;
    VkImage image = VK_NULL_HANDLE;
};
constexpr VkDeviceSize part = 65536;

VkImageCreateInfo shared_image_info()
{
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = VK_FORMAT_R8_UNORM;
    image.tiling = VK_IMAGE_TILING_LINEAR;
    image.extent = {64, 16, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    return image;
}

// The memory types that everything bind_shared binds allows.
uint32_t shared_type_bits(Device &device)
{
    const VkBuffer buffer = make_buffer(device, page, both);
    uint32_t bits = buffer_type_bits(device, buffer);
    device.DestroyBuffer(device.handle, buffer, nullptr);
    const VkImage image = make_image(device, shared_image_info());
    VkMemoryRequirements requirements{};
    device.GetImageMemoryRequirements(device.handle, image, &requirements);
    bits &= requirements.memoryTypeBits;
    device.DestroyImage(device.handle, image, nullptr);
    return bits;
}

void bind_shared(Device &device, Shared &shared)
{
    shared.first = make_buffer(device, page, both);
    shared.second = make_buffer(device, page, both);
    bind_buffer(device, shared.first, shared.memory, 0);
    bind_buffer(device, shared.second, shared.memory, part);
    const VkImageCreateInfo image = shared_image_info();
    shared.image = make_image(device, image);
    bind_image(device, shared.image, shared.memory, 2 * part);
}

void destroy_shared(Device &device, Shared &shared)
{
    device.DestroyImage(device.handle, shared.image, nullptr);
    device.DestroyBuffer(device.handle, shared.second, nullptr);
    device.DestroyBuffer(device.handle, shared.first, nullptr);
    free_memory(device, shared.memory);
}

// The R8 image needs VK_KHR_maintenance1 on this driver.
const Names pageable_extensions = {VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME,
    VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME,
    VK_KHR_MAINTENANCE1_EXTENSION_NAME};

void memory_priority_checks(const Instance &instance)
{
    section("memory-priority");
    NEED(priority_name, query_priority);
    // Both features, in a legal chain with a structure the driver does not know.
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT,
        nullptr, VK_TRUE};
    LayerPrivate unknown{layer_private_stype, &pageable, 1};
    VkPhysicalDeviceMemoryPriorityFeaturesEXT priority{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, &unknown, VK_TRUE};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        &priority};
    Device device = open_device(instance, pageable_extensions, &features);
    NEED(priority_name, device.SetDeviceMemoryPriorityEXT);

    // The priority of vkAllocateMemory reaches Windows when a resource is
    // bound. The five WDDM levels, the default, and a value in between.
    struct Level { bool given; float value; uint32_t expected; };
    const Level levels[] = {{false, 0.f, wddm_normal}, {true, 0.0f, wddm_minimum},
        {true, 0.25f, wddm_low}, {true, 0.5f, wddm_normal}, {true, 0.75f, wddm_high},
        {true, 1.0f, wddm_maximum}};
    for (const Level &level : levels) {
        LayerPrivate tail{layer_private_stype, nullptr, 2};
        VkMemoryPriorityAllocateInfoEXT info{
            VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT, &tail, level.value};
        LayerPrivate head{layer_private_stype, &info, 3};
        Shared shared;
        shared.memory = allocate_memory(device, 3 * part, shared_type_bits(device),
            level.given ? static_cast<const void *>(&head) : nullptr);
        CHECK(priority_name, os_priorities(device, shared.memory).empty());
        bind_shared(device, shared);
        // A new WDDM allocation is already at NORMAL, so that level is checked
        // after the quiet time; the others are waited for.
        if (level.expected == wddm_normal)
            CHECK(priority_name, stays(device, shared.memory, 3, level.expected));
        else
            CHECK(priority_name, reaches(device, shared.memory, 3, level.expected));
        report(level.given ? "allocate" : "allocate-default",
            os_priorities(device, shared.memory));
        destroy_shared(device, shared);
    }
    {
        VkMemoryPriorityAllocateInfoEXT info{
            VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT, nullptr, 0.1f};
        Shared shared;
        shared.memory = allocate_memory(device, 3 * part, shared_type_bits(device), &info);
        bind_shared(device, shared);
        const auto between = [](const std::vector<uint32_t> &v) {
            return v.size() == 3 && v[0] > wddm_minimum && v[0] < wddm_low &&
                all_are(v, 3, v[0]);
        };
        const auto values = await_priorities(device, shared.memory, between);
        report("allocate-0.1", values);
        CHECK(priority_name, between(values));
        destroy_shared(device, shared);
    }

    // vkSetDeviceMemoryPriorityEXT changes every allocation of one memory and
    // no other one.
    Shared shared, other;
    shared.memory = allocate_memory(device, 3 * part, shared_type_bits(device));
    other.memory = allocate_memory(device, 3 * part, shared_type_bits(device));
    bind_shared(device, shared);
    bind_shared(device, other);
    for (const Level &level : levels) {
        if (!level.given) continue;
        device.SetDeviceMemoryPriorityEXT(device.handle, shared.memory, level.value);
        CHECK(priority_name, reaches(device, shared.memory, 3, level.expected));
        report("set", os_priorities(device, shared.memory));
        CHECK(priority_name, stays(device, other.memory, 3, wddm_normal));
    }
    // Destroying a resource takes its allocation; the rest keep the priority,
    // and a later binding of the same memory gets it.
    device.SetDeviceMemoryPriorityEXT(device.handle, shared.memory, 0.75f);
    device.DestroyImage(device.handle, shared.image, nullptr);
    CHECK(priority_name, reaches(device, shared.memory, 2, wddm_high));
    VkBuffer late = make_buffer(device, page, both);
    bind_buffer(device, late, shared.memory, 2 * part);
    CHECK(priority_name, reaches(device, shared.memory, 3, wddm_high));
    shared.image = VK_NULL_HANDLE;
    device.DestroyBuffer(device.handle, late, nullptr);
    destroy_shared(device, shared);
    destroy_shared(device, other);

    // Set before anything is bound; and the memory still carries data.
    HostBuffer source = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    HostBuffer target = host_buffer(device, page, both);
    VkBuffer bound = make_buffer(device, page, both);
    VkDeviceMemory early = allocate_memory(device, page, buffer_type_bits(device, bound));
    device.SetDeviceMemoryPriorityEXT(device.handle, early, 0.0f);
    bind_buffer(device, bound, early, 0);
    CHECK(priority_name, reaches(device, early, 1, wddm_minimum));
    const Bytes data = pattern(page, 71);
    put(source, data);
    fill(target, 0);
    device.SetDeviceMemoryPriorityEXT(device.handle, source.memory, 1.0f);
    device.SetDeviceMemoryPriorityEXT(device.handle, target.memory, 0.0f);
    device.run([&](VkCommandBuffer cb) {
        device.copy(cb, source.handle, bound, page);
        device.barrier(cb);
        device.copy(cb, bound, target.handle, page);
        device.host_barrier(cb);
    }, priority_name);
    CHECK(priority_name, equals(target, data));
    CHECK(priority_name, reaches(device, source.memory, 1, wddm_maximum));
    CHECK(priority_name, reaches(device, target.memory, 1, wddm_minimum));
    device.DestroyBuffer(device.handle, bound, nullptr);
    free_memory(device, early);
    destroy_buffer(device, source);
    destroy_buffer(device, target);
    close_device(device);

    // Without the memoryPriority feature the allocation structure is ignored:
    // on a device with only the extension, with the pageable extension but not
    // that feature, and without either extension.
    VkMemoryPriorityAllocateInfoEXT high{
        VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT, nullptr, 1.0f};
    VkPhysicalDeviceMemoryPriorityFeaturesEXT off{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, nullptr, VK_FALSE};
    struct Plain { Names extensions; const void *chain; const void *allocation; bool set; };
    const Plain plain[] = {
        {{VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME, VK_KHR_MAINTENANCE1_EXTENSION_NAME},
            &off, &high, false},
        {pageable_extensions, nullptr, &high, true},
        {{VK_KHR_MAINTENANCE1_EXTENSION_NAME}, nullptr, nullptr, false},
    };
    for (const Plain &item : plain) {
        Device without = open_device(instance, item.extensions, item.chain);
#ifdef OSVGPU_WDDM_FIXTURE
        const unsigned long calls = osvgpu_fake_kmt::priority_sets;
#endif
        Shared unchanged;
        unchanged.memory = allocate_memory(without, 3 * part, shared_type_bits(without),
            item.allocation);
        bind_shared(without, unchanged);
        CHECK(priority_name, stays(without, unchanged.memory, 3, wddm_normal));
        report("feature-off", os_priorities(without, unchanged.memory));
        CHECK(priority_name, !!without.SetDeviceMemoryPriorityEXT == item.set);
        if (item.set) {
            without.SetDeviceMemoryPriorityEXT(without.handle, unchanged.memory, 0.25f);
            CHECK(priority_name, reaches(without, unchanged.memory, 3, wddm_low));
        }
#ifdef OSVGPU_WDDM_FIXTURE
        else CHECK(priority_name, osvgpu_fake_kmt::priority_sets == calls);
#endif
        destroy_shared(without, unchanged);
        close_device(without);
    }
    say("priority awaited=%u not-immediate=%u slowest-ms=%lu\n", awaited_priorities,
        late_priorities, static_cast<unsigned long>(slowest_priority_ms));
}

#ifdef OSVGPU_WDDM_FIXTURE
// ---------------------------------------- INVALID usage (fixture only) ---
// Nothing here is claimed for a command: it shows that a wrong application
// cannot make the driver write where it should not.

bool recording_refused(Device &device,
    const std::function<void(VkCommandBuffer)> &body)
{
    VkCommandBuffer cb = device.allocate();
    device.begin(cb);
    body(cb);
    return device.EndCommandBuffer(cb) != VK_SUCCESS;
}

void invalid_marker_checks(Device &device, Device &without_extension)
{
    section("invalid-usage-marker");
    HostBuffer target = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    HostBuffer odd = host_buffer(device, 10, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    HostBuffer source = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VkBuffer unbound = make_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    fill(target, 0xee);
    fill(odd, 0xee);
    fill(source, 0xee);
    const auto refused = [&](VkBuffer buffer, VkDeviceSize offset,
        VkPipelineStageFlags stage) {
        return recording_refused(device, [&](VkCommandBuffer cb) {
            device.CmdWriteBufferMarkerAMD(cb,
                static_cast<VkPipelineStageFlagBits>(stage), buffer, offset, 1);
        });
    };
    const VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    CHECK(marker_name, !refused(target.handle, 0, transfer));
    CHECK(marker_name, refused(target.handle, 2, transfer));
    CHECK(marker_name, refused(target.handle, page, transfer));
    CHECK(marker_name, refused(target.handle, page - 2, transfer));
    CHECK(marker_name, refused(target.handle, ~VkDeviceSize(3), transfer));
    CHECK(marker_name, refused(odd.handle, 8, transfer));
    CHECK(marker_name, refused(source.handle, 0, transfer));
    CHECK(marker_name, refused(unbound, 0, transfer));
    CHECK(marker_name, refused(VK_NULL_HANDLE, 0, transfer));
    CHECK(marker_name, refused(target.handle, 0, 0));
    CHECK(marker_name, refused(target.handle, 0, transfer | VK_PIPELINE_STAGE_HOST_BIT));
    CHECK(marker_name, refused(target.handle, 0, VK_PIPELINE_STAGE_GEOMETRY_SHADER_BIT));
    CHECK(marker_name, refused(target.handle, 0, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT) ==
        !compute());
    CHECK(marker_name, refused(target.handle, 0,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT) == !graphics());
    // On a device without the extension the command records nothing.
    HostBuffer foreign = host_buffer(without_extension, page,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    CHECK(marker_name, recording_refused(without_extension, [&](VkCommandBuffer cb) {
        device.CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_TRANSFER_BIT,
            foreign.handle, 0, 1);
    }));
    destroy_buffer(without_extension, foreign);

    // A destination destroyed after recording, with a new buffer at the same
    // address, is not the recorded one: the submission fails and writes nothing.
    Recycler recycler;
    VkBuffer old_buffer = make_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        &recycler.callbacks);
    VkDeviceMemory old_memory = allocate_memory(device, page,
        buffer_type_bits(device, old_buffer));
    bind_buffer(device, old_buffer, old_memory, 0);
    VkCommandBuffer stale = device.record([&](VkCommandBuffer cb) {
        device.CmdWriteBufferMarkerAMD(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, old_buffer, 0, 9);
    }, marker_name);
    device.DestroyBuffer(device.handle, old_buffer, &recycler.callbacks);
    CHECK(marker_name, device.try_submit({stale}) != VK_SUCCESS);
    VkBuffer new_buffer = make_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        &recycler.callbacks);
    CHECK(marker_name, new_buffer == old_buffer);
    VkDeviceMemory new_memory = allocate_memory(device, page,
        buffer_type_bits(device, new_buffer));
    bind_buffer(device, new_buffer, new_memory, 0);
    void *mapped = nullptr;
    NEED("setup", device.MapMemory(device.handle, new_memory, 0, page, 0, &mapped) ==
        VK_SUCCESS);
    std::memset(mapped, 0x77, page);
    CHECK(marker_name, device.try_submit({stale}) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(marker_name, !std::memcmp(mapped, Bytes(page, 0x77).data(), page));
    device.UnmapMemory(device.handle, new_memory);
    device.DestroyBuffer(device.handle, new_buffer, &recycler.callbacks);
    free_memory(device, new_memory);
    free_memory(device, old_memory);

    CHECK(marker_name, equals(target, Bytes(page, 0xee)) && equals(odd, Bytes(10, 0xee)) &&
        equals(source, Bytes(page, 0xee)));
    device.DestroyBuffer(device.handle, unbound, nullptr);
    destroy_buffer(device, target);
    destroy_buffer(device, odd);
    destroy_buffer(device, source);
}

void invalid_priority_checks(const Instance &instance)
{
    section("invalid-usage-priority");
    VkDevice out = VK_NULL_HANDLE;
    CHECK(priority_name, try_create_device(instance,
        {VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME}, nullptr, &out) ==
        VK_ERROR_EXTENSION_NOT_PRESENT && !out);
    {
        Instance bare = open_instance({});
        CHECK(priority_name, try_create_device(bare,
            {VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME}, nullptr, &out) ==
            VK_ERROR_EXTENSION_NOT_PRESENT && !out);
        close_instance(bare);
    }
    VkPhysicalDeviceMemoryPriorityFeaturesEXT priority{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT, nullptr, VK_TRUE};
    CHECK(priority_name, try_create_device(instance, {}, &priority, &out) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !out);
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageable{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT,
        nullptr, VK_TRUE};
    CHECK(priority_name, try_create_device(instance,
        {VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME}, &pageable, &out) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !out);

    priority.pNext = &pageable;
    Device device = open_device(instance, pageable_extensions, &priority);
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = page;
    info.memoryTypeIndex = memory_type(device, ~0u);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    for (float bad : {-0.5f, 1.5f, __builtin_nanf("")}) {
        VkMemoryPriorityAllocateInfoEXT wrong{
            VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT, nullptr, bad};
        info.pNext = &wrong;
        CHECK(priority_name, device.AllocateMemory(device.handle, &info, nullptr,
            &memory) != VK_SUCCESS && !memory);
    }
    // A chain that loops ends the walk.
    LayerPrivate first{layer_private_stype, nullptr, 1};
    LayerPrivate second{layer_private_stype, &first, 2};
    first.pNext = &second;
    info.pNext = &first;
    CHECK(priority_name, device.AllocateMemory(device.handle, &info, nullptr, &memory) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !memory);
    HostBuffer buffer = host_buffer(device, page, both);
    device.SetDeviceMemoryPriorityEXT(device.handle, buffer.memory, 0.75f);
    const unsigned long calls = osvgpu_fake_kmt::priority_sets;
    for (float bad : {-0.5f, 1.5f, __builtin_nanf("")})
        device.SetDeviceMemoryPriorityEXT(device.handle, buffer.memory, bad);
    device.SetDeviceMemoryPriorityEXT(device.handle, VK_NULL_HANDLE, 1.0f);
    CHECK(priority_name, osvgpu_fake_kmt::priority_sets == calls &&
        reaches(device, buffer.memory, 1, wddm_high));
    destroy_buffer(device, buffer);
    close_device(device);
}

void invalid_query_copy_checks(Device &device)
{
    section("invalid-usage-query-copy");
    HostBuffer target = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    HostBuffer source = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    VkBuffer unbound = make_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    fill(target, 0xee);
    fill(source, 0xee);
    VkQueryPool pool = make_pool(device, VK_QUERY_TYPE_OCCLUSION, 4);
    VkQueryPool timestamps = make_pool(device, VK_QUERY_TYPE_TIMESTAMP, 4);
    const auto refused = [&](VkQueryPool queries, uint32_t first, uint32_t count,
        VkBuffer buffer, VkDeviceSize offset, VkDeviceSize stride,
        VkQueryResultFlags flags) {
        return recording_refused(device, [&](VkCommandBuffer cb) {
            device.CmdCopyQueryPoolResults(cb, queries, first, count, buffer, offset,
                stride, flags);
        });
    };
    const VkQueryResultFlags wide = VK_QUERY_RESULT_64_BIT;
    const VkQueryResultFlags available = VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    CHECK(copy_name, !refused(pool, 0, 4, target.handle, 0, 4, 0));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 2, 4, 0));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 4, 8, wide));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 0, 6, 0));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 0, 12, wide));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 0, 0, 0));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 0, 4, available));
    CHECK(copy_name, refused(pool, 0, 4, target.handle, 0, 4, 0x10));
    CHECK(copy_name, refused(pool, 4, 0, target.handle, 0, 4, 0));
    CHECK(copy_name, refused(pool, 1, 4, target.handle, 0, 4, 0));
    CHECK(copy_name, refused(pool, 1, ~0u, target.handle, 0, 4, 0));
    CHECK(copy_name, refused(VK_NULL_HANDLE, 0, 1, target.handle, 0, 4, 0));
    CHECK(copy_name, refused(pool, 0, 1, target.handle, page, 4, 0));
    CHECK(copy_name, refused(pool, 0, 0, target.handle, page, 4, 0));
    CHECK(copy_name, refused(pool, 0, 1, target.handle, page - 4, 8, available));
    CHECK(copy_name, refused(pool, 0, 2, target.handle, page - 4, 4, 0));
    CHECK(copy_name, refused(pool, 0, 2, target.handle, 0, ~VkDeviceSize(3), 0));
    CHECK(copy_name, refused(pool, 0, 1, source.handle, 0, 4, 0));
    CHECK(copy_name, refused(pool, 0, 1, unbound, 0, 4, 0));
    CHECK(copy_name, refused(pool, 0, 1, VK_NULL_HANDLE, 0, 4, 0));
    CHECK(copy_name, refused(timestamps, 0, 1, target.handle, 0, 4,
        VK_QUERY_RESULT_PARTIAL_BIT));
    CHECK(copy_name, recording_refused(device, [&](VkCommandBuffer cb) {
        device.CmdBeginQuery(cb, pool, 2, 0);
        device.CmdCopyQueryPoolResults(cb, pool, 0, 3, target.handle, 0, 4, 0);
        device.CmdEndQuery(cb, pool, 2);
    }));
    Pass pass = make_pass(device);
    CHECK(copy_name, recording_refused(device, [&](VkCommandBuffer cb) {
        begin_pass(device, cb, pass);
        device.CmdCopyQueryPoolResults(cb, pool, 0, 1, target.handle, 0, 4, 0);
        device.CmdEndRenderPass(cb);
    }));
    destroy_pass(device, pass);

    // A pool destroyed after recording, with a new one at the same address.
    Recycler recycler;
    VkQueryPool old_pool = make_pool(device, VK_QUERY_TYPE_OCCLUSION, 4,
        &recycler.callbacks);
    VkCommandBuffer stale = device.record([&](VkCommandBuffer cb) {
        device.CmdCopyQueryPoolResults(cb, old_pool, 0, 4, target.handle, 0, 4, 0);
    }, copy_name);
    device.DestroyQueryPool(device.handle, old_pool, &recycler.callbacks);
    VkQueryPool new_pool = make_pool(device, VK_QUERY_TYPE_OCCLUSION, 4,
        &recycler.callbacks);
    CHECK(copy_name, new_pool == old_pool &&
        device.try_submit({stale}) == VK_ERROR_INITIALIZATION_FAILED);
    device.DestroyQueryPool(device.handle, new_pool, &recycler.callbacks);
    CHECK(copy_name, equals(target, Bytes(page, 0xee)));

    // A wait for a query that nothing ends: the device is lost instead of the
    // thread hanging. Earlier commands ran, nothing later is written.
    HostBuffer from = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    HostBuffer to = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    put(from, pattern(page, 5));
    fill(to, 0);
    VkCommandBuffer endless = device.record([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, 4);
        device.copy(cb, from.handle, to.handle, page);
        device.CmdCopyQueryPoolResults(cb, pool, 0, 1, target.handle, 0, 4,
            VK_QUERY_RESULT_WAIT_BIT);
        device.CmdCopyQueryPoolResults(cb, pool, 0, 1, target.handle, 16, 8, available);
    }, copy_name);
    CHECK(copy_name, device.try_submit({endless}) == VK_ERROR_DEVICE_LOST);
    CHECK(copy_name, equals(to, pattern(page, 5)) && equals(target, Bytes(page, 0xee)));
}
#endif

void run()
{
    premise_checks();
    instance_dependency_checks();
    nv_checks();
    Instance instance = open_instance({VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
    lookup_checks(instance);
    const Names marker_extensions = {VK_AMD_BUFFER_MARKER_EXTENSION_NAME};
    {
        Device device = open_device(instance, marker_extensions);
        marker_checks(device);
        if (graphics()) {
            marker_render_pass_checks(device);
            query_copy_checks(device);
        }
        close_device(device);
    }
    memory_priority_checks(instance);
#ifdef OSVGPU_WDDM_FIXTURE
    {
        Device device = open_device(instance, marker_extensions);
        Device without = open_device(instance, {});
        invalid_marker_checks(device, without);
        close_device(without);
        invalid_priority_checks(instance);
        if (graphics()) {
            invalid_query_copy_checks(device); // loses the device
            device.DestroyDevice(device.handle, nullptr);
        } else {
            // No query pools exist here, so the command can only be refused.
            HostBuffer target = host_buffer(device, page, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            CHECK(copy_name, recording_refused(device, [&](VkCommandBuffer cb) {
                device.CmdCopyQueryPoolResults(cb, VK_NULL_HANDLE, 0, 1, target.handle,
                    0, 4, 0);
            }));
            destroy_buffer(device, target);
            close_device(device);
        }
    }
    CHECK("setup", osvgpu_fake_kmt::rejected_renders == 0);
    say("fake-kmt renders=%lu unaligned=%lu priority-sets=%lu\n", osvgpu_fake_kmt::renders,
        osvgpu_fake_kmt::unaligned_packets, osvgpu_fake_kmt::priority_sets);
#endif
    close_instance(instance);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *kind = nullptr;
#ifdef OSVGPU_WDDM_FIXTURE
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <transfer-only|graphics|compute|both> [--released]\n", argv[0]);
        return 2;
    }
    kind = argv[1];
    const bool released = argc > 2 && !std::strcmp(argv[2], "--released");
    say("mode=offline-fixture profile=%s miniport=%s\n", kind,
        released ? "released-shapes" : "copy-fix");
    osvgpu_fake_kmt::fixed_copy = !released;
    osvgpu_fake_kmt::graphics_capable = !std::strcmp(kind, "graphics") ||
        !std::strcmp(kind, "both");
    if (!std::strcmp(kind, "compute") || !std::strcmp(kind, "both"))
        osvgpu_fake_kmt::extra_adapter_bits = OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
    osvgpu_vulkan_fixture_set_priority_calls(osvgpu_fake_kmt::set_priority,
        osvgpu_fake_kmt::get_priority);
    icd_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    icd_physical_proc = vk_icdGetPhysicalDeviceProcAddr;
    app_gipa = icd_gipa;
    query_priority = osvgpu_vulkan_query_memory_priority;
#else
    if (argc < 4) {
        std::fprintf(stderr,
            "usage: %s <vulkan-1.dll> <icd.dll> <transfer-only|graphics|compute|both> [--icd-direct]\n", argv[0]);
        return 2;
    }
    kind = argv[3];
    through_loader = !(argc > 4 && !std::strcmp(argv[4], "--icd-direct"));
    installed_icd = argc > 4 && !std::strcmp(argv[4], "--installed");
    say("mode=native profile=%s path=%s\n", kind, !through_loader ? "icd-direct" :
        installed_icd ? "loader-installed" : "loader");
    HMODULE loader = LoadLibraryA(argv[1]);
    HMODULE icd = LoadLibraryA(argv[2]);
    if (!icd || !loader) { say("cannot load the ICD or the loader: %lu\n", GetLastError()); return 2; }
    const auto export_of = [](HMODULE module, const char *name) {
        FARPROC raw = GetProcAddress(module, name);
        PFN_vkVoidFunction typed = nullptr;
        static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
        std::memcpy(&typed, &raw, sizeof(typed));
        return typed;
    };
    icd_gipa = cast<PFN_vkGetInstanceProcAddr>(export_of(icd, "vk_icdGetInstanceProcAddr"));
    icd_physical_proc = cast<decltype(icd_physical_proc)>(
        export_of(icd, "vk_icdGetPhysicalDeviceProcAddr"));
    app_gipa = cast<PFN_vkGetInstanceProcAddr>(export_of(loader, "vkGetInstanceProcAddr"));
    query_priority = cast<PFN_query_priority>(
        export_of(icd, "osvgpu_vulkan_query_memory_priority"));
    if (!icd_gipa || !icd_physical_proc || !app_gipa) { say("missing exports\n"); return 2; }
#endif
    if (!std::strcmp(kind, "graphics")) profile = Profile::graphics;
    else if (!std::strcmp(kind, "compute")) profile = Profile::compute;
    else if (!std::strcmp(kind, "both")) profile = Profile::both;
    else if (std::strcmp(kind, "transfer-only")) { say("unknown profile %s\n", kind); return 2; }
    run();
    say("resource-gates binds=%u images=%u peak-live-allocations=%u\n", gated_binds,
        gated_images, static_cast<unsigned>(peak_allocations));
    finish();
}
