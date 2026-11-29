// SPDX-License-Identifier: MIT
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define INIT(type) {.sType = VK_STRUCTURE_TYPE_##type}
#define CHECK(test) do { if (!(test)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #test); return 1; } } while (0)
#define VK(call) do { const VkResult result = (call); if (result != VK_SUCCESS) { \
    fprintf(stderr, "FAIL line %d: %s returned %d\n", __LINE__, #call, result); return 1; } } while (0)

int main(void)
{
    enum { count = 4, buffer_size = 256, range = 16, access_offset = 12 };
    VkInstanceCreateInfo instance_info = INIT(INSTANCE_CREATE_INFO);
    VkInstance instance;
    VK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t one = 1;
    VkPhysicalDevice physical;
    VK(vkEnumeratePhysicalDevices(instance, &one, &physical));
    CHECK(one == 1);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    VkQueueFamilyProperties family;
    one = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &one, &family);
    CHECK(one == 1 && family.queueCount && (family.queueFlags & VK_QUEUE_COMPUTE_BIT));
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    const VkPhysicalDeviceLimits *limits = &properties.limits;
    CHECK(limits->maxPerStageDescriptorStorageBuffers >= count &&
        limits->maxDescriptorSetStorageBuffers >= count && limits->maxPerStageResources >= count &&
        limits->maxBoundDescriptorSets && limits->maxMemoryAllocationCount >= count &&
        limits->maxStorageBufferRange >= range && limits->minStorageBufferOffsetAlignment &&
        limits->maxComputeWorkGroupInvocations);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(limits->maxComputeWorkGroupCount[i] && limits->maxComputeWorkGroupSize[i]);
    printf("STORAGE_PROFILE api=%u.%u perStage=%u perSet=%u\n",
        VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion),
        limits->maxPerStageDescriptorStorageBuffers, limits->maxDescriptorSetStorageBuffers);

    float priority = 1;
    VkDeviceQueueCreateInfo queue_info = INIT(DEVICE_QUEUE_CREATE_INFO);
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info = INIT(DEVICE_CREATE_INFO);
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkDevice device;
    VK(vkCreateDevice(physical, &device_info, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);

    VkDescriptorSetLayoutBinding bindings[count] = {0};
    for (uint32_t i = 0; i < count; ++i)
        bindings[i] = (VkDescriptorSetLayoutBinding){i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
            VK_SHADER_STAGE_COMPUTE_BIT, NULL};
    VkDescriptorSetLayoutCreateInfo set_info = INIT(DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
    set_info.bindingCount = count;
    set_info.pBindings = bindings;
    VkDescriptorSetLayout set_layout;
    VK(vkCreateDescriptorSetLayout(device, &set_info, NULL, &set_layout));
    VkPipelineLayoutCreateInfo layout_info = INIT(PIPELINE_LAYOUT_CREATE_INFO);
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    VkPipelineLayout layout;
    VK(vkCreatePipelineLayout(device, &layout_info, NULL, &layout));
    uint32_t words[1024];
    FILE *shader = fopen("compute-storage-bank.spv", "rb");
    CHECK(shader);
    size_t dwords = fread(words, sizeof(words[0]), 1024, shader);
    CHECK(dwords >= 5 && feof(shader) && !ferror(shader));
    fclose(shader);
    VkShaderModuleCreateInfo module_info = INIT(SHADER_MODULE_CREATE_INFO);
    module_info.codeSize = dwords * sizeof(words[0]);
    module_info.pCode = words;
    VkShaderModule module;
    VK(vkCreateShaderModule(device, &module_info, NULL, &module));
    VkComputePipelineCreateInfo pipeline_info = INIT(COMPUTE_PIPELINE_CREATE_INFO);
    pipeline_info.stage = (VkPipelineShaderStageCreateInfo)INIT(PIPELINE_SHADER_STAGE_CREATE_INFO);
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = module;
    pipeline_info.stage.pName = "main";
    pipeline_info.layout = layout;
    pipeline_info.basePipelineIndex = -1;
    VkPipeline pipeline;
    VK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline_info, NULL, &pipeline));

    VkDescriptorPoolSize pool_size = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, count};
    VkDescriptorPoolCreateInfo pool_info = INIT(DESCRIPTOR_POOL_CREATE_INFO);
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    VkDescriptorPool pool;
    VK(vkCreateDescriptorPool(device, &pool_info, NULL, &pool));
    VkDescriptorSetAllocateInfo set_alloc = INIT(DESCRIPTOR_SET_ALLOCATE_INFO);
    set_alloc.descriptorPool = pool;
    set_alloc.descriptorSetCount = 1;
    set_alloc.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(device, &set_alloc, &set));
    VkPhysicalDeviceMemoryProperties memory_properties;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    VkDeviceSize remaining[VK_MAX_MEMORY_HEAPS] = {0};
    for (uint32_t i = 0; i < memory_properties.memoryHeapCount; ++i)
        remaining[i] = memory_properties.memoryHeaps[i].size;
    VkBuffer buffers[count];
    VkDeviceMemory memory[count];
    VkDeviceSize sizes[count], offsets[count];
    VkDescriptorBufferInfo views[count];
    VkWriteDescriptorSet writes[count];
    const uint32_t values[count] = {13, 7, 3, 60};
    for (uint32_t i = 0; i < count; ++i) {
        VkBufferCreateInfo buffer_info = INIT(BUFFER_CREATE_INFO);
        buffer_info.size = buffer_size;
        buffer_info.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        VK(vkCreateBuffer(device, &buffer_info, NULL, &buffers[i]));
        VkMemoryRequirements requirements;
        vkGetBufferMemoryRequirements(device, buffers[i], &requirements);
        const VkDeviceSize offset = (i + 1) * limits->minStorageBufferOffsetAlignment;
        CHECK(offset + range <= buffer_size && requirements.size >= buffer_size);
        uint32_t type = 0;
        const VkMemoryPropertyFlags coherent = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (; type < memory_properties.memoryTypeCount; ++type)
            if ((requirements.memoryTypeBits & (1u << type)) &&
                (memory_properties.memoryTypes[type].propertyFlags & coherent) == coherent) break;
        CHECK(type < memory_properties.memoryTypeCount);
        const uint32_t heap = memory_properties.memoryTypes[type].heapIndex;
        CHECK(heap < memory_properties.memoryHeapCount && requirements.size <= remaining[heap]);
        remaining[heap] -= requirements.size;
        VkMemoryAllocateInfo allocation = INIT(MEMORY_ALLOCATE_INFO);
        allocation.allocationSize = requirements.size;
        allocation.memoryTypeIndex = type;
        VK(vkAllocateMemory(device, &allocation, NULL, &memory[i]));
        VK(vkBindBufferMemory(device, buffers[i], memory[i], 0));
        sizes[i] = requirements.size;
        offsets[i] = offset + access_offset;
        void *mapped;
        VK(vkMapMemory(device, memory[i], 0, VK_WHOLE_SIZE, 0, &mapped));
        memset(mapped, 0xa5, (size_t)sizes[i]);
        if (i < count - 1) memcpy((uint8_t *)mapped + offsets[i], &values[i], sizeof(values[i]));
        vkUnmapMemory(device, memory[i]);
        views[i] = (VkDescriptorBufferInfo){buffers[i], offset, range};
        writes[i] = (VkWriteDescriptorSet)INIT(WRITE_DESCRIPTOR_SET);
        writes[i].dstSet = set;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &views[i];
    }
    vkUpdateDescriptorSets(device, count, writes, 0, NULL);
    VkCommandPoolCreateInfo command_pool_info = INIT(COMMAND_POOL_CREATE_INFO);
    VkCommandPool command_pool;
    VK(vkCreateCommandPool(device, &command_pool_info, NULL, &command_pool));
    VkCommandBufferAllocateInfo command_alloc = INIT(COMMAND_BUFFER_ALLOCATE_INFO);
    command_alloc.commandPool = command_pool;
    command_alloc.commandBufferCount = 1;
    VkCommandBuffer command;
    VK(vkAllocateCommandBuffers(device, &command_alloc, &command));
    VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
    VK(vkBeginCommandBuffer(command, &begin));
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
    vkCmdDispatch(command, 1, 1, 1);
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
    VK(vkQueueSubmit(queue, 1, &submit, fence));
    VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
    for (uint32_t i = 0; i < count; ++i) {
        void *mapped;
        VK(vkMapMemory(device, memory[i], 0, VK_WHOLE_SIZE, 0, &mapped));
        const uint8_t *bytes = mapped;
        const uint8_t *value = (const uint8_t *)&values[i];
        for (VkDeviceSize j = 0; j < sizes[i]; ++j) {
            const uint8_t expected = j >= offsets[i] && j - offsets[i] < 4 ?
                value[j - offsets[i]] : 0xa5;
            CHECK(bytes[j] == expected);
        }
        vkUnmapMemory(device, memory[i]);
    }
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyDescriptorPool(device, pool, NULL);
    for (uint32_t i = 0; i < count; ++i) {
        vkDestroyBuffer(device, buffers[i], NULL);
        vkFreeMemory(device, memory[i], NULL);
    }
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyShaderModule(device, module, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    puts("PASS compute-storage-bank bindings=4 result=60 sentinel=pass");
    return 0;
}
