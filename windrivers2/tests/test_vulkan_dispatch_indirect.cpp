// SPDX-License-Identifier: MIT
// vkCmdDispatchIndirect on the ICD linked with a fake WDDM backend. Offline
// evidence only. The fake runs copy packets on the allocations and answers a
// compute packet with the one pinned program, which stores 60. The grid tests
// also check all three packet dimensions because the store is grid-independent.
//
// Usage: test_vulkan_dispatch_indirect_fixture.exe [--profile=compute|full|graphics|transfer]
//            [--only=<group>] compute.spv
// The same source built with -DOSVGPU_VULKAN_TEST_COMPUTE=0 checks the build
// gate. "direct" uses no indirect entry point and also runs on older sources.
// The submit2 and timeline groups use the fixture's vkQueueSubmit2 exports.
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

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#ifndef OSVGPU_VULKAN_TEST_COMPUTE
#define OSVGPU_VULKAN_TEST_COMPUTE 1
#endif

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)
#define OK(call) CHECK((call) == VK_SUCCESS)

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance,
    const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" void osvgpu_vulkan_fixture_fail_command_record_allocation_after(int);

namespace fixture {
static const LUID luid{0x1234, 0};
static std::string profile = "compute";
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
struct Allocation { unsigned char *backing; UINT bytes; };
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static D3DKMT_HANDLE next_allocation = 100;
// The packets in the order the fake received them: T copy, D compute.
static std::string packets;
static std::vector<std::array<uint32_t, 3>> compute_grids;
// Runs once, after the next copy packet.
static void (*after_copy)();
// The memory a compute packet wrote: what a lock of that allocation returns,
// apart from the application's own pages, so a missing readback shows.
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
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
    if (profile == "full" || profile == "graphics") {
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
            OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
            OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM;
    }
    if (profile == "full" || profile == "compute")
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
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
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    info.hAllocation = next_allocation++;
    desc->gpu_virtual_address = 0x100000000ull + (uint64_t{info.hAllocation} << 24);
    allocations[info.hAllocation] = {static_cast<unsigned char *>(
        const_cast<void *>(info.pSystemMem)), desc->allocation_bytes};
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    allocations.erase(args->phAllocationList[0]);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        const Allocation &from = allocations.at(allocation_list[0].hAllocation);
        const Allocation &to = allocations.at(allocation_list[1].hAllocation);
        if (uint64_t{copy.source_offset} + copy.bytes > from.bytes ||
            uint64_t{copy.destination_offset} + copy.bytes > to.bytes)
            return STATUS_INVALID_PARAMETER;
        std::memmove(to.backing + copy.destination_offset, from.backing + copy.source_offset,
            copy.bytes);
        packets += 'T';
        if (after_copy) {
            const auto hook = after_copy;
            after_copy = nullptr;
            hook();
        }
    } else if (header[3] == OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE) {
        osvgpu_wddm_compute_prepare compute;
        std::memcpy(&compute, command_buffer, sizeof(compute));
        if (args->CommandLength != sizeof(compute) || args->AllocationCount != 2)
            return STATUS_INVALID_PARAMETER;
        const D3DKMT_HANDLE handle = allocation_list[1].hAllocation;
        const Allocation &storage = allocations.at(handle);
        const uint64_t at = uint64_t{compute.first_element} * 4 + compute.storage_offset;
        if (at + 4 > storage.bytes) return STATUS_INVALID_PARAMETER;
        auto &memory = written[handle];
        memory.assign(storage.backing, storage.backing + storage.bytes);
        const uint32_t value = 60;
        std::memcpy(memory.data() + at, &value, 4);
        compute_grids.push_back({compute.group_count[0], compute.group_count[1],
            compute.group_count[2]});
        packets += 'D';
    } else {
        std::printf("fake GPU: unexpected operation %u\n", header[3]);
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
    return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    const auto memory = written.find(args->hAllocation);
    args->pData = memory != written.end() ? memory->second.data() :
        allocations.at(args->hAllocation).backing;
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
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkUnmapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkDestroyPipeline) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkGetFenceStatus) X(vkQueueSubmit) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) X(vkCmdUpdateBuffer) X(vkCmdFillBuffer) \
    X(vkCmdExecuteCommands)
#define COMPUTE_FUNCTIONS(X) \
    X(vkCreateComputePipelines) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) \
    X(vkCmdDispatch)
#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
COMPUTE_FUNCTIONS(DECLARE)
#undef DECLARE
// Null on sources without the command; only "direct" runs there.
static PFN_vkCmdDispatchIndirect vkCmdDispatchIndirect = nullptr;

static VkInstance instance;
static VkPhysicalDevice physical;
static std::vector<uint32_t> shader;

static const VkDeviceSize BIND = 4096;       // memory offset of every buffer
static const VkDeviceSize BYTES = 4096;      // size of every buffer
static const VkDeviceSize ARGS = 256;        // the arguments most cases read
static const VkDeviceSize NEXT = 512;        // the second link of a chain
static const VkDeviceSize STORE = 12;        // the program's store in its view
static const uint32_t LIMIT = 65535;
static const VkBufferUsageFlags ARGUMENT_USAGE = VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
    VK_BUFFER_USAGE_TRANSFER_DST_BIT;

struct HostBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *raw = nullptr;    // the whole memory
    unsigned char *mapped = nullptr; // the buffer
    VkDeviceSize total = 0;
};

// Descriptor sets: the marker, one writer per word of the arguments at ARGS and
// a writer of the x count at NEXT.
enum { MARKER, WRITE_X, WRITE_Y, WRITE_Z, WRITE_NEXT, SETS };

struct Env {
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSet sets[SETS] = {};
    HostBuffer args, marker, source;
};

static VkResult try_buffer(VkDevice device, VkDeviceSize size, VkBufferUsageFlags usage,
    VkBuffer *out)
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    return vkCreateBuffer(device, &info, nullptr, out);
}

static HostBuffer create_buffer(VkDevice device, VkDeviceSize size, VkBufferUsageFlags usage)
{
    HostBuffer out;
    OK(try_buffer(device, size, usage, &out.buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = out.total = BIND + requirements.size;
    OK(vkAllocateMemory(device, &info, nullptr, &out.memory));
    OK(vkBindBufferMemory(device, out.buffer, out.memory, BIND));
    void *mapped = nullptr;
    OK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.raw = static_cast<unsigned char *>(mapped);
    out.mapped = out.raw + BIND;
    std::memset(out.raw, 0, static_cast<size_t>(out.total));
    return out;
}

static void destroy_buffer(VkDevice device, HostBuffer &b)
{
    if (b.buffer) vkDestroyBuffer(device, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(device, b.memory, nullptr);
    b = {};
}

// Set while a device with timeline semaphores is created.
static bool timeline_device;

static VkDevice create_device(bool conditional)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    // This driver records vkCmdFillBuffer only with maintenance1 enabled.
    std::vector<const char *> names{VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    if (conditional) names.push_back(VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME);
    if (timeline_device) names.push_back(VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME);
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    timeline.timelineSemaphore = VK_TRUE;
    VkPhysicalDeviceConditionalRenderingFeaturesEXT feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    feature.conditionalRendering = VK_TRUE;
    if (conditional) info.pNext = &feature;
    if (timeline_device) {
        timeline.pNext = const_cast<void *>(info.pNext);
        info.pNext = &timeline;
    }
    VkDevice device = VK_NULL_HANDLE;
    OK(vkCreateDevice(physical, &info, nullptr, &device));
    return device;
}

#define LOAD_DEVICE(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
static void load_functions(VkDevice device)
{
#define REQUIRE(name) LOAD_DEVICE(name) CHECK(name);
    DEVICE_FUNCTIONS(REQUIRE)
    COMPUTE_FUNCTIONS(REQUIRE)
#undef REQUIRE
    LOAD_DEVICE(vkCmdDispatchIndirect)
}

static Env create_env(bool conditional = false)
{
    Env env;
    env.device = create_device(conditional);
    const VkDevice device = env.device;
    load_functions(device);
    vkGetDeviceQueue(device, 0, 0, &env.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    OK(vkCreateCommandPool(device, &pool, nullptr, &env.pool));
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    OK(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &env.set_layout));
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &env.set_layout;
    OK(vkCreatePipelineLayout(device, &layout_info, nullptr, &env.layout));
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = shader.size() * 4;
    module_info.pCode = shader.data();
    VkShaderModule module = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(device, &module_info, nullptr, &module));
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = module;
    pipeline.stage.pName = "writeResult";
    pipeline.layout = env.layout;
    pipeline.basePipelineIndex = -1;
    OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr, &env.pipeline));
    vkDestroyShaderModule(device, module, nullptr);
    // Older sources have no indirect dispatch and, without a draw profile,
    // refuse the indirect usage that "direct" does not need.
    env.args = create_buffer(device, BYTES, (vkCmdDispatchIndirect ? ARGUMENT_USAGE :
        ARGUMENT_USAGE & ~VkBufferUsageFlags{VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT}) |
        (conditional ? VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0));
    env.marker = create_buffer(device, BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    env.source = create_buffer(device, BYTES, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS};
    VkDescriptorPoolCreateInfo descriptor_pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptor_pool.maxSets = SETS;
    descriptor_pool.poolSizeCount = 1;
    descriptor_pool.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(device, &descriptor_pool, nullptr, &env.descriptors));
    VkDescriptorSetLayout layouts[SETS];
    for (auto &layout : layouts) layout = env.set_layout;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = env.descriptors;
    allocate.descriptorSetCount = SETS;
    allocate.pSetLayouts = layouts;
    OK(vkAllocateDescriptorSets(device, &allocate, env.sets));
    const VkDescriptorBufferInfo views[SETS] = {
        {env.marker.buffer, 0, 256},
        {env.args.buffer, ARGS - STORE, 16},
        {env.args.buffer, ARGS + 4 - STORE, 16},
        {env.args.buffer, ARGS + 8 - STORE, 16},
        {env.args.buffer, NEXT - STORE, 16},
    };
    for (int i = 0; i < SETS; ++i) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = env.sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &views[i];
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    return env;
}

static void destroy_env(Env &env)
{
    const VkDevice device = env.device;
    vkDestroyCommandPool(device, env.pool, nullptr);
    vkDestroyDescriptorPool(device, env.descriptors, nullptr);
    destroy_buffer(device, env.args);
    destroy_buffer(device, env.marker);
    destroy_buffer(device, env.source);
    vkDestroyPipeline(device, env.pipeline, nullptr);
    vkDestroyPipelineLayout(device, env.layout, nullptr);
    vkDestroyDescriptorSetLayout(device, env.set_layout, nullptr);
    vkDestroyDevice(device, nullptr);
    env = {};
}

static void put(HostBuffer &buffer, VkDeviceSize offset, std::initializer_list<uint32_t> words)
{
    for (uint32_t word : words) {
        std::memcpy(buffer.mapped + offset, &word, 4);
        offset += 4;
    }
}

static uint32_t get(const HostBuffer &buffer, VkDeviceSize offset)
{
    uint32_t value;
    std::memcpy(&value, buffer.mapped + offset, 4);
    return value;
}

static VkCommandBuffer allocate(Env &env,
    VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = env.pool;
    info.level = level;
    info.commandBufferCount = 1;
    VkCommandBuffer out = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &info, &out));
    return out;
}

static void begin(VkCommandBuffer buffer, VkCommandBufferUsageFlags usage = 0)
{
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    info.flags = usage;
    info.pInheritanceInfo = &inheritance;
    OK(vkBeginCommandBuffer(buffer, &info));
}

static void bind(const Env &env, VkCommandBuffer buffer, int set = MARKER)
{
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, env.pipeline);
    vkCmdBindDescriptorSets(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, env.layout, 0, 1,
        &env.sets[set], 0, nullptr);
}

static void indirect(const Env &env, VkCommandBuffer buffer, VkDeviceSize offset = ARGS,
    int set = MARKER)
{
    bind(env, buffer, set);
    vkCmdDispatchIndirect(buffer, env.args.buffer, offset);
}

static void barrier(VkCommandBuffer buffer, VkPipelineStageFlags from, VkAccessFlags write,
    VkPipelineStageFlags to, VkAccessFlags read)
{
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = write;
    memory.dstAccessMask = read;
    vkCmdPipelineBarrier(buffer, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
}

// Submits "buffers" as one VkSubmitInfo, or as one each, in one call. The
// fence must be signaled exactly when the call succeeds.
static VkResult submit(const Env &env, std::initializer_list<VkCommandBuffer> buffers,
    bool separate_batches = false)
{
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    OK(vkCreateFence(env.device, &info, nullptr, &fence));
    std::vector<VkCommandBuffer> list(buffers);
    std::vector<VkSubmitInfo> batches(separate_batches ? list.size() : 1,
        VkSubmitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO});
    for (size_t i = 0; i < batches.size(); ++i) {
        batches[i].commandBufferCount =
            separate_batches ? 1u : static_cast<uint32_t>(list.size());
        batches[i].pCommandBuffers = &list[i];
    }
    const VkResult result = vkQueueSubmit(env.queue, static_cast<uint32_t>(batches.size()),
        batches.data(), fence);
    if (result != VK_ERROR_DEVICE_LOST)
        CHECK(vkGetFenceStatus(env.device, fence) ==
            (result == VK_SUCCESS ? VK_SUCCESS : VK_NOT_READY));
    vkDestroyFence(env.device, fence, nullptr);
    return result;
}

static size_t launches()
{
    size_t count = 0;
    for (char packet : fixture::packets) count += packet == 'D';
    return count;
}

// Forgets earlier packets and poisons the marker's whole memory.
static void arm(Env &env)
{
    fixture::packets.clear();
    fixture::compute_grids.clear();
    std::memset(env.marker.raw, 0xa5, static_cast<size_t>(env.marker.total));
}

// The marker holds the program's store if "launched", and nothing else changed.
static void check_marker(const Env &env, bool launched, int line)
{
    static const unsigned char stored[4] = {60, 0, 0, 0};
    for (VkDeviceSize i = 0; i < env.marker.total; ++i) {
        const bool target = launched && i >= BIND + STORE && i < BIND + STORE + 4;
        const unsigned char expected = target ? stored[i - BIND - STORE] : 0xa5;
        if (env.marker.raw[i] != expected) {
            std::printf("FAIL line %d: marker byte %llu is %u, expected %u\n", line,
                static_cast<unsigned long long>(i), env.marker.raw[i], expected);
            std::exit(1);
        }
    }
}

// One accepted submission with exactly "wanted" compute packets in total.
static void run(Env &env, std::initializer_list<VkCommandBuffer> buffers, size_t wanted,
    int line, bool separate_batches = false)
{
    const VkResult result = submit(env, buffers, separate_batches);
    if (result != VK_SUCCESS || launches() != wanted) {
        std::printf("FAIL line %d: submit %d, %zu compute packets (wanted %zu), trace \"%s\"\n",
            line, result, launches(), wanted, fixture::packets.c_str());
        std::exit(1);
    }
}
#define RUN(env, wanted, ...) run(env, {__VA_ARGS__}, wanted, __LINE__)
#define MARKED(env, launched) check_marker(env, launched, __LINE__)

// ---------------------------------------------------------------------------

static bool compute_expected()
{
    return OSVGPU_VULKAN_TEST_COMPUTE &&
        (fixture::profile == "compute" || fixture::profile == "full");
}
static bool draw_profile()
{
    return fixture::profile == "full" || fixture::profile == "graphics";
}

static void test_gating()
{
    uint32_t families = 1;
    VkQueueFamilyProperties properties{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &properties);
    const bool compute = compute_expected();
    CHECK(families == 1 && !!(properties.queueFlags & VK_QUEUE_COMPUTE_BIT) == compute);
    const VkDevice device = create_device(false);
    DEVICE_FUNCTIONS(LOAD_DEVICE)
    const auto from_device = vkGetDeviceProcAddr(device, "vkCmdDispatchIndirect");
    const auto from_instance = vk_icdGetInstanceProcAddr(instance, "vkCmdDispatchIndirect");
    CHECK(!!from_device == compute && !!from_instance == compute);
    CHECK(!compute || from_device == from_instance);
    CHECK(!vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCmdDispatchIndirect"));
    CHECK(!vkGetDeviceProcAddr(device, "vkCmdDispatchIndirect2KHR"));
    // INDIRECT_BUFFER usage belongs to the compute gate and to the draw profile.
    for (VkBufferUsageFlags usage : {VkBufferUsageFlags{VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT},
            VkBufferUsageFlags{VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
                VK_BUFFER_USAGE_TRANSFER_DST_BIT}}) {
        VkBuffer buffer = VK_NULL_HANDLE;
        const VkResult result = try_buffer(device, 64, usage, &buffer);
        CHECK(result == (compute || draw_profile() ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
        if (buffer) vkDestroyBuffer(device, buffer, nullptr);
    }
    vkDestroyDevice(device, nullptr);
    std::printf("PASS gating (profile %s, build gate %d, command %s)\n",
        fixture::profile.c_str(), OSVGPU_VULKAN_TEST_COMPUTE, compute ? "resolves" : "absent");
}

// Direct dispatch only. Prints what it observes, so that two source trees can
// be compared line by line.
static void check_grid(uint32_t x, uint32_t y, uint32_t z)
{
    CHECK(fixture::compute_grids.size() == 1);
    const auto &actual = fixture::compute_grids.front();
    std::printf("grid requested=%u,%u,%u packet=%u,%u,%u\n",
        x, y, z, actual[0], actual[1], actual[2]);
    CHECK(actual[0] == x && actual[1] == y && actual[2] == z);
}

static void check_grids(std::initializer_list<std::array<uint32_t, 3>> expected)
{
    CHECK(fixture::compute_grids.size() == expected.size());
    size_t i = 0;
    for (const auto &grid : expected)
        CHECK(fixture::compute_grids[i++] == grid);
}

static void test_direct(bool check_coverage)
{
    Env env = create_env();
    const VkCommandBuffer cmd = allocate(env);
    const uint32_t grids[][3] = {{1, 1, 1}, {2, 3, 4}, {LIMIT, 1, 1}, {1, LIMIT, 1},
        {1, 1, LIMIT}, {LIMIT, LIMIT, LIMIT}, {0, 1, 1}, {1, 0, 1}, {1, 1, 0}, {0, 0, 0},
        {LIMIT + 1, 1, 1}, {1, LIMIT + 1, 1}, {1, 1, LIMIT + 1}, {0, LIMIT + 1, 1},
        {UINT32_MAX, 1, 1}};
    for (const auto &grid : grids) {
        for (int bound = 0; bound < 2; ++bound) {
            OK(vkResetCommandBuffer(cmd, 0));
            arm(env);
            begin(cmd);
            if (bound) bind(env, cmd);
            else vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, env.pipeline);
            vkCmdDispatch(cmd, grid[0], grid[1], grid[2]);
            const VkResult end = vkEndCommandBuffer(cmd);
            const VkResult submitted = end == VK_SUCCESS ?
                submit(env, {cmd}) : VK_RESULT_MAX_ENUM;
            std::printf("direct %u,%u,%u descriptors=%d end=%d submit=%d trace=\"%s\"\n",
                grid[0], grid[1], grid[2], bound, end, submitted == VK_RESULT_MAX_ENUM ? 1 :
                static_cast<int>(submitted), fixture::packets.c_str());
            const bool within = grid[0] <= LIMIT && grid[1] <= LIMIT && grid[2] <= LIMIT;
            const bool nonempty = grid[0] && grid[1] && grid[2];
            CHECK((end == VK_SUCCESS) == within);
            if (within)
                CHECK(submitted == (nonempty && !bound ? VK_ERROR_INITIALIZATION_FAILED :
                    VK_SUCCESS));
            CHECK(launches() == (within && nonempty && bound ? 1u : 0u));
            MARKED(env, within && nonempty && bound);
            if (check_coverage && within && nonempty && bound)
                check_grid(grid[0], grid[1], grid[2]);
        }
    }
    destroy_env(env);
    std::printf("PASS direct\n");
}

static void test_storage_dispatch()
{
    Env env = create_env();
    const auto command = allocate(env);
    begin(command);
    bind(env, command);
    vkCmdDispatch(command, 2, 3, 1);
    OK(vkEndCommandBuffer(command));
    arm(env);
    OK(submit(env, {command}));
    CHECK(launches() == 1);
    check_grid(2, 3, 1);
    MARKED(env, true);
    destroy_env(env);
    std::puts("PASS storage-buffer dispatch and readback");
}

template<class T>
static T launcher_entry(const char *name)
{
    const auto fn = reinterpret_cast<T>(vk_icdGetInstanceProcAddr(instance, name));
    CHECK(fn);
    return fn;
}

static void test_launcher_queries()
{
    // The production device reports Vulkan 1.0, so launchers use the KHR
    // names exposed by VK_KHR_get_physical_device_properties2.
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    launcher_entry<PFN_vkGetPhysicalDeviceFeatures2KHR>("vkGetPhysicalDeviceFeatures2KHR")(
        physical, &features);
    VkPhysicalDeviceFeatures legacy_features{};
    launcher_entry<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures")(
        physical, &legacy_features);
    CHECK(!std::memcmp(&features.features, &legacy_features, sizeof(legacy_features)));

    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    launcher_entry<PFN_vkGetPhysicalDeviceProperties2KHR>("vkGetPhysicalDeviceProperties2KHR")(
        physical, &properties);
    CHECK(properties.properties.apiVersion == VK_API_VERSION_1_0);
    CHECK(properties.properties.vendorID == 0x10de && properties.properties.deviceID == 0x26b1);
    CHECK(properties.properties.limits.maxStorageBufferRange >= sizeof(uint32_t));

    VkFormatProperties2 format{VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2};
    const auto formats = launcher_entry<PFN_vkGetPhysicalDeviceFormatProperties2KHR>(
        "vkGetPhysicalDeviceFormatProperties2KHR");
    formats(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
    CHECK(format.formatProperties.linearTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT);
    formats(physical, VK_FORMAT_UNDEFINED, &format);
    CHECK(!format.formatProperties.linearTilingFeatures &&
          !format.formatProperties.optimalTilingFeatures &&
          !format.formatProperties.bufferFeatures);

    VkPhysicalDeviceMemoryProperties2 memory{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    launcher_entry<PFN_vkGetPhysicalDeviceMemoryProperties2KHR>("vkGetPhysicalDeviceMemoryProperties2KHR")(
        physical, &memory);
    const auto &mem = memory.memoryProperties;
    CHECK(mem.memoryTypeCount && mem.memoryTypeCount <= VK_MAX_MEMORY_TYPES);
    CHECK(mem.memoryHeapCount && mem.memoryHeapCount <= VK_MAX_MEMORY_HEAPS);
    VkMemoryPropertyFlags advertised = 0;
    for (uint32_t i = 0; i < mem.memoryTypeCount; ++i) {
        const auto &type = mem.memoryTypes[i];
        CHECK(type.heapIndex < mem.memoryHeapCount && mem.memoryHeaps[type.heapIndex].size);
        advertised |= type.propertyFlags;
    }
    const auto required = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    CHECK((advertised & required) == required);
    std::puts("PASS launcher features2, properties2, formats and memory types");
}

// Every zero pattern, then nonempty grids up to the limit.
static void test_grids()
{
    Env env = create_env();
    const VkCommandBuffer cmd = allocate(env);
    begin(cmd);
    indirect(env, cmd);
    OK(vkEndCommandBuffer(cmd));
    unsigned cases = 0;
    for (uint32_t value : {1u, 2u, LIMIT}) {
        for (int mask = 0; mask < 8; ++mask) {
            const uint32_t x = mask & 1 ? value : 0, y = mask & 2 ? value : 0,
                z = mask & 4 ? value : 0;
            put(env.args, ARGS, {x, y, z});
            arm(env);
            RUN(env, mask == 7 ? 1u : 0u, cmd);
            MARKED(env, mask == 7);
            if (mask == 7) check_grid(x, y, z);
            ++cases;
        }
    }
    const uint32_t grids[][3] = {{2, 3, 4}, {LIMIT - 1, 1, 1}, {LIMIT, 1, 1}, {1, LIMIT, 1},
        {1, 1, LIMIT}, {LIMIT, LIMIT, LIMIT}};
    for (const auto &grid : grids) {
        put(env.args, ARGS, {grid[0], grid[1], grid[2]});
        arm(env);
        RUN(env, 1, cmd);
        MARKED(env, true);
        check_grid(grid[0], grid[1], grid[2]);
        ++cases;
    }
    destroy_env(env);
    std::printf("PASS grids (%u cases)\n", cases);
}

static void test_short_storage()
{
    Env env = create_env();
    const VkDescriptorBufferInfo view{env.marker.buffer, 0, 4};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = env.sets[MARKER];
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &view;
    vkUpdateDescriptorSets(env.device, 1, &write, 0, nullptr);

    const VkCommandBuffer cmd = allocate(env);
    begin(cmd);
    indirect(env, cmd);
    OK(vkEndCommandBuffer(cmd));

    const uint32_t empty[][3] = {{0, 1, 1}, {1, 0, 1}, {1, 1, 0}};
    for (const auto &grid : empty) {
        put(env.args, ARGS, {grid[0], grid[1], grid[2]});
        arm(env);
        RUN(env, 0, cmd);
        MARKED(env, false);
    }

    put(env.args, ARGS, {1, 1, 1});
    arm(env);
    CHECK(submit(env, {cmd}) == VK_ERROR_DEVICE_LOST);
    CHECK(fixture::packets.empty());
    MARKED(env, false);
    destroy_env(env);
    std::printf("PASS short-storage (3 empty grids and 1 rejected store)\n");
}

// Only the twelve bytes at the buffer binding plus the command offset decide.
static void test_offsets()
{
    Env env = create_env();
    const VkCommandBuffer cmd = allocate(env);
    unsigned cases = 0;
    for (VkDeviceSize offset : {VkDeviceSize{0}, VkDeviceSize{4}, VkDeviceSize{8},
            VkDeviceSize{100}, BYTES - 16, BYTES - 12}) {
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        indirect(env, cmd, offset);
        OK(vkEndCommandBuffer(cmd));
        for (int poison : {0xff, 0}) {
            for (int zero = -1; zero < 3; ++zero) {
                std::memset(env.args.raw, poison, static_cast<size_t>(env.args.total));
                uint32_t grid[3] = {3, 5, 7};
                if (zero >= 0) grid[zero] = 0;
                put(env.args, offset, {grid[0], grid[1], grid[2]});
                arm(env);
                RUN(env, zero < 0 ? 1u : 0u, cmd);
                MARKED(env, zero < 0);
                ++cases;
            }
        }
    }
    destroy_env(env);
    std::printf("PASS offsets (%u cases)\n", cases);
}

// A count above the limit is read at execution: nothing is launched, earlier
// work of the stream has run, later work does not, and the device is lost.
static void test_over_limit()
{
    const uint32_t grids[][3] = {{LIMIT + 1, 1, 1}, {1, LIMIT + 1, 1}, {1, 1, LIMIT + 1},
        {UINT32_MAX, 1, 1}, {1, UINT32_MAX, 1}, {1, 1, UINT32_MAX},
        // As for direct dispatch, the limit is checked before the zero axes.
        {0, LIMIT + 1, 1}, {1, 0, UINT32_MAX}};
    unsigned cases = 0;
    for (const auto &grid : grids) {
        Env env = create_env();
        const VkCommandBuffer cmd = allocate(env);
        begin(cmd);
        vkCmdFillBuffer(cmd, env.args.buffer, 1024, 4, 0x11111111);
        indirect(env, cmd);
        vkCmdFillBuffer(cmd, env.args.buffer, 1028, 4, 0x22222222);
        OK(vkEndCommandBuffer(cmd));
        put(env.args, ARGS, {grid[0], grid[1], grid[2]});
        arm(env);
        CHECK(submit(env, {cmd}) == VK_ERROR_DEVICE_LOST);
        CHECK(fixture::packets == "T");
        CHECK(get(env.args, 1024) == 0x11111111 && get(env.args, 1028) == 0);
        MARKED(env, false);
        put(env.args, ARGS, {1, 1, 1});
        CHECK(submit(env, {cmd}) == VK_ERROR_DEVICE_LOST);
        CHECK(fixture::packets == "T");
        destroy_env(env);
        ++cases;
    }
    std::printf("PASS over-limit (%u cases)\n", cases);
}

// The host rewrites the arguments after recording; the same executable buffer
// follows the value of each submission.
static void test_host_rewrite()
{
    Env env = create_env();
    const VkCommandBuffer cmd = allocate(env);
    struct Round { uint32_t grid[3]; bool launch; };
    const Round rounds[] = {{{1, 1, 1}, true}, {{1, 1, 0}, false}, {{2, 2, 2}, true},
        {{0, 2, 2}, false}, {{2, 0, 2}, false}, {{LIMIT, LIMIT, LIMIT}, true}};
    // What the buffer holds while the command is recorded: nothing to launch,
    // a launch, and a count above the limit.
    const uint32_t recorded[][3] = {{0, 0, 0}, {1, 1, 1}, {LIMIT + 1, LIMIT + 1, LIMIT + 1}};
    unsigned cases = 0;
    for (const auto &stale : recorded) {
        OK(vkResetCommandBuffer(cmd, 0));
        put(env.args, ARGS, {stale[0], stale[1], stale[2]});
        arm(env);
        begin(cmd);
        indirect(env, cmd);
        OK(vkEndCommandBuffer(cmd));
        CHECK(fixture::packets.empty());
        for (const Round &round : rounds) {
            // Through a fresh mapping of the same memory.
            vkUnmapMemory(env.device, env.args.memory);
            void *mapped = nullptr;
            OK(vkMapMemory(env.device, env.args.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
            env.args.raw = static_cast<unsigned char *>(mapped);
            env.args.mapped = env.args.raw + BIND;
            put(env.args, ARGS, {round.grid[0], round.grid[1], round.grid[2]});
            arm(env);
            RUN(env, round.launch ? 1u : 0u, cmd);
            MARKED(env, round.launch);
            ++cases;
        }
    }
    destroy_env(env);
    std::printf("PASS host-rewrite (%u cases)\n", cases);
}

enum Placement { SAME_PRIMARY, EARLIER_PRIMARY, EARLIER_BATCH, PRODUCER_SECONDARY,
    CONSUMER_SECONDARY, BOTH_SECONDARY, PLACEMENTS };

// Records "produce" before an indirect dispatch in the given placement, lets the
// host set the arguments afterwards, and submits.
template <typename Produce>
static void ordered(Env &env, Placement placement, Produce produce,
    std::initializer_list<uint32_t> host, size_t packets, bool launch, int line)
{
    const VkCommandBuffer first = allocate(env), second = allocate(env);
    const VkCommandBuffer one = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY),
        two = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    const bool split = placement == EARLIER_PRIMARY || placement == EARLIER_BATCH;
    if (placement == PRODUCER_SECONDARY || placement == BOTH_SECONDARY) {
        begin(one);
        produce(one);
        OK(vkEndCommandBuffer(one));
    }
    if (placement == CONSUMER_SECONDARY || placement == BOTH_SECONDARY) {
        begin(two);
        indirect(env, two);
        OK(vkEndCommandBuffer(two));
    }
    if (split) {
        begin(first);
        produce(first);
        OK(vkEndCommandBuffer(first));
    }
    begin(second);
    if (placement == SAME_PRIMARY || placement == CONSUMER_SECONDARY) produce(second);
    if (placement == PRODUCER_SECONDARY || placement == BOTH_SECONDARY)
        vkCmdExecuteCommands(second, 1, &one);
    if (placement == CONSUMER_SECONDARY || placement == BOTH_SECONDARY)
        vkCmdExecuteCommands(second, 1, &two);
    else indirect(env, second);
    OK(vkEndCommandBuffer(second));
    put(env.args, ARGS, host);
    arm(env);
    if (split) run(env, {first, second}, packets, line, placement == EARLIER_BATCH);
    else run(env, {second}, packets, line);
    check_marker(env, launch, line);
}

// A transfer earlier in the same submission decides, in both directions.
static void test_order_transfer()
{
    Env env = create_env();
    const char *const names[] = {"copy", "fill", "update"};
    unsigned cases = 0;
    for (int kind = 0; kind < 3; ++kind) {
        for (int placement = 0; placement < PLACEMENTS; ++placement) {
            for (int axis = 0; axis < 3; ++axis) {
                for (uint32_t value : {0u, 1u}) {
                    const auto produce = [&](VkCommandBuffer buffer) {
                        const VkDeviceSize at = ARGS + 4 * axis;
                        put(env.source, 0, {value});
                        if (kind == 0) {
                            const VkBufferCopy region{0, at, 4};
                            vkCmdCopyBuffer(buffer, env.source.buffer, env.args.buffer, 1,
                                &region);
                        } else if (kind == 1) {
                            vkCmdFillBuffer(buffer, env.args.buffer, at, 4, value);
                        } else {
                            vkCmdUpdateBuffer(buffer, env.args.buffer, at, 4, &value);
                        }
                        VkBufferMemoryBarrier range{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
                        range.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                        range.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
                        range.srcQueueFamilyIndex = range.dstQueueFamilyIndex =
                            VK_QUEUE_FAMILY_IGNORED;
                        range.buffer = env.args.buffer;
                        range.offset = ARGS;
                        range.size = sizeof(VkDispatchIndirectCommand);
                        vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 0, nullptr, 1, &range, 0,
                            nullptr);
                    };
                    // The host leaves the opposite value in the written word.
                    uint32_t host[3] = {1, 1, 1};
                    host[axis] = value ? 0u : 1u;
                    ordered(env, static_cast<Placement>(placement), produce,
                        {host[0], host[1], host[2]}, value ? 1 : 0, value != 0, __LINE__);
                    CHECK(fixture::packets == (value ? "TD" : "T"));
                    CHECK(get(env.args, ARGS + 4 * axis) == value);
                    ++cases;
                }
            }
        }
        std::printf("order-transfer %s ok\n", names[kind]);
    }
    // A transfer recorded after the dispatch does not reach back to it.
    const VkCommandBuffer cmd = allocate(env);
    for (bool launch : {false, true}) {
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        indirect(env, cmd);
        vkCmdFillBuffer(cmd, env.args.buffer, ARGS, 12, launch ? 0u : 1u);
        OK(vkEndCommandBuffer(cmd));
        put(env.args, ARGS, {launch ? 1u : 0u, 1, 1});
        arm(env);
        RUN(env, launch ? 1u : 0u, cmd);
        CHECK(fixture::packets == (launch ? "DT" : "T"));
        MARKED(env, launch);
        ++cases;
    }
    // One secondary executed twice around a transfer reads once per execution.
    const VkCommandBuffer reused = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    begin(reused, VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT);
    indirect(env, reused);
    OK(vkEndCommandBuffer(reused));
    for (uint32_t later : {0u, 1u}) {
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        vkCmdExecuteCommands(cmd, 1, &reused);
        vkCmdFillBuffer(cmd, env.args.buffer, ARGS, 4, later);
        vkCmdExecuteCommands(cmd, 1, &reused);
        OK(vkEndCommandBuffer(cmd));
        put(env.args, ARGS, {later ? 0u : 1u, 1, 1});
        arm(env);
        RUN(env, 1, cmd);
        CHECK(fixture::packets == (later ? "TD" : "DT"));
        MARKED(env, true);
        ++cases;
    }
    destroy_env(env);
    std::printf("PASS order-transfer (%u cases)\n", cases);
}

// A compute store earlier in the same submission decides. The program only
// stores 60, so it turns a zero word, or one above the limit, into a launch.
static void test_order_compute()
{
    Env env = create_env();
    unsigned cases = 0;
    for (int placement = 0; placement < PLACEMENTS; ++placement) {
        for (int axis = 0; axis < 3; ++axis) {
            for (uint32_t stale : {0u, LIMIT + 1}) {
                for (bool by_indirect : {false, true}) {
                    const auto produce = [&](VkCommandBuffer buffer) {
                        bind(env, buffer, WRITE_X + axis);
                        if (by_indirect)
                            vkCmdDispatchIndirect(buffer, env.args.buffer, 1024);
                        else
                            vkCmdDispatch(buffer, 1, 1, 1);
                        barrier(buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                            VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                            VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
                    };
                    uint32_t host[3] = {1, 1, 1};
                    host[axis] = stale;
                    put(env.args, 1024, {1, 1, 1});
                    ordered(env, static_cast<Placement>(placement), produce,
                        {host[0], host[1], host[2]}, 2, true, __LINE__);
                    CHECK(fixture::packets == "DD" && get(env.args, ARGS + 4 * axis) == 60);
                    ++cases;
                }
            }
        }
    }
    // Control: the same consumer without the store launches nothing.
    const VkCommandBuffer cmd = allocate(env);
    begin(cmd);
    indirect(env, cmd);
    OK(vkEndCommandBuffer(cmd));
    put(env.args, ARGS, {0, 1, 1});
    arm(env);
    RUN(env, 0, cmd);
    MARKED(env, false);
    // A chain: each indirect dispatch writes the next one's x count.
    OK(vkResetCommandBuffer(cmd, 0));
    begin(cmd);
    bind(env, cmd, WRITE_X);
    vkCmdDispatch(cmd, 1, 1, 1);
    indirect(env, cmd, ARGS, WRITE_NEXT);
    indirect(env, cmd, NEXT, MARKER);
    OK(vkEndCommandBuffer(cmd));
    put(env.args, ARGS, {0, 1, 1});
    put(env.args, NEXT, {0, 1, 1});
    arm(env);
    RUN(env, 3, cmd);
    MARKED(env, true);
    CHECK(get(env.args, ARGS) == 60 && get(env.args, NEXT) == 60);
    // An empty first link leaves the rest of the chain empty.
    OK(vkResetCommandBuffer(cmd, 0));
    begin(cmd);
    indirect(env, cmd, ARGS, WRITE_NEXT);
    indirect(env, cmd, NEXT, MARKER);
    OK(vkEndCommandBuffer(cmd));
    put(env.args, ARGS, {0, 1, 1});
    put(env.args, NEXT, {0, 1, 1});
    arm(env);
    RUN(env, 0, cmd);
    MARKED(env, false);
    CHECK(get(env.args, NEXT) == 0);
    cases += 3;
    destroy_env(env);
    std::printf("PASS order-compute (%u cases)\n", cases);
}

// The host rewrites the arguments during execution: after vkQueueSubmit has
// validated the stream, while the fake GPU runs the packet ahead of the
// dispatch.
static HostBuffer *late_target;
static uint32_t late_value;
static void late_write() { put(*late_target, ARGS, {late_value}); }

static void test_late_rewrite()
{
    Env env = create_env();
    const VkCommandBuffer cmd = allocate(env);
    begin(cmd);
    vkCmdFillBuffer(cmd, env.args.buffer, 2048, 4, 0x33333333);
    indirect(env, cmd);
    OK(vkEndCommandBuffer(cmd));
    unsigned cases = 0;
    for (uint32_t late : {1u, 0u}) {
        put(env.args, ARGS, {late ? 0u : 1u, 1, 1});
        arm(env);
        late_target = &env.args;
        late_value = late;
        fixture::after_copy = late_write;
        RUN(env, late, cmd);
        CHECK(!fixture::after_copy); // The hook ran.
        CHECK(fixture::packets == (late ? "TD" : "T"));
        MARKED(env, late != 0);
        ++cases;
    }
    destroy_env(env);
    std::printf("PASS late-rewrite (%u cases)\n", cases);
}

// Full profile: a discarded indirect dispatch reads nothing.
static void test_conditional()
{
    Env env = create_env(true);
    VkDevice device = env.device;
#define LOCAL(name) const auto name = reinterpret_cast<PFN_##name>( \
        vkGetDeviceProcAddr(device, #name)); CHECK(name);
    LOCAL(vkCmdBeginConditionalRenderingEXT)
    LOCAL(vkCmdEndConditionalRenderingEXT)
    const VkCommandBuffer cmd = allocate(env);
    begin(cmd);
    VkConditionalRenderingBeginInfoEXT info{
        VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
    info.buffer = env.args.buffer;
    info.offset = 2048;
    vkCmdBeginConditionalRenderingEXT(cmd, &info);
    indirect(env, cmd);
    vkCmdEndConditionalRenderingEXT(cmd);
    OK(vkEndCommandBuffer(cmd));
    // The discarded arguments are above the limit: reading them would lose the
    // device.
    put(env.args, 2048, {0});
    put(env.args, ARGS, {LIMIT + 1, 1, 1});
    arm(env);
    RUN(env, 0, cmd);
    MARKED(env, false);
    put(env.args, 2048, {1});
    put(env.args, ARGS, {1, 1, 1});
    arm(env);
    RUN(env, 1, cmd);
    MARKED(env, true);
    destroy_env(env);
    std::printf("PASS conditional (2 cases)\n");
}

// Invalid usage is refused while recording. These are this driver's answers to
// invalid calls, not behaviour the specification requires.
static void test_recording_rejections()
{
    Env env = create_env();
    const VkDevice device = env.device;
    const VkCommandBuffer cmd = allocate(env);
    unsigned cases = 0;
    const auto refused = [&](VkBuffer buffer, VkDeviceSize offset, VkResult wanted, int line,
        bool pipeline = true) {
        OK(vkResetCommandBuffer(cmd, 0));
        arm(env);
        begin(cmd);
        if (pipeline) bind(env, cmd);
        vkCmdDispatchIndirect(cmd, buffer, offset);
        const VkResult end = vkEndCommandBuffer(cmd);
        if (end != wanted || !fixture::packets.empty()) {
            std::printf("FAIL line %d: recording ended with %d\n", line, end);
            std::exit(1);
        }
        if (end != VK_SUCCESS) CHECK(submit(env, {cmd}) != VK_SUCCESS && !launches());
        ++cases;
    };
#define REFUSED(...) refused(__VA_ARGS__, VK_ERROR_INITIALIZATION_FAILED, __LINE__)
#define ACCEPTED(...) refused(__VA_ARGS__, VK_SUCCESS, __LINE__)
    put(env.args, ARGS, {1, 1, 1});
    ACCEPTED(env.args.buffer, ARGS);
    ACCEPTED(env.args.buffer, 0);
    ACCEPTED(env.args.buffer, BYTES - 12);
    REFUSED(VK_NULL_HANDLE, 0);
    for (VkDeviceSize offset : {VkDeviceSize{1}, VkDeviceSize{2}, VkDeviceSize{3},
            ARGS + 1, ARGS + 2, BYTES - 13})
        REFUSED(env.args.buffer, offset);
    for (VkDeviceSize offset : {BYTES - 8, BYTES - 4, BYTES, BYTES + 4,
            VkDeviceSize{1} << 32, (VkDeviceSize{1} << 32) + ARGS,
            UINT64_MAX - 3, UINT64_MAX - 7, UINT64_MAX - 11})
        REFUSED(env.args.buffer, offset);
    HostBuffer small = create_buffer(device, 8, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    REFUSED(small.buffer, 0);
    HostBuffer exact = create_buffer(device, 12, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    ACCEPTED(exact.buffer, 0);
    REFUSED(exact.buffer, 4);
    HostBuffer plain = create_buffer(device, 64, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    REFUSED(plain.buffer, 0);
    VkBuffer unbound = VK_NULL_HANDLE;
    OK(try_buffer(device, 64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, &unbound));
    REFUSED(unbound, 0);
    vkDestroyBuffer(device, unbound, nullptr);
    HostBuffer gone = create_buffer(device, 64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    const VkBuffer stale = gone.buffer;
    destroy_buffer(device, gone);
    REFUSED(stale, 0);
    const VkDevice other = create_device(false);
    HostBuffer foreign = create_buffer(other, 64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    REFUSED(foreign.buffer, 0);
    destroy_buffer(other, foreign);
    vkDestroyDevice(other, nullptr);
    // No compute pipeline.
    refused(env.args.buffer, ARGS, VK_ERROR_INITIALIZATION_FAILED, __LINE__, false);
    // Each allocation of the record can fail.
    for (int after = 0; after < 2; ++after) {
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        bind(env, cmd);
        osvgpu_vulkan_fixture_fail_command_record_allocation_after(after);
        vkCmdDispatchIndirect(cmd, env.args.buffer, ARGS);
        osvgpu_vulkan_fixture_fail_command_record_allocation_after(-1);
        CHECK(vkEndCommandBuffer(cmd) == VK_ERROR_OUT_OF_HOST_MEMORY);
        ++cases;
    }
    destroy_buffer(device, small);
    destroy_buffer(device, exact);
    destroy_buffer(device, plain);
    destroy_env(env);
    std::printf("PASS recording-rejections (%u cases)\n", cases);
}

// Submission refuses what it cannot resolve before any packet, whatever the
// arguments hold, and the device stays usable.
static void test_submit_rejections()
{
    Env env = create_env();
    const VkDevice device = env.device;
    const VkCommandBuffer cmd = allocate(env), good = allocate(env);
    begin(good);
    indirect(env, good);
    OK(vkEndCommandBuffer(good));
    unsigned cases = 0;
    const auto still_works = [&] {
        put(env.args, ARGS, {1, 1, 1});
        arm(env);
        RUN(env, 1, good);
        MARKED(env, true);
        ++cases;
    };
    const auto rejected = [&](int line) {
        arm(env);
        const VkResult result = submit(env, {cmd});
        if (result != VK_ERROR_INITIALIZATION_FAILED || !fixture::packets.empty()) {
            std::printf("FAIL line %d: submit %d trace \"%s\"\n", line, result,
                fixture::packets.c_str());
            std::exit(1);
        }
        check_marker(env, false, line);
        still_works();
    };
    // No descriptor set, with an empty and a nonempty grid.
    for (uint32_t x : {0u, 1u}) {
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, env.pipeline);
        vkCmdDispatchIndirect(cmd, env.args.buffer, ARGS);
        OK(vkEndCommandBuffer(cmd));
        put(env.args, ARGS, {x, 1, 1});
        rejected(__LINE__);
    }
    // The argument buffer is gone, replaced, or its memory freed.
    for (int what = 0; what < 3; ++what) {
        HostBuffer doomed = create_buffer(device, 64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        put(doomed, 0, {1, 1, 1});
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        // Earlier work of the same stream must not run either.
        vkCmdFillBuffer(cmd, env.args.buffer, 1024, 4, 0x44444444);
        bind(env, cmd);
        vkCmdDispatchIndirect(cmd, doomed.buffer, 0);
        OK(vkEndCommandBuffer(cmd));
        HostBuffer successor;
        if (what == 2) {
            vkFreeMemory(device, doomed.memory, nullptr);
            doomed.memory = VK_NULL_HANDLE;
        } else {
            destroy_buffer(device, doomed);
        }
        if (what == 1) {
            successor = create_buffer(device, 64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
            put(successor, 0, {1, 1, 1});
        }
        rejected(__LINE__);
        CHECK(get(env.args, 1024) != 0x44444444);
        destroy_buffer(device, successor);
        destroy_buffer(device, doomed);
    }
    // The storage buffer of an empty indirect dispatch is still required.
    {
        HostBuffer storage = create_buffer(device, 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
        VkDescriptorBufferInfo view{storage.buffer, 0, 256};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = env.sets[WRITE_NEXT];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &view;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        OK(vkResetCommandBuffer(cmd, 0));
        begin(cmd);
        indirect(env, cmd, ARGS, WRITE_NEXT);
        OK(vkEndCommandBuffer(cmd));
        destroy_buffer(device, storage);
        put(env.args, ARGS, {0, 0, 0});
        rejected(__LINE__);
    }
    destroy_env(env);
    std::printf("PASS submit-rejections (%u checks)\n", cases);
}

// ---------------------------------------------------------------------------
// vkQueueSubmit2 and the timeline FIFO.
//
// These groups call vkQueueSubmit2 through the two fixture exports, plain and
// _khr, which are the VK_KHR_synchronization2 command; their devices do not
// enable the extension. The timeline
// FIFO admits no descriptor bind, so it never executes an indirect dispatch:
// these groups check that refusal, and dispatches that follow deferred writes
// once the FIFO has drained.

extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2(VkQueue,
    uint32_t, const VkSubmitInfo2 *, VkFence);
extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_queue_submit2_khr(VkQueue,
    uint32_t, const VkSubmitInfo2KHR *, VkFence);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2(
    VkCommandBuffer, const VkDependencyInfo *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(
    VkCommandBuffer, const VkDependencyInfoKHR *);
extern "C" void osvgpu_vulkan_fixture_fail_semaphore_allocation_after(int);
extern "C" int osvgpu_vulkan_fixture_timeline_live_arrays();

// CORE and KHR are the two submit2 exports; LEGACY is vkQueueSubmit with the
// same semaphores and values.
enum Entry { CORE, KHR, LEGACY };
static const char *const entry_names[] = {"submit2", "submit2_khr", "vkQueueSubmit"};

static PFN_vkCreateSemaphore vkCreateSemaphore;
static PFN_vkDestroySemaphore vkDestroySemaphore;
static PFN_vkResetFences vkResetFences;
static PFN_vkSignalSemaphoreKHR vkSignalSemaphoreKHR;
static PFN_vkWaitSemaphoresKHR vkWaitSemaphoresKHR;
static PFN_vkGetSemaphoreCounterValueKHR vkGetSemaphoreCounterValueKHR;

static Env create_sync_env(bool timeline)
{
    timeline_device = timeline;
    Env env = create_env();
    timeline_device = false;
    const VkDevice device = env.device;
    LOAD_DEVICE(vkCreateSemaphore) CHECK(vkCreateSemaphore);
    LOAD_DEVICE(vkDestroySemaphore) CHECK(vkDestroySemaphore);
    LOAD_DEVICE(vkResetFences) CHECK(vkResetFences);
    if (timeline) {
        LOAD_DEVICE(vkSignalSemaphoreKHR) CHECK(vkSignalSemaphoreKHR);
        LOAD_DEVICE(vkWaitSemaphoresKHR) CHECK(vkWaitSemaphoresKHR);
        LOAD_DEVICE(vkGetSemaphoreCounterValueKHR) CHECK(vkGetSemaphoreCounterValueKHR);
    }
    return env;
}

static VkSemaphore binary(const Env &env)
{
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore out = VK_NULL_HANDLE;
    OK(vkCreateSemaphore(env.device, &info, nullptr, &out));
    return out;
}

static VkSemaphore timeline_semaphore(const Env &env)
{
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    info.pNext = &type;
    VkSemaphore out = VK_NULL_HANDLE;
    OK(vkCreateSemaphore(env.device, &info, nullptr, &out));
    return out;
}

static void drop(const Env &env, VkSemaphore semaphore)
{
    vkDestroySemaphore(env.device, semaphore, nullptr);
}

static uint64_t counter(const Env &env, VkSemaphore semaphore)
{
    uint64_t value = 99;
    OK(vkGetSemaphoreCounterValueKHR(env.device, semaphore, &value));
    return value;
}

static VkResult host_signal(const Env &env, VkSemaphore semaphore, uint64_t value)
{
    VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    info.semaphore = semaphore;
    info.value = value;
    return vkSignalSemaphoreKHR(env.device, &info);
}

static VkResult host_wait(const Env &env, VkSemaphore semaphore, uint64_t value)
{
    VkSemaphoreWaitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
    info.semaphoreCount = 1;
    info.pSemaphores = &semaphore;
    info.pValues = &value;
    return vkWaitSemaphoresKHR(env.device, &info, 0);
}

static VkFence fence_object(const Env &env)
{
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence out = VK_NULL_HANDLE;
    OK(vkCreateFence(env.device, &info, nullptr, &out));
    return out;
}

struct Sem {
    VkSemaphore handle;
    uint64_t value = 0;
    VkPipelineStageFlags2 stage = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
};
struct Batch {
    std::vector<VkCommandBuffer> commands;
    std::vector<Sem> waits, signals;
};
// What a case makes invalid: the first batch's flags, or the device mask of the
// last batch's last command buffer.
struct Damage {
    VkSubmitFlags flags = 0;
    uint32_t device_mask = 1;
};

// Everything the application passes to one submission call. It is overwritten
// when the call returns, and a hook may overwrite it during the call: nothing
// may depend on it afterwards.
struct Caller {
    std::vector<std::vector<VkSemaphoreSubmitInfo>> waits2, signals2;
    std::vector<std::vector<VkCommandBufferSubmitInfo>> commands2;
    std::vector<VkSubmitInfo2> batches2;
    std::vector<std::vector<VkSemaphore>> waits, signals;
    std::vector<std::vector<VkPipelineStageFlags>> stages;
    std::vector<std::vector<uint64_t>> wait_values, signal_values;
    std::vector<std::vector<VkCommandBuffer>> commands;
    std::vector<VkTimelineSemaphoreSubmitInfo> values;
    std::vector<VkSubmitInfo> batches;

    template <typename T> static void scribble(std::vector<T> &v)
    {
        if (!v.empty()) std::memset(static_cast<void *>(v.data()), 0xcd, v.size() * sizeof(T));
    }
    template <typename T> static void scribble(std::vector<std::vector<T>> &v)
    {
        for (auto &inner : v) scribble(inner);
    }
    void poison()
    {
        scribble(waits2); scribble(signals2); scribble(commands2); scribble(batches2);
        scribble(waits); scribble(signals); scribble(stages); scribble(wait_values);
        scribble(signal_values); scribble(commands); scribble(values); scribble(batches);
    }
};
static Caller *live_caller;

static VkResult send(const Env &env, Entry entry, const std::vector<Batch> &list,
    VkFence fence = VK_NULL_HANDLE, Damage damage = {})
{
    Caller caller;
    const size_t n = list.size();
    caller.waits2.resize(n); caller.signals2.resize(n); caller.commands2.resize(n);
    caller.waits.resize(n); caller.signals.resize(n); caller.stages.resize(n);
    caller.wait_values.resize(n); caller.signal_values.resize(n); caller.commands.resize(n);
    caller.batches2.resize(n); caller.values.resize(n); caller.batches.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const Batch &batch = list[i];
        for (const Sem &sem : batch.waits) {
            VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            info.semaphore = sem.handle; info.value = sem.value; info.stageMask = sem.stage;
            caller.waits2[i].push_back(info);
            caller.waits[i].push_back(sem.handle);
            caller.stages[i].push_back(static_cast<VkPipelineStageFlags>(sem.stage));
            caller.wait_values[i].push_back(sem.value);
        }
        for (const Sem &sem : batch.signals) {
            VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
            info.semaphore = sem.handle; info.value = sem.value; info.stageMask = sem.stage;
            caller.signals2[i].push_back(info);
            caller.signals[i].push_back(sem.handle);
            caller.signal_values[i].push_back(sem.value);
        }
        for (VkCommandBuffer buffer : batch.commands) {
            VkCommandBufferSubmitInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
            info.commandBuffer = buffer;
            info.deviceMask = 1;
            caller.commands2[i].push_back(info);
            caller.commands[i].push_back(buffer);
        }
        VkSubmitInfo2 &two = caller.batches2[i];
        two = {VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        two.waitSemaphoreInfoCount = static_cast<uint32_t>(caller.waits2[i].size());
        two.pWaitSemaphoreInfos = caller.waits2[i].data();
        two.commandBufferInfoCount = static_cast<uint32_t>(caller.commands2[i].size());
        two.pCommandBufferInfos = caller.commands2[i].data();
        two.signalSemaphoreInfoCount = static_cast<uint32_t>(caller.signals2[i].size());
        two.pSignalSemaphoreInfos = caller.signals2[i].data();
        VkTimelineSemaphoreSubmitInfo &values = caller.values[i];
        values = {VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        values.waitSemaphoreValueCount = two.waitSemaphoreInfoCount;
        values.pWaitSemaphoreValues = caller.wait_values[i].data();
        values.signalSemaphoreValueCount = two.signalSemaphoreInfoCount;
        values.pSignalSemaphoreValues = caller.signal_values[i].data();
        VkSubmitInfo &one = caller.batches[i];
        one = {VK_STRUCTURE_TYPE_SUBMIT_INFO};
        bool timeline_values = false;
        for (const Sem &sem : batch.waits) timeline_values |= sem.value != 0;
        for (const Sem &sem : batch.signals) timeline_values |= sem.value != 0;
        if (timeline_values) one.pNext = &values;
        one.waitSemaphoreCount = two.waitSemaphoreInfoCount;
        one.pWaitSemaphores = caller.waits[i].data();
        one.pWaitDstStageMask = caller.stages[i].data();
        one.commandBufferCount = two.commandBufferInfoCount;
        one.pCommandBuffers = caller.commands[i].data();
        one.signalSemaphoreCount = two.signalSemaphoreInfoCount;
        one.pSignalSemaphores = caller.signals[i].data();
    }
    if (n) {
        caller.batches2[0].flags = damage.flags;
        if (!caller.commands2[n - 1].empty())
            caller.commands2[n - 1].back().deviceMask = damage.device_mask;
    }
    live_caller = &caller;
    const uint32_t count = static_cast<uint32_t>(n);
    const VkResult result =
        entry == CORE ? osvgpu_vulkan_fixture_queue_submit2(env.queue, count,
            caller.batches2.data(), fence) :
        entry == KHR ? osvgpu_vulkan_fixture_queue_submit2_khr(env.queue, count,
            caller.batches2.data(), fence) :
        vkQueueSubmit(env.queue, count, caller.batches.data(), fence);
    live_caller = nullptr;
    caller.poison();
    return result;
}

#define SENT(wanted, ...) do { \
    const VkResult got = send(__VA_ARGS__); \
    if (got != (wanted)) { \
        std::printf("FAIL line %d: submission returned %d, wanted %d, trace \"%s\"\n", \
            __LINE__, got, static_cast<int>(wanted), fixture::packets.c_str()); \
        std::exit(1); \
    } \
} while (0)

// A binary semaphore is signaled exactly when a batch can wait on it. Waiting
// consumes the signal.
static bool consume(const Env &env, VkSemaphore semaphore)
{
    const std::string before = fixture::packets;
    const VkResult result = send(env, CORE, {Batch{{}, {{semaphore}}, {}}});
    CHECK(result == VK_SUCCESS || result == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(fixture::packets == before);
    return result == VK_SUCCESS;
}

// The fence is idle and unsignaled: an empty submission can use it now.
static void check_fence_idle(const Env &env, VkFence fence, int line)
{
    const std::string before = fixture::packets;
    if (vkGetFenceStatus(env.device, fence) != VK_NOT_READY ||
        send(env, CORE, {}, fence) != VK_SUCCESS ||
        vkGetFenceStatus(env.device, fence) != VK_SUCCESS ||
        vkResetFences(env.device, 1, &fence) != VK_SUCCESS || fixture::packets != before) {
        std::printf("FAIL line %d: the fence was left in use\n", line);
        std::exit(1);
    }
}

// A buffer together with the allocation the fake holds for it, so that the
// allocation's lifetime is observable.
struct Tracked {
    HostBuffer host;
    D3DKMT_HANDLE allocation = 0;
};
static Tracked tracked_arguments(const Env &env)
{
    const D3DKMT_HANDLE first = fixture::next_allocation;
    Tracked out;
    out.host = create_buffer(env.device, BYTES, ARGUMENT_USAGE);
    CHECK(fixture::next_allocation == first + 1);
    out.allocation = first;
    CHECK(fixture::allocations.count(first));
    return out;
}
static bool alive(const Tracked &tracked)
{
    return fixture::allocations.count(tracked.allocation) != 0;
}
// Nothing may still hold the buffer: destroying it releases its allocation
// before the call returns.
static void destroy_unpinned(const Env &env, Tracked &tracked, int line)
{
    CHECK(alive(tracked));
    vkDestroyBuffer(env.device, tracked.host.buffer, nullptr);
    if (alive(tracked)) {
        std::printf("FAIL line %d: the argument buffer is still held\n", line);
        std::exit(1);
    }
    vkFreeMemory(env.device, tracked.host.memory, nullptr);
    tracked = {};
}

static void indirect_from(const Env &env, VkCommandBuffer cmd, VkBuffer arguments,
    VkDeviceSize offset = ARGS)
{
    bind(env, cmd);
    vkCmdDispatchIndirect(cmd, arguments, offset);
}

static void barrier2(Entry entry, VkCommandBuffer cmd)
{
    VkMemoryBarrier2 memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    memory.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    memory.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    memory.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    memory.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT;
    VkDependencyInfo dependency{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dependency.memoryBarrierCount = 1;
    dependency.pMemoryBarriers = &memory;
    if (entry == KHR) osvgpu_vulkan_fixture_cmd_pipeline_barrier2_khr(cmd, &dependency);
    else osvgpu_vulkan_fixture_cmd_pipeline_barrier2(cmd, &dependency);
}

enum Writer { COPY, FILL, UPDATE, WRITERS };

// One word written by a transfer command. The update's source data is
// overwritten as soon as it is recorded.
static void write_word(Env &env, VkCommandBuffer cmd, Writer kind, VkBuffer target,
    VkDeviceSize at, uint32_t value, VkDeviceSize staging = 0)
{
    if (kind == COPY) {
        put(env.source, staging, {value});
        const VkBufferCopy region{staging, at, 4};
        vkCmdCopyBuffer(cmd, env.source.buffer, target, 1, &region);
    } else if (kind == FILL) {
        vkCmdFillBuffer(cmd, target, at, 4, value);
    } else {
        uint32_t data = value;
        vkCmdUpdateBuffer(cmd, target, at, 4, &data);
        data = 0xcdcdcdcd;
    }
}

static void test_aliases()
{
    const VkDevice plain = create_device(false);
    timeline_device = true;
    const VkDevice timed = create_device(false);
    timeline_device = false;
    unsigned names = 0;
    for (const char *name : {"vkQueueSubmit2", "vkCmdPipelineBarrier2",
            "vkCmdDispatchIndirect2EXT",
            "vkCmdDispatchIndirectKHR", "vkWaitSemaphores", "vkSignalSemaphore",
            "vkGetSemaphoreCounterValue"}) {
        CHECK(!vkGetDeviceProcAddr(plain, name) && !vkGetDeviceProcAddr(timed, name));
        CHECK(!vk_icdGetInstanceProcAddr(instance, name));
        ++names;
    }
    for (const char *name : {"vkWaitSemaphoresKHR", "vkSignalSemaphoreKHR",
            "vkGetSemaphoreCounterValueKHR"}) {
        CHECK(!vkGetDeviceProcAddr(plain, name) && vkGetDeviceProcAddr(timed, name));
        ++names;
    }
    // Neither device enabled VK_KHR_synchronization2. It is offered with
    // graphics, where the instance resolves its commands.
    for (const char *name : {"vkQueueSubmit2KHR", "vkCmdPipelineBarrier2KHR"}) {
        CHECK(!vkGetDeviceProcAddr(plain, name) && !vkGetDeviceProcAddr(timed, name));
        CHECK(!!vk_icdGetInstanceProcAddr(instance, name) == draw_profile());
        ++names;
    }
    // The timeline extension changes nothing about the dispatch command.
    CHECK(!!vkGetDeviceProcAddr(timed, "vkCmdDispatchIndirect") == compute_expected());
    // The extension can be enabled where it is offered.
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char *const sync2 = VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &sync2;
    VkDevice refused = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(physical, &info, nullptr, &refused) ==
        (draw_profile() ? VK_SUCCESS : VK_ERROR_EXTENSION_NOT_PRESENT));
    if (refused)
        reinterpret_cast<PFN_vkDestroyDevice>(
            vkGetDeviceProcAddr(refused, "vkDestroyDevice"))(refused, nullptr);
    for (VkDevice device : {plain, timed})
        reinterpret_cast<PFN_vkDestroyDevice>(
            vkGetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
    std::printf("PASS aliases (%u names)\n", names);
}

// Host updates through both submit2 exports, on devices with and without
// timeline semaphores: between submissions of one executable buffer, and during
// execution after the stream was validated.
static void test_submit2_host()
{
    unsigned cases = 0;
    for (bool timeline : {false, true}) {
        Env env = create_sync_env(timeline);
        const VkCommandBuffer cmd = allocate(env), late = allocate(env);
        const VkFence fence = fence_object(env);
        const uint32_t recorded[][3] = {{0, 0, 0}, {1, 1, 1}, {LIMIT + 1, 1, 1}};
        const uint32_t rounds[][3] = {{1, 1, 1}, {1, 1, 0}, {2, 3, 4}, {0, 2, 2},
            {2, 0, 2}, {LIMIT, LIMIT, LIMIT}};
        for (const auto &stale : recorded) {
            OK(vkResetCommandBuffer(cmd, 0));
            put(env.args, ARGS, {stale[0], stale[1], stale[2]});
            arm(env);
            begin(cmd);
            indirect(env, cmd);
            OK(vkEndCommandBuffer(cmd));
            CHECK(fixture::packets.empty());
            for (Entry entry : {CORE, KHR}) {
                for (const auto &grid : rounds) {
                    const bool launch = grid[0] && grid[1] && grid[2];
                    put(env.args, ARGS, {grid[0], grid[1], grid[2]});
                    arm(env);
                    SENT(VK_SUCCESS, env, entry, {Batch{{cmd}, {}, {}}}, fence);
                    CHECK(fixture::packets == (launch ? "D" : ""));
                    MARKED(env, launch);
                    if (launch) check_grid(grid[0], grid[1], grid[2]);
                    else check_grids({});
                    OK(vkGetFenceStatus(env.device, fence));
                    OK(vkResetFences(env.device, 1, &fence));
                    ++cases;
                }
            }
        }
        begin(late);
        vkCmdFillBuffer(late, env.args.buffer, 2048, 4, 0x33333333);
        indirect(env, late);
        OK(vkEndCommandBuffer(late));
        for (Entry entry : {CORE, KHR}) {
            for (uint32_t value : {1u, 0u}) {
                put(env.args, ARGS, {value ? 0u : 1u, 1, 1});
                arm(env);
                late_target = &env.args;
                late_value = value;
                fixture::after_copy = late_write;
                SENT(VK_SUCCESS, env, entry, {Batch{{late}, {}, {}}}, fence);
                CHECK(!fixture::after_copy);
                CHECK(fixture::packets == (value ? "TD" : "T"));
                MARKED(env, value != 0);
                if (value) check_grids({{1, 1, 1}});
                else check_grids({});
                OK(vkGetFenceStatus(env.device, fence));
                OK(vkResetFences(env.device, 1, &fence));
                ++cases;
            }
        }
        vkDestroyFence(env.device, fence, nullptr);
        destroy_env(env);
    }
    std::printf("PASS submit2-host (%u cases)\n", cases);
}

// Where the writer sits relative to the indirect dispatch that reads it.
enum Chain { ONE_BUFFER, ONE_BATCH, TWO_BATCHES, BATCH_SEMAPHORE, CALL_SEMAPHORE,
    FROM_LEGACY, TO_LEGACY, SECONDARIES, CHAINS };

static const VkPipelineStageFlags2 consumer_stages[] = {
    VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT};

template <typename Produce>
static void chained(Env &env, Entry entry, Chain chain, VkPipelineStageFlags2 stage,
    Produce produce, std::initializer_list<uint32_t> host, const char *trace, bool launch,
    int line)
{
    const VkCommandBuffer first = allocate(env), second = allocate(env);
    const VkCommandBuffer one = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY),
        two = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    if (chain == SECONDARIES) {
        begin(one);
        produce(one);
        OK(vkEndCommandBuffer(one));
        begin(two);
        indirect(env, two);
        OK(vkEndCommandBuffer(two));
        begin(second);
        vkCmdExecuteCommands(second, 1, &one);
        vkCmdExecuteCommands(second, 1, &two);
    } else if (chain == ONE_BUFFER) {
        begin(second);
        produce(second);
        indirect(env, second);
    } else {
        begin(first);
        produce(first);
        OK(vkEndCommandBuffer(first));
        begin(second);
        indirect(env, second);
    }
    OK(vkEndCommandBuffer(second));
    const VkSemaphore link = binary(env);
    const VkFence fence = fence_object(env), earlier = fence_object(env);
    put(env.args, ARGS, host);
    arm(env);
    const Batch producer{{first}, {}, {{link}}}, consumer{{second}, {{link, 0, stage}}, {}};
    VkResult result = VK_SUCCESS;
    bool separate = false;
    switch (chain) {
    case ONE_BUFFER:
    case SECONDARIES:
        result = send(env, entry, {Batch{{second}, {}, {}}}, fence);
        break;
    case ONE_BATCH:
        result = send(env, entry, {Batch{{first, second}, {}, {}}}, fence);
        break;
    case TWO_BATCHES:
        result = send(env, entry, {Batch{{first}, {}, {}}, Batch{{second}, {}, {}}}, fence);
        break;
    case BATCH_SEMAPHORE:
        result = send(env, entry, {producer, consumer}, fence);
        break;
    default:
        separate = true;
        result = send(env, chain == FROM_LEGACY ? LEGACY : entry, {producer}, earlier);
        if (result == VK_SUCCESS)
            result = send(env, chain == TO_LEGACY ? LEGACY : entry, {consumer}, fence);
        break;
    }
    if (result != VK_SUCCESS || fixture::packets != trace) {
        std::printf("FAIL line %d: %s chain %d result %d trace \"%s\" wanted \"%s\"\n", line,
            entry_names[entry], chain, result, fixture::packets.c_str(), trace);
        std::exit(1);
    }
    check_marker(env, launch, line);
    OK(vkGetFenceStatus(env.device, fence));
    if (separate) OK(vkGetFenceStatus(env.device, earlier));
    if (chain >= BATCH_SEMAPHORE && chain <= TO_LEGACY) CHECK(!consume(env, link));
    vkDestroyFence(env.device, fence, nullptr);
    vkDestroyFence(env.device, earlier, nullptr);
    drop(env, link);
}

// Earlier writes of the queue, transfer and compute, decide a dispatch
// submitted through submit2.
static void test_submit2_order()
{
    unsigned cases = 0;
    for (Entry entry : {CORE, KHR}) {
        for (int chain = 0; chain < CHAINS; ++chain) {
            Env env = create_sync_env(false);
            const auto stage = consumer_stages[chain % 2];
            for (int axis = 0; axis < 3; ++axis) {
                for (int kind = 0; kind < WRITERS; ++kind) {
                    for (uint32_t value : {0u, 1u}) {
                        const auto produce = [&](VkCommandBuffer cmd) {
                            write_word(env, cmd, static_cast<Writer>(kind), env.args.buffer,
                                ARGS + 4 * axis, value);
                            barrier2(entry, cmd);
                        };
                        uint32_t host[3] = {1, 1, 1};
                        host[axis] = value ? 0u : 1u;
                        chained(env, entry, static_cast<Chain>(chain), stage, produce,
                            {host[0], host[1], host[2]}, value ? "TD" : "T", value != 0,
                            __LINE__);
                        CHECK(get(env.args, ARGS + 4 * axis) == value);
                        if (value) check_grids({{1, 1, 1}});
                        else check_grids({});
                        ++cases;
                    }
                }
                // The program stores 60 over a zero or an over-limit count.
                for (uint32_t stale : {0u, LIMIT + 1}) {
                    for (bool by_indirect : {false, true}) {
                        const auto produce = [&](VkCommandBuffer cmd) {
                            bind(env, cmd, WRITE_X + axis);
                            if (by_indirect) vkCmdDispatchIndirect(cmd, env.args.buffer, 1024);
                            else vkCmdDispatch(cmd, 1, 1, 1);
                            barrier2(entry, cmd);
                        };
                        uint32_t host[3] = {1, 1, 1};
                        host[axis] = stale;
                        put(env.args, 1024, {1, 1, 1});
                        chained(env, entry, static_cast<Chain>(chain), stage, produce,
                            {host[0], host[1], host[2]}, "DD", true, __LINE__);
                        CHECK(get(env.args, ARGS + 4 * axis) == 60);
                        std::array<uint32_t, 3> grid{1, 1, 1};
                        grid[axis] = 60;
                        check_grids({{1, 1, 1}, grid});
                        ++cases;
                    }
                }
            }
            destroy_env(env);
        }
        // A host update between the writer's submission and the reader's wins.
        Env env = create_sync_env(false);
        const VkCommandBuffer writer = allocate(env), reader = allocate(env);
        begin(reader);
        indirect(env, reader);
        OK(vkEndCommandBuffer(reader));
        for (int kind = 0; kind < WRITERS; ++kind) {
            for (uint32_t value : {0u, 1u}) {
                OK(vkResetCommandBuffer(writer, 0));
                begin(writer);
                write_word(env, writer, static_cast<Writer>(kind), env.args.buffer, ARGS, value);
                OK(vkEndCommandBuffer(writer));
                put(env.args, ARGS, {value, 1, 1});
                arm(env);
                SENT(VK_SUCCESS, env, entry, {Batch{{writer}, {}, {}}});
                CHECK(get(env.args, ARGS) == value);
                put(env.args, ARGS, {value ? 0u : 1u});
                SENT(VK_SUCCESS, env, entry, {Batch{{reader}, {}, {}}});
                CHECK(fixture::packets == (value ? "T" : "TD"));
                MARKED(env, value == 0);
                if (value) check_grids({});
                else check_grids({{1, 1, 1}});
                ++cases;
            }
        }
        destroy_env(env);
    }
    std::printf("PASS submit2-order (%u cases)\n", cases);
}

// Runs while the fake GPU executes the copy ahead of the dispatch.
static const Env *hook_env;
static Tracked *hook_target;
static bool hook_free_memory;
static unsigned hook_runs;
static void retire_arguments()
{
    CHECK(live_caller);
    live_caller->poison();
    // Freeing bound memory of pending work is invalid usage; the driver keeps
    // the memory for as long as the buffer exists.
    if (hook_free_memory)
        vkFreeMemory(hook_env->device, hook_target->host.memory, nullptr);
    else
        vkDestroyBuffer(hook_env->device, hook_target->host.buffer, nullptr);
    CHECK(alive(*hook_target));
    ++hook_runs;
}

// The submission holds the argument buffer until it completes, and needs none of
// the caller's arrays.
static void test_submit2_lifetime()
{
    unsigned cases = 0;
    for (Entry entry : {CORE, KHR}) {
        for (bool split : {false, true}) {
            for (bool free_memory : {false, true}) {
                Env env = create_sync_env(false);
                Tracked arguments = tracked_arguments(env);
                put(arguments.host, ARGS, {1, 1, 1});
                const VkCommandBuffer first = allocate(env), second = allocate(env);
                if (split) {
                    begin(first);
                    vkCmdFillBuffer(first, env.args.buffer, 2048, 4, 0x55555555);
                    OK(vkEndCommandBuffer(first));
                }
                begin(second);
                if (!split) vkCmdFillBuffer(second, env.args.buffer, 2048, 4, 0x55555555);
                indirect_from(env, second, arguments.host.buffer);
                OK(vkEndCommandBuffer(second));
                const VkSemaphore in = binary(env), out = binary(env);
                const VkFence fence = fence_object(env);
                SENT(VK_SUCCESS, env, entry, {Batch{{}, {}, {{in}}}});
                arm(env);
                hook_env = &env;
                hook_target = &arguments;
                hook_free_memory = free_memory;
                hook_runs = 0;
                fixture::after_copy = retire_arguments;
                std::vector<Batch> list;
                if (split) list = {Batch{{first}, {{in}}, {}}, Batch{{second}, {}, {{out}}}};
                else list = {Batch{{second}, {{in}}, {{out}}}};
                SENT(VK_SUCCESS, env, entry, list, fence);
                CHECK(hook_runs == 1 && fixture::packets == "TD");
                check_grids({{1, 1, 1}});
                MARKED(env, true);
                OK(vkGetFenceStatus(env.device, fence));
                CHECK(consume(env, out) && !consume(env, in));
                if (free_memory) {
                    CHECK(alive(arguments));
                    vkDestroyBuffer(env.device, arguments.host.buffer, nullptr);
                } else {
                    // A destroy deferred during the submission completes at a
                    // later one; consume() above submitted.
                    vkFreeMemory(env.device, arguments.host.memory, nullptr);
                }
                CHECK(!alive(arguments));
                // The recorded buffer is gone: the stream is refused untouched.
                arm(env);
                SENT(VK_ERROR_INITIALIZATION_FAILED, env, entry, {Batch{{second}, {}, {}}});
                CHECK(fixture::packets.empty());
                MARKED(env, false);
                vkDestroyFence(env.device, fence, nullptr);
                drop(env, in);
                drop(env, out);
                destroy_env(env);
                ++cases;
            }
        }
    }
    std::printf("PASS submit2-lifetime (%u cases)\n", cases);
}

// Refusals before execution leave no packet, pin, fence or semaphore change.
static void test_submit2_failures()
{
    enum Refusal { PROTECTED, DEVICE_MASK, UNSIGNALED_WAIT, LATE_BAD_BUFFER,
        NO_SEMAPHORE_MEMORY, REFUSALS };
    unsigned cases = 0;
    for (Entry entry : {CORE, KHR}) {
        for (int refusal = 0; refusal < REFUSALS; ++refusal) {
            Env env = create_sync_env(false);
            Tracked arguments = tracked_arguments(env);
            put(arguments.host, ARGS, {1, 1, 1});
            const VkCommandBuffer writer = allocate(env), reader = allocate(env),
                unfinished = allocate(env);
            begin(writer);
            vkCmdFillBuffer(writer, env.args.buffer, 2048, 4, 0x66666666);
            OK(vkEndCommandBuffer(writer));
            begin(reader, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
            indirect_from(env, reader, arguments.host.buffer);
            OK(vkEndCommandBuffer(reader));
            begin(unfinished);
            const VkSemaphore ready = binary(env), never = binary(env), second = binary(env);
            const VkFence fence = fence_object(env);
            SENT(VK_SUCCESS, env, entry, {Batch{{}, {}, {{ready}}}});
            std::vector<Batch> list{Batch{{writer}, {{ready}}, {}}, Batch{{reader}, {}, {}}};
            Damage damage;
            VkResult wanted = VK_ERROR_INITIALIZATION_FAILED;
            if (refusal == PROTECTED) damage.flags = VK_SUBMIT_PROTECTED_BIT;
            if (refusal == DEVICE_MASK) damage.device_mask = 2;
            if (refusal == UNSIGNALED_WAIT) list[1].waits = {{never}};
            if (refusal == LATE_BAD_BUFFER) list.push_back(Batch{{unfinished}, {}, {}});
            if (refusal == NO_SEMAPHORE_MEMORY) {
                list[1].signals = {{second}};
                wanted = VK_ERROR_OUT_OF_HOST_MEMORY;
                // "ready" is reserved; the second semaphore cannot be.
                osvgpu_vulkan_fixture_fail_semaphore_allocation_after(1);
            }
            arm(env);
            SENT(wanted, env, entry, list, fence, damage);
            osvgpu_vulkan_fixture_fail_semaphore_allocation_after(-1);
            CHECK(fixture::packets.empty() && get(env.args, 2048) != 0x66666666);
            MARKED(env, false);
            check_fence_idle(env, fence, __LINE__);
            CHECK(consume(env, ready) && !consume(env, never) && !consume(env, second));
            // The one-time buffer was neither consumed nor left pending.
            SENT(VK_SUCCESS, env, entry, {Batch{{writer, reader}, {}, {}}}, fence);
            CHECK(fixture::packets == "TD");
            MARKED(env, true);
            destroy_unpinned(env, arguments, __LINE__);
            vkDestroyFence(env.device, fence, nullptr);
            drop(env, ready);
            drop(env, never);
            drop(env, second);
            destroy_env(env);
            ++cases;
        }
        // An over-limit count written by an earlier batch is found at execution.
        for (int axis = 0; axis < 3; ++axis) {
            Env env = create_sync_env(false);
            const VkCommandBuffer writer = allocate(env), reader = allocate(env);
            begin(writer);
            vkCmdFillBuffer(writer, env.args.buffer, ARGS + 4 * axis, 4, LIMIT + 1);
            OK(vkEndCommandBuffer(writer));
            begin(reader);
            indirect(env, reader);
            vkCmdFillBuffer(reader, env.args.buffer, 2048, 4, 0x77777777);
            OK(vkEndCommandBuffer(reader));
            const VkSemaphore out = binary(env);
            const VkFence fence = fence_object(env);
            put(env.args, ARGS, {1, 1, 1});
            arm(env);
            SENT(VK_ERROR_DEVICE_LOST, env, entry,
                {Batch{{writer}, {}, {}}, Batch{{reader}, {}, {{out}}}}, fence);
            CHECK(fixture::packets == "T" && get(env.args, 2048) == 0);
            MARKED(env, false);
            CHECK(vkGetFenceStatus(env.device, fence) != VK_SUCCESS);
            SENT(VK_ERROR_DEVICE_LOST, env, entry, {Batch{{reader}, {}, {}}});
            CHECK(fixture::packets == "T");
            vkDestroyFence(env.device, fence, nullptr);
            drop(env, out);
            destroy_env(env);
            ++cases;
        }
    }
    std::printf("PASS submit2-failures (%u cases)\n", cases);
}

// A submission that would reach the timeline FIFO with an indirect dispatch.
enum Shape { SATISFIED_WAIT, PENDING_WAIT, SIGNAL_ONLY, BEHIND_HEAD, BEHIND_HEAD_BINARY,
    AFTER_ADMISSIBLE_BATCH, SHAPES };

static void test_timeline_refusal()
{
    const uint32_t grids[][3] = {{1, 1, 1}, {0, 1, 1}, {LIMIT + 1, 1, 1}};
    unsigned cases = 0;
    for (Entry entry : {CORE, KHR, LEGACY}) {
        for (int shape = 0; shape < SHAPES; ++shape) {
            for (bool secondary : {false, true}) {
                for (const auto &grid : grids) {
                    Env env = create_sync_env(true);
                    Tracked arguments = tracked_arguments(env);
                    put(arguments.host, ARGS, {grid[0], grid[1], grid[2]});
                    const VkCommandBuffer reader = allocate(env),
                        inner = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY),
                        writer = allocate(env), head = allocate(env);
                    if (secondary) {
                        begin(inner);
                        indirect_from(env, inner, arguments.host.buffer);
                        OK(vkEndCommandBuffer(inner));
                    }
                    begin(reader, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
                    if (secondary) vkCmdExecuteCommands(reader, 1, &inner);
                    else indirect_from(env, reader, arguments.host.buffer);
                    OK(vkEndCommandBuffer(reader));
                    // Admissible on its own; it also references the arguments.
                    begin(writer);
                    vkCmdFillBuffer(writer, arguments.host.buffer, 2048, 4, 0x88888888);
                    OK(vkEndCommandBuffer(writer));
                    begin(head);
                    vkCmdFillBuffer(head, env.args.buffer, 2048, 4, 0x99999999);
                    OK(vkEndCommandBuffer(head));
                    const VkSemaphore gate = timeline_semaphore(env),
                        done = timeline_semaphore(env), made = binary(env), held = binary(env);
                    const VkFence fence = fence_object(env), head_fence = fence_object(env);
                    OK(host_signal(env, gate, 1));
                    const bool pending_head = shape == BEHIND_HEAD || shape == BEHIND_HEAD_BINARY;
                    if (shape == BEHIND_HEAD_BINARY)
                        SENT(VK_SUCCESS, env, entry, {Batch{{}, {}, {{held}}}});
                    if (pending_head)
                        SENT(VK_SUCCESS, env, entry, {Batch{{head}, {{gate, 2}}, {{done, 1}}}},
                            head_fence);
                    Batch batch{{reader}, {}, {}};
                    std::vector<Batch> list;
                    if (shape == SATISFIED_WAIT) batch.waits = {{gate, 1}};
                    if (shape == PENDING_WAIT) batch.waits = {{gate, 2}};
                    if (shape == SIGNAL_ONLY) batch.signals = {{done, 1}};
                    if (shape == BEHIND_HEAD_BINARY) {
                        batch.waits = {{held}};
                        batch.signals = {{made}};
                    }
                    if (shape == AFTER_ADMISSIBLE_BATCH) {
                        list.push_back(Batch{{writer}, {{gate, 1}}, {{made}}});
                        batch.signals = {{done, 1}};
                    }
                    list.push_back(batch);
                    arm(env);
                    const int arrays = osvgpu_vulkan_fixture_timeline_live_arrays();
                    SENT(VK_ERROR_INITIALIZATION_FAILED, env, entry, list, fence);
                    CHECK(osvgpu_vulkan_fixture_timeline_live_arrays() == arrays);
                    CHECK(fixture::packets.empty() && get(arguments.host, 2048) == 0);
                    MARKED(env, false);
                    CHECK(counter(env, gate) == 1 && counter(env, done) == 0);
                    CHECK(vkGetFenceStatus(env.device, fence) == VK_NOT_READY);
                    if (pending_head) {
                        // The refusal left the pending head in place.
                        CHECK(vkGetFenceStatus(env.device, head_fence) == VK_NOT_READY);
                        OK(host_signal(env, gate, 2));
                        CHECK(fixture::packets == "T" && counter(env, done) == 1);
                        OK(vkGetFenceStatus(env.device, head_fence));
                    }
                    CHECK(!osvgpu_vulkan_fixture_timeline_live_arrays());
                    check_fence_idle(env, fence, __LINE__);
                    CHECK(!consume(env, made));
                    CHECK(consume(env, held) == (shape == BEHIND_HEAD_BINARY));
                    // The drained queue takes the same one-time buffer, and the
                    // dispatch follows a host update made after the refusal.
                    const bool launch = grid[0] != 1;
                    put(arguments.host, ARGS, {launch ? 1u : 0u, 1, 1});
                    arm(env);
                    SENT(VK_SUCCESS, env, entry, {Batch{{reader}, {}, {}}}, fence);
                    CHECK(fixture::packets == (launch ? "D" : ""));
                    MARKED(env, launch);
                    destroy_unpinned(env, arguments, __LINE__);
                    if (launch) check_grids({{1, 1, 1}});
                    else check_grids({});
                    vkDestroyFence(env.device, fence, nullptr);
                    vkDestroyFence(env.device, head_fence, nullptr);
                    drop(env, gate);
                    drop(env, done);
                    drop(env, made);
                    drop(env, held);
                    destroy_env(env);
                    ++cases;
                }
            }
        }
        // What decides is the descriptor bind. Direct dispatch with one is
        // refused too; an empty direct dispatch without one is admitted; an
        // empty indirect dispatch without one is not.
        Env env = create_sync_env(true);
        const VkCommandBuffer cmd = allocate(env);
        const VkSemaphore gate = timeline_semaphore(env), done = timeline_semaphore(env);
        OK(host_signal(env, gate, 1));
        uint64_t signal = 0;
        for (int kind = 0; kind < 3; ++kind) {
            OK(vkResetCommandBuffer(cmd, 0));
            begin(cmd);
            if (kind == 0) {
                bind(env, cmd);
                vkCmdDispatch(cmd, 1, 1, 1);
            } else {
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, env.pipeline);
                if (kind == 1) vkCmdDispatch(cmd, 0, 1, 1);
                else vkCmdDispatchIndirect(cmd, env.args.buffer, ARGS);
            }
            OK(vkEndCommandBuffer(cmd));
            put(env.args, ARGS, {0, 1, 1});
            arm(env);
            SENT(kind == 1 ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED, env, entry,
                {Batch{{cmd}, {{gate, 1}}, {{done, signal + 1}}}});
            if (kind == 1) ++signal;
            CHECK(fixture::packets.empty() && counter(env, done) == signal);
            MARKED(env, false);
            ++cases;
        }
        drop(env, gate);
        drop(env, done);
        destroy_env(env);
    }
    std::printf("PASS timeline-refusal (%u cases)\n", cases);
}

// Writes that the timeline FIFO executes after a host signal, then a dispatch
// that reads them on the drained queue.
static void test_timeline_visibility()
{
    unsigned cases = 0;
    for (Entry entry : {CORE, KHR, LEGACY}) {
        Env env = create_sync_env(true);
        for (int kind = 0; kind < WRITERS; ++kind) {
            for (bool secondary : {false, true}) {
                for (int axis = 0; axis < 3; ++axis) {
                    for (uint32_t value : {0u, 1u}) {
                        const VkCommandBuffer writer = allocate(env), reader = allocate(env),
                            inner = allocate(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
                        const auto produce = [&](VkCommandBuffer cmd) {
                            write_word(env, cmd, static_cast<Writer>(kind), env.args.buffer,
                                ARGS + 4 * axis, value);
                            barrier2(entry, cmd);
                        };
                        if (secondary) {
                            begin(inner);
                            produce(inner);
                            OK(vkEndCommandBuffer(inner));
                        }
                        begin(writer);
                        if (secondary) vkCmdExecuteCommands(writer, 1, &inner);
                        else produce(writer);
                        OK(vkEndCommandBuffer(writer));
                        begin(reader);
                        indirect(env, reader);
                        OK(vkEndCommandBuffer(reader));
                        const VkSemaphore gate = timeline_semaphore(env),
                            done = timeline_semaphore(env), link = binary(env);
                        const VkFence fence = fence_object(env), later = fence_object(env);
                        uint32_t host[3] = {1, 1, 1};
                        host[axis] = value ? 0u : 1u;
                        put(env.args, ARGS, {host[0], host[1], host[2]});
                        arm(env);
                        SENT(VK_SUCCESS, env, entry,
                            {Batch{{writer}, {{gate, 1}}, {{done, 1}, {link}}}}, fence);
                        CHECK(fixture::packets.empty() && counter(env, done) == 0);
                        CHECK(host_wait(env, done, 1) == VK_TIMEOUT);
                        // A host update while the writer is pending: first a
                        // count that would lose the device if a dispatch ran now.
                        put(env.args, ARGS + 4 * axis, {LIMIT + 1});
                        SENT(VK_ERROR_INITIALIZATION_FAILED, env, entry,
                            {Batch{{reader}, {}, {}}}, later);
                        CHECK(fixture::packets.empty());
                        MARKED(env, false);
                        CHECK(vkGetFenceStatus(env.device, later) == VK_NOT_READY);
                        put(env.args, ARGS + 4 * axis, {host[axis]});
                        CHECK(get(env.args, ARGS + 4 * axis) != value);
                        OK(host_signal(env, gate, 1));
                        CHECK(fixture::packets == "T" && counter(env, done) == 1);
                        OK(host_wait(env, done, 1));
                        OK(vkGetFenceStatus(env.device, fence));
                        CHECK(get(env.args, ARGS + 4 * axis) == value);
                        SENT(VK_SUCCESS, env, entry,
                            {Batch{{reader}, {{link, 0, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT}},
                                {}}}, later);
                        CHECK(fixture::packets == (value ? "TD" : "T"));
                        MARKED(env, value != 0);
                        if (value) check_grids({{1, 1, 1}});
                        else check_grids({});
                        OK(vkGetFenceStatus(env.device, later));
                        CHECK(!consume(env, link));
                        // A host update after the drain replaces the value.
                        put(env.args, ARGS + 4 * axis, {host[axis]});
                        arm(env);
                        SENT(VK_SUCCESS, env, entry, {Batch{{reader}, {}, {}}});
                        CHECK(fixture::packets == (host[axis] ? "D" : ""));
                        MARKED(env, host[axis] != 0);
                        if (host[axis]) check_grids({{1, 1, 1}});
                        else check_grids({});
                        CHECK(!osvgpu_vulkan_fixture_timeline_live_arrays());
                        vkDestroyFence(env.device, fence, nullptr);
                        vkDestroyFence(env.device, later, nullptr);
                        drop(env, gate);
                        drop(env, done);
                        drop(env, link);
                        ++cases;
                    }
                }
            }
        }
        destroy_env(env);
        // Two pending writers released one at a time: the queue takes the
        // dispatch only after the last, and it reads that one's value.
        for (uint32_t last : {0u, 1u}) {
            Env two = create_sync_env(true);
            const VkCommandBuffer first = allocate(two), second = allocate(two),
                reader = allocate(two);
            begin(first);
            write_word(two, first, COPY, two.args.buffer, ARGS, last ? 0u : 1u, 0);
            OK(vkEndCommandBuffer(first));
            begin(second);
            write_word(two, second, COPY, two.args.buffer, ARGS, last, 4);
            OK(vkEndCommandBuffer(second));
            begin(reader);
            indirect(two, reader);
            OK(vkEndCommandBuffer(reader));
            const VkSemaphore gate = timeline_semaphore(two), done = timeline_semaphore(two);
            put(two.args, ARGS, {LIMIT + 1, 1, 1});
            arm(two);
            SENT(VK_SUCCESS, two, entry, {Batch{{first}, {{gate, 1}}, {{done, 1}}}});
            SENT(VK_SUCCESS, two, entry, {Batch{{second}, {{gate, 2}}, {{done, 2}}}});
            // The copy reads its source when it executes.
            OK(host_signal(two, gate, 1));
            CHECK(fixture::packets == "T" && counter(two, done) == 1);
            CHECK(get(two.args, ARGS) == (last ? 0u : 1u));
            SENT(VK_ERROR_INITIALIZATION_FAILED, two, entry, {Batch{{reader}, {}, {}}});
            CHECK(fixture::packets == "T");
            put(two.args, ARGS, {LIMIT + 1});
            OK(host_signal(two, gate, 2));
            CHECK(fixture::packets == "TT" && counter(two, done) == 2);
            SENT(VK_SUCCESS, two, entry, {Batch{{reader}, {}, {}}});
            CHECK(fixture::packets == (last ? "TTD" : "TT"));
            MARKED(two, last != 0);
            if (last) check_grids({{1, 1, 1}});
            else check_grids({});
            drop(two, gate);
            drop(two, done);
            destroy_env(two);
            ++cases;
        }
        // A compute store, then a deferred copy of the stored word, then the
        // dispatch that reads the copy.
        Env env3 = create_sync_env(true);
        const VkCommandBuffer store = allocate(env3), move = allocate(env3),
            reader = allocate(env3);
        begin(store);
        bind(env3, store, WRITE_X);
        vkCmdDispatch(store, 1, 1, 1);
        OK(vkEndCommandBuffer(store));
        begin(move);
        const VkBufferCopy region{ARGS, NEXT, 4};
        vkCmdCopyBuffer(move, env3.args.buffer, env3.args.buffer, 1, &region);
        OK(vkEndCommandBuffer(move));
        begin(reader);
        indirect(env3, reader, NEXT);
        OK(vkEndCommandBuffer(reader));
        const VkSemaphore gate = timeline_semaphore(env3), done = timeline_semaphore(env3);
        put(env3.args, ARGS, {0});
        put(env3.args, NEXT, {0, 1, 1});
        arm(env3);
        SENT(VK_SUCCESS, env3, entry, {Batch{{store}, {}, {}}});
        CHECK(fixture::packets == "D" && get(env3.args, ARGS) == 60);
        SENT(VK_SUCCESS, env3, entry, {Batch{{move}, {{gate, 1}}, {{done, 1}}}});
        CHECK(get(env3.args, NEXT) == 0);
        OK(host_signal(env3, gate, 1));
        CHECK(get(env3.args, NEXT) == 60);
        std::memset(env3.marker.raw, 0xa5, static_cast<size_t>(env3.marker.total));
        SENT(VK_SUCCESS, env3, entry, {Batch{{reader}, {}, {}}});
        CHECK(fixture::packets == "DTD");
        MARKED(env3, true);
        check_grids({{1, 1, 1}, {60, 1, 1}});
        drop(env3, gate);
        drop(env3, done);
        destroy_env(env3);
        ++cases;
    }
    std::printf("PASS timeline-visibility (%u cases)\n", cases);
}

// A deferred writer holds the argument buffer until the FIFO has executed it.
static void test_timeline_lifetime()
{
    unsigned cases = 0;
    for (Entry entry : {CORE, KHR, LEGACY}) {
        for (int kind = 0; kind < WRITERS; ++kind) {
            Env env = create_sync_env(true);
            Tracked arguments = tracked_arguments(env);
            put(arguments.host, ARGS, {0, 1, 1});
            const VkCommandBuffer writer = allocate(env), reader = allocate(env);
            begin(writer);
            write_word(env, writer, static_cast<Writer>(kind), arguments.host.buffer, ARGS, 1);
            OK(vkEndCommandBuffer(writer));
            begin(reader);
            indirect_from(env, reader, arguments.host.buffer);
            OK(vkEndCommandBuffer(reader));
            const VkSemaphore gate = timeline_semaphore(env), done = timeline_semaphore(env);
            arm(env);
            SENT(VK_SUCCESS, env, entry, {Batch{{writer}, {{gate, 1}}, {{done, 1}}}});
            vkDestroyBuffer(env.device, arguments.host.buffer, nullptr);
            CHECK(alive(arguments) && fixture::packets.empty());
            SENT(VK_ERROR_INITIALIZATION_FAILED, env, entry, {Batch{{reader}, {}, {}}});
            CHECK(alive(arguments) && fixture::packets.empty());
            OK(host_signal(env, gate, 1));
            CHECK(fixture::packets == "T" && counter(env, done) == 1);
            // The write landed, and the drain finished the deferred destroy.
            CHECK(get(arguments.host, ARGS) == 1 && !alive(arguments));
            SENT(VK_ERROR_INITIALIZATION_FAILED, env, entry, {Batch{{reader}, {}, {}}});
            CHECK(fixture::packets == "T");
            MARKED(env, false);
            CHECK(!osvgpu_vulkan_fixture_timeline_live_arrays());
            vkFreeMemory(env.device, arguments.host.memory, nullptr);
            drop(env, gate);
            drop(env, done);
            destroy_env(env);
            ++cases;
        }
    }
    std::printf("PASS timeline-lifetime (%u cases)\n", cases);
}

// ---------------------------------------------------------------------------

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr, *path = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strncmp(argv[i], "--profile=", 10)) fixture::profile = argv[i] + 10;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else path = argv[i];
    }
    const bool queries_only = only && !std::strcmp(only, "launcher-queries");
    if (!queries_only) {
        FILE *file = std::fopen(path ? path : "compute.spv", "rb");
        CHECK(file);
        uint32_t word;
        while (std::fread(&word, 4, 1, file) == 1) shader.push_back(word);
        std::fclose(file);
        CHECK(!shader.empty());
    }

    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(create);
    const char *extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = 1;
    info.ppEnabledExtensionNames = &extension;
    OK(create(&info, nullptr, &instance));
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#define LOAD(name) name = reinterpret_cast<PFN_##name>( \
        vk_icdGetInstanceProcAddr(instance, #name)); CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    std::printf("backend: fake WDDM, profile %s, build gate %d\n", fixture::profile.c_str(),
        OSVGPU_VULKAN_TEST_COMPUTE);

    const auto wants = [only](const char *name) { return !only || !std::strcmp(only, name); };
    unsigned groups = 0;
    if (queries_only) { test_launcher_queries(); ++groups; }
    const bool storage_only = only && !std::strcmp(only, "storage-dispatch");
    if (storage_only && compute_expected()) { test_storage_dispatch(); ++groups; }
    // "direct" alone needs no indirect entry point.
    if (wants("gating")) { test_gating(); ++groups; }
    if (wants("aliases")) { test_aliases(); ++groups; }
    if (compute_expected() && !queries_only && !storage_only) {
        if (wants("direct") || wants("direct-coverage")) {
            test_direct(wants("direct-coverage"));
            ++groups;
        }
        // Every other group needs the command.
        if (!only || (std::strcmp(only, "direct") && std::strcmp(only, "direct-coverage") &&
                std::strcmp(only, "gating") && std::strcmp(only, "aliases"))) {
            const VkDevice device = create_device(false);
            CHECK(vkGetDeviceProcAddr(device, "vkCmdDispatchIndirect"));
            reinterpret_cast<PFN_vkDestroyDevice>(
                vkGetDeviceProcAddr(device, "vkDestroyDevice"))(device, nullptr);
        }
        if (wants("grids")) { test_grids(); ++groups; }
        if (wants("short-storage")) { test_short_storage(); ++groups; }
        if (wants("offsets")) { test_offsets(); ++groups; }
        if (wants("over-limit")) { test_over_limit(); ++groups; }
        if (wants("host-rewrite")) { test_host_rewrite(); ++groups; }
        if (wants("order-transfer")) { test_order_transfer(); ++groups; }
        if (wants("order-compute")) { test_order_compute(); ++groups; }
        if (wants("recording-rejections")) { test_recording_rejections(); ++groups; }
        if (wants("submit-rejections")) { test_submit_rejections(); ++groups; }
        if (wants("late-rewrite")) { test_late_rewrite(); ++groups; }
        if (wants("submit2-host")) { test_submit2_host(); ++groups; }
        if (wants("submit2-order")) { test_submit2_order(); ++groups; }
        if (wants("submit2-lifetime")) { test_submit2_lifetime(); ++groups; }
        if (wants("submit2-failures")) { test_submit2_failures(); ++groups; }
        if (wants("timeline-refusal")) { test_timeline_refusal(); ++groups; }
        if (wants("timeline-visibility")) { test_timeline_visibility(); ++groups; }
        if (wants("timeline-lifetime")) { test_timeline_lifetime(); ++groups; }
        if (fixture::profile == "full") {
            if (wants("conditional")) { test_conditional(); ++groups; }
        }
    }
    vkDestroyInstance(instance, nullptr);
    CHECK(groups);
    // Every allocation of the closed devices is gone, except where a lost
    // device was torn down.
    std::printf("RESULT pass groups=%u live_allocations=%zu\n", groups,
        fixture::allocations.size());
    return 0;
}
