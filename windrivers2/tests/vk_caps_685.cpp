// SPDX-License-Identifier: MIT
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include "vk_caps_685_dump.hpp"
#include <vulkan/vulkan_win32.h>

#ifdef OSVGPU_WDDM_FIXTURE
#include "vulkan_image_fake_kmt.hpp"
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
#endif

namespace {
using vk_caps::require;
using vk_caps::has_extension;

struct Loader {
    HMODULE library{};
    PFN_vkGetInstanceProcAddr gipa{};
    VkInstance instance{};

    Loader()
    {
#ifdef OSVGPU_WDDM_FIXTURE
        gipa = vk_icdGetInstanceProcAddr;
#else
        library = LoadLibraryExW(L"vulkan-1.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        require(library != nullptr, "load system Vulkan loader");
        gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
            reinterpret_cast<void *>(GetProcAddress(library, "vkGetInstanceProcAddr")));
        require(gipa != nullptr, "vkGetInstanceProcAddr");
#endif
    }
    ~Loader()
    {
        if (instance) {
            const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
            if (destroy) destroy(instance, nullptr);
        }
        if (library) FreeLibrary(library);
    }
    template<class Fn> Fn get(const char *name)
    {
        const auto fn = reinterpret_cast<Fn>(gipa(instance, name));
        require(fn != nullptr, name);
        return fn;
    }
};

template<class T, class Query>
std::vector<T> enumerate(Query query)
{
    uint32_t count{};
    require(query(&count, nullptr) == VK_SUCCESS, "enumeration count");
    std::vector<T> items(count);
    if (count) require(query(&count, items.data()) == VK_SUCCESS, "enumeration data");
    items.resize(count);
    return items;
}

vk_caps::Snapshot collect(Loader &api, VkPhysicalDevice &physical)
{
    vk_caps::Snapshot data;
    const auto optional_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(
        api.gipa(nullptr, "vkEnumerateInstanceVersion"));
    data.instance_version = VK_API_VERSION_1_0;
    if (optional_version) require(optional_version(&data.instance_version) == VK_SUCCESS, "instance version");
    const auto list_instance = api.get<PFN_vkEnumerateInstanceExtensionProperties>(
        "vkEnumerateInstanceExtensionProperties");
    data.instance_extensions = enumerate<VkExtensionProperties>(
        [&](uint32_t *count, VkExtensionProperties *out) { return list_instance(nullptr, count, out); });

    const char *extensions[] = {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_EXT_DEBUG_REPORT_EXTENSION_NAME,
        VK_KHR_DEVICE_GROUP_CREATION_EXTENSION_NAME,
        VK_KHR_SURFACE_EXTENSION_NAME,
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
        VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
    };
    std::vector<const char *> enabled;
    for (const auto name : extensions)
        if (has_extension(data.instance_extensions, name)) enabled.push_back(name);
#ifdef OSVGPU_WDDM_FIXTURE
    enabled.clear();
    for (const auto &extension : data.instance_extensions)
        enabled.push_back(extension.extensionName);
#endif
    VkInstanceCreateInfo create{};
    create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    create.enabledExtensionCount = static_cast<uint32_t>(enabled.size());
    create.ppEnabledExtensionNames = enabled.data();
    require(api.get<PFN_vkCreateInstance>("vkCreateInstance")(&create, nullptr, &api.instance) ==
        VK_SUCCESS, "vkCreateInstance");
#ifdef OSVGPU_WDDM_FIXTURE
    using namespace osvgpu_fake_kmt;
    graphics_capable = depth_capable = graphics_uniform_capable = depth_uniform_capable = true;
    extra_adapter_bits = OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
        OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE | OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED |
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE | OSVGPU_UMD_FEATURE2_SPIRV_UINT8_INDEX |
        OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_CONTROL | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLIP_ENABLE |
        OSVGPU_UMD_FEATURE2_SPIRV_LIST_RESTART;
    extra_adapter_bits3 = OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP |
        OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING | OSVGPU_UMD_FEATURE3_FULL_CUBE_BACKING;
    readable_locks = true;
    static const osvgpu_vulkan_discovery_backend backend{nullptr, adapter_at, probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(api.instance, &backend);
#endif

    const auto adapters = api.get<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices");
    const auto properties = api.get<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
    for (auto candidate : enumerate<VkPhysicalDevice>([&](uint32_t *count, VkPhysicalDevice *out) {
            return adapters(api.instance, count, out);
        })) {
        VkPhysicalDeviceProperties info{};
        properties(candidate, &info);
        if (!std::strstr(info.deviceName, "Open Source vGPU")) continue;
        require(!physical, "multiple OSVGPU Vulkan adapters");
        physical = candidate;
        data.props = info;
    }
    require(physical != VK_NULL_HANDLE, "OSVGPU Vulkan adapter missing");

    const auto list_device = api.get<PFN_vkEnumerateDeviceExtensionProperties>("vkEnumerateDeviceExtensionProperties");
    data.device_extensions = enumerate<VkExtensionProperties>(
        [&](uint32_t *count, VkExtensionProperties *out) { return list_device(physical, nullptr, count, out); });
    const auto queues = api.get<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        "vkGetPhysicalDeviceQueueFamilyProperties");
    data.queues = enumerate<VkQueueFamilyProperties>(
        [&](uint32_t *count, VkQueueFamilyProperties *out) {
            queues(physical, count, out);
            return VK_SUCCESS;
        });
    api.get<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(
        physical, &data.memory);
    api.get<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures")(physical, &data.features);
    if (has_extension(data.instance_extensions, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME)) {
        VkPhysicalDeviceFeatures2 info{};
        info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        data.extended.chain(info, data.props.apiVersion, data.device_extensions);
        api.get<PFN_vkGetPhysicalDeviceFeatures2KHR>("vkGetPhysicalDeviceFeatures2KHR")(physical, &info);
        data.extended.unlink();
        data.features = info.features;
        const auto properties2 = api.get<PFN_vkGetPhysicalDeviceProperties2KHR>(
            "vkGetPhysicalDeviceProperties2KHR");
        data.extension_limits.query(data.device_extensions,
            [&](VkPhysicalDeviceProperties2 *out) { properties2(physical, out); });
    }
    vk_caps::check_no_video(data);
    return data;
}
}

#ifdef OSVGPU_WDDM_FIXTURE
#include "vk_caps_685_checks.inc"
#endif

int main(int argc, char **argv)
{
    try {
        Loader api;
        VkPhysicalDevice physical{};
        const auto snapshot = collect(api, physical);
#ifdef OSVGPU_WDDM_FIXTURE
        if (argc == 2 && !std::strcmp(argv[1], "--check")) {
            check_features(api, physical, snapshot);
            std::puts("RESULT vk_caps_685 features PASS");
            return 0;
        }
#endif
        (void)argv;
        require(argc == 1, "usage: vk_caps_685");
        vk_caps::print(snapshot);
#ifndef OSVGPU_WDDM_FIXTURE
        std::puts("RESULT vk_caps_685 PASS");
#endif
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "vk_caps_685: %s\n", error.what());
        return 1;
    }
}
