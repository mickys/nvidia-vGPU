// SPDX-License-Identifier: MIT
// The queue worker (vulkan/queue_worker.inc) on the ICD linked with a fake WDDM
// backend. Offline evidence only. The fake GPU completes a compute packet only
// while the gate is open, so "the queue still has work" is a state the test
// controls, not a race it hopes to win. A closed gate opens by itself after
// GATE_LIMIT_MS: a driver that executes on the calling thread then fails the
// checks instead of hanging.
//
// Usage: test_vulkan_queue_worker_fixture.exe compute.spv
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <vector>

// Ends the process at once. The queue worker may still be inside the driver, so
// the C runtime's exit path is not safe, and it can lose the exit status.
[[noreturn]] static void abandon()
{
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(), 1);
    std::abort();
}

#define NEED(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::printf("RESULT FAIL\n"); \
        abandon(); \
    } \
} while (0)
#define OK(call) NEED((call) == VK_SUCCESS)
static unsigned checks, failures;
#define EXPECT(expression) do { \
    ++checks; \
    if (!(expression)) { \
        ++failures; \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
    } \
} while (0)

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance,
    const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" void osvgpu_vulkan_fixture_use_queue_worker(int);

static const DWORD GATE_LIMIT_MS = 4000;
static const DWORD STILL_BLOCKED_MS = 300;

namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
struct Allocation { unsigned char *backing; UINT bytes; };
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static SRWLOCK allocations_lock = SRWLOCK_INIT;
static D3DKMT_HANDLE next_allocation = 100;
static HANDLE gate;          // manual reset; signaled means open
static HANDLE gate_reached;  // auto reset; a compute packet waits at the gate
static volatile LONG compute_renders, copy_renders;
static volatile LONG fail_compute_render; // fail the render with this ordinal
static bool last_was_compute;
static std::map<D3DKMT_HANDLE, std::vector<unsigned char>> written;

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
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY | OSVGPU_UMD_FEATURE_SPIRV_SUBMIT |
        OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK | OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM |
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{ args->hDevice = 22; return STATUS_SUCCESS; }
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
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    AcquireSRWLockExclusive(&allocations_lock);
    info.hAllocation = next_allocation++;
    desc->gpu_virtual_address = 0x100000000ull + (uint64_t{info.hAllocation} << 24);
    allocations[info.hAllocation] = {static_cast<unsigned char *>(
        const_cast<void *>(info.pSystemMem)), desc->allocation_bytes};
    ReleaseSRWLockExclusive(&allocations_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    AcquireSRWLockExclusive(&allocations_lock);
    allocations.erase(args->phAllocationList[0]);
    ReleaseSRWLockExclusive(&allocations_lock);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
static Allocation find(D3DKMT_HANDLE handle)
{
    AcquireSRWLockShared(&allocations_lock);
    const Allocation out = allocations.at(handle);
    ReleaseSRWLockShared(&allocations_lock);
    return out;
}
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    last_was_compute = false;
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        const Allocation from = find(allocation_list[0].hAllocation);
        const Allocation to = find(allocation_list[1].hAllocation);
        std::memmove(to.backing + copy.destination_offset, from.backing + copy.source_offset,
            copy.bytes);
        InterlockedIncrement(&copy_renders);
    } else if (header[3] == OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE) {
        osvgpu_wddm_compute_prepare compute;
        std::memcpy(&compute, command_buffer, sizeof(compute));
        const LONG ordinal = InterlockedIncrement(&compute_renders);
        if (ordinal == fail_compute_render) return STATUS_UNSUCCESSFUL;
        const D3DKMT_HANDLE handle = allocation_list[1].hAllocation;
        const Allocation storage = find(handle);
        const uint64_t at = uint64_t{compute.first_element} * 4 + compute.storage_offset;
        if (at + 4 > storage.bytes) return STATUS_INVALID_PARAMETER;
        auto &memory = written[handle];
        memory.assign(storage.backing, storage.backing + storage.bytes);
        const uint32_t value = 60;
        std::memcpy(memory.data() + at, &value, 4);
        last_was_compute = true;
    } else {
        return STATUS_INVALID_PARAMETER;
    }
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    if (last_was_compute && WaitForSingleObject(gate, 0) != WAIT_OBJECT_0) {
        SetEvent(gate_reached);
        WaitForSingleObject(gate, GATE_LIMIT_MS);
    }
    return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    const auto memory = written.find(args->hAllocation);
    args->pData = memory != written.end() ? memory->second.data() :
        find(args->hAllocation).backing;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *args)
{
    written.erase(args->phAllocations[0]);
    return STATUS_SUCCESS;
}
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

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkGetFenceStatus) \
    X(vkWaitForFences) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateEvent) \
    X(vkDestroyEvent) X(vkGetEventStatus) X(vkQueueSubmit) X(vkQueueWaitIdle) \
    X(vkDeviceWaitIdle) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdDispatch) \
    X(vkCmdDispatchIndirect) X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdSetEvent) \
    X(vkCmdResetEvent) X(vkCmdWaitEvents)
#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

static std::vector<uint32_t> shader;
static VkInstance instance;
static VkPhysicalDevice physical;

// An application allocator that notes any call from a thread other than the one
// that makes the API calls: the driver may not use it from the queue worker.
static DWORD api_thread[2];
static volatile LONG allocator_calls, foreign_allocator_calls;
static void note_thread()
{
    InterlockedIncrement(&allocator_calls);
    const DWORD id = GetCurrentThreadId();
    if (id != api_thread[0] && id != api_thread[1])
        InterlockedIncrement(&foreign_allocator_calls);
}
static void *VKAPI_PTR app_allocate(void *, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    note_thread();
    return _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
}
static void *VKAPI_PTR app_reallocate(void *, void *original, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    note_thread();
    return _aligned_realloc(original, size, alignment < 16 ? 16 : alignment);
}
static void VKAPI_PTR app_free(void *, void *memory)
{
    if (!memory) return;
    note_thread();
    _aligned_free(memory);
}
static const VkAllocationCallbacks callbacks{nullptr, app_allocate, app_reallocate, app_free,
    nullptr, nullptr};

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *data = nullptr;
};

enum { FIRST, LAST, SETS };

struct Env {
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSet sets[SETS] = {};
    VkFence fence = VK_NULL_HANDLE;
    Buffer first, last, source;
};

static const VkDeviceSize BYTES = 4096;

static Buffer create_buffer(VkDevice device, VkBufferUsageFlags usage)
{
    Buffer out;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = BYTES;
    info.usage = usage;
    OK(vkCreateBuffer(device, &info, &callbacks, &out.buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    OK(vkAllocateMemory(device, &allocate, &callbacks, &out.memory));
    OK(vkBindBufferMemory(device, out.buffer, out.memory, 0));
    void *mapped = nullptr;
    OK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.data = static_cast<unsigned char *>(mapped);
    std::memset(out.data, 0, static_cast<size_t>(BYTES));
    return out;
}

static Env create_env()
{
    Env env;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char *name = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &name;
    OK(vkCreateDevice(physical, &info, &callbacks, &env.device));
    const VkDevice device = env.device;
#define LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    NEED(name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    vkGetDeviceQueue(device, 0, 0, &env.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    OK(vkCreateCommandPool(device, &pool, &callbacks, &env.pool));
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    OK(vkCreateDescriptorSetLayout(device, &set_info, &callbacks, &env.set_layout));
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &env.set_layout;
    OK(vkCreatePipelineLayout(device, &layout, &callbacks, &env.layout));
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = shader.size() * 4;
    module_info.pCode = shader.data();
    VkShaderModule module = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(device, &module_info, &callbacks, &module));
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "writeResult";
    pipeline.layout = env.layout;
    pipeline.basePipelineIndex = -1;
    OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, &callbacks,
        &env.pipeline));
    vkDestroyShaderModule(device, module, &callbacks);
    env.first = create_buffer(device, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    env.last = create_buffer(device, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    env.source = create_buffer(device, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS};
    VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptors.maxSets = SETS;
    descriptors.poolSizeCount = 1;
    descriptors.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(device, &descriptors, &callbacks, &env.descriptors));
    VkDescriptorSetLayout layouts[SETS] = {env.set_layout, env.set_layout};
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = env.descriptors;
    allocate.descriptorSetCount = SETS;
    allocate.pSetLayouts = layouts;
    OK(vkAllocateDescriptorSets(device, &allocate, env.sets));
    const VkDescriptorBufferInfo views[SETS] = {{env.first.buffer, 0, 256},
        {env.last.buffer, 0, 256}};
    for (int i = 0; i < SETS; ++i) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = env.sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &views[i];
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(device, &fence, &callbacks, &env.fence));
    return env;
}

static void destroy_env(Env &env)
{
    const VkDevice device = env.device;
    vkDestroyFence(device, env.fence, &callbacks);
    vkDestroyCommandPool(device, env.pool, &callbacks);
    vkDestroyDescriptorPool(device, env.descriptors, &callbacks);
    for (Buffer *buffer : {&env.first, &env.last, &env.source}) {
        vkDestroyBuffer(device, buffer->buffer, &callbacks);
        vkFreeMemory(device, buffer->memory, &callbacks);
    }
    vkDestroyPipeline(device, env.pipeline, &callbacks);
    vkDestroyPipelineLayout(device, env.layout, &callbacks);
    vkDestroyDescriptorSetLayout(device, env.set_layout, &callbacks);
    vkDestroyDevice(device, &callbacks);
    env = {};
}

static VkCommandBuffer record(Env &env, const std::function<void(VkCommandBuffer)> &body)
{
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = env.pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &allocate, &cb));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cb, &begin));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, env.pipeline);
    body(cb);
    // The host reads results after the submission.
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0,
        nullptr, 0, nullptr);
    OK(vkEndCommandBuffer(cb));
    return cb;
}

static void dispatch(Env &env, VkCommandBuffer cb, int set)
{
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, env.layout, 0, 1,
        &env.sets[set], 0, nullptr);
    vkCmdDispatch(cb, 1, 1, 1);
}

// Two dispatches: the gate holds the first, so "last" is not written yet.
static VkCommandBuffer two_dispatches(Env &env)
{
    return record(env, [&](VkCommandBuffer cb) {
        dispatch(env, cb, FIRST);
        dispatch(env, cb, LAST);
    });
}

static uint32_t store(const Buffer &buffer)
{
    uint32_t value;
    std::memcpy(&value, buffer.data + 12, sizeof(value));
    return value;
}

static void reset(Env &env)
{
    std::memset(env.first.data, 0, static_cast<size_t>(BYTES));
    std::memset(env.last.data, 0, static_cast<size_t>(BYTES));
    OK(vkResetFences(env.device, 1, &env.fence));
    ResetEvent(fixture::gate_reached);
}

static VkResult submit(Env &env, VkCommandBuffer cb, VkFence fence)
{
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = cb ? 1 : 0;
    info.pCommandBuffers = &cb;
    return vkQueueSubmit(env.queue, 1, &info, fence);
}

// Submits with the gate closed and checks that the call returned while the GPU
// still has the work. The read of "last" is of the fake's memory, which only the
// gated packet would change.
static void submit_held(Env &env, VkCommandBuffer cb)
{
    ResetEvent(fixture::gate);
    const ULONGLONG start = GetTickCount64();
    EXPECT(submit(env, cb, env.fence) == VK_SUCCESS);
    EXPECT(GetTickCount64() - start < GATE_LIMIT_MS / 2);
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_NOT_READY);
    EXPECT(WaitForSingleObject(fixture::gate_reached, 2000) == WAIT_OBJECT_0);
    EXPECT(store(env.last) == 0);
}

struct Call {
    std::function<void()> body;
    static DWORD WINAPI entry(void *argument)
    {
        static_cast<Call *>(argument)->body();
        return 0;
    }
};

// Runs "body" on another thread, checks that it blocks while the gate is
// closed, opens the gate and waits for it to return.
static void blocks_until_open(const char *what, const std::function<void()> &body)
{
    Call call{body};
    const HANDLE thread = CreateThread(nullptr, 0, Call::entry, &call, CREATE_SUSPENDED,
        nullptr);
    NEED(thread);
    api_thread[1] = GetThreadId(thread);
    ResumeThread(thread);
    const bool blocked = WaitForSingleObject(thread, STILL_BLOCKED_MS) == WAIT_TIMEOUT;
    EXPECT(blocked);
    SetEvent(fixture::gate);
    NEED(WaitForSingleObject(thread, 20000) == WAIT_OBJECT_0);
    CloseHandle(thread);
    std::printf("%s %s blocked-while-pending=%d\n", blocked ? "PASS" : "FAIL", what, blocked);
}

static void test_wait_idle(Env &env, bool whole_device)
{
    const char *name = whole_device ? "vkDeviceWaitIdle" : "vkQueueWaitIdle";
    reset(env);
    const VkCommandBuffer cb = two_dispatches(env);
    submit_held(env, cb);
    EXPECT(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, 0) == VK_TIMEOUT);
    EXPECT(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, 20000000) == VK_TIMEOUT);
    VkResult result = VK_ERROR_UNKNOWN, fence_at_return = VK_ERROR_UNKNOWN;
    uint32_t last_at_return = 0;
    blocks_until_open(name, [&] {
        result = whole_device ? vkDeviceWaitIdle(env.device) : vkQueueWaitIdle(env.queue);
        fence_at_return = vkGetFenceStatus(env.device, env.fence);
        last_at_return = store(env.last);
    });
    EXPECT(result == VK_SUCCESS);
    EXPECT(fence_at_return == VK_SUCCESS);
    EXPECT(last_at_return == 60 && store(env.first) == 60);
    // Nothing pending: both return at once.
    EXPECT(vkQueueWaitIdle(env.queue) == VK_SUCCESS);
    EXPECT(vkDeviceWaitIdle(env.device) == VK_SUCCESS);
}

static void test_next_submit(Env &env)
{
    reset(env);
    const VkCommandBuffer cb = two_dispatches(env);
    const VkCommandBuffer second = record(env, [&](VkCommandBuffer c) {
        dispatch(env, c, FIRST);
    });
    VkSemaphore semaphore = VK_NULL_HANDLE;
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    OK(vkCreateSemaphore(env.device, &semaphore_info, &callbacks, &semaphore));
    // The first submission signals a semaphore that the second one waits for.
    VkSubmitInfo first{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    first.commandBufferCount = 1;
    first.pCommandBuffers = &cb;
    first.signalSemaphoreCount = 1;
    first.pSignalSemaphores = &semaphore;
    ResetEvent(fixture::gate);
    OK(vkQueueSubmit(env.queue, 1, &first, env.fence));
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_NOT_READY);
    // The caller's arrays are copied: scribbling over them changes nothing.
    VkCommandBuffer garbage = VK_NULL_HANDLE;
    first.pCommandBuffers = &garbage;
    VkResult result = VK_ERROR_UNKNOWN, first_at_return = VK_ERROR_UNKNOWN;
    blocks_until_open("second vkQueueSubmit", [&] {
        const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
        VkSubmitInfo next{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        next.waitSemaphoreCount = 1;
        next.pWaitSemaphores = &semaphore;
        next.pWaitDstStageMask = &stage;
        next.commandBufferCount = 1;
        next.pCommandBuffers = &second;
        result = vkQueueSubmit(env.queue, 1, &next, VK_NULL_HANDLE);
        first_at_return = vkGetFenceStatus(env.device, env.fence);
    });
    EXPECT(result == VK_SUCCESS);
    EXPECT(first_at_return == VK_SUCCESS);
    EXPECT(vkQueueWaitIdle(env.queue) == VK_SUCCESS);
    // A fence-only submission after pending work signals after that work.
    reset(env);
    const VkCommandBuffer again = two_dispatches(env);
    ResetEvent(fixture::gate);
    OK(submit(env, again, VK_NULL_HANDLE));
    VkResult empty = VK_ERROR_UNKNOWN;
    uint32_t last_at_return = 0;
    blocks_until_open("fence-only vkQueueSubmit", [&] {
        empty = vkQueueSubmit(env.queue, 0, nullptr, env.fence);
        last_at_return = store(env.last);
    });
    EXPECT(empty == VK_SUCCESS && last_at_return == 60);
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_SUCCESS);
    vkDestroySemaphore(env.device, semaphore, &callbacks);
}

// A submission with transfer work executes on the caller.
static void test_caller_thread_work(Env &env)
{
    reset(env);
    SetEvent(fixture::gate);
    const VkCommandBuffer cb = record(env, [&](VkCommandBuffer c) {
        dispatch(env, c, FIRST);
        const VkBufferCopy region{0, 64, 16};
        vkCmdCopyBuffer(c, env.source.buffer, env.last.buffer, 1, &region);
    });
    std::memset(env.source.data, 0x3c, 16);
    EXPECT(submit(env, cb, env.fence) == VK_SUCCESS);
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_SUCCESS);
    EXPECT(env.last.data[64] == 0x3c && store(env.first) == 60);
    // So does one without a dispatch.
    reset(env);
    VkEvent event = VK_NULL_HANDLE;
    VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    OK(vkCreateEvent(env.device, &event_info, &callbacks, &event));
    const VkCommandBuffer set = record(env, [&](VkCommandBuffer c) {
        vkCmdSetEvent(c, event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    });
    EXPECT(submit(env, set, env.fence) == VK_SUCCESS);
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_SUCCESS);
    EXPECT(vkGetEventStatus(env.device, event) == VK_EVENT_SET);
    vkDestroyEvent(env.device, event, &callbacks);
}

// The compute stage in the event commands, and events that the queue signals
// only when it gets there.
static void test_compute_events(Env &env)
{
    reset(env);
    VkEvent after = VK_NULL_HANDLE;
    VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    OK(vkCreateEvent(env.device, &event_info, &callbacks, &after));
    const VkCommandBuffer cb = record(env, [&](VkCommandBuffer c) {
        dispatch(env, c, FIRST);
        vkCmdSetEvent(c, after, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdWaitEvents(c, 1, &after, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 1, &barrier, 0, nullptr, 0, nullptr);
        dispatch(env, c, LAST);
    });
    submit_held(env, cb);
    EXPECT(vkGetEventStatus(env.device, after) == VK_EVENT_RESET);
    SetEvent(fixture::gate);
    EXPECT(vkQueueWaitIdle(env.queue) == VK_SUCCESS);
    EXPECT(vkGetEventStatus(env.device, after) == VK_EVENT_SET);
    EXPECT(store(env.last) == 60);
    const VkCommandBuffer cleared = record(env, [&](VkCommandBuffer c) {
        vkCmdResetEvent(c, after, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        dispatch(env, c, FIRST);
    });
    OK(vkResetFences(env.device, 1, &env.fence));
    EXPECT(submit(env, cleared, env.fence) == VK_SUCCESS);
    EXPECT(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    EXPECT(vkGetEventStatus(env.device, after) == VK_EVENT_RESET);
    vkDestroyEvent(env.device, after, &callbacks);
}

// Not application-valid: the device goes while its work is pending. The driver
// still ends the worker before it frees anything.
static void test_destroy_pending()
{
    Env env = create_env();
    const VkCommandBuffer cb = two_dispatches(env);
    reset(env);
    submit_held(env, cb);
    const LONG renders = fixture::compute_renders;
    blocks_until_open("vkDestroyDevice with pending work (robustness)", [&] {
        vkDestroyDevice(env.device, &callbacks);
    });
    EXPECT(fixture::compute_renders == renders + 1);
}

// The GPU fails after vkQueueSubmit has returned.
static void test_failure_after_return()
{
    Env env = create_env();
    const VkCommandBuffer cb = two_dispatches(env);
    reset(env);
    fixture::fail_compute_render = fixture::compute_renders + 2;
    submit_held(env, cb);
    VkResult result = VK_ERROR_UNKNOWN;
    blocks_until_open("vkQueueWaitIdle before a failing packet",
        [&] { result = vkQueueWaitIdle(env.queue); });
    fixture::fail_compute_render = 0;
    EXPECT(result == VK_ERROR_DEVICE_LOST);
    EXPECT(vkDeviceWaitIdle(env.device) == VK_ERROR_DEVICE_LOST);
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_ERROR_DEVICE_LOST);
    EXPECT(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, UINT64_MAX) ==
        VK_ERROR_DEVICE_LOST);
    EXPECT(submit(env, VK_NULL_HANDLE, VK_NULL_HANDLE) == VK_ERROR_DEVICE_LOST);
    destroy_env(env);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    FILE *file = std::fopen(argc > 1 ? argv[1] : "compute.spv", "rb");
    NEED(file);
    uint32_t word;
    while (std::fread(&word, 4, 1, file) == 1) shader.push_back(word);
    std::fclose(file);
    NEED(!shader.empty());
    fixture::gate = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    fixture::gate_reached = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    api_thread[0] = GetCurrentThreadId();
    osvgpu_vulkan_fixture_use_queue_worker(1);

    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    OK(create(&info, &callbacks, &instance));
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#define LOAD(name) name = reinterpret_cast<PFN_##name>( \
    vk_icdGetInstanceProcAddr(instance, #name)); NEED(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    std::printf("backend: fake WDDM with a gate on compute packets\n");

    const auto group = [&](const char *name, const std::function<void()> &body) {
        const unsigned before_checks = checks, before = failures;
        body();
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    Env env = create_env();
    group("queue-wait-idle", [&] { test_wait_idle(env, false); });
    group("device-wait-idle", [&] { test_wait_idle(env, true); });
    group("next-submit", [&] { test_next_submit(env); });
    group("caller-thread-work", [&] { test_caller_thread_work(env); });
    group("compute-events", [&] { test_compute_events(env); });
    SetEvent(fixture::gate);
    destroy_env(env);
    group("destroy-pending", test_destroy_pending);
    group("failure-after-return", test_failure_after_return);
    group("allocator-thread", [&] {
        EXPECT(allocator_calls > 100);
        EXPECT(foreign_allocator_calls == 0);
    });
    vkDestroyInstance(instance, &callbacks);
    if (failures) std::printf("RESULT FAIL: %u checks, %u failures\n", checks, failures);
    else std::printf("RESULT PASS: %u checks\n", checks);
    return failures ? 1 : 0;
}
