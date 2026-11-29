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
    const int exact = argc == 2 && !strcmp(argv[1], "--exact");
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1,
    };
    VkInstanceCreateInfo instance_info = INIT(INSTANCE_CREATE_INFO);
    instance_info.pApplicationInfo = &app;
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
    CHECK(expect_disabled ? family == count : family < count && families[family].queueCount >= 1);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = INIT(DEVICE_QUEUE_CREATE_INFO);
    queue_info.queueFamilyIndex = expect_disabled ? 0 : family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info = INIT(DEVICE_CREATE_INFO);
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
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
    CHECK(vkGetInstanceProcAddr(instance, "vkCreateComputePipelines") &&
        vkGetInstanceProcAddr(instance, "vkCmdDispatch"));
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.apiVersion == VK_API_VERSION_1_1);
    const uint32_t local_x = exact ? 64 : 32;
    const VkDeviceSize view_offset = 64;
    const VkDeviceSize view_bytes = exact ? 1032 : 512;
    CHECK(properties.limits.maxMemoryAllocationCount >= 1 &&
        properties.limits.maxBoundDescriptorSets >= 1 &&
        properties.limits.maxPerStageDescriptorStorageBuffers >= 1 &&
        properties.limits.maxDescriptorSetStorageBuffers >= 1 &&
        properties.limits.maxPerStageResources >= 1 &&
        properties.limits.maxStorageBufferRange >= view_bytes);
    CHECK(properties.limits.minStorageBufferOffsetAlignment &&
        view_offset % properties.limits.minStorageBufferOffsetAlignment == 0);
    CHECK(properties.limits.maxComputeWorkGroupSize[0] >= local_x &&
        properties.limits.maxComputeWorkGroupSize[1] >= 1 &&
        properties.limits.maxComputeWorkGroupSize[2] >= 1 &&
        properties.limits.maxComputeWorkGroupInvocations >= local_x);
    PFN_vkGetPhysicalDeviceProperties2 properties2 =
        (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(instance,
            "vkGetPhysicalDeviceProperties2");
    CHECK(properties2);
    VkPhysicalDeviceSubgroupProperties subgroup = INIT(PHYSICAL_DEVICE_SUBGROUP_PROPERTIES);
    VkPhysicalDeviceProperties2 chained_properties = INIT(PHYSICAL_DEVICE_PROPERTIES_2);
    chained_properties.pNext = &subgroup;
    properties2(physical, &chained_properties);
    CHECK(subgroup.subgroupSize == 32 && subgroup.supportedStages == VK_SHADER_STAGE_COMPUTE_BIT &&
        subgroup.supportedOperations == VK_SUBGROUP_FEATURE_BASIC_BIT &&
        subgroup.quadOperationsInAllStages == VK_FALSE);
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
    FILE *file = fopen(exact ? "subgroup-basic.spv" : "subgroup-exchange.spv", "rb");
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
    pipeline_info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    pipeline_info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline_info.stage.module = shader;
    pipeline_info.stage.pName = exact ? "subgroupBasic" : "main";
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
    CHECK(requirements.size >= buffer_info.size && bind_offset &&
        view_offset + view_bytes <= buffer_info.size);
    memory_info.allocationSize = bind_offset + requirements.size;
    const uint32_t heap = memory_properties.memoryTypes[memory_info.memoryTypeIndex].heapIndex;
    CHECK(heap < memory_properties.memoryHeapCount &&
        memory_properties.memoryHeaps[heap].size >= memory_info.allocationSize);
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
    VkDescriptorBufferInfo view = {buffer, view_offset, view_bytes};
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
    {
        void *mapping;
        VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
        memset(mapping, 0xa5, (size_t)memory_info.allocationSize);
        if (exact) memset((uint8_t *)mapping + bind_offset + view_offset + 1024, 0, 8);
        vkUnmapMemory(device, memory);
        VkCommandBuffer command;
        VK(vkAllocateCommandBuffers(device, &command_allocate, &command));
        VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
        VK(vkBeginCommandBuffer(command, &begin));
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        dispatch(command, 1, 1, 1);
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
        if (exact) {
            for (uint32_t invocation = 0; invocation < 64; ++invocation) {
                uint32_t actual[4];
                memcpy(actual, data + store + invocation * sizeof(actual), sizeof(actual));
                const uint32_t lane = invocation % 32;
                printf("SUBGROUP invocation=%u lane=%u size=%u elect=%u index=%u\n",
                    invocation, actual[0], actual[1], actual[2], actual[3]);
                CHECK(actual[0] == lane && actual[1] == 32 && actual[2] == (lane == 0) &&
                    actual[3] == invocation);
            }
            uint32_t counters[2];
            memcpy(counters, data + store + 1024, sizeof(counters));
            printf("SUBGROUP_ATOMICS=%u,%u\n", counters[0], counters[1]);
            CHECK(counters[0] == 32 && counters[1] == 32);
        }
        for (VkDeviceSize i = 0; i < memory_info.allocationSize; ++i) {
            if (exact && i >= store && i < store + 1032) continue;
            uint8_t expected = 0xa5;
            if (i >= store && i < store + 256) {
                const uint32_t index = (uint32_t)((i - store) / 4);
                const uint32_t value = index == 0 || index >= 32 ? 32 : 0;
                expected = (uint8_t)(value >> ((i - store) % 4 * 8));
            }
            if (data[i] != expected) {
                fprintf(stderr, "Readback mismatch at %llu: got %u expected %u\n",
                    (unsigned long long)i, data[i], expected);
                return 1;
            }
        }
        puts(exact ? "SUBGROUP_BASIC=PASS" :
            "PASS subgroup elect, IDs and scoped memory exchange with guarded readback");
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
