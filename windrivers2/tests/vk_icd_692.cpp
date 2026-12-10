#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <vector>

static bool fail(const char *step, long result = 0)
{
    std::printf("FAIL %s (%ld)\n", step, result);
    return false;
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
    if (!families || !create || !destroy || !get_queue)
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
        return 1;
    }
    const bool success = probe(loader);
    FreeLibrary(loader);
    return success ? 0 : 1;
}
