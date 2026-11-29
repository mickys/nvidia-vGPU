// SPDX-License-Identifier: MIT
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)
#define EXPECT(call, expected) do { const VkResult result = (call); \
    printf("%s = %d (expected %d)\n", #call, result, expected); \
    CHECK(result == (expected)); \
} while (0)
#define OK(call) EXPECT(call, VK_SUCCESS)

enum { copy_bytes = 256, command_count = 3, buffer_bytes = copy_bytes * command_count };

struct buffer {
    VkBuffer handle;
    VkDeviceMemory memory;
    unsigned char *mapped;
};

struct test_device {
    VkDevice device;
    VkQueue queue;
    struct buffer src, dst;
    VkCommandPool pool;
    VkCommandBuffer commands[command_count];
    VkFence fence;
};

static struct buffer make_buffer(VkPhysicalDevice physical, VkDevice device, VkBufferUsageFlags usage)
{
    struct buffer buffer = {0};
    OK(vkCreateBuffer(device, &(VkBufferCreateInfo){
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = buffer_bytes, .usage = usage, .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    }, NULL, &buffer.handle));
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, buffer.handle, &requirements);
    CHECK(requirements.size >= buffer_bytes && requirements.alignment && requirements.memoryTypeBits);
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    uint32_t type = 0;
    const VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (; type < props.memoryTypeCount; ++type)
        if ((requirements.memoryTypeBits & (1u << type)) &&
            (props.memoryTypes[type].propertyFlags & flags) == flags)
            break;
    CHECK(type < props.memoryTypeCount);
    CHECK(props.memoryTypes[type].heapIndex < props.memoryHeapCount);
    CHECK(props.memoryHeaps[props.memoryTypes[type].heapIndex].size >= requirements.size);
    OK(vkAllocateMemory(device, &(VkMemoryAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size, .memoryTypeIndex = type,
    }, NULL, &buffer.memory));
    OK(vkBindBufferMemory(device, buffer.handle, buffer.memory, 0));
    void *mapped = NULL;
    OK(vkMapMemory(device, buffer.memory, 0, buffer_bytes, 0, &mapped));
    CHECK(mapped);
    buffer.mapped = mapped;
    return buffer;
}

static struct test_device open_device(VkPhysicalDevice physical, uint32_t family)
{
    struct test_device test = {0};
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = family, .queueCount = 1, .pQueuePriorities = &priority,
    };
    OK(vkCreateDevice(physical, &(VkDeviceCreateInfo){
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
    }, NULL, &test.device));
    vkGetDeviceQueue(test.device, family, 0, &test.queue);
    CHECK(test.queue);
    test.src = make_buffer(physical, test.device, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    test.dst = make_buffer(physical, test.device, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    for (unsigned i = 0; i < buffer_bytes; ++i)
        test.src.mapped[i] = (unsigned char)(i ^ 0x69);
    memset(test.dst.mapped, 0x5a, buffer_bytes);

    OK(vkCreateFence(test.device, &(VkFenceCreateInfo){
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
    }, NULL, &test.fence));
    OK(vkCreateCommandPool(test.device, &(VkCommandPoolCreateInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .queueFamilyIndex = family,
    }, NULL, &test.pool));
    OK(vkAllocateCommandBuffers(test.device, &(VkCommandBufferAllocateInfo){
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = test.pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = command_count,
    }, test.commands));
    const VkMemoryBarrier visible = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
    };
    for (unsigned i = 0; i < command_count; ++i) {
        OK(vkBeginCommandBuffer(test.commands[i], &(VkCommandBufferBeginInfo){
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        }));
        vkCmdCopyBuffer(test.commands[i], test.src.handle, test.dst.handle, 1,
            &(VkBufferCopy){.srcOffset = i * copy_bytes,
                .dstOffset = i * copy_bytes, .size = copy_bytes});
        vkCmdPipelineBarrier(test.commands[i], VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &visible, 0, NULL, 0, NULL);
        OK(vkEndCommandBuffer(test.commands[i]));
    }
    return test;
}

static void close_device(struct test_device *test)
{
    vkDestroyCommandPool(test->device, test->pool, NULL);
    vkDestroyFence(test->device, test->fence, NULL);
    vkUnmapMemory(test->device, test->src.memory);
    vkUnmapMemory(test->device, test->dst.memory);
    vkDestroyBuffer(test->device, test->src.handle, NULL);
    vkDestroyBuffer(test->device, test->dst.handle, NULL);
    vkFreeMemory(test->device, test->src.memory, NULL);
    vkFreeMemory(test->device, test->dst.memory, NULL);
    vkDestroyDevice(test->device, NULL);
}

static VkResult submit(const struct test_device *test, unsigned command, VkFence fence)
{
    return vkQueueSubmit(test->queue, 1, &(VkSubmitInfo){
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1, .pCommandBuffers = &test->commands[command],
    }, fence);
}

static void check_completion(const struct test_device *test)
{
    OK(submit(test, 0, test->fence));
    OK(vkWaitForFences(test->device, 1, &test->fence, VK_TRUE, UINT64_C(5000000000)));
    CHECK(!memcmp(test->src.mapped, test->dst.mapped, copy_bytes));
    OK(vkQueueWaitIdle(test->queue));
    OK(vkDeviceWaitIdle(test->device));
}

int main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    VkInstance instance;
    OK(vkCreateInstance(&(VkInstanceCreateInfo){
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &(VkApplicationInfo){
            .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0,
        },
    }, NULL, &instance));
    uint32_t count = 1;
    VkPhysicalDevice physical;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    CHECK(properties.limits.maxMemoryAllocationCount >= 2);
    uint32_t families = 1;
    VkQueueFamilyProperties family;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &family);
    CHECK(families == 1 && family.queueCount && (family.queueFlags & VK_QUEUE_TRANSFER_BIT));

    struct test_device test = open_device(physical, 0);
    puts("WARMUP_BEGIN");
    check_completion(&test);
    puts("FAULT_BEGIN");
    EXPECT(submit(&test, 1, VK_NULL_HANDLE), VK_ERROR_DEVICE_LOST);
    puts("REFUSAL_BEGIN");
    for (unsigned i = 0; i < 2; ++i) {
        EXPECT(vkQueueWaitIdle(test.queue), VK_ERROR_DEVICE_LOST);
        EXPECT(vkDeviceWaitIdle(test.device), VK_ERROR_DEVICE_LOST);
    }
    // This is a separate executable primary, with no pending fence.
    EXPECT(submit(&test, 2, VK_NULL_HANDLE), VK_ERROR_DEVICE_LOST);
    EXPECT(vkQueueWaitIdle(test.queue), VK_ERROR_DEVICE_LOST);
    EXPECT(vkDeviceWaitIdle(test.device), VK_ERROR_DEVICE_LOST);
    puts("REFUSAL_END");
    close_device(&test);

    puts("RECOVERY_BEGIN");
    test = open_device(physical, 0);
    check_completion(&test);
    close_device(&test);
    vkDestroyInstance(instance, NULL);
    puts("IDLE_FAULT_NATIVE=PASS");
    return 0;
}
