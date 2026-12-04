// SPDX-License-Identifier: MIT
// Native checks of compute and synchronization commands through the Vulkan
// loader and the installed ICD, on a miniport with the compute profile.
//
//   test_vulkan_compute_sync_native.exe <vulkan-1.dll> [--only=<group>] [--icd=<icd.dll>]
//
// Without --icd the loader selects the installed ICD. --icd loads one DLL
// through VK_LUNARG_direct_driver_loading (exclusive) instead; it is for
// controls with a deliberately broken driver.
//
// compute.spv (tests/spirv/compute.spvasm) must be in the working directory.
// Every invocation stores 60 at byte 12 of the bound storage view; the miniport
// runs no other program. Two invocations would race on that word, so every grid
// here has one invocation or none. A dispatch therefore shows as "ran" or "did
// not run". Every check reads memory back, after a dependency to the host.
//
// Groups:
//   dispatch-indirect  vkCmdDispatchIndirect: counts read from the buffer when
//                      the queue executes, at the given offset, from host and
//                      transfer writes.
//   headless           vkCreateHeadlessSurfaceEXT: the driver holds the surface
//                      it created, seen through the surface support query.
//   wait-events        vkCmdWaitEvents after host and device signals: transfer
//                      and compute-to-transfer dependencies and the layout
//                      transitions of its image barriers, read back; a compute
//                      stage wait behind long work, whose event the host sees
//                      unset while the queue has not reached it.
//   wait-idle          vkQueueWaitIdle and vkDeviceWaitIdle while a submission
//                      is pending: when the wait is called its fence is not
//                      signaled and the event its last command sets is unset;
//                      both are set when the wait returns, and its stores can
//                      be read. The host reads no memory the pending work writes.
//
// The only host signal of an event a submitted command buffer waits on happens
// before the submission: VUID-vkSetEvent-event-09543 forbids a later one.
#define VK_NO_PROTOTYPES
#include "vulkan_native_probe.hpp"
#include <windows.h>
#include <vulkan/vulkan.h>
#include "vulkan_limit_gates.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <vector>

static unsigned checks, failures, group_failures;

// Ends the process at once. The queue worker may still be inside the driver, so
// the C runtime's exit path is not safe, and it can lose the exit status.
[[noreturn]] static void abandon()
{
    std::fflush(stdout);
    TerminateProcess(GetCurrentProcess(),
        static_cast<UINT>(vulkan_probe::finish("vulkan checks", 1)));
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
#define EXPECT(expression) do { \
    ++checks; \
    if (!(expression)) { \
        ++failures; \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
    } \
} while (0)

#define GLOBAL_FUNCTIONS(X) \
    X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties)
#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) X(vkCreateComputePipelines) \
    X(vkDestroyPipeline) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) X(vkFreeCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) \
    X(vkWaitForFences) X(vkGetFenceStatus) X(vkQueueSubmit) X(vkCmdPipelineBarrier) \
    X(vkCmdCopyBuffer) X(vkCmdFillBuffer) X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) \
    X(vkCmdDispatch) X(vkCmdDispatchIndirect) X(vkCmdExecuteCommands) \
    X(vkQueueWaitIdle) X(vkDeviceWaitIdle) X(vkCreateSemaphore) X(vkDestroySemaphore) \
    X(vkCreateEvent) X(vkDestroyEvent) \
    X(vkGetEventStatus) X(vkSetEvent) X(vkResetEvent) X(vkCmdSetEvent) X(vkCmdResetEvent) \
    X(vkCmdWaitEvents) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer)

static PFN_vkGetInstanceProcAddr get_instance_proc;
static PFN_vkGetInstanceProcAddr direct_icd; // --icd
#define DECLARE(name) static PFN_##name name;
GLOBAL_FUNCTIONS(DECLARE)
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

static const VkDeviceSize BYTES = 4096;  // size of every buffer
static const VkDeviceSize STORE = 12;    // the program's store in its view
static const VkDeviceSize ARGS = 256;    // the arguments most cases read
static const VkDeviceSize OTHER = 512;   // a second argument block
static const uint32_t POISON = 0xa5a5a5a5u;
static const uint32_t RAN = 60;
static const uint64_t SECONDS_30 = 30000000000ull;

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr; // the buffer's first byte
};

// Descriptor sets: the marker the observed dispatch writes, and the buffer of
// the dispatches whose store a transfer or an idle wait depends on.
enum { MARKER, TAIL, SETS };

struct Env {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSet sets[SETS] = {};
    VkFence fence = VK_NULL_HANDLE;
    Buffer args, marker, source, tail, second, third;
};

template <class T> static void load(T &out, PFN_vkVoidFunction in)
{
    std::memcpy(&out, &in, sizeof(out));
}

static Buffer create_buffer(Env &env, VkBufferUsageFlags usage)
{
    Buffer out;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = BYTES;
    info.usage = usage;
    OK(vkCreateBuffer(env.device, &info, nullptr, &out.buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(env.device, out.buffer, &requirements);
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetPhysicalDeviceMemoryProperties(env.physical, &memory);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    while (allocate.memoryTypeIndex < memory.memoryTypeCount &&
        (!(requirements.memoryTypeBits & (1u << allocate.memoryTypeIndex)) ||
         (memory.memoryTypes[allocate.memoryTypeIndex].propertyFlags & wanted) != wanted))
        ++allocate.memoryTypeIndex;
    NEED(allocate.memoryTypeIndex < memory.memoryTypeCount);
    allocate.allocationSize = requirements.size;
    OK(vkAllocateMemory(env.device, &allocate, nullptr, &out.memory));
    OK(vkBindBufferMemory(env.device, out.buffer, out.memory, 0));
    void *mapped = nullptr;
    OK(vkMapMemory(env.device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.data = static_cast<uint8_t *>(mapped);
    std::memset(out.data, 0, static_cast<size_t>(BYTES));
    return out;
}

static void destroy_buffer(Env &env, Buffer &buffer)
{
    vkDestroyBuffer(env.device, buffer.buffer, nullptr);
    vkFreeMemory(env.device, buffer.memory, nullptr);
    buffer = {};
}

static void open_instance(Env &env, const std::vector<const char *> &extensions)
{
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    std::vector<const char *> names = extensions;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (direct_icd) {
        std::memcpy(&driver.pfnGetInstanceProcAddr, &direct_icd, sizeof(direct_icd));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        info.pNext = &list;
        names.push_back(VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME);
        info.enabledExtensionCount = static_cast<uint32_t>(names.size());
        info.ppEnabledExtensionNames = names.data();
    }
    OK(vkCreateInstance(&info, nullptr, &env.instance));
#define LOAD(name) load(name, get_instance_proc(env.instance, #name)); NEED(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 0;
    OK(vkEnumeratePhysicalDevices(env.instance, &count, nullptr));
    NEED(count == 1);
    OK(vkEnumeratePhysicalDevices(env.instance, &count, &env.physical));
    VkQueueFamilyProperties families[16];
    vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &count, nullptr);
    NEED(count && count <= 16);
    vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &count, families);
    const VkQueueFlags needed = VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT |
        VK_QUEUE_TRANSFER_BIT;
    for (env.family = 0; env.family < count; ++env.family)
        if ((families[env.family].queueFlags & needed) == needed) break;
    NEED(env.family < count);
    // Every device command from here on goes through the limit gates.
    limit_gates::begin(env.instance, env.physical, get_instance_proc, vkGetDeviceProcAddr);
    vkGetDeviceProcAddr = limit_gates::get_device_proc_addr;
}

// Added by test_vulkan_synchronization2.cpp, which includes this file for its
// harness: device extensions beyond maintenance1 and their feature chain.
static std::vector<const char *> extra_device_extensions;
static const void *extra_device_chain;

static void create_device(Env &env)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = env.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    // This driver records vkCmdFillBuffer only with maintenance1 enabled.
    std::vector<const char *> extensions{VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    extensions.insert(extensions.end(), extra_device_extensions.begin(),
        extra_device_extensions.end());
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = extra_device_chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    OK(vkCreateDevice(env.physical, &info, nullptr, &env.device));
#define LOAD(name) load(name, vkGetDeviceProcAddr(env.device, #name)); NEED(name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    vkGetDeviceQueue(env.device, env.family, 0, &env.queue);
    NEED(env.queue);
}

static void create_compute_env(Env &env)
{
    create_device(env);
    const VkDevice device = env.device;
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = env.family;
    OK(vkCreateCommandPool(device, &pool, nullptr, &env.pool));
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    OK(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &env.set_layout));
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &env.set_layout;
    OK(vkCreatePipelineLayout(device, &layout, nullptr, &env.layout));
    static uint32_t words[4096];
    FILE *file = std::fopen("compute.spv", "rb");
    NEED(file);
    const size_t bytes = std::fread(words, 1, sizeof(words), file);
    NEED(!std::ferror(file) && std::feof(file) && bytes && !(bytes % 4));
    std::fclose(file);
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = bytes;
    module_info.pCode = words;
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
    env.args = create_buffer(env, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    env.marker = create_buffer(env, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    env.source = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    env.tail = create_buffer(env, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    env.second = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    env.third = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, SETS};
    VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptors.maxSets = SETS;
    descriptors.poolSizeCount = 1;
    descriptors.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(device, &descriptors, nullptr, &env.descriptors));
    VkDescriptorSetLayout layouts[SETS];
    for (auto &item : layouts) item = env.set_layout;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = env.descriptors;
    allocate.descriptorSetCount = SETS;
    allocate.pSetLayouts = layouts;
    OK(vkAllocateDescriptorSets(device, &allocate, env.sets));
    const VkDescriptorBufferInfo views[SETS] = {
        {env.marker.buffer, 0, 256},
        {env.tail.buffer, 0, 256},
    };
    for (int i = 0; i < SETS; ++i) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = env.sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &views[i];
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(vkCreateFence(device, &fence, nullptr, &env.fence));
}

static void destroy_compute_env(Env &env)
{
    const VkDevice device = env.device;
    vkDestroyFence(device, env.fence, nullptr);
    vkDestroyCommandPool(device, env.pool, nullptr);
    vkDestroyDescriptorPool(device, env.descriptors, nullptr);
    destroy_buffer(env, env.args);
    destroy_buffer(env, env.marker);
    destroy_buffer(env, env.source);
    destroy_buffer(env, env.tail);
    destroy_buffer(env, env.second);
    destroy_buffer(env, env.third);
    vkDestroyPipeline(device, env.pipeline, nullptr);
    vkDestroyPipelineLayout(device, env.layout, nullptr);
    vkDestroyDescriptorSetLayout(device, env.set_layout, nullptr);
    vkDestroyDevice(device, nullptr);
}

static void put(Buffer &buffer, VkDeviceSize offset, uint32_t x, uint32_t y, uint32_t z)
{
    // Group counts for vkCmdDispatchIndirect, read from here or copied from here.
    limit_gates::indirect_counts(x, y, z);
    const uint32_t words[3] = {x, y, z};
    std::memcpy(buffer.data + offset, words, sizeof(words));
}

static uint32_t word(const Buffer &buffer, VkDeviceSize offset)
{
    uint32_t value = 0;
    std::memcpy(&value, buffer.data + offset, sizeof(value));
    return value;
}

static VkCommandBuffer begin(Env &env)
{
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = env.pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &allocate, &cb));
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(cb, &info));
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, env.pipeline);
    return cb;
}

static void bind(Env &env, VkCommandBuffer cb, int set)
{
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, env.layout, 0, 1,
        &env.sets[set], 0, nullptr);
}

static void memory_barrier(VkCommandBuffer cb, VkPipelineStageFlags from,
    VkAccessFlags written, VkPipelineStageFlags to, VkAccessFlags read)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = read;
    vkCmdPipelineBarrier(cb, from, to, 0, 1, &barrier, 0, nullptr, 0, nullptr);
}

// Makes the shader and transfer writes of the command buffer visible to the host.
static void finish(VkCommandBuffer cb)
{
    memory_barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        VK_ACCESS_HOST_READ_BIT);
    OK(vkEndCommandBuffer(cb));
}

static void submit_and_wait(Env &env, VkCommandBuffer cb)
{
    OK(vkResetFences(env.device, 1, &env.fence));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    OK(vkQueueSubmit(env.queue, 1, &submit, env.fence));
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
}

// True if the observed dispatch ran, false if it did not. Any other byte of the
// marker buffer must still hold the poison.
static bool marker_ran(Env &env)
{
    const uint32_t value = word(env.marker, STORE);
    bool intact = true;
    for (VkDeviceSize i = 0; i < BYTES; ++i)
        if ((i < STORE || i >= STORE + 4) && env.marker.data[i] != 0xa5) intact = false;
    EXPECT(intact);
    EXPECT(value == RAN || value == POISON);
    return value == RAN;
}

static void poison_marker(Env &env)
{
    std::memset(env.marker.data, 0xa5, static_cast<size_t>(BYTES));
}

static void report(const char *group, const char *name, bool ran, bool wanted)
{
    EXPECT(ran == wanted);
    std::printf("%s %s %s ran=%d expected=%d\n", ran == wanted ? "PASS" : "FAIL",
        group, name, ran, wanted);
}

// "prepare" records what runs before the indirect dispatch; "after_record"
// runs on the host between recording and submission.
static void indirect_case(Env &env, const char *name, bool wanted, VkDeviceSize offset,
    const std::function<void(VkCommandBuffer)> &prepare = {},
    const std::function<void()> &after_record = {})
{
    poison_marker(env);
    VkCommandBuffer cb = begin(env);
    if (prepare) prepare(cb);
    bind(env, cb, MARKER);
    vkCmdDispatchIndirect(cb, env.args.buffer, offset);
    finish(cb);
    if (after_record) after_record();
    submit_and_wait(env, cb);
    report("dispatch-indirect", name, marker_ran(env), wanted);
    vkFreeCommandBuffers(env.device, env.pool, 1, &cb);
}

static void run_dispatch_indirect(Env &env)
{
    const auto host = [&](uint32_t x, uint32_t y, uint32_t z) {
        std::memset(env.args.data, 0, static_cast<size_t>(BYTES));
        put(env.args, ARGS, x, y, z);
    };
    host(1, 1, 1);
    indirect_case(env, "host-1x1x1", true, ARGS);
    host(0, 1, 1);
    indirect_case(env, "x-zero", false, ARGS);
    host(1, 0, 1);
    indirect_case(env, "y-zero", false, ARGS);
    host(1, 1, 0);
    indirect_case(env, "z-zero", false, ARGS);
    // The offset selects the block: swapping the two blocks swaps the results.
    host(0, 0, 0);
    put(env.args, OTHER, 1, 1, 1);
    indirect_case(env, "offset-empty-block", false, ARGS);
    indirect_case(env, "offset-other-block", true, OTHER);
    host(1, 1, 1);
    indirect_case(env, "offset-swapped-first", true, ARGS);
    indirect_case(env, "offset-swapped-other", false, OTHER);
    // An offset that is a multiple of 4 only, and the last one the buffer holds.
    // The words around each block make a misread block empty.
    host(0, 0, 0);
    put(env.args, 1028, 1, 1, 1);
    indirect_case(env, "offset-4-aligned", true, 1028);
    indirect_case(env, "offset-4-before", false, 1024);
    host(0, 0, 0);
    put(env.args, BYTES - 12, 1, 1, 1);
    indirect_case(env, "offset-end-of-buffer", true, BYTES - 12);
    // The counts are not read while recording.
    host(0, 0, 0);
    indirect_case(env, "host-write-after-record", true, ARGS, {},
        [&] { put(env.args, ARGS, 1, 1, 1); });
    host(1, 1, 1);
    indirect_case(env, "host-clear-after-record", false, ARGS, {},
        [&] { put(env.args, ARGS, 0, 0, 0); });
    // Counts written by earlier GPU work of the same command buffer. Only
    // transfers can write them here: the shader writes nothing but 60.
    const auto transfer_barrier = [](VkCommandBuffer cb) {
        memory_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    };
    host(1, 1, 1);
    indirect_case(env, "transfer-fill-zero", false, ARGS, [&](VkCommandBuffer cb) {
        vkCmdFillBuffer(cb, env.args.buffer, ARGS, 12, 0);
        transfer_barrier(cb);
    });
    host(0, 0, 0);
    put(env.source, 0, 1, 1, 1);
    indirect_case(env, "transfer-copy-ones", true, ARGS, [&](VkCommandBuffer cb) {
        const VkBufferCopy region{0, ARGS, 12};
        vkCmdCopyBuffer(cb, env.source.buffer, env.args.buffer, 1, &region);
        transfer_barrier(cb);
    });
    EXPECT(word(env.args, ARGS) == 1 && word(env.args, ARGS + 8) == 1);
}

// ---- wait-events -------------------------------------------------------------
static VkEvent create_event(Env &env)
{
    VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event = VK_NULL_HANDLE;
    OK(vkCreateEvent(env.device, &info, nullptr, &event));
    EXPECT(vkGetEventStatus(env.device, event) == VK_EVENT_RESET);
    return event;
}

static void pattern(Buffer &buffer, uint8_t seed)
{
    for (VkDeviceSize i = 0; i < BYTES; ++i)
        buffer.data[i] = static_cast<uint8_t>(seed + i * 7 + (i >> 8));
}

static bool same(const Buffer &a, const Buffer &b)
{
    return !std::memcmp(a.data, b.data, static_cast<size_t>(BYTES));
}

static void copy_all(VkCommandBuffer cb, const Buffer &from, const Buffer &to)
{
    const VkBufferCopy region{0, 0, BYTES};
    vkCmdCopyBuffer(cb, from.buffer, to.buffer, 1, &region);
}

static void host_readable(VkCommandBuffer cb)
{
    memory_barrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
}

static void wait_with_memory(VkCommandBuffer cb, uint32_t count, const VkEvent *events,
    VkPipelineStageFlags from, VkAccessFlags written, VkPipelineStageFlags to,
    VkAccessFlags read)
{
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = read;
    vkCmdWaitEvents(cb, count, events, from, to, 1, &barrier, 0, nullptr, 0, nullptr);
}

static void passed(const char *group, const char *name, unsigned before)
{
    std::printf("%s %s %s\n", failures == before ? "PASS" : "FAIL", group, name);
}

// A command buffer with transfer work only: nothing is bound.
static VkCommandBuffer begin_transfer(Env &env,
    VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
{
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = env.pool;
    allocate.level = level;
    allocate.commandBufferCount = 1;
    VkCommandBuffer cb = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(env.device, &allocate, &cb));
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (level == VK_COMMAND_BUFFER_LEVEL_SECONDARY) info.pInheritanceInfo = &inheritance;
    OK(vkBeginCommandBuffer(cb, &info));
    return cb;
}

static void test_wait_transfer(Env &env)
{
    const VkAccessFlags read = VK_ACCESS_TRANSFER_READ_BIT;
    const VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    const VkEvent first = create_event(env), second = create_event(env);
    unsigned before = failures;
    // Signaled by the host before the submission.
    pattern(env.source, 11);
    std::memset(env.second.data, 0, static_cast<size_t>(BYTES));
    VkCommandBuffer cb = begin_transfer(env);
    wait_with_memory(cb, 1, &first, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_WRITE_BIT,
        transfer, read);
    copy_all(cb, env.source, env.second);
    host_readable(cb);
    OK(vkEndCommandBuffer(cb));
    OK(vkSetEvent(env.device, first));
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.second));
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_SET);
    passed("wait-events", "host-signal", before);
    // Set and waited for in one command buffer, with a buffer barrier.
    before = failures;
    OK(vkResetEvent(env.device, first));
    pattern(env.source, 29);
    std::memset(env.second.data, 0, static_cast<size_t>(BYTES));
    std::memset(env.third.data, 0, static_cast<size_t>(BYTES));
    cb = begin_transfer(env);
    copy_all(cb, env.source, env.second);
    vkCmdSetEvent(cb, first, transfer);
    VkBufferMemoryBarrier buffer_barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    buffer_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    buffer_barrier.dstAccessMask = read;
    buffer_barrier.srcQueueFamilyIndex = buffer_barrier.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    buffer_barrier.buffer = env.second.buffer;
    buffer_barrier.size = VK_WHOLE_SIZE;
    vkCmdWaitEvents(cb, 1, &first, transfer, transfer, 0, nullptr, 1, &buffer_barrier,
        0, nullptr);
    copy_all(cb, env.second, env.third);
    host_readable(cb);
    OK(vkEndCommandBuffer(cb));
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_RESET);
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    EXPECT(vkGetEventStatus(env.device, first) == VK_EVENT_SET);
    passed("wait-events", "set-then-wait", before);
    // Set by an earlier submission.
    before = failures;
    OK(vkResetEvent(env.device, first));
    pattern(env.source, 47);
    std::memset(env.third.data, 0, static_cast<size_t>(BYTES));
    VkCommandBuffer signal = begin_transfer(env);
    copy_all(signal, env.source, env.second);
    vkCmdSetEvent(signal, first, transfer);
    OK(vkEndCommandBuffer(signal));
    submit_and_wait(env, signal);
    cb = begin_transfer(env);
    wait_with_memory(cb, 1, &first, transfer, VK_ACCESS_TRANSFER_WRITE_BIT, transfer, read);
    copy_all(cb, env.second, env.third);
    host_readable(cb);
    OK(vkEndCommandBuffer(cb));
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("wait-events", "earlier-submission", before);
    // Two events at once, one from the host and one from the queue.
    before = failures;
    OK(vkResetEvent(env.device, first));
    OK(vkResetEvent(env.device, second));
    pattern(env.source, 63);
    std::memset(env.third.data, 0, static_cast<size_t>(BYTES));
    cb = begin_transfer(env);
    copy_all(cb, env.source, env.second);
    vkCmdSetEvent(cb, second, transfer);
    const VkEvent both[2] = {first, second};
    wait_with_memory(cb, 2, both, transfer | VK_PIPELINE_STAGE_HOST_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_HOST_WRITE_BIT, transfer, read);
    copy_all(cb, env.second, env.third);
    host_readable(cb);
    OK(vkEndCommandBuffer(cb));
    OK(vkSetEvent(env.device, first));
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    EXPECT(vkGetEventStatus(env.device, second) == VK_EVENT_SET);
    passed("wait-events", "two-events", before);
    // Recorded in a secondary command buffer.
    before = failures;
    OK(vkResetEvent(env.device, first));
    pattern(env.source, 81);
    std::memset(env.third.data, 0, static_cast<size_t>(BYTES));
    VkCommandBuffer secondary = begin_transfer(env, VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    wait_with_memory(secondary, 1, &first, transfer, VK_ACCESS_TRANSFER_WRITE_BIT, transfer,
        read);
    copy_all(secondary, env.second, env.third);
    OK(vkEndCommandBuffer(secondary));
    cb = begin_transfer(env);
    copy_all(cb, env.source, env.second);
    vkCmdSetEvent(cb, first, transfer);
    vkCmdExecuteCommands(cb, 1, &secondary);
    host_readable(cb);
    OK(vkEndCommandBuffer(cb));
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("wait-events", "secondary", before);
    vkDestroyEvent(env.device, first, nullptr);
    vkDestroyEvent(env.device, second, nullptr);
}

// The layout transitions of an image are carried by the waits alone.
static void test_wait_image(Env &env)
{
    const unsigned before = failures;
    const uint32_t width = 32, height = 32; // 4096 bytes
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR; // transfer images of this driver
    info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image = VK_NULL_HANDLE;
    OK(vkCreateImage(env.device, &info, nullptr, &image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(env.device, image, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    while (!(requirements.memoryTypeBits & (1u << allocate.memoryTypeIndex)))
        ++allocate.memoryTypeIndex;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    OK(vkAllocateMemory(env.device, &allocate, nullptr, &memory));
    OK(vkBindImageMemory(env.device, image, memory, 0));
    const VkEvent ready = create_event(env), written = create_event(env);
    pattern(env.source, 101);
    std::memset(env.third.data, 0, static_cast<size_t>(BYTES));
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {width, height, 1};
    VkCommandBuffer cb = begin_transfer(env);
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    vkCmdWaitEvents(cb, 1, &ready, VK_PIPELINE_STAGE_HOST_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, nullptr, 0, nullptr, 1, &barrier);
    vkCmdCopyBufferToImage(cb, env.source.buffer, image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vkCmdSetEvent(cb, written, VK_PIPELINE_STAGE_TRANSFER_BIT);
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdWaitEvents(cb, 1, &written, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, nullptr, 0, nullptr, 1, &barrier);
    // This driver accepts a copy only if the image is in the layout it names.
    vkCmdCopyImageToBuffer(cb, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        env.third.buffer, 1, &region);
    host_readable(cb);
    OK(vkEndCommandBuffer(cb));
    OK(vkSetEvent(env.device, ready));
    submit_and_wait(env, cb);
    EXPECT(same(env.source, env.third));
    passed("wait-events", "image-layouts", before);
    vkDestroyEvent(env.device, ready, nullptr);
    vkDestroyEvent(env.device, written, nullptr);
    vkDestroyImage(env.device, image, nullptr);
    vkFreeMemory(env.device, memory, nullptr);
}

static double milliseconds()
{
    LARGE_INTEGER now, frequency;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&frequency);
    return 1000.0 * double(now.QuadPart) / double(frequency.QuadPart);
}

// How long a long submission should stay pending, and the least a wait on it
// must take.
static const double PENDING_MS = 1000.0, BLOCKED_AT_LEAST_MS = 200.0;

// A long submission is many dispatches of one invocation. Each stores to the
// same word, so each one depends on the one before it.
static void long_dispatches(Env &env, VkCommandBuffer cb, uint32_t count)
{
    bind(env, cb, MARKER);
    for (uint32_t i = 0; i < count; ++i) {
        if (i)
            memory_barrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_ACCESS_SHADER_WRITE_BIT);
        vkCmdDispatch(cb, 1, 1, 1);
    }
}

static double timed_dispatches(Env &env, uint32_t count)
{
    poison_marker(env);
    VkCommandBuffer cb = begin(env);
    long_dispatches(env, cb, count);
    finish(cb);
    const double start = milliseconds();
    submit_and_wait(env, cb);
    const double elapsed = milliseconds() - start;
    EXPECT(word(env.marker, STORE) == RAN);
    vkFreeCommandBuffers(env.device, env.pool, 1, &cb);
    return elapsed;
}

// Number of dispatches that keeps the queue busy for about PENDING_MS.
static uint32_t calibrate(Env &env)
{
    const uint32_t sample = 256;
    timed_dispatches(env, 16); // first-use costs
    const double each = timed_dispatches(env, sample) / sample;
    double count = each > 0 ? PENDING_MS / each : 8000;
    if (count < sample) count = sample;
    if (count > 8000) count = 8000;
    std::printf("calibration: %.3f ms per dispatch, %u dispatches\n", each, uint32_t(count));
    return uint32_t(count);
}

// The compute stage in vkCmdSetEvent and vkCmdWaitEvents while the queue still
// has the work: long work, the event, a wait for it, and one more store to the
// word the long work stores to, which only that wait orders.
static void test_wait_compute(Env &env, uint32_t count)
{
    const unsigned before = failures;
    const VkEvent produced = create_event(env);
    poison_marker(env);
    VkCommandBuffer cb = begin(env);
    long_dispatches(env, cb, count);
    vkCmdSetEvent(cb, produced, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    wait_with_memory(cb, 1, &produced, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT);
    bind(env, cb, MARKER);
    vkCmdDispatch(cb, 1, 1, 1);
    finish(cb);
    OK(vkResetFences(env.device, 1, &env.fence));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    const double start = milliseconds();
    OK(vkQueueSubmit(env.queue, 1, &submit, env.fence));
    // The queue sets the event when it gets there, not when the work is queued.
    const VkResult at_return = vkGetEventStatus(env.device, produced);
    EXPECT(at_return == VK_EVENT_RESET);
    VkResult status = at_return;
    while (status == VK_EVENT_RESET && milliseconds() - start < 30000) {
        Sleep(1);
        status = vkGetEventStatus(env.device, produced);
    }
    const double set_after = milliseconds() - start;
    EXPECT(status == VK_EVENT_SET);
    EXPECT(set_after >= BLOCKED_AT_LEAST_MS);
    OK(vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, SECONDS_30));
    EXPECT(marker_ran(env));
    std::printf("event at submit return=%d, set after %.1f ms\n", int(at_return), set_after);
    passed("wait-events", "compute-stage-pending", before);
    // vkCmdResetEvent on the compute stage.
    const unsigned reset_before = failures;
    poison_marker(env);
    VkCommandBuffer reset = begin(env);
    vkCmdResetEvent(reset, produced, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    bind(env, reset, MARKER);
    vkCmdDispatch(reset, 1, 1, 1);
    finish(reset);
    submit_and_wait(env, reset);
    EXPECT(vkGetEventStatus(env.device, produced) == VK_EVENT_RESET);
    EXPECT(marker_ran(env));
    passed("wait-events", "compute-reset", reset_before);
    vkDestroyEvent(env.device, produced, nullptr);
}

// A shader store that only the event wait hands to a transfer, read back
// through the copy.
static void test_wait_compute_to_transfer(Env &env)
{
    const unsigned before = failures;
    const VkEvent produced = create_event(env);
    std::memset(env.tail.data, 0xa5, static_cast<size_t>(BYTES));
    std::memset(env.third.data, 0, static_cast<size_t>(BYTES));
    VkCommandBuffer cb = begin(env);
    bind(env, cb, TAIL);
    vkCmdDispatch(cb, 1, 1, 1);
    vkCmdSetEvent(cb, produced, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    wait_with_memory(cb, 1, &produced, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    copy_all(cb, env.tail, env.third);
    finish(cb);
    submit_and_wait(env, cb);
    EXPECT(word(env.third, STORE) == RAN);
    EXPECT(word(env.third, 0) == POISON && word(env.third, STORE + 4) == POISON);
    EXPECT(vkGetEventStatus(env.device, produced) == VK_EVENT_SET);
    passed("wait-events", "compute-to-transfer", before);
    vkDestroyEvent(env.device, produced, nullptr);
}

static void run_wait_events(Env &env)
{
    test_wait_transfer(env);
    test_wait_image(env);
    test_wait_compute_to_transfer(env);
    test_wait_compute(env, calibrate(env));
}

// ---- wait-idle ---------------------------------------------------------------
static void wait_idle_case(Env &env, const char *name, bool whole_device, uint32_t count)
{
    const unsigned before = failures;
    poison_marker(env);
    std::memset(env.tail.data, 0xa5, static_cast<size_t>(BYTES));
    const VkEvent done = create_event(env);
    VkCommandBuffer cb = begin(env);
    long_dispatches(env, cb, count);
    // The last store of the submission, to a buffer of its own, and then the
    // event: the queue sets it only when it has got past every dispatch.
    bind(env, cb, TAIL);
    vkCmdDispatch(cb, 1, 1, 1);
    vkCmdSetEvent(cb, done, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    finish(cb);
    OK(vkResetFences(env.device, 1, &env.fence));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cb;
    const double start = milliseconds();
    OK(vkQueueSubmit(env.queue, 1, &submit, env.fence));
    const double submitted = milliseconds();
    const VkResult pending = vkGetFenceStatus(env.device, env.fence);
    const VkResult event_pending = vkGetEventStatus(env.device, done);
    const VkResult zero_wait = vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, 0);
    const double called = milliseconds();
    const VkResult result = whole_device ? vkDeviceWaitIdle(env.device) :
        vkQueueWaitIdle(env.queue);
    const double returned = milliseconds();
    // No further wait: these hold because the idle wait returned.
    const VkResult retired = vkGetFenceStatus(env.device, env.fence);
    const VkResult event_after = vkGetEventStatus(env.device, done);
    const uint32_t tail_after = word(env.tail, STORE);
    EXPECT(pending == VK_NOT_READY && zero_wait == VK_TIMEOUT);
    EXPECT(event_pending == VK_EVENT_RESET);
    EXPECT(event_after == VK_EVENT_SET);
    EXPECT(result == VK_SUCCESS);
    EXPECT(retired == VK_SUCCESS);
    EXPECT(tail_after == RAN);
    EXPECT(word(env.marker, STORE) == RAN);
    EXPECT(returned - called >= BLOCKED_AT_LEAST_MS);
    EXPECT(submitted - start < (returned - start) / 4);
    // Nothing is pending now: both waits return at once.
    const double idle = milliseconds();
    EXPECT(vkQueueWaitIdle(env.queue) == VK_SUCCESS);
    EXPECT(vkDeviceWaitIdle(env.device) == VK_SUCCESS);
    const double idle_ms = milliseconds() - idle;
    EXPECT(idle_ms < 50);
    std::printf("%s: %u dispatches; vkQueueSubmit %.1f ms; at return fence=%d event=%d; wait "
        "blocked %.1f ms, result=%d, fence=%d event=%d last-store=%u; idle waits %.3f ms\n",
        name, count, submitted - start, int(pending), int(event_pending), returned - called,
        int(result), int(retired), int(event_after), tail_after, idle_ms);
    passed("wait-idle", name, before);
    vkFreeCommandBuffers(env.device, env.pool, 1, &cb);
    vkDestroyEvent(env.device, done, nullptr);
}

// The next vkQueueSubmit runs behind the pending one.
static void submit_order_case(Env &env, uint32_t count)
{
    const unsigned before = failures;
    poison_marker(env);
    std::memset(env.tail.data, 0xa5, static_cast<size_t>(BYTES));
    VkCommandBuffer first = begin(env);
    long_dispatches(env, first, count);
    finish(first);
    VkCommandBuffer second = begin(env);
    bind(env, second, TAIL);
    vkCmdDispatch(second, 1, 1, 1);
    finish(second);
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    OK(vkCreateSemaphore(env.device, &semaphore_info, nullptr, &semaphore));
    OK(vkResetFences(env.device, 1, &env.fence));
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &first;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &semaphore;
    OK(vkQueueSubmit(env.queue, 1, &submit, env.fence));
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_NOT_READY);
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    VkSubmitInfo next{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    next.waitSemaphoreCount = 1;
    next.pWaitSemaphores = &semaphore;
    next.pWaitDstStageMask = &stage;
    next.commandBufferCount = 1;
    next.pCommandBuffers = &second;
    OK(vkQueueSubmit(env.queue, 1, &next, VK_NULL_HANDLE));
    EXPECT(vkGetFenceStatus(env.device, env.fence) == VK_SUCCESS);
    OK(vkQueueWaitIdle(env.queue));
    EXPECT(word(env.tail, STORE) == RAN && word(env.marker, STORE) == RAN);
    vkDestroySemaphore(env.device, semaphore, nullptr);
    passed("wait-idle", "next-submit-behind-pending", before);
}

static void run_wait_idle(Env &env)
{
    const uint32_t count = calibrate(env);
    wait_idle_case(env, "vkQueueWaitIdle", false, count);
    wait_idle_case(env, "vkDeviceWaitIdle", true, count);
    // Again, in the other order, on the same device.
    wait_idle_case(env, "vkDeviceWaitIdle-again", true, count);
    wait_idle_case(env, "vkQueueWaitIdle-again", false, count);
    submit_order_case(env, count);
}

// Application allocator that records its live blocks.
struct Ledger {
    VkAllocationCallbacks callbacks{};
    unsigned live = 0, total = 0;
    Ledger()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = &allocate;
        callbacks.pfnReallocation = &reallocate;
        callbacks.pfnFree = &release;
    }
    static void *VKAPI_PTR allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        void *memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (memory) {
            ++static_cast<Ledger *>(user)->live;
            ++static_cast<Ledger *>(user)->total;
        }
        return memory;
    }
    static void *VKAPI_PTR reallocate(void *user, void *original, size_t size,
        size_t alignment, VkSystemAllocationScope scope)
    {
        if (!original) return allocate(user, size, alignment, scope);
        if (!size) {
            release(user, original);
            return nullptr;
        }
        return _aligned_realloc(original, size, alignment < 16 ? 16 : alignment);
    }
    static void VKAPI_PTR release(void *user, void *memory)
    {
        if (!memory) return;
        --static_cast<Ledger *>(user)->live;
        _aligned_free(memory);
    }
};

static void run_headless()
{
    uint32_t total = 0;
    OK(vkEnumerateInstanceExtensionProperties(nullptr, &total, nullptr));
    std::vector<VkExtensionProperties> list(total);
    OK(vkEnumerateInstanceExtensionProperties(nullptr, &total, list.data()));
    bool surface_listed = false, headless_listed = false;
    for (const auto &item : list) {
        surface_listed |= !std::strcmp(item.extensionName, "VK_KHR_surface");
        headless_listed |= !std::strcmp(item.extensionName, "VK_EXT_headless_surface");
    }
    NEED(surface_listed && headless_listed);
    Env env;
    open_instance(env, {"VK_KHR_surface", "VK_EXT_headless_surface"});
    PFN_vkCreateHeadlessSurfaceEXT create = nullptr;
    PFN_vkDestroySurfaceKHR destroy = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR support = nullptr;
    load(create, get_instance_proc(env.instance, "vkCreateHeadlessSurfaceEXT"));
    load(destroy, get_instance_proc(env.instance, "vkDestroySurfaceKHR"));
    load(support, get_instance_proc(env.instance, "vkGetPhysicalDeviceSurfaceSupportKHR"));
    NEED(create && destroy && support);
    // A device, so that the loader reports the driver it selected.
    create_device(env);
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &families, nullptr);
    // The driver answers this query only for a surface it created and still
    // holds (any other handle is VK_ERROR_SURFACE_LOST_KHR), and no queue
    // family of it can present.
    const auto unpresentable = [&](VkSurfaceKHR surface) {
        for (uint32_t family = 0; family < families; ++family) {
            VkBool32 supported = 0x5a5a5a5a;
            const VkResult result = support(env.physical, family, surface, &supported);
            EXPECT(result == VK_SUCCESS && supported == VK_FALSE);
        }
    };
    VkHeadlessSurfaceCreateInfoEXT info{VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    Ledger ledger;
    VkSurfaceKHR surfaces[8] = {};
    unsigned per_surface = 0;
    for (int i = 0; i < 8; ++i) {
        const VkResult result = create(env.instance, &info, &ledger.callbacks, &surfaces[i]);
        EXPECT(result == VK_SUCCESS && surfaces[i]);
        unpresentable(surfaces[i]);
        for (int other = 0; other < i; ++other) EXPECT(surfaces[other] != surfaces[i]);
        if (!i) per_surface = ledger.live;
        EXPECT(per_surface >= 1 && ledger.live == per_surface * unsigned(i + 1));
    }
    std::printf("headless created=8 allocations-per-surface=%u\n", per_surface);
    // Destroying in an interleaved order leaves the others usable.
    const int order[8] = {3, 0, 7, 4, 1, 6, 2, 5};
    bool alive[8] = {true, true, true, true, true, true, true, true};
    for (int step = 0; step < 8; ++step) {
        destroy(env.instance, surfaces[order[step]], &ledger.callbacks);
        alive[order[step]] = false;
        EXPECT(ledger.live == per_surface * unsigned(7 - step));
        for (int i = 0; i < 8; ++i)
            if (alive[i]) unpresentable(surfaces[i]);
    }
    EXPECT(ledger.live == 0 && ledger.total >= 8);
    VkSurfaceKHR last = VK_NULL_HANDLE;
    EXPECT(create(env.instance, &info, nullptr, &last) == VK_SUCCESS && last);
    unpresentable(last);
    destroy(env.instance, last, nullptr);
    vkDestroyDevice(env.device, nullptr);
    vkDestroyInstance(env.instance, nullptr);
}

#ifndef OSVGPU_COMPUTE_SYNC_NO_MAIN
int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv,
            {1, {"dispatch-indirect", "headless", "wait-events", "wait-idle"}, true}, args))
        return vulkan_probe::finish("arguments", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    const char *only = args.only, *icd_path = args.icd;
    if (icd_path) {
        const HMODULE icd = LoadLibraryA(icd_path);
        if (!icd)
            return vulkan_probe::finish("vulkan setup", 2);
        const FARPROC entry = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        if (!entry)
            return vulkan_probe::finish("vulkan setup", 2);
        std::memcpy(&direct_icd, &entry, sizeof(entry));
    }
    const HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader)
        return vulkan_probe::finish("vulkan setup", 2);
    const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
    if (!raw)
        return vulkan_probe::finish("vulkan setup", 2);
    std::memcpy(&get_instance_proc, &raw, sizeof(raw));
#define LOAD(name) load(name, get_instance_proc(VK_NULL_HANDLE, #name)); NEED(name);
    GLOBAL_FUNCTIONS(LOAD)
#undef LOAD
    unsigned groups = 0;
    const auto group = [&](const char *name, const std::function<void()> &body) {
        if (only && std::strcmp(only, name)) return;
        const unsigned before_checks = checks, before = failures;
        body();
        ++groups;
        if (failures != before) ++group_failures;
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    const auto compute = [&](const std::function<void(Env &)> &body) {
        Env env;
        open_instance(env, {});
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(env.physical, &properties);
        std::printf("device=%s family=%u\n", properties.deviceName, env.family);
        // Every limit and format feature a scene relies on is asserted from each
        // call's own arguments by vulkan_limit_gates.hpp: the compute pipeline's
        // local size and set layout, descriptor ranges, group counts (direct and
        // indirect), the transfer image's format tuple and live allocations.
        create_compute_env(env);
        body(env);
        destroy_compute_env(env);
        vkDestroyInstance(env.instance, nullptr);
    };
    group("dispatch-indirect", [&] { compute(run_dispatch_indirect); });
    group("headless", run_headless);
    group("wait-events", [&] { compute(run_wait_events); });
    group("wait-idle", [&] { compute(run_wait_idle); });
    NEED(groups);
    limit_gates::summary();
    if (failures)
        std::printf("RESULT FAIL: %u groups, %u checks, %u failures\n", groups, checks, failures);
    else
        std::printf("RESULT PASS: %u groups, %u checks\n", groups, checks);
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
}
#endif
