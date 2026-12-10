#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <iterator>
#include <vector>

static bool fail(const char *step, long result = 0)
{
    std::printf("FAIL %s (%ld)\n", step, result);
    return false;
}

// Vulkan-Docs vk.xml v1.3.296, VK_VERSION_1_0 and VK_VERSION_1_1.
// Device commands take VkDevice, VkQueue or VkCommandBuffer as the first argument.
static constexpr const char *core10_instance[] = {
    "vkCreateInstance", "vkDestroyInstance", "vkEnumeratePhysicalDevices",
    "vkGetPhysicalDeviceFeatures", "vkGetPhysicalDeviceFormatProperties",
    "vkGetPhysicalDeviceImageFormatProperties", "vkGetPhysicalDeviceProperties",
    "vkGetPhysicalDeviceQueueFamilyProperties", "vkGetPhysicalDeviceMemoryProperties",
    "vkGetInstanceProcAddr", "vkCreateDevice", "vkEnumerateInstanceExtensionProperties",
    "vkEnumerateDeviceExtensionProperties", "vkEnumerateInstanceLayerProperties",
    "vkEnumerateDeviceLayerProperties", "vkGetPhysicalDeviceSparseImageFormatProperties",
};

static constexpr const char *core10_device[] = {
    "vkGetDeviceProcAddr", "vkDestroyDevice", "vkGetDeviceQueue", "vkQueueSubmit",
    "vkQueueWaitIdle", "vkDeviceWaitIdle", "vkAllocateMemory", "vkFreeMemory", "vkMapMemory",
    "vkUnmapMemory", "vkFlushMappedMemoryRanges", "vkInvalidateMappedMemoryRanges",
    "vkGetDeviceMemoryCommitment", "vkBindBufferMemory", "vkBindImageMemory",
    "vkGetBufferMemoryRequirements", "vkGetImageMemoryRequirements",
    "vkGetImageSparseMemoryRequirements", "vkQueueBindSparse", "vkCreateFence", "vkDestroyFence",
    "vkResetFences", "vkGetFenceStatus", "vkWaitForFences", "vkCreateSemaphore",
    "vkDestroySemaphore", "vkCreateEvent", "vkDestroyEvent", "vkGetEventStatus", "vkSetEvent",
    "vkResetEvent", "vkCreateQueryPool", "vkDestroyQueryPool", "vkGetQueryPoolResults",
    "vkCreateBuffer", "vkDestroyBuffer", "vkCreateBufferView", "vkDestroyBufferView",
    "vkCreateImage", "vkDestroyImage", "vkGetImageSubresourceLayout", "vkCreateImageView",
    "vkDestroyImageView", "vkCreateShaderModule", "vkDestroyShaderModule", "vkCreatePipelineCache",
    "vkDestroyPipelineCache", "vkGetPipelineCacheData", "vkMergePipelineCaches",
    "vkCreateGraphicsPipelines", "vkCreateComputePipelines", "vkDestroyPipeline",
    "vkCreatePipelineLayout", "vkDestroyPipelineLayout", "vkCreateSampler", "vkDestroySampler",
    "vkCreateDescriptorSetLayout", "vkDestroyDescriptorSetLayout", "vkCreateDescriptorPool",
    "vkDestroyDescriptorPool", "vkResetDescriptorPool", "vkAllocateDescriptorSets",
    "vkFreeDescriptorSets", "vkUpdateDescriptorSets", "vkCreateFramebuffer", "vkDestroyFramebuffer",
    "vkCreateRenderPass", "vkDestroyRenderPass", "vkGetRenderAreaGranularity",
    "vkCreateCommandPool", "vkDestroyCommandPool", "vkResetCommandPool", "vkAllocateCommandBuffers",
    "vkFreeCommandBuffers", "vkBeginCommandBuffer", "vkEndCommandBuffer", "vkResetCommandBuffer",
    "vkCmdBindPipeline", "vkCmdSetViewport", "vkCmdSetScissor", "vkCmdSetLineWidth",
    "vkCmdSetDepthBias", "vkCmdSetBlendConstants", "vkCmdSetDepthBounds",
    "vkCmdSetStencilCompareMask", "vkCmdSetStencilWriteMask", "vkCmdSetStencilReference",
    "vkCmdBindDescriptorSets", "vkCmdBindIndexBuffer", "vkCmdBindVertexBuffers", "vkCmdDraw",
    "vkCmdDrawIndexed", "vkCmdDrawIndirect", "vkCmdDrawIndexedIndirect", "vkCmdDispatch",
    "vkCmdDispatchIndirect", "vkCmdCopyBuffer", "vkCmdCopyImage", "vkCmdBlitImage",
    "vkCmdCopyBufferToImage", "vkCmdCopyImageToBuffer", "vkCmdUpdateBuffer", "vkCmdFillBuffer",
    "vkCmdClearColorImage", "vkCmdClearDepthStencilImage", "vkCmdClearAttachments",
    "vkCmdResolveImage", "vkCmdSetEvent", "vkCmdResetEvent", "vkCmdWaitEvents",
    "vkCmdPipelineBarrier", "vkCmdBeginQuery", "vkCmdEndQuery", "vkCmdResetQueryPool",
    "vkCmdWriteTimestamp", "vkCmdCopyQueryPoolResults", "vkCmdPushConstants",
    "vkCmdBeginRenderPass", "vkCmdNextSubpass", "vkCmdEndRenderPass", "vkCmdExecuteCommands",
};

static constexpr const char *core11_instance[] = {
    "vkEnumerateInstanceVersion", "vkEnumeratePhysicalDeviceGroups", "vkGetPhysicalDeviceFeatures2",
    "vkGetPhysicalDeviceProperties2", "vkGetPhysicalDeviceFormatProperties2",
    "vkGetPhysicalDeviceImageFormatProperties2", "vkGetPhysicalDeviceQueueFamilyProperties2",
    "vkGetPhysicalDeviceMemoryProperties2", "vkGetPhysicalDeviceSparseImageFormatProperties2",
    "vkGetPhysicalDeviceExternalBufferProperties", "vkGetPhysicalDeviceExternalFenceProperties",
    "vkGetPhysicalDeviceExternalSemaphoreProperties",
};

static constexpr const char *core11_device[] = {
    "vkBindBufferMemory2", "vkBindImageMemory2", "vkGetDeviceGroupPeerMemoryFeatures",
    "vkCmdSetDeviceMask", "vkCmdDispatchBase", "vkGetImageMemoryRequirements2",
    "vkGetBufferMemoryRequirements2", "vkGetImageSparseMemoryRequirements2", "vkTrimCommandPool",
    "vkGetDeviceQueue2", "vkCreateSamplerYcbcrConversion", "vkDestroySamplerYcbcrConversion",
    "vkCreateDescriptorUpdateTemplate", "vkDestroyDescriptorUpdateTemplate",
    "vkUpdateDescriptorSetWithTemplate", "vkGetDescriptorSetLayoutSupport",
};

static void print_resolution(PFN_vkGetInstanceProcAddr gipa, VkInstance instance,
    PFN_vkGetDeviceProcAddr gdpa, VkDevice device)
{
    const auto instance_resolves = [=](const char *name) { return gipa(instance, name) != nullptr; };
    const auto device_resolves = [=](const char *name) { return gdpa(device, name) != nullptr; };
    const auto count = [](const auto &names, auto resolves) {
        size_t found = 0;
        for (const char *name : names) found += resolves(name);
        return found;
    };
    std::printf("Vulkan core resolution (loader, NVIDIA device) "
                "1.0 GIPA=%zu/%zu GDPA=%zu/%zu 1.1 GIPA=%zu/%zu GDPA=%zu/%zu\n",
        count(core10_instance, instance_resolves) + count(core10_device, instance_resolves),
        std::size(core10_instance) + std::size(core10_device),
        count(core10_device, device_resolves), std::size(core10_device),
        count(core11_instance, instance_resolves) + count(core11_device, instance_resolves),
        std::size(core11_instance) + std::size(core11_device),
        count(core11_device, device_resolves), std::size(core11_device));
}

static bool check_devices(PFN_vkGetInstanceProcAddr get_proc, VkInstance instance)
{
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        get_proc(instance, "vkEnumeratePhysicalDevices"));
    const auto get_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        get_proc(instance, "vkGetPhysicalDeviceProperties"));
    const auto get_properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(
        get_proc(instance, "vkGetPhysicalDeviceProperties2"));
    if (!enumerate || !get_properties || !get_properties2)
        return fail("resolve physical-device entry points");

    uint32_t count = 0;
    VkResult result = enumerate(instance, &count, nullptr);
    if (result != VK_SUCCESS || count == 0)
        return fail("count physical devices", result);
    std::vector<VkPhysicalDevice> devices(count);
    result = enumerate(instance, &count, devices.data());
    if (result != VK_SUCCESS)
        return fail("enumerate physical devices", result);

    VkPhysicalDevice physical = VK_NULL_HANDLE;
    for (uint32_t i = 0; i < count; ++i) {
        VkPhysicalDeviceProperties props{};
        get_properties(devices[i], &props);
        VkPhysicalDeviceDriverProperties driver{};
        const bool has_driver_properties = props.apiVersion >= VK_API_VERSION_1_2;
        if (has_driver_properties) {
            driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
            VkPhysicalDeviceProperties2 props2{};
            props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props2.pNext = &driver;
            get_properties2(devices[i], &props2);
        }
        std::printf("device[%u] vendorID=0x%04x apiVersion=%u.%u.%u deviceName=\"%s\"",
                    i, props.vendorID, VK_API_VERSION_MAJOR(props.apiVersion),
                    VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion),
                    props.deviceName);
        if (has_driver_properties)
            std::printf(" driverID=%u driverName=\"%s\"\n",
                        static_cast<unsigned>(driver.driverID), driver.driverName);
        else
            std::puts(" driverID=unavailable driverName=unavailable");

        if (!physical && props.vendorID == 0x10de && driver.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY)
            physical = devices[i];
    }
    if (!physical)
        return fail("NVIDIA proprietary ICD did not enumerate a device");

    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        get_proc(instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    const auto create = reinterpret_cast<PFN_vkCreateDevice>(get_proc(instance, "vkCreateDevice"));
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(get_proc(instance, "vkDestroyDevice"));
    const auto get_queue = reinterpret_cast<PFN_vkGetDeviceQueue>(get_proc(instance, "vkGetDeviceQueue"));
    const auto gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        get_proc(instance, "vkGetDeviceProcAddr"));
    if (!families || !create || !destroy || !get_queue || !gdpa)
        return fail("resolve device entry points");

    count = 0;
    families(physical, &count, nullptr);
    if (count == 0)
        return fail("no queue families");
    std::vector<VkQueueFamilyProperties> queues(count);
    families(physical, &count, queues.data());
    uint32_t family = 0;
    while (family < count && queues[family].queueCount == 0)
        ++family;
    if (family == count)
        return fail("no usable queue family");

    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{};
    device_info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    VkDevice device = VK_NULL_HANDLE;
    result = create(physical, &device_info, nullptr, &device);
    if (result != VK_SUCCESS)
        return fail("vkCreateDevice", result);

    VkQueue queue = VK_NULL_HANDLE;
    get_queue(device, family, 0, &queue);
    print_resolution(get_proc, instance, gdpa, device);
    destroy(device, nullptr);
    if (!queue)
        return fail("vkGetDeviceQueue returned a null handle");
    std::printf("PASS NVIDIA Vulkan device and queue (family %u)\n", family);
    return true;
}

static bool probe(HMODULE loader)
{
    const auto get_proc = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        GetProcAddress(loader, "vkGetInstanceProcAddr"));
    if (!get_proc)
        return fail("resolve vkGetInstanceProcAddr", GetLastError());
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    if (!create)
        return fail("resolve vkCreateInstance");

    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "vk_icd_692";
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    const VkResult result = create(&info, nullptr, &instance);
    if (result != VK_SUCCESS)
        return fail("vkCreateInstance", result);

    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(get_proc(instance, "vkDestroyInstance"));
    if (!destroy)
        return fail("resolve vkDestroyInstance");
    const bool success = check_devices(get_proc, instance);
    destroy(instance, nullptr);
    return success;
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    // Use normal adapter discovery even when the calling shell sets loader overrides.
    SetEnvironmentVariableW(L"VK_DRIVER_FILES", nullptr);
    SetEnvironmentVariableW(L"VK_ICD_FILENAMES", nullptr);
    SetEnvironmentVariableW(L"VK_ADD_DRIVER_FILES", nullptr);
    SetEnvironmentVariableW(L"VK_LOADER_DEBUG", L"driver");

    const HMODULE loader = LoadLibraryExW(L"vulkan-1.dll", nullptr,
        LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!loader) {
        fail("load vulkan-1.dll", GetLastError());
        std::printf("EXIT 1\n");
        return 1;
    }
    const bool success = probe(loader);
    FreeLibrary(loader);
    std::printf("EXIT %d\n", success ? 0 : 1);
    return success ? 0 : 1;
}
