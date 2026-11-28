// SPDX-License-Identifier: MIT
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
    const VkInstanceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app,
    };
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    int result = 1;
    CHECK(vkCreateInstance(&info, NULL, &instance) == VK_SUCCESS);
    PFN_vkGetPhysicalDeviceFeatures2 features2 =
        (PFN_vkGetPhysicalDeviceFeatures2)vkGetInstanceProcAddr(instance,
            "vkGetPhysicalDeviceFeatures2");
    PFN_vkGetPhysicalDeviceProperties2 properties2 =
        (PFN_vkGetPhysicalDeviceProperties2)vkGetInstanceProcAddr(instance,
            "vkGetPhysicalDeviceProperties2");
    CHECK(features2 && properties2);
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

    VkExtensionProperties extensions[128];
    uint32_t extension_count = 128;
    CHECK(vkEnumerateDeviceExtensionProperties(physical, NULL, &extension_count, extensions) ==
        VK_SUCCESS);
    for (uint32_t i = 0; i < extension_count; ++i) {
        CHECK(strcmp(extensions[i].extensionName, VK_KHR_VARIABLE_POINTERS_EXTENSION_NAME));
        CHECK(strcmp(extensions[i].extensionName, VK_KHR_SHADER_DRAW_PARAMETERS_EXTENSION_NAME));
    }

    VkPhysicalDeviceShaderDrawParametersFeatures draw = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
        .shaderDrawParameters = VK_TRUE,
    };
    VkPhysicalDeviceVariablePointersFeatures pointers = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES,
        .pNext = &draw, .variablePointersStorageBuffer = VK_TRUE, .variablePointers = VK_TRUE,
    };
    VkPhysicalDeviceSamplerYcbcrConversionFeatures sampler = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SAMPLER_YCBCR_CONVERSION_FEATURES,
        .pNext = &pointers, .samplerYcbcrConversion = VK_TRUE,
    };
    VkPhysicalDeviceProtectedMemoryFeatures protection = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_FEATURES,
        .pNext = &sampler, .protectedMemory = VK_TRUE,
    };
    VkPhysicalDevice16BitStorageFeatures storage = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES,
        .pNext = &protection, .storageBuffer16BitAccess = VK_TRUE,
        .uniformAndStorageBuffer16BitAccess = VK_TRUE,
        .storagePushConstant16 = VK_TRUE, .storageInputOutput16 = VK_TRUE,
    };
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, .pNext = &storage,
    };
    features2(physical, &features);
    CHECK(storage.storageBuffer16BitAccess == VK_FALSE);
    CHECK(storage.uniformAndStorageBuffer16BitAccess == VK_FALSE);
    CHECK(storage.storagePushConstant16 == VK_FALSE);
    CHECK(storage.storageInputOutput16 == VK_FALSE);
    CHECK(sampler.samplerYcbcrConversion == VK_FALSE);
    CHECK(draw.shaderDrawParameters == VK_FALSE);
    CHECK(pointers.variablePointersStorageBuffer == VK_FALSE);
    CHECK(pointers.variablePointers == VK_FALSE);
    CHECK(protection.protectedMemory == VK_FALSE);
    VkPhysicalDeviceProtectedMemoryProperties protected_properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROTECTED_MEMORY_PROPERTIES,
        .protectedNoFault = VK_TRUE,
    };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &protected_properties,
    };
    properties2(physical, &properties);
    CHECK(protected_properties.protectedNoFault == VK_FALSE);

    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &storage,
        .queueCreateInfoCount = 1, .pQueueCreateInfos = &queue,
    };
    VkBool32 *bits[] = {&storage.storageBuffer16BitAccess,
        &storage.uniformAndStorageBuffer16BitAccess, &storage.storagePushConstant16,
        &storage.storageInputOutput16, &protection.protectedMemory,
        &sampler.samplerYcbcrConversion, &draw.shaderDrawParameters,
        &pointers.variablePointersStorageBuffer};
    for (unsigned i = 0; i < sizeof(bits) / sizeof(bits[0]); ++i) {
        *bits[i] = VK_TRUE;
        CHECK(vkCreateDevice(physical, &device_info, NULL, &device) ==
            VK_ERROR_FEATURE_NOT_PRESENT);
        *bits[i] = VK_FALSE;
    }
    // Core variablePointers requires variablePointersStorageBuffer as well.
    pointers.variablePointersStorageBuffer = VK_TRUE;
    pointers.variablePointers = VK_TRUE;
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device) ==
        VK_ERROR_FEATURE_NOT_PRESENT);
    pointers.variablePointersStorageBuffer = VK_FALSE;
    pointers.variablePointers = VK_FALSE;
    CHECK(vkCreateDevice(physical, &device_info, NULL, &device) == VK_SUCCESS);
    puts("PASS Vulkan 1.1 variable-pointer and shader-draw-parameter feature reports");
    result = 0;
done:
    if (device) vkDestroyDevice(device, NULL);
    if (instance) vkDestroyInstance(instance, NULL);
    return result;
}
