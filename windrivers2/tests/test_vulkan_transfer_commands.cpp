// SPDX-License-Identifier: MIT
// vkCmdPipelineBarrier and vkCmdExecuteCommands on the real transfer queue.
//
//   test_vulkan_transfer_commands.exe <vulkan-1.dll> <icd.dll>
//     runs once through the Vulkan loader (VK_LUNARG_direct_driver_loading,
//     exclusive) and once on the ICD's own entry points.
//
// All usage is valid for the device the ICD reports (API 1.0, one transfer
// queue family, VK_KHR_maintenance1). What each command must do for the checks
// to pass:
//   * barriers: the image copies need the layout that the preceding image
//     barrier established. The ICD checks the tracked layout at submission, so
//     a barrier that is not recorded, or whose transition is not applied,
//     fails vkQueueSubmit or leaves the destination unwritten.
//   * execution of secondaries: the destinations are only written by
//     secondary command buffers, in a chain whose result depends on the order.
// The driver runs one transfer at a time, so the execution and memory
// dependencies of a barrier cannot be told apart from submission order here.
//
// Every copy is 4096 bytes at offset 0 (an image row is 4096 texels): released
// miniport 357 hangs the GPU on some other copy shapes.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static const char *current_path = "-";
static const char *current_section = "-";

#define NEED(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL path=%s section=%s line %d: %s\n", current_path, current_section, \
            __LINE__, #expression); \
        std::puts("RESULT FAIL"); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

#define INSTANCE_COMMANDS(X) \
    X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) \
    X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties) \
    X(GetPhysicalDeviceFormatProperties) X(GetPhysicalDeviceImageFormatProperties) \
    X(CreateDevice) X(GetDeviceProcAddr)

#define DEVICE_COMMANDS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(CreateImage) X(DestroyImage) \
    X(GetImageMemoryRequirements) X(BindImageMemory) X(AllocateMemory) X(FreeMemory) \
    X(MapMemory) X(UnmapMemory) X(CreateCommandPool) X(DestroyCommandPool) \
    X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) \
    X(ResetCommandBuffer) X(CmdCopyBuffer) X(CmdCopyBufferToImage) \
    X(CmdCopyImageToBuffer) X(CmdPipelineBarrier) X(CmdExecuteCommands) \
    X(CreateFence) X(DestroyFence) X(ResetFences) X(WaitForFences) X(QueueSubmit) \
    X(DeviceWaitIdle)

struct Commands {
#define MEMBER(name) PFN_vk##name name = nullptr;
    INSTANCE_COMMANDS(MEMBER)
    DEVICE_COMMANDS(MEMBER)
#undef MEMBER
};

static constexpr VkDeviceSize bytes = 4096;
static constexpr uint8_t sentinel = 0x5a;

struct Buffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
};

struct Test {
    Commands vk;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkPhysicalDeviceMemoryProperties memory{};
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;

    uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags wanted) const
    {
        for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
            if ((bits & (1u << i)) &&
                (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
                return i;
        return UINT32_MAX;
    }

    Buffer make_buffer()
    {
        Buffer buffer;
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = bytes;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        NEED(vk.CreateBuffer(device, &info, nullptr, &buffer.handle) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vk.GetBufferMemoryRequirements(device, buffer.handle, &requirements);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        allocate.memoryTypeIndex = memory_type(requirements.memoryTypeBits,
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        NEED(allocate.memoryTypeIndex != UINT32_MAX);
        NEED(vk.AllocateMemory(device, &allocate, nullptr, &buffer.memory) == VK_SUCCESS);
        NEED(vk.BindBufferMemory(device, buffer.handle, buffer.memory, 0) == VK_SUCCESS);
        void *mapped = nullptr;
        NEED(vk.MapMemory(device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        buffer.data = static_cast<uint8_t *>(mapped);
        return buffer;
    }

    void destroy(Buffer &buffer)
    {
        vk.UnmapMemory(device, buffer.memory);
        vk.DestroyBuffer(device, buffer.handle, nullptr);
        vk.FreeMemory(device, buffer.memory, nullptr);
    }

    VkCommandBuffer allocate(VkCommandBufferLevel level)
    {
        VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        info.commandPool = pool;
        info.level = level;
        info.commandBufferCount = 1;
        VkCommandBuffer buffer = VK_NULL_HANDLE;
        NEED(vk.AllocateCommandBuffers(device, &info, &buffer) == VK_SUCCESS);
        return buffer;
    }

    // Resets and begins; secondaries run outside any render pass.
    void begin(VkCommandBuffer buffer, bool secondary)
    {
        NEED(vk.ResetCommandBuffer(buffer, 0) == VK_SUCCESS);
        VkCommandBufferInheritanceInfo inheritance{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        if (secondary) info.pInheritanceInfo = &inheritance;
        NEED(vk.BeginCommandBuffer(buffer, &info) == VK_SUCCESS);
    }

    void end(VkCommandBuffer buffer) { NEED(vk.EndCommandBuffer(buffer) == VK_SUCCESS); }

    void submit(VkCommandBuffer buffer)
    {
        NEED(vk.ResetFences(device, 1, &fence) == VK_SUCCESS);
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &buffer;
        const VkResult submitted = vk.QueueSubmit(queue, 1, &info, fence);
        if (submitted != VK_SUCCESS)
            std::printf("vkQueueSubmit returned %d\n", submitted);
        NEED(submitted == VK_SUCCESS);
        NEED(vk.WaitForFences(device, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
    }

    void copy(VkCommandBuffer commands, const Buffer &source, const Buffer &destination)
    {
        const VkBufferCopy whole{0, 0, bytes};
        vk.CmdCopyBuffer(commands, source.handle, destination.handle, 1, &whole);
    }

    static VkBufferImageCopy row()
    {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {static_cast<uint32_t>(bytes), 1, 1};
        return region;
    }

    void image_barrier(VkCommandBuffer commands, VkPipelineStageFlags source_stage,
        VkAccessFlags source_access, VkAccessFlags destination_access,
        VkImageLayout old_layout, VkImageLayout new_layout)
    {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = source_access;
        barrier.dstAccessMask = destination_access;
        barrier.oldLayout = old_layout;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vk.CmdPipelineBarrier(commands, source_stage, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            0, nullptr, 0, nullptr, 1, &barrier);
    }

    void buffer_barrier(VkCommandBuffer commands, const Buffer &buffer,
        VkAccessFlags source_access, VkAccessFlags destination_access)
    {
        VkBufferMemoryBarrier barrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
        barrier.srcAccessMask = source_access;
        barrier.dstAccessMask = destination_access;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = buffer.handle;
        barrier.size = VK_WHOLE_SIZE;
        vk.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 1, &barrier, 0, nullptr);
    }

    // Makes the transfer writes before it visible to the host after the fence.
    void host_barrier(VkCommandBuffer commands)
    {
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vk.CmdPipelineBarrier(commands, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
};

static uint8_t pattern(uint32_t seed, VkDeviceSize i)
{
    const uint32_t value = (static_cast<uint32_t>(i) + seed * 7919u) * 2654435761u;
    return static_cast<uint8_t>(value >> 23);
}

static void fill_pattern(Buffer &buffer, uint32_t seed)
{
    for (VkDeviceSize i = 0; i < bytes; ++i) buffer.data[i] = pattern(seed, i);
}

static void fill_byte(Buffer &buffer, uint8_t value) { std::memset(buffer.data, value, bytes); }

static bool holds_pattern(const Buffer &buffer, uint32_t seed)
{
    for (VkDeviceSize i = 0; i < bytes; ++i)
        if (buffer.data[i] != pattern(seed, i)) {
            std::printf("first mismatch at byte %llu: 0x%02x, expected 0x%02x\n",
                static_cast<unsigned long long>(i), buffer.data[i], pattern(seed, i));
            return false;
        }
    return true;
}

static bool holds_byte(const Buffer &buffer, uint8_t value)
{
    for (VkDeviceSize i = 0; i < bytes; ++i)
        if (buffer.data[i] != value) return false;
    return true;
}

static void pass()
{
    std::printf("PASS path=%s section=%s\n", current_path, current_section);
}

static void test_barriers(Test &test)
{
    const Commands &vk = test.vk;
    Buffer source = test.make_buffer(), middle = test.make_buffer(),
        destination = test.make_buffer();
    const VkCommandBuffer primary = test.allocate(VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    const VkCommandBuffer secondary = test.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    const VkBufferImageCopy region = Test::row();

    // Image, buffer and global barriers between four dependent transfers.
    current_section = "vkCmdPipelineBarrier image-buffer-global";
    fill_pattern(source, 1);
    fill_byte(middle, 0x33);
    fill_byte(destination, sentinel);
    test.begin(primary, false);
    test.image_barrier(primary, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vk.CmdCopyBufferToImage(primary, source.handle, test.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    test.image_barrier(primary, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    vk.CmdCopyImageToBuffer(primary, test.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        middle.handle, 1, &region);
    test.buffer_barrier(primary, middle, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    test.copy(primary, middle, destination);
    test.host_barrier(primary);
    test.end(primary);
    test.submit(primary);
    NEED(holds_pattern(middle, 1));
    NEED(holds_pattern(destination, 1));
    pass();

    // A transition made by a submission with no transfer is in effect later.
    current_section = "vkCmdPipelineBarrier layout-across-submissions";
    test.begin(primary, false);
    test.image_barrier(primary, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_GENERAL);
    test.end(primary);
    test.submit(primary);
    fill_byte(destination, sentinel);
    test.begin(primary, false);
    vk.CmdCopyImageToBuffer(primary, test.image, VK_IMAGE_LAYOUT_GENERAL,
        destination.handle, 1, &region);
    test.host_barrier(primary);
    test.end(primary);
    test.submit(primary);
    NEED(holds_pattern(destination, 1));
    pass();

    // Barriers recorded in a secondary command buffer.
    current_section = "vkCmdPipelineBarrier in-secondary";
    fill_pattern(source, 2);
    fill_byte(destination, sentinel);
    test.begin(secondary, true);
    test.image_barrier(secondary, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_GENERAL,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    vk.CmdCopyBufferToImage(secondary, source.handle, test.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    test.image_barrier(secondary, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    test.end(secondary);
    test.begin(primary, false);
    vk.CmdExecuteCommands(primary, 1, &secondary);
    vk.CmdCopyImageToBuffer(primary, test.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        destination.handle, 1, &region);
    test.host_barrier(primary);
    test.end(primary);
    test.submit(primary);
    NEED(holds_pattern(destination, 2));
    pass();

    test.destroy(source);
    test.destroy(middle);
    test.destroy(destination);
}

static void test_execute_commands(Test &test)
{
    const Commands &vk = test.vk;
    Buffer a = test.make_buffer(), b = test.make_buffer(), c = test.make_buffer(),
        d = test.make_buffer();
    const VkCommandBuffer primary = test.allocate(VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    const VkCommandBuffer first = test.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    const VkCommandBuffer second = test.allocate(VK_COMMAND_BUFFER_LEVEL_SECONDARY);

    // first: source -> b. second: b -> c. Each waits for the other's access to
    // b, so both orders are defined and give different results.
    const auto record_first = [&](const Buffer &source) {
        test.begin(first, true);
        test.buffer_barrier(first, b, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_TRANSFER_WRITE_BIT);
        test.copy(first, source, b);
        test.host_barrier(first);
        test.end(first);
    };
    record_first(a);
    test.begin(second, true);
    test.buffer_barrier(second, b, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    test.copy(second, b, c);
    test.host_barrier(second);
    test.end(second);

    const VkCommandBuffer both[2] = {first, second};
    current_section = "vkCmdExecuteCommands two-secondaries-in-order";
    fill_pattern(a, 10);
    fill_byte(b, 0x33);
    fill_byte(c, sentinel);
    test.begin(primary, false);
    vk.CmdExecuteCommands(primary, 2, both);
    test.end(primary);
    test.submit(primary);
    NEED(holds_pattern(b, 10));
    NEED(holds_pattern(c, 10));
    pass();

    // The same recording runs the transfers again on each submission.
    current_section = "vkCmdExecuteCommands resubmission";
    fill_pattern(a, 11);
    fill_byte(b, 0x33);
    fill_byte(c, sentinel);
    test.submit(primary);
    NEED(holds_pattern(b, 11));
    NEED(holds_pattern(c, 11));
    pass();

    // Reversed array: c gets what b held before first overwrote it.
    current_section = "vkCmdExecuteCommands reversed-order";
    const VkCommandBuffer reversed[2] = {second, first};
    fill_pattern(a, 12);
    fill_byte(b, 0x33);
    fill_byte(c, sentinel);
    test.begin(primary, false);
    vk.CmdExecuteCommands(primary, 2, reversed);
    test.end(primary);
    test.submit(primary);
    NEED(holds_byte(c, 0x33));
    NEED(holds_pattern(b, 12));
    pass();

    // Two calls, with a transfer of the primary's own before and after.
    current_section = "vkCmdExecuteCommands two-calls-between-primary-transfers";
    fill_pattern(a, 13);
    fill_pattern(d, 14);
    fill_byte(b, 0x33);
    fill_byte(c, sentinel);
    test.begin(primary, false);
    test.copy(primary, d, c);
    test.buffer_barrier(primary, c, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT);
    vk.CmdExecuteCommands(primary, 1, &first);
    vk.CmdExecuteCommands(primary, 1, &second);
    test.buffer_barrier(primary, c, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT);
    test.copy(primary, c, d);
    test.host_barrier(primary);
    test.end(primary);
    // d is both the source of the first copy and the destination of the last.
    test.submit(primary);
    NEED(holds_pattern(c, 13));
    NEED(holds_pattern(d, 13));
    pass();

    // A re-recorded secondary is what a new primary executes.
    current_section = "vkCmdExecuteCommands re-recorded-secondary";
    record_first(d);
    fill_pattern(a, 15);
    fill_pattern(d, 16);
    fill_byte(b, 0x33);
    fill_byte(c, sentinel);
    test.begin(primary, false);
    vk.CmdExecuteCommands(primary, 2, both);
    test.end(primary);
    test.submit(primary);
    NEED(holds_pattern(b, 16));
    NEED(holds_pattern(c, 16));
    pass();

    test.destroy(a);
    test.destroy(b);
    test.destroy(c);
    test.destroy(d);
}

struct Path {
    const char *label;
    PFN_vkGetInstanceProcAddr gipa;
    const void *instance_chain;
    const char *instance_chain_extension;
};

static void run_path(const Path &path)
{
    current_path = path.label;
    current_section = "setup";
    Test test;
    Commands &vk = test.vk;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instance_info.pNext = path.instance_chain;
    instance_info.pApplicationInfo = &application;
    instance_info.enabledExtensionCount = path.instance_chain_extension ? 1 : 0;
    instance_info.ppEnabledExtensionNames = &path.instance_chain_extension;
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        path.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create_instance &&
        create_instance(&instance_info, nullptr, &test.instance) == VK_SUCCESS);
#define LOAD(name) vk.name = reinterpret_cast<PFN_vk##name>( \
        path.gipa(test.instance, "vk" #name)); NEED(vk.name);
    INSTANCE_COMMANDS(LOAD)
#undef LOAD
    uint32_t count = 1;
    NEED(vk.EnumeratePhysicalDevices(test.instance, &count, &test.physical) == VK_SUCCESS);
    NEED(count == 1);
    VkPhysicalDeviceProperties properties{};
    vk.GetPhysicalDeviceProperties(test.physical, &properties);
    VkQueueFamilyProperties families[4]{};
    uint32_t family_count = 4;
    vk.GetPhysicalDeviceQueueFamilyProperties(test.physical, &family_count, families);
    NEED(family_count >= 1 && (families[0].queueFlags & VK_QUEUE_TRANSFER_BIT));
    std::printf("path=%s device=\"%s\" vendor=0x%04x device_id=0x%04x api=%u.%u "
        "queue0_flags=0x%x\n", path.label, properties.deviceName, properties.vendorID,
        properties.deviceID, VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), families[0].queueFlags);
    vk.GetPhysicalDeviceMemoryProperties(test.physical, &test.memory);

    // The image the barrier checks use has to be supported.
    constexpr VkImageUsageFlags image_usage =
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkFormatProperties format{};
    vk.GetPhysicalDeviceFormatProperties(test.physical, VK_FORMAT_R8_UNORM, &format);
    VkImageFormatProperties image_format{};
    const VkResult supported = vk.GetPhysicalDeviceImageFormatProperties(test.physical,
        VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, image_usage, 0,
        &image_format);
    std::printf("path=%s R8_UNORM linearTilingFeatures=0x%x image format result=%d "
        "maxExtent=%ux%u\n", path.label, format.linearTilingFeatures, supported,
        image_format.maxExtent.width, image_format.maxExtent.height);
    NEED((format.linearTilingFeatures &
        (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT)) ==
        (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT));
    NEED(supported == VK_SUCCESS && image_format.maxExtent.width >= bytes);

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    const char *maintenance1 = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &maintenance1;
    NEED(vk.CreateDevice(test.physical, &device_info, nullptr, &test.device) == VK_SUCCESS);
#define LOAD(name) vk.name = reinterpret_cast<PFN_vk##name>( \
        vk.GetDeviceProcAddr(test.device, "vk" #name)); NEED(vk.name);
    DEVICE_COMMANDS(LOAD)
#undef LOAD
    vk.GetDeviceQueue(test.device, 0, 0, &test.queue);
    NEED(test.queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    NEED(vk.CreateCommandPool(test.device, &pool_info, nullptr, &test.pool) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NEED(vk.CreateFence(test.device, &fence_info, nullptr, &test.fence) == VK_SUCCESS);

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {static_cast<uint32_t>(bytes), 1, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = image_usage;
    NEED(vk.CreateImage(test.device, &image_info, nullptr, &test.image) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    vk.GetImageMemoryRequirements(test.device, test.image, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = test.memory_type(requirements.memoryTypeBits, 0);
    NEED(allocate.memoryTypeIndex != UINT32_MAX);
    NEED(vk.AllocateMemory(test.device, &allocate, nullptr, &test.image_memory) ==
        VK_SUCCESS);
    NEED(vk.BindImageMemory(test.device, test.image, test.image_memory, 0) == VK_SUCCESS);

    // Execution first: its checks do not depend on what a barrier does, so each
    // command's checks are the first to meet a fault in that command.
    test_execute_commands(test);
    test_barriers(test);

    current_section = "teardown";
    NEED(vk.DeviceWaitIdle(test.device) == VK_SUCCESS);
    vk.DestroyImage(test.device, test.image, nullptr);
    vk.FreeMemory(test.device, test.image_memory, nullptr);
    vk.DestroyFence(test.device, test.fence, nullptr);
    vk.DestroyCommandPool(test.device, test.pool, nullptr);
    vk.DestroyDevice(test.device, nullptr);
    vk.DestroyInstance(test.instance, nullptr);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <vulkan-1.dll> <icd.dll>\n", argv[0]);
        return 2;
    }
    const HMODULE loader = LoadLibraryA(argv[1]);
    const HMODULE icd = LoadLibraryA(argv[2]);
    NEED(loader && icd);
    char text[MAX_PATH]{};
    GetModuleFileNameA(loader, text, sizeof(text));
    std::printf("loader=%s\n", text);
    GetModuleFileNameA(icd, text, sizeof(text));
    std::printf("icd=%s\n", text);
    const auto export_of = [](HMODULE module, const char *name) {
        const FARPROC raw = GetProcAddress(module, name);
        PFN_vkGetInstanceProcAddr function = nullptr;
        std::memcpy(&function, &raw, sizeof(raw));
        NEED(function);
        return function;
    };
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    const auto driver_gipa = export_of(icd, "vk_icdGetInstanceProcAddr");
    std::memcpy(&driver.pfnGetInstanceProcAddr, &driver_gipa, sizeof(driver_gipa));
    VkDirectDriverLoadingListLUNARG list{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    run_path({"loader", export_of(loader, "vkGetInstanceProcAddr"), &list,
        VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME});
    run_path({"icd", driver_gipa, nullptr, nullptr});
    std::puts("RESULT PASS");
    return 0;
}
