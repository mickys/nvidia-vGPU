// SPDX-License-Identifier: MIT
#include <windows.h>
#include <vulkan/vulkan.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define VK(x) do { VkResult result = (x); if (result != VK_SUCCESS) { \
    fprintf(stderr, "%s returned %d\n", #x, result); } CHECK(result == VK_SUCCESS); } while (0)

static VkDeviceMemory allocate(VkDevice device, uint32_t type, VkDeviceSize bytes)
{
    const VkMemoryAllocateInfo info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = bytes,
        .memoryTypeIndex = type,
    };
    VkDeviceMemory memory;
    VK(vkAllocateMemory(device, &info, NULL, &memory));
    return memory;
}

static void boundary_pages(VkDevice device, VkDeviceMemory memory, VkDeviceSize bytes,
    VkDeviceSize page)
{
    CHECK(page && bytes / page >= 2 && bytes <= SIZE_MAX);
    const size_t last = (size_t)(bytes - page);
    void *mapping;
    VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
    volatile unsigned char *data = mapping;
    for (size_t i = 0; i < page; ++i) {
        data[i] = (unsigned char)(i * 7 + 3);
        data[last + i] = (unsigned char)(i * 11 + 19);
    }
    vkUnmapMemory(device, memory);
    VK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapping));
    data = mapping;
    for (size_t i = 0; i < page; ++i) {
        CHECK(data[i] == (unsigned char)(i * 7 + 3));
        CHECK(data[last + i] == (unsigned char)(i * 11 + 19));
    }
    vkUnmapMemory(device, memory);
    printf("BOUNDARY_PAGES checked=%" PRIu64 " first=0 last=%zu\n", 2 * page, last);
}

static VkDeviceSize round_up(VkDeviceSize bytes, VkDeviceSize page)
{
    CHECK(bytes <= UINT64_MAX - (page - 1));
    return ((bytes + page - 1) / page) * page;
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    SYSTEM_INFO system_info;
    GetSystemInfo(&system_info);
    const VkDeviceSize page = system_info.dwPageSize;
    CHECK(page == 4096);
    const char *extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = VK_API_VERSION_1_0};
    const VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app, .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = &extension};
    VkInstance instance;
    VK(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t count = 1;
    VkPhysicalDevice physical;
    VK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    const PFN_vkGetPhysicalDeviceProperties2KHR properties2 =
        (PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(instance,
            "vkGetPhysicalDeviceProperties2KHR");
    CHECK(properties2);
    VkPhysicalDeviceMaintenance3PropertiesKHR maintenance = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2KHR properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR, .pNext = &maintenance};
    VkExtensionProperties extensions[128];
    count = 128;
    VK(vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions));
    extension = VK_KHR_MAINTENANCE3_EXTENSION_NAME;
    uint32_t i = 0;
    for (; i < count; ++i) if (!strcmp(extensions[i].extensionName, extension)) break;
    CHECK(i < count);
    properties2(physical, &properties);
    CHECK(properties.properties.apiVersion == VK_API_VERSION_1_0 &&
        properties.properties.vendorID == 0x10de && properties.properties.deviceID == 0x26b1);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    const VkMemoryPropertyFlags required =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    for (; type < memory.memoryTypeCount; ++type)
        if ((memory.memoryTypes[type].propertyFlags & required) == required) break;
    CHECK(type < memory.memoryTypeCount && memory.memoryTypes[type].heapIndex < memory.memoryHeapCount);
    const VkDeviceSize heap = memory.memoryHeaps[memory.memoryTypes[type].heapIndex].size;
    const VkDeviceSize maximum = maintenance.maxMemoryAllocationSize;
    printf("ALLOCATION_PROFILE heap=%" PRIu64 " max=%" PRIu64 " page=%" PRIu64
        " allocationCount=%u\n", heap, maximum, page,
        properties.properties.limits.maxMemoryAllocationCount);
    if (heap < (UINT64_C(1) << 30)) {
        puts("ALLOCATION_BOUNDARY=BLOCKED_HEAP");
        vkDestroyInstance(instance, NULL);
        return 2;
    }
    CHECK(maximum >= (UINT64_C(1) << 30) && round_up(maximum, page) <= heap);
    CHECK(properties.properties.limits.maxMemoryAllocationCount >= 2);
    VkQueueFamilyProperties family;
    count = 1;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    CHECK(count == 1 && family.queueCount);
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &extension};
    VkDevice device;
    VK(vkCreateDevice(physical, &device_info, NULL, &device));

    VkDeviceMemory full = allocate(device, type, maximum);
    boundary_pages(device, full, maximum, page);
    vkFreeMemory(device, full, NULL);

    const VkDeviceSize large_bytes = maximum - page - 1;
    const VkDeviceSize rounded = round_up(large_bytes, page) + round_up(1, page);
    CHECK(rounded == round_up(maximum, page) && rounded <= heap);
    printf("ROUNDED_AGGREGATE requested=%" PRIu64 "+1 rounded=%" PRIu64 "\n", large_bytes, rounded);
    VkDeviceMemory large = allocate(device, type, large_bytes);
    VkDeviceMemory small = allocate(device, type, 1);
    void *mapping;
    VK(vkMapMemory(device, small, 0, 1, 0, &mapping));
    *(volatile unsigned char *)mapping = 0x6b;
    vkUnmapMemory(device, small);
    boundary_pages(device, large, large_bytes, page);
    VK(vkMapMemory(device, small, 0, 1, 0, &mapping));
    CHECK(*(volatile unsigned char *)mapping == 0x6b);
    vkUnmapMemory(device, small);
    vkFreeMemory(device, small, NULL);
    vkFreeMemory(device, large, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    puts("ALLOCATION_BOUNDARY=PASS");
    return 0;
}
