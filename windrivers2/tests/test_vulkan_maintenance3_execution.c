// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define VK(x) do { VkResult result = (x); if (result != VK_SUCCESS) { \
    fprintf(stderr, "%s returned %d\n", #x, result); } CHECK(result == VK_SUCCESS); } while (0)

static int has_device_extension(VkPhysicalDevice physical, const char *name)
{
    VkExtensionProperties extensions[128];
    uint32_t count = 128;
    VK(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions));
    for (uint32_t i = 0; i < count; ++i)
        if (!strcmp(extensions[i].extensionName, name)) return 1;
    return 0;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const char *properties = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = VK_API_VERSION_1_0};
    const VkInstanceCreateInfo ii = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = 1, .ppEnabledExtensionNames = &properties};
    VkInstance instance;
    VK(vkCreateInstance(&ii, NULL, &instance));
    uint32_t count = 1;
    VkPhysicalDevice physical;
    VK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    const char *extension = VK_KHR_MAINTENANCE3_EXTENSION_NAME;
    CHECK(has_device_extension(physical, extension));
    const PFN_vkGetPhysicalDeviceProperties2KHR query = (PFN_vkGetPhysicalDeviceProperties2KHR)
        vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR");
    CHECK(query);
    VkPhysicalDeviceMaintenance3PropertiesKHR maintenance = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &maintenance};
    query(physical, &props);
    CHECK(props.properties.apiVersion == VK_API_VERSION_1_0 &&
        props.properties.vendorID == 0x10de && props.properties.deviceID == 0x26b1);
    const VkPhysicalDeviceLimits *limits = &props.properties.limits;
    VkQueueFamilyProperties family;
    count = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    CHECK(count == 1 && family.queueCount && (family.queueFlags & VK_QUEUE_COMPUTE_BIT) &&
        (family.queueFlags & VK_QUEUE_GRAPHICS_BIT));
    printf("MAINTENANCE3 reportedDescriptors=%u perStageResources=%u queueFlags=0x%x\n",
        maintenance.maxPerSetDescriptors, limits->maxPerStageResources, family.queueFlags);
    printf("DESCRIPTOR_SET samplers=%u uniform=%u storage=%u sampled=%u storageImages=%u inputAttachments=%u\n",
        limits->maxDescriptorSetSamplers, limits->maxDescriptorSetUniformBuffers,
        limits->maxDescriptorSetStorageBuffers, limits->maxDescriptorSetSampledImages,
        limits->maxDescriptorSetStorageImages, limits->maxDescriptorSetInputAttachments);
    printf("DESCRIPTOR_STAGE samplers=%u uniform=%u storage=%u sampled=%u storageImages=%u inputAttachments=%u\n",
        limits->maxPerStageDescriptorSamplers, limits->maxPerStageDescriptorUniformBuffers,
        limits->maxPerStageDescriptorStorageBuffers, limits->maxPerStageDescriptorSampledImages,
        limits->maxPerStageDescriptorStorageImages, limits->maxPerStageDescriptorInputAttachments);

    const float priority = 1;
    const VkDeviceQueueCreateInfo qi = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo di = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = &extension};
    VkDevice device;
    VK(vkCreateDevice(physical, &di, NULL, &device));
    const PFN_vkGetDescriptorSetLayoutSupportKHR support_query =
        (PFN_vkGetDescriptorSetLayoutSupportKHR)vkGetDeviceProcAddr(device,
            "vkGetDescriptorSetLayoutSupportKHR");
    CHECK(support_query);
    enum { half = 512 };
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_SAMPLER, half, VK_SHADER_STAGE_FRAGMENT_BIT, NULL},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, half, VK_SHADER_STAGE_COMPUTE_BIT, NULL},
    };
    const VkDescriptorSetLayoutCreateInfo li = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 2, .pBindings = bindings};
    VkDescriptorSetLayoutSupport support = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
    support_query(device, &li, &support);
    CHECK(support.supported);
    VkDescriptorSetLayout layout;
    VK(vkCreateDescriptorSetLayout(device, &li, NULL, &layout));
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_SAMPLER, half}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, half}};
    const VkDescriptorPoolCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1, .poolSizeCount = 2, .pPoolSizes = sizes};
    VkDescriptorPool pool;
    VK(vkCreateDescriptorPool(device, &pi, NULL, &pool));
    const VkDescriptorSetAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = &layout};
    VkDescriptorSet set;
    VK(vkAllocateDescriptorSets(device, &ai, &set));
    CHECK(limits->maxSamplerAllocationCount >= 1 && limits->maxMemoryAllocationCount >= 1 &&
        limits->maxStorageBufferRange >= 16 && limits->minStorageBufferOffsetAlignment);
    const VkSamplerCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler sampler;
    VK(vkCreateSampler(device, &si, NULL, &sampler));
    const VkBufferCreateInfo bi = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = 16, .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT};
    VkBuffer buffer;
    VK(vkCreateBuffer(device, &bi, NULL, &buffer));
    VkMemoryRequirements requirements;
    VkPhysicalDeviceMemoryProperties memory_props;
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_props);
    CHECK(requirements.size >= bi.size && requirements.alignment);
    uint32_t type = 0;
    for (; type < memory_props.memoryTypeCount; ++type)
        if (requirements.memoryTypeBits & (1u << type)) break;
    CHECK(type < memory_props.memoryTypeCount);
    uint32_t heap = memory_props.memoryTypes[type].heapIndex;
    CHECK(heap < memory_props.memoryHeapCount && requirements.size <= memory_props.memoryHeaps[heap].size);
    const VkMemoryAllocateInfo mi = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = type};
    VkDeviceMemory memory;
    VK(vkAllocateMemory(device, &mi, NULL, &memory));
    VK(vkBindBufferMemory(device, buffer, memory, 0));
    VkDescriptorImageInfo samplers[half] = {0};
    VkDescriptorBufferInfo buffers[half];
    for (unsigned i = 0; i < half; ++i) {
        samplers[i].sampler = sampler;
        buffers[i] = (VkDescriptorBufferInfo){buffer, 0, bi.size};
    }
    const VkWriteDescriptorSet writes[] = {
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 0,
            .descriptorCount = half, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER,
            .pImageInfo = samplers},
        {.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = set, .dstBinding = 1,
            .descriptorCount = half, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
            .pBufferInfo = buffers},
    };
    vkUpdateDescriptorSets(device, 2, writes, 0, NULL);
    puts("DESCRIPTOR_HOST supported=1 created=1 allocated=1 updateCalls=2");
    const uint64_t total_bound = (uint64_t)limits->maxDescriptorSetSamplers +
        limits->maxDescriptorSetUniformBuffers + limits->maxDescriptorSetStorageBuffers +
        limits->maxDescriptorSetSampledImages + limits->maxDescriptorSetStorageImages +
        limits->maxDescriptorSetInputAttachments;
    printf("DESCRIPTOR_EXECUTION upperBound=%llu requested=1024\n", (unsigned long long)total_bound);
    CHECK(total_bound < 1024);
    puts("DESCRIPTOR_EXECUTION=BLOCKED_PER_TYPE_LIMITS");

    vkDestroyDescriptorPool(device, pool, NULL);
    vkDestroyDescriptorSetLayout(device, layout, NULL);
    vkDestroySampler(device, sampler, NULL);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    return 0;
}
