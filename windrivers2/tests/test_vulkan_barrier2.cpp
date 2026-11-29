// SPDX-License-Identifier: MIT
//
// The private vkCmdPipelineBarrier2 recorder: scopes per device profile,
// queue families, image layouts, atomic recording and ordered execution.
// The private event2 commands are tested in test_vulkan_events2.inc.
// Neither synchronization2 nor any of its commands is exposed, and the last
// section checks that.
//
// Offline fixture only. It links the ICD with controlled WDDM callbacks. A GPU
// packet is finished late, on another thread: Render only queues the copy, and
// the CPU event is set after the copy has been made. A queue that did not wait
// would submit the next packet early and read stale bytes.
#define VK_USE_PLATFORM_WIN32_KHR
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <dxgi1_2.h>
#include <d3d10.h>
#include <winternl.h>
#include <ntstatus.h>
#include "../include/osvgpu/spirv_graphics.h"
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fixture {
static const LUID luid{0x1234, 0};
static uint32_t adapter_features, adapter_features2;
alignas(8) static unsigned char command_buffer[65536];
static D3DDDI_ALLOCATIONLIST allocation_list[128];
static std::mutex allocation_lock;
static std::map<D3DKMT_HANDLE, unsigned char *> backings;
static std::atomic<unsigned> renders{0}, completed{0}, early_renders{0};
// Keeps the next CPU event unset, as a GPU that does not finish.
static std::atomic<bool> stall{false};
// Runs inside Render, before the packet is queued.
static std::function<void()> observer;

struct packet {
    unsigned char *from, *to;
    UINT bytes;
};
static packet queued;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 11;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    *info = {};
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = adapter_features;
    info->reserved = adapter_features2;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    args->hDevice = 22;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = 128;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    static std::atomic<D3DKMT_HANDLE> next{100};
    const D3DKMT_HANDLE handle = next++;
    args->pAllocationInfo[0].hAllocation = handle;
    std::lock_guard<std::mutex> guard(allocation_lock);
    backings[handle] = static_cast<unsigned char *>(
        const_cast<void *>(args->pAllocationInfo[0].pSystemMem));
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *)
{ return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    if (renders != completed) ++early_renders;
    ++renders;
    if (observer) observer();
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    queued = {};
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        std::lock_guard<std::mutex> guard(allocation_lock);
        queued = {backings.at(allocation_list[0].hAllocation) + copy.source_offset,
            backings.at(allocation_list[1].hAllocation) + copy.destination_offset,
            copy.bytes};
    }
    args->pNewCommandBuffer = command_buffer;
    args->pNewAllocationList = allocation_list;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->NewAllocationListSize = 128;
    return STATUS_SUCCESS;
}
// Waits for late copies before memory goes away, so that a queue which does not
// wait fails checks instead of faulting the test.
static void drain()
{
    for (unsigned i = 0; i < 500 && completed < renders; ++i) Sleep(2);
}
struct completion {
    packet work;
    HANDLE event;
};
static DWORD WINAPI complete_later(void *argument)
{
    auto *item = static_cast<completion *>(argument);
    Sleep(30);
    if (item->work.bytes) std::memcpy(item->work.to, item->work.from, item->work.bytes);
    ++completed;
    SetEvent(item->event);
    delete item;
    return 0;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    if (stall) return STATUS_SUCCESS;
    auto *item = new completion{queued, args->CpuEventHandle};
    HANDLE thread = CreateThread(nullptr, 0, complete_later, item, 0, nullptr);
    if (!thread) std::abort();
    CloseHandle(thread);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *) { return STATUS_UNSUCCESSFUL; }
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_SUCCESS; }
static bool adapter_at(void *, uint32_t index, LUID *out, bool *candidate, bool *)
{
    if (index) return false;
    *out = luid;
    *candidate = true;
    return true;
}
static NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }
} // namespace fixture

extern const osvgpu_wddm_calls fixture_wddm_calls{fixture::open_adapter,
    fixture::query_adapter, fixture::create_device, fixture::create_context,
    fixture::create_allocation, fixture::destroy_allocation, fixture::destroy_context,
    fixture::destroy_device, fixture::close_adapter, fixture::render, fixture::signal,
    fixture::lock, fixture::unlock};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
extern "C" void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2(
    VkCommandBuffer, const VkDependencyInfo *);
extern "C" void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(
    VkCommandBuffer, const VkDependencyInfo *);
extern "C" uint32_t osvgpu_vulkan_fixture_barrier2_record_count(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_barrier2_scope_matches(VkCommandBuffer, uint32_t,
    VkPipelineStageFlags2, VkPipelineStageFlags2, VkAccessFlags2, VkAccessFlags2,
    VkStructureType);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2_khr(
    VkQueue, uint32_t, const VkSubmitInfo2KHR *, VkFence);
#define EVENT2_PAIR(result, name, ...) \
    extern "C" VKAPI_ATTR result VKAPI_CALL osvgpu_vulkan_fixture_cmd_##name(__VA_ARGS__); \
    extern "C" VKAPI_ATTR result VKAPI_CALL osvgpu_vulkan_fixture_cmd_##name##_khr(__VA_ARGS__);
EVENT2_PAIR(void, set_event2, VkCommandBuffer, VkEvent, const VkDependencyInfo *)
EVENT2_PAIR(void, reset_event2, VkCommandBuffer, VkEvent, VkPipelineStageFlags2)
EVENT2_PAIR(void, wait_events2, VkCommandBuffer, uint32_t, const VkEvent *,
    const VkDependencyInfo *)
#undef EVENT2_PAIR
extern "C" uint32_t osvgpu_vulkan_fixture_record_count(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_event2_dependency_matches(VkCommandBuffer, uint32_t,
    uint32_t, const VkDependencyInfo *);
extern "C" bool osvgpu_vulkan_fixture_event2_reset_stage(VkCommandBuffer, uint32_t,
    VkPipelineStageFlags2 *);
extern "C" bool osvgpu_vulkan_fixture_dependency2_equal(const VkDependencyInfo *,
    const VkDependencyInfo *);
extern "C" bool osvgpu_vulkan_fixture_resource_live(VkDevice, VkBuffer, VkImage, VkEvent);
extern "C" void osvgpu_vulkan_fixture_fail_command_allocation_after(int);
extern "C" void osvgpu_vulkan_fixture_fail_layout_allocation_after(int);

namespace {

constexpr const char *barrier2_command = "vkCmdPipelineBarrier2KHR";
constexpr const char *marker2_command = "vkCmdWriteBufferMarker2AMD";

struct Tally { unsigned checks = 0, failed = 0; };
std::map<std::string, Tally> tallies;
unsigned total_failures = 0;

bool check(const char *command, bool ok, const std::string &what, int line)
{
    Tally &t = tallies[command];
    ++t.checks;
    if (!ok) {
        ++t.failed;
        if (t.failed <= 16) std::printf("FAIL command=%s line=%d: %s\n", command, line,
            what.c_str());
        ++total_failures;
    }
    return ok;
}
#define CHECK(command, condition) check(command, !!(condition), #condition, __LINE__)
#define NEED(condition) \
    do { if (!check("setup", !!(condition), #condition, __LINE__)) finish(); } while (0)

[[noreturn]] void finish()
{
    for (const auto &item : tallies)
        std::printf("command=%s checks=%u failed=%u result=%s\n", item.first.c_str(),
            item.second.checks, item.second.failed, item.second.failed ? "FAIL" : "pass");
    std::printf("summary failures=%u result=%s\n", total_failures,
        total_failures ? "FAIL" : "pass");
    std::fflush(stdout);
    // A failed run can leave driver objects live.
    TerminateProcess(GetCurrentProcess(), total_failures ? 1u : 0u);
    std::abort();
}

template <class T> T cast(PFN_vkVoidFunction raw)
{
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

PFN_vkGetInstanceProcAddr gipa;

#define DEVICE_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(CreateCommandPool) \
    X(DestroyCommandPool) X(AllocateCommandBuffers) X(FreeCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(ResetCommandPool) \
    X(CmdExecuteCommands) X(CmdCopyBuffer) X(CmdPipelineBarrier) X(CreateBuffer) \
    X(DestroyBuffer) X(GetBufferMemoryRequirements) X(AllocateMemory) X(FreeMemory) \
    X(BindBufferMemory) X(MapMemory) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(BindImageMemory)

enum class profile { transfer, graphics, draw, conditional, depth, compute };
const char *profile_name(profile p)
{
    static const char *names[] = {"transfer", "graphics", "draw", "conditional", "depth",
        "compute"};
    return names[static_cast<int>(p)];
}
constexpr unsigned bit(profile p) { return 1u << static_cast<int>(p); }
constexpr unsigned every = 63;
constexpr unsigned vertex_and_fragment = bit(profile::depth);
constexpr unsigned shaders_any = bit(profile::depth) | bit(profile::compute);

struct Buffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *data = nullptr;
};

struct Device {
    profile kind;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice handle = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
#define MEMBER(name) PFN_vk##name name = nullptr;
    DEVICE_FUNCTIONS(MEMBER)
#undef MEMBER

    const VkAllocationCallbacks *device_callbacks = nullptr;

    // Set by extension_rules: the whole extension list and feature chain of the
    // next device, whether its instance enables properties2, and a place for
    // vkCreateDevice's result. With the last set, a failed creation is kept.
    struct Request {
        std::vector<const char *> extensions;
        const void *chain = nullptr;
        bool properties2 = true;
        VkResult result = VK_SUCCESS;
    };
    static inline Request *request = nullptr;

    explicit Device(profile p, const VkAllocationCallbacks *pool_allocator = nullptr,
        const char *extension_name = nullptr,
        const VkAllocationCallbacks *device_allocator = nullptr,
        bool timeline = false) : kind(p), device_callbacks(device_allocator)
    {
        const uint32_t attachment = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
            OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK;
        fixture::adapter_features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
        fixture::adapter_features2 = 0;
        if (p != profile::transfer && p != profile::compute)
            fixture::adapter_features |= OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
        if (p == profile::draw || p == profile::conditional)
            fixture::adapter_features2 = attachment;
        if (p == profile::depth)
            fixture::adapter_features2 = attachment | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW |
                OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT;
        if (p == profile::compute)
            fixture::adapter_features2 = OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;

        const char *instance_extension =
            VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        instance_info.enabledExtensionCount = request && !request->properties2 ? 0 : 1;
        instance_info.ppEnabledExtensionNames = &instance_extension;
        NEED(cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"))(
            &instance_info, nullptr, &instance) == VK_SUCCESS);
        static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
            fixture::probe, nullptr};
        osvgpu_vulkan_set_discovery_backend(instance, &backend);
        uint32_t count = 1;
        NEED(cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"))(
            instance, &count, &physical) == VK_SUCCESS && count == 1);

        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue_info;
        VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
        conditional.conditionalRendering = VK_TRUE;
        const char *conditional_name = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
        if (p == profile::conditional) {
            info.pNext = &conditional;
            extension_name = conditional_name;
        }
        std::vector<const char *> enabled_extensions;
        if (extension_name) enabled_extensions.push_back(extension_name);
        VkPhysicalDeviceTimelineSemaphoreFeatures timeline_features{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
        timeline_features.timelineSemaphore = VK_TRUE;
        if (timeline) {
            info.pNext = &timeline_features;
            enabled_extensions.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
        }
        if (request) {
            enabled_extensions = request->extensions;
            info.pNext = request->chain;
        }
        info.enabledExtensionCount = static_cast<uint32_t>(enabled_extensions.size());
        info.ppEnabledExtensionNames = enabled_extensions.data();
        const VkResult created = cast<PFN_vkCreateDevice>(gipa(instance, "vkCreateDevice"))(
            physical, &info, device_allocator, &handle);
        if (request) {
            request->result = created;
            if (created != VK_SUCCESS) return;
        }
        NEED(created == VK_SUCCESS);
        const auto gdpa = cast<PFN_vkGetDeviceProcAddr>(gipa(instance, "vkGetDeviceProcAddr"));
#define LOAD(name) name = cast<PFN_vk##name>(gdpa(handle, "vk" #name)); NEED(name);
        DEVICE_FUNCTIONS(LOAD)
#undef LOAD
        GetDeviceQueue(handle, 0, 0, &queue);
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        NEED(CreateCommandPool(handle, &pool_info, pool_allocator, &pool) == VK_SUCCESS);
        pool_callbacks = pool_allocator;
    }
    const VkAllocationCallbacks *pool_callbacks = nullptr;

    ~Device()
    {
        if (handle) {
            DestroyCommandPool(handle, pool, pool_callbacks);
            DestroyDevice(handle, device_callbacks);
        }
        cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"))(instance, nullptr);
    }

    VkCommandBuffer begin(VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
    {
        VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool;
        allocate.level = level;
        allocate.commandBufferCount = 1;
        VkCommandBuffer out = VK_NULL_HANDLE;
        NEED(AllocateCommandBuffers(handle, &allocate, &out) == VK_SUCCESS);
        VkCommandBufferInheritanceInfo inheritance{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        info.pInheritanceInfo = &inheritance;
        NEED(BeginCommandBuffer(out, &info) == VK_SUCCESS);
        return out;
    }
    void release(VkCommandBuffer buffer) { FreeCommandBuffers(handle, pool, 1, &buffer); }
    VkResult submit(VkCommandBuffer buffer)
    {
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &buffer;
        return QueueSubmit(queue, 1, &info, VK_NULL_HANDLE);
    }
    VkResult submit2(VkCommandBuffer buffer)
    {
        VkCommandBufferSubmitInfo command{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        command.commandBuffer = buffer;
        command.deviceMask = 1;
        VkSubmitInfo2 info{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        info.commandBufferInfoCount = 1;
        info.pCommandBufferInfos = &command;
        return osvgpu_vulkan_fixture_queue_submit2_khr(queue, 1, &info, VK_NULL_HANDLE);
    }
    VkDeviceMemory memory_for(const VkMemoryRequirements &requirements)
    {
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = requirements.size;
        VkDeviceMemory out = VK_NULL_HANDLE;
        NEED(AllocateMemory(handle, &info, nullptr, &out) == VK_SUCCESS);
        return out;
    }
    Buffer buffer()
    {
        Buffer out;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = 4096;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        NEED(CreateBuffer(handle, &info, nullptr, &out.handle) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        GetBufferMemoryRequirements(handle, out.handle, &requirements);
        out.memory = memory_for(requirements);
        NEED(BindBufferMemory(handle, out.handle, out.memory, 0) == VK_SUCCESS);
        void *mapped = nullptr;
        NEED(MapMemory(handle, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        out.data = static_cast<unsigned char *>(mapped);
        std::memset(out.data, 0, 4096);
        return out;
    }
    void destroy(Buffer &item)
    {
        fixture::drain();
        DestroyBuffer(handle, item.handle, nullptr);
        FreeMemory(handle, item.memory, nullptr);
    }
    VkImage image(VkDeviceMemory &memory)
    {
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8_UNORM;
        info.extent = {8, 4, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_1_BIT;
        info.tiling = VK_IMAGE_TILING_LINEAR;
        info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        VkImage out = VK_NULL_HANDLE;
        NEED(CreateImage(handle, &info, nullptr, &out) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        GetImageMemoryRequirements(handle, out, &requirements);
        memory = memory_for(requirements);
        NEED(BindImageMemory(handle, out, memory, 0) == VK_SUCCESS);
        return out;
    }
};

struct Scope {
    VkPipelineStageFlags2 src_stage, dst_stage;
    VkAccessFlags2 src_access, dst_access;
};

VkMemoryBarrier2 memory2(const Scope &s)
{
    VkMemoryBarrier2 out{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    out.srcStageMask = s.src_stage;
    out.dstStageMask = s.dst_stage;
    out.srcAccessMask = s.src_access;
    out.dstAccessMask = s.dst_access;
    return out;
}

void record_memory2(VkCommandBuffer buffer, const std::vector<VkMemoryBarrier2> &barriers,
    bool khr = true)
{
    VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.memoryBarrierCount = static_cast<uint32_t>(barriers.size());
    info.pMemoryBarriers = barriers.data();
    (khr ? osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr :
        osvgpu_vulkan_fixture_cmd_pipeline_barrier2)(buffer, &info);
}

// Records one memory barrier with the same scope on both sides, or on one side
// with an empty-access transfer scope on the other. Returns what
// vkEndCommandBuffer says, and checks that the record matches it.
VkResult try_scope(Device &device, const Scope &scope, const char *what, int line,
    bool khr = true)
{
    VkCommandBuffer buffer = device.begin();
    record_memory2(buffer, {memory2(scope)}, khr);
    const uint32_t records = osvgpu_vulkan_fixture_barrier2_record_count(buffer);
    const bool exact = records == 1 && osvgpu_vulkan_fixture_barrier2_scope_matches(buffer, 0,
        scope.src_stage, scope.dst_stage, scope.src_access, scope.dst_access,
        VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    const VkResult result = device.EndCommandBuffer(buffer);
    const std::string where = std::string(what) + " on " + profile_name(device.kind);
    check(barrier2_command, result == VK_SUCCESS ? exact : !records,
        "record matches the result: " + where, line);
    check(barrier2_command, result == VK_SUCCESS || result == VK_ERROR_INITIALIZATION_FAILED,
        "a refused scope is not reported as out of memory: " + where, line);
    device.release(buffer);
    return result;
}

struct Case {
    const char *name;
    VkPipelineStageFlags2 stage;
    VkAccessFlags2 access;
    unsigned profiles; // where the scope is accepted
};

#define S(x) VK_PIPELINE_STAGE_2_##x##_BIT
#define A(x) VK_ACCESS_2_##x##_BIT
const Case cases[] = {
    {"none with memory access", VK_PIPELINE_STAGE_2_NONE, A(MEMORY_READ) | A(MEMORY_WRITE), every},
    {"copy read and write", S(COPY), A(TRANSFER_READ) | A(TRANSFER_WRITE), every},
    {"blit and resolve", S(BLIT) | S(RESOLVE), A(TRANSFER_READ) | A(TRANSFER_WRITE), every},
    {"clear write", S(CLEAR), A(TRANSFER_WRITE), every},
    {"clear read", S(CLEAR), A(TRANSFER_READ), 0},
    {"host", S(HOST), A(HOST_READ) | A(HOST_WRITE), every},
    {"all commands host read", S(ALL_COMMANDS), A(HOST_READ), 0},
    {"host with transfer", S(HOST) | S(COPY), A(HOST_WRITE) | A(TRANSFER_READ), every},
    {"transfer shader read", S(ALL_TRANSFER), A(SHADER_READ), 0},
    {"index input", S(INDEX_INPUT), A(INDEX_READ), vertex_and_fragment},
    {"index input attribute read", S(INDEX_INPUT), A(VERTEX_ATTRIBUTE_READ), 0},
    {"attribute input", S(VERTEX_ATTRIBUTE_INPUT), A(VERTEX_ATTRIBUTE_READ), vertex_and_fragment},
    {"attribute input index read", S(VERTEX_ATTRIBUTE_INPUT), A(INDEX_READ), 0},
    {"both input parts", S(INDEX_INPUT) | S(VERTEX_ATTRIBUTE_INPUT),
        A(INDEX_READ) | A(VERTEX_ATTRIBUTE_READ), vertex_and_fragment},
    {"vertex input", S(VERTEX_INPUT), A(INDEX_READ) | A(VERTEX_ATTRIBUTE_READ), vertex_and_fragment},
    {"pre-rasterization uniform", S(PRE_RASTERIZATION_SHADERS), A(UNIFORM_READ), vertex_and_fragment},
    {"pre-rasterization storage", S(PRE_RASTERIZATION_SHADERS),
        A(SHADER_STORAGE_READ) | A(SHADER_STORAGE_WRITE), vertex_and_fragment},
    {"pre-rasterization index read", S(PRE_RASTERIZATION_SHADERS), A(INDEX_READ), 0},
    {"fragment sampled read", S(FRAGMENT_SHADER), A(SHADER_SAMPLED_READ), vertex_and_fragment},
    {"compute sampled read", S(COMPUTE_SHADER), A(SHADER_SAMPLED_READ), bit(profile::compute)},
    {"compute storage", S(COMPUTE_SHADER), A(SHADER_STORAGE_READ) | A(SHADER_STORAGE_WRITE),
        bit(profile::compute)},
    {"all commands storage write", S(ALL_COMMANDS), A(SHADER_STORAGE_WRITE), shaders_any},
    {"all commands sampled read", S(ALL_COMMANDS), A(SHADER_SAMPLED_READ), shaders_any},
    {"copy storage read", S(COPY), A(SHADER_STORAGE_READ), 0},
    {"color attachment", S(COLOR_ATTACHMENT_OUTPUT),
        A(COLOR_ATTACHMENT_READ) | A(COLOR_ATTACHMENT_WRITE), vertex_and_fragment},
    {"fragment color read stays refused", S(FRAGMENT_SHADER), A(COLOR_ATTACHMENT_READ), 0},
    {"depth tests", S(EARLY_FRAGMENT_TESTS) | S(LATE_FRAGMENT_TESTS),
        A(DEPTH_STENCIL_ATTACHMENT_READ) | A(DEPTH_STENCIL_ATTACHMENT_WRITE), vertex_and_fragment},
    {"input attachment", S(FRAGMENT_SHADER), A(INPUT_ATTACHMENT_READ), vertex_and_fragment},
    {"draw indirect", S(DRAW_INDIRECT), A(INDIRECT_COMMAND_READ),
        bit(profile::draw) | bit(profile::conditional) | bit(profile::depth) | bit(profile::compute)},
    {"all graphics indirect", S(ALL_GRAPHICS), A(INDIRECT_COMMAND_READ),
        bit(profile::draw) | bit(profile::conditional) | bit(profile::depth)},
    {"all graphics transfer", S(ALL_GRAPHICS), A(TRANSFER_READ), 0},
    {"conditional rendering", VK_PIPELINE_STAGE_2_CONDITIONAL_RENDERING_BIT_EXT,
        VK_ACCESS_2_CONDITIONAL_RENDERING_READ_BIT_EXT, bit(profile::conditional)},
    {"tessellation control", S(TESSELLATION_CONTROL_SHADER), 0, 0},
    {"geometry", S(GEOMETRY_SHADER), 0, 0},
    {"acceleration structure stage", VK_PIPELINE_STAGE_2_ACCELERATION_STRUCTURE_BUILD_BIT_KHR, 0, 0},
    {"unknown stage bit", 1ull << 62, 0, 0},
    {"descriptor buffer access", S(ALL_COMMANDS), VK_ACCESS_2_DESCRIPTOR_BUFFER_READ_BIT_EXT, 0},
    {"unknown access bit", S(ALL_COMMANDS), 1ull << 62, 0},
    {"memory bits beside an unknown one", S(ALL_COMMANDS), A(MEMORY_READ) | (1ull << 62), 0},
};

void profile_cases(Device &device)
{
    unsigned accepted = 0;
    for (const Case &item : cases) {
        const bool expected = item.profiles & bit(device.kind);
        // Each side alone, so that a refusal cannot hide behind the other.
        const Scope as_source{item.stage, S(ALL_TRANSFER), item.access, 0};
        const Scope as_destination{S(ALL_TRANSFER), item.stage, 0, item.access};
        for (const Scope &scope : {as_source, as_destination}) {
            const VkResult result = try_scope(device, scope, item.name, __LINE__);
            check(barrier2_command, (result == VK_SUCCESS) == expected,
                std::string(expected ? "accepted: " : "refused: ") + item.name + " on " +
                    profile_name(device.kind), __LINE__);
            accepted += result == VK_SUCCESS;
        }
    }
    // The core name records the same thing.
    CHECK("vkCmdPipelineBarrier2", try_scope(device, {S(COPY), S(HOST), A(TRANSFER_WRITE),
        A(HOST_READ)}, "core name", __LINE__, false) == VK_SUCCESS);
    std::printf("profile=%s scope-cases=%u accepted-sides=%u\n", profile_name(device.kind),
        static_cast<unsigned>(sizeof(cases) / sizeof(cases[0])), accepted);
}

// For stages and accesses that both commands can name, vkCmdPipelineBarrier2
// accepts exactly what vkCmdPipelineBarrier accepts on the same device.
void legacy_parity(Device &device)
{
    static const VkPipelineStageFlags stages[] = {0x1, 0x2, 0x4, 0x8, 0x10, 0x20, 0x40,
        0x80, 0x100, 0x200, 0x400, 0x800, 0x1000, 0x2000, 0x4000, 0x8000, 0x10000,
        VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT};
    std::vector<VkAccessFlags> accesses{0, VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT};
    for (unsigned i = 0; i <= 16; ++i) accesses.push_back(1u << i);
    unsigned compared = 0, accepted = 0, differences = 0;
    for (VkPipelineStageFlags stage : stages)
        for (VkAccessFlags access : accesses) {
            VkCommandBuffer buffer = device.begin();
            VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
            barrier.srcAccessMask = barrier.dstAccessMask = access;
            device.CmdPipelineBarrier(buffer, stage, stage, 0, 1, &barrier, 0, nullptr,
                0, nullptr);
            const bool legacy = device.EndCommandBuffer(buffer) == VK_SUCCESS;
            device.release(buffer);
            const bool two = try_scope(device, {stage, stage, access, access}, "parity",
                __LINE__) == VK_SUCCESS;
            ++compared;
            accepted += two;
            if (two != legacy) {
                if (++differences <= 6)
                    std::printf("parity difference profile=%s stage=0x%x access=0x%x "
                        "legacy=%d barrier2=%d\n", profile_name(device.kind), stage, access,
                        legacy, two);
            }
        }
    check(barrier2_command, !differences, std::string("parity with vkCmdPipelineBarrier on ") +
        profile_name(device.kind), __LINE__);
    CHECK(barrier2_command, accepted > 0 && accepted < compared);
    std::printf("profile=%s parity-pairs=%u accepted=%u differences=%u\n",
        profile_name(device.kind), compared, accepted, differences);
}

void queue_families_and_layouts(Device &device)
{
    Buffer buffer = device.buffer();
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImage image = device.image(image_memory);
    const uint32_t ignored = VK_QUEUE_FAMILY_IGNORED, external = VK_QUEUE_FAMILY_EXTERNAL,
        foreign = VK_QUEUE_FAMILY_FOREIGN_EXT;
    const struct { uint32_t from, to; bool accepted; } families[] = {
        {ignored, ignored, true}, {0, 0, true}, {0, ignored, false}, {ignored, 0, false},
        {0, 1, false}, {1, 0, false}, {1, 1, false}, {external, 0, false},
        {0, external, false}, {foreign, 0, false}};

    VkBufferMemoryBarrier2 buffer_barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    buffer_barrier.srcStageMask = buffer_barrier.dstStageMask = S(COPY);
    buffer_barrier.buffer = buffer.handle;
    buffer_barrier.size = VK_WHOLE_SIZE;
    VkImageMemoryBarrier2 image_barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    image_barrier.srcStageMask = image_barrier.dstStageMask = S(COPY);
    image_barrier.image = image;
    image_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    image_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    image_barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    const auto record = [&](bool use_image) {
        VkCommandBuffer commands = device.begin();
        VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        if (use_image) {
            info.imageMemoryBarrierCount = 1;
            info.pImageMemoryBarriers = &image_barrier;
        } else {
            info.bufferMemoryBarrierCount = 1;
            info.pBufferMemoryBarriers = &buffer_barrier;
        }
        osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(commands, &info);
        const bool one = osvgpu_vulkan_fixture_barrier2_record_count(commands) == 1;
        const VkResult result = device.EndCommandBuffer(commands);
        CHECK(barrier2_command, (result == VK_SUCCESS) == one);
        device.release(commands);
        return result == VK_SUCCESS;
    };
    for (const auto &item : families) {
        buffer_barrier.srcQueueFamilyIndex = image_barrier.srcQueueFamilyIndex = item.from;
        buffer_barrier.dstQueueFamilyIndex = image_barrier.dstQueueFamilyIndex = item.to;
        CHECK(barrier2_command, record(false) == item.accepted);
        CHECK(barrier2_command, record(true) == item.accepted);
    }
    image_barrier.srcQueueFamilyIndex = image_barrier.dstQueueFamilyIndex = ignored;

    // Equal layouts: no transition, whatever the value.
    for (VkImageLayout layout : {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PREINITIALIZED,
            VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
            VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL}) {
        image_barrier.oldLayout = image_barrier.newLayout = layout;
        check(barrier2_command, record(true), "equal layouts " + std::to_string(layout),
            __LINE__);
    }
    // Transitions this driver cannot track stay refused, among them the two
    // layouts that synchronization2 itself adds. They block the extension.
    for (VkImageLayout layout : {VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_PREINITIALIZED,
            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_ATTACHMENT_OPTIMAL,
            VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL}) {
        image_barrier.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        image_barrier.newLayout = layout;
        check(barrier2_command, !record(true), "new layout " + std::to_string(layout),
            __LINE__);
    }

    // The tracked layout follows queue order, across command buffers,
    // secondaries and submissions. A refused submission changes nothing and
    // gives the GPU no work.
    Buffer other = device.buffer();
    const auto stream = [&](const std::vector<std::pair<VkImageLayout, VkImageLayout>> &steps,
            VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY) {
        VkCommandBuffer commands = device.begin(level);
        const VkBufferCopy region{0, 0, 256};
        device.CmdCopyBuffer(commands, buffer.handle, other.handle, 1, &region);
        for (const auto &step : steps) {
            image_barrier.oldLayout = step.first;
            image_barrier.newLayout = step.second;
            VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            info.imageMemoryBarrierCount = 1;
            info.pImageMemoryBarriers = &image_barrier;
            osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(commands, &info);
        }
        CHECK(barrier2_command, device.EndCommandBuffer(commands) == VK_SUCCESS);
        return commands;
    };
    const auto general = VK_IMAGE_LAYOUT_GENERAL;
    const auto source = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const auto destination = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    CHECK(barrier2_command, device.submit(stream({{VK_IMAGE_LAYOUT_UNDEFINED, destination},
        {destination, source}})) == VK_SUCCESS);
    unsigned before = fixture::renders;
    CHECK(barrier2_command, device.submit(stream({{destination, general}})) ==
        VK_ERROR_INITIALIZATION_FAILED);
    // The first step is good, the second is not: neither is kept.
    CHECK(barrier2_command, device.submit(stream({{source, general}, {source, destination}})) ==
        VK_ERROR_INITIALIZATION_FAILED);
    CHECK(barrier2_command, fixture::renders == before);
    // Equal layouts neither need to match the tracked one nor replace it.
    CHECK(barrier2_command, device.submit(stream({{general, general},
        {VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
        {source, destination}})) == VK_SUCCESS);
    VkCommandBuffer secondary = stream({{destination, general}},
        VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    VkCommandBuffer primary = device.begin();
    device.CmdExecuteCommands(primary, 1, &secondary);
    image_barrier.oldLayout = general;
    image_barrier.newLayout = source;
    VkDependencyInfo info{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    info.imageMemoryBarrierCount = 1;
    info.pImageMemoryBarriers = &image_barrier;
    osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(primary, &info);
    CHECK(barrier2_command, device.EndCommandBuffer(primary) == VK_SUCCESS);
    CHECK("vkQueueSubmit2KHR", device.submit2(primary) == VK_SUCCESS);
    CHECK(barrier2_command, device.submit(stream({{source, general}})) == VK_SUCCESS);

    device.DestroyImage(device.handle, image, nullptr);
    device.FreeMemory(device.handle, image_memory, nullptr);
    device.destroy(other);
    device.destroy(buffer);
}

// A dependency is recorded whole or not at all, whichever check refuses it.
void atomic_recording(Device &device)
{
    const VkMemoryBarrier2 good = memory2({S(COPY), S(COPY), A(TRANSFER_WRITE),
        A(TRANSFER_READ)});
    // Well formed for synchronization2; this profile has no vertex shader.
    const VkMemoryBarrier2 profile_refused = memory2({S(VERTEX_SHADER), S(COPY),
        A(SHADER_READ), 0});
    // Refused by the synchronization2 pairing.
    const VkMemoryBarrier2 pairing_refused = memory2({S(CLEAR), S(COPY), A(TRANSFER_READ), 0});
    for (const VkMemoryBarrier2 &bad : {profile_refused, pairing_refused})
        for (unsigned position = 0; position < 3; ++position) {
            std::vector<VkMemoryBarrier2> list(3, good);
            list[position] = bad;
            VkCommandBuffer commands = device.begin();
            record_memory2(commands, {good});
            record_memory2(commands, list);
            CHECK(barrier2_command, osvgpu_vulkan_fixture_barrier2_record_count(commands) == 1);
            record_memory2(commands, {good});
            CHECK(barrier2_command, osvgpu_vulkan_fixture_barrier2_record_count(commands) == 1);
            CHECK(barrier2_command, device.EndCommandBuffer(commands) ==
                VK_ERROR_INITIALIZATION_FAILED);
            const unsigned before = fixture::renders;
            CHECK(barrier2_command, device.submit(commands) == VK_ERROR_INITIALIZATION_FAILED);
            CHECK(barrier2_command, fixture::renders == before);
            device.release(commands);
        }
}

struct failing_allocator {
    int remaining = -1;
    int live = 0;
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<failing_allocator *>(user);
        if (!self->remaining) return nullptr;
        if (self->remaining > 0) --self->remaining;
        void *out = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (out) ++self->live;
        return out;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t,
        VkSystemAllocationScope) { return nullptr; }
    static void VKAPI_CALL release(void *user, void *memory)
    {
        if (!memory) return;
        --static_cast<failing_allocator *>(user)->live;
        _aligned_free(memory);
    }
};

// A real allocation failure is still out of host memory, at every point.
void allocation_failures()
{
    failing_allocator state;
    const VkAllocationCallbacks callbacks{&state, failing_allocator::allocate,
        failing_allocator::reallocate, failing_allocator::release, nullptr, nullptr};
    unsigned failures = 0;
    {
        Device device(profile::transfer, &callbacks);
        const VkMemoryBarrier2 good = memory2({S(COPY), S(COPY), A(TRANSFER_WRITE),
            A(TRANSFER_READ)});
        for (int allowed = 0; allowed < 32; ++allowed) {
            VkCommandBuffer commands = device.begin();
            state.remaining = allowed;
            record_memory2(commands, {good, good, good});
            const bool injected = !state.remaining;
            state.remaining = -1;
            const uint32_t records = osvgpu_vulkan_fixture_barrier2_record_count(commands);
            const VkResult result = device.EndCommandBuffer(commands);
            device.release(commands);
            if (result == VK_SUCCESS) {
                CHECK(barrier2_command, records == 3);
                break;
            }
            CHECK(barrier2_command, injected && !records &&
                result == VK_ERROR_OUT_OF_HOST_MEMORY);
            NEED(device.ResetCommandPool(device.handle, device.pool, 0) == VK_SUCCESS);
            ++failures;
        }
    }
    CHECK(barrier2_command, failures >= 2 && !state.live);
    std::printf("allocation-failure-points=%u live-after=%d\n", failures, state.live);
}

// copy A to B, barrier, copy B to C: C holds A only if the first packet was
// finished before the second was submitted.
void ordered_execution(Device &device)
{
    Buffer a = device.buffer(), b = device.buffer(), c = device.buffer();
    const VkBufferCopy region{0, 0, 4096};
    const Scope between{S(COPY), S(COPY), A(TRANSFER_WRITE), A(TRANSFER_READ)};
    const Scope to_host{S(COPY), S(HOST), A(TRANSFER_WRITE), A(HOST_READ)};
    const auto chain = [&](VkCommandBuffer commands, VkCommandBuffer barrier_in_secondary) {
        device.CmdCopyBuffer(commands, a.handle, b.handle, 1, &region);
        if (barrier_in_secondary) device.CmdExecuteCommands(commands, 1, &barrier_in_secondary);
        else record_memory2(commands, {memory2(between)});
        device.CmdCopyBuffer(commands, b.handle, c.handle, 1, &region);
        record_memory2(commands, {memory2(to_host)});
        CHECK(barrier2_command, device.EndCommandBuffer(commands) == VK_SUCCESS);
    };
    VkCommandBuffer secondary = device.begin(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    record_memory2(secondary, {memory2(between)});
    CHECK(barrier2_command, device.EndCommandBuffer(secondary) == VK_SUCCESS);
    unsigned seed = 3;
    for (VkCommandBuffer inner : {VkCommandBuffer{VK_NULL_HANDLE}, secondary})
        for (bool use_submit2 : {false, true}) {
            seed += 17;
            std::memset(a.data, static_cast<int>(seed), 4096);
            std::memset(b.data, 0, 4096);
            std::memset(c.data, 0, 4096);
            VkCommandBuffer commands = device.begin();
            chain(commands, inner);
            const unsigned first = fixture::renders;
            // At the second packet the first one's bytes have landed.
            fixture::observer = [&] {
                if (fixture::renders == first + 2)
                    CHECK(barrier2_command, !std::memcmp(a.data, b.data, 4096));
            };
            const VkResult result = use_submit2 ? device.submit2(commands) :
                device.submit(commands);
            fixture::observer = nullptr;
            CHECK(barrier2_command, result == VK_SUCCESS);
            // The submission has returned, so the host may read now.
            CHECK(barrier2_command, fixture::renders == first + 2 &&
                fixture::completed == first + 2 && !std::memcmp(a.data, c.data, 4096));
            device.release(commands);
        }
    CHECK(barrier2_command, !fixture::early_renders);

    // A first packet that never finishes: nothing after the barrier runs.
    std::memset(b.data, 0, 4096);
    std::memset(c.data, 0, 4096);
    VkCommandBuffer commands = device.begin();
    chain(commands, VK_NULL_HANDLE);
    const unsigned first = fixture::renders;
    fixture::stall = true;
    CHECK(barrier2_command, device.submit(commands) == VK_ERROR_DEVICE_LOST);
    CHECK(barrier2_command, fixture::renders == first + 1 && !c.data[0]);
    CHECK(barrier2_command, device.submit(commands) == VK_ERROR_DEVICE_LOST);
    CHECK(barrier2_command, fixture::renders == first + 1);
    fixture::stall = false;
    ++fixture::completed; // the stalled packet is abandoned with the device
    std::printf("ordered-renders=%u early-renders=%u\n",
        static_cast<unsigned>(fixture::renders), static_cast<unsigned>(fixture::early_renders));
    device.release(commands);
    device.destroy(a);
    device.destroy(b);
    device.destroy(c);
}

// These devices do not enable VK_KHR_synchronization2: their device lookup
// resolves none of it, and the core 1.3 names never resolve. The extension and
// feature are offered with graphics, where instance lookup finds the KHR names.
void not_exposed(Device &device)
{
    const bool offered = device.kind != profile::transfer &&
        device.kind != profile::compute;
    const auto gdpa = cast<PFN_vkGetDeviceProcAddr>(gipa(device.instance, "vkGetDeviceProcAddr"));
    const struct { const char *command, *name; } names[] = {
        {barrier2_command, "vkCmdPipelineBarrier2KHR"},
        {"vkCmdPipelineBarrier2", "vkCmdPipelineBarrier2"},
        {marker2_command, "vkCmdWriteBufferMarker2AMD"},
        {"vkQueueSubmit2KHR", "vkQueueSubmit2KHR"}};
    for (const auto &item : names)
        check(item.command, !gdpa(device.handle, item.name) &&
            !gipa(device.instance, item.name) ==
                (!offered || (!std::strstr(item.name, "KHR") &&
                    !std::strstr(item.name, "AMD"))),
            std::string("unresolved: ") + item.name + " on " + profile_name(device.kind),
            __LINE__);
    const auto enumerate = cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gipa(device.instance, "vkEnumerateDeviceExtensionProperties"));
    uint32_t count = 0;
    NEED(enumerate(device.physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(count);
    NEED(enumerate(device.physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
    bool listed = false;
    for (const auto &extension : extensions)
        listed = listed ||
            !std::strcmp(extension.extensionName, VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
    CHECK(barrier2_command, listed == offered);
    const auto features2 = cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        gipa(device.instance, "vkGetPhysicalDeviceFeatures2KHR"));
    NEED(features2);
    VkPhysicalDeviceSynchronization2Features sync2{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SYNCHRONIZATION_2_FEATURES};
    sync2.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = &sync2;
    features2(device.physical, &features);
    CHECK(barrier2_command, !sync2.synchronization2 == !offered);
}

#include "test_vulkan_events2.inc"
#include "test_vulkan_sync2_extension.inc"

} // namespace

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::printf("mode=offline-fixture\n");
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    for (profile kind : {profile::transfer, profile::graphics, profile::draw,
            profile::conditional, profile::depth, profile::compute}) {
        Device device(kind);
        not_exposed(device);
        profile_cases(device);
        legacy_parity(device);
    }
    {
        // Linear transfer images need maintenance1.
        Device device(profile::transfer, nullptr, VK_KHR_MAINTENANCE_1_EXTENSION_NAME);
        queue_families_and_layouts(device);
    }
    {
        Device device(profile::transfer);
        atomic_recording(device);
    }
    allocation_failures();
    {
        // Last: the stalled packet loses the device.
        Device device(profile::transfer);
        ordered_execution(device);
    }
    event2_tests();
    extension_rules();
    finish();
}
