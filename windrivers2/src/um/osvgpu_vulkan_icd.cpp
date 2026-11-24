// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES
#ifdef _WIN32
#define VK_USE_PLATFORM_WIN32_KHR
#define WIN32_NO_STATUS
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "osvgpu_vulkan_wddm.hpp"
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
    bool properties2_enabled;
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
    const char *layer, uint32_t *count, VkExtensionProperties *out)
{
    if (layer)
        return VK_ERROR_LAYER_NOT_PRESENT;
    if (!out) {
        *count = 1;
        return VK_SUCCESS;
    }
    const uint32_t capacity = *count;
    *count = capacity ? 1 : 0;
    if (!capacity)
        return VK_INCOMPLETE;
    std::strcpy(out[0].extensionName, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
    out[0].specVersion = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_SPEC_VERSION;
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
    bool properties2_enabled = false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        if (!info->ppEnabledExtensionNames || !info->ppEnabledExtensionNames[i] ||
            std::strcmp(info->ppEnabledExtensionNames[i],
                        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME))
            return VK_ERROR_EXTENSION_NOT_PRESENT;
        properties2_enabled = true;
    }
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
    instance->properties2_enabled = properties2_enabled;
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
        if (SUCCEEDED(adapter->GetDesc1(&desc)) && osvgpu_wddm_candidate(desc, luid))
            return adapter;
        adapter->Release();
    }
    return nullptr;
}

// Keep pending cleanup independent of the Vulkan instance used to start it.
static SRWLOCK wddm_probe_lock = SRWLOCK_INIT;
static osvgpu_wddm_probe_state wddm_probe_state{};

#ifdef OSVGPU_WDDM_FIXTURE
extern bool fixture_wddm_candidate(LUID);
extern const osvgpu_wddm_calls fixture_wddm_calls;
#endif

// Private qualification entry. It is deliberately outside Vulkan dispatch.
extern "C" ICD_EXPORT NTSTATUS WINAPI osvgpu_vulkan_probe_wddm(VkInstance instance, LUID luid)
{
    if (!instance)
        return STATUS_INVALID_PARAMETER;
#ifdef OSVGPU_WDDM_FIXTURE
    const auto &calls = fixture_wddm_calls;
#else
    const osvgpu_wddm_calls calls{
        D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo, D3DKMTCreateDevice,
        D3DKMTCreateContext, D3DKMTCreateAllocation, D3DKMTDestroyAllocation2,
        D3DKMTDestroyContext, D3DKMTDestroyDevice, D3DKMTCloseAdapter,
        D3DKMTRender, D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock
    };
#endif
    AcquireSRWLockExclusive(&wddm_probe_lock);
    NTSTATUS status = STATUS_NOT_SUPPORTED;
    if (wddm_probe_state.pending()) {
        status = osvgpu_cleanup_wddm_probe(wddm_probe_state, calls);
        if (status == STATUS_SUCCESS)
            status = STATUS_RETRY;
    } else {
#ifdef OSVGPU_WDDM_FIXTURE
        if (fixture_wddm_candidate(luid))
            status = osvgpu_probe_wddm_queue(luid, wddm_probe_state, calls);
#else
        if (auto *candidate = find_wddm_candidate(instance->factory, luid)) {
            // A failed teardown can outlive all instances and caller DLL references.
            HMODULE module{};
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                  GET_MODULE_HANDLE_EX_FLAG_PIN,
                                  reinterpret_cast<LPCWSTR>(&wddm_probe_state), &module))
                status = osvgpu_probe_wddm_queue(luid, wddm_probe_state, calls);
            else
                status = STATUS_UNSUCCESSFUL;
            candidate->Release();
        }
#endif
    }
    ReleaseSRWLockExclusive(&wddm_probe_lock);
    return status;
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

// These wrappers preserve caller-owned sType/pNext chains. There are no
// qualified devices yet, so no device-specific extension structures apply.
static VKAPI_ATTR void VKAPI_CALL get_features2(VkPhysicalDevice device, VkPhysicalDeviceFeatures2 *out)
{ get_features(device, &out->features); }

static VKAPI_ATTR void VKAPI_CALL get_properties2(VkPhysicalDevice device, VkPhysicalDeviceProperties2 *out)
{ get_properties(device, &out->properties); }

static VKAPI_ATTR void VKAPI_CALL get_format_properties2(
    VkPhysicalDevice device, VkFormat format, VkFormatProperties2 *out)
{ get_format_properties(device, format, &out->formatProperties); }

static VKAPI_ATTR VkResult VKAPI_CALL get_image_format_properties2(
    VkPhysicalDevice device, const VkPhysicalDeviceImageFormatInfo2 *info,
    VkImageFormatProperties2 *out)
{
    return get_image_format_properties(device, info->format, info->type, info->tiling,
                                       info->usage, info->flags, &out->imageFormatProperties);
}

static VKAPI_ATTR void VKAPI_CALL get_queue_family_properties2(
    VkPhysicalDevice device, uint32_t *count, VkQueueFamilyProperties2 *out)
{
    if (!out) { get_queue_family_properties(device, count, nullptr); return; }
    uint32_t available = 0;
    get_queue_family_properties(device, &available, nullptr);
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) {
        uint32_t one = 1;
        get_queue_family_properties(device, &one, &out[i].queueFamilyProperties);
    }
    *count = written;
}

static VKAPI_ATTR void VKAPI_CALL get_memory_properties2(
    VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties2 *out)
{ get_memory_properties(device, &out->memoryProperties); }

static VKAPI_ATTR void VKAPI_CALL get_sparse_image_format_properties2(
    VkPhysicalDevice device, const VkPhysicalDeviceSparseImageFormatInfo2 *info,
    uint32_t *count, VkSparseImageFormatProperties2 *out)
{
    if (!out) {
        get_sparse_image_format_properties(device, info->format, info->type, info->samples,
                                           info->usage, info->tiling, count, nullptr);
        return;
    }
    uint32_t available = 0;
    get_sparse_image_format_properties(device, info->format, info->type, info->samples,
                                       info->usage, info->tiling, &available, nullptr);
    const uint32_t written = *count < available ? *count : available;
    for (uint32_t i = 0; i < written; ++i) {
        uint32_t one = 1;
        get_sparse_image_format_properties(device, info->format, info->type, info->samples,
                                           info->usage, info->tiling, &one, &out[i].properties);
    }
    *count = written;
}

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(VkDevice, const char *)
{
    return nullptr;
}

extern "C" ICD_EXPORT VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetPhysicalDeviceProcAddr(VkInstance instance, const char *name)
{
    if (!instance || !instance->properties2_enabled || !name)
        return nullptr;
#define PDPROC(vk_name, function) \
    if (std::strcmp(name, #vk_name) == 0) return reinterpret_cast<PFN_vkVoidFunction>(function)
    PDPROC(vkGetPhysicalDeviceFeatures2KHR, get_features2);
    PDPROC(vkGetPhysicalDeviceProperties2KHR, get_properties2);
    PDPROC(vkGetPhysicalDeviceFormatProperties2KHR, get_format_properties2);
    PDPROC(vkGetPhysicalDeviceImageFormatProperties2KHR, get_image_format_properties2);
    PDPROC(vkGetPhysicalDeviceQueueFamilyProperties2KHR, get_queue_family_properties2);
    PDPROC(vkGetPhysicalDeviceMemoryProperties2KHR, get_memory_properties2);
    PDPROC(vkGetPhysicalDeviceSparseImageFormatProperties2KHR, get_sparse_image_format_properties2);
#undef PDPROC
    return nullptr;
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

    if (auto command = vk_icdGetPhysicalDeviceProcAddr(instance, name))
        return command;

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
