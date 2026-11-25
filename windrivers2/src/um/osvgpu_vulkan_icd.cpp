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

struct VkInstance_T;
struct VkPhysicalDevice_T {
    VK_LOADER_DATA loader;
    VkInstance_T *instance;
#ifdef _WIN32
    LUID luid;
#endif
};

struct VkInstance_T {
    VK_LOADER_DATA loader;
    VkAllocationCallbacks allocator;
    bool properties2_enabled;
    VkPhysicalDevice_T controlled_physical;
#ifdef _WIN32
    IDXGIFactory1 *factory;
#endif
};

#ifdef _WIN32
struct VkDevice_T;
struct VkBuffer_T;
struct VkDeviceMemory_T;
struct VkRecordedCopy {
    VkRecordedCopy *next;
    VkBuffer source;
    VkBuffer destination;
    uint32_t region_count;
    VkBufferCopy *regions;
};
struct VkQueue_T {
    VK_LOADER_DATA loader;
    VkDevice_T *owner;
    uint32_t family, index;
};
struct osvgpu_transfer_owner {
    osvgpu_wddm_probe_state backend;
    VkBuffer_T *pending_buffers;
    osvgpu_transfer_owner *next;
};
struct VkBuffer_T {
    VkDevice_T *owner;
    uint32_t slot;
    VkBuffer_T *next;
    VkDeviceMemory memory;
    VkDeviceSize memory_offset;
    VkDeviceSize size;
    VkBufferUsageFlags usage;
    D3DKMT_HANDLE allocation;
    VkAllocationCallbacks allocator;
    bool live, destroy_requested;
};
struct VkDeviceMemory_T {
    VkDevice_T *owner;
    VkDeviceMemory_T *next;
    void *backing;
    VkDeviceSize size;
    VkDeviceSize committed_size;
    VkDeviceSize mapped_offset, mapped_size;
    uint32_t buffer_refs;
    VkAllocationCallbacks allocator;
    bool mapped, freed, owns_backing;
};
struct VkFence_T {
    VkDevice_T *owner;
    VkFence_T *next;
    VkAllocationCallbacks allocator;
    bool signaled;
    bool in_flight;
};
struct VkSemaphore_T {
    VkDevice_T *owner;
    VkSemaphore_T *next;
    VkAllocationCallbacks allocator;
    bool signaled;
    bool reserved;
    bool planning;
    bool planned_signaled;
};
struct VkCommandPool_T {
    VkDevice_T *owner;
    bool live;
    VkCommandPoolCreateFlags flags;
};
enum class osvgpu_command_state { initial, recording, executable, invalid };
struct VkCommandBuffer_T {
    VK_LOADER_DATA loader;
    VkDevice_T *owner;
    bool live, bad_command;
    osvgpu_command_state state;
    VkRecordedCopy *copies;
};
struct VkDevice_T {
    VK_LOADER_DATA loader;
    VkPhysicalDevice physical;
    VkAllocationCallbacks allocator;
    osvgpu_transfer_owner *transfer;
    VkQueue_T queue;
    VkBuffer_T buffers[2];
    VkDeviceMemory_T fixture_memories[2];
    VkBuffer_T *owned_buffers;
    VkDeviceMemory_T *memories;
    uint32_t memory_allocation_count;
    VkDeviceSize allocated_memory_bytes;
    VkCommandPool_T command_pool;
    VkCommandBuffer_T command_buffer;
    VkFence_T *fences;
    VkSemaphore_T *semaphores;
    SRWLOCK sync_lock;
    CONDITION_VARIABLE sync_changed;
    bool queue_busy;
    bool lost;
};

#ifdef OSVGPU_WDDM_FIXTURE
extern bool fixture_wddm_candidate(LUID);
extern bool fixture_wddm_pin_module();
extern const osvgpu_wddm_calls fixture_wddm_calls;
#endif
static SRWLOCK pending_transfer_lock = SRWLOCK_INIT;
static osvgpu_transfer_owner *pending_transfers;
static bool retain_transfer_module()
{
#ifdef OSVGPU_WDDM_FIXTURE
    return fixture_wddm_pin_module();
#else
    HMODULE module{};
    return GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
        GET_MODULE_HANDLE_EX_FLAG_PIN,
        reinterpret_cast<LPCWSTR>(&pending_transfer_lock), &module) != 0;
#endif
}
static const osvgpu_wddm_calls &transfer_calls()
{
#ifdef OSVGPU_WDDM_FIXTURE
    return fixture_wddm_calls;
#else
    static const osvgpu_wddm_calls calls{
        D3DKMTOpenAdapterFromLuid, D3DKMTQueryAdapterInfo, D3DKMTCreateDevice,
        D3DKMTCreateContext, D3DKMTCreateAllocation, D3DKMTDestroyAllocation2,
        D3DKMTDestroyContext, D3DKMTDestroyDevice, D3DKMTCloseAdapter,
        D3DKMTRender, D3DKMTSignalSynchronizationObjectFromGpu2, D3DKMTLock, D3DKMTUnlock
    };
    return calls;
#endif
}

template <typename T>
static T *allocate_vulkan_object(const VkAllocationCallbacks *allocator,
    VkSystemAllocationScope scope)
{
    void *storage = allocator
        ? allocator->pfnAllocation(allocator->pUserData, sizeof(T), alignof(T), scope)
        : std::malloc(sizeof(T));
    return storage ? new (storage) T{} : nullptr;
}

template <typename T>
static void free_vulkan_object(T *object, const VkAllocationCallbacks &allocator)
{
    if (!object) return;
    const auto free_callback = allocator.pfnFree;
    void *const user_data = allocator.pUserData;
    object->~T();
    if (free_callback) free_callback(user_data, object);
    else std::free(object);
}

static bool valid_object_allocator(const VkAllocationCallbacks *allocator)
{
    return !allocator || (allocator->pfnAllocation && allocator->pfnFree);
}

static void unlink_memory(VkDevice device, VkDeviceMemory memory)
{
    if (!device || !memory) return;
    auto **link = &device->memories;
    while (*link && *link != memory) link = &(*link)->next;
    if (*link == memory) *link = memory->next;
    memory->next = nullptr;
}

static void release_memory_object(VkDeviceMemory memory)
{
    if (!memory) return;
    if (memory->owner) {
        VkDevice device = memory->owner;
        unlink_memory(device, memory);
        if (memory->committed_size <= device->allocated_memory_bytes)
            device->allocated_memory_bytes -= memory->committed_size;
        else
            device->allocated_memory_bytes = 0;
        if (!memory->freed && device->memory_allocation_count)
            --device->memory_allocation_count;
    }
    if (memory->backing && memory->owns_backing)
        VirtualFree(memory->backing, 0, MEM_RELEASE);
    free_vulkan_object(memory, memory->allocator);
}

static void release_memory_if_unused(VkDeviceMemory memory)
{
    if (!memory || !memory->freed || memory->buffer_refs) return;
    if (memory->owner) unlink_memory(memory->owner, memory);
    release_memory_object(memory);
}

static void release_buffer_object(VkBuffer buffer)
{
    if (!buffer) return;
    VkDeviceMemory memory = buffer->memory;
    if (memory && memory->buffer_refs) --memory->buffer_refs;
    const VkAllocationCallbacks allocator = buffer->allocator;
    free_vulkan_object(buffer, allocator);
    release_memory_if_unused(memory);
}

static void retry_pending_buffer_destroys(osvgpu_transfer_owner *owner)
{
    if (!owner) return;
    auto **link = &owner->pending_buffers;
    while (*link) {
        VkBuffer buffer = *link;
        const NTSTATUS status = osvgpu_destroy_wddm_buffer(owner->backend.device,
            buffer->allocation, transfer_calls());
        if (status != STATUS_SUCCESS) {
            link = &buffer->next;
            continue;
        }
        *link = buffer->next;
        buffer->allocation = 0;
        release_buffer_object(buffer);
    }
}

static void retry_device_buffer_destroys(VkDevice device)
{
    auto **link = &device->owned_buffers;
    while (*link) {
        VkBuffer buffer = *link;
        if (!buffer->destroy_requested || !buffer->allocation) {
            link = &buffer->next;
            continue;
        }
        const NTSTATUS status = osvgpu_destroy_wddm_buffer(
            device->transfer->backend.device, buffer->allocation, transfer_calls());
        if (status != STATUS_SUCCESS) {
            link = &buffer->next;
            continue;
        }
        *link = buffer->next;
        buffer->allocation = 0;
        buffer->live = false;
        release_buffer_object(buffer);
    }
}

static void retry_pending_transfers()
{
    AcquireSRWLockExclusive(&pending_transfer_lock);
    auto **link = &pending_transfers;
    while (*link) {
        auto *owner = *link;
        retry_pending_buffer_destroys(owner);
        if (!owner->pending_buffers)
            osvgpu_cleanup_wddm_probe(owner->backend, transfer_calls());
        if (owner->backend.pending() || owner->pending_buffers) {
            link = &owner->next;
        } else {
            *link = owner->next;
            std::free(owner);
        }
    }
    ReleaseSRWLockExclusive(&pending_transfer_lock);
}

static void retire_transfer(osvgpu_transfer_owner *owner)
{
    if (!owner) return;
    retry_pending_buffer_destroys(owner);
    if (!owner->pending_buffers)
        osvgpu_cleanup_wddm_probe(owner->backend, transfer_calls());
    if (!owner->backend.pending() && !owner->pending_buffers) {
        std::free(owner);
        return;
    }
    // A failed teardown survives the Vulkan handle and its caller allocator.
    // create_device retained the ICD before any KMT handle could open.
    AcquireSRWLockExclusive(&pending_transfer_lock);
    owner->next = pending_transfers;
    pending_transfers = owner;
    ReleaseSRWLockExclusive(&pending_transfer_lock);
}
#endif

// Interface 6 introduces the Windows LUID callback. Interface 7 also
// permits discovery of the loader ABI functions through ICD GIPA.
#ifdef _WIN32
static constexpr uint32_t min_interface = 6;
#else
static constexpr uint32_t min_interface = 5;
#endif
static constexpr uint32_t max_interface = 7;
static constexpr VkDeviceSize osvgpu_memory_heap_bytes = 64ull * 1024ull * 1024ull;
static constexpr VkDeviceSize osvgpu_page_bytes = 4096;
static constexpr uint32_t osvgpu_max_memory_allocations = 64;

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
    set_loader_magic_value(&instance->controlled_physical);
    instance->controlled_physical.instance = instance;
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
#ifndef OSVGPU_WDDM_FIXTURE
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
#endif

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
    if (!instance || !count) return VK_ERROR_INITIALIZATION_FAILED;
#ifdef OSVGPU_WDDM_FIXTURE
    if (!fixture_wddm_candidate(luid)) { *count = 0; return VK_SUCCESS; }
    // The controlled adapter becomes visible only after the exact transfer
    // backend has submitted and read back a copy through the KMT queue.
    osvgpu_wddm_probe_state probe{};
    if (osvgpu_probe_wddm_queue(luid, probe, transfer_calls()) != STATUS_SUCCESS) {
        *count = 0;
        return VK_SUCCESS;
    }
    instance->controlled_physical.luid = luid;
    if (!devices) { *count = 1; return VK_SUCCESS; }
    if (!*count) return VK_INCOMPLETE;
    devices[0] = &instance->controlled_physical;
    *count = 1;
    return VK_SUCCESS;
#else
    (void)devices;
    if (auto *candidate = find_wddm_candidate(instance->factory, luid))
        candidate->Release();
    return enumerate_physical_devices(instance, count, devices);
#endif
}
#endif

// Loaders resolve these core commands when creating an instance. An application
// cannot reach them with a valid handle until enumeration publishes a device.
static VKAPI_ATTR void VKAPI_CALL get_features(VkPhysicalDevice, VkPhysicalDeviceFeatures *out)
{
    *out = {};
}

static VKAPI_ATTR void VKAPI_CALL get_properties(VkPhysicalDevice physical, VkPhysicalDeviceProperties *out)
{
    *out = {};
#ifdef _WIN32
    if (physical && physical->instance &&
        physical == &physical->instance->controlled_physical) {
        out->apiVersion = VK_API_VERSION_1_0;
        out->driverVersion = 1;
        out->vendorID = 0x10de;
        out->deviceID = 0x26b1;
        out->deviceType = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
        std::strcpy(out->deviceName, "Open Source vGPU controlled transfer fixture");
        out->limits.maxMemoryAllocationCount = osvgpu_max_memory_allocations;
        out->limits.minMemoryMapAlignment = 64;
        out->limits.nonCoherentAtomSize = 1;
    }
#else
    (void)physical;
#endif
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
    VkPhysicalDevice physical, uint32_t *count, VkQueueFamilyProperties *out)
{
#if defined(_WIN32) && defined(OSVGPU_WDDM_FIXTURE)
    if (physical && physical == &physical->instance->controlled_physical) {
        if (!out) { *count = 1; return; }
        if (!*count) return;
        out[0] = {};
        out[0].queueFlags = VK_QUEUE_TRANSFER_BIT;
        out[0].queueCount = 1;
        out[0].minImageTransferGranularity = {1, 1, 1};
        *count = 1;
        return;
    }
#else
    (void)physical; (void)out;
#endif
    *count = 0;
}

static VKAPI_ATTR void VKAPI_CALL get_memory_properties(
    VkPhysicalDevice physical, VkPhysicalDeviceMemoryProperties *out)
{
    *out = {};
#ifdef _WIN32
    if (physical && physical->instance &&
        physical == &physical->instance->controlled_physical) {
        out->memoryTypeCount = 1;
        out->memoryTypes[0].propertyFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
            VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        out->memoryTypes[0].heapIndex = 0;
        out->memoryHeapCount = 1;
        out->memoryHeaps[0].size = osvgpu_memory_heap_bytes;
        out->memoryHeaps[0].flags = 0;
    }
#else
    (void)physical;
#endif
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

#ifdef _WIN32
static VKAPI_ATTR void VKAPI_CALL get_device_queue(VkDevice device,
    uint32_t family, uint32_t index, VkQueue *out)
{
    if (!out) return;
    *out = device && family == 0 && index == 0 ? &device->queue : VK_NULL_HANDLE;
}

static VKAPI_ATTR void VKAPI_CALL get_device_queue2(VkDevice device,
    const VkDeviceQueueInfo2 *info, VkQueue *out)
{
    if (!out) return;
    *out = VK_NULL_HANDLE;
    if (info && info->sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2 &&
        !info->pNext && !info->flags)
        get_device_queue(device, info->queueFamilyIndex, info->queueIndex, out);
}

static VkFence find_fence(VkDevice device, VkFence fence)
{
    for (VkFence item = device ? device->fences : nullptr; item; item = item->next)
        if (item == fence) return item;
    return nullptr;
}

static VkSemaphore find_semaphore(VkDevice device, VkSemaphore semaphore)
{
    for (VkSemaphore item = device ? device->semaphores : nullptr;
         item; item = item->next)
        if (item == semaphore) return item;
    return nullptr;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_fence(VkDevice device,
    const VkFenceCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkFence *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_FENCE_CREATE_INFO ||
        info->pNext || (info->flags & ~VK_FENCE_CREATE_SIGNALED_BIT) ||
        !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *fence = allocate_vulkan_object<VkFence_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!fence) return VK_ERROR_OUT_OF_HOST_MEMORY;
    fence->owner = device;
    fence->signaled = (info->flags & VK_FENCE_CREATE_SIGNALED_BIT) != 0;
    if (allocator) fence->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    fence->next = device->fences;
    device->fences = fence;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = fence;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_fence(VkDevice device, VkFence fence,
    const VkAllocationCallbacks *)
{
    if (!device || !fence) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkFence found = find_fence(device, fence);
    if (!found || found->in_flight) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->fences;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    free_vulkan_object(found, found->allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_fence_status(VkDevice device, VkFence fence)
{
    if (!device || !fence) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockShared(&device->sync_lock);
    VkFence found = find_fence(device, fence);
    const VkResult status = !found ? VK_ERROR_INITIALIZATION_FAILED :
        found->signaled ? VK_SUCCESS :
        device->lost ? VK_ERROR_DEVICE_LOST : VK_NOT_READY;
    ReleaseSRWLockShared(&device->sync_lock);
    return status;
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_fences(VkDevice device,
    uint32_t count, const VkFence *fences)
{
    if (!device || !count || !fences) return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (uint32_t i = 0; i < count; ++i) {
        VkFence fence = find_fence(device, fences[i]);
        if (!fence || fence->in_flight) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    for (uint32_t i = 0; i < count; ++i)
        find_fence(device, fences[i])->signaled = false;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static bool fence_wait_condition(VkDevice device, uint32_t count,
    const VkFence *fences, bool wait_all)
{
    uint32_t signaled = 0;
    for (uint32_t i = 0; i < count; ++i)
        if (find_fence(device, fences[i])->signaled) ++signaled;
    return wait_all ? signaled == count : signaled != 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL wait_for_fences(VkDevice device,
    uint32_t count, const VkFence *fences, VkBool32 wait_all, uint64_t timeout_ns)
{
    if (!device || !count || !fences ||
        (wait_all != VK_FALSE && wait_all != VK_TRUE))
        return VK_ERROR_INITIALIZATION_FAILED;
    AcquireSRWLockExclusive(&device->sync_lock);
    for (uint32_t i = 0; i < count; ++i) {
        if (!find_fence(device, fences[i])) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    if (fence_wait_condition(device, count, fences, wait_all == VK_TRUE)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_SUCCESS;
    }
    if (device->lost) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
    if (!timeout_ns) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_TIMEOUT;
    }
    const bool infinite = timeout_ns == UINT64_MAX;
    const ULONGLONG start_ms = GetTickCount64();
    for (;;) {
        DWORD wait_ms = INFINITE;
        if (!infinite) {
            const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
            if (elapsed_ms > timeout_ns / 1000000ull) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
            const uint64_t elapsed_ns = static_cast<uint64_t>(elapsed_ms) * 1000000ull;
            const uint64_t remaining_ns = timeout_ns - elapsed_ns;
            if (!remaining_ns) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
            uint64_t remaining_ms = remaining_ns / 1000000ull +
                ((remaining_ns % 1000000ull) != 0);
            if (!remaining_ms) remaining_ms = 1;
            if (remaining_ms >= INFINITE) remaining_ms = INFINITE - 1u;
            wait_ms = static_cast<DWORD>(remaining_ms);
        }
        const BOOL awakened = SleepConditionVariableSRW(&device->sync_changed,
            &device->sync_lock, wait_ms, 0);
        const DWORD error = awakened ? ERROR_SUCCESS : GetLastError();
        if (!awakened && error != ERROR_TIMEOUT) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_UNKNOWN;
        }
        if (fence_wait_condition(device, count, fences, wait_all == VK_TRUE)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_SUCCESS;
        }
        if (device->lost) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_DEVICE_LOST;
        }
        if (!awakened && !infinite) {
            const ULONGLONG elapsed_ms = GetTickCount64() - start_ms;
            if (elapsed_ms > timeout_ns / 1000000ull ||
                static_cast<uint64_t>(elapsed_ms) * 1000000ull >= timeout_ns) {
                ReleaseSRWLockExclusive(&device->sync_lock);
                return VK_TIMEOUT;
            }
        }
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL create_semaphore(VkDevice device,
    const VkSemaphoreCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkSemaphore *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO ||
        info->pNext || info->flags || !valid_object_allocator(allocator))
        return VK_ERROR_INITIALIZATION_FAILED;
    auto *semaphore = allocate_vulkan_object<VkSemaphore_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!semaphore) return VK_ERROR_OUT_OF_HOST_MEMORY;
    semaphore->owner = device;
    if (allocator) semaphore->allocator = *allocator;
    AcquireSRWLockExclusive(&device->sync_lock);
    semaphore->next = device->semaphores;
    device->semaphores = semaphore;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = semaphore;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_semaphore(VkDevice device,
    VkSemaphore semaphore, const VkAllocationCallbacks *)
{
    if (!device || !semaphore) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkSemaphore found = find_semaphore(device, semaphore);
    if (!found || found->reserved) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return;
    }
    auto **link = &device->semaphores;
    while (*link != found) link = &(*link)->next;
    *link = found->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    free_vulkan_object(found, found->allocator);
}

static bool transfer_wait_stage_mask_valid(VkPipelineStageFlags stages)
{
    constexpr VkPipelineStageFlags supported = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT |
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    return stages && (stages & ~supported) == 0;
}

static void release_submit_reservations(VkDevice device, uint32_t count,
    const VkSubmitInfo *submits)
{
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        for (uint32_t j = 0; batch.pWaitSemaphores &&
             j < batch.waitSemaphoreCount; ++j) {
            VkSemaphore semaphore = find_semaphore(device, batch.pWaitSemaphores[j]);
            if (semaphore) {
                semaphore->reserved = false;
                semaphore->planning = false;
            }
        }
        for (uint32_t j = 0; batch.pSignalSemaphores &&
             j < batch.signalSemaphoreCount; ++j) {
            VkSemaphore semaphore = find_semaphore(device, batch.pSignalSemaphores[j]);
            if (semaphore) {
                semaphore->reserved = false;
                semaphore->planning = false;
            }
        }
    }
}

static bool reserve_planned_semaphore(VkDevice device, VkSemaphore handle,
    VkSemaphore &semaphore)
{
    semaphore = find_semaphore(device, handle);
    if (!semaphore) return false;
    if (!semaphore->reserved) {
        semaphore->reserved = true;
        semaphore->planning = true;
        semaphore->planned_signaled = semaphore->signaled;
    } else if (!semaphore->planning) {
        return false;
    }
    return true;
}

// The transfer backend waits for its completion event before a successful
// QueueSubmit returns. With one externally synchronized queue, no work remains
// for an idle call to drain; a failed submission permanently loses this device.
static VKAPI_ATTR VkResult VKAPI_CALL queue_wait_idle(VkQueue queue)
{
    if (!queue || !queue->owner || queue != &queue->owner->queue)
        return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice device = queue->owner;
    AcquireSRWLockExclusive(&device->sync_lock);
    while (device->queue_busy && !device->lost) {
        if (!SleepConditionVariableSRW(&device->sync_changed,
                &device->sync_lock, INFINITE, 0)) {
            ReleaseSRWLockExclusive(&device->sync_lock);
            return VK_ERROR_UNKNOWN;
        }
    }
    const VkResult result = device->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL device_wait_idle(VkDevice device)
{
    if (!device) return VK_ERROR_INITIALIZATION_FAILED;
    return queue_wait_idle(&device->queue);
}

static bool round_buffer_requirements(VkDeviceSize size, VkDeviceSize &rounded)
{
    if (!size || size > osvgpu_wddm_max_buffer_bytes ||
        size > UINT64_MAX - (osvgpu_page_bytes - 1))
        return false;
    rounded = (size + osvgpu_page_bytes - 1) & ~(osvgpu_page_bytes - 1);
    return rounded <= osvgpu_wddm_max_buffer_bytes;
}

static void unlink_buffer(VkDevice device, VkBuffer buffer)
{
    auto **link = &device->owned_buffers;
    while (*link && *link != buffer) link = &(*link)->next;
    if (*link == buffer) *link = buffer->next;
    buffer->next = nullptr;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_buffer(VkDevice device,
    const VkBufferCreateInfo *info, const VkAllocationCallbacks *allocator, VkBuffer *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    VkDeviceSize requirements_size = 0;
    const VkBufferUsageFlags supported = VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO ||
        info->pNext || info->flags || !valid_object_allocator(allocator) ||
        info->sharingMode != VK_SHARING_MODE_EXCLUSIVE || info->queueFamilyIndexCount ||
        info->pQueueFamilyIndices || !info->usage || (info->usage & ~supported))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (!round_buffer_requirements(info->size, requirements_size))
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto *buffer = allocate_vulkan_object<VkBuffer_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!buffer) return VK_ERROR_OUT_OF_HOST_MEMORY;
    buffer->owner = device;
    buffer->slot = UINT32_MAX;
    buffer->size = info->size;
    buffer->usage = info->usage;
    buffer->live = true;
    if (allocator) buffer->allocator = *allocator;
    buffer->next = device->owned_buffers;
    device->owned_buffers = buffer;
    *out = buffer;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL get_buffer_memory_requirements(VkDevice device,
    VkBuffer buffer, VkMemoryRequirements *out)
{
    if (!out) return;
    *out = {};
    VkDeviceSize rounded = 0;
    if (!device || !buffer || buffer->owner != device || !buffer->live ||
        !round_buffer_requirements(buffer->size, rounded))
        return;
    out->size = rounded;
    out->alignment = osvgpu_page_bytes;
    out->memoryTypeBits = 1u;
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_memory(VkDevice device,
    const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *allocator,
    VkDeviceMemory *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO ||
        info->pNext || info->memoryTypeIndex != 0 || !info->allocationSize ||
        !valid_object_allocator(allocator))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    const VkDeviceSize committed = (info->allocationSize + osvgpu_page_bytes - 1) &
        ~(osvgpu_page_bytes - 1);
    if (committed < info->allocationSize || committed > osvgpu_memory_heap_bytes ||
        device->memory_allocation_count >= osvgpu_max_memory_allocations ||
        committed > osvgpu_memory_heap_bytes - device->allocated_memory_bytes)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    auto *memory = allocate_vulkan_object<VkDeviceMemory_T>(allocator,
        VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!memory) return VK_ERROR_OUT_OF_HOST_MEMORY;
    memory->allocator = {};
    memory->backing = VirtualAlloc(nullptr, static_cast<SIZE_T>(committed),
        MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!memory->backing) {
        VkAllocationCallbacks saved{};
        if (allocator) saved = *allocator;
        free_vulkan_object(memory, saved);
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    memory->owner = device;
    memory->owns_backing = true;
    memory->size = info->allocationSize;
    memory->committed_size = committed;
    if (allocator) memory->allocator = *allocator;
    memory->next = device->memories;
    device->memories = memory;
    ++device->memory_allocation_count;
    device->allocated_memory_bytes += committed;
    *out = memory;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL bind_buffer_memory(VkDevice device,
    VkBuffer buffer, VkDeviceMemory memory, VkDeviceSize offset)
{
    if (!device || !buffer || !memory || buffer->owner != device ||
        memory->owner != device || !buffer->live || buffer->destroy_requested ||
        buffer->memory || memory->freed || (offset & (osvgpu_page_bytes - 1)))
        return VK_ERROR_MEMORY_MAP_FAILED;
    VkDeviceSize requirements_size = 0;
    if (!round_buffer_requirements(buffer->size, requirements_size) ||
        offset > memory->size || requirements_size > memory->size - offset)
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    if (memory->buffer_refs >= osvgpu_max_memory_allocations)
        return VK_ERROR_TOO_MANY_OBJECTS;
    const auto *base = static_cast<const unsigned char *>(memory->backing);
    void *backing = const_cast<unsigned char *>(base + offset);
    D3DKMT_HANDLE allocation = 0;
    bool owned = false;
    const NTSTATUS status = osvgpu_create_wddm_buffer(device->transfer->backend.device,
        backing, static_cast<UINT>(requirements_size), allocation, owned, transfer_calls());
    if (status != STATUS_SUCCESS || !owned || !allocation) {
        if (owned && allocation) {
            const NTSTATUS cleanup = osvgpu_destroy_wddm_buffer(
                device->transfer->backend.device, allocation, transfer_calls());
            if (cleanup != STATUS_SUCCESS) {
                buffer->memory = memory;
                buffer->memory_offset = offset;
                buffer->allocation = allocation;
                buffer->destroy_requested = true;
                ++memory->buffer_refs;
            }
        }
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    buffer->memory = memory;
    buffer->memory_offset = offset;
    buffer->allocation = allocation;
    ++memory->buffer_refs;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL free_memory(VkDevice device, VkDeviceMemory memory,
    const VkAllocationCallbacks *)
{
    if (!device || !memory || memory->owner != device || memory->freed) return;
    memory->freed = true;
    memory->mapped = false;
    memory->mapped_offset = memory->mapped_size = 0;
    if (device->memory_allocation_count) --device->memory_allocation_count;
    release_memory_if_unused(memory);
}

static VKAPI_ATTR VkResult VKAPI_CALL map_memory(VkDevice device, VkDeviceMemory memory,
    VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void **out)
{
    if (!out) return VK_ERROR_MEMORY_MAP_FAILED;
    *out = nullptr;
    if (!device || !memory || memory->owner != device || memory->freed ||
        memory->mapped || flags || offset >= memory->size || !size)
        return VK_ERROR_MEMORY_MAP_FAILED;
    const VkDeviceSize resolved = size == VK_WHOLE_SIZE ? memory->size - offset : size;
    if (!resolved || resolved > memory->size - offset)
        return VK_ERROR_MEMORY_MAP_FAILED;
    memory->mapped = true;
    memory->mapped_offset = offset;
    memory->mapped_size = resolved;
    *out = static_cast<unsigned char *>(memory->backing) + offset;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL unmap_memory(VkDevice device, VkDeviceMemory memory)
{
    if (!device || !memory || memory->owner != device || !memory->mapped) return;
    memory->mapped = false;
    memory->mapped_offset = memory->mapped_size = 0;
}

static VkResult validate_mapped_ranges(VkDevice device, uint32_t count,
    const VkMappedMemoryRange *ranges)
{
    if (count && !ranges) return VK_ERROR_MEMORY_MAP_FAILED;
    for (uint32_t i = 0; i < count; ++i) {
        const auto &range = ranges[i];
        if (range.sType != VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE || range.pNext ||
            !range.memory || range.memory->owner != device || range.memory->freed ||
            !range.memory->mapped || range.offset > range.memory->size)
            return VK_ERROR_MEMORY_MAP_FAILED;
        const VkDeviceSize size = range.size == VK_WHOLE_SIZE ?
            range.memory->size - range.offset : range.size;
        const VkDeviceSize mapped_end = range.memory->mapped_offset + range.memory->mapped_size;
        if (!size || size > range.memory->size - range.offset ||
            range.offset < range.memory->mapped_offset || range.offset > mapped_end ||
            size > mapped_end - range.offset)
            return VK_ERROR_MEMORY_MAP_FAILED;
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL flush_mapped_ranges(VkDevice device,
    uint32_t count, const VkMappedMemoryRange *ranges)
{
    if (!device) return VK_ERROR_MEMORY_MAP_FAILED;
    return validate_mapped_ranges(device, count, ranges);
}

static VKAPI_ATTR VkResult VKAPI_CALL invalidate_mapped_ranges(VkDevice device,
    uint32_t count, const VkMappedMemoryRange *ranges)
{
    if (!device) return VK_ERROR_MEMORY_MAP_FAILED;
    return validate_mapped_ranges(device, count, ranges);
}

static VKAPI_ATTR void VKAPI_CALL destroy_buffer(VkDevice device, VkBuffer buffer,
    const VkAllocationCallbacks *)
{
    if (!device || !buffer || buffer->owner != device || !buffer->live ||
        buffer->destroy_requested)
        return;
    if (buffer->allocation) {
        const NTSTATUS status = osvgpu_destroy_wddm_buffer(
            device->transfer->backend.device, buffer->allocation, transfer_calls());
        if (status != STATUS_SUCCESS) {
            buffer->destroy_requested = true;
            return;
        }
        buffer->allocation = 0;
    }
    buffer->live = false;
    unlink_buffer(device, buffer);
    release_buffer_object(buffer);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_command_pool(VkDevice device,
    const VkCommandPoolCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkCommandPool *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO ||
        info->pNext || (info->flags & ~VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT) ||
        info->queueFamilyIndex || allocator ||
        device->command_pool.live)
        return VK_ERROR_INITIALIZATION_FAILED;
    device->command_pool = {device, true, info->flags};
    *out = &device->command_pool;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_command_pool(VkDevice device,
    VkCommandPool pool, const VkAllocationCallbacks *)
{
    if (device && pool == &device->command_pool) {
        if (device->command_buffer.live) {
            auto *copy = device->command_buffer.copies;
            while (copy) {
                auto *next = copy->next;
                std::free(copy->regions);
                std::free(copy);
                copy = next;
            }
        }
        device->command_buffer = {};
        device->command_pool.live = false;
    }
}

static VKAPI_ATTR VkResult VKAPI_CALL allocate_command_buffers(VkDevice device,
    const VkCommandBufferAllocateInfo *info, VkCommandBuffer *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO ||
        info->pNext || info->commandPool != &device->command_pool ||
        !device->command_pool.live || info->level != VK_COMMAND_BUFFER_LEVEL_PRIMARY ||
        info->commandBufferCount != 1 || device->command_buffer.live)
        return VK_ERROR_INITIALIZATION_FAILED;
    device->command_buffer = {};
    set_loader_magic_value(&device->command_buffer);
    device->command_buffer.owner = device;
    device->command_buffer.live = true;
    *out = &device->command_buffer;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL free_command_buffers(VkDevice device,
    VkCommandPool pool, uint32_t count, const VkCommandBuffer *buffers)
{
    if (!device || pool != &device->command_pool || !pool->live || !buffers)
        return;
    // The current profile has one live primary buffer, but valid free arrays
    // may place that handle anywhere among null entries.
    for (uint32_t i = 0; i < count; ++i)
        if (buffers[i] == &device->command_buffer) {
            auto *copy = device->command_buffer.copies;
            while (copy) {
                auto *next = copy->next;
                std::free(copy->regions);
                std::free(copy);
                copy = next;
            }
            device->command_buffer = {};
        }
}

// Reset command contents without changing the live handle or loader-owned
// dispatch prefix. This backend's successful submissions complete synchronously;
// Vulkan requires external host synchronization and no pending buffers here.
static void reset_recording(VkCommandBuffer_T &buffer)
{
    auto *copy = buffer.copies;
    while (copy) {
        auto *next = copy->next;
        std::free(copy->regions);
        std::free(copy);
        copy = next;
    }
    const VK_LOADER_DATA loader = buffer.loader;
    VkDevice owner = buffer.owner;
    buffer = {};
    buffer.loader = loader;
    buffer.owner = owner;
    buffer.live = true;
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_command_pool(VkDevice device,
    VkCommandPool pool, VkCommandPoolResetFlags flags)
{
    if (!device || pool != &device->command_pool || !pool->live ||
        (flags & ~VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT))
        return VK_ERROR_UNKNOWN;
    if (device->command_buffer.live)
        reset_recording(device->command_buffer);
    // Recordings use inline storage; no dynamic pool resources need releasing.
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL reset_command_buffer(VkCommandBuffer buffer,
    VkCommandBufferResetFlags flags)
{
    if (!buffer || !buffer->live || !buffer->owner ||
        buffer != &buffer->owner->command_buffer ||
        !buffer->owner->command_pool.live ||
        !(buffer->owner->command_pool.flags & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT) ||
        (flags & ~VK_COMMAND_BUFFER_RESET_RELEASE_RESOURCES_BIT))
        return VK_ERROR_UNKNOWN;
    reset_recording(*buffer);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL begin_command_buffer(VkCommandBuffer buffer,
    const VkCommandBufferBeginInfo *info)
{
    if (!buffer || !buffer->live || !info ||
        info->sType != VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO || info->pNext ||
        info->flags || info->pInheritanceInfo ||
        buffer->state == osvgpu_command_state::recording ||
        (buffer->state != osvgpu_command_state::initial &&
         !(buffer->owner->command_pool.flags & VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT)))
        return VK_ERROR_INITIALIZATION_FAILED;
    buffer->state = osvgpu_command_state::recording;
    buffer->bad_command = false;
    buffer->copies = nullptr;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_buffer(VkCommandBuffer buffer,
    VkBuffer source, VkBuffer destination, uint32_t count, const VkBufferCopy *regions)
{
    if (!buffer || !buffer->live || buffer->state != osvgpu_command_state::recording ||
        !source || !destination || !regions || !count || source->owner != buffer->owner ||
        destination->owner != buffer->owner || !source->live || !destination->live ||
        source->destroy_requested || destination->destroy_requested ||
        !(source->usage & VK_BUFFER_USAGE_TRANSFER_SRC_BIT) ||
        !(destination->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &region = regions[i];
        if (!region.size || region.srcOffset >= source->size ||
            region.dstOffset >= destination->size ||
            region.size > source->size - region.srcOffset ||
            region.size > destination->size - region.dstOffset) {
            buffer->bad_command = true;
            return;
        }
        if (source->memory && source->memory == destination->memory) {
            const VkDeviceSize source_begin = source->memory_offset + region.srcOffset;
            const VkDeviceSize destination_begin = destination->memory_offset + region.dstOffset;
            if (source_begin < destination_begin + region.size &&
                destination_begin < source_begin + region.size) {
                buffer->bad_command = true;
                return;
            }
        }
        for (uint32_t j = 0; j < i; ++j) {
            const auto &prior = regions[j];
            if (region.dstOffset < prior.dstOffset + prior.size &&
                prior.dstOffset < region.dstOffset + region.size) {
                buffer->bad_command = true;
                return;
            }
        }
    }
    if (count > SIZE_MAX / sizeof(VkBufferCopy)) {
        buffer->bad_command = true;
        return;
    }
    auto *record = static_cast<VkRecordedCopy *>(std::malloc(sizeof(VkRecordedCopy)));
    auto *saved_regions = static_cast<VkBufferCopy *>(
        std::malloc(static_cast<size_t>(count) * sizeof(VkBufferCopy)));
    if (!record || !saved_regions) {
        std::free(record);
        std::free(saved_regions);
        buffer->bad_command = true;
        return;
    }
    std::memcpy(saved_regions, regions, static_cast<size_t>(count) * sizeof(VkBufferCopy));
    *record = {nullptr, source, destination, count, saved_regions};
    auto **tail = &buffer->copies;
    while (*tail) tail = &(*tail)->next;
    *tail = record;
}

static VKAPI_ATTR VkResult VKAPI_CALL end_command_buffer(VkCommandBuffer buffer)
{
    if (!buffer || !buffer->live || buffer->state != osvgpu_command_state::recording)
        return VK_ERROR_INITIALIZATION_FAILED;
    buffer->state = !buffer->bad_command ?
        osvgpu_command_state::executable : osvgpu_command_state::invalid;
    return buffer->state == osvgpu_command_state::executable ?
        VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED;
}

static VKAPI_ATTR VkResult VKAPI_CALL queue_submit(VkQueue queue, uint32_t count,
    const VkSubmitInfo *submits, VkFence fence)
{
    if (!queue || !queue->owner || (count && !submits))
        return VK_ERROR_INITIALIZATION_FAILED;
    VkDevice device = queue->owner;
    retry_device_buffer_destroys(device);

    AcquireSRWLockExclusive(&device->sync_lock);
    if (device->lost) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_DEVICE_LOST;
    }
    if (device->queue_busy) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    device->queue_busy = true;
    bool valid = true;
    VkFence submit_fence = VK_NULL_HANDLE;
    if (fence) {
        submit_fence = find_fence(device, fence);
        if (!submit_fence || submit_fence->signaled || submit_fence->in_flight)
            valid = false;
    }

    // Model each batch's binary-semaphore operation order before touching GPU
    // state. This accepts a signal in an earlier batch followed by a wait in a
    // later batch, while ensuring every wait has one available prior signal.
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        if (batch.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO || batch.pNext ||
            (batch.waitSemaphoreCount &&
                (!batch.pWaitSemaphores || !batch.pWaitDstStageMask)) ||
            (batch.signalSemaphoreCount && !batch.pSignalSemaphores) ||
            (batch.commandBufferCount && !batch.pCommandBuffers)) {
            valid = false;
            break;
        }
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j) {
            VkSemaphore semaphore = nullptr;
            if (!transfer_wait_stage_mask_valid(batch.pWaitDstStageMask[j]) ||
                !reserve_planned_semaphore(device, batch.pWaitSemaphores[j], semaphore) ||
                !semaphore->planned_signaled) {
                valid = false;
                break;
            }
            semaphore->planned_signaled = false;
        }
        if (!valid) break;
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j) {
            VkSemaphore semaphore = nullptr;
            if (!reserve_planned_semaphore(device, batch.pSignalSemaphores[j], semaphore) ||
                semaphore->planned_signaled) {
                valid = false;
                break;
            }
            semaphore->planned_signaled = true;
        }
        if (!valid) break;
        for (uint32_t j = 0; j < batch.commandBufferCount; ++j) {
            auto *buffer = batch.pCommandBuffers[j];
            if (!buffer || buffer != &device->command_buffer || !buffer->live ||
                buffer->state != osvgpu_command_state::executable)
            {
                valid = false;
                break;
            }
            for (auto *copy = buffer->copies; copy; copy = copy->next) {
                if (!copy->source || !copy->destination || !copy->source->live ||
                    !copy->destination->live || copy->source->destroy_requested ||
                    copy->destination->destroy_requested || !copy->source->memory ||
                    !copy->destination->memory || copy->source->memory->freed ||
                    copy->destination->memory->freed || !copy->source->allocation ||
                    !copy->destination->allocation)
                {
                    valid = false;
                    break;
                }
                for (uint32_t a = 0; a < copy->region_count; ++a) {
                    const auto &region = copy->regions[a];
                    if (copy->source->memory == copy->destination->memory) {
                        const VkDeviceSize source_begin = copy->source->memory_offset + region.srcOffset;
                        const VkDeviceSize destination_begin = copy->destination->memory_offset + region.dstOffset;
                        if (source_begin < destination_begin + region.size &&
                            destination_begin < source_begin + region.size) {
                            valid = false;
                            break;
                        }
                    }
                }
                if (!valid) break;
            }
            if (!valid) break;
        }
        if (!valid) break;
    }
    if (!valid) {
        release_submit_reservations(device, count, submits);
        device->queue_busy = false;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    if (submit_fence) submit_fence->in_flight = true;
    ReleaseSRWLockExclusive(&device->sync_lock);

    // The WDDM helper returns only after its D3DKMT CPU event is observed, so
    // each batch's wait, commands, and signals can be committed in order. A
    // transport failure after work may have started is sticky device loss.
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        AcquireSRWLockExclusive(&device->sync_lock);
        for (uint32_t j = 0; j < batch.waitSemaphoreCount; ++j)
            find_semaphore(device, batch.pWaitSemaphores[j])->signaled = false;
        ReleaseSRWLockExclusive(&device->sync_lock);

        for (uint32_t j = 0; j < batch.commandBufferCount; ++j) {
            auto *buffer = batch.pCommandBuffers[j];
            for (auto *copy = buffer->copies; copy; copy = copy->next) {
                for (uint32_t r = 0; r < copy->region_count; ++r) {
                    const auto &region = copy->regions[r];
                    VkDeviceSize completed = 0;
                    while (completed < region.size) {
                        const VkDeviceSize left = region.size - completed;
                        const UINT chunk = static_cast<UINT>(left > 65472 ? 65472 : left);
                        const VkDeviceSize source_offset = region.srcOffset + completed;
                        const VkDeviceSize destination_offset = region.dstOffset + completed;
                        if (source_offset > UINT_MAX || destination_offset > UINT_MAX) {
                            AcquireSRWLockExclusive(&device->sync_lock);
                            device->lost = true;
                            if (submit_fence) submit_fence->in_flight = false;
                            release_submit_reservations(device, count, submits);
                            device->queue_busy = false;
                            WakeAllConditionVariable(&device->sync_changed);
                            ReleaseSRWLockExclusive(&device->sync_lock);
                            return VK_ERROR_DEVICE_LOST;
                        }
                        const NTSTATUS status = osvgpu_submit_wddm_buffer_copy(
                            device->transfer->backend, transfer_calls(),
                            copy->source->allocation,
                            static_cast<UINT>(copy->source->size),
                            copy->destination->allocation,
                            static_cast<UINT>(copy->destination->size),
                            static_cast<UINT>(source_offset),
                            static_cast<UINT>(destination_offset), chunk);
                        if (status != STATUS_SUCCESS) {
                            AcquireSRWLockExclusive(&device->sync_lock);
                            device->lost = true;
                            if (submit_fence) submit_fence->in_flight = false;
                            release_submit_reservations(device, count, submits);
                            device->queue_busy = false;
                            WakeAllConditionVariable(&device->sync_changed);
                            ReleaseSRWLockExclusive(&device->sync_lock);
                            return VK_ERROR_DEVICE_LOST;
                        }
                        completed += chunk;
                    }
                }
            }
        }
        AcquireSRWLockExclusive(&device->sync_lock);
        for (uint32_t j = 0; j < batch.signalSemaphoreCount; ++j)
            find_semaphore(device, batch.pSignalSemaphores[j])->signaled = true;
        WakeAllConditionVariable(&device->sync_changed);
        ReleaseSRWLockExclusive(&device->sync_lock);
    }

    AcquireSRWLockExclusive(&device->sync_lock);
    if (submit_fence) {
        submit_fence->signaled = true;
        submit_fence->in_flight = false;
    }
    release_submit_reservations(device, count, submits);
    device->queue_busy = false;
    WakeAllConditionVariable(&device->sync_changed);
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" ICD_EXPORT NTSTATUS osvgpu_vulkan_fixture_attach_buffers(VkDevice device,
    void *source, void *destination, VkBuffer *source_handle, VkBuffer *destination_handle)
{
    if (!device || !source || !destination || !source_handle || !destination_handle ||
        source == destination) return STATUS_INVALID_PARAMETER;
    auto &state = device->transfer->backend;
    if (!state.context || state.buffers[0].backing || state.buffers[1].backing)
        return STATUS_INVALID_PARAMETER;
    state.buffers[0].backing = source;
    state.buffers[1].backing = destination;
    NTSTATUS status = osvgpu_create_probe_buffer(state.device, source,
        state.buffers[0].allocation, state.buffers[0].owned, transfer_calls());
    if (status != STATUS_SUCCESS) return status;
    status = osvgpu_create_probe_buffer(state.device, destination,
        state.buffers[1].allocation, state.buffers[1].owned, transfer_calls());
    if (status != STATUS_SUCCESS) return status;
    device->fixture_memories[0] = {};
    device->fixture_memories[1] = {};
    device->fixture_memories[0].owner = device;
    device->fixture_memories[0].backing = source;
    device->fixture_memories[0].size = osvgpu_probe_buffer_bytes;
    device->fixture_memories[0].buffer_refs = 1;
    device->fixture_memories[1].owner = device;
    device->fixture_memories[1].backing = destination;
    device->fixture_memories[1].size = osvgpu_probe_buffer_bytes;
    device->fixture_memories[1].buffer_refs = 1;
    device->buffers[0] = {};
    device->buffers[0].owner = device;
    device->buffers[0].slot = 0;
    device->buffers[0].memory = &device->fixture_memories[0];
    device->buffers[0].size = osvgpu_probe_buffer_bytes;
    device->buffers[0].usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    device->buffers[0].allocation = state.buffers[0].allocation;
    device->buffers[0].live = true;
    device->buffers[1] = {};
    device->buffers[1].owner = device;
    device->buffers[1].slot = 1;
    device->buffers[1].memory = &device->fixture_memories[1];
    device->buffers[1].size = osvgpu_probe_buffer_bytes;
    device->buffers[1].usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    device->buffers[1].allocation = state.buffers[1].allocation;
    device->buffers[1].live = true;
    *source_handle = &device->buffers[0];
    *destination_handle = &device->buffers[1];
    return STATUS_SUCCESS;
}
#endif

static VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device,
    const VkAllocationCallbacks *)
{
    if (!device) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    VkFence fence = device->fences;
    device->fences = nullptr;
    while (fence) {
        VkFence next = fence->next;
        free_vulkan_object(fence, fence->allocator);
        fence = next;
    }
    VkSemaphore semaphore = device->semaphores;
    device->semaphores = nullptr;
    while (semaphore) {
        VkSemaphore next = semaphore->next;
        free_vulkan_object(semaphore, semaphore->allocator);
        semaphore = next;
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    while (device->owned_buffers) {
        VkBuffer buffer = device->owned_buffers;
        NTSTATUS status = STATUS_SUCCESS;
        if (buffer->allocation)
            status = osvgpu_destroy_wddm_buffer(device->transfer->backend.device,
                buffer->allocation, transfer_calls());
        unlink_buffer(device, buffer);
        if (status == STATUS_SUCCESS) {
            buffer->allocation = 0;
            buffer->live = false;
            release_buffer_object(buffer);
        } else {
            buffer->live = false;
            buffer->destroy_requested = true;
            buffer->owner = nullptr;
            buffer->next = device->transfer->pending_buffers;
            device->transfer->pending_buffers = buffer;
        }
    }
    VkDeviceMemory memory = device->memories;
    device->memories = nullptr;
    while (memory) {
        VkDeviceMemory next = memory->next;
        memory->next = nullptr;
        memory->owner = nullptr;
        memory->freed = true;
        memory->mapped = false;
        if (!memory->buffer_refs)
            release_memory_object(memory);
        memory = next;
    }
    retire_transfer(device->transfer);
    const VkAllocationCallbacks allocator = device->allocator;
    device->~VkDevice_T();
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, device);
    else std::free(device);
}
#endif

static VKAPI_ATTR VkResult VKAPI_CALL create_device(
    VkPhysicalDevice physical, const VkDeviceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkDevice *out)
{
    if (!out) return VK_ERROR_INITIALIZATION_FAILED;
    *out = VK_NULL_HANDLE;
#ifdef _WIN32
    if (!physical || !physical->instance ||
        physical != &physical->instance->controlled_physical ||
        !info || info->sType != VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO || info->pNext ||
        info->flags || info->enabledLayerCount || info->enabledExtensionCount ||
        info->queueCreateInfoCount != 1 || !info->pQueueCreateInfos)
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkDeviceQueueCreateInfo &q = info->pQueueCreateInfos[0];
    if (q.sType != VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO || q.pNext || q.flags ||
        q.queueFamilyIndex || q.queueCount != 1 || !q.pQueuePriorities ||
        !(q.pQueuePriorities[0] >= 0.0f && q.pQueuePriorities[0] <= 1.0f))
        return VK_ERROR_INITIALIZATION_FAILED;
    const VkPhysicalDeviceFeatures none{};
    if (info->pEnabledFeatures && std::memcmp(info->pEnabledFeatures, &none, sizeof(none)))
        return VK_ERROR_FEATURE_NOT_PRESENT;
    if (allocator && (!allocator->pfnAllocation || !allocator->pfnFree))
        return VK_ERROR_INITIALIZATION_FAILED;
    retry_pending_transfers();
    auto *transfer = static_cast<osvgpu_transfer_owner *>(std::calloc(1, sizeof(osvgpu_transfer_owner)));
    if (!transfer) return VK_ERROR_OUT_OF_HOST_MEMORY;
    void *storage = allocator ? allocator->pfnAllocation(allocator->pUserData,
        sizeof(VkDevice_T), alignof(VkDevice_T), VK_SYSTEM_ALLOCATION_SCOPE_DEVICE) :
        std::malloc(sizeof(VkDevice_T));
    if (!storage) { std::free(transfer); return VK_ERROR_OUT_OF_HOST_MEMORY; }
    auto *device = new (storage) VkDevice_T{};
    set_loader_magic_value(device);
    set_loader_magic_value(&device->queue);
    InitializeSRWLock(&device->sync_lock);
    InitializeConditionVariable(&device->sync_changed);
    device->physical = physical;
    device->transfer = transfer;
    device->queue.owner = device;
    device->command_pool.owner = device;
    if (allocator) device->allocator = *allocator;
    if (!retain_transfer_module()) {
        destroy_device(device, allocator);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    D3DKMT_CREATECONTEXT context{};
    const NTSTATUS status = osvgpu_open_wddm_transfer_queue(physical->luid,
        transfer->backend, context, transfer_calls());
    if (status != STATUS_SUCCESS) {
        destroy_device(device, allocator);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    *out = device;
#else
    (void)physical; (void)info; (void)allocator;
#endif
    if (*out) return VK_SUCCESS;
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

static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL get_device_proc_addr(
    VkDevice device, const char *name)
{
#ifdef _WIN32
    if (!device || !name) return nullptr;
    if (!std::strcmp(name, "vkDestroyDevice"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_device);
    if (!std::strcmp(name, "vkGetDeviceQueue"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_device_queue);
    if (!std::strcmp(name, "vkGetDeviceQueue2"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_device_queue2);
    if (!std::strcmp(name, "vkCreateCommandPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_command_pool);
    if (!std::strcmp(name, "vkDestroyCommandPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_command_pool);
    if (!std::strcmp(name, "vkAllocateCommandBuffers"))
        return reinterpret_cast<PFN_vkVoidFunction>(allocate_command_buffers);
    if (!std::strcmp(name, "vkFreeCommandBuffers"))
        return reinterpret_cast<PFN_vkVoidFunction>(free_command_buffers);
    if (!std::strcmp(name, "vkResetCommandPool"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_command_pool);
    if (!std::strcmp(name, "vkResetCommandBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_command_buffer);
    if (!std::strcmp(name, "vkBeginCommandBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(begin_command_buffer);
    if (!std::strcmp(name, "vkCmdCopyBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(cmd_copy_buffer);
    if (!std::strcmp(name, "vkEndCommandBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(end_command_buffer);
    if (!std::strcmp(name, "vkQueueWaitIdle"))
        return reinterpret_cast<PFN_vkVoidFunction>(queue_wait_idle);
    if (!std::strcmp(name, "vkDeviceWaitIdle"))
        return reinterpret_cast<PFN_vkVoidFunction>(device_wait_idle);
    if (!std::strcmp(name, "vkCreateBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_buffer);
    if (!std::strcmp(name, "vkDestroyBuffer"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_buffer);
    if (!std::strcmp(name, "vkGetBufferMemoryRequirements"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_buffer_memory_requirements);
    if (!std::strcmp(name, "vkAllocateMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(allocate_memory);
    if (!std::strcmp(name, "vkFreeMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(free_memory);
    if (!std::strcmp(name, "vkBindBufferMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(bind_buffer_memory);
    if (!std::strcmp(name, "vkMapMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(map_memory);
    if (!std::strcmp(name, "vkUnmapMemory"))
        return reinterpret_cast<PFN_vkVoidFunction>(unmap_memory);
    if (!std::strcmp(name, "vkFlushMappedMemoryRanges"))
        return reinterpret_cast<PFN_vkVoidFunction>(flush_mapped_ranges);
    if (!std::strcmp(name, "vkInvalidateMappedMemoryRanges"))
        return reinterpret_cast<PFN_vkVoidFunction>(invalidate_mapped_ranges);
    if (!std::strcmp(name, "vkQueueSubmit"))
        return reinterpret_cast<PFN_vkVoidFunction>(queue_submit);
    if (!std::strcmp(name, "vkCreateFence"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_fence);
    if (!std::strcmp(name, "vkDestroyFence"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_fence);
    if (!std::strcmp(name, "vkGetFenceStatus"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_fence_status);
    if (!std::strcmp(name, "vkResetFences"))
        return reinterpret_cast<PFN_vkVoidFunction>(reset_fences);
    if (!std::strcmp(name, "vkWaitForFences"))
        return reinterpret_cast<PFN_vkVoidFunction>(wait_for_fences);
    if (!std::strcmp(name, "vkCreateSemaphore"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_semaphore);
    if (!std::strcmp(name, "vkDestroySemaphore"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_semaphore);
#else
    (void)device; (void)name;
#endif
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
#ifdef _WIN32
    PROC(vkDestroyDevice, destroy_device);
    PROC(vkGetDeviceQueue, get_device_queue);
    PROC(vkCreateCommandPool, create_command_pool);
    PROC(vkDestroyCommandPool, destroy_command_pool);
    PROC(vkAllocateCommandBuffers, allocate_command_buffers);
    PROC(vkFreeCommandBuffers, free_command_buffers);
    PROC(vkResetCommandPool, reset_command_pool);
    PROC(vkResetCommandBuffer, reset_command_buffer);
    PROC(vkBeginCommandBuffer, begin_command_buffer);
    PROC(vkCmdCopyBuffer, cmd_copy_buffer);
    PROC(vkEndCommandBuffer, end_command_buffer);
    PROC(vkQueueWaitIdle, queue_wait_idle);
    PROC(vkDeviceWaitIdle, device_wait_idle);
    PROC(vkQueueSubmit, queue_submit);
    PROC(vkCreateFence, create_fence);
    PROC(vkDestroyFence, destroy_fence);
    PROC(vkGetFenceStatus, get_fence_status);
    PROC(vkResetFences, reset_fences);
    PROC(vkWaitForFences, wait_for_fences);
    PROC(vkCreateSemaphore, create_semaphore);
    PROC(vkDestroySemaphore, destroy_semaphore);
    PROC(vkCreateBuffer, create_buffer);
    PROC(vkDestroyBuffer, destroy_buffer);
    PROC(vkGetBufferMemoryRequirements, get_buffer_memory_requirements);
    PROC(vkAllocateMemory, allocate_memory);
    PROC(vkFreeMemory, free_memory);
    PROC(vkBindBufferMemory, bind_buffer_memory);
    PROC(vkMapMemory, map_memory);
    PROC(vkUnmapMemory, unmap_memory);
    PROC(vkFlushMappedMemoryRanges, flush_mapped_ranges);
    PROC(vkInvalidateMappedMemoryRanges, invalidate_mapped_ranges);
#endif
#undef PROC
    return nullptr;
}
