// SPDX-License-Identifier: MIT
//
// Events, query pools, render area granularity, and the synchronization and
// profiling names this driver must not resolve, on the graphics-capable device.
//
//   test_vulkan_events_queries.exe native <vulkan-1.dll> <icd.dll>
//       [--installed [--events-only]]
//   test_vulkan_events_queries_fixture.exe [--events-only]
//
// With --installed the loader selects the installed driver, with no direct
// driver loading; <icd.dll> must then be that driver's file. --events-only runs
// the host event commands and their queue effects alone: no buffers or memory,
// and no invalid input. It is the run that qualifies the five host commands.
//
// "native" needs an adapter whose miniport was built with the internal SPIR-V
// submit and buffer copy switches. It gives the loader the ICD with
// VK_LUNARG_direct_driver_loading in exclusive mode. vertex.spv, fragment.spv
// (from tests/spirv) and, next to the ICD, the shader compiler are needed.
//
// The fixture links the ICD with controlled WDDM callbacks: Render performs
// buffer copies and lets the test look at event states between two GPU
// commands of one submission. It also has a section with INVALID usage that
// shows what the driver does instead of hanging; no command is claimed from it.
//
// Copies are 4 KiB at offset zero. Every other assertion uses valid usage.
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_WDDM_FIXTURE
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <dxgi1_2.h>
#include <d3d10.h>
#include <winternl.h>
#include <ntstatus.h>
#include "../include/osvgpu/spirv_graphics.h"
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#else
#define VK_NO_PROTOTYPES
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef OSVGPU_WDDM_FIXTURE
namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
static std::mutex allocation_lock;
static std::map<D3DKMT_HANDLE, unsigned char *> backings;
static std::atomic<unsigned> renders{0}, copies{0}, draws{0};
// Runs inside Render, between the GPU commands of a submission.
static std::function<void(UINT)> observer;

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
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY |
        OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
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
    args->AllocationListSize = 16;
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
{
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    ++renders;
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    const UINT operation = header[3];
    if (operation == OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        std::lock_guard<std::mutex> guard(allocation_lock);
        std::memcpy(backings.at(allocation_list[1].hAllocation) + copy.destination_offset,
            backings.at(allocation_list[0].hAllocation) + copy.source_offset, copy.bytes);
        ++copies;
    } else if (operation == OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS) {
        ++draws;
    }
    if (observer) observer(operation);
    args->pNewCommandBuffer = command_buffer;
    args->pNewAllocationList = allocation_list;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->NewAllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    SetEvent(args->CpuEventHandle);
    return STATUS_SUCCESS;
}
// The attachment readback maps the image's allocation.
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    if (observer) observer(0);
    std::lock_guard<std::mutex> guard(allocation_lock);
    args->pData = backings.at(args->hAllocation);
    return STATUS_SUCCESS;
}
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
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(
    VkInstance, const char *);
#endif

namespace {

HANDLE trace_file = INVALID_HANDLE_VALUE;

__attribute__((format(printf, 1, 2))) void say(const char *format, ...)
{
    char line[1024];
    va_list arguments;
    va_start(arguments, format);
    const int length = std::vsnprintf(line, sizeof(line), format, arguments);
    va_end(arguments);
    if (length <= 0) return;
    std::fputs(line, stdout);
    std::fflush(stdout);
    if (trace_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        const DWORD bytes = static_cast<DWORD>(std::strlen(line));
        WriteFile(trace_file, line, bytes, &written, nullptr);
    }
}

struct Tally { unsigned checks = 0, failed = 0; };
std::map<std::string, Tally> tallies;
unsigned total_failures = 0;

bool check(const char *command, bool ok, const char *what, int line)
{
    Tally &t = tallies[command];
    ++t.checks;
    if (!ok) {
        ++t.failed;
        // A broken driver can fail the same check thousands of times.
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
    std::fflush(stdout);
    // Skip DLL unload: a failed run can leave driver objects live.
    TerminateProcess(GetCurrentProcess(), total_failures ? 1u : 0u);
    std::abort();
}

void section(const char *name) { say("section=%s\n", name); }

// Thread-safe allocation callbacks that count live blocks and can fail the
// n-th following allocation. With "recycle", a freed block is handed to the
// next request of the same size, so an object created after a destroy gets the
// same address, and with it the same handle value.
struct Allocator {
    struct Header { size_t size, offset; };
    std::mutex lock;
    std::map<size_t, std::vector<void *>> cache;
    std::atomic<long> live{0}, total{0}, fail_after{-1};
    bool recycle = false;
    VkAllocationCallbacks callbacks{};
    explicit Allocator(bool reuse = false) : recycle(reuse)
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
    ~Allocator()
    {
        for (auto &list : cache)
            for (void *p : list.second) _aligned_free(raw(p));
    }
    static Header *header(void *p) { return static_cast<Header *>(p) - 1; }
    static void *raw(void *p) { return static_cast<char *>(p) - header(p)->offset; }
    bool should_fail()
    {
        long current = fail_after.load();
        if (current < 0) return false;
        if (current == 0) return true;
        fail_after.store(current - 1);
        return false;
    }
    static void *VKAPI_CALL allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Allocator *>(user);
        if (self->should_fail()) return nullptr;
        std::lock_guard<std::mutex> guard(self->lock);
        if (self->recycle) {
            auto &list = self->cache[size];
            if (!list.empty()) {
                void *p = list.back();
                list.pop_back();
                ++self->live;
                ++self->total;
                return p;
            }
        }
        const size_t align = alignment < 64 ? 64 : alignment;
        char *block = static_cast<char *>(_aligned_malloc(size + align, align));
        if (!block) return nullptr;
        void *p = block + align;
        header(p)->size = size;
        header(p)->offset = align;
        ++self->live;
        ++self->total;
        return p;
    }
    static void *VKAPI_CALL reallocate(void *user, void *original, size_t size,
        size_t alignment, VkSystemAllocationScope scope)
    {
        if (!original) return allocate(user, size, alignment, scope);
        if (!size) { release(user, original); return nullptr; }
        void *p = allocate(user, size, alignment, scope);
        if (!p) return nullptr;
        std::memcpy(p, original, header(original)->size < size ? header(original)->size : size);
        release(user, original);
        return p;
    }
    static void VKAPI_CALL release(void *user, void *p)
    {
        if (!p) return;
        auto *self = static_cast<Allocator *>(user);
        std::lock_guard<std::mutex> guard(self->lock);
        --self->live;
        // Poison the contents: a stale read is visible.
        std::memset(p, 0xdd, header(p)->size);
        if (self->recycle) self->cache[header(p)->size].push_back(p);
        else _aligned_free(raw(p));
    }
};

PFN_vkGetInstanceProcAddr app_gipa; // the loader, or the ICD in the fixture
PFN_vkGetInstanceProcAddr icd_gipa;
PFN_vkVoidFunction (VKAPI_CALL *icd_physical_proc)(VkInstance, const char *);
bool through_loader = false;
// With --installed the loader selects the driver: no direct driver loading.
bool installed_driver = false;
bool events_only = false;

template <class T> T cast(PFN_vkVoidFunction raw)
{
    T typed = nullptr;
    static_assert(sizeof(typed) == sizeof(raw), "function pointer size");
    std::memcpy(&typed, &raw, sizeof(typed));
    return typed;
}

template <class T> uint64_t handle_of(T handle)
{
    static_assert(sizeof(handle) == sizeof(uint64_t), "64-bit handles");
    uint64_t value = 0;
    std::memcpy(&value, &handle, sizeof(value));
    return value;
}
template <class T> T as(uint64_t value)
{
    T handle{};
    static_assert(sizeof(handle) == sizeof(uint64_t), "64-bit handles");
    std::memcpy(&handle, &value, sizeof(value));
    return handle;
}

using Names = std::vector<const char *>;
constexpr VkDeviceSize copy_bytes = 4096;
constexpr uint32_t width = 32, height = 24;
std::string shader_directory;

struct Instance {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    VkInstance handle = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    template <class T> T get(const char *name) const { return cast<T>(gipa(handle, name)); }
};

#define IGET(instance, name) auto name = (instance).get<PFN_vk##name>("vk" #name)

// "direct" bypasses the loader and talks to the ICD's own entry points.
VkResult try_create_instance(bool direct, const Names &requested, VkInstance *out)
{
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
    const bool by_loader = through_loader && !direct;
    if (by_loader && !installed_driver) {
        extensions.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        info.pNext = &list;
    }
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    const auto gipa = by_loader ? app_gipa : icd_gipa;
    return cast<PFN_vkCreateInstance>(gipa(VK_NULL_HANDLE, "vkCreateInstance"))(
        &info, nullptr, out);
}

Instance open_instance(bool direct, const Names &extensions)
{
    Instance out;
    out.gipa = through_loader && !direct ? app_gipa : icd_gipa;
    const VkResult result = try_create_instance(direct, extensions, &out.handle);
    if (result != VK_SUCCESS) say("vkCreateInstance returned %d\n", result);
    NEED("setup", result == VK_SUCCESS && out.handle);
#ifdef OSVGPU_WDDM_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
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

#define EVENT_FUNCTIONS(X) \
    X(CreateEvent) X(DestroyEvent) X(GetEventStatus) X(SetEvent) X(ResetEvent) \
    X(CmdSetEvent) X(CmdResetEvent) X(CmdWaitEvents)
#define QUERY_FUNCTIONS(X) \
    X(CreateQueryPool) X(DestroyQueryPool) X(GetQueryPoolResults) X(CmdResetQueryPool) \
    X(CmdBeginQuery) X(CmdEndQuery) X(GetRenderAreaGranularity)
#define OTHER_FUNCTIONS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(QueueSubmit) X(QueueWaitIdle) X(CreateFence) \
    X(DestroyFence) X(ResetFences) X(WaitForFences) X(GetFenceStatus) X(CreateCommandPool) \
    X(DestroyCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) \
    X(EndCommandBuffer) X(ResetCommandBuffer) X(CmdExecuteCommands) X(CmdCopyBuffer) \
    X(CmdPipelineBarrier) X(CreateBuffer) X(DestroyBuffer) X(GetBufferMemoryRequirements) \
    X(AllocateMemory) X(FreeMemory) X(BindBufferMemory) X(MapMemory) X(UnmapMemory) \
    X(CreateImage) X(DestroyImage) X(GetImageMemoryRequirements) X(BindImageMemory) \
    X(CreateImageView) X(DestroyImageView) X(CreateRenderPass) X(DestroyRenderPass) \
    X(CreateFramebuffer) X(DestroyFramebuffer) X(CreateShaderModule) \
    X(DestroyShaderModule) X(CreatePipelineLayout) X(DestroyPipelineLayout) \
    X(CreateGraphicsPipelines) X(DestroyPipeline) X(CmdBindPipeline) \
    X(CmdBeginRenderPass) X(CmdEndRenderPass) X(CmdBindVertexBuffers) X(CmdDraw) \
    X(CmdCopyImageToBuffer)

struct Device {
    VkDevice handle = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
#define MEMBER(name) PFN_vk##name name = nullptr;
    EVENT_FUNCTIONS(MEMBER)
    QUERY_FUNCTIONS(MEMBER)
    OTHER_FUNCTIONS(MEMBER)
#undef MEMBER
#ifndef OSVGPU_WDDM_FIXTURE
    PFN_vkGetPhysicalDeviceMemoryProperties memory_properties = nullptr;
#endif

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
        const char *command)
    {
        VkCommandBuffer buffer = allocate();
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
    // Submits, waits for the fence and rearms it.
    void submit(const std::vector<VkCommandBuffer> &buffers, const char *command)
    {
        NEED(command, try_submit(buffers) == VK_SUCCESS);
        NEED(command, WaitForFences(handle, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
        NEED("setup", ResetFences(handle, 1, &fence) == VK_SUCCESS);
    }
    void run(const std::function<void(VkCommandBuffer)> &body, const char *command)
    {
        submit({record(body, command)}, command);
    }
    VkEvent event(const VkAllocationCallbacks *allocator = nullptr)
    {
        VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        VkEvent out = VK_NULL_HANDLE;
        NEED("vkCreateEvent", CreateEvent(handle, &info, allocator, &out) == VK_SUCCESS && out);
        return out;
    }
    VkQueryPool query_pool(VkQueryType type, uint32_t count,
        const VkAllocationCallbacks *allocator = nullptr)
    {
        VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        info.queryType = type;
        info.queryCount = count;
        VkQueryPool out = VK_NULL_HANDLE;
        NEED("vkCreateQueryPool",
            CreateQueryPool(handle, &info, allocator, &out) == VK_SUCCESS && out);
        return out;
    }
};

struct HostBuffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *data = nullptr;
};

VkDeviceMemory allocate_memory(Device &device, VkDeviceSize size, uint32_t type_bits)
{
    // The one memory type of this driver is host visible and coherent.
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = size;
    info.memoryTypeIndex = 0;
    NEED("setup", type_bits & 1u);
    VkDeviceMemory out = VK_NULL_HANDLE;
    NEED("setup", device.AllocateMemory(device.handle, &info, nullptr, &out) == VK_SUCCESS);
    return out;
}

HostBuffer host_buffer(Device &device, VkDeviceSize size, VkBufferUsageFlags usage)
{
    HostBuffer out;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    NEED("setup", device.CreateBuffer(device.handle, &info, nullptr, &out.handle) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    device.GetBufferMemoryRequirements(device.handle, out.handle, &requirements);
    out.memory = allocate_memory(device, requirements.size, requirements.memoryTypeBits);
    NEED("setup", device.BindBufferMemory(device.handle, out.handle, out.memory, 0) == VK_SUCCESS);
    void *mapped = nullptr;
    NEED("setup", device.MapMemory(device.handle, out.memory, 0, VK_WHOLE_SIZE, 0,
        &mapped) == VK_SUCCESS);
    out.data = static_cast<unsigned char *>(mapped);
    return out;
}

void destroy_buffer(Device &device, HostBuffer &buffer)
{
    device.UnmapMemory(device.handle, buffer.memory);
    device.DestroyBuffer(device.handle, buffer.handle, nullptr);
    device.FreeMemory(device.handle, buffer.memory, nullptr);
}

void fill_pattern(HostBuffer &buffer, unsigned seed)
{
    for (size_t i = 0; i < copy_bytes; ++i)
        buffer.data[i] = static_cast<unsigned char>(i * 7 + seed + (i >> 8));
}

bool matches_pattern(const HostBuffer &buffer, unsigned seed)
{
    for (size_t i = 0; i < copy_bytes; ++i)
        if (buffer.data[i] != static_cast<unsigned char>(i * 7 + seed + (i >> 8)))
            return false;
    return true;
}

void copy(Device &device, VkCommandBuffer buffer, const HostBuffer &from, const HostBuffer &to)
{
    const VkBufferCopy region{0, 0, copy_bytes};
    device.CmdCopyBuffer(buffer, from.handle, to.handle, 1, &region);
}

void host_read_barrier(Device &device, VkCommandBuffer buffer)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    device.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

constexpr VkPipelineStageFlags transfer_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;

// Set and reset operations on one event have no order of their own: valid
// usage needs an execution dependency between them.
void order(Device &device, VkCommandBuffer buffer)
{
    device.CmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
}

bool status_is(Device &device, VkEvent event, VkResult expected)
{
    return device.GetEventStatus(device.handle, event) == expected;
}

void event_host_checks(Device &device)
{
    section("events-host");
    Allocator allocator;
    VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event = as<VkEvent>(0x1234);
    allocator.fail_after = 0;
    CHECK("vkCreateEvent", device.CreateEvent(device.handle, &info, &allocator.callbacks,
        &event) == VK_ERROR_OUT_OF_HOST_MEMORY && !event && allocator.live == 0);
    allocator.fail_after = -1;
    event = device.event(&allocator.callbacks);
    VkEvent other = device.event();
    CHECK("vkCreateEvent", allocator.live == 1 && event != other);
    CHECK("vkGetEventStatus", status_is(device, event, VK_EVENT_RESET));
    CHECK("vkSetEvent", device.SetEvent(device.handle, event) == VK_SUCCESS);
    CHECK("vkGetEventStatus", status_is(device, event, VK_EVENT_SET));
    CHECK("vkSetEvent", status_is(device, other, VK_EVENT_RESET));
    CHECK("vkSetEvent", device.SetEvent(device.handle, event) == VK_SUCCESS &&
        status_is(device, event, VK_EVENT_SET));
    CHECK("vkSetEvent", device.SetEvent(device.handle, other) == VK_SUCCESS);
    CHECK("vkResetEvent", device.ResetEvent(device.handle, event) == VK_SUCCESS);
    CHECK("vkResetEvent", status_is(device, event, VK_EVENT_RESET) &&
        status_is(device, other, VK_EVENT_SET));
    CHECK("vkResetEvent", device.ResetEvent(device.handle, event) == VK_SUCCESS &&
        status_is(device, event, VK_EVENT_RESET));
    // A second thread observes host changes, one round at a time.
    std::atomic<int> turn{0};
    std::atomic<unsigned> wrong{0};
    std::thread observer([&] {
        for (int i = 0; i < 400; ++i) {
            while (turn.load() != 2 * i + 1) std::this_thread::yield();
            if (!status_is(device, event, i % 2 ? VK_EVENT_RESET : VK_EVENT_SET)) ++wrong;
            turn = 2 * i + 2;
        }
    });
    for (int i = 0; i < 400; ++i) {
        if (i % 2) device.ResetEvent(device.handle, event);
        else device.SetEvent(device.handle, event);
        turn = 2 * i + 1;
        while (turn.load() != 2 * i + 2) std::this_thread::yield();
    }
    observer.join();
    CHECK("vkGetEventStatus", wrong == 0);
    device.DestroyEvent(device.handle, VK_NULL_HANDLE, nullptr);
    device.DestroyEvent(device.handle, other, nullptr);
    device.DestroyEvent(device.handle, event, &allocator.callbacks);
    CHECK("vkDestroyEvent", allocator.live == 0);
}

void event_command_checks(Device &device)
{
    section("events-commands");
    VkEvent a = device.event(), b = device.event();
    // Recording changes nothing; execution does.
    VkCommandBuffer set = device.record([&](VkCommandBuffer cb) {
        order(device, cb);
        device.CmdSetEvent(cb, a, transfer_stage);
    }, "vkCmdSetEvent");
    CHECK("vkCmdSetEvent", status_is(device, a, VK_EVENT_RESET));
    device.submit({set}, "vkCmdSetEvent");
    CHECK("vkCmdSetEvent", status_is(device, a, VK_EVENT_SET) &&
        status_is(device, b, VK_EVENT_RESET));
    // The same buffer sets the event again after a host reset.
    NEED("vkResetEvent", device.ResetEvent(device.handle, a) == VK_SUCCESS);
    device.submit({set}, "vkCmdSetEvent");
    CHECK("vkCmdSetEvent", status_is(device, a, VK_EVENT_SET));

    VkCommandBuffer reset = device.record([&](VkCommandBuffer cb) {
        order(device, cb);
        device.CmdResetEvent(cb, a, transfer_stage);
    }, "vkCmdResetEvent");
    CHECK("vkCmdResetEvent", status_is(device, a, VK_EVENT_SET));
    device.submit({reset}, "vkCmdResetEvent");
    CHECK("vkCmdResetEvent", status_is(device, a, VK_EVENT_RESET));
    // A reset on the queue also clears a host set.
    NEED("vkSetEvent", device.SetEvent(device.handle, a) == VK_SUCCESS);
    device.submit({reset}, "vkCmdResetEvent");
    CHECK("vkCmdResetEvent", status_is(device, a, VK_EVENT_RESET));

    // The last operation in queue order wins, within and across buffers.
    NEED("vkSetEvent", device.SetEvent(device.handle, b) == VK_SUCCESS);
    device.run([&](VkCommandBuffer cb) {
        device.CmdSetEvent(cb, a, transfer_stage);
        order(device, cb);
        device.CmdResetEvent(cb, a, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        device.CmdResetEvent(cb, b, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
        order(device, cb);
        device.CmdSetEvent(cb, b, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
    }, "vkCmdSetEvent");
    CHECK("vkCmdResetEvent", status_is(device, a, VK_EVENT_RESET));
    CHECK("vkCmdSetEvent", status_is(device, b, VK_EVENT_SET));
    NEED("vkResetEvent", device.ResetEvent(device.handle, b) == VK_SUCCESS);
    device.submit({set, reset}, "vkCmdResetEvent");
    CHECK("vkCmdResetEvent", status_is(device, a, VK_EVENT_RESET));
    device.submit({reset, set}, "vkCmdSetEvent");
    CHECK("vkCmdSetEvent", status_is(device, a, VK_EVENT_SET));

    // Secondary command buffers.
    NEED("vkResetEvent", device.ResetEvent(device.handle, a) == VK_SUCCESS);
    VkCommandBuffer secondary = device.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    device.begin(secondary);
    device.CmdSetEvent(secondary, a, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
    NEED("vkCmdSetEvent", device.EndCommandBuffer(secondary) == VK_SUCCESS);
    device.run([&](VkCommandBuffer cb) {
        device.CmdExecuteCommands(cb, 1, &secondary);
        device.CmdWaitEvents(cb, 1, &a, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
    }, "vkCmdWaitEvents");
    CHECK("vkCmdSetEvent", status_is(device, a, VK_EVENT_SET));
    device.DestroyEvent(device.handle, a, nullptr);
    device.DestroyEvent(device.handle, b, nullptr);
}

void event_wait_checks(Device &device)
{
    section("events-wait-with-gpu-copies");
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    HostBuffer source = host_buffer(device, copy_bytes, usage);
    HostBuffer middle = host_buffer(device, copy_bytes, usage);
    HostBuffer target = host_buffer(device, copy_bytes, usage);
    VkEvent first = device.event(), second = device.event();
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    const auto clear = [&] {
        std::memset(middle.data, 0, copy_bytes);
        std::memset(target.data, 0, copy_bytes);
        NEED("vkResetEvent", device.ResetEvent(device.handle, first) == VK_SUCCESS &&
            device.ResetEvent(device.handle, second) == VK_SUCCESS);
    };
    // Copy, signal, wait, copy: in one command buffer with a global barrier.
    clear();
    fill_pattern(source, 11);
#ifdef OSVGPU_WDDM_FIXTURE
    std::vector<VkResult> seen;
    fixture::observer = [&](UINT) { seen.push_back(device.GetEventStatus(device.handle, first)); };
#endif
    device.run([&](VkCommandBuffer cb) {
        copy(device, cb, source, middle);
        device.CmdSetEvent(cb, first, transfer_stage);
        device.CmdWaitEvents(cb, 1, &first, transfer_stage, transfer_stage,
            1, &barrier, 0, nullptr, 0, nullptr);
        copy(device, cb, middle, target);
        order(device, cb); // between the wait and the reset
        device.CmdResetEvent(cb, first, transfer_stage);
        host_read_barrier(device, cb);
    }, "vkCmdWaitEvents");
#ifdef OSVGPU_WDDM_FIXTURE
    fixture::observer = nullptr;
    // At the first copy the event is not yet set; at the second it is.
    CHECK("vkCmdSetEvent", seen.size() == 2 && seen[0] == VK_EVENT_RESET &&
        seen[1] == VK_EVENT_SET);
    CHECK("vkCmdResetEvent", status_is(device, first, VK_EVENT_RESET));
#endif
    CHECK("vkCmdWaitEvents", matches_pattern(target, 11));
    CHECK("vkCmdResetEvent", status_is(device, first, VK_EVENT_RESET));

    // Signaled by an earlier submission, with a buffer barrier.
    clear();
    fill_pattern(source, 29);
    device.run([&](VkCommandBuffer cb) {
        copy(device, cb, source, middle);
        device.CmdSetEvent(cb, first, transfer_stage);
    }, "vkCmdSetEvent");
    CHECK("vkCmdSetEvent", status_is(device, first, VK_EVENT_SET));
    VkBufferMemoryBarrier range{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    range.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    range.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    range.srcQueueFamilyIndex = range.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    range.buffer = middle.handle;
    range.size = VK_WHOLE_SIZE;
    device.run([&](VkCommandBuffer cb) {
        device.CmdWaitEvents(cb, 1, &first, transfer_stage, transfer_stage,
            0, nullptr, 1, &range, 0, nullptr);
        copy(device, cb, middle, target);
        host_read_barrier(device, cb);
    }, "vkCmdWaitEvents");
    CHECK("vkCmdWaitEvents", matches_pattern(target, 29));
    CHECK("vkCmdWaitEvents", status_is(device, first, VK_EVENT_SET));

    // Set by the host before the submission: HOST in the source stages.
    clear();
    fill_pattern(middle, 53);
    NEED("vkSetEvent", device.SetEvent(device.handle, second) == VK_SUCCESS);
    VkMemoryBarrier from_host{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    from_host.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
    from_host.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    device.run([&](VkCommandBuffer cb) {
        device.CmdWaitEvents(cb, 1, &second, VK_PIPELINE_STAGE_HOST_BIT, transfer_stage,
            1, &from_host, 0, nullptr, 0, nullptr);
        copy(device, cb, middle, target);
        host_read_barrier(device, cb);
    }, "vkCmdWaitEvents");
    CHECK("vkCmdWaitEvents", matches_pattern(target, 53));

    // Two events, one from the host and one from an earlier batch of the same
    // submission, without barriers in the wait.
    clear();
    fill_pattern(source, 71);
    NEED("vkSetEvent", device.SetEvent(device.handle, second) == VK_SUCCESS);
    const VkCommandBuffer producer = device.record([&](VkCommandBuffer cb) {
        copy(device, cb, source, middle);
        device.CmdSetEvent(cb, first, transfer_stage);
    }, "vkCmdSetEvent");
    const VkCommandBuffer consumer = device.record([&](VkCommandBuffer cb) {
        const VkEvent both[2] = {second, first};
        device.CmdWaitEvents(cb, 2, both, transfer_stage | VK_PIPELINE_STAGE_HOST_BIT,
            VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
        device.CmdPipelineBarrier(cb, transfer_stage, transfer_stage, 0, 1, &barrier,
            0, nullptr, 0, nullptr);
        copy(device, cb, middle, target);
        host_read_barrier(device, cb);
    }, "vkCmdWaitEvents");
    VkSubmitInfo batches[2] = {{VK_STRUCTURE_TYPE_SUBMIT_INFO},
        {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    batches[0].commandBufferCount = batches[1].commandBufferCount = 1;
    batches[0].pCommandBuffers = &producer;
    batches[1].pCommandBuffers = &consumer;
    NEED("vkCmdWaitEvents", device.QueueSubmit(device.queue, 2, batches,
        device.fence) == VK_SUCCESS);
    NEED("vkCmdWaitEvents", device.WaitForFences(device.handle, 1, &device.fence, VK_TRUE,
        10000000000ull) == VK_SUCCESS);
    NEED("setup", device.ResetFences(device.handle, 1, &device.fence) == VK_SUCCESS);
    CHECK("vkCmdWaitEvents", matches_pattern(target, 71));
    CHECK("vkQueueWaitIdle", device.QueueWaitIdle(device.queue) == VK_SUCCESS);

    device.DestroyEvent(device.handle, first, nullptr);
    device.DestroyEvent(device.handle, second, nullptr);
    destroy_buffer(device, source);
    destroy_buffer(device, middle);
    destroy_buffer(device, target);
}

constexpr uint64_t poison64 = 0xa5a5a5a5a5a5a5a5ull;
constexpr uint32_t poison32 = 0xa5a5a5a5u;

void reset_queries(Device &device, VkQueryPool pool, uint32_t first, uint32_t count)
{
    device.run([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, first, count);
    }, "vkCmdResetQueryPool");
}

// One 64-bit result with availability, from poisoned memory.
struct Result { VkResult code; uint64_t value, available; };
Result read_query(Device &device, VkQueryPool pool, uint32_t query,
    VkQueryResultFlags extra = 0)
{
    uint64_t data[2] = {poison64, poison64};
    const VkResult code = device.GetQueryPoolResults(device.handle, pool, query, 1,
        sizeof(data), data, sizeof(data), VK_QUERY_RESULT_64_BIT |
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT | extra);
    return {code, data[0], data[1]};
}
bool unavailable(const Result &r)
{
    return r.code == VK_NOT_READY && r.value == poison64 && r.available == 0;
}
bool zero_available(const Result &r)
{
    return r.code == VK_SUCCESS && r.value == 0 && r.available == 1;
}

// A structure no registry defines, standing for one that an enabled layer adds
// to a create info for its own use. A driver skips what it does not know.
struct LayerPrivate {
    VkStructureType sType;
    const void *pNext;
    uint64_t payload;
};
constexpr VkStructureType layer_private_stype = static_cast<VkStructureType>(0x7ffff001);

[[maybe_unused]] void create_chain_checks(Device &device)
{
    section("create-chains");
    Allocator allocator;
    // One opaque node.
    LayerPrivate single{layer_private_stype, nullptr, 0x5a5a5a5a5a5a5a5aull};
    VkQueryPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, &single};
    pool_info.queryType = VK_QUERY_TYPE_OCCLUSION;
    pool_info.queryCount = 2;
    VkQueryPool pool = VK_NULL_HANDLE;
    CHECK("vkCreateQueryPool", device.CreateQueryPool(device.handle, &pool_info,
        &allocator.callbacks, &pool) == VK_SUCCESS && pool);
    CHECK("vkCreateQueryPool", single.sType == layer_private_stype && !single.pNext &&
        single.payload == 0x5a5a5a5a5a5a5a5aull && pool_info.pNext == &single);
    if (pool) {
        reset_queries(device, pool, 0, 2);
        CHECK("vkCreateQueryPool", unavailable(read_query(device, pool, 1)));
        device.DestroyQueryPool(device.handle, pool, &allocator.callbacks);
    }
    // Two nodes: the opaque one and a structure of an extension this device
    // does not offer.
    VkQueryPoolPerformanceCreateInfoKHR performance{
        VK_STRUCTURE_TYPE_QUERY_POOL_PERFORMANCE_CREATE_INFO_KHR};
    LayerPrivate head{layer_private_stype, &performance, 1};
    pool_info.pNext = &head;
    pool = VK_NULL_HANDLE;
    CHECK("vkCreateQueryPool", device.CreateQueryPool(device.handle, &pool_info,
        &allocator.callbacks, &pool) == VK_SUCCESS && pool);
    if (pool) device.DestroyQueryPool(device.handle, pool, &allocator.callbacks);
    CHECK("vkCreateQueryPool", allocator.live == 0 && head.pNext == &performance);

    VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, &single};
    VkEvent event = VK_NULL_HANDLE;
    CHECK("vkCreateEvent", device.CreateEvent(device.handle, &event_info,
        &allocator.callbacks, &event) == VK_SUCCESS && event);
    if (event) {
        CHECK("vkCreateEvent", status_is(device, event, VK_EVENT_RESET) &&
            device.SetEvent(device.handle, event) == VK_SUCCESS &&
            status_is(device, event, VK_EVENT_SET));
        device.DestroyEvent(device.handle, event, &allocator.callbacks);
    }
    LayerPrivate second{layer_private_stype, nullptr, 2};
    LayerPrivate first{layer_private_stype, &second, 3};
    event_info.pNext = &first;
    event = VK_NULL_HANDLE;
    CHECK("vkCreateEvent", device.CreateEvent(device.handle, &event_info,
        &allocator.callbacks, &event) == VK_SUCCESS && event);
    if (event) device.DestroyEvent(device.handle, event, &allocator.callbacks);
    CHECK("vkCreateEvent", allocator.live == 0 && first.pNext == &second);
}

// Every valid combination of result flags, ranges, strides and sizes, compared
// byte for byte with a poisoned buffer.
struct Matrix { unsigned cases = 0, mismatches = 0; };

void result_case(Device &device, Matrix &matrix, VkQueryPool pool,
    const std::vector<bool> &available, uint32_t first, uint32_t count,
    VkDeviceSize stride, size_t extra_size, bool whole, VkQueryResultFlags flags)
{
    const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
    const bool with_availability = flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    const size_t query_bytes = element * (with_availability ? 2 : 1);
    constexpr size_t capacity = 1024;
    alignas(16) unsigned char actual[capacity];
    unsigned char expected[capacity];
    std::memset(actual, 0xa5, capacity);
    std::memset(expected, 0xa5, capacity);
    // Aligned to the element and to nothing larger.
    unsigned char *data = actual + element;
    // The smallest valid dataSize. An empty range needs only a non-zero one,
    // and the stride of a single result is not used.
    const size_t minimum = !count ? 1 :
        (count > 1 ? static_cast<size_t>(stride) * (count - 1) : 0) + query_bytes;
    const size_t data_size = whole ? capacity - 2 * element : minimum + extra_size;
    VkResult want = VK_SUCCESS;
    for (uint32_t i = 0; i < count; ++i) {
        const bool ready = available[first + i];
        if (!ready) want = VK_NOT_READY;
        unsigned char *out = expected + element +
            (i ? static_cast<size_t>(stride) * i : 0);
        // Every available result of this driver is zero, and zero is the only
        // partial value between zero and that result.
        if (ready || (flags & VK_QUERY_RESULT_PARTIAL_BIT)) std::memset(out, 0, element);
        if (with_availability) {
            const uint64_t word = ready ? 1 : 0;
            std::memcpy(out + element, &word, element);
        }
    }
    const VkResult got = device.GetQueryPoolResults(device.handle, pool, first, count,
        data_size, data, stride, flags);
    ++matrix.cases;
    const bool ok = got == want && !std::memcmp(actual, expected, capacity);
    if (!ok && matrix.mismatches++ < 8)
        say("matrix first=%u count=%u stride=%llu size=%llu flags=0x%x got=%d want=%d bytes=%s\n",
            first, count, static_cast<unsigned long long>(stride),
            static_cast<unsigned long long>(data_size), static_cast<unsigned>(flags),
            got, want, std::memcmp(actual, expected, capacity) ? "differ" : "equal");
    CHECK("vkGetQueryPoolResults", ok);
}

void result_matrix_pool(Device &device, Matrix &matrix, VkQueryPool pool,
    const std::vector<bool> &available, VkQueryResultFlags usable)
{
    const uint32_t size = static_cast<uint32_t>(available.size());
    for (VkQueryResultFlags flags = 0; flags < 16; ++flags) {
        if (flags & ~usable) continue;
        const size_t element = (flags & VK_QUERY_RESULT_64_BIT) ? 8 : 4;
        const bool with_availability = flags & VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
        const size_t query_bytes = element * (with_availability ? 2 : 1);
        for (uint32_t first = 0; first < size; ++first)
            for (uint32_t count = 0; count <= size - first; ++count) {
                // WAIT on a query that nothing will end never returns.
                bool all = true;
                for (uint32_t i = 0; i < count; ++i) all = all && available[first + i];
                if ((flags & VK_QUERY_RESULT_WAIT_BIT) && !all) continue;
                std::vector<VkDeviceSize> strides;
                if (count <= 1)
                    // Not used, so any value is valid.
                    strides = {0, 1, 3, element, query_bytes + element, 1ull << 40,
                        ~0ull};
                else {
                    // Non-zero multiples of the element, from the tightest one
                    // that holds a result and its availability word.
                    strides = {query_bytes, query_bytes + element,
                        query_bytes + 3 * element, 64};
                }
                for (VkDeviceSize stride : strides) {
                    for (size_t extra : {size_t(0), size_t(1), element})
                        result_case(device, matrix, pool, available, first, count,
                            stride, extra, false, flags);
                    result_case(device, matrix, pool, available, first, count, stride,
                        0, true, flags);
                }
            }
    }
}

void query_result_matrix_checks(Device &device)
{
    section("query-result-matrix");
    // An empty range succeeds, writes nothing, and needs no room for a result.
    VkQueryPool pool = device.query_pool(VK_QUERY_TYPE_OCCLUSION, 5);
    reset_queries(device, pool, 0, 5);
    alignas(8) uint32_t output = poison32;
    CHECK("vkGetQueryPoolResults", device.GetQueryPoolResults(device.handle, pool, 0, 0,
        4, &output, 0, 0) == VK_SUCCESS && output == poison32);
    // Queries 0, 1, 2 and 4 become available; 3 stays unavailable.
    device.run([&](VkCommandBuffer cb) {
        for (uint32_t q : {0u, 1u, 2u, 4u}) {
            device.CmdBeginQuery(cb, pool, q, 0);
            device.CmdEndQuery(cb, pool, q);
        }
    }, "vkCmdEndQuery");
    Matrix occlusion;
    result_matrix_pool(device, occlusion, pool, {true, true, true, false, true}, 15);
    // An empty reset range is valid too and changes nothing.
    reset_queries(device, pool, 0, 0);
    reset_queries(device, pool, 4, 0);
    CHECK("vkCmdResetQueryPool", zero_available(read_query(device, pool, 0)) &&
        zero_available(read_query(device, pool, 4)));
    device.DestroyQueryPool(device.handle, pool, nullptr);
    // Timestamp queries never become available here, and PARTIAL is invalid
    // for them.
    VkQueryPool timestamps = device.query_pool(VK_QUERY_TYPE_TIMESTAMP, 3);
    reset_queries(device, timestamps, 0, 3);
    Matrix timestamp;
    result_matrix_pool(device, timestamp, timestamps, {false, false, false},
        15 & ~VK_QUERY_RESULT_PARTIAL_BIT);
    device.DestroyQueryPool(device.handle, timestamps, nullptr);
    say("query-result-matrix occlusion-cases=%u mismatches=%u timestamp-cases=%u "
        "mismatches=%u\n", occlusion.cases, occlusion.mismatches, timestamp.cases,
        timestamp.mismatches);
}

void query_object_checks(Device &device)
{
    section("query-pool-objects");
    Allocator allocator;
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_OCCLUSION;
    info.queryCount = 4;
    for (long failing = 0; failing < 2; ++failing) {
        VkQueryPool pool = as<VkQueryPool>(0x1234);
        allocator.fail_after = failing;
        CHECK("vkCreateQueryPool", device.CreateQueryPool(device.handle, &info,
            &allocator.callbacks, &pool) == VK_ERROR_OUT_OF_HOST_MEMORY && !pool &&
            allocator.live == 0);
    }
    allocator.fail_after = -1;
    VkQueryPool occlusion = device.query_pool(VK_QUERY_TYPE_OCCLUSION, 4,
        &allocator.callbacks);
    CHECK("vkCreateQueryPool", allocator.live > 0);
    VkQueryPool timestamps = device.query_pool(VK_QUERY_TYPE_TIMESTAMP, 2);
    VkQueryPool single = device.query_pool(VK_QUERY_TYPE_OCCLUSION, 1);
    CHECK("vkCreateQueryPool", occlusion != timestamps && single != occlusion);
    device.DestroyQueryPool(device.handle, VK_NULL_HANDLE, nullptr);
    device.DestroyQueryPool(device.handle, single, nullptr);
    device.DestroyQueryPool(device.handle, timestamps, nullptr);
    device.DestroyQueryPool(device.handle, occlusion, &allocator.callbacks);
    CHECK("vkDestroyQueryPool", allocator.live == 0);

}

void query_result_checks(Device &device)
{
    section("query-results");
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    HostBuffer source = host_buffer(device, copy_bytes, usage);
    HostBuffer target = host_buffer(device, copy_bytes, usage);
    VkQueryPool pool = device.query_pool(VK_QUERY_TYPE_OCCLUSION, 4);
    reset_queries(device, pool, 0, 4);
    for (uint32_t q = 0; q < 4; ++q)
        CHECK("vkCmdResetQueryPool", unavailable(read_query(device, pool, q)));

    // Without availability or PARTIAL nothing is written for an unavailable query.
    uint32_t narrow[2] = {poison32, poison32};
    CHECK("vkGetQueryPoolResults", device.GetQueryPoolResults(device.handle, pool, 0, 1,
        4, narrow, 4, 0) == VK_NOT_READY && narrow[0] == poison32 && narrow[1] == poison32);
    CHECK("vkGetQueryPoolResults", device.GetQueryPoolResults(device.handle, pool, 0, 1,
        4, narrow, 0, VK_QUERY_RESULT_PARTIAL_BIT) == VK_NOT_READY && narrow[0] == 0 &&
        narrow[1] == poison32);

    // An occlusion query with no draw inside counts zero samples. A transfer
    // inside it is not a draw.
    fill_pattern(source, 97);
    std::memset(target.data, 0, copy_bytes);
    const VkCommandBuffer first = device.record([&](VkCommandBuffer cb) {
        device.CmdBeginQuery(cb, pool, 0, 0);
        copy(device, cb, source, target);
        device.CmdEndQuery(cb, pool, 0);
        host_read_barrier(device, cb);
    }, "vkCmdEndQuery");
    CHECK("vkCmdEndQuery", unavailable(read_query(device, pool, 0))); // not yet submitted
#ifdef OSVGPU_WDDM_FIXTURE
    std::vector<Result> during;
    fixture::observer = [&](UINT) { during.push_back(read_query(device, pool, 0)); };
#endif
    device.submit({first}, "vkCmdEndQuery");
#ifdef OSVGPU_WDDM_FIXTURE
    fixture::observer = nullptr;
    CHECK("vkCmdBeginQuery", during.size() == 1 && unavailable(during[0]));
#endif
    CHECK("vkCmdBeginQuery", matches_pattern(target, 97));
    CHECK("vkCmdEndQuery", zero_available(read_query(device, pool, 0)));
    CHECK("vkGetQueryPoolResults", zero_available(read_query(device, pool, 0,
        VK_QUERY_RESULT_WAIT_BIT)));
    narrow[0] = narrow[1] = poison32;
    CHECK("vkGetQueryPoolResults", device.GetQueryPoolResults(device.handle, pool, 0, 1,
        4, narrow, 4, 0) == VK_SUCCESS && narrow[0] == 0 && narrow[1] == poison32);

    // Several queries, a stride with a gap, 32-bit values: one available, one not.
    uint32_t wide[8];
    for (auto &value : wide) value = poison32;
    CHECK("vkGetQueryPoolResults", device.GetQueryPoolResults(device.handle, pool, 0, 2,
        sizeof(wide), wide, 16, VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
    CHECK("vkGetQueryPoolResults", wide[0] == 0 && wide[1] == 1 && wide[2] == poison32 &&
        wide[3] == poison32 && wide[4] == poison32 && wide[5] == 0 &&
        wide[6] == poison32 && wide[7] == poison32);

    // Queries 2 and 3 end in one submission; the range starts at firstQuery.
    device.run([&](VkCommandBuffer cb) {
        for (uint32_t q = 2; q < 4; ++q) {
            device.CmdBeginQuery(cb, pool, q, 0);
            device.CmdEndQuery(cb, pool, q);
        }
    }, "vkCmdBeginQuery");
    uint64_t pairs[4] = {poison64, poison64, poison64, poison64};
    CHECK("vkGetQueryPoolResults", device.GetQueryPoolResults(device.handle, pool, 2, 2,
        sizeof(pairs), pairs, 16, VK_QUERY_RESULT_64_BIT |
            VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_SUCCESS &&
        pairs[0] == 0 && pairs[1] == 1 && pairs[2] == 0 && pairs[3] == 1);
    CHECK("vkCmdEndQuery", unavailable(read_query(device, pool, 1)));

    // A reset on the queue makes only its range unavailable again.
    reset_queries(device, pool, 2, 1);
    CHECK("vkCmdResetQueryPool", unavailable(read_query(device, pool, 2)));
    CHECK("vkCmdResetQueryPool", zero_available(read_query(device, pool, 0)) &&
        zero_available(read_query(device, pool, 3)));

    // Reset and query through a secondary command buffer; recording is inert.
    VkCommandBuffer secondary = device.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    device.begin(secondary);
    device.CmdResetQueryPool(secondary, pool, 0, 2);
    device.CmdBeginQuery(secondary, pool, 1, 0);
    device.CmdEndQuery(secondary, pool, 1);
    NEED("vkCmdEndQuery", device.EndCommandBuffer(secondary) == VK_SUCCESS);
    const VkCommandBuffer primary = device.record([&](VkCommandBuffer cb) {
        device.CmdExecuteCommands(cb, 1, &secondary);
    }, "vkCmdEndQuery");
    CHECK("vkCmdResetQueryPool", zero_available(read_query(device, pool, 0)));
    device.submit({primary}, "vkCmdEndQuery");
    CHECK("vkCmdResetQueryPool", unavailable(read_query(device, pool, 0)));
    CHECK("vkCmdEndQuery", zero_available(read_query(device, pool, 1)));

    // Resetting a command buffer discards its open query.
    VkCommandBuffer abandoned = device.allocate();
    device.begin(abandoned);
    device.CmdBeginQuery(abandoned, pool, 0, 0);
    NEED("setup", device.ResetCommandBuffer(abandoned, 0) == VK_SUCCESS);
    device.begin(abandoned);
    device.CmdBeginQuery(abandoned, pool, 0, 0);
    device.CmdEndQuery(abandoned, pool, 0);
    CHECK("vkCmdBeginQuery", device.EndCommandBuffer(abandoned) == VK_SUCCESS);
    device.submit({abandoned}, "vkCmdBeginQuery");
    CHECK("vkCmdBeginQuery", zero_available(read_query(device, pool, 0)));

    // WAIT blocks while the query is unavailable and returns once another
    // thread's submission ends it.
    reset_queries(device, pool, 0, 1);
    std::atomic<bool> done{false};
    Result waited{VK_ERROR_UNKNOWN, 0, 0};
    std::thread waiter([&] {
        waited = read_query(device, pool, 0, VK_QUERY_RESULT_WAIT_BIT);
        done = true;
    });
    Sleep(500);
    CHECK("vkGetQueryPoolResults", !done);
    device.run([&](VkCommandBuffer cb) {
        device.CmdBeginQuery(cb, pool, 0, 0);
        device.CmdEndQuery(cb, pool, 0);
    }, "vkCmdEndQuery");
    for (int i = 0; i < 1000 && !done; ++i) Sleep(10);
    NEED("vkGetQueryPoolResults", done); // a hung waiter cannot be joined
    waiter.join();
    CHECK("vkGetQueryPoolResults", zero_available(waited));

    // Timestamp pools reset and report unavailable queries; nothing can write
    // one on a queue with timestampValidBits 0.
    VkQueryPool timestamps = device.query_pool(VK_QUERY_TYPE_TIMESTAMP, 2);
    reset_queries(device, timestamps, 0, 2);
    CHECK("vkCmdResetQueryPool", unavailable(read_query(device, timestamps, 0)) &&
        unavailable(read_query(device, timestamps, 1)));
    device.DestroyQueryPool(device.handle, timestamps, nullptr);
    device.DestroyQueryPool(device.handle, pool, nullptr);
    destroy_buffer(device, source);
    destroy_buffer(device, target);
}

std::vector<uint32_t> read_shader(const char *name)
{
    const std::string path = shader_directory + name;
    std::vector<uint32_t> code;
    FILE *file = std::fopen(path.c_str(), "rb");
    NEED("setup", file);
    uint32_t word = 0;
    while (std::fread(&word, 4, 1, file) == 1) code.push_back(word);
    std::fclose(file);
    NEED("setup", !code.empty());
    return code;
}

// Events and queries around a real render pass with one triangle: the 32x24
// scene of test_vulkan_spirv_triangle.c.
void graphics_checks(Device &device)
{
    section("render-pass");
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.extent = {width, height, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image = VK_NULL_HANDLE;
    NEED("setup", device.CreateImage(device.handle, &image_info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    device.GetImageMemoryRequirements(device.handle, image, &requirements);
    VkDeviceMemory image_memory = allocate_memory(device, requirements.size,
        requirements.memoryTypeBits);
    NEED("setup", device.BindImageMemory(device.handle, image, image_memory, 0) == VK_SUCCESS);
    const VkImageSubresourceRange whole{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = image_info.format;
    view_info.subresourceRange = whole;
    VkImageView view = VK_NULL_HANDLE;
    NEED("setup", device.CreateImageView(device.handle, &view_info, nullptr, &view) ==
        VK_SUCCESS);
    VkAttachmentDescription attachment{};
    attachment.format = image_info.format;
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
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &leave;
    VkRenderPass pass = VK_NULL_HANDLE;
    NEED("setup", device.CreateRenderPass(device.handle, &pass_info, nullptr, &pass) ==
        VK_SUCCESS);
    VkExtent2D granularity{0xdeadbeefu, 0xdeadbeefu};
    device.GetRenderAreaGranularity(device.handle, pass, &granularity);
    CHECK("vkGetRenderAreaGranularity", granularity.width == 1 && granularity.height == 1);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &view;
    framebuffer_info.width = width;
    framebuffer_info.height = height;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    NEED("setup", device.CreateFramebuffer(device.handle, &framebuffer_info, nullptr,
        &framebuffer) == VK_SUCCESS);

    VkShaderModule modules[2] = {};
    const char *files[2] = {"vertex.spv", "fragment.spv"};
    for (int i = 0; i < 2; ++i) {
        const auto code = read_shader(files[i]);
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = code.size() * 4;
        info.pCode = code.data();
        NEED("setup", device.CreateShaderModule(device.handle, &info, nullptr,
            &modules[i]) == VK_SUCCESS);
    }
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = modules[0];
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = modules[1];
    stages[1].pName = "shade";
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    NEED("setup", device.CreatePipelineLayout(device.handle, &layout_info, nullptr,
        &layout) == VK_SUCCESS);
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0,
        VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 1;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport viewport{2, 3, 24, 16, 0, 1};
    const VkRect2D scissor{{3, 4}, {22, 14}};
    VkPipelineViewportStateCreateInfo viewports{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewports.viewportCount = viewports.scissorCount = 1;
    viewports.pViewports = &viewport;
    viewports.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo samples{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkGraphicsPipelineCreateInfo pipeline_info{
        VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pipeline_info.stageCount = 2;
    pipeline_info.pStages = stages;
    pipeline_info.pVertexInputState = &input;
    pipeline_info.pInputAssemblyState = &assembly;
    pipeline_info.pViewportState = &viewports;
    pipeline_info.pRasterizationState = &raster;
    pipeline_info.pMultisampleState = &samples;
    pipeline_info.pColorBlendState = &blend;
    pipeline_info.layout = layout;
    pipeline_info.renderPass = pass;
    pipeline_info.basePipelineIndex = -1;
    VkPipeline pipeline = VK_NULL_HANDLE;
    NEED("setup", device.CreateGraphicsPipelines(device.handle, VK_NULL_HANDLE, 1,
        &pipeline_info, nullptr, &pipeline) == VK_SUCCESS);
    HostBuffer vertices = host_buffer(device, 48, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    const float triangle[12] = {-1, -1, 0.5f, 1, 1, -1, 0.5f, 1, 1, 1, 0.5f, 1};
    std::memcpy(vertices.data, triangle, sizeof(triangle));
    HostBuffer readback = host_buffer(device, width * height * 4,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    std::memset(readback.data, 0, width * height * 4);

    VkEvent before = device.event(), after = device.event();
    VkQueryPool pool = device.query_pool(VK_QUERY_TYPE_OCCLUSION, 3);
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pass;
    begin.framebuffer = framebuffer;
    begin.renderArea = {{0, 0}, {width, height}};
    VkClearValue clear{};
    clear.color.float32[0] = clear.color.float32[2] = clear.color.float32[3] = 1;
    begin.clearValueCount = 1;
    begin.pClearValues = &clear;
    const VkDeviceSize offset = 0;
    const auto draw = [&](VkCommandBuffer cb) {
        device.CmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        device.CmdBindVertexBuffers(cb, 0, 1, &vertices.handle, &offset);
        device.CmdDraw(cb, 3, 1, 0, 0);
    };
#ifdef OSVGPU_WDDM_FIXTURE
    std::vector<std::pair<VkResult, VkResult>> seen;
    fixture::observer = [&](UINT) {
        seen.emplace_back(device.GetEventStatus(device.handle, before),
            device.GetEventStatus(device.handle, after));
    };
#endif
    device.run([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, 3);
        device.CmdSetEvent(cb, before, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT);
        device.CmdBeginRenderPass(cb, &begin, VK_SUBPASS_CONTENTS_INLINE);
        // A wait inside the render pass, without barriers.
        device.CmdWaitEvents(cb, 1, &before, VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
            VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, nullptr, 0, nullptr, 0, nullptr);
        // Queries that enclose no draw, before and after the draw.
        device.CmdBeginQuery(cb, pool, 0, 0);
        device.CmdEndQuery(cb, pool, 0);
        draw(cb);
        device.CmdBeginQuery(cb, pool, 1, 0);
        device.CmdEndQuery(cb, pool, 1);
        device.CmdEndRenderPass(cb);
        // The wait carries a layout transition. The copy below names the new
        // layout, so the submission is accepted only if the barrier counted.
        device.CmdSetEvent(cb, after, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
        VkImageMemoryBarrier general{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        general.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        general.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        general.newLayout = VK_IMAGE_LAYOUT_GENERAL;
        general.srcQueueFamilyIndex = general.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        general.image = image;
        general.subresourceRange = whole;
        device.CmdWaitEvents(cb, 1, &after, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, nullptr, 0, nullptr, 1, &general);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {width, height, 1};
        device.CmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_GENERAL,
            readback.handle, 1, &region);
        host_read_barrier(device, cb);
    }, "vkCmdWaitEvents");
#ifdef OSVGPU_WDDM_FIXTURE
    fixture::observer = nullptr;
    // The draw runs after the first set and before the second; the readback
    // runs after both.
    CHECK("vkCmdSetEvent", seen.size() == 2 && seen[0].first == VK_EVENT_SET &&
        seen[0].second == VK_EVENT_RESET && seen[1].second == VK_EVENT_SET);
#else
    const auto pixel = [&](unsigned x, unsigned y, int r, int g, int b, int a) {
        const unsigned char *p = readback.data + (y * width + x) * 4;
        say("pixel (%u,%u) = %u %u %u %u\n", x, y, p[0], p[1], p[2], p[3]);
        const auto close = [](int left, int right) { return left - right <= 1 && right - left <= 1; };
        return close(p[0], r) && close(p[1], g) && close(p[2], b) && close(p[3], a);
    };
    CHECK("vkCmdWaitEvents", pixel(18, 7, 48, 0, 64, 255));
    CHECK("vkCmdWaitEvents", pixel(7, 16, 255, 0, 255, 255));
#endif
    CHECK("vkCmdSetEvent", status_is(device, before, VK_EVENT_SET) &&
        status_is(device, after, VK_EVENT_SET));
    CHECK("vkCmdEndQuery", zero_available(read_query(device, pool, 0)));
    CHECK("vkCmdEndQuery", zero_available(read_query(device, pool, 1)));
    CHECK("vkCmdResetQueryPool", unavailable(read_query(device, pool, 2)));

    // The limitation, with VALID usage: a draw inside an occlusion query has no
    // known count, so recording fails rather than report a guess.
    section("limitation-draw-inside-query");
    for (int outside = 0; outside < 2; ++outside) {
        VkCommandBuffer cb = device.allocate();
        device.begin(cb);
        device.CmdResetQueryPool(cb, pool, 0, 3);
        if (outside) device.CmdBeginQuery(cb, pool, 0, 0);
        device.CmdBeginRenderPass(cb, &begin, VK_SUBPASS_CONTENTS_INLINE);
        if (!outside) device.CmdBeginQuery(cb, pool, 0, 0);
        draw(cb);
        if (!outside) device.CmdEndQuery(cb, pool, 0);
        device.CmdEndRenderPass(cb);
        if (outside) device.CmdEndQuery(cb, pool, 0);
        const VkResult result = device.EndCommandBuffer(cb);
        say("draw-inside-query begin-outside-pass=%d vkEndCommandBuffer=%d\n", outside,
            result);
        CHECK("limitation-draw-in-query", result != VK_SUCCESS);
    }

    device.DestroyQueryPool(device.handle, pool, nullptr);
    device.DestroyEvent(device.handle, before, nullptr);
    device.DestroyEvent(device.handle, after, nullptr);
    destroy_buffer(device, vertices);
    destroy_buffer(device, readback);
    device.DestroyPipeline(device.handle, pipeline, nullptr);
    device.DestroyPipelineLayout(device.handle, layout, nullptr);
    for (auto module : modules) device.DestroyShaderModule(device.handle, module, nullptr);
    device.DestroyFramebuffer(device.handle, framebuffer, nullptr);
    device.DestroyRenderPass(device.handle, pass, nullptr);
    device.DestroyImageView(device.handle, view, nullptr);
    device.DestroyImage(device.handle, image, nullptr);
    device.FreeMemory(device.handle, image_memory, nullptr);
}

#ifdef OSVGPU_WDDM_FIXTURE
// INVALID usage. These show that the driver rejects what its synchronous queue
// could never finish, instead of blocking or guessing. No claim rests on them.
void invalid_usage_checks(Device &device)
{
    section("fixture-invalid-usage");
    const char *tag = "robustness-invalid-usage";
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    HostBuffer source = host_buffer(device, copy_bytes, usage);
    HostBuffer target = host_buffer(device, copy_bytes, usage);
    VkEvent event = device.event();
    const auto wait = [&](VkCommandBuffer cb) {
        device.CmdWaitEvents(cb, 1, &event, transfer_stage, transfer_stage,
            0, nullptr, 0, nullptr, 0, nullptr);
    };
    const auto rejected = [&](const std::vector<VkCommandBuffer> &buffers) {
        const unsigned renders = fixture::renders;
        const VkResult result = device.try_submit(buffers);
        return result != VK_SUCCESS && fixture::renders == renders &&
            device.GetFenceStatus(device.handle, device.fence) == VK_NOT_READY;
    };
    // Never signaled: copies before the wait must not run either.
    CHECK(tag, rejected({device.record([&](VkCommandBuffer cb) {
        copy(device, cb, source, target);
        wait(cb);
    }, tag)}));
    // The signal comes after the wait in queue order.
    CHECK(tag, rejected({device.record([&](VkCommandBuffer cb) {
        wait(cb);
        device.CmdSetEvent(cb, event, transfer_stage);
    }, tag)}));
    // A queue reset removes a host signal.
    NEED(tag, device.SetEvent(device.handle, event) == VK_SUCCESS);
    CHECK(tag, rejected({device.record([&](VkCommandBuffer cb) {
        device.CmdResetEvent(cb, event, transfer_stage);
        wait(cb);
    }, tag)}));
    CHECK(tag, status_is(device, event, VK_EVENT_SET)); // nothing ran

    const auto record_fails = [&](const std::function<void(VkCommandBuffer)> &body) {
        VkCommandBuffer cb = device.allocate();
        device.begin(cb);
        body(cb);
        return device.EndCommandBuffer(cb) != VK_SUCCESS;
    };
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdSetEvent(cb, event, VK_PIPELINE_STAGE_HOST_BIT);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdResetEvent(cb, event, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) { device.CmdSetEvent(cb, event, 0); }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdSetEvent(cb, as<VkEvent>(0x40), transfer_stage);
    }));
    VkQueryPool pool = device.query_pool(VK_QUERY_TYPE_OCCLUSION, 2);
    VkQueryPool timestamps = device.query_pool(VK_QUERY_TYPE_TIMESTAMP, 1);
    CHECK(tag, record_fails([&](VkCommandBuffer cb) { // left active
        device.CmdBeginQuery(cb, pool, 0, 0);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) { // ends another query
        device.CmdBeginQuery(cb, pool, 0, 0);
        device.CmdEndQuery(cb, pool, 1);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdBeginQuery(cb, pool, 0, VK_QUERY_CONTROL_PRECISE_BIT);
        device.CmdEndQuery(cb, pool, 0);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdBeginQuery(cb, timestamps, 0, 0);
        device.CmdEndQuery(cb, timestamps, 0);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 1, 2);
    }));
    CHECK(tag, record_fails([&](VkCommandBuffer cb) {
        device.CmdBeginQuery(cb, pool, 2, 0);
        device.CmdEndQuery(cb, pool, 2);
    }));
    uint64_t value = 0;
    CHECK(tag, device.GetQueryPoolResults(device.handle, pool, 1, 2, 8, &value, 8,
        VK_QUERY_RESULT_64_BIT) != VK_SUCCESS);
    CHECK(tag, device.GetQueryPoolResults(device.handle, pool, 0, 2, 8, &value, 8,
        VK_QUERY_RESULT_64_BIT) != VK_SUCCESS);
    // Looping pNext chains, one back to the node itself and one that does not
    // return to the first node, are refused before anything is allocated.
    {
        Allocator allocator;
        LayerPrivate own{layer_private_stype, nullptr, 0};
        own.pNext = &own;
        LayerPrivate tail{layer_private_stype, nullptr, 0};
        LayerPrivate loop_head{layer_private_stype, &tail, 0};
        tail.pNext = &loop_head;
        LayerPrivate entry{layer_private_stype, &loop_head, 0};
        for (const void *chain : {static_cast<const void *>(&own),
                 static_cast<const void *>(&entry)}) {
            VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, chain};
            VkEvent looped = as<VkEvent>(0x1234);
            CHECK(tag, device.CreateEvent(device.handle, &event_info,
                &allocator.callbacks, &looped) == VK_ERROR_INITIALIZATION_FAILED && !looped);
            VkQueryPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, chain};
            pool_info.queryType = VK_QUERY_TYPE_OCCLUSION;
            pool_info.queryCount = 1;
            VkQueryPool looped_pool = as<VkQueryPool>(0x1234);
            CHECK(tag, device.CreateQueryPool(device.handle, &pool_info,
                &allocator.callbacks, &looped_pool) == VK_ERROR_INITIALIZATION_FAILED &&
                !looped_pool);
        }
        CHECK(tag, allocator.total == 0);
    }
    // Objects destroyed after recording.
    VkCommandBuffer stale_query = device.record([&](VkCommandBuffer cb) {
        device.CmdResetQueryPool(cb, pool, 0, 1);
    }, tag);
    device.DestroyQueryPool(device.handle, pool, nullptr);
    CHECK(tag, rejected({stale_query}));
    VkCommandBuffer stale_event = device.record([&](VkCommandBuffer cb) {
        device.CmdSetEvent(cb, event, transfer_stage);
    }, tag);
    device.DestroyEvent(device.handle, event, nullptr);
    CHECK(tag, rejected({stale_event}));
    device.DestroyQueryPool(device.handle, timestamps, nullptr);
    destroy_buffer(device, source);
    destroy_buffer(device, target);
}
#endif

// Names this driver must not dispatch. Each belongs to a device extension it
// does not advertise.
struct Absent { const char *name; const char *extension; };
const Absent absent[] = {
    {"vkGetSemaphoreCounterValueKHR", "VK_KHR_timeline_semaphore"},
    {"vkWaitSemaphoresKHR", "VK_KHR_timeline_semaphore"},
    {"vkSignalSemaphoreKHR", "VK_KHR_timeline_semaphore"},
    {"vkRegisterDeviceEventEXT", "VK_EXT_display_control"},
    {"vkAcquireProfilingLockKHR", "VK_KHR_performance_query"},
    {"vkReleaseProfilingLockKHR", "VK_KHR_performance_query"},
    {"vkCreateGpaSessionAMD", "VK_AMD_gpa_interface"},
    {"vkDestroyGpaSessionAMD", "VK_AMD_gpa_interface"},
    {"vkSetGpaDeviceClockModeAMD", "VK_AMD_gpa_interface"},
    {"vkGetGpaDeviceClockInfoAMD", "VK_AMD_gpa_interface"},
    {"vkCmdBeginGpaSessionAMD", "VK_AMD_gpa_interface"},
    {"vkCmdEndGpaSessionAMD", "VK_AMD_gpa_interface"},
    {"vkGetGpaSessionStatusAMD", "VK_AMD_gpa_interface"},
    {"vkGetGpaSessionResultsAMD", "VK_AMD_gpa_interface"},
    {"vkResetGpaSessionAMD", "VK_AMD_gpa_interface"},
    {"vkCmdSetCheckpointNV", "VK_NV_device_diagnostic_checkpoints"},
    {"vkGetQueueCheckpointDataNV", "VK_NV_device_diagnostic_checkpoints"},
    {"vkGetQueueCheckpointData2NV", "VK_NV_device_diagnostic_checkpoints"},
    {"vkQueueNotifyOutOfBandNV", "VK_NV_low_latency2"},
    {"vkQueueNotifyOutOfBandLegacyNV", "VK_NV_low_latency"},
    {"vkGetSleepStatusLegacyNV", "VK_NV_low_latency"},
    {"vkGetDeviceFaultInfoEXT", "VK_EXT_device_fault"},
    {"vkGetDeviceFaultReportsKHR", "VK_KHR_device_fault"},
};

std::vector<VkExtensionProperties> device_extensions(const Instance &instance)
{
    IGET(instance, EnumerateDeviceExtensionProperties);
    uint32_t count = 0;
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        nullptr) == VK_SUCCESS && count);
    std::vector<VkExtensionProperties> list(count);
    NEED("setup", EnumerateDeviceExtensionProperties(instance.physical, nullptr, &count,
        list.data()) == VK_SUCCESS);
    return list;
}

bool listed(const std::vector<VkExtensionProperties> &list, const char *name)
{
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) return true;
    return false;
}

// "direct": the ICD's own entry points with every advertised extension
// enabled. Otherwise the loader's vkGetDeviceProcAddr; its
// vkGetInstanceProcAddr returns trampolines of its own and is only reported.
void absent_name_checks(bool direct)
{
    section(direct ? "absent-names-direct" : "absent-names-loader");
    const auto gipa = direct ? icd_gipa : app_gipa;
    IGET((Instance{gipa, VK_NULL_HANDLE, VK_NULL_HANDLE}),
        EnumerateInstanceExtensionProperties);
    uint32_t count = 0;
    NEED("setup", EnumerateInstanceExtensionProperties(nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> instance_list(count);
    NEED("setup", EnumerateInstanceExtensionProperties(nullptr, &count,
        instance_list.data()) == VK_SUCCESS);
    // Enable only what the driver itself reports (the loader adds its own).
    Names instance_names;
    if (direct)
        for (const auto &item : instance_list) instance_names.push_back(item.extensionName);
    else
        instance_names.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    Instance instance = open_instance(direct, instance_names);
    const auto list = device_extensions(instance);
    Names names;
    for (const auto &item : list)
        if (std::strncmp(item.extensionName, "VK_LUNARG", 9))
            names.push_back(item.extensionName);
    VkDevice device = VK_NULL_HANDLE;
    NEED("setup", try_create_device(instance, names, nullptr, &device) == VK_SUCCESS);
    IGET(instance, GetDeviceProcAddr);
    say("%s device-extensions-enabled=%u\n", direct ? "direct" : "loader",
        static_cast<unsigned>(names.size()));
    // Control: the same lookup resolves the commands this change adds.
#define PRESENT(name) CHECK("vk" #name, GetDeviceProcAddr(device, "vk" #name));
    EVENT_FUNCTIONS(PRESENT)
    QUERY_FUNCTIONS(PRESENT)
#undef PRESENT
    unsigned nulls = 0;
    for (const Absent &command : absent) {
#ifdef OSVGPU_WDDM_FIXTURE
        // The fixture build alone has a host-driven timeline semaphore model.
        if (!std::strcmp(command.extension, "VK_KHR_timeline_semaphore")) continue;
#endif
        const bool device_null = !GetDeviceProcAddr(device, command.name);
        nulls += device_null;
        CHECK(command.name, device_null);
        CHECK(command.name, !listed(list, command.extension) &&
            !listed(instance_list, command.extension));
        if (direct) {
            CHECK(command.name, !icd_gipa(instance.handle, command.name));
            CHECK(command.name, !icd_gipa(VK_NULL_HANDLE, command.name));
            CHECK(command.name, !icd_physical_proc(instance.handle, command.name));
            VkDevice refused = VK_NULL_HANDLE;
            CHECK(command.name, try_create_device(instance, {command.extension}, nullptr,
                &refused) == VK_ERROR_EXTENSION_NOT_PRESENT && !refused);
        } else {
            say("loader-lookup name=%s device=%s instance=%s\n", command.name,
                device_null ? "null" : "resolved",
                instance.gipa(instance.handle, command.name) ? "resolved" : "null");
        }
    }
    say("%s device-null=%u of %u\n", direct ? "direct" : "loader", nulls,
        static_cast<unsigned>(sizeof(absent) / sizeof(absent[0])));
    cast<PFN_vkDestroyDevice>(GetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
    close_instance(instance);
}

// The device both runs use: its commands, one queue, a command pool and a fence.
void open_device(const Instance &instance, Device &device)
{
    NEED("setup", try_create_device(instance, {}, nullptr, &device.handle) == VK_SUCCESS);
    device.physical = instance.physical;
    IGET(instance, GetDeviceProcAddr);
    // In the events-only run a command's count holds only what its sections
    // check, so the lookups count as setup.
#define LOAD(name) device.name = cast<PFN_vk##name>(GetDeviceProcAddr(device.handle, "vk" #name)); \
    NEED(events_only ? "setup" : "vk" #name, device.name);
    EVENT_FUNCTIONS(LOAD)
    QUERY_FUNCTIONS(LOAD)
    OTHER_FUNCTIONS(LOAD)
#undef LOAD
    device.GetDeviceQueue(device.handle, 0, 0, &device.queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    NEED("setup", device.CreateCommandPool(device.handle, &pool_info, nullptr,
        &device.pool) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NEED("setup", device.CreateFence(device.handle, &fence_info, nullptr,
        &device.fence) == VK_SUCCESS);
}

void close_device(Instance &instance, Device &device)
{
    CHECK("vkQueueWaitIdle", device.QueueWaitIdle(device.queue) == VK_SUCCESS);
    device.DestroyFence(device.handle, device.fence, nullptr);
    device.DestroyCommandPool(device.handle, device.pool, nullptr);
    device.DestroyDevice(device.handle, nullptr);
    close_instance(instance);
}

// Only events: no buffers, memory or invalid input.
void run_events_only()
{
    Instance instance = open_instance(false, {});
    {
        section("premise");
        IGET(instance, GetPhysicalDeviceProperties);
        IGET(instance, GetPhysicalDeviceQueueFamilyProperties);
        VkPhysicalDeviceProperties properties{};
        GetPhysicalDeviceProperties(instance.physical, &properties);
        uint32_t families = 4;
        VkQueueFamilyProperties family[4] = {};
        GetPhysicalDeviceQueueFamilyProperties(instance.physical, &families, family);
        say("device=\"%s\" api=%u.%u queue-families=%u family0-flags=0x%x\n",
            properties.deviceName, VK_API_VERSION_MAJOR(properties.apiVersion),
            VK_API_VERSION_MINOR(properties.apiVersion), families, family[0].queueFlags);
        // Events need a graphics or compute queue (VUID-vkCreateEvent-device-09672);
        // the queue section also waits on graphics stages.
        NEED("setup", families >= 1 && (family[0].queueFlags & VK_QUEUE_GRAPHICS_BIT));
    }
    Device device;
    open_device(instance, device);
    event_host_checks(device);
    event_command_checks(device);
    close_device(instance, device);
}

void run()
{
    if (events_only) {
        run_events_only();
        return;
    }
    Instance instance = open_instance(false,
        {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME});
    {
        section("premise");
        IGET(instance, GetPhysicalDeviceProperties);
        IGET(instance, GetPhysicalDeviceQueueFamilyProperties);
        IGET(instance, GetPhysicalDeviceFeatures);
        VkPhysicalDeviceProperties properties{};
        GetPhysicalDeviceProperties(instance.physical, &properties);
        uint32_t families = 4;
        VkQueueFamilyProperties family[4] = {};
        GetPhysicalDeviceQueueFamilyProperties(instance.physical, &families, family);
        say("device=\"%s\" api=%u.%u queue-families=%u family0-flags=0x%x "
            "timestamp-bits=%u\n", properties.deviceName,
            VK_API_VERSION_MAJOR(properties.apiVersion),
            VK_API_VERSION_MINOR(properties.apiVersion), families, family[0].queueFlags,
            family[0].timestampValidBits);
        VkPhysicalDeviceFeatures features{};
        GetPhysicalDeviceFeatures(instance.physical, &features);
        NEED("setup", properties.apiVersion == VK_API_VERSION_1_0);
        // Events and queries need a graphics or compute queue.
        NEED("setup", families == 1 &&
            family[0].queueFlags == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT));
        // OSVGPU_TEST_TIMESTAMPS: the miniport was built with Vulkan timestamps.
        const uint32_t timestamp_bits = std::getenv("OSVGPU_TEST_TIMESTAMPS") ? 64 : 0;
        CHECK("setup", family[0].timestampValidBits == timestamp_bits &&
            !features.occlusionQueryPrecise &&
            !features.pipelineStatisticsQuery && !features.inheritedQueries);
    }
    Device device;
    open_device(instance, device);

    event_host_checks(device);
    event_command_checks(device);
    event_wait_checks(device);
    query_object_checks(device);
    query_result_checks(device);
#ifdef OSVGPU_WDDM_FIXTURE
    // Invented and unadvertised pNext structures: the fixture only.
    create_chain_checks(device);
#endif
    query_result_matrix_checks(device);
    graphics_checks(device);
#ifdef OSVGPU_WDDM_FIXTURE
    invalid_usage_checks(device);
#endif
    // A pool and an event left behind are released with the device.
    close_device(instance, device);

    absent_name_checks(true);
    if (through_loader) absent_name_checks(false);
}

} // namespace

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    char trace_path[MAX_PATH];
    const DWORD trace_length = GetEnvironmentVariableA("OSVGPU_TEST_TRACE", trace_path, MAX_PATH);
    if (trace_length && trace_length < MAX_PATH)
        trace_file = CreateFileA(trace_path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, nullptr);
    char own[MAX_PATH];
    const DWORD own_length = GetModuleFileNameA(nullptr, own, MAX_PATH);
    shader_directory.assign(own, own_length);
    shader_directory.resize(shader_directory.find_last_of('\\') + 1);
#ifdef OSVGPU_WDDM_FIXTURE
    events_only = argc == 2 && !std::strcmp(argv[1], "--events-only");
    say("mode=offline-fixture%s\n", events_only ? " events-only" : "");
    icd_gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    icd_physical_proc = vk_icdGetPhysicalDeviceProcAddr;
    app_gipa = icd_gipa;
#else
    installed_driver = argc >= 5 && !std::strcmp(argv[4], "--installed");
    events_only = installed_driver && argc == 6 && !std::strcmp(argv[5], "--events-only");
    if (argc < 4 || std::strcmp(argv[1], "native") ||
        argc != 4 + (installed_driver ? 1 : 0) + (events_only ? 1 : 0)) {
        std::fprintf(stderr, "usage: %s native <vulkan-1.dll> <icd.dll> "
            "[--installed [--events-only]]\n", argv[0]);
        return 2;
    }
    say("mode=native driver-selection=%s%s\n",
        installed_driver ? "loader" : "direct-driver-loading",
        events_only ? " events-only" : "");
    through_loader = true;
    HMODULE icd = LoadLibraryA(argv[3]);
    HMODULE loader = LoadLibraryA(argv[2]);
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
    if (!icd_gipa || !icd_physical_proc || !app_gipa) { say("missing exports\n"); return 2; }
#endif
    run();
    finish();
}
