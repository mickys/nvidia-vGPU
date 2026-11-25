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
struct VkQueue_T {
    VK_LOADER_DATA loader;
    VkDevice_T *owner;
    uint32_t family, index;
};
struct osvgpu_transfer_owner {
    osvgpu_wddm_probe_state backend;
    osvgpu_transfer_owner *next;
};
struct VkBuffer_T {
    VkDevice_T *owner;
    uint32_t slot;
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
    VkBuffer source, destination;
    VkBufferCopy copy;
};
struct VkDevice_T {
    VK_LOADER_DATA loader;
    VkPhysicalDevice physical;
    VkAllocationCallbacks allocator;
    osvgpu_transfer_owner *transfer;
    VkQueue_T queue;
    VkBuffer_T buffers[2];
    VkCommandPool_T command_pool;
    VkCommandBuffer_T command_buffer;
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

static void retry_pending_transfers()
{
    AcquireSRWLockExclusive(&pending_transfer_lock);
    auto **link = &pending_transfers;
    while (*link) {
        auto *owner = *link;
        osvgpu_cleanup_wddm_probe(owner->backend, transfer_calls());
        if (owner->backend.pending()) {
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
    osvgpu_cleanup_wddm_probe(owner->backend, transfer_calls());
    if (!owner->backend.pending()) {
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

// The transfer backend waits for its completion event before a successful
// QueueSubmit returns. With one externally synchronized queue, no work remains
// for an idle call to drain; a failed submission permanently loses this device.
static VKAPI_ATTR VkResult VKAPI_CALL queue_wait_idle(VkQueue queue)
{
    if (!queue || !queue->owner || queue != &queue->owner->queue)
        return VK_ERROR_INITIALIZATION_FAILED;
    return queue->owner->lost ? VK_ERROR_DEVICE_LOST : VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL device_wait_idle(VkDevice device)
{
    if (!device) return VK_ERROR_INITIALIZATION_FAILED;
    return queue_wait_idle(&device->queue);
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
        if (buffers[i] == &device->command_buffer)
            device->command_buffer = {};
}

// Reset command contents without changing the live handle or loader-owned
// dispatch prefix. This backend's successful submissions complete synchronously;
// Vulkan requires external host synchronization and no pending buffers here.
static void reset_recording(VkCommandBuffer_T &buffer)
{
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
    buffer->source = buffer->destination = VK_NULL_HANDLE;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL cmd_copy_buffer(VkCommandBuffer buffer,
    VkBuffer source, VkBuffer destination, uint32_t count, const VkBufferCopy *regions)
{
    if (!buffer || !buffer->live || buffer->state != osvgpu_command_state::recording ||
        buffer->source || !source || !destination || !regions || count != 1 ||
        source == destination || source->owner != buffer->owner ||
        destination->owner != buffer->owner || source->slot != 0 ||
        destination->slot != 1 || !regions[0].size ||
        regions[0].srcOffset > osvgpu_probe_buffer_bytes ||
        regions[0].dstOffset > osvgpu_probe_buffer_bytes ||
        regions[0].size > osvgpu_probe_buffer_bytes - regions[0].srcOffset ||
        regions[0].size > osvgpu_probe_buffer_bytes - regions[0].dstOffset) {
        if (buffer && buffer->state == osvgpu_command_state::recording)
            buffer->bad_command = true;
        return;
    }
    buffer->source = source;
    buffer->destination = destination;
    buffer->copy = regions[0];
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
    if (!queue || !queue->owner || fence || (count && !submits))
        return VK_ERROR_INITIALIZATION_FAILED;
    if (queue->owner->lost) return VK_ERROR_DEVICE_LOST;
    // Validate every batch before emitting backend work. Zero batches and zero
    // command-buffer batches are legal and do not require attached allocations.
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        if (batch.sType != VK_STRUCTURE_TYPE_SUBMIT_INFO || batch.pNext ||
            batch.waitSemaphoreCount || batch.signalSemaphoreCount ||
            (batch.commandBufferCount && !batch.pCommandBuffers))
            return VK_ERROR_INITIALIZATION_FAILED;
        for (uint32_t j = 0; j < batch.commandBufferCount; ++j) {
            auto *buffer = batch.pCommandBuffers[j];
            if (!buffer || buffer != &queue->owner->command_buffer || !buffer->live ||
                buffer->state != osvgpu_command_state::executable)
                return VK_ERROR_INITIALIZATION_FAILED;
            if (!buffer->source && !buffer->destination) continue;
            const auto &backend = queue->owner->transfer->backend;
            if (buffer->source != &queue->owner->buffers[0] ||
                buffer->destination != &queue->owner->buffers[1] ||
                !backend.buffers[0].owned || !backend.buffers[1].owned)
                return VK_ERROR_INITIALIZATION_FAILED;
        }
    }
    for (uint32_t i = 0; i < count; ++i) {
        const auto &batch = submits[i];
        for (uint32_t j = 0; j < batch.commandBufferCount; ++j) {
            auto *buffer = batch.pCommandBuffers[j];
            if (!buffer->source) continue;
            auto &backend = queue->owner->transfer->backend;
            const NTSTATUS status = osvgpu_submit_wddm_copy(backend, transfer_calls(),
                static_cast<UINT>(buffer->copy.srcOffset),
                static_cast<UINT>(buffer->copy.dstOffset),
                static_cast<UINT>(buffer->copy.size));
            if (status != STATUS_SUCCESS) {
                queue->owner->lost = true;
                return VK_ERROR_DEVICE_LOST;
            }
        }
    }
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
    device->buffers[0] = {device, 0};
    device->buffers[1] = {device, 1};
    *source_handle = &device->buffers[0];
    *destination_handle = &device->buffers[1];
    return STATUS_SUCCESS;
}
#endif

static VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device,
    const VkAllocationCallbacks *)
{
    if (!device) return;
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
    if (!std::strcmp(name, "vkQueueSubmit"))
        return reinterpret_cast<PFN_vkVoidFunction>(queue_submit);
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
#endif
#undef PROC
    return nullptr;
}
