// SPDX-License-Identifier: MIT
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif

#define INIT(type) {.sType = VK_STRUCTURE_TYPE_##type}
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "Failed: %s\n", #expr); return 1; } } while (0)
#define VK(expr) do { VkResult result = (expr); printf("%s = %d\n", #expr, result); if (result != VK_SUCCESS) return 1; } while (0)

static uint32_t max3(uint32_t a, uint32_t b, uint32_t c)
{
    const uint32_t m = a > b ? a : b;
    return m > c ? m : c;
}

int main(int argc, char **argv)
{
    const int timeline_mode = argc == 2 && !strcmp(argv[1], "--timeline");
    const int expect_disabled = argc == 2 && !strcmp(argv[1], "--disabled");
    unsigned worker = 0;
#ifdef _WIN32
    HANDLE ready[2] = {NULL, NULL}, submitted[2] = {NULL, NULL}, destroyed = NULL;
    if (argc == 2 && (!strcmp(argv[1], "--peer-a") || !strcmp(argv[1], "--peer-b"))) {
        worker = argv[1][7] == 'a' ? 1u : 2u;
        ready[0] = CreateEventW(NULL, TRUE, FALSE, L"Local\\osvgpu-F05-ready-a");
        ready[1] = CreateEventW(NULL, TRUE, FALSE, L"Local\\osvgpu-F05-ready-b");
        submitted[0] = CreateEventW(NULL, TRUE, FALSE, L"Local\\osvgpu-F05-submit-a");
        submitted[1] = CreateEventW(NULL, TRUE, FALSE, L"Local\\osvgpu-F05-submit-b");
        destroyed = CreateEventW(NULL, TRUE, FALSE, L"Local\\osvgpu-F05-destroyed");
        CHECK(ready[0] && ready[1] && submitted[0] && submitted[1] && destroyed);
        printf("PEER=%u PID=%lu\n", worker, (unsigned long)GetCurrentProcessId());
    }
#endif
    VkInstanceCreateInfo instance_info = INIT(INSTANCE_CREATE_INFO);
    const char *properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    if (timeline_mode) {
        instance_info.enabledExtensionCount = 1;
        instance_info.ppEnabledExtensionNames = &properties2;
    }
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
    const char *timeline_extension = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline_feature = INIT(PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES);
    timeline_feature.timelineSemaphore = VK_TRUE;
    if (timeline_mode) {
        device_info.pNext = &timeline_feature;
        device_info.enabledExtensionCount = 1;
        device_info.ppEnabledExtensionNames = &timeline_extension;
    }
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
    CHECK(properties.limits.maxComputeWorkGroupInvocations == 1);
    for (unsigned axis = 0; axis < 3; ++axis)
        CHECK(properties.limits.maxComputeWorkGroupCount[axis] == 65535 &&
            properties.limits.maxComputeWorkGroupSize[axis] == 1);

    const VkPhysicalDeviceLimits *limits = &properties.limits;
    const VkDeviceSize copy_alignment = families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT ? 4 : 1;
    CHECK(limits->optimalBufferCopyOffsetAlignment == copy_alignment &&
        limits->optimalBufferCopyRowPitchAlignment == copy_alignment);
    CHECK(limits->maxBoundDescriptorSets == 1 &&
        /* One storage buffer, or the four-buffer compute bank (VULKAN_COMPUTE_STORAGE). */
        (limits->maxPerStageDescriptorStorageBuffers == 1 ||
            limits->maxPerStageDescriptorStorageBuffers == 4) &&
        limits->maxDescriptorSetStorageBuffers == limits->maxPerStageDescriptorStorageBuffers &&
        /* With sampled images: every per-stage limit and the color attachment. */
        /* Without them, at least the storage images of the compute stage (16 with the
         * storage-image switch, else 0). */
        limits->maxPerStageResources == (limits->maxPerStageDescriptorSampledImages ?
            limits->maxPerStageDescriptorUniformBuffers +
            limits->maxPerStageDescriptorStorageBuffers +
            limits->maxPerStageDescriptorSampledImages + limits->maxColorAttachments :
            max3(limits->maxPerStageDescriptorStorageImages, limits->maxPerStageDescriptorStorageBuffers,
                limits->maxUniformBufferRange ? 2u : 1u)) && limits->maxStorageBufferRange >= 16 &&
        limits->minStorageBufferOffsetAlignment == 4);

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
    FILE *file = fopen("compute.spv", "rb");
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
    const VkDeviceSize view_offset = 64 + 16 * worker;
    memory_info.allocationSize = bind_offset + requirements.size;
    VkDeviceMemory memory;
    /* Live VkDeviceMemory objects of this device: each allocation must stay
     * below the reported maxMemoryAllocationCount (the peer scenes run one
     * device per process, each holding this one allocation). */
    uint32_t live_allocations = 0;
    CHECK(live_allocations < properties.limits.maxMemoryAllocationCount);
    VK(vkAllocateMemory(device, &memory_info, NULL, &memory));
    ++live_allocations;
    printf("ALLOCATIONS live=%u max=%u\n", live_allocations,
        properties.limits.maxMemoryAllocationCount);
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
    VkDescriptorBufferInfo view = {buffer, view_offset, 16};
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
    const uint32_t scenes[][3] = {
        {1, 1, 1}, {65534, 1, 1}, {65535, 1, 1}, {1, 65535, 1}, {1, 1, 65535},
        /* Every axis at its limit at once is about 2.8e14 invocations and
         * cannot finish; each limit is covered alone above. */
        {64, 64, 64}, {65535, 0, 65535},
    };
    const size_t scene_count = timeline_mode ? 1 : worker ? worker : sizeof(scenes) / sizeof(scenes[0]);
    const uint8_t guard = (uint8_t)(0xa5 + worker);
    for (size_t i = 0; i < scene_count; ++i) {
        const uint32_t *groups = scenes[worker ? 0 : i];
#ifdef _WIN32
        if (worker == 2 && i == 1) {
            CHECK(WaitForSingleObject(destroyed, 30000) == WAIT_OBJECT_0);
            puts("PEER_TEARDOWN_OBSERVED=1");
        }
#endif
        void *mapping;
        VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
        memset(mapping, guard, (size_t)memory_info.allocationSize);
        vkUnmapMemory(device, memory);
        VkCommandBuffer command;
        VK(vkAllocateCommandBuffers(device, &command_allocate, &command));
        VkCommandBufferBeginInfo begin = INIT(COMMAND_BUFFER_BEGIN_INFO);
        VK(vkBeginCommandBuffer(command, &begin));
        vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, NULL);
        dispatch(command, groups[0], groups[1], groups[2]);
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
        VkSemaphore gate = VK_NULL_HANDLE;
        if (timeline_mode) {
            VkSemaphoreTypeCreateInfo type = INIT(SEMAPHORE_TYPE_CREATE_INFO);
            type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
            VkSemaphoreCreateInfo gate_info = INIT(SEMAPHORE_CREATE_INFO);
            gate_info.pNext = &type;
            VK(vkCreateSemaphore(device, &gate_info, NULL, &gate));
            VkSemaphore waits[] = {semaphores[0], semaphores[1], gate};
            const VkPipelineStageFlags stages[] = {
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT
            };
            uint64_t values[] = {0, 0, 5};
            VkTimelineSemaphoreSubmitInfo timeline = INIT(TIMELINE_SEMAPHORE_SUBMIT_INFO);
            timeline.waitSemaphoreValueCount = 3;
            timeline.pWaitSemaphoreValues = values;
            submit.pNext = &timeline;
            submit.waitSemaphoreCount = 3;
            submit.pWaitSemaphores = waits;
            submit.pWaitDstStageMask = stages;
            const VkSubmitInfo batches[] = {signal, submit};
            VK(vkQueueSubmit(queue, 2, batches, fence));
            CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
            values[2] = UINT64_MAX;
            PFN_vkSignalSemaphoreKHR signal_host =
                (PFN_vkSignalSemaphoreKHR)vkGetDeviceProcAddr(device, "vkSignalSemaphoreKHR");
            CHECK(signal_host);
            VkSemaphoreSignalInfo release = INIT(SEMAPHORE_SIGNAL_INFO);
            release.semaphore = gate;
            release.value = 5;
            VK(signal_host(device, &release));
        } else {
        const VkSubmitInfo batches[] = {signal, submit};
#ifdef _WIN32
        if (worker && !i) {
            CHECK(SetEvent(ready[worker - 1]));
            CHECK(WaitForSingleObject(ready[2 - worker], 30000) == WAIT_OBJECT_0);
        }
#endif
        VK(vkQueueSubmit(queue, 2, batches, fence));
#ifdef _WIN32
        if (worker && !i) {
            CHECK(SetEvent(submitted[worker - 1]));
            CHECK(WaitForSingleObject(submitted[2 - worker], 30000) == WAIT_OBJECT_0);
            puts("PEER_SUBMITTED=1");
        }
#endif
        }
        VK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(5000000000)));
        VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
        const VkDeviceSize store = bind_offset + view_offset + 12;
        const uint8_t *data = mapping;
        const int writes = groups[0] && groups[1] && groups[2];
        for (VkDeviceSize i = 0; i < memory_info.allocationSize; ++i) {
            const uint8_t expected = writes && i >= store && i - store < 4
                ? (i == store ? 60 : 0) : guard;
            if (data[i] != expected) {
                fprintf(stderr, "Readback mismatch at %llu: got %u expected %u\n",
                    (unsigned long long)i, data[i], expected);
                return 1;
            }
        }
        printf("COMPUTE_READBACK=PASS groups=%u,%u,%u bytes=%llu writes=%d\n",
            groups[0], groups[1], groups[2], (unsigned long long)memory_info.allocationSize, writes);
        vkUnmapMemory(device, memory);
        if (gate) vkDestroySemaphore(device, gate, NULL);
        vkDestroySemaphore(device, semaphores[1], NULL);
        vkDestroySemaphore(device, semaphores[0], NULL);
        vkDestroyFence(device, fence, NULL);
        vkFreeCommandBuffers(device, command_pool, 1, &command);
    }
    vkDestroyCommandPool(device, command_pool, NULL);
    vkDestroyDescriptorPool(device, pool, NULL);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
    --live_allocations;
    vkDestroyPipeline(device, pipeline, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyDescriptorSetLayout(device, set_layout, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    if (timeline_mode) puts("PASS timeline deferred descriptor-backed compute");
#ifdef _WIN32
    if (worker) {
        if (worker == 1)
            CHECK(SetEvent(destroyed));
        CloseHandle(destroyed);
        for (unsigned i = 0; i < 2; ++i) {
            CloseHandle(submitted[i]);
            CloseHandle(ready[i]);
        }
        printf("PEER_PASS=%u\n", worker);
    }
#endif
    return 0;
}
