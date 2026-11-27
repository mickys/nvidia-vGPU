// SPDX-License-Identifier: MIT
// Private controlled ICD for exercising loader dispatch. Never ship as a driver.
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

struct VkInstance_T { VK_LOADER_DATA loader; };
struct VkPhysicalDevice_T { VK_LOADER_DATA loader; unsigned index; };
static VkInstance_T instance;
static VkPhysicalDevice_T devices[2];
static unsigned mode() {
    char value[32]{};
    GetEnvironmentVariableA("OSVGPU_CONTROL_MODE", value, sizeof(value));
    if (!std::strcmp(value, "none")) return 0;
    if (!std::strcmp(value, "ambiguous") || !std::strcmp(value, "two")) return 2;
    return 1;
}
static VKAPI_ATTR VkResult VKAPI_CALL create_instance(const VkInstanceCreateInfo *, const VkAllocationCallbacks *, VkInstance *out) {
    std::fprintf(stderr, "control: create_instance\n");
    set_loader_magic_value(&instance);
    for (unsigned i=0; i<2; ++i) { set_loader_magic_value(&devices[i]); devices[i].index=i; }
    *out=&instance; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL destroy_instance(VkInstance, const VkAllocationCallbacks *) {}
static VKAPI_ATTR VkResult VKAPI_CALL enumerate(VkInstance, uint32_t *count, VkPhysicalDevice *out) {
    unsigned n=mode(); if (!out) { *count=n; return VK_SUCCESS; }
    unsigned written=*count<n?*count:n; for (unsigned i=0;i<written;++i) out[i]=&devices[i];
    *count=written; return written<n?VK_INCOMPLETE:VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL properties(VkPhysicalDevice, VkPhysicalDeviceProperties *out) {
    *out={}; out->apiVersion=VK_API_VERSION_1_0; out->vendorID=0x10de; out->deviceID=0x26b1;
    out->deviceType=VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    std::strcpy(out->deviceName,"Open Source vGPU controlled fixture");
}
static VKAPI_ATTR void VKAPI_CALL properties2(VkPhysicalDevice physical, VkPhysicalDeviceProperties2 *out) {
    properties(physical,&out->properties);
    for (auto *p=static_cast<VkBaseOutStructure *>(out->pNext); p; p=p->pNext) {
        if (p->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES) continue;
        auto *id=reinterpret_cast<VkPhysicalDeviceIDProperties *>(p);
        char value[32]{};
        GetEnvironmentVariableA("OSVGPU_CONTROL_MODE", value, sizeof(value));
        const bool second = physical->index == 1 && !std::strcmp(value, "two");
        const uint32_t low=second ? 1u : 0x80000001u;
        const uint32_t high=second ? 0xf0000002u : 2u;
        std::memcpy(id->deviceLUID,&low,4); std::memcpy(id->deviceLUID+4,&high,4);
        std::memset(id->deviceUUID,static_cast<int>(0x71u + physical->index),VK_UUID_SIZE); std::memset(id->driverUUID,0x72,VK_UUID_SIZE);
        id->deviceLUIDValid=std::strcmp(value, "invalid") ? VK_TRUE : VK_FALSE; id->deviceNodeMask=1;
    }
}
static VKAPI_ATTR VkResult VKAPI_CALL instance_extensions(const char *, uint32_t *count, VkExtensionProperties *out) {
    const char *names[]={VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME};
    if (!out) { *count=2; return VK_SUCCESS; }
    unsigned n=*count<2?*count:2; for(unsigned i=0;i<n;++i) { out[i]={}; std::strcpy(out[i].extensionName,names[i]); out[i].specVersion=1; }
    *count=n; return n<2?VK_INCOMPLETE:VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL device_extensions(VkPhysicalDevice, const char *, uint32_t *count, VkExtensionProperties *) { *count=0; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL features(VkPhysicalDevice, VkPhysicalDeviceFeatures *out) { *out={}; }
static VKAPI_ATTR void VKAPI_CALL queue_properties(VkPhysicalDevice, uint32_t *count, VkQueueFamilyProperties *out) {
    if (!out) { *count=1; return; } if (*count) { out[0]={}; out[0].queueFlags=VK_QUEUE_TRANSFER_BIT; out[0].queueCount=1; *count=1; }
}
static VKAPI_ATTR void VKAPI_CALL memory_properties(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties *out) {
    *out={}; out->memoryTypeCount=1; out->memoryTypes[0].propertyFlags=VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT|VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    out->memoryHeapCount=1; out->memoryHeaps[0].size=1024*1024;
}
static VKAPI_ATTR void VKAPI_CALL format_properties(VkPhysicalDevice, VkFormat, VkFormatProperties *out) { *out={}; }
static VKAPI_ATTR VkResult VKAPI_CALL image_properties(VkPhysicalDevice, VkFormat, VkImageType, VkImageTiling, VkImageUsageFlags, VkImageCreateFlags, VkImageFormatProperties *out) { *out={}; return VK_ERROR_FORMAT_NOT_SUPPORTED; }
static VKAPI_ATTR void VKAPI_CALL sparse_properties(VkPhysicalDevice, VkFormat, VkImageType, VkSampleCountFlagBits, VkImageUsageFlags, VkImageTiling, uint32_t *count, VkSparseImageFormatProperties *) { *count=0; }
static VKAPI_ATTR void VKAPI_CALL external_buffer(VkPhysicalDevice, const VkPhysicalDeviceExternalBufferInfo *info, VkExternalBufferProperties *out) {
    out->externalMemoryProperties={}; out->externalMemoryProperties.compatibleHandleTypes=info->handleType;
}

// These objects are intentionally private to one runner process. The fixture
// accepts only the small transfer sequence used by that runner.
struct VkDevice_T { VK_LOADER_DATA loader; };
struct VkQueue_T { VK_LOADER_DATA loader; };
struct VkCommandBuffer_T { VK_LOADER_DATA loader; VkBuffer source, destination; VkBufferCopy copy; };
struct VkBuffer_T { VkDeviceSize size; VkDeviceMemory memory; };
struct VkDeviceMemory_T { unsigned char bytes[256]; };
struct VkCommandPool_T { unsigned unused; };
struct VkFence_T { bool signaled; };
static VkDevice_T control_device;
static VkQueue_T control_queue;
static VkCommandBuffer_T control_command;
static VkBuffer_T control_buffers[2];
static VkDeviceMemory_T control_memory[2];
static VkCommandPool_T control_pool;
static VkFence_T control_fence;
static unsigned buffer_count, memory_count, submit_count, wait_count, destroy_count;
static void retire(unsigned expected_step, bool expected_handle, const char *name) {
    std::fprintf(stderr, "control: destroy %s step=%u valid=%u\n", name,
        destroy_count, expected_handle && destroy_count == expected_step ? 1u : 0u);
    ++destroy_count;
}
static bool control_mode(const char *name) {
    char value[32]{};
    GetEnvironmentVariableA("OSVGPU_CONTROL_MODE", value, sizeof(value));
    return !std::strcmp(value, name);
}
static VKAPI_ATTR VkResult VKAPI_CALL create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *, const VkAllocationCallbacks *, VkDevice *out) {
    std::fprintf(stderr, "control: selected=%u\n", physical->index);
    set_loader_magic_value(&control_device); set_loader_magic_value(&control_queue); set_loader_magic_value(&control_command);
    buffer_count=memory_count=submit_count=wait_count=destroy_count=0; *out=&control_device; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL destroy_device(VkDevice device, const VkAllocationCallbacks *) {
    retire(6, device == &control_device, "device"); std::fprintf(stderr, "control: retired submits=%u waits=%u destroys=%u\n", submit_count,wait_count,destroy_count);
}
static VKAPI_ATTR void VKAPI_CALL get_queue(VkDevice, uint32_t, uint32_t, VkQueue *out) { *out=&control_queue; }
static VKAPI_ATTR VkResult VKAPI_CALL create_buffer(VkDevice, const VkBufferCreateInfo *info, const VkAllocationCallbacks *, VkBuffer *out) {
    if (buffer_count>=2 || info->size>256) return VK_ERROR_OUT_OF_HOST_MEMORY;
    VkBuffer b=&control_buffers[buffer_count++]; *b={}; b->size=info->size; *out=b; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL destroy_buffer(VkDevice, VkBuffer buffer, const VkAllocationCallbacks *) {
    const bool source = buffer == &control_buffers[0];
    retire(source ? 2u : 3u, source || buffer == &control_buffers[1],
        source ? "source-buffer" : "destination-buffer");
}
static VKAPI_ATTR void VKAPI_CALL requirements(VkDevice, VkBuffer b, VkMemoryRequirements *out) { out->size=b->size; out->alignment=1; out->memoryTypeBits=1; }
static VKAPI_ATTR VkResult VKAPI_CALL allocate(VkDevice, const VkMemoryAllocateInfo *info, const VkAllocationCallbacks *, VkDeviceMemory *out) {
    if (memory_count>=2 || info->allocationSize>256) return VK_ERROR_OUT_OF_HOST_MEMORY;
    *out=&control_memory[memory_count++]; std::memset((*out)->bytes,0,256); return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL free_memory(VkDevice, VkDeviceMemory memory, const VkAllocationCallbacks *) {
    const bool source = memory == &control_memory[0];
    retire(source ? 4u : 5u, source || memory == &control_memory[1],
        source ? "source-memory" : "destination-memory");
}
static VKAPI_ATTR VkResult VKAPI_CALL bind_memory(VkDevice, VkBuffer b, VkDeviceMemory m, VkDeviceSize offset) { if (offset) return VK_ERROR_MEMORY_MAP_FAILED; b->memory=m; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL map(VkDevice, VkDeviceMemory m, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags, void **out) {
    if (offset>256 || size>256-offset) return VK_ERROR_MEMORY_MAP_FAILED;
    *out=m->bytes+offset; return VK_SUCCESS;
}
static VKAPI_ATTR void VKAPI_CALL unmap(VkDevice, VkDeviceMemory) {}
static VKAPI_ATTR VkResult VKAPI_CALL create_pool(VkDevice, const VkCommandPoolCreateInfo *, const VkAllocationCallbacks *, VkCommandPool *out) { *out=&control_pool; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL destroy_pool(VkDevice, VkCommandPool pool, const VkAllocationCallbacks *) {
    retire(0, pool == &control_pool, "pool");
}
static VKAPI_ATTR VkResult VKAPI_CALL allocate_commands(VkDevice, const VkCommandBufferAllocateInfo *info, VkCommandBuffer *out) { if (info->commandBufferCount!=1) return VK_ERROR_INITIALIZATION_FAILED; *out=&control_command; return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL begin(VkCommandBuffer, const VkCommandBufferBeginInfo *) { return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL copy(VkCommandBuffer cmd, VkBuffer src, VkBuffer dst, uint32_t count, const VkBufferCopy *regions) { if (count==1) { cmd->source=src; cmd->destination=dst; cmd->copy=*regions; } }
static VKAPI_ATTR VkResult VKAPI_CALL end(VkCommandBuffer) { return VK_SUCCESS; }
static VKAPI_ATTR VkResult VKAPI_CALL create_fence(VkDevice, const VkFenceCreateInfo *, const VkAllocationCallbacks *, VkFence *out) { control_fence.signaled=false; *out=&control_fence; return VK_SUCCESS; }
static VKAPI_ATTR void VKAPI_CALL destroy_fence(VkDevice, VkFence fence, const VkAllocationCallbacks *) {
    retire(1, fence == &control_fence, "fence");
}
static VKAPI_ATTR VkResult VKAPI_CALL submit(VkQueue, uint32_t count, const VkSubmitInfo *info, VkFence fence) {
    ++submit_count; std::fprintf(stderr,"control: submit=%u\n",submit_count);
    if (control_mode("submit-error")) return VK_ERROR_DEVICE_LOST;
    if (count!=1 || info->commandBufferCount!=1) return VK_ERROR_INITIALIZATION_FAILED;
    VkCommandBuffer cmd=info->pCommandBuffers[0]; const auto &r=cmd->copy;
    if (!cmd->source || !cmd->destination || !cmd->source->memory || !cmd->destination->memory || r.srcOffset+r.size>256 || r.dstOffset+r.size>256) return VK_ERROR_DEVICE_LOST;
    if (!control_mode("timeout") && !control_mode("wait-error")) {
        auto *dst = cmd->destination->memory->bytes;
        std::memcpy(dst + r.dstOffset, cmd->source->memory->bytes + r.srcOffset,
            static_cast<size_t>(r.size));
        if (control_mode("corrupt-guard")) dst[0] ^= 1u;
        if (control_mode("corrupt-payload")) dst[r.dstOffset] ^= 1u;
        fence->signaled = true;
    }
    return VK_SUCCESS;
}
static VKAPI_ATTR VkResult VKAPI_CALL wait_fences(VkDevice, uint32_t, const VkFence *fences, VkBool32, uint64_t) {
    ++wait_count; std::fprintf(stderr,"control: wait=%u signaled=%u\n",wait_count,fences[0]->signaled?1u:0u);
    if (control_mode("blocked")) {
        std::fputs("control: blocking with stderr locked\n", stderr);
        std::fflush(stderr);
        _lock_file(stderr);
        Sleep(INFINITE);
    }
    if (control_mode("wait-error")) return VK_ERROR_DEVICE_LOST;
    return fences[0]->signaled?VK_SUCCESS:VK_TIMEOUT;
}
static VKAPI_ATTR VkResult VKAPI_CALL idle(VkDevice) { std::fprintf(stderr,"control: ERROR idle called\n"); return VK_ERROR_DEVICE_LOST; }
static VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL device_proc(VkDevice, const char *name) {
#define DEVICE_ENTRY(n,f) if (!std::strcmp(name,n)) return reinterpret_cast<PFN_vkVoidFunction>(f)
    DEVICE_ENTRY("vkDestroyDevice",destroy_device); DEVICE_ENTRY("vkGetDeviceQueue",get_queue);
    DEVICE_ENTRY("vkCreateBuffer",create_buffer); DEVICE_ENTRY("vkDestroyBuffer",destroy_buffer); DEVICE_ENTRY("vkGetBufferMemoryRequirements",requirements);
    DEVICE_ENTRY("vkAllocateMemory",allocate); DEVICE_ENTRY("vkFreeMemory",free_memory); DEVICE_ENTRY("vkBindBufferMemory",bind_memory); DEVICE_ENTRY("vkMapMemory",map); DEVICE_ENTRY("vkUnmapMemory",unmap);
    DEVICE_ENTRY("vkCreateCommandPool",create_pool); DEVICE_ENTRY("vkDestroyCommandPool",destroy_pool); DEVICE_ENTRY("vkAllocateCommandBuffers",allocate_commands);
    DEVICE_ENTRY("vkBeginCommandBuffer",begin); DEVICE_ENTRY("vkCmdCopyBuffer",copy); DEVICE_ENTRY("vkEndCommandBuffer",end);
    DEVICE_ENTRY("vkCreateFence",create_fence); DEVICE_ENTRY("vkDestroyFence",destroy_fence); DEVICE_ENTRY("vkQueueSubmit",submit); DEVICE_ENTRY("vkWaitForFences",wait_fences); DEVICE_ENTRY("vkDeviceWaitIdle",idle);
#undef DEVICE_ENTRY
    return nullptr;
}
extern "C" VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version);
#define ENTRY(n,f) if (!std::strcmp(name,n)) return reinterpret_cast<PFN_vkVoidFunction>(f)
extern "C" __declspec(dllexport) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetPhysicalDeviceProcAddr(VkInstance, const char *name) {
    ENTRY("vkGetPhysicalDeviceProperties2KHR",properties2); ENTRY("vkGetPhysicalDeviceExternalBufferPropertiesKHR",external_buffer); return nullptr;
}
extern "C" __declspec(dllexport) VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *name) {
    std::fprintf(stderr, "control: gipa %s\n", name);
    ENTRY("vk_icdNegotiateLoaderICDInterfaceVersion",vk_icdNegotiateLoaderICDInterfaceVersion);
    ENTRY("vk_icdGetPhysicalDeviceProcAddr",vk_icdGetPhysicalDeviceProcAddr);
    ENTRY("vkCreateDevice",create_device); ENTRY("vkGetDeviceProcAddr",device_proc);
    ENTRY("vkCreateInstance",create_instance); ENTRY("vkDestroyInstance",destroy_instance); ENTRY("vkEnumerateInstanceExtensionProperties",instance_extensions);
    ENTRY("vkEnumeratePhysicalDevices",enumerate); ENTRY("vkGetPhysicalDeviceProperties",properties); ENTRY("vkGetPhysicalDeviceProperties2KHR",properties2);
    ENTRY("vkGetPhysicalDeviceFormatProperties",format_properties); ENTRY("vkGetPhysicalDeviceImageFormatProperties",image_properties); ENTRY("vkGetPhysicalDeviceSparseImageFormatProperties",sparse_properties);
    ENTRY("vkGetPhysicalDeviceFeatures",features); ENTRY("vkGetPhysicalDeviceQueueFamilyProperties",queue_properties); ENTRY("vkGetPhysicalDeviceMemoryProperties",memory_properties);
    ENTRY("vkEnumerateDeviceExtensionProperties",device_extensions); ENTRY("vkGetPhysicalDeviceExternalBufferPropertiesKHR",external_buffer);
    return nullptr;
}
extern "C" __declspec(dllexport) VKAPI_ATTR VkResult VKAPI_CALL vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *version) {
    if (*version>7) *version=7;
    return VK_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_DETACH && !reserved) std::fprintf(stderr, "control: explicit unload\n");
    return TRUE;
}
