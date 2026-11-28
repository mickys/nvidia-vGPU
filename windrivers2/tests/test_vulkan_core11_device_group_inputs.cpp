#include <cstdio>
#include <cstring>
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
    const VkDeviceGroupDeviceCreateInfo device_group{
        VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO, nullptr, 1, &physical
    };
    create.pNext = &device_group;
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
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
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
    const VkMemoryAllocateFlagsInfo allocation_mask{
        VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, &dedicated, VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT, 1
    };
    allocation.pNext = &allocation_mask;
    const uint32_t index = 0;
    allocation.allocationSize = base.size + base.alignment;
    VkDeviceMemory buffer_memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &allocation, nullptr, &buffer_memory) == VK_SUCCESS);
    VkBindBufferMemoryInfo bind_buffer{};
    bind_buffer.sType = VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_INFO;
    const VkBindBufferMemoryDeviceGroupInfo buffer_bind_group{
        VK_STRUCTURE_TYPE_BIND_BUFFER_MEMORY_DEVICE_GROUP_INFO, nullptr, 1, &index
    };
    bind_buffer.pNext = &buffer_bind_group;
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
    const VkBindImageMemoryDeviceGroupInfo image_bind_group{
        VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_DEVICE_GROUP_INFO, nullptr, 1, &index, 0, nullptr
    };
    bind_image.pNext = &image_bind_group;
    bind_image.image = image;
    bind_image.memory = image_memory;
    CHECK(vkBindImageMemory2_core(device, 1, &bind_image) == VK_SUCCESS);
    void *mapped = nullptr;
    CHECK(vkMapMemory(device, buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0x5a, static_cast<size_t>(buffer_info.size));
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkCommandBufferAllocateInfo command_info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    VkCommandBuffer command = VK_NULL_HANDLE;
    CHECK(vkAllocateCommandBuffers(device, &command_info, &command) == VK_SUCCESS);
    const uint32_t mask = 1;
    const VkDeviceGroupCommandBufferBeginInfo begin_group{
        VK_STRUCTURE_TYPE_DEVICE_GROUP_COMMAND_BUFFER_BEGIN_INFO, nullptr, mask
    };
    const VkCommandBufferBeginInfo begin{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, &begin_group, 0, nullptr
    };
    CHECK(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
    vkCmdFillBuffer(command, buffer, 16, 64, 0xaabbccdd);
    const VkMemoryBarrier visibility{
        VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT
    };
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &visibility, 0, nullptr, 0, nullptr);
    CHECK(vkEndCommandBuffer(command) == VK_SUCCESS);

    VkQueue queue = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);
    const VkProtectedSubmitInfo protected_submit{
        VK_STRUCTURE_TYPE_PROTECTED_SUBMIT_INFO, nullptr, VK_FALSE
    };
    VkSemaphore semaphore = VK_NULL_HANDLE;
    const VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, nullptr, 0};
    CHECK(vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore) == VK_SUCCESS);
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    const uint32_t zero_mask = 0;
    const VkDeviceGroupSubmitInfo signal_group{
        VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO, nullptr, 0, nullptr, 1, &zero_mask, 1, &index
    };
    const VkDeviceGroupSubmitInfo submit_group{
        VK_STRUCTURE_TYPE_DEVICE_GROUP_SUBMIT_INFO, &protected_submit, 1, &index,
        1, &mask, 0, nullptr
    };
    const VkSubmitInfo masked_submit{
        VK_STRUCTURE_TYPE_SUBMIT_INFO, &signal_group, 0, nullptr, nullptr, 1, &command, 1, &semaphore
    };
    const VkSubmitInfo active_submit{
        VK_STRUCTURE_TYPE_SUBMIT_INFO, &submit_group, 1, &semaphore, &wait_stage, 1, &command, 0, nullptr
    };
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    CHECK(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    CHECK(vkQueueSubmit(queue, 1, &masked_submit, fence) == VK_SUCCESS);
    constexpr uint64_t timeout = 5'000'000'000;
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, timeout) == VK_SUCCESS);
    const auto *bytes = static_cast<const unsigned char *>(mapped);
    for (size_t i = 0; i < buffer_info.size; ++i)
        CHECK(bytes[i] == 0x5a);
    std::puts("PASS zero submit mask signaled fence and left all 4096 bytes unchanged");

    CHECK(vkResetFences(device, 1, &fence) == VK_SUCCESS);
    CHECK(vkQueueSubmit(queue, 1, &active_submit, fence) == VK_SUCCESS);
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, timeout) == VK_SUCCESS);
    const unsigned char expected[] = {0xdd, 0xcc, 0xbb, 0xaa};
    for (size_t i = 0; i < buffer_info.size; ++i)
        CHECK(bytes[i] == (i >= 16 && i < 80 ? expected[i % 4] : 0x5a));
    vkUnmapMemory(device, buffer_memory);
    vkDestroyFence(device, fence, nullptr);
    vkDestroySemaphore(device, semaphore, nullptr);
    vkDestroyCommandPool(device, pool, nullptr);

    vkDestroyImage(device, image, nullptr);
    vkFreeMemory(device, image_memory, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, buffer_memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan 1.1 singleton device-group input chains");
}
