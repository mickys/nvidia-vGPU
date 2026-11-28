// SPDX-License-Identifier: MIT
#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL line %d: %s\n", \
    __LINE__, #expr); goto done; } } while (0)

int main(void)
{
    const char *properties2 = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_0,
    };
    const VkInstanceCreateInfo instance_info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
        .enabledExtensionCount = 1, .ppEnabledExtensionNames = &properties2,
    };
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    VkDeviceMemory allocation = VK_NULL_HANDLE;
    int result = 1;
    CHECK(vkCreateInstance(&instance_info, NULL, &instance) == VK_SUCCESS);
    PFN_vkGetPhysicalDeviceProperties2KHR properties =
        (PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(instance,
            "vkGetPhysicalDeviceProperties2KHR");
    CHECK(properties);
    VkPhysicalDevice physicals[16], physical = VK_NULL_HANDLE;
    uint32_t count = 16;
    CHECK(vkEnumeratePhysicalDevices(instance, &count, physicals) == VK_SUCCESS);
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(physicals[i], &props);
        if (strstr(props.deviceName, "Open Source vGPU")) {
            physical = physicals[i];
            break;
        }
    }
    CHECK(physical);
    VkPhysicalDeviceMaintenance3Properties maintenance = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES,
    };
    VkPhysicalDeviceProperties2 props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &maintenance,
    };
    properties(physical, &props);
    CHECK(maintenance.maxPerSetDescriptors == 1024);
    CHECK(maintenance.maxMemoryAllocationSize == (UINT64_C(1) << 30));
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    CHECK(memory.memoryTypeCount > 0);
    CHECK(memory.memoryHeaps[memory.memoryTypes[0].heapIndex].size >= maintenance.maxMemoryAllocationSize);

    const char *extension = VK_KHR_MAINTENANCE3_EXTENSION_NAME;
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue, .enabledExtensionCount = 1,
        .ppEnabledExtensionNames = &extension,
    };
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device) == VK_SUCCESS);
    PFN_vkGetDescriptorSetLayoutSupportKHR supported =
        (PFN_vkGetDescriptorSetLayoutSupportKHR)vkGetDeviceProcAddr(device,
            "vkGetDescriptorSetLayoutSupportKHR");
    CHECK(supported);
    const VkDescriptorSetLayoutBinding bindings[] = {
        {.binding = 1, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER, .descriptorCount = 128,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT},
        {.binding = 4, .descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, .descriptorCount = 384,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT},
        {.binding = 7, .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, .descriptorCount = 512,
            .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT},
    };
    const VkDescriptorSetLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = (uint32_t)(sizeof(bindings) / sizeof(bindings[0])), .pBindings = bindings,
    };
    VkDescriptorSetLayoutSupport support = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT,
    };
    supported(device, &layout_info, &support);
    CHECK(support.supported == VK_TRUE);
    CHECK(vkCreateDescriptorSetLayout(device, &layout_info, NULL, &layout) == VK_SUCCESS);
    const VkMemoryAllocateInfo alloc_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = maintenance.maxMemoryAllocationSize,
    };
    CHECK(vkAllocateMemory(device, &alloc_info, NULL, &allocation) == VK_SUCCESS);
    printf("PASS maintenance3 maxPerSetDescriptors=%u maxMemoryAllocationSize=%" PRIu64 "\n",
        maintenance.maxPerSetDescriptors, (uint64_t)maintenance.maxMemoryAllocationSize);
    result = 0;
done:
    if (allocation) vkFreeMemory(device, allocation, NULL);
    if (layout) vkDestroyDescriptorSetLayout(device, layout, NULL);
    if (device) vkDestroyDevice(device, NULL);
    if (instance) vkDestroyInstance(instance, NULL);
    return result;
}
