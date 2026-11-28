// SPDX-License-Identifier: MIT
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line %d: %s\n", \
    __LINE__, #expr); goto done; } } while (0)

int main(void)
{
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_1,
    };
    const VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
    };
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void *mapped = NULL;
    int result = 1;

    CHECK(vkCreateInstance(&instance_info, NULL, &instance) == VK_SUCCESS);
    VkPhysicalDevice physicals[16], physical = VK_NULL_HANDLE;
    uint32_t count = 16;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, physicals) == VK_SUCCESS);
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(physicals[i], &properties);
        if (strstr(properties.deviceName, "Open Source vGPU") &&
            properties.apiVersion == VK_API_VERSION_1_1) {
            physical = physicals[i];
            break;
        }
    }
    CHECK(physical);
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    const char *maintenance1 = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &maintenance1,
    };
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device) == VK_SUCCESS);
    CHECK(vkGetInstanceProcAddr(instance, "vkGetDeviceGroupPeerMemoryFeatures"));
    CHECK(vkGetDeviceProcAddr(device, "vkGetDeviceGroupPeerMemoryFeatures"));
    PFN_vkCmdSetDeviceMask mask =
        (PFN_vkCmdSetDeviceMask)vkGetDeviceProcAddr(device, "vkCmdSetDeviceMask");
    CHECK(mask && vkGetInstanceProcAddr(instance, "vkCmdSetDeviceMask"));
    puts("PEER_MEMORY_DISPATCH=AVAILABLE; singleton group has no valid peer indices");

    const VkBufferCreateInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4096,
        .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    CHECK(vkCreateBuffer(device, &buffer_info, NULL, &buffer) == VK_SUCCESS);
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    CHECK(requirements.memoryTypeBits & 1);
    const VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = requirements.size,
    };
    CHECK(vkAllocateMemory(device, &alloc, NULL, &memory) == VK_SUCCESS);
    CHECK(vkBindBufferMemory(device, buffer, memory, 0) == VK_SUCCESS);
    CHECK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    memset(mapped, 0x5a, (size_t)requirements.size);

    const VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
    };
    CHECK(vkCreateCommandPool(device, &pool_info, NULL, &pool) == VK_SUCCESS);
    const VkCommandBufferAllocateInfo command_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1,
    };
    VkCommandBuffer command;
    CHECK(vkAllocateCommandBuffers(device, &command_info, &command) == VK_SUCCESS);
    const VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
    vkCmdFillBuffer(command, buffer, 16, 64, UINT32_C(0xaabbccdd));
    mask(command, 1);
    vkCmdFillBuffer(command, buffer, 112, 48, UINT32_C(0x11223344));
    const VkMemoryBarrier visibility = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &visibility, 0, NULL, 0, NULL);
    CHECK(vkEndCommandBuffer(command) == VK_SUCCESS);

    VkQueue queue;
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1,
        .pCommandBuffers = &command,
    };
    const VkFenceCreateInfo fence_info = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(device, &fence_info, NULL, &fence) == VK_SUCCESS);
    CHECK(vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    static const uint8_t before[] = {0xdd, 0xcc, 0xbb, 0xaa};
    static const uint8_t after[] = {0x44, 0x33, 0x22, 0x11};
    const uint8_t *bytes = mapped;
    for (unsigned i = 0; i < 4096; ++i) {
        uint8_t expected = 0x5a;
        if (i >= 16 && i < 80) expected = before[i % 4];
        if (i >= 112 && i < 160) expected = after[i % 4];
        CHECK(bytes[i] == expected);
    }
    puts("PASS guarded fills before and after singleton device mask");
    result = 0;
done:
    if (fence) vkDestroyFence(device, fence, NULL);
    if (mapped) vkUnmapMemory(device, memory);
    if (pool) vkDestroyCommandPool(device, pool, NULL);
    if (buffer) vkDestroyBuffer(device, buffer, NULL);
    if (memory) vkFreeMemory(device, memory, NULL);
    if (device) vkDestroyDevice(device, NULL);
    if (instance) vkDestroyInstance(instance, NULL);
    return result;
}
