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
    const char *maintenance1 = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    create.enabledExtensionCount = 1;
    create.ppEnabledExtensionNames = &maintenance1;
    VkDevice device = VK_NULL_HANDLE;
    CHECK(vkCreateDevice(physical, &create, nullptr, &device) == VK_SUCCESS);

    DEVICE_PROC(vkBindBufferMemory2);
    DEVICE_PROC(vkBindImageMemory2);
    DEVICE_PROC(vkGetBufferMemoryRequirements2);
    DEVICE_PROC(vkGetImageMemoryRequirements2);
    DEVICE_PROC(vkGetImageSparseMemoryRequirements2);
    DEVICE_PROC(vkTrimCommandPool);
    DEVICE_PROC(vkGetDeviceQueue2);
    DEVICE_PROC(vkCreateDescriptorUpdateTemplate);
    DEVICE_PROC(vkDestroyDescriptorUpdateTemplate);
    DEVICE_PROC(vkUpdateDescriptorSetWithTemplate);
    DEVICE_PROC(vkGetDescriptorSetLayoutSupport);
    DEVICE_PROC(vkCreateSamplerYcbcrConversion);
    DEVICE_PROC(vkDestroySamplerYcbcrConversion);

    CHECK(!vkGetDeviceProcAddr(device, "vkBindBufferMemory2KHR"));
    CHECK(!vkGetDeviceProcAddr(device, "vkGetImageMemoryRequirements2KHR"));
    CHECK(!vkGetDeviceProcAddr(device, "vkCreateDescriptorUpdateTemplateKHR"));
    CHECK(!vkGetDeviceProcAddr(device, "vkCreateSamplerYcbcrConversionKHR"));
    // Creating a conversion requires enabling the unsupported feature.
    vkDestroySamplerYcbcrConversion_core(device, VK_NULL_HANDLE, nullptr);

    VkDeviceQueueInfo2 queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2;
    VkQueue original = VK_NULL_HANDLE, queried = VK_NULL_HANDLE;
    vkGetDeviceQueue(device, 0, 0, &original);
    vkGetDeviceQueue2_core(device, &queue_info, &queried);
    CHECK(original && original == queried);

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    VkCommandPool pool = VK_NULL_HANDLE;
    CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo command_info{};
    command_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    command_info.commandPool = pool;
    command_info.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    command_info.commandBufferCount = 2;
    VkCommandBuffer released[2]{};
    CHECK(vkAllocateCommandBuffers(device, &command_info, released) == VK_SUCCESS);
    const VkCommandBufferBeginInfo begin{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr
    };
    for (VkCommandBuffer command : released) {
        CHECK(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
        CHECK(vkEndCommandBuffer(command) == VK_SUCCESS);
    }
    vkFreeCommandBuffers(device, pool, 2, released);
    vkTrimCommandPool_core(device, pool, 0);

    VkBufferCreateInfo buffer_info{};
    buffer_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    buffer_info.size = 4096;
    buffer_info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    CHECK(vkCreateBuffer(device, &buffer_info, nullptr, &buffer) == VK_SUCCESS);

    VkMemoryRequirements base{};
    VkMemoryRequirements2 requirements{};
    requirements.sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2;
    VkMemoryDedicatedRequirements dedicated{};
    dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS;
    requirements.pNext = &dedicated;
    VkBufferMemoryRequirementsInfo2 buffer_query{};
    buffer_query.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_REQUIREMENTS_INFO_2;
    buffer_query.buffer = buffer;
    vkGetBufferMemoryRequirements(device, buffer, &base);
    dedicated.prefersDedicatedAllocation = VK_TRUE;
    dedicated.requiresDedicatedAllocation = VK_TRUE;
    vkGetBufferMemoryRequirements2_core(device, &buffer_query, &requirements);
    CHECK(requirements.pNext == &dedicated);
    CHECK(dedicated.sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
    CHECK(dedicated.pNext == nullptr);
    CHECK(dedicated.prefersDedicatedAllocation == VK_FALSE);
    CHECK(dedicated.requiresDedicatedAllocation == VK_FALSE);
    CHECK(base.size && requirements.memoryRequirements.size == base.size);
    CHECK(requirements.memoryRequirements.alignment == base.alignment);
    CHECK(requirements.memoryRequirements.memoryTypeBits == base.memoryTypeBits);
    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = base.size;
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
    dedicated.prefersDedicatedAllocation = VK_TRUE;
    dedicated.requiresDedicatedAllocation = VK_TRUE;
    vkGetImageMemoryRequirements2_core(device, &image_query, &requirements);
    CHECK(requirements.pNext == &dedicated);
    CHECK(dedicated.sType == VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS);
    CHECK(dedicated.pNext == nullptr);
    CHECK(dedicated.prefersDedicatedAllocation == VK_FALSE);
    CHECK(dedicated.requiresDedicatedAllocation == VK_FALSE);
    CHECK(base.size && requirements.memoryRequirements.size == base.size);
    CHECK(requirements.memoryRequirements.alignment == base.alignment);
    CHECK(requirements.memoryRequirements.memoryTypeBits == base.memoryTypeBits);
    std::puts("PASS buffer and image dedicated requirements chains");
    allocation.allocationSize = base.size;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &allocation, nullptr, &image_memory) == VK_SUCCESS);
    VkBindImageMemoryInfo bind_image{};
    bind_image.sType = VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_INFO;
    bind_image.image = image;
    bind_image.memory = image_memory;
    CHECK(vkBindImageMemory2_core(device, 1, &bind_image) == VK_SUCCESS);
    VkImage grouped_image = VK_NULL_HANDLE;
    CHECK(vkCreateImage(device, &image_info, nullptr, &grouped_image) == VK_SUCCESS);
    VkDeviceMemory grouped_memory = VK_NULL_HANDLE;
    CHECK(vkAllocateMemory(device, &allocation, nullptr, &grouped_memory) == VK_SUCCESS);
    const VkBindImageMemoryDeviceGroupInfo bind_group{
        VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_DEVICE_GROUP_INFO, nullptr, 0, nullptr, 0, nullptr
    };
    bind_image.pNext = &bind_group;
    bind_image.image = grouped_image;
    bind_image.memory = grouped_memory;
    CHECK(vkBindImageMemory2_core(device, 1, &bind_image) == VK_SUCCESS);
    std::puts("PASS singleton image bind with both group counts zero");
    VkImageSparseMemoryRequirementsInfo2 sparse_query{};
    sparse_query.sType = VK_STRUCTURE_TYPE_IMAGE_SPARSE_MEMORY_REQUIREMENTS_INFO_2;
    sparse_query.image = image;
    count = 1;
    vkGetImageSparseMemoryRequirements2_core(device, &sparse_query, &count, nullptr);
    CHECK(count == 0);

    const VkDescriptorSetLayoutBinding binding{
        0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr
    };
    const VkDescriptorSetLayoutCreateInfo layout_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding
    };
    VkDescriptorSetLayoutSupport supported{};
    supported.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT;
    vkGetDescriptorSetLayoutSupport_core(device, &layout_info, &supported);
    CHECK(supported.supported);
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorSetLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    const VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    const VkDescriptorPoolCreateInfo descriptor_pool_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &pool_size
    };
    VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorPool(device, &descriptor_pool_info, nullptr, &descriptor_pool) == VK_SUCCESS);
    const VkDescriptorSetAllocateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptor_pool, 1, &layout
    };
    VkDescriptorSet set = VK_NULL_HANDLE;
    CHECK(vkAllocateDescriptorSets(device, &set_info, &set) == VK_SUCCESS);
    const VkDescriptorUpdateTemplateEntry entry{
        0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 0, sizeof(VkDescriptorBufferInfo)
    };
    VkDescriptorUpdateTemplateCreateInfo template_info{};
    template_info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO;
    template_info.descriptorUpdateEntryCount = 1;
    template_info.pDescriptorUpdateEntries = &entry;
    template_info.descriptorSetLayout = layout;
    VkDescriptorUpdateTemplate update = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorUpdateTemplate_core(device, &template_info, nullptr, &update) == VK_SUCCESS);
    const VkDescriptorBufferInfo descriptor{buffer, 0, buffer_info.size};
    vkUpdateDescriptorSetWithTemplate_core(device, set, update, &descriptor);
    vkDestroyDescriptorUpdateTemplate_core(device, update, nullptr);
    vkDestroyDescriptorPool(device, descriptor_pool, nullptr);
    vkDestroyDescriptorSetLayout(device, layout, nullptr);

    void *mapped = nullptr;
    CHECK(vkMapMemory(device, buffer_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    std::memset(mapped, 0x5a, static_cast<size_t>(buffer_info.size));
    command_info.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    CHECK(vkAllocateCommandBuffers(device, &command_info, &command) == VK_SUCCESS);
    CHECK(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
    vkCmdFillBuffer(command, buffer, 16, 64, 0xaabbccdd);
    const VkMemoryBarrier visibility{
        VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT
    };
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &visibility, 0, nullptr, 0, nullptr);
    CHECK(vkEndCommandBuffer(command) == VK_SUCCESS);
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    CHECK(vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    CHECK(vkQueueSubmit(original, 1, &submit, fence) == VK_SUCCESS);
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    const auto *bytes = static_cast<const unsigned char *>(mapped);
    const unsigned char expected[] = {0xdd, 0xcc, 0xbb, 0xaa};
    for (size_t i = 0; i < buffer_info.size; ++i)
        CHECK(bytes[i] == (i >= 16 && i < 80 ? expected[i % 4] : 0x5a));
    vkUnmapMemory(device, buffer_memory);
    vkDestroyFence(device, fence, nullptr);
    vkFreeCommandBuffers(device, pool, 1, &command);
    vkDestroyCommandPool(device, pool, nullptr);
    std::puts("PASS guarded submission after trim of previously used pool");

    vkDestroyImage(device, grouped_image, nullptr);
    vkFreeMemory(device, grouped_memory, nullptr);
    vkDestroyImage(device, image, nullptr);
    vkFreeMemory(device, image_memory, nullptr);
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, buffer_memory, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::puts("PASS Vulkan 1.1 core device commands with dedicated requirements");
}
