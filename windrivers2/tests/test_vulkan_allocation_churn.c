// SPDX-License-Identifier: MIT
// Creates and destroys more kernel allocations than the 16-bit host handle
// space holds. Binding a buffer is what creates the WDDM allocation; each step
// binds a new one and releases it. One allocation stays alive throughout and
// keeps its contents.
//
// Usage: test_vulkan_allocation_churn [count]   (default 70000)
// Exit 0: every allocation succeeded. Exit 1: a call failed; the line names
// the step. Exit 2: setup failure.
#include <windows.h>
#include <vulkan/vulkan.h>
#include <stdio.h>
#include <stdlib.h>

#define NEED(x) do { VkResult need_result = (x); if (need_result != VK_SUCCESS) { \
    printf("SETUP_FAIL line=%d result=%d\n", __LINE__, need_result); return 2; } } while (0)

enum { BYTES = 4096 };

static VkDevice device;

static VkResult bound_buffer(VkBuffer *buffer, VkDeviceMemory *memory, const char **call)
{
    const VkBufferCreateInfo buffer_info = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = BYTES, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE};
    *buffer = VK_NULL_HANDLE;
    *memory = VK_NULL_HANDLE;
    *call = "vkCreateBuffer";
    VkResult result = vkCreateBuffer(device, &buffer_info, NULL, buffer);
    if (result != VK_SUCCESS) return result;
    VkMemoryRequirements needs;
    vkGetBufferMemoryRequirements(device, *buffer, &needs);
    const VkMemoryAllocateInfo memory_info = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = needs.size, .memoryTypeIndex = 0};
    *call = "vkAllocateMemory";
    result = vkAllocateMemory(device, &memory_info, NULL, memory);
    if (result != VK_SUCCESS) return result;
    *call = "vkBindBufferMemory";
    return vkBindBufferMemory(device, *buffer, *memory, 0);
}

static void release(VkBuffer buffer, VkDeviceMemory memory)
{
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, memory, NULL);
}

static int pattern(VkDeviceMemory memory, int write)
{
    void *mapping;
    if (vkMapMemory(device, memory, 0, BYTES, 0, &mapping) != VK_SUCCESS) return 0;
    unsigned char *bytes = mapping;
    int same = 1;
    for (unsigned i = 0; i < BYTES; ++i) {
        const unsigned char value = (unsigned char)(i * 13u + 5u);
        if (write) bytes[i] = value;
        else if (bytes[i] != value) same = 0;
    }
    vkUnmapMemory(device, memory);
    return same;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    const unsigned count = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 10) : 70000u;
    const VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .apiVersion = VK_API_VERSION_1_0};
    const VkInstanceCreateInfo instance_info = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app};
    VkInstance instance;
    NEED(vkCreateInstance(&instance_info, NULL, &instance));
    uint32_t devices = 1;
    VkPhysicalDevice physical;
    NEED(vkEnumeratePhysicalDevices(instance, &devices, &physical));
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    printf("device vendor=0x%x id=0x%x driver=%u name=%s\n", properties.vendorID,
        properties.deviceID, properties.driverVersion, properties.deviceName);
    if (properties.vendorID != 0x10de || properties.deviceID != 0x26b1) return 2;
    const float priority = 1;
    const VkDeviceQueueCreateInfo queue = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueCount = 1, .pQueuePriorities = &priority};
    const VkDeviceCreateInfo device_info = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue};
    NEED(vkCreateDevice(physical, &device_info, NULL, &device));

    VkBuffer kept_buffer, buffer;
    VkDeviceMemory kept_memory, memory;
    const char *call;
    NEED(bound_buffer(&kept_buffer, &kept_memory, &call));
    if (!pattern(kept_memory, 1)) return 2;

    const ULONGLONG start = GetTickCount64();
    for (unsigned i = 1; i <= count; ++i) {
        const VkResult result = bound_buffer(&buffer, &memory, &call);
        if (result != VK_SUCCESS) {
            printf("CHURN_FAIL step=%u call=%s result=%d seconds=%.1f\n", i, call, result,
                (GetTickCount64() - start) / 1000.0);
            return 1;
        }
        release(buffer, memory);
        if (i % 5000u == 0)
            printf("progress steps=%u seconds=%.1f\n", i, (GetTickCount64() - start) / 1000.0);
    }
    if (!pattern(kept_memory, 0)) {
        puts("CHURN_FAIL the long-lived allocation changed");
        return 1;
    }
    release(kept_buffer, kept_memory);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    printf("CHURN_PASS steps=%u seconds=%.1f\n", count, (GetTickCount64() - start) / 1000.0);
    return 0;
}
