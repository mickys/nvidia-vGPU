// SPDX-License-Identifier: MIT
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define INIT(type) {.sType = VK_STRUCTURE_TYPE_##type}
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while (0)
#define VK(expr) do { VkResult result = (expr); printf("%s = %d\n", #expr, result); if (result != VK_SUCCESS) return 1; } while (0)

int main(int argc, char **argv)
{
    const int expect_disabled = argc == 2 && !strcmp(argv[1], "--disabled");
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0,
    };
    VkInstanceCreateInfo instance_info = INIT(INSTANCE_CREATE_INFO);
    instance_info.pApplicationInfo = &app;
    const char *group_creation = VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME;
    instance_info.enabledExtensionCount = 1;
    instance_info.ppEnabledExtensionNames = &group_creation;
    VkInstance instance;
    VK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t count = 0;
    VK(vkEnumeratePhysicalDevices(instance, &count, NULL));
    CHECK(count == 1);
    VkPhysicalDevice physical;
    VK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    VkQueueFamilyProperties families[16];
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, NULL);
    CHECK(count && count <= 16);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families);
    uint32_t family = 0;
    while (family < count && !(families[family].queueFlags & VK_QUEUE_COMPUTE_BIT)) ++family;
    CHECK(expect_disabled ? family == count : family < count);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = INIT(DEVICE_QUEUE_CREATE_INFO);
    queue_info.queueFamilyIndex = expect_disabled ? 0 : family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info = INIT(DEVICE_CREATE_INFO);
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkPhysicalDeviceGroupProperties singleton = INIT(PHYSICAL_DEVICE_GROUP_PROPERTIES);
    uint32_t group_count = 1;
    PFN_vkEnumeratePhysicalDeviceGroupsKHR enumerate_groups =
        (PFN_vkEnumeratePhysicalDeviceGroupsKHR)vkGetInstanceProcAddr(instance,
            "vkEnumeratePhysicalDeviceGroupsKHR");
    CHECK(enumerate_groups);
    VK(enumerate_groups(instance, &group_count, &singleton));
    CHECK(group_count == 1 && singleton.physicalDeviceCount == 1 &&
        singleton.physicalDevices[0] == physical && singleton.subsetAllocation == VK_FALSE);
    const VkDeviceGroupDeviceCreateInfo selected = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO,
        .physicalDeviceCount = 1, .pPhysicalDevices = &physical,
    };
    const char *group_extension = VK_KHR_DEVICE_GROUP_EXTENSION_NAME;
    uint32_t extension_count = 0;
    VK(vkEnumerateDeviceExtensionProperties(physical, NULL, &extension_count, NULL));
    VkExtensionProperties offered[128];
    CHECK(extension_count <= 128);
    VK(vkEnumerateDeviceExtensionProperties(physical, NULL, &extension_count, offered));
    int advertised = 0;
    for (uint32_t i = 0; i < extension_count; ++i)
        advertised |= strcmp(offered[i].extensionName, group_extension) == 0;
    CHECK(advertised);
    device_info.pNext = &selected;
    device_info.enabledExtensionCount = 1;
    device_info.ppEnabledExtensionNames = &group_extension;
    VkDevice device;
    VK(vkCreateDevice(physical, &device_info, NULL, &device));
    PFN_vkCreateComputePipelines create_compute = (PFN_vkCreateComputePipelines)
        vkGetDeviceProcAddr(device, "vkCreateComputePipelines");
    PFN_vkCmdDispatch dispatch = (PFN_vkCmdDispatch)vkGetDeviceProcAddr(device, "vkCmdDispatch");
    CHECK(expect_disabled ? !create_compute && !dispatch : create_compute && dispatch);
    if (expect_disabled) {
        vkDestroyDevice(device, NULL);
        vkDestroyInstance(instance, NULL);
        puts("COMPUTE_GATE=PASS");
        return 0;
    }
    PFN_vkCmdDispatchBase dispatch_base =
        (PFN_vkCmdDispatchBase)vkGetDeviceProcAddr(device, "vkCmdDispatchBaseKHR");
    CHECK(dispatch_base && vkGetInstanceProcAddr(instance, "vkCmdDispatchBaseKHR"));
    CHECK(!vkGetDeviceProcAddr(device, "vkCmdDispatchBase"));
    PFN_vkCmdSetDeviceMaskKHR set_mask =
        (PFN_vkCmdSetDeviceMaskKHR)vkGetDeviceProcAddr(device, "vkCmdSetDeviceMaskKHR");
    CHECK(set_mask && vkGetInstanceProcAddr(instance, "vkCmdSetDeviceMaskKHR"));
    CHECK(vkGetDeviceProcAddr(device, "vkGetDeviceGroupPeerMemoryFeaturesKHR") &&
        vkGetInstanceProcAddr(instance, "vkGetDeviceGroupPeerMemoryFeaturesKHR"));
    CHECK(vkGetInstanceProcAddr(instance, "vkCreateComputePipelines") &&
        vkGetInstanceProcAddr(instance, "vkCmdDispatch"));
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(VK_API_VERSION_MAJOR(properties.apiVersion) == 1 &&
        VK_API_VERSION_MINOR(properties.apiVersion) == 0);
    for (unsigned axis = 0; axis < 3; ++axis)
        CHECK(properties.limits.maxComputeWorkGroupCount[axis] >= 4);

    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo set_info = INIT(DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    VkDescriptorSetLayout set_layout;
    VK(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout));
    VkPipelineLayoutCreateInfo layout_info = INIT(PIPELINE_LAYOUT_CREATE_INFO);
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &layout_info, NULL, &layout));
    uint32_t words[4096];
    FILE *file = fopen("compute-tiled-grid.spv", "rb");
    CHECK(file);
    size_t bytes = fread(words, 1, sizeof(words), file);
    CHECK(!ferror(file) && feof(file) && bytes && bytes % 4 == 0);
    fclose(file);
    VkShaderModuleCreateInfo shader_info = INIT(SHADER_MODULE_CREATE_INFO);
    shader_info.pCode = words;
    shader_info.codeSize = bytes;
    VkShaderModule shader;
    VK(vkCreateShaderModule(device, &shader_info, NULL, &shader));
    VkComputePipelineCreateInfo pipeline_info = INIT(COMPUTE_PIPELINE_CREATE_INFO);
    pipeline_info.flags = VK_PIPELINE_CREATE_DISPATCH_BASE_BIT;
    pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = shader;
    pipeline_info.stage.pName = "writeResult";
    pipeline_info.layout = layout;
    pipeline_info.basePipelineIndex = -1;
    VkPipeline pipeline;
    VK(create_compute(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline));
    vkDestroyShaderModule(device, shader, NULL);

    VkBufferCreateInfo buffer_info = INIT(BUFFER_CREATE_INFO);
    buffer_info.size = 4096;
    buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBuffer buffer;
    VK(vkCreateBuffer(device, &buffer_info, NULL, &buffer));
    VkMemoryRequirements requirements;
    VkPhysicalDeviceMemoryProperties memory_properties;
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    VkMemoryAllocateInfo memory_info = INIT(MEMORY_ALLOCATE_INFO);
    const VkMemoryPropertyFlags coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (memory_info.memoryTypeIndex < memory_properties.memoryTypeCount &&
        (!(requirements.memoryTypeBits & (1u << memory_info.memoryTypeIndex)) ||
        (memory_properties.memoryTypes[memory_info.memoryTypeIndex].propertyFlags & coherent) != coherent))
        ++memory_info.memoryTypeIndex;
    CHECK(memory_info.memoryTypeIndex < memory_properties.memoryTypeCount);
    const VkDeviceSize bind_offset = requirements.alignment;
    const VkDeviceSize view_offset = 64;
    memory_info.allocationSize = bind_offset + requirements.size;
    const VkMemoryAllocateFlagsInfo allocation_mask = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO,
        .flags = VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT, .deviceMask = 1,
    };
    memory_info.pNext = &allocation_mask;
    VkDeviceMemory memory;
    VK(vkAllocateMemory(device, &memory_info, NULL, &memory));
    VK(vkBindBufferMemory(device, buffer, memory, bind_offset));
    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
    VkDescriptorPoolCreateInfo pool_info = INIT(DESCRIPTOR_POOL_CREATE_INFO);
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    VkDescriptorPool pool;
    VK(vkCreateDescriptorPool(device, &pool_info, NULL, &pool));
    VkDescriptorSetAllocateInfo set_allocate = INIT(DESCRIPTOR_SET_ALLOCATE_INFO);
    set_allocate.descriptorPool = pool;
    set_allocate.descriptorSetCount = 1;
    set_allocate.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(device, &set_allocate, &set));
    VkDescriptorBufferInfo view = {buffer, view_offset, 512};
    VkWriteDescriptorSet write = INIT(WRITE_DESCRIPTOR_SET);
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = &view;
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);

    VkCommandPoolCreateInfo command_pool_info = INIT(COMMAND_POOL_CREATE_INFO);
    command_pool_info.queueFamilyIndex = family;
    VkCommandPool command_pool;
    VK(vkCreateCommandPool(device, &command_pool_info, NULL, &command_pool));
    VkCommandBufferAllocateInfo command_allocate = INIT(COMMAND_BUFFER_ALLOCATE_INFO);
    command_allocate.commandPool = command_pool;
    command_allocate.commandBufferCount = 1;
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    CHECK(queue);
    const uint32_t scene_base[][3] = {{0,0,0}, {2,1,1}, {6,3,2}, {2,3,1}};
    const uint32_t scene_count[][3] = {{3,2,2}, {3,2,2}, {2,2,1}, {2,0,1}};
    for (size_t i = 0; i < sizeof(scene_base) / sizeof(scene_base[0]); ++i) {
        const uint32_t *groups = scene_count[i];
        const uint32_t *base = scene_base[i];
        void *mapping;
        VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
        memset(mapping, 0xa5, (size_t)memory_info.allocationSize);
        vkUnmapMemory(device, memory);
        VkCommandBuffer command;
        VK(vkAllocateCommandBuffers(device, &command_allocate, &command));
        VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
        const VkDeviceGroupCommandBufferBeginInfo begin_mask = {
            .sType = VK_STRUCTURE_TYPE_DEVICE_GROUP_COMMAND_BUFFER_BEGIN_INFO, .deviceMask = 1,
        };
        begin.pNext = &begin_mask;
        VK(vkBeginCommandBuffer(command, &begin));
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        set_mask(command, 1);
        dispatch_base(command, base[0], base[1], base[2], groups[0], groups[1], groups[2]);
        VkMemoryBarrier indirect = INIT(MEMORY_BARRIER);
        indirect.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        indirect.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &indirect, 0, NULL, 0, NULL);
        VkMemoryBarrier barrier = INIT(MEMORY_BARRIER);
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &barrier, 0, NULL, 0, NULL);
        VK(vkEndCommandBuffer(command));
        VkFenceCreateInfo fence_info = INIT(FENCE_CREATE_INFO);
        VkFence fence;
        VK(vkCreateFence(device, &fence_info, NULL, &fence));
        VkSubmitInfo submit = INIT(SUBMIT_INFO);
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        VkSemaphore semaphores[2];
        VkSemaphoreCreateInfo semaphore_info = INIT(SEMAPHORE_CREATE_INFO);
        VK(vkCreateSemaphore(device, &semaphore_info, NULL, &semaphores[0]));
        VK(vkCreateSemaphore(device, &semaphore_info, NULL, &semaphores[1]));
        VkSubmitInfo signal = INIT(SUBMIT_INFO);
        signal.signalSemaphoreCount = 2;
        signal.pSignalSemaphores = semaphores;
        const VkPipelineStageFlags wait_stages[] = {
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT
        };
        submit.waitSemaphoreCount = 2;
        submit.pWaitSemaphores = semaphores;
        submit.pWaitDstStageMask = wait_stages;
        const VkSubmitInfo batches[] = {signal, submit};
        VK(vkQueueSubmit(queue, 2, batches, fence));
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
        VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
        const VkDeviceSize store = bind_offset + view_offset;
        const uint8_t *data = mapping;
        const int writes = groups[0] && groups[1] && groups[2];
        const uint32_t first = base[0] + groups[0] * (base[1] + groups[1] * base[2]);
        const uint32_t words = groups[0] * groups[1] * groups[2];
        for (VkDeviceSize offset = 0; offset < memory_info.allocationSize; ++offset) {
            const VkDeviceSize i = offset;
            uint8_t expected = 0xa5;
            if (writes && i >= store + 4 * first && i < store + 4 * (first + words)) {
                const uint32_t index = (uint32_t)((i - store) / 4);
                expected = (uint8_t)(index >> ((i - store) % 4 * 8));
            }
            if (data[i] != expected) {
                fprintf(stderr, "Readback mismatch at %llu: got %u expected %u\n",
                    (unsigned long long)i, data[i], expected);
                return 1;
            }
        }
        printf("COMPUTE_READBACK=PASS base=%u,%u,%u groups=%u,%u,%u bytes=%llu writes=%d\n",
            base[0], base[1], base[2], groups[0], groups[1], groups[2],
            (unsigned long long)memory_info.allocationSize, writes);
        vkUnmapMemory(device, memory);
        vkDestroySemaphore(device, semaphores[1], NULL);
        vkDestroySemaphore(device, semaphores[0], NULL);
        vkDestroyFence(device, fence, NULL);
        vkFreeCommandBuffers(device, command_pool, 1, &command);
    }
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyDescriptorPool(device, pool, NULL);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
