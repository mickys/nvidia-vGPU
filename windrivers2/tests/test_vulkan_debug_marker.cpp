// SPDX-License-Identifier: MIT
// VK_EXT_debug_marker. Names, tags and command markers are annotations with no
// effect on the GPU. What is observable is what the driver keeps: the exact
// bytes in the application's allocation ledger, released when the object or
// command buffer goes, and allocation failures reported where the specification
// puts them. A submission that carries markers copies data that is read back.
//
//   test_vulkan_debug_marker.exe installed <vulkan-1.dll>
//   test_vulkan_debug_marker.exe <vulkan-1.dll> <icd.dll> [loader|icd]
//   test_vulkan_debug_marker_fixture.exe [graphics]
//
// Every call of the native forms is valid usage. The fixture adds the enable of
// the extension without its dependency, counted as robustness.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#ifndef OSVGPU_WDDM_FIXTURE
#include "vulkan_native_probe.hpp"
#endif

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_WDDM_FIXTURE
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>
#include "vulkan_limit_gates.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

#ifdef OSVGPU_WDDM_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

namespace fixture {
static const LUID luid{0x1234, 0};
static bool graphics = false;
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{
    const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 11;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    *info = {};
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    if (graphics) {
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{
    args->hDevice = 22;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    static D3DKMT_HANDLE next = 100;
    for (UINT i = 0; i < args->NumAllocations; ++i)
        args->pAllocationInfo2[i].hAllocation = next++;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *)
{
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

static bool adapter_at(void *, uint32_t index, LUID *out, bool *candidate, bool *)
{
    if (index) return false;
    *out = luid;
    *candidate = true;
    return true;
}
static NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }
} // namespace fixture

extern const osvgpu_wddm_calls fixture_wddm_calls{fixture::open_adapter,
    fixture::query_adapter, fixture::create_device, fixture::create_context,
    fixture::create_allocation, fixture::destroy_allocation, fixture::destroy_context,
    fixture::destroy_device, fixture::close_adapter, nullptr, nullptr, nullptr, nullptr};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
#endif

static const char *current_path = "-";
static const char *current_section = "-";
static unsigned checks, failures, robustness_checks, robustness_failures;

static bool expect_at(bool ok, const char *expression, int line, bool robustness)
{
    ++(robustness ? robustness_checks : checks);
    if (!ok) {
        ++(robustness ? robustness_failures : failures);
        std::printf("FAIL path=%s section=%s line %d: %s\n", current_path, current_section,
            line, expression);
    }
    return ok;
}
#define EXPECT(expression) expect_at((expression), #expression, __LINE__, false)
#define ROBUST(expression) expect_at((expression), #expression, __LINE__, true)
// A failed prerequisite ends the run: later checks would crash.
#ifndef OSVGPU_WDDM_FIXTURE
static int fail_debug_marker()
{
    return vulkan_probe::finish("vulkan checks", 1);
}
#else
static int fail_debug_marker()
{
    return 1;
}
#endif
#define NEED(expression) do { \
    if (!expect_at((expression), #expression, __LINE__, false)) { \
        std::puts("RESULT FAIL"); \
        std::fflush(stdout); \
        std::exit(fail_debug_marker()); \
    } \
} while (0)

// Application allocation callbacks with a ledger of what is live.
struct Ledger {
    struct Entry { size_t size; void *base; };
    std::map<void *, Entry> live;
    CRITICAL_SECTION lock;
    // Allocations still allowed before every further one fails; -1 never fails.
    int allowed = -1;
    unsigned refused = 0;
    VkAllocationCallbacks callbacks{};

    Ledger()
    {
        InitializeCriticalSection(&lock);
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
    static void *VKAPI_PTR allocate(void *user, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *self = static_cast<Ledger *>(user);
        EnterCriticalSection(&self->lock);
        void *result = nullptr;
        if (self->allowed == 0) {
            ++self->refused;
        } else {
            if (self->allowed > 0) --self->allowed;
            if (alignment < 16) alignment = 16;
            void *base = std::malloc(size + alignment);
            if (base) {
                const uintptr_t aligned =
                    (reinterpret_cast<uintptr_t>(base) + alignment - 1) / alignment * alignment;
                result = reinterpret_cast<void *>(aligned);
                std::memset(result, 0xa5, size);
                self->live[result] = {size, base};
            }
        }
        LeaveCriticalSection(&self->lock);
        return result;
    }
    static void VKAPI_PTR release(void *user, void *memory)
    {
        if (!memory) return;
        auto *self = static_cast<Ledger *>(user);
        EnterCriticalSection(&self->lock);
        const auto found = self->live.find(memory);
        NEED(found != self->live.end());
        std::memset(memory, 0xdd, found->second.size);
        std::free(found->second.base);
        self->live.erase(found);
        LeaveCriticalSection(&self->lock);
    }
    static void *VKAPI_PTR reallocate(void *user, void *memory, size_t size,
        size_t alignment, VkSystemAllocationScope scope)
    {
        if (!memory) return allocate(user, size, alignment, scope);
        if (!size) { release(user, memory); return nullptr; }
        auto *self = static_cast<Ledger *>(user);
        void *fresh = allocate(user, size, alignment, scope);
        if (!fresh) return nullptr;
        EnterCriticalSection(&self->lock);
        const size_t old = self->live[memory].size;
        std::memcpy(fresh, memory, old < size ? old : size);
        LeaveCriticalSection(&self->lock);
        release(user, memory);
        return fresh;
    }
    size_t count()
    {
        EnterCriticalSection(&lock);
        const size_t result = live.size();
        LeaveCriticalSection(&lock);
        return result;
    }
    // Live allocations that contain these bytes.
    unsigned holding(const void *bytes, size_t size)
    {
        unsigned result = 0;
        EnterCriticalSection(&lock);
        for (const auto &item : live) {
            const auto *data = static_cast<const uint8_t *>(item.first);
            for (size_t at = 0; size <= item.second.size && at <= item.second.size - size; ++at)
                if (!std::memcmp(data + at, bytes, size)) { ++result; break; }
        }
        LeaveCriticalSection(&lock);
        return result;
    }
    // A terminated string, terminator included.
    unsigned holding(const char *text) { return holding(text, std::strlen(text) + 1); }
};

// A valid compute shader module (spirv-val, vulkan1.0). Word 30 is the value of
// an unused constant, so changing it gives another valid module.
static const uint32_t module_template[] = {
    0x07230203u, 0x00010000u, 0x00070000u, 0x00000007u, 0x00000000u, 0x00020011u,
    0x00000001u, 0x0003000eu, 0x00000000u, 0x00000001u, 0x0005000fu, 0x00000005u,
    0x00000001u, 0x6e69616du, 0x00000000u, 0x00060010u, 0x00000001u, 0x00000011u,
    0x00000001u, 0x00000001u, 0x00000001u, 0x00020013u, 0x00000002u, 0x00040015u,
    0x00000003u, 0x00000020u, 0x00000000u, 0x0004002bu, 0x00000003u, 0x00000004u,
    0x12345678u, 0x00030021u, 0x00000005u, 0x00000002u, 0x00050036u, 0x00000002u,
    0x00000001u, 0x00000000u, 0x00000005u, 0x000200f8u, 0x00000006u, 0x000100fdu,
    0x00010038u};
static constexpr size_t module_words = sizeof(module_template) / sizeof(module_template[0]);

struct Path {
    const char *label;
    PFN_vkGetInstanceProcAddr gipa;
    bool direct;
    const void *instance_chain;
    const char *instance_chain_extension;
};

#define MARKER_COMMANDS(X) \
    X(DebugMarkerSetObjectTagEXT) X(DebugMarkerSetObjectNameEXT) X(CmdDebugMarkerBeginEXT) \
    X(CmdDebugMarkerEndEXT) X(CmdDebugMarkerInsertEXT)
#define DEVICE_COMMANDS(X) \
    X(DestroyDevice) X(GetDeviceQueue) X(CreateBuffer) X(DestroyBuffer) \
    X(GetBufferMemoryRequirements) X(BindBufferMemory) X(AllocateMemory) X(FreeMemory) \
    X(MapMemory) X(UnmapMemory) X(CreateCommandPool) X(DestroyCommandPool) \
    X(ResetCommandPool) X(AllocateCommandBuffers) X(FreeCommandBuffers) \
    X(BeginCommandBuffer) X(EndCommandBuffer) X(ResetCommandBuffer) X(CmdCopyBuffer) \
    X(CmdExecuteCommands) X(QueueSubmit) X(CreateFence) X(DestroyFence) X(WaitForFences) \
    X(CreateSemaphore) X(DestroySemaphore) X(CreateShaderModule) X(DestroyShaderModule) \
    X(CreateDescriptorSetLayout) X(DestroyDescriptorSetLayout) X(CreatePipelineLayout) \
    X(DestroyPipelineLayout) X(CreateDescriptorPool) X(DestroyDescriptorPool) \
    X(AllocateDescriptorSets) X(ResetDescriptorPool) X(CreateEvent) X(DestroyEvent) \
    X(CreatePipelineCache) X(DestroyPipelineCache) X(CreateImage) X(DestroyImage) \
    X(CmdPipelineBarrier)

struct Table {
#define DECLARE(name) PFN_vk##name name;
    DEVICE_COMMANDS(DECLARE) MARKER_COMMANDS(DECLARE)
#undef DECLARE
};

struct Context {
    const Path *path = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    PFN_vkCreateDevice create_device = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties memory_properties = nullptr;
    VkQueueFlags queue_flags = 0;
    VkDevice device = VK_NULL_HANDLE;
    Table vk{};
};

static VkDevice open_device(const Context &context, const std::vector<const char *> &names,
    const VkAllocationCallbacks *allocator)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    VkDevice device = VK_NULL_HANDLE;
    NEED(context.create_device(context.physical, &info, allocator, &device) == VK_SUCCESS);
    return device;
}

static void close_device(const Context &context, VkDevice device,
    const VkAllocationCallbacks *allocator)
{
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
        context.gdpa(device, "vkDestroyDevice"));
    NEED(destroy);
    destroy(device, allocator);
}

/* Extension lists and per-device command lookup. */
static void check_dispatch(Context &context)
{
    current_section = "dispatch";
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        context.path->gipa(context.instance, "vkEnumerateDeviceExtensionProperties"));
    NEED(enumerate);
    uint32_t count = 0;
    NEED(enumerate(context.physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(count);
    NEED(enumerate(context.physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
    unsigned marker = 0;
    for (const auto &extension : extensions)
        if (!std::strcmp(extension.extensionName, VK_EXT_DEBUG_MARKER_EXTENSION_NAME)) {
            ++marker;
            EXPECT(extension.specVersion == VK_EXT_DEBUG_MARKER_SPEC_VERSION);
        }
    EXPECT(marker == 1);
    for (bool enabled : {false, true}) {
        std::vector<const char *> names;
        if (enabled) names.push_back(VK_EXT_DEBUG_MARKER_EXTENSION_NAME);
        VkDevice device = open_device(context, names, nullptr);
#define MARKER_LOOKUP(name) EXPECT((context.gdpa(device, "vk" #name) != nullptr) == enabled);
        MARKER_COMMANDS(MARKER_LOOKUP)
#undef MARKER_LOOKUP
        close_device(context, device, nullptr);
    }
    if (context.path->direct) {
#define INSTANCE_LOOKUP(name) EXPECT(context.path->gipa(context.instance, "vk" #name) != nullptr); \
        EXPECT(context.path->gipa(VK_NULL_HANDLE, "vk" #name) == nullptr);
        MARKER_COMMANDS(INSTANCE_LOOKUP)
#undef INSTANCE_LOOKUP
    }
    std::printf("path=%s dispatch done\n", context.path->label);
}

template <typename Handle> static uint64_t key_of(Handle handle)
{
    uint64_t key = 0;
    std::memcpy(&key, &handle, sizeof(handle));
    return key;
}

static VkResult set_name(Context &context, VkDebugReportObjectTypeEXT type, uint64_t object,
    const char *name)
{
    VkDebugMarkerObjectNameInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_MARKER_OBJECT_NAME_INFO_EXT};
    info.objectType = type;
    info.object = object;
    info.pObjectName = name;
    return context.vk.DebugMarkerSetObjectNameEXT(context.device, &info);
}

static VkResult set_tag(Context &context, VkDebugReportObjectTypeEXT type, uint64_t object,
    uint64_t tag, const void *bytes, size_t size)
{
    VkDebugMarkerObjectTagInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_MARKER_OBJECT_TAG_INFO_EXT};
    info.objectType = type;
    info.object = object;
    info.tagName = tag;
    info.tagSize = size;
    info.pTag = bytes;
    return context.vk.DebugMarkerSetObjectTagEXT(context.device, &info);
}

static VkBuffer make_buffer(Context &context, VkDeviceSize size)
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    NEED(context.vk.CreateBuffer(context.device, &info, nullptr, &buffer) == VK_SUCCESS);
    return buffer;
}

/* vkDebugMarkerSetObjectNameEXT: store, replace, remove, failure. */
static void check_names(Context &context, Ledger &ledger)
{
    current_section = "object-names";
    VkBuffer first = make_buffer(context, 256), second = make_buffer(context, 256);
    const auto type = VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT;
    const size_t base = ledger.count();
    EXPECT(set_name(context, type, key_of(first), "osvgpu-name-alpha") == VK_SUCCESS);
    EXPECT(ledger.holding("osvgpu-name-alpha") == 1);
    const size_t named = ledger.count();
    EXPECT(named > base);
    // Replacing keeps one record and one copy of the new name only.
    EXPECT(set_name(context, type, key_of(first), "osvgpu-name-beta-longer") == VK_SUCCESS);
    EXPECT(ledger.holding("osvgpu-name-alpha") == 0);
    EXPECT(ledger.holding("osvgpu-name-beta-longer") == 1);
    EXPECT(ledger.count() == named);
    // A second object has its own record.
    EXPECT(set_name(context, type, key_of(second), "osvgpu-name-gamma") == VK_SUCCESS);
    EXPECT(ledger.holding("osvgpu-name-beta-longer") == 1);
    EXPECT(ledger.holding("osvgpu-name-gamma") == 1);
    const size_t both = ledger.count();

    // The name copy cannot be allocated: the previous name stays.
    ledger.allowed = 0;
    EXPECT(set_name(context, type, key_of(first), "osvgpu-name-refused") ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    ledger.allowed = -1;
    EXPECT(ledger.holding("osvgpu-name-refused") == 0);
    EXPECT(ledger.holding("osvgpu-name-beta-longer") == 1);
    EXPECT(ledger.count() == both);
    // The record of a so far unnamed object cannot be allocated: no leak.
    VkBuffer third = make_buffer(context, 256);
    const size_t before_third = ledger.count();
    ledger.allowed = 1;
    EXPECT(set_name(context, type, key_of(third), "osvgpu-name-orphan") ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    ledger.allowed = -1;
    EXPECT(ledger.holding("osvgpu-name-orphan") == 0);
    EXPECT(ledger.count() == before_third);
    context.vk.DestroyBuffer(context.device, third, nullptr);

    // An empty string removes the name and its record.
    EXPECT(set_name(context, type, key_of(second), "") == VK_SUCCESS);
    EXPECT(ledger.holding("osvgpu-name-gamma") == 0);
    EXPECT(set_name(context, type, key_of(first), "") == VK_SUCCESS);
    EXPECT(ledger.holding("osvgpu-name-beta-longer") == 0);
    EXPECT(ledger.count() == base);
    // Removing a name that was never set stores nothing.
    EXPECT(set_name(context, type, key_of(first), "") == VK_SUCCESS);
    EXPECT(ledger.count() == base);
    context.vk.DestroyBuffer(context.device, first, nullptr);
    context.vk.DestroyBuffer(context.device, second, nullptr);
}

/* vkDebugMarkerSetObjectTagEXT: store, replace, coexist, failure. */
static void check_tags(Context &context, Ledger &ledger)
{
    current_section = "object-tags";
    VkBuffer buffer = make_buffer(context, 256);
    const auto type = VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT;
    const char one[] = "osvgpu-tag-payload-one", two[] = "osvgpu-tag-payload-two-longer",
        three[] = "osvgpu-tag-payload-three";
    const size_t base = ledger.count();
    // Each of the three allocations of a first tag can fail without a leak.
    for (int allowed = 0; allowed < 3; ++allowed) {
        ledger.allowed = allowed;
        const unsigned refused = ledger.refused;
        EXPECT(set_tag(context, type, key_of(buffer), 7, one, sizeof(one)) ==
            VK_ERROR_OUT_OF_HOST_MEMORY);
        ledger.allowed = -1;
        EXPECT(ledger.refused == refused + 1);
        EXPECT(ledger.count() == base);
    }
    EXPECT(set_tag(context, type, key_of(buffer), 7, one, sizeof(one)) == VK_SUCCESS);
    EXPECT(ledger.holding(one, sizeof(one)) == 1);
    const size_t tagged = ledger.count();
    EXPECT(set_tag(context, type, key_of(buffer), 7, two, sizeof(two)) == VK_SUCCESS);
    EXPECT(ledger.holding(one, sizeof(one)) == 0);
    EXPECT(ledger.holding(two, sizeof(two)) == 1);
    EXPECT(ledger.count() == tagged);
    EXPECT(set_tag(context, type, key_of(buffer), 8, three, sizeof(three)) == VK_SUCCESS);
    EXPECT(ledger.holding(two, sizeof(two)) == 1);
    EXPECT(ledger.holding(three, sizeof(three)) == 1);
    const size_t two_tags = ledger.count();
    ledger.allowed = 0;
    EXPECT(set_tag(context, type, key_of(buffer), 7, one, sizeof(one)) ==
        VK_ERROR_OUT_OF_HOST_MEMORY);
    ledger.allowed = -1;
    EXPECT(ledger.holding(two, sizeof(two)) == 1);
    EXPECT(ledger.holding(one, sizeof(one)) == 0);
    EXPECT(ledger.count() == two_tags);
    // Names and tags are independent.
    EXPECT(set_name(context, type, key_of(buffer), "osvgpu-name-with-tags") == VK_SUCCESS);
    EXPECT(set_name(context, type, key_of(buffer), "") == VK_SUCCESS);
    EXPECT(ledger.holding(two, sizeof(two)) == 1);
    EXPECT(ledger.count() == two_tags);
    context.vk.DestroyBuffer(context.device, buffer, nullptr);
    EXPECT(ledger.holding(two, sizeof(two)) == 0);
    EXPECT(ledger.holding(three, sizeof(three)) == 0);
}

/* Destroying an object releases what was attached to it. */
static void check_destroy_forgets(Context &context, Ledger &ledger)
{
    current_section = "destroy-forgets";
    Table &vk = context.vk;
    VkDevice device = context.device;
    struct Named { const char *what; char name[48]; };
    unsigned objects = 0;
    // Names and tags the object, destroys it and requires both to be gone.
    const auto check = [&](const char *what, VkDebugReportObjectTypeEXT type, uint64_t key,
        auto destroy) {
        char name[64], tag[64];
        std::snprintf(name, sizeof(name), "osvgpu-forget-name-%s", what);
        std::snprintf(tag, sizeof(tag), "osvgpu-forget-tag-%s", what);
        NEED(key != 0);
        EXPECT(set_name(context, type, key, name) == VK_SUCCESS);
        EXPECT(set_tag(context, type, key, 1, tag, std::strlen(tag) + 1) == VK_SUCCESS);
        EXPECT(ledger.holding(name) == 1);
        EXPECT(ledger.holding(tag) == 1);
        destroy();
        const bool gone = !ledger.holding(name) && !ledger.holding(tag);
        EXPECT(gone);
        std::printf("path=%s forget object=%s %s\n", context.path->label, what,
            gone ? "PASS" : "FAIL");
        ++objects;
    };

    VkBuffer buffer = make_buffer(context, 256);
    check("buffer", VK_DEBUG_REPORT_OBJECT_TYPE_BUFFER_EXT, key_of(buffer),
        [&] { vk.DestroyBuffer(device, buffer, nullptr); });

    VkBuffer sized = make_buffer(context, 4096);
    VkMemoryRequirements requirements{};
    vk.GetBufferMemoryRequirements(device, sized, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    for (uint32_t i = 0; i < 32; ++i)
        if (requirements.memoryTypeBits & (1u << i)) { allocate.memoryTypeIndex = i; break; }
    VkDeviceMemory memory = VK_NULL_HANDLE;
    NEED(vk.AllocateMemory(device, &allocate, nullptr, &memory) == VK_SUCCESS);
    check("memory", VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_MEMORY_EXT, key_of(memory),
        [&] { vk.FreeMemory(device, memory, nullptr); });
    vk.DestroyBuffer(device, sized, nullptr);

    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED(vk.CreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    check("fence", VK_DEBUG_REPORT_OBJECT_TYPE_FENCE_EXT, key_of(fence),
        [&] { vk.DestroyFence(device, fence, nullptr); });

    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    NEED(vk.CreateSemaphore(device, &semaphore_info, nullptr, &semaphore) == VK_SUCCESS);
    check("semaphore", VK_DEBUG_REPORT_OBJECT_TYPE_SEMAPHORE_EXT, key_of(semaphore),
        [&] { vk.DestroySemaphore(device, semaphore, nullptr); });

    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = sizeof(module_template);
    module_info.pCode = module_template;
    VkShaderModule module = VK_NULL_HANDLE;
    NEED(vk.CreateShaderModule(device, &module_info, nullptr, &module) == VK_SUCCESS);
    check("shader-module", VK_DEBUG_REPORT_OBJECT_TYPE_SHADER_MODULE_EXT, key_of(module),
        [&] { vk.DestroyShaderModule(device, module, nullptr); });

    VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_VERTEX_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_layout_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_layout_info.bindingCount = 1;
    set_layout_info.pBindings = &binding;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE, other_layout = VK_NULL_HANDLE;
    NEED(vk.CreateDescriptorSetLayout(device, &set_layout_info, nullptr, &set_layout) ==
        VK_SUCCESS);
    NEED(vk.CreateDescriptorSetLayout(device, &set_layout_info, nullptr, &other_layout) ==
        VK_SUCCESS);

    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    NEED(vk.CreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    check("pipeline-layout", VK_DEBUG_REPORT_OBJECT_TYPE_PIPELINE_LAYOUT_EXT,
        key_of(layout), [&] { vk.DestroyPipelineLayout(device, layout, nullptr); });

    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 2;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &pool_size;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    NEED(vk.CreateDescriptorPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo set_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    set_info.descriptorPool = pool;
    set_info.descriptorSetCount = 1;
    set_info.pSetLayouts = &other_layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    NEED(vk.AllocateDescriptorSets(device, &set_info, &set) == VK_SUCCESS);
    check("descriptor-set", VK_DEBUG_REPORT_OBJECT_TYPE_DESCRIPTOR_SET_EXT, key_of(set),
        [&] { NEED(vk.ResetDescriptorPool(device, pool, 0) == VK_SUCCESS); });
    check("descriptor-pool", VK_DEBUG_REPORT_OBJECT_TYPE_DESCRIPTOR_POOL_EXT,
        key_of(pool), [&] { vk.DestroyDescriptorPool(device, pool, nullptr); });
    check("descriptor-set-layout",
        VK_DEBUG_REPORT_OBJECT_TYPE_DESCRIPTOR_SET_LAYOUT_EXT, key_of(set_layout),
        [&] { vk.DestroyDescriptorSetLayout(device, set_layout, nullptr); });
    vk.DestroyDescriptorSetLayout(device, other_layout, nullptr);

    VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event = VK_NULL_HANDLE;
    NEED(vk.CreateEvent(device, &event_info, nullptr, &event) == VK_SUCCESS);
    check("event", VK_DEBUG_REPORT_OBJECT_TYPE_EVENT_EXT, key_of(event),
        [&] { vk.DestroyEvent(device, event, nullptr); });

    VkPipelineCacheCreateInfo cache_info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    VkPipelineCache pipeline_cache = VK_NULL_HANDLE;
    NEED(vk.CreatePipelineCache(device, &cache_info, nullptr, &pipeline_cache) == VK_SUCCESS);
    check("pipeline-cache", VK_DEBUG_REPORT_OBJECT_TYPE_PIPELINE_CACHE_EXT,
        key_of(pipeline_cache),
        [&] { vk.DestroyPipelineCache(device, pipeline_cache, nullptr); });

    VkCommandPoolCreateInfo command_pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool command_pool = VK_NULL_HANDLE;
    NEED(vk.CreateCommandPool(device, &command_pool_info, nullptr, &command_pool) ==
        VK_SUCCESS);
    VkCommandBufferAllocateInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    command_info.commandPool = command_pool;
    command_info.commandBufferCount = 1;
    VkCommandBuffer commands = VK_NULL_HANDLE;
    NEED(vk.AllocateCommandBuffers(device, &command_info, &commands) == VK_SUCCESS);
    check("command-buffer", VK_DEBUG_REPORT_OBJECT_TYPE_COMMAND_BUFFER_EXT,
        key_of(commands),
        [&] { vk.FreeCommandBuffers(device, command_pool, 1, &commands); });
    check("command-pool", VK_DEBUG_REPORT_OBJECT_TYPE_COMMAND_POOL_EXT,
        key_of(command_pool),
        [&] { vk.DestroyCommandPool(device, command_pool, nullptr); });

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {4096, 1, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage image = VK_NULL_HANDLE;
    NEED(vk.CreateImage(device, &image_info, nullptr, &image) == VK_SUCCESS);
    check("image", VK_DEBUG_REPORT_OBJECT_TYPE_IMAGE_EXT, key_of(image),
        [&] { vk.DestroyImage(device, image, nullptr); });
    if (context.queue_flags & VK_QUEUE_GRAPHICS_BIT) {
        const auto create_pool = reinterpret_cast<PFN_vkCreateQueryPool>(
            context.gdpa(device, "vkCreateQueryPool"));
        const auto destroy_pool = reinterpret_cast<PFN_vkDestroyQueryPool>(
            context.gdpa(device, "vkDestroyQueryPool"));
        NEED(create_pool && destroy_pool);
        VkQueryPoolCreateInfo query_info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        query_info.queryType = VK_QUERY_TYPE_OCCLUSION;
        query_info.queryCount = 1;
        VkQueryPool queries = VK_NULL_HANDLE;
        NEED(create_pool(device, &query_info, nullptr, &queries) == VK_SUCCESS);
        check("query-pool", VK_DEBUG_REPORT_OBJECT_TYPE_QUERY_POOL_EXT, key_of(queries),
            [&] { destroy_pool(device, queries, nullptr); });
    }
    std::printf("path=%s forget objects_checked=%u\n", context.path->label, objects);
}

static void begin(Context &context, VkCommandBuffer buffer, bool secondary)
{
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (secondary) info.pInheritanceInfo = &inheritance;
    NEED(context.vk.BeginCommandBuffer(buffer, &info) == VK_SUCCESS);
}

static VkDebugMarkerMarkerInfoEXT marker(const char *name)
{
    VkDebugMarkerMarkerInfoEXT info{VK_STRUCTURE_TYPE_DEBUG_MARKER_MARKER_INFO_EXT};
    info.pMarkerName = name;
    info.color[0] = 0.25f;
    info.color[1] = 0.5f;
    info.color[2] = 0.75f;
    info.color[3] = 1.0f;
    return info;
}

/* vkCmdDebugMarkerBegin/End/InsertEXT: recording, release and failure. */
static void check_command_markers(Context &context)
{
    current_section = "command-markers";
    Table &vk = context.vk;
    VkDevice device = context.device;
    Ledger pool_ledger;
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool = VK_NULL_HANDLE;
    NEED(vk.CreateCommandPool(device, &pool_info, &pool_ledger.callbacks, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 2;
    VkCommandBuffer buffers[2] = {};
    NEED(vk.AllocateCommandBuffers(device, &allocate, buffers) == VK_SUCCESS);
    const size_t idle = pool_ledger.count();
    const float color[4] = {0.25f, 0.5f, 0.75f, 1.0f};

    // A region opened in one command buffer may be closed in another.
    begin(context, buffers[0], false);
    auto region = marker("osvgpu-marker-region");
    vk.CmdDebugMarkerBeginEXT(buffers[0], &region);
    EXPECT(pool_ledger.count() == idle + 1);
    EXPECT(pool_ledger.holding("osvgpu-marker-region") == 1);
    EXPECT(pool_ledger.holding(color, sizeof(color)) == 1);
    auto point = marker("osvgpu-marker-point");
    vk.CmdDebugMarkerInsertEXT(buffers[0], &point);
    EXPECT(pool_ledger.count() == idle + 2);
    EXPECT(pool_ledger.holding("osvgpu-marker-point") == 1);
    EXPECT(vk.EndCommandBuffer(buffers[0]) == VK_SUCCESS);
    begin(context, buffers[1], false);
    vk.CmdDebugMarkerEndEXT(buffers[1]);
    EXPECT(pool_ledger.count() == idle + 3);
    EXPECT(vk.EndCommandBuffer(buffers[1]) == VK_SUCCESS);

    // Reset releases the records of that command buffer only.
    EXPECT(vk.ResetCommandBuffer(buffers[1], 0) == VK_SUCCESS);
    EXPECT(pool_ledger.count() == idle + 2);
    EXPECT(vk.ResetCommandPool(device, pool, 0) == VK_SUCCESS);
    EXPECT(pool_ledger.count() == idle);
    EXPECT(pool_ledger.holding("osvgpu-marker-region") == 0);

    // A record that cannot be allocated fails the recording, for each command.
    for (int which = 0; which < 3; ++which) {
        EXPECT(vk.ResetCommandBuffer(buffers[0], 0) == VK_SUCCESS);
        begin(context, buffers[0], false);
        pool_ledger.allowed = 0;
        const unsigned refused = pool_ledger.refused;
        if (which == 0) vk.CmdDebugMarkerBeginEXT(buffers[0], &region);
        if (which == 1) vk.CmdDebugMarkerEndEXT(buffers[0]);
        if (which == 2) vk.CmdDebugMarkerInsertEXT(buffers[0], &point);
        pool_ledger.allowed = -1;
        EXPECT(pool_ledger.refused == refused + 1);
        const VkResult ended = vk.EndCommandBuffer(buffers[0]);
        EXPECT(ended == VK_ERROR_OUT_OF_HOST_MEMORY);
        std::printf("path=%s marker command=%d allocation_failure end=%d\n",
            context.path->label, which, ended);
    }
    // The buffer records again after a reset.
    EXPECT(vk.ResetCommandBuffer(buffers[0], 0) == VK_SUCCESS);
    begin(context, buffers[0], false);
    vk.CmdDebugMarkerBeginEXT(buffers[0], &region);
    vk.CmdDebugMarkerEndEXT(buffers[0]);
    EXPECT(vk.EndCommandBuffer(buffers[0]) == VK_SUCCESS);
    // Freeing a command buffer and destroying the pool release the records.
    vk.FreeCommandBuffers(device, pool, 1, &buffers[0]);
    EXPECT(pool_ledger.holding("osvgpu-marker-region") == 0);
    begin(context, buffers[1], false);
    vk.CmdDebugMarkerInsertEXT(buffers[1], &point);
    EXPECT(vk.EndCommandBuffer(buffers[1]) == VK_SUCCESS);
    EXPECT(pool_ledger.holding("osvgpu-marker-point") == 1);
    vk.DestroyCommandPool(device, pool, &pool_ledger.callbacks);
    EXPECT(pool_ledger.count() == 0);
}

#ifndef OSVGPU_WDDM_FIXTURE
struct HostBuffer {
    VkBuffer handle = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
};
// Released miniport 357 only runs some copy shapes; 4096 bytes at offset 0 is
// the shape the other transfer tests use.
static constexpr VkDeviceSize copy_bytes = 4096;

static HostBuffer host_buffer(Context &context)
{
    HostBuffer buffer;
    buffer.handle = make_buffer(context, copy_bytes);
    VkMemoryRequirements requirements{};
    context.vk.GetBufferMemoryRequirements(context.device, buffer.handle, &requirements);
    VkPhysicalDeviceMemoryProperties properties{};
    context.memory_properties(context.physical, &properties);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    const VkMemoryPropertyFlags wanted =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    allocate.memoryTypeIndex = UINT32_MAX;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i)
        if ((requirements.memoryTypeBits & (1u << i)) &&
            (properties.memoryTypes[i].propertyFlags & wanted) == wanted) {
            allocate.memoryTypeIndex = i;
            break;
        }
    NEED(allocate.memoryTypeIndex != UINT32_MAX);
    NEED(context.vk.AllocateMemory(context.device, &allocate, nullptr, &buffer.memory) ==
        VK_SUCCESS);
    NEED(context.vk.BindBufferMemory(context.device, buffer.handle, buffer.memory, 0) ==
        VK_SUCCESS);
    void *mapped = nullptr;
    NEED(context.vk.MapMemory(context.device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &mapped) ==
        VK_SUCCESS);
    buffer.data = static_cast<uint8_t *>(mapped);
    return buffer;
}

static void drop(Context &context, HostBuffer &buffer)
{
    context.vk.UnmapMemory(context.device, buffer.memory);
    context.vk.DestroyBuffer(context.device, buffer.handle, nullptr);
    context.vk.FreeMemory(context.device, buffer.memory, nullptr);
}

/* Work recorded between markers, in a secondary too, runs on the GPU. */
static void check_marked_submission(Context &context)
{
    current_section = "marked-submission";
    Table &vk = context.vk;
    VkDevice device = context.device;
    HostBuffer source = host_buffer(context), middle = host_buffer(context),
        destination = host_buffer(context);
    for (VkDeviceSize i = 0; i < copy_bytes; ++i) {
        source.data[i] = static_cast<uint8_t>(i * 7 + 3);
        middle.data[i] = destination.data[i] = 0x5a;
    }
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool = VK_NULL_HANDLE;
    NEED(vk.CreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer primary = VK_NULL_HANDLE, secondary = VK_NULL_HANDLE;
    NEED(vk.AllocateCommandBuffers(device, &allocate, &primary) == VK_SUCCESS);
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    NEED(vk.AllocateCommandBuffers(device, &allocate, &secondary) == VK_SUCCESS);
    const VkBufferCopy whole{0, 0, copy_bytes};
    auto outer = marker("osvgpu-marker-submit-outer");
    auto inner = marker("osvgpu-marker-submit-inner");
    begin(context, secondary, true);
    vk.CmdDebugMarkerBeginEXT(secondary, &inner);
    // The first copy's writes are read by this one.
    VkMemoryBarrier copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    copied.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    copied.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vk.CmdPipelineBarrier(secondary, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &copied, 0, nullptr, 0, nullptr);
    vk.CmdCopyBuffer(secondary, middle.handle, destination.handle, 1, &whole);
    vk.CmdDebugMarkerEndEXT(secondary);
    NEED(vk.EndCommandBuffer(secondary) == VK_SUCCESS);
    begin(context, primary, false);
    vk.CmdDebugMarkerInsertEXT(primary, &outer);
    vk.CmdDebugMarkerBeginEXT(primary, &outer);
    vk.CmdCopyBuffer(primary, source.handle, middle.handle, 1, &whole);
    vk.CmdDebugMarkerInsertEXT(primary, &inner);
    vk.CmdExecuteCommands(primary, 1, &secondary);
    VkMemoryBarrier visible{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    visible.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    visible.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vk.CmdPipelineBarrier(primary, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &visible, 0, nullptr, 0, nullptr);
    vk.CmdDebugMarkerEndEXT(primary);
    NEED(vk.EndCommandBuffer(primary) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    NEED(vk.CreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    VkQueue queue = VK_NULL_HANDLE;
    vk.GetDeviceQueue(device, 0, 0, &queue);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &primary;
    NEED(vk.QueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    NEED(vk.WaitForFences(device, 1, &fence, VK_TRUE, 10000000000ull) == VK_SUCCESS);
    const bool same = !std::memcmp(source.data, destination.data, copy_bytes);
    EXPECT(same);
    std::printf("path=%s marked submission bytes=%u destination_matches=%d\n",
        context.path->label, static_cast<unsigned>(copy_bytes), same);
    vk.DestroyFence(device, fence, nullptr);
    vk.DestroyCommandPool(device, pool, nullptr);
    drop(context, source);
    drop(context, middle);
    drop(context, destination);
}
#endif

// VK_EXT_debug_marker depends on the instance extension VK_EXT_debug_report. On
// an instance that did not enable it the extension is unsupported: not listed
// and its commands do not resolve.
static void check_without_debug_report(const Path &path)
{
    current_section = "without-dependency";
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pNext = path.instance_chain;
    info.pApplicationInfo = &application;
    if (path.instance_chain_extension) {
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &path.instance_chain_extension;
    }
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        path.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create);
    Context context;
    context.path = &path;
    NEED(create(&info, nullptr, &context.instance) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at, fixture::probe};
    osvgpu_vulkan_set_discovery_backend(context.instance, &backend);
#endif
    const auto lookup = [&](const char *name) { return path.gipa(context.instance, name); };
    const auto devices = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        lookup("vkEnumeratePhysicalDevices"));
    uint32_t count = 1;
    NEED(devices(context.instance, &count, &context.physical) >= 0 && count == 1);
    context.create_device = reinterpret_cast<PFN_vkCreateDevice>(lookup("vkCreateDevice"));
    context.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(lookup("vkGetDeviceProcAddr"));
    // Every device command from here on goes through the limit gates.
    limit_gates::begin(context.instance, context.physical, path.gipa, context.gdpa);
    context.gdpa = limit_gates::get_device_proc_addr;
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        lookup("vkEnumerateDeviceExtensionProperties"));
    NEED(context.create_device && context.gdpa && enumerate);
    uint32_t total = 0;
    NEED(enumerate(context.physical, nullptr, &total, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> extensions(total + 4);
    uint32_t written = total + 4;
    NEED(enumerate(context.physical, nullptr, &written, extensions.data()) == VK_SUCCESS);
    EXPECT(written == total);
    unsigned marker = 0;
    for (uint32_t i = 0; i < written; ++i) {
        marker += !std::strcmp(extensions[i].extensionName, VK_EXT_DEBUG_MARKER_EXTENSION_NAME);
    }
    EXPECT(marker == 0);
    // Every shorter capacity is incomplete and writes exactly that many.
    for (uint32_t capacity = 0; capacity < total; ++capacity) {
        uint32_t part = capacity;
        EXPECT(enumerate(context.physical, nullptr, &part, extensions.data()) ==
            VK_INCOMPLETE && part == capacity);
    }
#ifdef OSVGPU_WDDM_FIXTURE
    // Requesting an unsupported extension fails.
    {
        const float priority = 1.0f;
        VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queue.queueCount = 1;
        queue.pQueuePriorities = &priority;
        const char *name = VK_EXT_DEBUG_MARKER_EXTENSION_NAME;
        VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
        device_info.queueCreateInfoCount = 1;
        device_info.pQueueCreateInfos = &queue;
        device_info.enabledExtensionCount = 1;
        device_info.ppEnabledExtensionNames = &name;
        VkDevice refused = VK_NULL_HANDLE;
        ROBUST(context.create_device(context.physical, &device_info, nullptr, &refused) ==
            VK_ERROR_EXTENSION_NOT_PRESENT);
        ROBUST(!refused);
        if (refused) close_device(context, refused, nullptr);
    }
#endif
    VkDevice device = open_device(context, {}, nullptr);
#define MARKER_ABSENT(name) EXPECT(context.gdpa(device, "vk" #name) == nullptr);
    MARKER_COMMANDS(MARKER_ABSENT)
#undef MARKER_ABSENT
    close_device(context, device, nullptr);
    // On the ICD's own entry points nothing else can answer for the names.
    if (path.direct) {
#define MARKER_UNRESOLVED(name) EXPECT(path.gipa(context.instance, "vk" #name) == nullptr);
        MARKER_COMMANDS(MARKER_UNRESOLVED)
#undef MARKER_UNRESOLVED
    }
    std::printf("path=%s without VK_EXT_debug_report: %u device extensions, debug_marker=%u\n",
        path.label, total, marker);
    reinterpret_cast<PFN_vkDestroyInstance>(lookup("vkDestroyInstance"))(
        context.instance, nullptr);
}

static void run_path(const Path &path)
{
    current_path = path.label;
    check_without_debug_report(path);
    current_section = "instance";
    Context context;
    context.path = &path;
    std::vector<const char *> instance_extensions{VK_EXT_DEBUG_REPORT_EXTENSION_NAME};
    if (path.instance_chain_extension)
        instance_extensions.push_back(path.instance_chain_extension);
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pNext = path.instance_chain;
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = static_cast<uint32_t>(instance_extensions.size());
    info.ppEnabledExtensionNames = instance_extensions.data();
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        path.gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(create);
    NEED(create(&info, nullptr, &context.instance) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at, fixture::probe};
    osvgpu_vulkan_set_discovery_backend(context.instance, &backend);
#endif
    const auto lookup = [&](const char *name) { return path.gipa(context.instance, name); };
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        lookup("vkEnumeratePhysicalDevices"));
    uint32_t count = 1;
    NEED(enumerate(context.instance, &count, &context.physical) >= 0 && count == 1);
    context.create_device = reinterpret_cast<PFN_vkCreateDevice>(lookup("vkCreateDevice"));
    context.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(lookup("vkGetDeviceProcAddr"));
    // Every device command from here on goes through the limit gates.
    limit_gates::begin(context.instance, context.physical, path.gipa, context.gdpa);
    context.gdpa = limit_gates::get_device_proc_addr;
    context.memory_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        lookup("vkGetPhysicalDeviceMemoryProperties"));
    NEED(context.create_device && context.gdpa && context.memory_properties);

    const auto families = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        lookup("vkGetPhysicalDeviceQueueFamilyProperties"));
    NEED(families);
    uint32_t family_count = 1;
    VkQueueFamilyProperties family{};
    families(context.physical, &family_count, &family);
    NEED(family_count == 1);
    context.queue_flags = family.queueFlags;
    std::printf("path=%s queue graphics=%d compute=%d\n", path.label,
        (family.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0,
        (family.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0);

    check_dispatch(context);

    Ledger ledger;
    current_section = "device";
    // The 4096-wide linear image of destroy-forgets, within what the driver
    // reports.
    {
        const auto format = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
            lookup("vkGetPhysicalDeviceImageFormatProperties"));
        NEED(format);
        VkImageFormatProperties limits{};
        NEED(format(context.physical, VK_FORMAT_R8_UNORM, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_LINEAR, VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
            VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, &limits) == VK_SUCCESS);
        // The one image of this runner: 4096x1x1, one mip, one layer, one sample.
        NEED(limits.maxExtent.width >= 4096 && limits.maxExtent.height >= 1 &&
            limits.maxExtent.depth >= 1 && limits.maxMipLevels >= 1 &&
            limits.maxArrayLayers >= 1 && (limits.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    }
    context.device = open_device(context,
        {VK_EXT_DEBUG_MARKER_EXTENSION_NAME,
            // The ICD creates transfer images only with this one.
            VK_KHR_MAINTENANCE1_EXTENSION_NAME},
        &ledger.callbacks);
#define LOAD(name) context.vk.name = reinterpret_cast<PFN_vk##name>( \
    context.gdpa(context.device, "vk" #name)); NEED(context.vk.name);
    DEVICE_COMMANDS(LOAD) MARKER_COMMANDS(LOAD)
#undef LOAD
    check_names(context, ledger);
    check_tags(context, ledger);
    check_destroy_forgets(context, ledger);
    check_command_markers(context);
#ifndef OSVGPU_WDDM_FIXTURE
    check_marked_submission(context);
#endif

    // The device and its queue stay named until the device is destroyed.
    current_section = "teardown";
    VkQueue queue = VK_NULL_HANDLE;
    context.vk.GetDeviceQueue(context.device, 0, 0, &queue);
    EXPECT(set_name(context, VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_EXT,
        key_of(context.device), "osvgpu-name-of-the-device") == VK_SUCCESS);
    EXPECT(set_name(context, VK_DEBUG_REPORT_OBJECT_TYPE_QUEUE_EXT, key_of(queue),
        "osvgpu-name-of-the-queue") == VK_SUCCESS);
    EXPECT(set_tag(context, VK_DEBUG_REPORT_OBJECT_TYPE_DEVICE_EXT,
        key_of(context.device), 2, "osvgpu-tag-of-the-device", 25) == VK_SUCCESS);
    EXPECT(ledger.holding("osvgpu-name-of-the-device") == 1);
    EXPECT(ledger.holding("osvgpu-name-of-the-queue") == 1);
    close_device(context, context.device, &ledger.callbacks);
    EXPECT(ledger.count() == 0);
    std::printf("path=%s device ledger after destroy=%zu\n", path.label, ledger.count());

    reinterpret_cast<PFN_vkDestroyInstance>(lookup("vkDestroyInstance"))(
        context.instance, nullptr);
    std::printf("path=%s done checks=%u failures=%u\n", path.label, checks, failures);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_WDDM_FIXTURE
    if (argc == 2 && !std::strcmp(argv[1], "graphics")) {
        fixture::graphics = true;
    } else if (argc != 1) {
        std::fprintf(stderr, "usage: %s [graphics]\n", argv[0]);
        return 2;
    }
    std::printf("mode=offline-fixture (no submission) graphics=%d\n", fixture::graphics);
    const Path direct{"icd-fixture",
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr), true,
        nullptr, nullptr};
    run_path(direct);
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse_debug_marker(argc, argv, args))
        return vulkan_probe::finish("arguments", 2);
    if (probe_running_under_wine())
        return vulkan_probe::finish("native Vulkan on Wine", 2);
    if (argc == 3 && !std::strcmp(argv[1], "installed")) {
        // The loader picks the installed driver.
        const HMODULE loader = LoadLibraryA(argv[2]);
        if (!loader) {
            std::fprintf(stderr, "cannot load the loader\n");
            return vulkan_probe::finish("vulkan setup", 2);
        }
        const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
        if (!raw)
            return vulkan_probe::finish("vulkan setup", 2);
        PFN_vkGetInstanceProcAddr gipa = nullptr;
        std::memcpy(&gipa, &raw, sizeof(raw));
        const Path installed{"installed", gipa, false, nullptr, nullptr};
        run_path(installed);
        std::printf("checks=%u failures=%u\n", checks, failures);
        limit_gates::summary();
        const bool failed = failures || robustness_failures;
        std::puts(failed ? "RESULT FAIL" : "RESULT PASS");
        return vulkan_probe::finish("vulkan checks", failed ? 1 : 0);
    }
    const HMODULE loader = LoadLibraryA(argv[1]);
    const HMODULE icd = LoadLibraryA(argv[2]);
    if (!loader || !icd) {
        std::fprintf(stderr, "cannot load the loader or the ICD\n");
        return vulkan_probe::finish("vulkan setup", 2);
    }
    char text[MAX_PATH]{};
    GetModuleFileNameA(loader, text, sizeof(text));
    std::printf("loader=%s\n", text);
    GetModuleFileNameA(icd, text, sizeof(text));
    std::printf("icd=%s\n", text);
    const auto export_of = [](HMODULE module, const char *name) {
        const FARPROC raw = GetProcAddress(module, name);
        PFN_vkGetInstanceProcAddr function = nullptr;
        std::memcpy(&function, &raw, sizeof(raw));
        NEED(function);
        return function;
    };
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    {
        const auto raw = export_of(icd, "vk_icdGetInstanceProcAddr");
        std::memcpy(&driver.pfnGetInstanceProcAddr, &raw, sizeof(raw));
    }
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
    list.driverCount = 1;
    list.pDrivers = &driver;
    if (argc < 4 || !std::strcmp(argv[3], "loader")) {
        const Path through_loader{"loader", export_of(loader, "vkGetInstanceProcAddr"), false,
            &list, VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME};
        run_path(through_loader);
    }
    if (argc < 4 || !std::strcmp(argv[3], "icd")) {
        const Path direct{"icd", export_of(icd, "vk_icdGetInstanceProcAddr"), true,
            nullptr, nullptr};
        run_path(direct);
    }
#endif
    std::printf("checks=%u failures=%u\n", checks, failures);
    std::printf("robustness (not application-valid usage) checks=%u failures=%u\n", robustness_checks,
        robustness_failures);
    limit_gates::summary();
    const bool failed = failures || robustness_failures;
    std::puts(failed ? "RESULT FAIL" : "RESULT PASS");
#ifndef OSVGPU_WDDM_FIXTURE
    return vulkan_probe::finish("vulkan checks", failed ? 1 : 0);
#else
    return failed ? 1 : 0;
#endif
}
