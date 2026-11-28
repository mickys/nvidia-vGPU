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
    const char *const names[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME};
    info.enabledExtensionCount = conditional ? 2 : 1;
    info.ppEnabledExtensionNames = names;
    VkPhysicalDeviceConditionalRenderingFeaturesEXT feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    feature.conditionalRendering = VK_TRUE;
    if (conditional) info.pNext = &feature;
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

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr, *path = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strncmp(argv[i], "--profile=", 10)) fixture::profile = argv[i] + 10;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else path = argv[i];
    }
    FILE *file = std::fopen(path ? path : "compute.spv", "rb");
    CHECK(file);
    uint32_t word;
    while (std::fread(&word, 4, 1, file) == 1) shader.push_back(word);
    std::fclose(file);
    CHECK(!shader.empty());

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
    // "direct" alone needs no indirect entry point.
    if (wants("gating")) { test_gating(); ++groups; }
    if (compute_expected()) {
        if (wants("direct") || wants("direct-coverage")) {
            test_direct(wants("direct-coverage"));
            ++groups;
        }
        // Every other group needs the command.
        if (!only || (std::strcmp(only, "direct") && std::strcmp(only, "direct-coverage") &&
                std::strcmp(only, "gating"))) {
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
