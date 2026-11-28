// SPDX-License-Identifier: MIT
#include <cstdio>
#include <cstring>
#include <vector>
#include <vulkan/vulkan.h>

#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define PROC(name) auto name##_proc = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    CHECK(name##_proc && vkGetInstanceProcAddr(instance, #name))

int main()
{
    const char *props = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    ci.enabledExtensionCount = 1;
    ci.ppEnabledExtensionNames = &props;
    VkInstance instance;
    CHECK(vkCreateInstance(&ci, nullptr, &instance) == VK_SUCCESS);
    VkPhysicalDevice physical;
    uint32_t count = 1;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS && count == 1);
    uint32_t queue_count = 1;
    VkQueueFamilyProperties queue_family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &queue_count, &queue_family);
    CHECK(queue_count == 1 && queue_family.queueCount &&
        (queue_family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    VkPhysicalDeviceMemoryProperties memory_properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);

    const char *extension = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
    CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(count);
    CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
    bool available = false;
    bool maintenance1 = false;
    for (const auto &item : extensions) {
        available |= std::strcmp(item.extensionName, extension) == 0;
        maintenance1 |= std::strcmp(item.extensionName, VK_KHR_MAINTENANCE1_EXTENSION_NAME) == 0;
    }
    CHECK(available && maintenance1);
    auto feature_query = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures2KHR>(
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceFeatures2KHR"));
    auto property_query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR"));
    CHECK(feature_query && property_query);
    VkPhysicalDeviceTimelineSemaphoreFeatures features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
    VkPhysicalDeviceFeatures2 feature_list{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &features};
    feature_query(physical, &feature_list);
    CHECK(features.timelineSemaphore == VK_TRUE);
    VkPhysicalDeviceTimelineSemaphoreProperties timeline_properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &timeline_properties};
    property_query(physical, &properties);
    CHECK(VK_API_VERSION_MAJOR(properties.properties.apiVersion) == 1 && VK_API_VERSION_MINOR(properties.properties.apiVersion) == 0);
    CHECK(timeline_properties.maxTimelineSemaphoreValueDifference == UINT64_MAX);
    CHECK(properties.properties.limits.maxMemoryAllocationCount >= 2);

    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.pNext = &features;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    const char *device_extensions[] = {extension, VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    device_info.enabledExtensionCount = 2;
    device_info.ppEnabledExtensionNames = device_extensions;
    VkDevice device;
    CHECK(vkCreateDevice(physical, &device_info, nullptr, &device) == VK_SUCCESS);
    PROC(vkGetSemaphoreCounterValueKHR);
    PROC(vkSignalSemaphoreKHR);
    PROC(vkWaitSemaphoresKHR);

    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO, nullptr, VK_SEMAPHORE_TYPE_TIMELINE, 2};
    VkSemaphoreCreateInfo sem_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, &type};
    VkSemaphore semaphores[2];
    for (auto &semaphore : semaphores)
        CHECK(vkCreateSemaphore(device, &sem_info, nullptr, &semaphore) == VK_SUCCESS);
    uint64_t value = 0;
    CHECK(vkGetSemaphoreCounterValueKHR_proc(device, semaphores[0], &value) == VK_SUCCESS && value == 2);

    VkBufferCreateInfo bc{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bc.size = 4096;
    bc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer;
    CHECK(vkCreateBuffer(device, &bc, nullptr, &buffer) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = requirements.size;
    constexpr VkMemoryPropertyFlags coherent =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (alloc.memoryTypeIndex < memory_properties.memoryTypeCount &&
        (!(requirements.memoryTypeBits & (1u << alloc.memoryTypeIndex)) ||
        (memory_properties.memoryTypes[alloc.memoryTypeIndex].propertyFlags & coherent) != coherent))
        ++alloc.memoryTypeIndex;
    CHECK(alloc.memoryTypeIndex < memory_properties.memoryTypeCount);
    VkDeviceMemory memory;
    CHECK(vkAllocateMemory(device, &alloc, nullptr, &memory) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(device, buffer, memory, 0) == VK_SUCCESS);
    void *mapped;
    CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0xa5, static_cast<size_t>(bc.size));
    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(device, &pc, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr,
        pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer command;
    CHECK(vkAllocateCommandBuffers(device, &ca, &command) == VK_SUCCESS);
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
    vkCmdFillBuffer(command, buffer, 16, 64, 0x55555555);
    const VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &barrier, 0, nullptr, 0, nullptr);
    CHECK(vkEndCommandBuffer(command) == VK_SUCCESS);
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence;
    CHECK(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);

    const uint64_t wait_value = 5, signal_value = 8;
    const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkTimelineSemaphoreSubmitInfo timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        nullptr, 1, &wait_value, 1, &signal_value};
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &timeline, 1, &semaphores[0],
        &stage, 1, &command, 1, &semaphores[1]};
    CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 0) == VK_TIMEOUT);

    const uint64_t values[2] = {wait_value, signal_value};
    VkSemaphoreWaitInfo wait{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO, nullptr, 0, 2, semaphores, values};
    CHECK(vkWaitSemaphoresKHR_proc(device, &wait, 0) == VK_TIMEOUT);
    const VkSemaphoreSignalInfo signal{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, semaphores[0], wait_value};
    CHECK(vkSignalSemaphoreKHR_proc(device, &signal) == VK_SUCCESS);
    wait.flags = VK_SEMAPHORE_WAIT_ANY_BIT;
    CHECK(vkWaitSemaphoresKHR_proc(device, &wait, 0) == VK_SUCCESS);
    wait.flags = 0;
    CHECK(vkWaitSemaphoresKHR_proc(device, &wait, 5'000'000'000ull) == VK_SUCCESS);
    CHECK(vkGetSemaphoreCounterValueKHR_proc(device, semaphores[1], &value) == VK_SUCCESS && value == signal_value);
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ull) == VK_SUCCESS);
    auto bytes = static_cast<const unsigned char *>(mapped);
    for (VkDeviceSize i = 0; i < bc.size; ++i)
        CHECK(bytes[i] == (i >= 16 && i < 80 ? 0x55 : 0xa5));

    // Queue a transition and its dependent copy before releasing the first
    // entry. The second submit must see the first entry's planned layout.
    std::memset(mapped, 0xa5, static_cast<size_t>(bc.size));
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {16, 4, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical, image_info.format, &format);
    constexpr VkFormatFeatureFlags transfer = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
        VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
    CHECK((format.linearTilingFeatures & transfer) == transfer);
    VkImageFormatProperties image_limits{};
    CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, image_info.format, image_info.imageType,
        image_info.tiling, image_info.usage, 0, &image_limits) == VK_SUCCESS);
    CHECK(image_limits.maxExtent.width >= image_info.extent.width &&
        image_limits.maxExtent.height >= image_info.extent.height && image_limits.maxExtent.depth >= 1 &&
        image_limits.maxMipLevels >= 1 && image_limits.maxArrayLayers >= 1 &&
        (image_limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    VkImage image;
    CHECK(vkCreateImage(device, &image_info, nullptr, &image) == VK_SUCCESS);
    vkGetImageMemoryRequirements(device, image, &requirements);
    alloc.allocationSize = requirements.size;
    alloc.memoryTypeIndex = 0;
    while (alloc.memoryTypeIndex < memory_properties.memoryTypeCount &&
        !(requirements.memoryTypeBits & (1u << alloc.memoryTypeIndex)))
        ++alloc.memoryTypeIndex;
    CHECK(alloc.memoryTypeIndex < memory_properties.memoryTypeCount);
    VkDeviceMemory image_memory;
    CHECK(vkAllocateMemory(device, &alloc, nullptr, &image_memory) == VK_SUCCESS);
    CHECK(vkBindImageMemory(device, image, image_memory, 0) == VK_SUCCESS);

    VkCommandBuffer image_commands[2];
    ca.commandBufferCount = 2;
    CHECK(vkAllocateCommandBuffers(device, &ca, image_commands) == VK_SUCCESS);
    VkImageMemoryBarrier transition{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    transition.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    transition.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    transition.srcQueueFamilyIndex = transition.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    transition.image = image;
    transition.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CHECK(vkBeginCommandBuffer(image_commands[0], &begin) == VK_SUCCESS);
    vkCmdPipelineBarrier(image_commands[0], VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &transition);
    const VkClearColorValue white{{1.f, 0.f, 0.f, 1.f}};
    vkCmdClearColorImage(image_commands[0], image, transition.newLayout, &white, 1, &transition.subresourceRange);
    transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    transition.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    vkCmdPipelineBarrier(image_commands[0], VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &transition);
    CHECK(vkEndCommandBuffer(image_commands[0]) == VK_SUCCESS);
    CHECK(vkBeginCommandBuffer(image_commands[1], &begin) == VK_SUCCESS);
    VkBufferImageCopy copy{};
    copy.bufferOffset = 128;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = image_info.extent;
    vkCmdCopyImageToBuffer(image_commands[1], image, transition.newLayout, buffer, 1, &copy);
    vkCmdPipelineBarrier(image_commands[1], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &barrier, 0, nullptr, 0, nullptr);
    CHECK(vkEndCommandBuffer(image_commands[1]) == VK_SUCCESS);

    CHECK(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    const uint64_t image_gate = 10;
    VkTimelineSemaphoreSubmitInfo image_timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        nullptr, 1, &image_gate, 0, nullptr};
    VkSubmitInfo image_submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, &image_timeline, 1, &semaphores[0],
        &stage, 1, &image_commands[0], 0, nullptr};
    VkSubmitInfo copy_submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    copy_submit.commandBufferCount = 1;
    copy_submit.pCommandBuffers = &image_commands[1];
    CHECK(vkQueueSubmit(queue, 1, &image_submit, VK_NULL_HANDLE) == VK_SUCCESS);
    CHECK(vkQueueSubmit(queue, 1, &copy_submit, fence) == VK_SUCCESS);
    CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
    const VkSemaphoreSignalInfo release_image{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
        nullptr, semaphores[0], image_gate};
    CHECK(vkSignalSemaphoreKHR_proc(device, &release_image) == VK_SUCCESS);
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5'000'000'000ull) == VK_SUCCESS);
    for (VkDeviceSize i = 0; i < bc.size; ++i)
        CHECK(bytes[i] == (i >= 128 && i < 192 ? 0xff : 0xa5));
    std::puts("PASS timeline queued image transition and guarded copy");
    vkDestroyImage(device, image, nullptr);
    vkFreeMemory(device, image_memory, nullptr);

    // A sets the event only after the host timeline signal. B must queue
    // behind it and consume the transfer data through the event dependency.
    std::memset(mapped, 0xa5, static_cast<size_t>(bc.size));
    VkEvent event;
    const VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    CHECK(vkCreateEvent(device, &event_info, nullptr, &event) == VK_SUCCESS);
    VkCommandBuffer event_commands[2];
    ca.commandBufferCount = 2;
    CHECK(vkAllocateCommandBuffers(device, &ca, event_commands) == VK_SUCCESS);
    CHECK(vkBeginCommandBuffer(event_commands[0], &begin) == VK_SUCCESS);
    vkCmdFillBuffer(event_commands[0], buffer, 16, 64, 0x37373737);
    vkCmdSetEvent(event_commands[0], event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    CHECK(vkEndCommandBuffer(event_commands[0]) == VK_SUCCESS);
    CHECK(vkBeginCommandBuffer(event_commands[1], &begin) == VK_SUCCESS);
    const VkMemoryBarrier event_barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
    vkCmdWaitEvents(event_commands[1], 1, &event, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 1, &event_barrier, 0, nullptr, 0, nullptr);
    const VkBufferCopy event_copy{16, 256, 64};
    vkCmdCopyBuffer(event_commands[1], buffer, buffer, 1, &event_copy);
    vkCmdPipelineBarrier(event_commands[1], VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    CHECK(vkEndCommandBuffer(event_commands[1]) == VK_SUCCESS);

    VkFence producer;
    CHECK(vkCreateFence(device, &fence_info, nullptr, &producer) == VK_SUCCESS);
    CHECK(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    const uint64_t event_gate = 12;
    const VkTimelineSemaphoreSubmitInfo event_timeline{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
        nullptr, 1, &event_gate, 0, nullptr};
    const VkSubmitInfo produce_event{VK_STRUCTURE_TYPE_SUBMIT_INFO, &event_timeline,
        1, &semaphores[0], &stage, 1, &event_commands[0], 0, nullptr};
    const VkSubmitInfo consume_event{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr,
        0, nullptr, nullptr, 1, &event_commands[1], 0, nullptr};
    CHECK(vkQueueSubmit(queue, 1, &produce_event, producer) == VK_SUCCESS);
    CHECK(vkQueueSubmit(queue, 1, &consume_event, fence) == VK_SUCCESS);
    CHECK(vkGetEventStatus(device, event) == VK_EVENT_RESET);
    const VkFence event_fences[] = {producer, fence};
    CHECK(vkWaitForFences(device, 2, event_fences, VK_FALSE, 0) == VK_TIMEOUT);
    const VkSemaphoreSignalInfo release_event{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
        nullptr, semaphores[0], event_gate};
    CHECK(vkSignalSemaphoreKHR_proc(device, &release_event) == VK_SUCCESS);
    CHECK(vkWaitForFences(device, 2, event_fences, VK_TRUE, 5'000'000'000ull) == VK_SUCCESS);
    CHECK(vkGetEventStatus(device, event) == VK_EVENT_SET);
    for (VkDeviceSize i = 0; i < bc.size; ++i) {
        const bool written = (i >= 16 && i < 80) || (i >= 256 && i < 320);
        CHECK(bytes[i] == (written ? 0x37 : 0xa5));
    }
    std::puts("PASS timeline predecessor set event and queued wait copied guarded data");
    vkDestroyFence(device, producer, nullptr);
    vkDestroyEvent(device, event, nullptr);

    vkDestroyFence(device, fence, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);
    vkUnmapMemory(device, memory);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    for (auto semaphore : semaphores) vkDestroySemaphore(device, semaphore, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan 1.0 VK_KHR_timeline_semaphore");
}
