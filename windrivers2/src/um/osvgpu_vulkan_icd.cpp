// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#include <dxgi1_2.h>
#include <cwchar>
#define ICD_EXPORT __declspec(dllexport)
#if !defined(__x86_64__) && !defined(_M_X64)
#error "The Windows ICD is x64 only"
#endif
#else
// Build the shared ICD logic for loader replay on the host.
#define ICD_EXPORT __attribute__((visibility("default")))
#endif
#include <vulkan/vk_icd.h>

#include <cstdlib>
#include <cstring>
#include <new>

struct VkInstance_T {
    VK_LOADER_DATA loader;
    VkAllocationCallbacks allocator;
#ifdef _WIN32
    IDXGIFactory1 *factory;
#endif
};

// Interface 6 introduces the Windows LUID callback. Interface 7 also
// permits discovery of the loader ABI functions through ICD GIPA.
#ifdef _WIN32
static constexpr uint32_t min_interface = 6;
#else
static constexpr uint32_t min_interface = 5;
#endif
static constexpr uint32_t max_interface = 7;

extern "C" ICD_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version)
{
    if (!version || *version < min_interface)
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (*version > max_interface)
        *version = max_interface;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_version(uint32_t *version)
{
    *version = VK_API_VERSION_1_0;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_extensions(
    const char *layer, uint32_t *count, VkExtensionProperties *)
{
    if (layer)
        return VK_ERROR_LAYER_NOT_PRESENT;
    *count = 0;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_instance_layers(
    uint32_t *count, VkLayerProperties *)
{
    *count = 0;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_instance(
    const VkInstanceCreateInfo *info, const VkAllocationCallbacks *allocator, VkInstance *out)
{
    *out = VK_NULL_HANDLE;
    const uint32_t api = info->pApplicationInfo ? info->pApplicationInfo->apiVersion : 0;
    if (api && (VK_API_VERSION_VARIANT(api) || VK_API_VERSION_MAJOR(api) != 1 ||
                VK_API_VERSION_MINOR(api) != 0))
        return VK_ERROR_INCOMPATIBLE_DRIVER;
    if (info->enabledLayerCount)
        return VK_ERROR_LAYER_NOT_PRESENT;
    if (info->enabledExtensionCount)
        return VK_ERROR_EXTENSION_NOT_PRESENT;
    if (info->flags)
        return VK_ERROR_INITIALIZATION_FAILED;

    void *storage = allocator
        ? allocator->pfnAllocation(allocator->pUserData, sizeof(VkInstance_T),
                                   alignof(VkInstance_T), VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE)
        : std::malloc(sizeof(VkInstance_T));
    if (!storage)
        return VK_ERROR_OUT_OF_HOST_MEMORY;

    auto *instance = new (storage) VkInstance_T{};
    set_loader_magic_value(instance);
    if (allocator)
        instance->allocator = *allocator;
#ifdef _WIN32
    // An unavailable DXGI factory leaves the instance with no WDDM candidates.
    CreateDXGIFactory1(IID_IDXGIFactory1, reinterpret_cast<void **>(&instance->factory));
#endif
    *out = instance;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance instance, const VkAllocationCallbacks *)
{
    if (!instance)
        return;
#ifdef _WIN32
    if (instance->factory)
        instance->factory->Release();
#endif
    const VkAllocationCallbacks allocator = instance->allocator;
    instance->~VkInstance_T();
    if (allocator.pfnFree)
        allocator.pfnFree(allocator.pUserData, instance);
    else
        std::free(instance);
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_physical_devices(
    VkInstance, uint32_t *count, VkPhysicalDevice *)
{
    *count = 0;
    return VK_SUCCESS;
}

#ifdef _WIN32
// Match the same adapter identity as the WGL ICD, including the exact LUID
// supplied by the loader. Only a future execution-capable backend may publish
// a physical device for a candidate.
static IDXGIAdapter1 *find_wddm_candidate(IDXGIFactory1 *factory, LUID luid)
{
    if (!factory)
        return nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (SUCCEEDED(adapter->GetDesc1(&desc)) &&
            desc.AdapterLuid.LowPart == luid.LowPart && desc.AdapterLuid.HighPart == luid.HighPart &&
            desc.VendorId == 0x10de && desc.DeviceId == 0x26b1 && desc.SubSysId == 0x170e10de &&
            !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            std::wcsstr(desc.Description, L"Open Source vGPU"))
            return adapter;
        adapter->Release();
    }
    return nullptr;
}

extern "C" ICD_EXPORT VKAPI_ATTR VkResult VKAPI_CALL
vk_icdEnumerateAdapterPhysicalDevices(VkInstance instance, LUID luid,
                                     uint32_t *count, VkPhysicalDevice *devices)
{
    if (auto *candidate = find_wddm_candidate(instance->factory, luid))
        candidate->Release();
    return enumerate_physical_devices(instance, count, devices);
}
#endif

// Loaders resolve these core commands when creating an instance. An application
// cannot reach them with a valid handle until enumeration publishes a device.
static VKAPI_ATTR void VKAPI_CALL get_features(VkPhysicalDevice, VkPhysicalDeviceFeatures *out)
{
    *out = {};
}

static VKAPI_ATTR void VKAPI_CALL get_properties(VkPhysicalDevice, VkPhysicalDeviceProperties *out)
{
    *out = {};
}

static VKAPI_ATTR void VKAPI_CALL get_format_properties(
    VkPhysicalDevice, VkFormat, VkFormatProperties *out)
{
    *out = {};
}

static VKAPI_ATTR VkResult VKAPI_CALL get_image_format_properties(
    VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling, VkImageUsageFlags,
    VkImageCreateFlags, VkImageFormatProperties *out)
{
    *out = {};
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

static VKAPI_ATTR void VKAPI_CALL get_queue_family_properties(
    VkPhysicalDevice, uint32_t *count, VkQueueFamilyProperties *)
{
    *count = 0;
}

static VKAPI_ATTR void VKAPI_CALL get_memory_properties(
    VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *out)
{
    *out = {};
}

static VKAPI_ATTR void VKAPI_CALL get_sparse_image_format_properties(
    VkPhysicalDevice, VkFormat, VkImageType, VkSampleCountFlagBits,
    VkImageUsageFlags, VkImageTiling, uint32_t *count, VkSparseImageFormatProperties *)
{
    *count = 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_device_extensions(
    VkPhysicalDevice, const char *layer, uint32_t *count, VkExtensionProperties *)
{
    return enumerate_instance_extensions(layer, count, nullptr);
}

static VKAPI_ATTR VkResult VKAPI_CALL enumerate_device_layers(
    VkPhysicalDevice, uint32_t *count, VkLayerProperties *)
{
    return enumerate_instance_layers(count, nullptr);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_device(
    VkPhysicalDevice, const VkDeviceCreateInfo *, const VkAllocationCallbacks *, VkDevice *out)
{
    *out = VK_NULL_HANDLE;
    return VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(VkDevice, const char *)
{
    return nullptr;
}

extern "C" ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char *)
{
    return nullptr;  // No additional physical-device commands.
}

extern "C" ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char *name)
{
    if (!name)
        return nullptr;

#define PROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)
    PROC(vk_icdGetInstanceProcAddr, vk_icdGetInstanceProcAddr);
    PROC(vk_icdNegotiateLoaderICDInterfaceVersion, vk_icdNegotiateLoaderICDInterfaceVersion);
    PROC(vk_icdGetPhysicalDeviceProcAddr, vk_icdGetPhysicalDeviceProcAddr);
#ifdef _WIN32
    PROC(vk_icdEnumerateAdapterPhysicalDevices, vk_icdEnumerateAdapterPhysicalDevices);
#endif
    PROC(vkCreateInstance, create_instance);
    PROC(vkEnumerateInstanceVersion, enumerate_instance_version);
    PROC(vkEnumerateInstanceExtensionProperties, enumerate_instance_extensions);
    PROC(vkEnumerateInstanceLayerProperties, enumerate_instance_layers);
    if (!instance)
        return nullptr;

    PROC(vkGetInstanceProcAddr, vk_icdGetInstanceProcAddr);
    PROC(vkDestroyInstance, destroy_instance);
    PROC(vkEnumeratePhysicalDevices, enumerate_physical_devices);
    PROC(vkGetPhysicalDeviceFeatures, get_features);
    PROC(vkGetPhysicalDeviceProperties, get_properties);
    PROC(vkGetPhysicalDeviceFormatProperties, get_format_properties);
    PROC(vkGetPhysicalDeviceImageFormatProperties, get_image_format_properties);
    PROC(vkGetPhysicalDeviceQueueFamilyProperties, get_queue_family_properties);
    PROC(vkGetPhysicalDeviceMemoryProperties, get_memory_properties);
    PROC(vkGetPhysicalDeviceSparseImageFormatProperties, get_sparse_image_format_properties);
    PROC(vkEnumerateDeviceExtensionProperties, enumerate_device_extensions);
    PROC(vkEnumerateDeviceLayerProperties, enumerate_device_layers);
    PROC(vkCreateDevice, create_device);
    PROC(vkGetDeviceProcAddr, get_device_proc_addr);
#undef PROC
    return nullptr;
}
