// SPDX-License-Identifier: MIT
// Three internal pieces of the Vulkan path, checked through the public API on a
// real adapter. Every check compares memory.
//
//   opener          every vkCreateDevice opens the guarded WDDM transfer queue:
//                   several devices at once, one stable queue each, ordered
//                   copies read back by the CPU, teardown in mixed order,
//                   reopening, and the caller's allocator left balanced.
//   y8-copy         vkCmdCopyBuffer at odd offsets and lengths. The miniport
//                   encodes each packet with osvgpu_encode_twod_bytes (the
//                   linear Y8 copy); whole destination buffers are compared, so
//                   a byte outside a region must keep its value.
//   qmd-completion  vkCmdDispatch of one workgroup of one invocation. The only
//                   program this path runs stores to one fixed word, so a larger
//                   grid would race on it and is not used. The miniport builds
//                   the Ada QMD and its push buffer only launches it; the
//                   submission retires only when the QMD's own release writes
//                   the completion word, so each fence waited here needs that
//                   release. Needs a compute queue and compute.spv
//                   (tests/spirv/compute.spvasm) in the current directory.
//
//   test_vulkan_transfer_native.exe <vulkan-1.dll> [<icd.dll>] [--require-compute]
//       [--only=<group>] [--control-wrong-expectation]
// With an ICD path the loader uses VK_LUNARG_direct_driver_loading in exclusive
// mode (an elevated process cannot pin an ICD with VK_DRIVER_FILES). With the
// last option one expected byte of the first copy is wrong, and the run must
// fail.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)
#define OK(call) do { \
    const VkResult check_result = (call); \
    if (check_result != VK_SUCCESS) { \
        std::printf("FAIL line %d: %s returned %d\n", __LINE__, #call, int(check_result)); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) X(vkQueueWaitIdle) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) \
    X(vkGetFenceStatus) X(vkQueueSubmit) X(vkCmdCopyBuffer) X(vkCmdPipelineBarrier)
#define COMPUTE_FUNCTIONS(X) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateComputePipelines) X(vkDestroyPipeline) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdDispatch)

#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
#undef DECLARE

static VkInstance instance;
static VkPhysicalDevice physical;
static bool compute_queue;
static bool wrong_expectation;
static unsigned submissions, copies_checked, completions;

// Host allocations the driver makes through the caller's callbacks.
struct Allocations { LONG live = 0, total = 0; };

static void *VKAPI_CALL host_allocate(void *user, size_t size, size_t alignment,
    VkSystemAllocationScope)
{
    void *memory = _aligned_malloc(size ? size : 1, alignment < 8 ? 8 : alignment);
    if (memory) {
        InterlockedIncrement(&static_cast<Allocations *>(user)->live);
        InterlockedIncrement(&static_cast<Allocations *>(user)->total);
    }
    return memory;
}
static void VKAPI_CALL host_free(void *user, void *memory)
{
    if (!memory) return;
    InterlockedDecrement(&static_cast<Allocations *>(user)->live);
    _aligned_free(memory);
}
static void *VKAPI_CALL host_reallocate(void *user, void *original, size_t size,
    size_t alignment, VkSystemAllocationScope scope)
{
    if (!original) return host_allocate(user, size, alignment, scope);
    if (!size) {
        host_free(user, original);
        return nullptr;
    }
    return _aligned_realloc(original, size, alignment < 8 ? 8 : alignment);
}

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *mapped = nullptr;
    VkDeviceSize size = 0;
};

struct Device {
#define MEMBER(name) PFN_##name name = nullptr;
    DEVICE_FUNCTIONS(MEMBER)
    COMPUTE_FUNCTIONS(MEMBER)
#undef MEMBER
    VkDevice handle = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    Allocations allocations;
    VkAllocationCallbacks callbacks{};

    void open()
    {
        callbacks = {&allocations, host_allocate, host_reallocate, host_free, nullptr,
            nullptr};
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue_info.queueCount = 1;
        queue_info.pQueuePriorities = &priority;
        VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        info.queueCreateInfoCount = 1;
        info.pQueueCreateInfos = &queue_info;
        OK(vkCreateDevice(physical, &info, &callbacks, &handle));
#define LOAD(name) name = reinterpret_cast<PFN_##name>( \
        vkGetDeviceProcAddr(handle, #name)); CHECK(name);
        DEVICE_FUNCTIONS(LOAD)
        if (compute_queue) { COMPUTE_FUNCTIONS(LOAD) }
#undef LOAD
        vkGetDeviceQueue(handle, 0, 0, &queue);
        CHECK(queue);
        VkQueue again = VK_NULL_HANDLE;
        vkGetDeviceQueue(handle, 0, 0, &again);
        CHECK(again == queue);
        VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        OK(vkCreateCommandPool(handle, &pool_info, nullptr, &pool));
        VkCommandBufferAllocateInfo allocate{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        allocate.commandPool = pool;
        allocate.commandBufferCount = 1;
        OK(vkAllocateCommandBuffers(handle, &allocate, &cmd));
        VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        OK(vkCreateFence(handle, &fence_info, nullptr, &fence));
    }

    void close()
    {
        OK(vkDeviceWaitIdle(handle));
        vkDestroyFence(handle, fence, nullptr);
        vkDestroyCommandPool(handle, pool, nullptr);
        vkDestroyDevice(handle, &callbacks);
        handle = VK_NULL_HANDLE;
        CHECK(allocations.total > 0 && allocations.live == 0);
    }

    Buffer create_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
    {
        Buffer out;
        out.size = size;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = size;
        info.usage = usage;
        OK(vkCreateBuffer(handle, &info, nullptr, &out.buffer));
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(handle, out.buffer, &requirements);
        VkPhysicalDeviceMemoryProperties properties{};
        vkGetPhysicalDeviceMemoryProperties(physical, &properties);
        const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = UINT32_MAX;
        for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
            if ((requirements.memoryTypeBits & (1u << i)) &&
                (properties.memoryTypes[i].propertyFlags & wanted) == wanted) {
                allocate.memoryTypeIndex = i;
                break;
            }
        CHECK(allocate.memoryTypeIndex != UINT32_MAX);
        OK(vkAllocateMemory(handle, &allocate, nullptr, &out.memory));
        OK(vkBindBufferMemory(handle, out.buffer, out.memory, 0));
        void *mapped = nullptr;
        OK(vkMapMemory(handle, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
        out.mapped = static_cast<uint8_t *>(mapped);
        return out;
    }

    void destroy_buffer(Buffer &buffer)
    {
        vkUnmapMemory(handle, buffer.memory);
        vkDestroyBuffer(handle, buffer.buffer, nullptr);
        vkFreeMemory(handle, buffer.memory, nullptr);
    }

    void begin()
    {
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(cmd, &info));
    }

    void host_barrier(VkPipelineStageFlags stage, VkAccessFlags access)
    {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = access;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(cmd, stage, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0,
            nullptr, 0, nullptr);
    }

    // Ends, submits and waits for the fence of this submission.
    void run()
    {
        OK(vkEndCommandBuffer(cmd));
        OK(vkResetFences(handle, 1, &fence));
        CHECK(vkGetFenceStatus(handle, fence) == VK_NOT_READY);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &cmd;
        OK(vkQueueSubmit(queue, 1, &submit, fence));
        OK(vkWaitForFences(handle, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
        OK(vkGetFenceStatus(handle, fence));
        ++submissions;
    }
};

static uint8_t noise(uint32_t seed, size_t at)
{
    uint32_t x = static_cast<uint32_t>(at) * 2654435761u + seed * 40503u + 0x9e3779b9u;
    x ^= x >> 15;
    x *= 2246822519u;
    x ^= x >> 13;
    return static_cast<uint8_t>(x >> 24);
}

static void compare(const uint8_t *actual, const std::vector<uint8_t> &expected,
    const char *label, unsigned long long a, unsigned long long b, unsigned long long c,
    int line)
{
    if (!std::memcmp(actual, expected.data(), expected.size())) {
        ++copies_checked;
        return;
    }
    size_t first = 0, last = 0, wrong = 0;
    for (size_t i = 0; i < expected.size(); ++i)
        if (actual[i] != expected[i]) {
            if (!wrong++) first = i;
            last = i;
        }
    std::printf("FAIL line %d (%s src=%llu dst=%llu bytes=%llu): %zu bytes differ, "
        "%zu..%zu; first got 0x%02x, expected 0x%02x\n", line, label, a, b, c, wrong, first,
        last, actual[first], expected[first]);
    std::fflush(stdout);
    std::exit(1);
}

// ---------------------------------------------------------------------------
// Guarded transfer queue opener.

struct Pair {
    Buffer source, destination;
};

static Pair make_pair(Device &device, VkDeviceSize size)
{
    Pair pair;
    pair.source = device.create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    pair.destination = device.create_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    return pair;
}

static void ordered_copy(Device &device, Pair &pair, uint32_t seed)
{
    const size_t size = static_cast<size_t>(pair.source.size);
    for (size_t i = 0; i < size; ++i) pair.source.mapped[i] = noise(seed, i);
    std::memset(pair.destination.mapped, 0xee, size);
    std::vector<uint8_t> expected(size, 0xee);
    // Two overlapping copies in one submission: the later one must win.
    const VkBufferCopy first{128, 256, 8192}, second{16384, 4352, 4096};
    for (size_t i = 0; i < first.size; ++i)
        expected[first.dstOffset + i] = noise(seed, first.srcOffset + i);
    for (size_t i = 0; i < second.size; ++i)
        expected[second.dstOffset + i] = noise(seed, second.srcOffset + i);
    device.begin();
    device.vkCmdCopyBuffer(device.cmd, pair.source.buffer, pair.destination.buffer, 1, &first);
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    device.vkCmdPipelineBarrier(device.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    device.vkCmdCopyBuffer(device.cmd, pair.source.buffer, pair.destination.buffer, 1,
        &second);
    device.host_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    device.run();
    compare(pair.destination.mapped, expected, "ordered copy", seed, 0, size, __LINE__);
}

static void release_pair(Device &device, Pair &pair)
{
    device.destroy_buffer(pair.source);
    device.destroy_buffer(pair.destination);
}

static void test_opener()
{
    enum { DEVICES = 4, BYTES = 65536 };
    static Device devices[DEVICES];
    Pair pairs[DEVICES];
    for (int i = 0; i < DEVICES; ++i) {
        devices[i].open();
        for (int j = 0; j < i; ++j)
            CHECK(devices[i].handle != devices[j].handle &&
                devices[i].queue != devices[j].queue);
        pairs[i] = make_pair(devices[i], BYTES);
    }
    std::printf("  four devices open at once, each with one stable queue\n");
    for (uint32_t round = 0; round < 8; ++round)
        for (int i = 0; i < DEVICES; ++i)
            ordered_copy(devices[i], pairs[i], round * DEVICES + i);
    // Teardown of two leaves the others working.
    for (int i : {2, 0}) {
        release_pair(devices[i], pairs[i]);
        devices[i].close();
    }
    for (uint32_t round = 0; round < 4; ++round)
        for (int i : {1, 3}) ordered_copy(devices[i], pairs[i], 100 + round * DEVICES + i);
    std::printf("  devices 2 and 0 destroyed; 1 and 3 keep copying\n");
    for (int i : {2, 0}) {
        devices[i].allocations = {};
        devices[i].open();
        pairs[i] = make_pair(devices[i], BYTES);
    }
    for (int i = 0; i < DEVICES; ++i) ordered_copy(devices[i], pairs[i], 200 + i);
    for (int i : {1, 3, 0, 2}) {
        release_pair(devices[i], pairs[i]);
        devices[i].close();
    }
    std::printf("  reopened, then all four destroyed; caller allocator balanced\n");
    for (uint32_t cycle = 0; cycle < 32; ++cycle) {
        Device device;
        device.open();
        Pair pair = make_pair(device, BYTES);
        ordered_copy(device, pair, 300 + cycle);
        release_pair(device, pair);
        device.close();
    }
    std::printf("PASS opener: Guarded WDDM transfer queue opener (4 concurrent devices, "
        "32 reopen cycles)\n");
}

// ---------------------------------------------------------------------------
// Linear Y8 byte copy.

static void test_y8_copy()
{
    constexpr size_t BYTES = 1u << 20;
    Device device;
    device.open();
    const VkBufferUsageFlags both = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    Buffer source = device.create_buffer(BYTES, both);
    Buffer destination = device.create_buffer(BYTES, both);
    std::vector<uint8_t> input(BYTES), expected(BYTES);
    for (size_t i = 0; i < BYTES; ++i) input[i] = noise(7, i);
    std::memcpy(source.mapped, input.data(), BYTES);
    unsigned cases = 0;
    const auto copy_case = [&](size_t from, size_t to, size_t bytes) {
        std::memset(destination.mapped, 0xee, BYTES);
        std::memset(expected.data(), 0xee, BYTES);
        std::memcpy(expected.data() + to, input.data() + from, bytes);
        if (wrong_expectation && !cases) expected[to] ^= 1;
        const VkBufferCopy region{from, to, bytes};
        device.begin();
        device.vkCmdCopyBuffer(device.cmd, source.buffer, destination.buffer, 1, &region);
        device.host_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        device.run();
        compare(destination.mapped, expected, "copy", from, to, bytes, __LINE__);
        ++cases;
    };
    const size_t sizes[] = {1, 2, 3, 4, 5, 63, 64, 65, 126, 127, 128, 129, 255, 256, 257,
        4095, 4096, 4097, 32768, 65151, 65152, 65153, 65279, 65280, 65281, 65345, 65407,
        65471, 65472, 65473, 130560, 130561, 200003};
    const size_t offsets[][2] = {{0, 0}, {1, 0}, {0, 1}, {63, 65}, {64, 63}, {127, 127},
        {128, 1}, {129, 255}, {4095, 3}, {100003, 200125}};
    for (size_t bytes : sizes)
        for (const auto &at : offsets) copy_case(at[0], at[1], bytes);
    std::printf("  %u single-region cases (%zu lengths x %zu offset pairs)\n", cases,
        sizeof(sizes) / sizeof(sizes[0]), sizeof(offsets) / sizeof(offsets[0]));
    // Regions that end at the last byte of both buffers.
    for (size_t bytes : {size_t{1}, size_t{127}, size_t{129}, size_t{65280}, size_t{65472},
             size_t{200003}, BYTES})
        copy_case(BYTES - bytes, BYTES - bytes, bytes);
    std::printf("  regions ending at the last byte, up to the whole buffer\n");
    // Many odd regions in one command.
    {
        std::memset(destination.mapped, 0xee, BYTES);
        std::memset(expected.data(), 0xee, BYTES);
        std::vector<VkBufferCopy> regions;
        for (uint32_t i = 0; i < 96; ++i) {
            const VkBufferCopy region{i * 1021u + (i % 7), i * 1531u + (i % 13),
                1u + (i * 37u) % 1400u};
            std::memcpy(expected.data() + region.dstOffset, input.data() + region.srcOffset,
                static_cast<size_t>(region.size));
            regions.push_back(region);
        }
        device.begin();
        device.vkCmdCopyBuffer(device.cmd, source.buffer, destination.buffer,
            static_cast<uint32_t>(regions.size()), regions.data());
        device.host_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
        device.run();
        compare(destination.mapped, expected, "96 regions", 0, 0, 0, __LINE__);
        std::printf("  96 regions in one command\n");
    }
    // Disjoint ranges of one buffer, including ranges that touch inside one
    // 128-byte unit, where the two pitch-linear views overlap.
    {
        unsigned within = 0;
        const struct { size_t from, to, bytes; } cases_within[] = {
            {0, 1, 1}, {1, 0, 1}, {10, 74, 64}, {131, 196, 65}, {1000, 1129, 129},
            {5000, 4871, 129}, {4097, 12289, 4096}, {3, 65284, 65280}, {65290, 7, 65280},
            {100001, 300007, 200003}, {300007, 100001, 200003}};
        for (const auto &item : cases_within) {
            std::memcpy(destination.mapped, input.data(), BYTES);
            expected = input;
            std::memcpy(expected.data() + item.to, input.data() + item.from, item.bytes);
            const VkBufferCopy region{item.from, item.to, item.bytes};
            device.begin();
            device.vkCmdCopyBuffer(device.cmd, destination.buffer, destination.buffer, 1,
                &region);
            device.host_barrier(VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
            device.run();
            compare(destination.mapped, expected, "within one buffer", item.from, item.to,
                item.bytes, __LINE__);
            ++within;
        }
        std::printf("  %u disjoint copies inside one buffer\n", within);
    }
    CHECK(!std::memcmp(source.mapped, input.data(), BYTES));
    device.destroy_buffer(source);
    device.destroy_buffer(destination);
    device.close();
    std::printf("PASS y8-copy: Vulkan bounded Y8 byte-copy command encoder\n");
}

// ---------------------------------------------------------------------------
// Compute dispatch completion through the QMD release.

static void test_qmd_completion()
{
    enum { RANGES = 64, BYTES = RANGES * 256 };
    Device device;
    device.open();
    Buffer target = device.create_buffer(BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    FILE *file = std::fopen("compute.spv", "rb");
    CHECK(file);
    std::vector<uint32_t> words(4096);
    const size_t read = std::fread(words.data(), 1, words.size() * 4, file);
    CHECK(read && !(read % 4) && std::feof(file));
    std::fclose(file);
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = read;
    module_info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    OK(device.vkCreateShaderModule(device.handle, &module_info, nullptr, &module));
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    OK(device.vkCreateDescriptorSetLayout(device.handle, &set_info, nullptr, &set_layout));
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    OK(device.vkCreatePipelineLayout(device.handle, &layout_info, nullptr, &layout));
    VkComputePipelineCreateInfo pipeline_info{
        VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline_info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = module;
    pipeline_info.stage.pName = "writeResult";
    pipeline_info.layout = layout;
    pipeline_info.basePipelineIndex = -1;
    VkPipeline pipeline = VK_NULL_HANDLE;
    OK(device.vkCreateComputePipelines(device.handle, VK_NULL_HANDLE, 1, &pipeline_info,
        nullptr, &pipeline));
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, RANGES};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = RANGES;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    OK(device.vkCreateDescriptorPool(device.handle, &pool_info, nullptr, &pool));
    VkDescriptorSetLayout layouts[RANGES];
    for (auto &item : layouts) item = set_layout;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = pool;
    allocate.descriptorSetCount = RANGES;
    allocate.pSetLayouts = layouts;
    VkDescriptorSet sets[RANGES];
    OK(device.vkAllocateDescriptorSets(device.handle, &allocate, sets));
    for (int i = 0; i < RANGES; ++i) {
        const VkDescriptorBufferInfo range{target.buffer, VkDeviceSize{256} * i, 256};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &range;
        device.vkUpdateDescriptorSets(device.handle, 1, &write, 0, nullptr);
    }
    const auto dispatch = [&](int range, uint32_t x, uint32_t y, uint32_t z) {
        device.vkCmdBindDescriptorSets(device.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout,
            0, 1, &sets[range], 0, nullptr);
        device.vkCmdDispatch(device.cmd, x, y, z);
    };
    const auto check_ranges = [&](uint64_t written, const char *label) {
        for (uint32_t word = 0; word < BYTES / 4; ++word) {
            uint32_t value;
            std::memcpy(&value, target.mapped + word * 4, 4);
            const bool stored = word % 64 == 3 && (written >> (word / 64) & 1);
            if (value != (stored ? 60u : 0x11111111u)) {
                std::printf("FAIL (%s): word %u is 0x%08x\n", label, word, value);
                std::exit(1);
            }
        }
    };
    // One submission, one QMD, one release to wait for; 192 times over.
    for (int round = 0; round < 192; ++round) {
        std::memset(target.mapped, 0x11, BYTES);
        device.begin();
        device.vkCmdBindPipeline(device.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        dispatch(round % RANGES, 1, 1, 1);
        device.host_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
        device.run();
        check_ranges(uint64_t{1} << (round % RANGES), "single dispatch");
        ++completions;
    }
    std::printf("  192 single-dispatch submissions retired, each with its store\n");
    // 64 launches from one command buffer: each waits for its own release.
    std::memset(target.mapped, 0x11, BYTES);
    device.begin();
    device.vkCmdBindPipeline(device.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    for (int i = 0; i < RANGES; ++i) dispatch(i, 1, 1, 1);
    device.host_barrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT);
    device.run();
    check_ranges(~uint64_t{0}, "64 dispatches");
    completions += RANGES;
    std::printf("  64 dispatches in one command buffer retired, all stores present\n");
    OK(device.vkQueueWaitIdle(device.queue));
    device.vkDestroyDescriptorPool(device.handle, pool, nullptr);
    device.vkDestroyPipeline(device.handle, pipeline, nullptr);
    device.vkDestroyPipelineLayout(device.handle, layout, nullptr);
    device.vkDestroyDescriptorSetLayout(device.handle, set_layout, nullptr);
    device.vkDestroyShaderModule(device.handle, module, nullptr);
    device.destroy_buffer(target);
    device.close();
    std::printf("PASS qmd-completion: Private Ada QMD completion encoder (%u launches)\n",
        completions);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool require_compute = false;
    const char *only = nullptr, *loader_path = nullptr, *icd_path = nullptr;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-compute")) require_compute = true;
        else if (!std::strcmp(argv[i], "--control-wrong-expectation"))
            wrong_expectation = true;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else if (!loader_path) loader_path = argv[i];
        else {
            CHECK(!icd_path);
            icd_path = argv[i];
        }
    }
    CHECK(loader_path);
    HMODULE loader = LoadLibraryA(loader_path);
    CHECK(loader);
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    auto symbol = GetProcAddress(loader, "vkGetInstanceProcAddr");
    CHECK(symbol);
    std::memcpy(&gipa, &symbol, sizeof(gipa));
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(create_instance);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG drivers{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    const char *direct = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    if (icd_path) {
        HMODULE icd = LoadLibraryA(icd_path);
        CHECK(icd);
        auto entry = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        CHECK(entry);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &entry, sizeof(entry));
        drivers.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        drivers.driverCount = 1;
        drivers.pDrivers = &driver;
        create.pNext = &drivers;
        create.enabledExtensionCount = 1;
        create.ppEnabledExtensionNames = &direct;
        std::printf("ICD: %s (direct driver loading)\n", icd_path);
    }
    OK(create_instance(&create, nullptr, &instance));
#define LOAD(name) name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &family);
    CHECK(families == 1);
    compute_queue = (family.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    std::printf("device: %s, queue flags 0x%x\n", properties.deviceName, family.queueFlags);
    CHECK(!require_compute || compute_queue);
    const auto wants = [only](const char *name) { return !only || !std::strcmp(only, name); };
    unsigned groups = 0, skipped = 0;
    const auto timed = [&groups](void (*test)()) {
        const ULONGLONG start = GetTickCount64();
        test();
        ++groups;
        std::printf("  (%llu ms)\n", GetTickCount64() - start);
    };
    if (wants("opener")) timed(test_opener);
    if (wants("y8-copy")) timed(test_y8_copy);
    if (wants("qmd-completion")) {
        if (compute_queue) timed(test_qmd_completion);
        else { std::printf("SKIP qmd-completion: no compute queue\n"); ++skipped; }
    }
    CHECK(groups);
    vkDestroyInstance(instance, nullptr);
    std::printf("RESULT PASS: %u groups, %u skipped, %u submissions, %u copy results and "
        "%u dispatch completions checked\n", groups, skipped, submissions, copies_checked,
        completions);
    return 0;
}
