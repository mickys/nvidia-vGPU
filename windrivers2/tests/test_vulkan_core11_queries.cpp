#include <cstdio>
#include <cstring>
#include <vulkan/vulkan.h>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define LOAD(name, instance) reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name))
#define REQUIRE(name) CHECK(LOAD(name, instance))

int main()
{
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    CHECK(vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS);
    REQUIRE(vkEnumeratePhysicalDeviceGroups);
    REQUIRE(vkGetPhysicalDeviceFeatures2);
    REQUIRE(vkGetPhysicalDeviceProperties2);
    REQUIRE(vkGetPhysicalDeviceFormatProperties2);
    REQUIRE(vkGetPhysicalDeviceImageFormatProperties2);
    REQUIRE(vkGetPhysicalDeviceQueueFamilyProperties2);
    REQUIRE(vkGetPhysicalDeviceMemoryProperties2);
    REQUIRE(vkGetPhysicalDeviceSparseImageFormatProperties2);
    REQUIRE(vkGetPhysicalDeviceExternalBufferProperties);
    REQUIRE(vkGetPhysicalDeviceExternalFenceProperties);
    REQUIRE(vkGetPhysicalDeviceExternalSemaphoreProperties);

    uint32_t count = 0;
    CHECK(LOAD(vkEnumeratePhysicalDeviceGroups, instance)(instance, &count, nullptr) == VK_SUCCESS);
    CHECK(count == 1);
    VkPhysicalDeviceGroupProperties group{};
    group.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES;
    CHECK(LOAD(vkEnumeratePhysicalDeviceGroups, instance)(instance, &count, &group) == VK_SUCCESS);
    CHECK(count == 1 && group.physicalDeviceCount == 1 && group.subsetAllocation == VK_FALSE);
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS);
    CHECK(count == 1 && physical && physical == group.physicalDevices[0]);

    VkPhysicalDeviceFeatures features{};
    VkPhysicalDeviceFeatures2 features2{};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    vkGetPhysicalDeviceFeatures(physical, &features);
    LOAD(vkGetPhysicalDeviceFeatures2, instance)(physical, &features2);
    CHECK(std::memcmp(&features, &features2.features, sizeof(features)) == 0);
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceProperties2 properties2{};
    properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    vkGetPhysicalDeviceProperties(physical, &properties);
    LOAD(vkGetPhysicalDeviceProperties2, instance)(physical, &properties2);
    CHECK(properties.apiVersion >= VK_API_VERSION_1_1);
    CHECK(properties.vendorID == properties2.properties.vendorID);
    CHECK(properties.deviceID == properties2.properties.deviceID);
    CHECK(properties.apiVersion == properties2.properties.apiVersion);
    VkFormatProperties format{};
    VkFormatProperties2 format2{};
    format2.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2;
    LOAD(vkGetPhysicalDeviceFormatProperties, instance)(physical, VK_FORMAT_R8_UNORM, &format);
    LOAD(vkGetPhysicalDeviceFormatProperties2, instance)(physical, VK_FORMAT_R8_UNORM, &format2);
    CHECK(std::memcmp(&format, &format2.formatProperties, sizeof(format)) == 0);

    VkQueueFamilyProperties queue{};
    VkQueueFamilyProperties2 queue2{};
    queue2.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2;
    count = 1;
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties, instance)(physical, &count, &queue);
    CHECK(count == 1 && queue.queueCount);
    LOAD(vkGetPhysicalDeviceQueueFamilyProperties2, instance)(physical, &count, &queue2);
    CHECK(count == 1 && std::memcmp(&queue, &queue2.queueFamilyProperties, sizeof(queue)) == 0);

    VkPhysicalDeviceSparseImageFormatInfo2 sparse{};
    sparse.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SPARSE_IMAGE_FORMAT_INFO_2;
    sparse.format = VK_FORMAT_R8_UNORM;
    sparse.type = VK_IMAGE_TYPE_2D;
    sparse.samples = VK_SAMPLE_COUNT_1_BIT;
    sparse.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    sparse.tiling = VK_IMAGE_TILING_LINEAR;
    LOAD(vkGetPhysicalDeviceSparseImageFormatProperties2, instance)(physical, &sparse, &count, nullptr);
    CHECK(count == 0);
    count = 1;
    LOAD(vkGetPhysicalDeviceSparseImageFormatProperties, instance)(physical, sparse.format,
        sparse.type, sparse.samples, sparse.usage, sparse.tiling, &count, nullptr);
    CHECK(count == 0);

    VkPhysicalDeviceImageFormatInfo2 image{};
    image.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
    image.format = sparse.format;
    image.type = sparse.type;
    image.usage = sparse.usage;
    image.tiling = sparse.tiling;
    VkImageFormatProperties image1{};
    VkImageFormatProperties2 image2{};
    image2.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
    CHECK(LOAD(vkGetPhysicalDeviceImageFormatProperties, instance)(physical, image.format,
        image.type, image.tiling, image.usage, 0, &image1) == VK_SUCCESS);
    CHECK(LOAD(vkGetPhysicalDeviceImageFormatProperties2, instance)(physical, &image, &image2) == VK_SUCCESS);
    CHECK(std::memcmp(&image1, &image2.imageFormatProperties, sizeof(image1)) == 0);
    VkPhysicalDeviceMemoryProperties2 memory{};
    memory.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2;
    LOAD(vkGetPhysicalDeviceMemoryProperties2, instance)(physical, &memory);
    VkPhysicalDeviceMemoryProperties memory1{};
    LOAD(vkGetPhysicalDeviceMemoryProperties, instance)(physical, &memory1);
    CHECK(memory1.memoryTypeCount && memory1.memoryHeapCount);
    CHECK(std::memcmp(&memory1, &memory.memoryProperties, sizeof(memory1)) == 0);
    VkPhysicalDeviceExternalBufferInfo external_info{};
    external_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_BUFFER_INFO;
    external_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    external_info.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkExternalBufferProperties external{};
    external.sType = VK_STRUCTURE_TYPE_EXTERNAL_BUFFER_PROPERTIES;
    external.externalMemoryProperties.externalMemoryFeatures = ~0u;
    LOAD(vkGetPhysicalDeviceExternalBufferProperties, instance)(physical, &external_info, &external);
    CHECK(external.externalMemoryProperties.externalMemoryFeatures == 0);
    CHECK(external.externalMemoryProperties.exportFromImportedHandleTypes == 0);
    CHECK(external.externalMemoryProperties.compatibleHandleTypes == external_info.handleType);

    VkPhysicalDeviceExternalFenceInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO;
    fence_info.handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkExternalFenceProperties fence{};
    fence.sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES;
    fence.compatibleHandleTypes = fence.exportFromImportedHandleTypes = fence.externalFenceFeatures = ~0u;
    LOAD(vkGetPhysicalDeviceExternalFenceProperties, instance)(physical, &fence_info, &fence);
    CHECK(!fence.compatibleHandleTypes && !fence.exportFromImportedHandleTypes &&
          !fence.externalFenceFeatures);

    VkPhysicalDeviceExternalSemaphoreInfo semaphore_info{};
    semaphore_info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO;
    semaphore_info.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_BIT;
    VkExternalSemaphoreProperties semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES;
    semaphore.compatibleHandleTypes = semaphore.exportFromImportedHandleTypes =
        semaphore.externalSemaphoreFeatures = ~0u;
    LOAD(vkGetPhysicalDeviceExternalSemaphoreProperties, instance)(physical, &semaphore_info, &semaphore);
    CHECK(!semaphore.compatibleHandleTypes && !semaphore.exportFromImportedHandleTypes &&
          !semaphore.externalSemaphoreFeatures);

    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkDevice device = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(physical, &device_info, nullptr, &device) == VK_SUCCESS);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan 1.1 core physical-device queries");
}
