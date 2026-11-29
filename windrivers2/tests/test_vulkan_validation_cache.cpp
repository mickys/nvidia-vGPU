// SPDX-License-Identifier: MIT
// VK_EXT_validation_cache: cache creation, data, merge, destruction and the
// cache structure on shader modules and pipeline stages. Every observable is the
// data vkGetValidationCacheDataEXT returns, or the allocation callbacks.
//
// Every call of the native forms is valid usage. The fixture adds cases outside
// it (unknown structures, damaged initial data, a null cache in the structure),
// counted as robustness only.
//
//   test_vulkan_validation_cache.exe installed <vulkan-1.dll>
//   test_vulkan_validation_cache.exe <vulkan-1.dll> <icd.dll> [loader|icd]
//   test_vulkan_validation_cache_fixture.exe [<vertex.spv> <fragment.spv> <compute.spv>]
//
// On a graphics or compute queue the native forms read vertex.spv, fragment.spv
// and compute.spv from the current directory.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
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
#define NEED(expression) do { \
    if (!expect_at((expression), #expression, __LINE__, false)) { \
        std::puts("RESULT FAIL"); \
        std::fflush(stdout); \
        std::exit(1); \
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

#define CACHE_COMMANDS(X) \
    X(CreateValidationCacheEXT) X(DestroyValidationCacheEXT) X(MergeValidationCachesEXT) \
    X(GetValidationCacheDataEXT)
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
    DEVICE_COMMANDS(DECLARE) CACHE_COMMANDS(DECLARE)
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

/* Extension list and per-device command lookup. */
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
    unsigned cache = 0;
    for (const auto &extension : extensions)
        if (!std::strcmp(extension.extensionName, VK_EXT_VALIDATION_CACHE_EXTENSION_NAME)) {
            ++cache;
            EXPECT(extension.specVersion == VK_EXT_VALIDATION_CACHE_SPEC_VERSION);
        }
    // No instance dependency: listed on a plain 1.0 instance.
    EXPECT(cache == 1);
    for (bool enabled : {false, true}) {
        std::vector<const char *> names;
        if (enabled) names.push_back(VK_EXT_VALIDATION_CACHE_EXTENSION_NAME);
        VkDevice device = open_device(context, names, nullptr);
#define CACHE_LOOKUP(name) EXPECT((context.gdpa(device, "vk" #name) != nullptr) == enabled);
        CACHE_COMMANDS(CACHE_LOOKUP)
#undef CACHE_LOOKUP
        close_device(context, device, nullptr);
    }
    if (context.path->direct) {
#define INSTANCE_LOOKUP(name) EXPECT(context.path->gipa(context.instance, "vk" #name) != nullptr); \
        EXPECT(context.path->gipa(VK_NULL_HANDLE, "vk" #name) == nullptr);
        CACHE_COMMANDS(INSTANCE_LOOKUP)
#undef INSTANCE_LOOKUP
    }
    std::printf("path=%s dispatch done\n", context.path->label);
}

static std::vector<uint32_t> module_variant(uint32_t value)
{
    std::vector<uint32_t> code(module_template, module_template + module_words);
    code[30] = value;
    return code;
}

// Creates and destroys a module, naming "cache" when it is not null.
static VkResult touch_module(Context &context, VkValidationCacheEXT cache, uint32_t value)
{
    const auto code = module_variant(value);
    VkShaderModuleValidationCacheCreateInfoEXT chain{
        VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT};
    chain.validationCache = cache;
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    if (cache) info.pNext = &chain;
    info.codeSize = code.size() * sizeof(uint32_t);
    info.pCode = code.data();
    VkShaderModule module = VK_NULL_HANDLE;
    const VkResult result = context.vk.CreateShaderModule(context.device, &info, nullptr,
        &module);
    if (result == VK_SUCCESS) {
        if (!module) return VK_ERROR_UNKNOWN;
        context.vk.DestroyShaderModule(context.device, module, nullptr);
    }
    return result;
}

static VkValidationCacheEXT make_cache(Context &context, const std::vector<uint8_t> &initial)
{
    VkValidationCacheCreateInfoEXT info{VK_STRUCTURE_TYPE_VALIDATION_CACHE_CREATE_INFO_EXT};
    info.initialDataSize = initial.size();
    info.pInitialData = initial.empty() ? nullptr : initial.data();
    VkValidationCacheEXT cache = VK_NULL_HANDLE;
    NEED(context.vk.CreateValidationCacheEXT(context.device, &info, nullptr, &cache) ==
        VK_SUCCESS);
    NEED(cache != VK_NULL_HANDLE);
    return cache;
}

static std::vector<uint8_t> cache_data(Context &context, VkValidationCacheEXT cache)
{
    size_t size = 0;
    NEED(context.vk.GetValidationCacheDataEXT(context.device, cache, &size, nullptr) ==
        VK_SUCCESS);
    std::vector<uint8_t> data(size + 8, 0xcc);
    size_t written = size;
    NEED(context.vk.GetValidationCacheDataEXT(context.device, cache, &written, data.data()) ==
        VK_SUCCESS);
    EXPECT(written == size);
    for (size_t i = size; i < data.size(); ++i) NEED(data[i] == 0xcc);
    data.resize(size);
    return data;
}

static constexpr size_t header_bytes = 8 + VK_UUID_SIZE, entry_bytes = 16;

// Four threads add overlapping ranges to one cache at the same time. The cache
// grows large enough that an insertion moves many entries.
static constexpr uint32_t thread_modules_each = 2000, thread_stride = thread_modules_each / 2;
static constexpr uint32_t thread_union = 3 * thread_stride + thread_modules_each;
struct ThreadWork {
    Context *context;
    VkValidationCacheEXT cache;
    uint32_t first;
    HANDLE start;
    bool ok;
};
static DWORD WINAPI thread_modules(LPVOID parameter)
{
    auto *work = static_cast<ThreadWork *>(parameter);
    WaitForSingleObject(work->start, INFINITE);
    for (uint32_t i = 0; i < thread_modules_each; ++i)
        work->ok &= touch_module(*work->context, work->cache, work->first + i) == VK_SUCCESS;
    return 0;
}

static void check_validation_cache(Context &context)
{
    current_section = "validation-cache";
    Table &vk = context.vk;
    VkDevice device = context.device;
    const auto size_of = [&](VkValidationCacheEXT cache) {
        return cache_data(context, cache).size();
    };

    VkValidationCacheEXT cache = make_cache(context, {});
    auto empty = cache_data(context, cache);
    NEED(empty.size() == header_bytes);
    uint32_t header[2];
    std::memcpy(header, empty.data(), sizeof(header));
    EXPECT(header[0] == header_bytes);
    EXPECT(header[1] == VK_VALIDATION_CACHE_HEADER_VERSION_ONE_EXT);
    const uint8_t zero[VK_UUID_SIZE] = {};
    EXPECT(std::memcmp(empty.data() + 8, zero, VK_UUID_SIZE) != 0);

    // A module created with the cache is remembered once.
    EXPECT(touch_module(context, cache, 1) == VK_SUCCESS);
    const auto one = cache_data(context, cache);
    EXPECT(one.size() == header_bytes + entry_bytes);
    EXPECT(touch_module(context, cache, 1) == VK_SUCCESS);
    EXPECT(cache_data(context, cache) == one);
    // A module created without it is not.
    EXPECT(touch_module(context, VK_NULL_HANDLE, 2) == VK_SUCCESS);
    EXPECT(cache_data(context, cache) == one);
    EXPECT(touch_module(context, cache, 2) == VK_SUCCESS);
    EXPECT(touch_module(context, cache, 3) == VK_SUCCESS);
    const auto three = cache_data(context, cache);
    EXPECT(three.size() == header_bytes + 3 * entry_bytes);

    // The data does not depend on the order of insertion.
    VkValidationCacheEXT reversed = make_cache(context, {});
    for (uint32_t value = 3; value; --value)
        EXPECT(touch_module(context, reversed, value) == VK_SUCCESS);
    EXPECT(cache_data(context, reversed) == three);

    // Data loads into a new cache, which then knows those modules.
    VkValidationCacheEXT loaded = make_cache(context, three);
    EXPECT(cache_data(context, loaded) == three);
    for (uint32_t value = 1; value <= 3; ++value)
        EXPECT(touch_module(context, loaded, value) == VK_SUCCESS);
    EXPECT(cache_data(context, loaded) == three);
    EXPECT(touch_module(context, loaded, 4) == VK_SUCCESS);
    EXPECT(size_of(loaded) == header_bytes + 4 * entry_bytes);

    // Short buffers: VK_INCOMPLETE, whole entries only, nothing past the size.
    const size_t sizes[] = {0, header_bytes - 1, header_bytes, header_bytes + entry_bytes - 1,
        header_bytes + entry_bytes, header_bytes + 2 * entry_bytes + 5,
        header_bytes + 3 * entry_bytes - 1};
    for (size_t offered : sizes) {
        std::vector<uint8_t> out(three.size() + 16, 0xcc);
        size_t written = offered;
        EXPECT(vk.GetValidationCacheDataEXT(device, cache, &written, out.data()) ==
            VK_INCOMPLETE);
        const size_t want = offered < header_bytes ? 0
            : header_bytes + (offered - header_bytes) / entry_bytes * entry_bytes;
        EXPECT(written == want);
        EXPECT(written <= offered);
        EXPECT(!std::memcmp(out.data(), three.data(), written));
        bool untouched = true;
        for (size_t i = written; i < out.size(); ++i) untouched &= out[i] == 0xcc;
        EXPECT(untouched);
        // What a truncated query returned is valid initial data.
        if (written) {
            out.resize(written);
            VkValidationCacheEXT partial = make_cache(context, out);
            EXPECT(cache_data(context, partial) == out);
            vk.DestroyValidationCacheEXT(device, partial, nullptr);
        }
    }
    std::vector<uint8_t> roomy(three.size() + 32, 0xcc);
    size_t written = roomy.size();
    EXPECT(vk.GetValidationCacheDataEXT(device, cache, &written, roomy.data()) == VK_SUCCESS);
    EXPECT(written == three.size());
    EXPECT(roomy[three.size()] == 0xcc);

    // Merge gives the union and leaves the sources alone.
    VkValidationCacheEXT a = make_cache(context, {}), b = make_cache(context, {}),
        c = make_cache(context, {}), expected = make_cache(context, {});
    EXPECT(touch_module(context, a, 10) == VK_SUCCESS);
    EXPECT(touch_module(context, b, 11) == VK_SUCCESS);
    EXPECT(touch_module(context, c, 10) == VK_SUCCESS);
    EXPECT(touch_module(context, c, 12) == VK_SUCCESS);
    for (uint32_t value = 10; value <= 12; ++value)
        EXPECT(touch_module(context, expected, value) == VK_SUCCESS);
    const auto b_before = cache_data(context, b), c_before = cache_data(context, c);
    const VkValidationCacheEXT sources[] = {b, c};
    EXPECT(vk.MergeValidationCachesEXT(device, a, 2, sources) == VK_SUCCESS);
    EXPECT(cache_data(context, a) == cache_data(context, expected));
    EXPECT(cache_data(context, b) == b_before);
    EXPECT(cache_data(context, c) == c_before);
    EXPECT(vk.MergeValidationCachesEXT(device, a, 2, sources) == VK_SUCCESS);
    EXPECT(cache_data(context, a) == cache_data(context, expected));

    // Allocation failures, with the cache's own allocator.
    {
        Ledger ledger;
        VkValidationCacheCreateInfoEXT info{VK_STRUCTURE_TYPE_VALIDATION_CACHE_CREATE_INFO_EXT};
        VkValidationCacheEXT own = reinterpret_cast<VkValidationCacheEXT>(uintptr_t{1});
        ledger.allowed = 0;
        EXPECT(vk.CreateValidationCacheEXT(device, &info, &ledger.callbacks, &own) ==
            VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT(own == VK_NULL_HANDLE);
        EXPECT(ledger.count() == 0);
        // Room for the object but not for the loaded entries.
        info.initialDataSize = three.size();
        info.pInitialData = three.data();
        ledger.allowed = 1;
        EXPECT(vk.CreateValidationCacheEXT(device, &info, &ledger.callbacks, &own) ==
            VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT(own == VK_NULL_HANDLE);
        EXPECT(ledger.count() == 0);
        ledger.allowed = -1;
        info.initialDataSize = 0;
        info.pInitialData = nullptr;
        EXPECT(vk.CreateValidationCacheEXT(device, &info, &ledger.callbacks, &own) ==
            VK_SUCCESS);
        EXPECT(ledger.count() >= 1);
        // A merge that cannot grow the destination reports it and adds nothing.
        ledger.allowed = 0;
        const unsigned refused = ledger.refused;
        EXPECT(vk.MergeValidationCachesEXT(device, own, 1, &cache) ==
            VK_ERROR_OUT_OF_HOST_MEMORY);
        EXPECT(ledger.refused > refused);
        EXPECT(size_of(own) == header_bytes);
        ledger.allowed = -1;
        EXPECT(vk.MergeValidationCachesEXT(device, own, 1, &cache) == VK_SUCCESS);
        EXPECT(cache_data(context, own) == three);
        // Growing past the first block keeps every entry.
        for (uint32_t value = 100; value < 130; ++value)
            EXPECT(touch_module(context, own, value) == VK_SUCCESS);
        EXPECT(size_of(own) == header_bytes + 33 * entry_bytes);
        vk.DestroyValidationCacheEXT(device, own, &ledger.callbacks);
        EXPECT(ledger.count() == 0);
    }

    // Shader modules may be created from many threads with one cache.
    VkValidationCacheEXT shared = make_cache(context, {});
    ThreadWork work[4];
    HANDLE threads[4];
    const HANDLE start = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    NEED(start);
    for (uint32_t i = 0; i < 4; ++i) {
        work[i] = {&context, shared, 1000 + i * thread_stride, start, true};
        threads[i] = CreateThread(nullptr, 0, thread_modules, &work[i], 0, nullptr);
        NEED(threads[i]);
    }
    SetEvent(start);
    for (uint32_t i = 0; i < 4; ++i) {
        NEED(WaitForSingleObject(threads[i], 120000) == WAIT_OBJECT_0);
        CloseHandle(threads[i]);
        EXPECT(work[i].ok);
    }
    CloseHandle(start);
    VkValidationCacheEXT serial = make_cache(context, {});
    for (uint32_t value = 1000; value < 1000 + thread_union; ++value)
        EXPECT(touch_module(context, serial, value) == VK_SUCCESS);
    EXPECT(size_of(serial) == header_bytes + thread_union * entry_bytes);
    EXPECT(cache_data(context, shared) == cache_data(context, serial));
    std::printf("path=%s validation cache one=%zu three=%zu threaded=%zu bytes\n",
        context.path->label, one.size(), three.size(), size_of(shared));

    // Destroying VK_NULL_HANDLE is allowed.
    vk.DestroyValidationCacheEXT(device, VK_NULL_HANDLE, nullptr);

#ifdef OSVGPU_WDDM_FIXTURE
    // A driver skips structures it does not know, such as ones private to a
    // layer, wherever they are in the chain. A long chain is still a chain.
    // (No application may add such a structure, so these count as robustness.)
    {
        VkValidationCacheEXT skipping = make_cache(context, {});
        std::vector<VkBaseInStructure> unknown(70);
        for (size_t i = 0; i < unknown.size(); ++i)
            unknown[i] = {static_cast<VkStructureType>(0x7f000000 + i),
                i + 1 < unknown.size() ? &unknown[i + 1] : nullptr};
        VkShaderModuleValidationCacheCreateInfoEXT chain{
            VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT, nullptr, skipping};
        unknown.back().pNext = reinterpret_cast<VkBaseInStructure *>(&chain);
        const auto code = module_variant(1);
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.pNext = unknown.data();
        info.codeSize = code.size() * sizeof(uint32_t);
        info.pCode = code.data();
        VkShaderModule module = VK_NULL_HANDLE;
        ROBUST(vk.CreateShaderModule(device, &info, nullptr, &module) == VK_SUCCESS);
        ROBUST(cache_data(context, skipping) == one);
        if (module) vk.DestroyShaderModule(device, module, nullptr);
        vk.DestroyValidationCacheEXT(device, skipping, nullptr);
    }

    // Invalid usage, judged only for safety: damaged data gives an empty cache.
    const size_t damaged_bytes[] = {0, 4, 8, header_bytes - 1};
    for (size_t at : damaged_bytes) {
        auto damaged = three;
        if (at == header_bytes - 1) damaged.resize(at);
        else damaged[at] ^= 0xff;
        VkValidationCacheEXT result = make_cache(context, damaged);
        ROBUST(cache_data(context, result) == empty);
        vk.DestroyValidationCacheEXT(device, result, nullptr);
    }
#endif

    for (VkValidationCacheEXT item : {cache, reversed, loaded, a, b, c, expected, shared,
            serial})
        vk.DestroyValidationCacheEXT(device, item, nullptr);
}

// vertex, fragment and compute modules assembled from tests/spirv/.
static std::vector<uint32_t> spirv_files[3];

static void load_spirv(int index, const char *path)
{
    spirv_files[index].clear();
    FILE *file = std::fopen(path, "rb");
    if (!file) std::printf("cannot read %s\n", path);
    NEED(file);
    uint32_t word = 0;
    while (std::fread(&word, sizeof(word), 1, file) == 1) spirv_files[index].push_back(word);
    std::fclose(file);
    NEED(spirv_files[index].size() > 5);
}

/* VkShaderModuleValidationCacheCreateInfoEXT on a pipeline shader stage. */
static void check_pipeline_stage_chain(Context &context)
{
    current_section = "pipeline-stage-chain";
    Table &vk = context.vk;
    VkDevice device = context.device;
    const auto load = [&](const char *name) {
        auto function = context.gdpa(device, name);
        NEED(function);
        return function;
    };
#define GRAPHICS_LOAD(name) const auto name = reinterpret_cast<PFN_vk##name>(load("vk" #name));
    GRAPHICS_LOAD(CreateRenderPass) GRAPHICS_LOAD(DestroyRenderPass)
    GRAPHICS_LOAD(CreateGraphicsPipelines) GRAPHICS_LOAD(DestroyPipeline)
#undef GRAPHICS_LOAD
    VkShaderModule modules[2] = {};
    for (uint32_t i = 0; i < 2; ++i) {
        VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        info.codeSize = spirv_files[i].size() * 4;
        info.pCode = spirv_files[i].data();
        NEED(vk.CreateShaderModule(device, &info, nullptr, &modules[i]) == VK_SUCCESS);
    }
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    VkRenderPass pass = VK_NULL_HANDLE;
    NEED(CreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout = VK_NULL_HANDLE;
    NEED(vk.CreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);

    VkValidationCacheEXT caches[2] = {make_cache(context, {}), make_cache(context, {})};
    VkShaderModuleValidationCacheCreateInfoEXT chains[2] = {
        {VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT, nullptr, caches[0]},
        {VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT, nullptr, caches[1]}};
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = modules[i];
        stages[i].pName = i ? "shade" : "copyPosition";
    }
    VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription input{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo vertex{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertex.vertexBindingDescriptionCount = 1;
    vertex.pVertexBindingDescriptions = &binding;
    vertex.vertexAttributeDescriptionCount = 1;
    vertex.pVertexAttributeDescriptions = &input;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport viewport{0, 0, 32, 24, 0, 1}; // the legacy graphics extent
    const VkRect2D scissor{{0, 0}, {32, 24}};
    VkPipelineViewportStateCreateInfo viewports{
        VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewports.viewportCount = viewports.scissorCount = 1;
    viewports.pViewports = &viewport;
    viewports.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &vertex;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &viewports;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pColorBlendState = &blend;
    info.layout = layout;
    info.renderPass = pass;
    const auto create = [&] {
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult result = CreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info,
            nullptr, &pipeline);
        const bool created = result == VK_SUCCESS && pipeline;
        if (pipeline) DestroyPipeline(device, pipeline, nullptr);
        std::printf("path=%s graphics pipeline stage_chains=%d%d result=%d\n",
            context.path->label, stages[0].pNext != nullptr, stages[1].pNext != nullptr, result);
        return created;
    };
    // Control: no chain, nothing recorded.
    EXPECT(create());
    EXPECT(cache_data(context, caches[0]).size() == header_bytes);
    // One stage names a cache: that cache learns that module only.
    stages[0].pNext = &chains[0];
    EXPECT(create());
    const auto vertex_only = cache_data(context, caches[0]);
    EXPECT(vertex_only.size() == header_bytes + entry_bytes);
    EXPECT(cache_data(context, caches[1]).size() == header_bytes);
#ifdef OSVGPU_WDDM_FIXTURE
    // A structure this driver does not know in front of the cache one is
    // skipped (robustness: no application may add it).
    {
        VkBaseInStructure unknown{static_cast<VkStructureType>(0x7f000001),
            reinterpret_cast<const VkBaseInStructure *>(&chains[0])};
        stages[0].pNext = &unknown;
        ROBUST(create());
        ROBUST(cache_data(context, caches[0]) == vertex_only);
        stages[0].pNext = &chains[0];
    }
#endif

    // Both stages, each with its own cache.
    stages[1].pNext = &chains[1];
    EXPECT(create());
    EXPECT(cache_data(context, caches[0]) == vertex_only);
    const auto fragment_only = cache_data(context, caches[1]);
    EXPECT(fragment_only.size() == header_bytes + entry_bytes);
    EXPECT(fragment_only != vertex_only);
    // The digest is the one a module creation records for the same code.
    VkValidationCacheEXT direct = make_cache(context, {});
    VkShaderModuleValidationCacheCreateInfoEXT module_chain{
        VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT, nullptr, direct};
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.pNext = &module_chain;
    module_info.codeSize = spirv_files[0].size() * 4;
    module_info.pCode = spirv_files[0].data();
    VkShaderModule again = VK_NULL_HANDLE;
    NEED(vk.CreateShaderModule(device, &module_info, nullptr, &again) == VK_SUCCESS);
    EXPECT(cache_data(context, direct) == vertex_only);
    vk.DestroyShaderModule(device, again, nullptr);
    vk.DestroyValidationCacheEXT(device, direct, nullptr);
    for (VkValidationCacheEXT cache : caches)
        vk.DestroyValidationCacheEXT(device, cache, nullptr);
    vk.DestroyPipelineLayout(device, layout, nullptr);
    DestroyRenderPass(device, pass, nullptr);
    for (VkShaderModule module : modules) vk.DestroyShaderModule(device, module, nullptr);
}

/* The same structure on a compute pipeline's stage. */
static void check_compute_stage_chain(Context &context)
{
    current_section = "compute-stage-chain";
    Table &vk = context.vk;
    VkDevice device = context.device;
    const auto create_pipelines = reinterpret_cast<PFN_vkCreateComputePipelines>(
        context.gdpa(device, "vkCreateComputePipelines"));
    const auto destroy_pipeline = reinterpret_cast<PFN_vkDestroyPipeline>(
        context.gdpa(device, "vkDestroyPipeline"));
    NEED(create_pipelines && destroy_pipeline);
    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = spirv_files[2].size() * 4;
    module_info.pCode = spirv_files[2].data();
    VkShaderModule module = VK_NULL_HANDLE;
    NEED(vk.CreateShaderModule(device, &module_info, nullptr, &module) == VK_SUCCESS);
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    VkDescriptorSetLayout set = VK_NULL_HANDLE;
    NEED(vk.CreateDescriptorSetLayout(device, &set_info, nullptr, &set) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    NEED(vk.CreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    VkValidationCacheEXT cache = make_cache(context, {});
    VkShaderModuleValidationCacheCreateInfoEXT chain{
        VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT, nullptr, cache};
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "writeResult";
    info.layout = layout;
    info.basePipelineIndex = -1;
    VkPipeline pipeline = VK_NULL_HANDLE;
    // Control: no chain, nothing recorded.
    NEED(create_pipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) == VK_SUCCESS);
    EXPECT(cache_data(context, cache).size() == header_bytes);
    destroy_pipeline(device, pipeline, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    // A null cache in the structure is not valid usage (validationCache is not
    // optional); the driver records nothing.
    chain.validationCache = VK_NULL_HANDLE;
    info.stage.pNext = &chain;
    NEED(create_pipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) == VK_SUCCESS);
    ROBUST(cache_data(context, cache).size() == header_bytes);
    destroy_pipeline(device, pipeline, nullptr);
#endif
    chain.validationCache = cache;
    info.stage.pNext = &chain;
    const VkResult result = create_pipelines(device, VK_NULL_HANDLE, 1, &info, nullptr,
        &pipeline);
    std::printf("path=%s compute pipeline stage_chain result=%d\n", context.path->label, result);
    NEED(result == VK_SUCCESS && pipeline);
    const auto learned = cache_data(context, cache);
    EXPECT(learned.size() == header_bytes + entry_bytes);
    // The digest is the one a module creation records for the same code.
    VkValidationCacheEXT direct = make_cache(context, {});
    VkShaderModuleValidationCacheCreateInfoEXT module_chain{
        VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT, nullptr, direct};
    module_info.pNext = &module_chain;
    VkShaderModule again = VK_NULL_HANDLE;
    NEED(vk.CreateShaderModule(device, &module_info, nullptr, &again) == VK_SUCCESS);
    EXPECT(cache_data(context, direct) == learned);
    vk.DestroyShaderModule(device, again, nullptr);
    destroy_pipeline(device, pipeline, nullptr);
    vk.DestroyValidationCacheEXT(device, direct, nullptr);
    vk.DestroyValidationCacheEXT(device, cache, nullptr);
    vk.DestroyPipelineLayout(device, layout, nullptr);
    vk.DestroyDescriptorSetLayout(device, set, nullptr);
    vk.DestroyShaderModule(device, module, nullptr);
}

static void run_path(const Path &path)
{
    current_path = path.label;
    current_section = "instance";
    Context context;
    context.path = &path;
    std::vector<const char *> instance_extensions;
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

    check_dispatch(context);

    Ledger ledger;
    current_section = "device";
    context.device = open_device(context, {VK_EXT_VALIDATION_CACHE_EXTENSION_NAME},
        &ledger.callbacks);
#define LOAD(name) context.vk.name = reinterpret_cast<PFN_vk##name>( \
    context.gdpa(context.device, "vk" #name)); NEED(context.vk.name);
    DEVICE_COMMANDS(LOAD) CACHE_COMMANDS(LOAD)
#undef LOAD
    check_validation_cache(context);
    if (context.queue_flags & VK_QUEUE_GRAPHICS_BIT) {
#ifndef OSVGPU_WDDM_FIXTURE
        load_spirv(0, "vertex.spv");
        load_spirv(1, "fragment.spv");
#endif
        check_pipeline_stage_chain(context);
    }
    if (context.queue_flags & VK_QUEUE_COMPUTE_BIT) {
#ifndef OSVGPU_WDDM_FIXTURE
        load_spirv(2, "compute.spv");
#endif
        check_compute_stage_chain(context);
    }

    // Caches the application leaves behind are released with the device.
    current_section = "teardown";
    const auto left = make_cache(context, {});
    EXPECT(left != VK_NULL_HANDLE);
    EXPECT(ledger.count() > 0);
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
    if (argc == 4) {
        for (int i = 0; i < 3; ++i) load_spirv(i, argv[i + 1]);
        fixture::graphics = true;
    } else if (argc != 1) {
        std::fprintf(stderr, "usage: %s [<vertex.spv> <fragment.spv> <compute.spv>]\n", argv[0]);
        return 2;
    }
    std::printf("mode=offline-fixture (no submission) graphics=%d\n", fixture::graphics);
    const Path direct{"icd-fixture",
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr), true,
        nullptr, nullptr};
    run_path(direct);
#else
    if (argc == 3 && !std::strcmp(argv[1], "installed")) {
        // The loader picks the installed driver.
        const HMODULE loader = LoadLibraryA(argv[2]);
        if (!loader) {
            std::fprintf(stderr, "cannot load the loader\n");
            return 2;
        }
        const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
        NEED(raw != nullptr);
        PFN_vkGetInstanceProcAddr gipa = nullptr;
        std::memcpy(&gipa, &raw, sizeof(raw));
        const Path installed{"installed", gipa, false, nullptr, nullptr};
        run_path(installed);
        std::printf("checks=%u failures=%u\n", checks, failures);
        limit_gates::summary();
        const bool failed = failures || robustness_failures;
        std::puts(failed ? "RESULT FAIL" : "RESULT PASS");
        return failed ? 1 : 0;
    }
    if (argc < 3 || argc > 4 ||
        (argc == 4 && std::strcmp(argv[3], "loader") && std::strcmp(argv[3], "icd"))) {
        std::fprintf(stderr, "usage: %s <vulkan-1.dll> <icd.dll> [loader|icd]\n", argv[0]);
        return 2;
    }
    const HMODULE loader = LoadLibraryA(argv[1]);
    const HMODULE icd = LoadLibraryA(argv[2]);
    if (!loader || !icd) {
        std::fprintf(stderr, "cannot load the loader or the ICD\n");
        return 2;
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
    return failed ? 1 : 0;
}
