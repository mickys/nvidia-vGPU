#include <cstdio>
#include <vulkan/vulkan.h>

#define CHECK(expr) do { if (!(expr)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)
#define DEVICE_PROC(name) \
    const auto name##_core = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    CHECK(name##_core && vkGetInstanceProcAddr(instance, #name))

int main()
{
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.apiVersion = VK_API_VERSION_1_1;
    VkInstanceCreateInfo instance_info{};
    instance_info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instance_info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    CHECK(vkCreateInstance(&instance_info, nullptr, &instance) == VK_SUCCESS);
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS);
    CHECK(count == 1 && physical);

    const float priority = 1;
    VkDeviceQueueCreateInfo queue_create{};
    queue_create.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_create.queueCount = 1;
    queue_create.pQueuePriorities = &priority;
    VkDeviceCreateInfo create{};
    create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    create.queueCreateInfoCount = 1;
    create.pQueueCreateInfos = &queue_create;
    const char *maintenance1 = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    create.enabledExtensionCount = 1;
    create.ppEnabledExtensionNames = &maintenance1;
    VkDevice device = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(physical, &create, nullptr, &device) == VK_SUCCESS);

    DEVICE_PROC(vkBindBufferMemory2);
    DEVICE_PROC(vkBindImageMemory2);
    DEVICE_PROC(vkGetBufferMemoryRequirements2);
    DEVICE_PROC(vkGetImageMemoryRequirements2);
    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = 4096;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    CHECK(vkCreateBuffer(device, &buffer_info, nullptr, &buffer) == VK_SUCCESS);

    VkMemoryRequirements base{};
    VkMemoryRequirements2 requirements{};
    requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    VkMemoryDedicatedRequirements dedicated_requirements{};
    dedicated_requirements.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
    requirements.pNext = &dedicated_requirements;
    dedicated_requirements.prefersDedicatedAllocation = VK_TRUE;
    dedicated_requirements.requiresDedicatedAllocation = VK_TRUE;
    VkBufferMemoryRequirementsInfo2 buffer_query{};
    buffer_query.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
    buffer_query.buffer = buffer;
    vkGetBufferMemoryRequirements(device, buffer, &base);
    vkGetBufferMemoryRequirements2_core(device, &buffer_query, &requirements);
    CHECK(dedicated_requirements.prefersDedicatedAllocation == VK_FALSE);
    CHECK(dedicated_requirements.requiresDedicatedAllocation == VK_FALSE);
    CHECK(base.size && requirements.memoryRequirements.size == base.size);
    CHECK(requirements.memoryRequirements.alignment == base.alignment);
    CHECK(requirements.memoryRequirements.memoryTypeBits == base.memoryTypeBits);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    VkMemoryDedicatedAllocateInfo dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
    dedicated.buffer = buffer;
    allocation.pNext = &dedicated;
    allocation.allocationSize = base.size + base.alignment;
    VkDeviceMemory buffer_memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &allocation, nullptr, &buffer_memory) == VK_SUCCESS);
    VkBindBufferMemoryInfo bind_buffer{};
    bind_buffer.sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
    bind_buffer.buffer = buffer;
    bind_buffer.memory = buffer_memory;
    CHECK(vkBindBufferMemory2_core(device, 1, &bind_buffer) == VK_SUCCESS);

    VkImageCreateInfo image_info{};
    image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {16, 16, 1};
    image_info.arrayLayers = image_info.mipLevels = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage image = VK_NULL_HANDLE;
    CHECK(vkCreateImage(device, &image_info, nullptr, &image) == VK_SUCCESS);
    VkImageMemoryRequirementsInfo2 image_query{};
    image_query.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2;
    image_query.image = image;
    vkGetImageMemoryRequirements(device, image, &base);
    dedicated_requirements.prefersDedicatedAllocation = VK_TRUE;
    dedicated_requirements.requiresDedicatedAllocation = VK_TRUE;
    vkGetImageMemoryRequirements2_core(device, &image_query, &requirements);
    CHECK(dedicated_requirements.prefersDedicatedAllocation == VK_FALSE);
    CHECK(dedicated_requirements.requiresDedicatedAllocation == VK_FALSE);
    CHECK(base.size && requirements.memoryRequirements.size == base.size);
    CHECK(requirements.memoryRequirements.alignment == base.alignment);
    CHECK(requirements.memoryRequirements.memoryTypeBits == base.memoryTypeBits);
    dedicated.buffer = VK_NULL_HANDLE;
    dedicated.image = image;
    allocation.allocationSize = base.size;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &allocation, nullptr, &image_memory) == VK_SUCCESS);
    VkBindImageMemoryInfo bind_image{};
    bind_image.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
    bind_image.image = image;
    bind_image.memory = image_memory;
    CHECK(vkBindImageMemory2_core(device, 1, &bind_image) == VK_SUCCESS);
    vkDestroyImage(device, image, nullptr);
    vkFreeMemory(device, image_memory, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, buffer_memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan 1.1 dedicated allocation");
}
