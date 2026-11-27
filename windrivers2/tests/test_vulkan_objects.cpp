// SPDX-License-Identifier: MIT
// Lifetime tests for the host-side pipeline objects: shader modules, pipeline
// caches and layouts, descriptor layouts, pools, sets and update templates.
// Nothing here is submitted to a queue.
//
// The fixture build also checks render pass and framebuffer objects. Creating
// them needs a device with a graphics queue family
// (VUID-vkCreateRenderPass-device-10000, VUID-vkCreateFramebuffer-device-10002),
// and this ICD reports a transfer-only family. Those checks are therefore tests
// of internal object lifetime, not valid application usage, and the loader build
// does not create either object. The fixture also writes descriptors with opaque
// handle values, and makes deliberately invalid calls to check rejections.
//
// Two builds share the other checks:
//   test_vulkan_objects.exe <vulkan-1.dll> [<icd.dll>]
//     goes through a Khronos loader. With an ICD path the loader uses
//     VK_LUNARG_direct_driver_loading in exclusive mode, which also works from
//     an elevated process; without one it uses normal driver discovery.
//   test_vulkan_objects_fixture.exe   (-DOSVGPU_OBJECTS_FIXTURE)
//     links the ICD with controlled WDDM callbacks and additionally reads back
//     retained state: descriptor payloads, the render pass copy and the
//     attachment handles a framebuffer saved.
// Vulkan structures are initialised with their sType; the rest is zero.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_OBJECTS_FIXTURE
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

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

#ifdef OSVGPU_OBJECTS_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" bool osvgpu_vulkan_fixture_copy_descriptor_payload(VkDevice, VkDescriptorSet,
    uint32_t, uint32_t, VkDescriptorType *, void *, size_t *);
extern "C" bool osvgpu_vulkan_fixture_render_pass_matches(VkDevice, VkRenderPass,
    const VkRenderPassCreateInfo *);
extern "C" bool osvgpu_vulkan_fixture_framebuffer_matches(VkDevice, VkFramebuffer,
    const VkFramebufferCreateInfo *);

namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
static D3DKMT_HANDLE next_allocation = 100;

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
    info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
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
    args->pAllocationInfo[0].hAllocation = next_allocation++;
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

// Counts live application allocations and can fail the Nth one from now.
struct Tracker {
    long live = 0;
    long total = 0;
    long fail_after = -1;
    VkAllocationCallbacks callbacks{};

    static void *VKAPI_CALL allocate(void *context, size_t size, size_t alignment,
        VkSystemAllocationScope)
    {
        auto *tracker = static_cast<Tracker *>(context);
        if (tracker->fail_after == 0) return nullptr;
        if (tracker->fail_after > 0) --tracker->fail_after;
        void *memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (memory) { ++tracker->live; ++tracker->total; }
        return memory;
    }
    static void *VKAPI_CALL reallocate(void *, void *, size_t, size_t,
        VkSystemAllocationScope)
    {
        return nullptr;
    }
    static void VKAPI_CALL release(void *context, void *memory)
    {
        if (!memory) return;
        --static_cast<Tracker *>(context)->live;
        _aligned_free(memory);
    }
    Tracker()
    {
        callbacks.pUserData = this;
        callbacks.pfnAllocation = allocate;
        callbacks.pfnReallocation = reallocate;
        callbacks.pfnFree = release;
    }
};

// Fails each application allocation of a create call in turn. Every failure
// must report host OOM, return a null handle and leave nothing allocated; the
// first run with no injected failure must succeed and destroy must balance.
template <typename Handle, typename Create, typename Destroy>
static long sweep_oom(Tracker &tracker, Create create, Destroy destroy)
{
    const long baseline = tracker.live;
    for (long point = 0; point < 64; ++point) {
        Handle handle{};
        std::memset(&handle, 0x5a, sizeof(handle));
        tracker.fail_after = point;
        const VkResult result = create(&handle);
        tracker.fail_after = -1;
        if (result == VK_SUCCESS) {
            CHECK(handle && tracker.live > baseline);
            destroy(handle);
            CHECK(tracker.live == baseline);
            return point;
        }
        CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(!handle && tracker.live == baseline);
    }
    CHECK(!"allocation sweep did not reach success");
    return -1;
}

struct Api {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
};

#define DEVICE_FUNCTIONS(X) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineCache) X(vkDestroyPipelineCache) \
    X(vkGetPipelineCacheData) X(vkMergePipelineCaches) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateDescriptorUpdateTemplateKHR) X(vkDestroyDescriptorUpdateTemplateKHR) \
    X(vkUpdateDescriptorSetWithTemplateKHR) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer)

struct Table {
#define DECLARE(name) PFN_##name name = nullptr;
    DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
};

static VkDevice create_test_device(Api &api, bool templates)
{
    const auto create = reinterpret_cast<PFN_vkCreateDevice>(
        api.gipa(api.instance, "vkCreateDevice"));
    CHECK(create);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    // maintenance1 makes pool exhaustion a defined, reportable result.
    const char *extensions[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME};
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = templates ? 2 : 1;
    info.ppEnabledExtensionNames = extensions;
    VkDevice device = VK_NULL_HANDLE;
    CHECK(create(api.physical, &info, nullptr, &device) == VK_SUCCESS && device);
    return device;
}

static Table load_table(const Api &api)
{
    Table table;
    unsigned missing = 0;
#define LOAD(name) \
    table.name = reinterpret_cast<PFN_##name>(api.gdpa(api.device, #name)); \
    if (!table.name) { std::printf("missing device command %s\n", #name); ++missing; }
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    CHECK(!missing);
    std::puts("PASS dispatch: vkGetDeviceProcAddr returned all 23 commands");
    return table;
}

static void test_limits(const Api &api)
{
    const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        api.gipa(api.instance, "vkGetPhysicalDeviceProperties"));
    CHECK(get);
    VkPhysicalDeviceProperties properties{};
    get(api.physical, &properties);
    std::printf("device=\"%s\" vendor=0x%04x device_id=0x%04x type=%d api=%u.%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID,
        static_cast<int>(properties.deviceType),
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion));
    CHECK(properties.limits.maxColorAttachments >= 4);
    CHECK(properties.limits.maxFramebufferWidth >= 4096);
    CHECK(properties.limits.maxFramebufferHeight >= 4096);
    CHECK(properties.limits.maxFramebufferLayers >= 256);
}

// An empty GLSL450 compute shader with entry point "main".
static const uint32_t spirv[] = {
    0x07230203u, 0x00010000u, 0, 5, 0,
    0x00020011u, 1,
    0x0003000eu, 0, 1,
    0x0005000fu, 5, 3, 0x6e69616du, 0,
    0x00060010u, 3, 17, 1, 1, 1,
    0x00020013u, 1,
    0x00030021u, 2, 1,
    0x00050036u, 1, 3, 0, 2,
    0x000200f8u, 4,
    0x000100fdu,
    0x00010038u,
};

static void test_shader_modules(const Api &api, const Table &vk)
{
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = sizeof(spirv);
    info.pCode = spirv;
    VkShaderModule first{}, second{};
    CHECK(vk.vkCreateShaderModule(api.device, &info, nullptr, &first) == VK_SUCCESS && first);
    CHECK(vk.vkCreateShaderModule(api.device, &info, nullptr, &second) == VK_SUCCESS && second);
    CHECK(first != second);
    vk.vkDestroyShaderModule(api.device, first, nullptr);
    vk.vkDestroyShaderModule(api.device, VK_NULL_HANDLE, nullptr);
    vk.vkDestroyShaderModule(api.device, second, nullptr);
    Tracker tracker;
    const long points = sweep_oom<VkShaderModule>(tracker,
        [&](VkShaderModule *out) {
            return vk.vkCreateShaderModule(api.device, &info, &tracker.callbacks, out);
        },
        [&](VkShaderModule handle) {
            vk.vkDestroyShaderModule(api.device, handle, &tracker.callbacks);
        });
    CHECK(points >= 2);
    std::printf("PASS vkCreateShaderModule vkDestroyShaderModule oom_points=%ld\n", points);
}

static VkPipelineCache make_cache(const Api &api, const Table &vk, const void *data, size_t size)
{
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    info.initialDataSize = size;
    info.pInitialData = data;
    VkPipelineCache cache{};
    CHECK(vk.vkCreatePipelineCache(api.device, &info, nullptr, &cache) == VK_SUCCESS && cache);
    return cache;
}

static size_t read_cache(const Api &api, const Table &vk, VkPipelineCache cache,
    uint8_t *out, size_t capacity)
{
    size_t size = 0;
    CHECK(vk.vkGetPipelineCacheData(api.device, cache, &size, nullptr) == VK_SUCCESS);
    CHECK(size <= capacity);
    size_t written = size;
    CHECK(vk.vkGetPipelineCacheData(api.device, cache, &written, out) == VK_SUCCESS);
    CHECK(written == size);
    return size;
}

static void test_pipeline_caches(const Api &api, const Table &vk)
{
    const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(
        api.gipa(api.instance, "vkGetPhysicalDeviceProperties"));
    VkPhysicalDeviceProperties properties{};
    get(api.physical, &properties);

    VkPipelineCache empty = make_cache(api, vk, nullptr, 0);
    uint8_t header[256]{};
    const size_t header_size = read_cache(api, vk, empty, header, sizeof(header));
    VkPipelineCacheHeaderVersionOne parsed{};
    CHECK(header_size == sizeof(parsed));
    std::memcpy(&parsed, header, sizeof(parsed));
    CHECK(parsed.headerSize == sizeof(parsed));
    CHECK(parsed.headerVersion == VK_PIPELINE_CACHE_HEADER_VERSION_ONE);
    CHECK(parsed.vendorID == properties.vendorID && parsed.deviceID == properties.deviceID);
    CHECK(!std::memcmp(parsed.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE));

    // A buffer below the header size receives nothing.
    uint8_t out[256];
    std::memset(out, 0xee, sizeof(out));
    size_t small = header_size - 1;
    CHECK(vk.vkGetPipelineCacheData(api.device, empty, &small, out) == VK_INCOMPLETE);
    CHECK(small == 0);
    for (uint8_t byte : out) CHECK(byte == 0xee);
    // A larger buffer is written only up to the reported size.
    size_t large = sizeof(out);
    CHECK(vk.vkGetPipelineCacheData(api.device, empty, &large, out) == VK_SUCCESS);
    CHECK(large == header_size && !std::memcmp(out, header, header_size));
    for (size_t i = header_size; i < sizeof(out); ++i) CHECK(out[i] == 0xee);

    // The only valid initial data is what vkGetPipelineCacheData returned, with
    // the returned size.
    VkPipelineCache reloaded = make_cache(api, vk, header, header_size);
    uint8_t again[256]{};
    CHECK(read_cache(api, vk, reloaded, again, sizeof(again)) == header_size);
    CHECK(!std::memcmp(again, header, header_size));

    // No pipeline can be created on this device, so every cache the driver
    // produces holds only its header. A merge of such caches cannot be told
    // apart from doing nothing; this call is not evidence that merging works.
    VkPipelineCache second = make_cache(api, vk, nullptr, 0);
    const VkPipelineCache sources[] = {reloaded, second};
    CHECK(vk.vkMergePipelineCaches(api.device, empty, 2, sources) == VK_SUCCESS);
    for (VkPipelineCache cache : {empty, reloaded, second}) {
        CHECK(read_cache(api, vk, cache, again, sizeof(again)) == header_size);
        CHECK(!std::memcmp(again, header, header_size));
    }
    std::puts("RAN vkMergePipelineCaches on header-only caches: VK_SUCCESS, "
        "no observable merge result");

    for (VkPipelineCache cache : {empty, reloaded, second})
        vk.vkDestroyPipelineCache(api.device, cache, nullptr);
    vk.vkDestroyPipelineCache(api.device, VK_NULL_HANDLE, nullptr);

    Tracker tracker;
    VkPipelineCacheCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    const auto create_cache = [&](VkPipelineCache *handle) {
        return vk.vkCreatePipelineCache(api.device, &info, &tracker.callbacks, handle);
    };
    const auto destroy_cache = [&](VkPipelineCache handle) {
        vk.vkDestroyPipelineCache(api.device, handle, &tracker.callbacks);
    };
    const long points = sweep_oom<VkPipelineCache>(tracker, create_cache, destroy_cache);
    info.initialDataSize = header_size;
    info.pInitialData = header;
    const long loaded_points = sweep_oom<VkPipelineCache>(tracker, create_cache,
        destroy_cache);
    CHECK(points >= 2 && loaded_points >= 2);
    std::printf("PASS vkCreatePipelineCache vkGetPipelineCacheData vkDestroyPipelineCache "
        "header=%zu oom_points=%ld loaded_oom_points=%ld\n",
        header_size, points, loaded_points);
}

static VkDescriptorSetLayout make_set_layout(const Api &api, const Table &vk)
{
    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 3;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1].binding = 0;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[1].descriptorCount = 2;
    bindings[1].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.bindingCount = 2;
    info.pBindings = bindings;
    VkDescriptorSetLayout layout{};
    CHECK(vk.vkCreateDescriptorSetLayout(api.device, &info, nullptr, &layout) == VK_SUCCESS &&
        layout);
    return layout;
}

static void test_layouts(const Api &api, const Table &vk)
{
    VkDescriptorSetLayout set_layout = make_set_layout(api, vk);
    VkDescriptorSetLayoutCreateInfo empty_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout empty{};
    CHECK(vk.vkCreateDescriptorSetLayout(api.device, &empty_info, nullptr, &empty) ==
        VK_SUCCESS && empty && empty != set_layout);

    const VkDescriptorSetLayout sets[] = {set_layout, empty, set_layout};
    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0, 64};
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = 3;
    info.pSetLayouts = sets;
    info.pushConstantRangeCount = 1;
    info.pPushConstantRanges = &range;
    VkPipelineLayout layout{};
    CHECK(vk.vkCreatePipelineLayout(api.device, &info, nullptr, &layout) == VK_SUCCESS && layout);
    VkPipelineLayoutCreateInfo bare{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout bare_layout{};
    CHECK(vk.vkCreatePipelineLayout(api.device, &bare, nullptr, &bare_layout) == VK_SUCCESS &&
        bare_layout);

    Tracker tracker;
    const long layout_points = sweep_oom<VkPipelineLayout>(tracker,
        [&](VkPipelineLayout *handle) {
            return vk.vkCreatePipelineLayout(api.device, &info, &tracker.callbacks, handle);
        },
        [&](VkPipelineLayout handle) {
            vk.vkDestroyPipelineLayout(api.device, handle, &tracker.callbacks);
        });
    VkDescriptorSetLayoutBinding binding{};
    binding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    binding.descriptorCount = 1;
    binding.stageFlags = VK_SHADER_STAGE_ALL;
    VkDescriptorSetLayoutCreateInfo one{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    one.bindingCount = 1;
    one.pBindings = &binding;
    const long set_points = sweep_oom<VkDescriptorSetLayout>(tracker,
        [&](VkDescriptorSetLayout *handle) {
            return vk.vkCreateDescriptorSetLayout(api.device, &one, &tracker.callbacks, handle);
        },
        [&](VkDescriptorSetLayout handle) {
            vk.vkDestroyDescriptorSetLayout(api.device, handle, &tracker.callbacks);
        });
    CHECK(layout_points >= 2 && set_points >= 2);

    // A pipeline layout stays destroyable after its set layouts are gone.
    vk.vkDestroyDescriptorSetLayout(api.device, set_layout, nullptr);
    vk.vkDestroyDescriptorSetLayout(api.device, empty, nullptr);
    vk.vkDestroyDescriptorSetLayout(api.device, VK_NULL_HANDLE, nullptr);
    vk.vkDestroyPipelineLayout(api.device, layout, nullptr);
    vk.vkDestroyPipelineLayout(api.device, bare_layout, nullptr);
    vk.vkDestroyPipelineLayout(api.device, VK_NULL_HANDLE, nullptr);
    std::printf("PASS vkCreateDescriptorSetLayout vkDestroyDescriptorSetLayout oom_points=%ld\n",
        set_points);
    std::printf("PASS vkCreatePipelineLayout vkDestroyPipelineLayout oom_points=%ld\n",
        layout_points);
}

static VkDescriptorPool make_pool(const Api &api, const Table &vk, uint32_t max_sets,
    uint32_t uniform, uint32_t storage, const VkAllocationCallbacks *allocator = nullptr)
{
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, uniform},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, storage}};
    VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    info.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    info.maxSets = max_sets;
    info.poolSizeCount = 2;
    info.pPoolSizes = sizes;
    VkDescriptorPool pool{};
    CHECK(vk.vkCreateDescriptorPool(api.device, &info, allocator, &pool) == VK_SUCCESS && pool);
    return pool;
}

static VkResult allocate_sets(const Api &api, const Table &vk, VkDescriptorPool pool,
    VkDescriptorSetLayout layout, uint32_t count, VkDescriptorSet *out)
{
    const VkDescriptorSetLayout layouts[] = {layout, layout, layout, layout};
    CHECK(count <= 4);
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = pool;
    info.descriptorSetCount = count;
    info.pSetLayouts = layouts;
    for (uint32_t i = 0; i < count; ++i)
        out[i] = reinterpret_cast<VkDescriptorSet>(static_cast<uintptr_t>(0x5a5a5a5a));
    return vk.vkAllocateDescriptorSets(api.device, &info, out);
}

static void test_descriptor_pools(const Api &api, const Table &vk)
{
    VkDescriptorSetLayout layout = make_set_layout(api, vk); // 2 uniform + 1 storage
    VkDescriptorPool pool = make_pool(api, vk, 2, 4, 2);
    VkDescriptorSet sets[4]{};
    CHECK(allocate_sets(api, vk, pool, layout, 2, sets) == VK_SUCCESS);
    CHECK(sets[0] && sets[1] && sets[0] != sets[1]);
    VkDescriptorSet extra[4]{};
    CHECK(allocate_sets(api, vk, pool, layout, 1, extra) == VK_ERROR_OUT_OF_POOL_MEMORY);
    CHECK(!extra[0]);
    // Freeing one set returns its quota; null entries are ignored.
    const VkDescriptorSet to_free[] = {VK_NULL_HANDLE, sets[0]};
    CHECK(vk.vkFreeDescriptorSets(api.device, pool, 2, to_free) == VK_SUCCESS);
    CHECK(allocate_sets(api, vk, pool, layout, 1, extra) == VK_SUCCESS && extra[0]);
    CHECK(vk.vkResetDescriptorPool(api.device, pool, 0) == VK_SUCCESS);
    CHECK(allocate_sets(api, vk, pool, layout, 2, sets) == VK_SUCCESS && sets[0] && sets[1]);
    CHECK(vk.vkResetDescriptorPool(api.device, pool, 0) == VK_SUCCESS);

    // The per-type quota fails the whole batch while maxSets still has room.
    VkDescriptorPool narrow = make_pool(api, vk, 8, 3, 8);
    CHECK(allocate_sets(api, vk, narrow, layout, 2, extra) == VK_ERROR_OUT_OF_POOL_MEMORY);
    CHECK(!extra[0] && !extra[1]);
    CHECK(allocate_sets(api, vk, narrow, layout, 1, extra) == VK_SUCCESS && extra[0]);
    vk.vkDestroyDescriptorPool(api.device, narrow, nullptr);
    vk.vkDestroyDescriptorPool(api.device, pool, nullptr);
    vk.vkDestroyDescriptorPool(api.device, VK_NULL_HANDLE, nullptr);

    Tracker tracker;
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
    VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    info.maxSets = 1;
    info.poolSizeCount = 1;
    info.pPoolSizes = &size;
    const long pool_points = sweep_oom<VkDescriptorPool>(tracker,
        [&](VkDescriptorPool *handle) {
            return vk.vkCreateDescriptorPool(api.device, &info, &tracker.callbacks, handle);
        },
        [&](VkDescriptorPool handle) {
            vk.vkDestroyDescriptorPool(api.device, handle, &tracker.callbacks);
        });

    // Failed batches allocate nothing and consume no quota.
    VkDescriptorPool tracked = make_pool(api, vk, 2, 4, 2, &tracker.callbacks);
    const long pool_only = tracker.live;
    long set_points = 0;
    for (; set_points < 64; ++set_points) {
        tracker.fail_after = set_points;
        const VkResult result = allocate_sets(api, vk, tracked, layout, 2, extra);
        tracker.fail_after = -1;
        if (result == VK_SUCCESS) break;
        CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && !extra[0] && !extra[1]);
        CHECK(tracker.live == pool_only);
    }
    CHECK(set_points >= 4 && set_points < 64 && extra[0] && extra[1]);
    CHECK(vk.vkFreeDescriptorSets(api.device, tracked, 2, extra) == VK_SUCCESS);
    CHECK(tracker.live == pool_only);
    CHECK(allocate_sets(api, vk, tracked, layout, 2, extra) == VK_SUCCESS);
    // Destroying the pool releases the sets it still holds.
    vk.vkDestroyDescriptorPool(api.device, tracked, &tracker.callbacks);
    CHECK(tracker.live == 0);
    vk.vkDestroyDescriptorSetLayout(api.device, layout, nullptr);
    std::printf("PASS vkCreateDescriptorPool vkDestroyDescriptorPool vkResetDescriptorPool "
        "vkAllocateDescriptorSets vkFreeDescriptorSets pool_oom=%ld set_oom=%ld\n",
        pool_points, set_points);
}

#ifdef OSVGPU_OBJECTS_FIXTURE
static void expect_buffer_payload(const Api &api, VkDescriptorSet set, uint32_t binding,
    uint32_t element, const VkDescriptorBufferInfo &expected)
{
    VkDescriptorType type{};
    VkDescriptorBufferInfo actual{};
    size_t size = sizeof(actual);
    CHECK(osvgpu_vulkan_fixture_copy_descriptor_payload(api.device, set, binding, element,
        &type, &actual, &size));
    CHECK(size == sizeof(actual) && actual.buffer == expected.buffer &&
        actual.offset == expected.offset && actual.range == expected.range);
}
#endif

static VkDescriptorUpdateTemplate make_template(const Api &api, const Table &vk,
    VkDescriptorSetLayout layout, const VkAllocationCallbacks *allocator,
    VkDescriptorUpdateTemplate *out, VkResult *result)
{
    static const VkDescriptorUpdateTemplateEntry entries[2] = {
        {0, 0, 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 0, sizeof(VkDescriptorBufferInfo)},
        {3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 * sizeof(VkDescriptorBufferInfo), 0}};
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = 2;
    info.pDescriptorUpdateEntries = entries;
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    info.descriptorSetLayout = layout;
    *result = vk.vkCreateDescriptorUpdateTemplateKHR(api.device, &info, allocator, out);
    return *out;
}

static void test_descriptor_updates(const Api &api, const Table &vk)
{
    VkDescriptorSetLayout layout = make_set_layout(api, vk);
    VkDescriptorPool pool = make_pool(api, vk, 2, 4, 2);
    VkDescriptorSet sets[4]{};
    CHECK(allocate_sets(api, vk, pool, layout, 2, sets) == VK_SUCCESS);

    VkCopyDescriptorSet copies[2]{};
    for (VkCopyDescriptorSet &copy : copies) {
        copy.sType = VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET;
        copy.srcSet = sets[0];
        copy.dstSet = sets[1];
    }
    copies[0].descriptorCount = 2;
    copies[1].srcBinding = 3;
    copies[1].dstBinding = 3;
    copies[1].descriptorCount = 1;

#ifdef OSVGPU_OBJECTS_FIXTURE
    // The device has no uniform or storage buffer usage yet, so only the
    // fixture writes descriptors; it uses opaque handle values.
    const auto fake = [](uintptr_t value) { return reinterpret_cast<VkBuffer>(value); };
    const VkDescriptorBufferInfo uniform[2] = {{fake(0x1000), 16, 64}, {fake(0x2000), 32, 128}};
    const VkDescriptorBufferInfo storage = {fake(0x3000), 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet writes[2]{};
    for (VkWriteDescriptorSet &write : writes) {
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = sets[0];
    }
    writes[0].descriptorCount = 2;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    writes[0].pBufferInfo = uniform;
    writes[1].dstBinding = 3;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    writes[1].pBufferInfo = &storage;
    // Writes apply before copies within one call.
    vk.vkUpdateDescriptorSets(api.device, 2, writes, 2, copies);
    for (VkDescriptorSet set : {sets[0], sets[1]}) {
        expect_buffer_payload(api, set, 0, 0, uniform[0]);
        expect_buffer_payload(api, set, 0, 1, uniform[1]);
        expect_buffer_payload(api, set, 3, 0, storage);
    }
    std::puts("PASS (internal fixture) vkUpdateDescriptorSets writes and same-call copies "
        "verified by payload");
#else
    vk.vkUpdateDescriptorSets(api.device, 0, nullptr, 2, copies);
    vk.vkUpdateDescriptorSets(api.device, 0, nullptr, 0, nullptr);
    std::puts("RAN vkUpdateDescriptorSets copy-only and empty calls; contents not observable");
#endif

    VkDescriptorUpdateTemplate handle{};
    VkResult result{};
    make_template(api, vk, layout, nullptr, &handle, &result);
    CHECK(result == VK_SUCCESS && handle);
#ifdef OSVGPU_OBJECTS_FIXTURE
    const VkDescriptorBufferInfo data[3] = {
        {fake(0x4000), 1 * 4, 8}, {fake(0x5000), 2 * 4, 12}, {fake(0x6000), 3 * 4, 16}};
    vk.vkUpdateDescriptorSetWithTemplateKHR(api.device, sets[1], handle, data);
    expect_buffer_payload(api, sets[1], 0, 0, data[0]);
    expect_buffer_payload(api, sets[1], 0, 1, data[1]);
    expect_buffer_payload(api, sets[1], 3, 0, data[2]);
    expect_buffer_payload(api, sets[0], 0, 0, uniform[0]);
    std::puts("PASS (internal fixture) vkUpdateDescriptorSetWithTemplateKHR verified by payload");
#endif
    vk.vkDestroyDescriptorUpdateTemplateKHR(api.device, handle, nullptr);
    vk.vkDestroyDescriptorUpdateTemplateKHR(api.device, VK_NULL_HANDLE, nullptr);

    Tracker tracker;
    const long points = sweep_oom<VkDescriptorUpdateTemplate>(tracker,
        [&](VkDescriptorUpdateTemplate *out) {
            VkResult created{};
            make_template(api, vk, layout, &tracker.callbacks, out, &created);
            return created;
        },
        [&](VkDescriptorUpdateTemplate created) {
            vk.vkDestroyDescriptorUpdateTemplateKHR(api.device, created, &tracker.callbacks);
        });
    CHECK(points >= 2);
    vk.vkDestroyDescriptorPool(api.device, pool, nullptr);
    vk.vkDestroyDescriptorSetLayout(api.device, layout, nullptr);
    std::printf("PASS vkCreateDescriptorUpdateTemplateKHR vkDestroyDescriptorUpdateTemplateKHR "
        "oom_points=%ld\n", points);
}

#ifdef OSVGPU_OBJECTS_FIXTURE
// Everything from here to the end of this block creates render passes or
// framebuffers on a transfer-only device: internal object lifetime only.

// A two-subpass pass that names every kind of attachment reference.
struct RichPass {
    VkAttachmentDescription attachments[4]{};
    VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depth{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkAttachmentReference resolve{3, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference inputs[2]{
        {VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED},
        {3, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    VkAttachmentReference second_color{2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    uint32_t preserve[2]{0, 1};
    VkSubpassDescription subpasses[2]{};
    VkSubpassDependency dependencies[3]{};
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};

    RichPass()
    {
        const VkFormat formats[4] = {VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D32_SFLOAT,
            VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_UNORM};
        for (int i = 0; i < 4; ++i) {
            attachments[i].format = formats[i];
            attachments[i].samples = i < 2 ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
            attachments[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            attachments[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            attachments[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            attachments[i].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            attachments[i].finalLayout = i == 1 ?
                VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL :
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[0].colorAttachmentCount = 1;
        subpasses[0].pColorAttachments = &color;
        subpasses[0].pResolveAttachments = &resolve;
        subpasses[0].pDepthStencilAttachment = &depth;
        subpasses[1].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpasses[1].inputAttachmentCount = 2;
        subpasses[1].pInputAttachments = inputs;
        subpasses[1].colorAttachmentCount = 1;
        subpasses[1].pColorAttachments = &second_color;
        subpasses[1].preserveAttachmentCount = 2;
        subpasses[1].pPreserveAttachments = preserve;
        dependencies[0] = {VK_SUBPASS_EXTERNAL, 0,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0};
        dependencies[1] = {0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_INPUT_ATTACHMENT_READ_BIT, VK_DEPENDENCY_BY_REGION_BIT};
        dependencies[2] = {1, VK_SUBPASS_EXTERNAL,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 0};
        info.attachmentCount = 4;
        info.pAttachments = attachments;
        info.subpassCount = 2;
        info.pSubpasses = subpasses;
        info.dependencyCount = 3;
        info.pDependencies = dependencies;
    }
    RichPass(const RichPass &) = delete;
};

static VkRenderPass make_empty_render_pass(const Api &api, const Table &vk)
{
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    VkRenderPass render_pass{};
    CHECK(vk.vkCreateRenderPass(api.device, &info, nullptr, &render_pass) == VK_SUCCESS &&
        render_pass);
    return render_pass;
}

static void test_render_passes(const Api &api, const Table &vk)
{
    VkRenderPass empty = make_empty_render_pass(api, vk);
    RichPass rich;
    VkRenderPass render_pass{};
    CHECK(vk.vkCreateRenderPass(api.device, &rich.info, nullptr, &render_pass) == VK_SUCCESS &&
        render_pass && render_pass != empty);
    {
        // Overwrite the caller's arrays: the object must hold its own copy.
        auto *scratch = new RichPass;
        VkRenderPass copied{};
        CHECK(vk.vkCreateRenderPass(api.device, &scratch->info, nullptr, &copied) == VK_SUCCESS);
        std::memset(scratch->attachments, 0xff, sizeof(scratch->attachments));
        std::memset(scratch->subpasses, 0xff, sizeof(scratch->subpasses));
        std::memset(scratch->dependencies, 0xff, sizeof(scratch->dependencies));
        std::memset(scratch->inputs, 0xff, sizeof(scratch->inputs));
        std::memset(scratch->preserve, 0xff, sizeof(scratch->preserve));
        scratch->color = scratch->depth = scratch->resolve = scratch->second_color = {99, {}};
        delete scratch;
        CHECK(osvgpu_vulkan_fixture_render_pass_matches(api.device, copied, &rich.info));
        RichPass different;
        different.preserve[1] = 2;
        CHECK(!osvgpu_vulkan_fixture_render_pass_matches(api.device, copied, &different.info));
        vk.vkDestroyRenderPass(api.device, copied, nullptr);
        CHECK(!osvgpu_vulkan_fixture_render_pass_matches(api.device, copied, &rich.info));

        const auto rejected = [&](const VkRenderPassCreateInfo &info) {
            VkRenderPass out = render_pass;
            const VkResult result = vk.vkCreateRenderPass(api.device, &info, nullptr, &out);
            return result != VK_SUCCESS && !out;
        };
        { RichPass bad; bad.info.subpassCount = 0; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.color.attachment = 4; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.resolve.attachment = 4; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.depth.attachment = 4; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.inputs[1].attachment = 4; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.preserve[0] = VK_ATTACHMENT_UNUSED; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.dependencies[1].dstSubpass = 2; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.dependencies[1] = bad.dependencies[0];
          bad.dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.dependencies[1].srcSubpass = 1; bad.dependencies[1].dstSubpass = 0;
          CHECK(rejected(bad.info)); }
        { RichPass bad; bad.subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE;
          CHECK(rejected(bad.info)); }
        { RichPass bad; bad.subpasses[0].colorAttachmentCount = 9; CHECK(rejected(bad.info)); }
        { RichPass bad; bad.info.pAttachments = nullptr; CHECK(rejected(bad.info)); }
        std::puts("PASS (internal fixture) vkCreateRenderPass retained copy matches and "
            "invalid descriptions fail");
    }
    vk.vkDestroyRenderPass(api.device, render_pass, nullptr);
    vk.vkDestroyRenderPass(api.device, empty, nullptr);
    vk.vkDestroyRenderPass(api.device, VK_NULL_HANDLE, nullptr);
    Tracker tracker;
    const long points = sweep_oom<VkRenderPass>(tracker,
        [&](VkRenderPass *out) {
            return vk.vkCreateRenderPass(api.device, &rich.info, &tracker.callbacks, out);
        },
        [&](VkRenderPass created) {
            vk.vkDestroyRenderPass(api.device, created, &tracker.callbacks);
        });
    CHECK(points == 2);
    std::printf("PASS (internal fixture) vkCreateRenderPass vkDestroyRenderPass "
        "oom_points=%ld\n", points);
}

static void test_framebuffers(const Api &api, const Table &vk)
{
    // An attachmentless render pass and framebuffer need no image support.
    VkRenderPass render_pass = make_empty_render_pass(api, vk);
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = render_pass;
    info.width = 64;
    info.height = 32;
    info.layers = 1;
    VkFramebuffer first{}, largest{};
    CHECK(vk.vkCreateFramebuffer(api.device, &info, nullptr, &first) == VK_SUCCESS && first);
    info.width = info.height = 4096;
    info.layers = 256;
    CHECK(vk.vkCreateFramebuffer(api.device, &info, nullptr, &largest) == VK_SUCCESS &&
        largest && largest != first);
    Tracker tracker;
    const long points = sweep_oom<VkFramebuffer>(tracker,
        [&](VkFramebuffer *out) {
            return vk.vkCreateFramebuffer(api.device, &info, &tracker.callbacks, out);
        },
        [&](VkFramebuffer created) {
            vk.vkDestroyFramebuffer(api.device, created, &tracker.callbacks);
        });
    CHECK(points == 1);
    // A framebuffer may outlive the render pass it was created with.
    vk.vkDestroyRenderPass(api.device, render_pass, nullptr);
    vk.vkDestroyFramebuffer(api.device, first, nullptr);
    vk.vkDestroyFramebuffer(api.device, largest, nullptr);
    vk.vkDestroyFramebuffer(api.device, VK_NULL_HANDLE, nullptr);
    std::printf("PASS (internal fixture) vkCreateFramebuffer vkDestroyFramebuffer "
        "attachmentless oom_points=%ld\n", points);
}

// Framebuffers with attachments, using the fixture's sampled R8 image views.
static void test_framebuffer_attachments(const Api &api, const Table &vk)
{
#define FIXTURE_LOAD(name) \
    const auto name = reinterpret_cast<PFN_##name>(api.gdpa(api.device, #name)); CHECK(name);
    FIXTURE_LOAD(vkCreateImage) FIXTURE_LOAD(vkDestroyImage)
    FIXTURE_LOAD(vkAllocateMemory) FIXTURE_LOAD(vkFreeMemory)
    FIXTURE_LOAD(vkBindImageMemory) FIXTURE_LOAD(vkGetImageMemoryRequirements)
    FIXTURE_LOAD(vkCreateImageView) FIXTURE_LOAD(vkDestroyImageView)
#undef FIXTURE_LOAD
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8_UNORM;
    image_info.extent = {64, 64, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImage image{};
    CHECK(vkCreateImage(api.device, &image_info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(api.device, image, &requirements);
    VkMemoryAllocateInfo memory_info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    memory_info.allocationSize = requirements.size;
    VkDeviceMemory memory{};
    CHECK(vkAllocateMemory(api.device, &memory_info, nullptr, &memory) == VK_SUCCESS);
    CHECK(vkBindImageMemory(api.device, image, memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = VK_FORMAT_R8_UNORM;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView views[2]{};
    for (VkImageView &view : views)
        CHECK(vkCreateImageView(api.device, &view_info, nullptr, &view) == VK_SUCCESS);
    CHECK(views[0] && views[1] && views[0] != views[1]);

    VkAttachmentDescription attachments[2]{};
    for (VkAttachmentDescription &attachment : attachments) {
        attachment.format = VK_FORMAT_R8_UNORM;
        attachment.samples = VK_SAMPLE_COUNT_1_BIT;
        attachment.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 2;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    VkRenderPass matching{}, other_format{};
    CHECK(vk.vkCreateRenderPass(api.device, &pass_info, nullptr, &matching) == VK_SUCCESS);
    // Differs from the views only in the second attachment.
    attachments[1].format = VK_FORMAT_R8G8B8A8_UNORM;
    CHECK(vk.vkCreateRenderPass(api.device, &pass_info, nullptr, &other_format) == VK_SUCCESS);

    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = matching;
    info.attachmentCount = 2;
    info.pAttachments = views;
    info.width = info.height = 64;
    info.layers = 1;

    // Create from a temporary array, then change and free it. The framebuffer
    // must still hold the handles it was given, in order.
    auto *caller_views = new VkImageView[2]{views[0], views[1]};
    VkFramebufferCreateInfo temporary = info;
    temporary.pAttachments = caller_views;
    VkFramebuffer framebuffer{};
    CHECK(vk.vkCreateFramebuffer(api.device, &temporary, nullptr, &framebuffer) ==
        VK_SUCCESS && framebuffer);
    caller_views[0] = views[1];
    caller_views[1] = views[0];
    CHECK(osvgpu_vulkan_fixture_framebuffer_matches(api.device, framebuffer, &info));
    // The comparison sees both the order of the handles and the dimensions.
    CHECK(!osvgpu_vulkan_fixture_framebuffer_matches(api.device, framebuffer, &temporary));
    { auto other = info; other.width = 32;
      CHECK(!osvgpu_vulkan_fixture_framebuffer_matches(api.device, framebuffer, &other)); }
    std::memset(caller_views, 0xff, 2 * sizeof(VkImageView));
    delete[] caller_views;
    CHECK(osvgpu_vulkan_fixture_framebuffer_matches(api.device, framebuffer, &info));
    std::puts("PASS (internal fixture) vkCreateFramebuffer keeps its own attachment handles");
    Tracker tracker;
    const long points = sweep_oom<VkFramebuffer>(tracker,
        [&](VkFramebuffer *out) {
            return vk.vkCreateFramebuffer(api.device, &info, &tracker.callbacks, out);
        },
        [&](VkFramebuffer created) {
            vk.vkDestroyFramebuffer(api.device, created, &tracker.callbacks);
        });
    CHECK(points == 2);
    const auto rejected = [&](const VkFramebufferCreateInfo &bad) {
        VkFramebuffer out = framebuffer;
        return vk.vkCreateFramebuffer(api.device, &bad, nullptr, &out) != VK_SUCCESS && !out;
    };
    { auto bad = info; bad.attachmentCount = 0; CHECK(rejected(bad)); }
    { auto bad = info; bad.renderPass = other_format; CHECK(rejected(bad)); }
    { auto bad = info; bad.renderPass = VK_NULL_HANDLE; CHECK(rejected(bad)); }
    { auto bad = info; bad.width = 0; CHECK(rejected(bad)); }
    { auto bad = info; bad.width = 4097; CHECK(rejected(bad)); }
    { auto bad = info; bad.height = 4097; CHECK(rejected(bad)); }
    { auto bad = info; bad.layers = 257; CHECK(rejected(bad)); }
    { auto bad = info; bad.flags = VK_FRAMEBUFFER_CREATE_IMAGELESS_BIT; CHECK(rejected(bad)); }
    vkDestroyImageView(api.device, views[1], nullptr);
    CHECK(rejected(info)); // the second view is no longer live
    vk.vkDestroyFramebuffer(api.device, framebuffer, nullptr);
    CHECK(!osvgpu_vulkan_fixture_framebuffer_matches(api.device, framebuffer, &info));
    vk.vkDestroyRenderPass(api.device, matching, nullptr);
    CHECK(rejected(info)); // nor is the render pass
    vk.vkDestroyRenderPass(api.device, other_format, nullptr);
    vkDestroyImageView(api.device, views[0], nullptr);
    vkDestroyImage(api.device, image, nullptr);
    vkFreeMemory(api.device, memory, nullptr);
    std::puts("PASS (internal fixture) vkCreateFramebuffer compatibility rejections");
}

// vkDestroyDevice releases render objects the application left behind.
static void test_teardown_release(Api &api)
{
    Tracker tracker;
    api.device = create_test_device(api, true);
    const Table vk = load_table(api);
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    VkRenderPass render_pass{};
    CHECK(vk.vkCreateRenderPass(api.device, &pass_info, &tracker.callbacks, &render_pass) ==
        VK_SUCCESS);
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = render_pass;
    info.width = info.height = info.layers = 1;
    VkFramebuffer framebuffer{};
    CHECK(vk.vkCreateFramebuffer(api.device, &info, &tracker.callbacks, &framebuffer) ==
        VK_SUCCESS);
    // A destroy call with a mismatched allocator choice is refused.
    const long live = tracker.live;
    vk.vkDestroyRenderPass(api.device, render_pass, nullptr);
    vk.vkDestroyFramebuffer(api.device, framebuffer, nullptr);
    CHECK(tracker.live == live && live >= 3);
    reinterpret_cast<PFN_vkDestroyDevice>(api.gdpa(api.device, "vkDestroyDevice"))(
        api.device, nullptr);
    CHECK(tracker.live == 0);
    std::puts("PASS (internal fixture) vkDestroyDevice releases remaining render passes "
        "and framebuffers");
}
#endif

#ifndef OSVGPU_OBJECTS_FIXTURE
// Dispatch of the render pass and framebuffer commands is checked above. They
// are not called: the queue families below decide whether that would be valid.
static void report_render_objects_not_run(const Api &api)
{
    const auto get = reinterpret_cast<PFN_vkGetPhysicalDeviceQueueFamilyProperties>(
        api.gipa(api.instance, "vkGetPhysicalDeviceQueueFamilyProperties"));
    CHECK(get);
    VkQueueFamilyProperties families[8]{};
    uint32_t count = 8;
    get(api.physical, &count, families);
    VkQueueFlags flags = 0;
    for (uint32_t i = 0; i < count; ++i) flags |= families[i].queueFlags;
    std::printf("NOT RUN vkCreateRenderPass vkDestroyRenderPass vkCreateFramebuffer "
        "vkDestroyFramebuffer: queue_families=%u flags=0x%x graphics=%d\n",
        count, flags, (flags & VK_QUEUE_GRAPHICS_BIT) ? 1 : 0);
}
#endif

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    Api api;
    const char *extensions[2] = {};
    uint32_t extension_count = 0;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
#ifdef OSVGPU_OBJECTS_FIXTURE
    (void)argc; (void)argv; (void)extensions; (void)extension_count;
    api.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    std::puts("mode=offline-fixture");
#else
    if (argc != 2 && argc != 3) {
        std::fprintf(stderr, "usage: %s <vulkan-1.dll> [<icd.dll>]\n", argv[0]);
        return 2;
    }
    const HMODULE loader = LoadLibraryA(argv[1]);
    CHECK(loader);
    {
        const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
        std::memcpy(&api.gipa, &raw, sizeof(raw));
    }
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (argc == 3) {
        const HMODULE icd = LoadLibraryA(argv[2]);
        CHECK(icd);
        const FARPROC raw = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        CHECK(raw);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &raw, sizeof(raw));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        extensions[extension_count++] = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
        instance_info.pNext = &list;
        char path[MAX_PATH]{};
        GetModuleFileNameA(icd, path, sizeof(path));
        std::printf("mode=loader-direct icd=%s\n", path);
    } else {
        std::puts("mode=loader-discovery");
    }
    instance_info.enabledExtensionCount = extension_count;
    instance_info.ppEnabledExtensionNames = extensions;
#endif
    CHECK(api.gipa);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    instance_info.pApplicationInfo = &app;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        api.gipa(nullptr, "vkCreateInstance"));
    CHECK(create && create(&instance_info, nullptr, &api.instance) == VK_SUCCESS);
#ifdef OSVGPU_OBJECTS_FIXTURE
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(api.instance, &backend);
#endif
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        api.gipa(api.instance, "vkEnumeratePhysicalDevices"));
    uint32_t count = 1;
    CHECK(enumerate && enumerate(api.instance, &count, &api.physical) == VK_SUCCESS);
    CHECK(count == 1 && api.physical);
    api.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        api.gipa(api.instance, "vkGetDeviceProcAddr"));
    CHECK(api.gdpa);
    // vkGetInstanceProcAddr must also resolve the core device commands.
    for (const char *name : {"vkCreateRenderPass", "vkDestroyRenderPass",
             "vkCreateFramebuffer", "vkDestroyFramebuffer"})
        CHECK(api.gipa(api.instance, name));

    // Template commands stay hidden unless their extension is enabled.
    api.device = create_test_device(api, false);
    for (const char *name : {"vkCreateDescriptorUpdateTemplateKHR",
             "vkDestroyDescriptorUpdateTemplateKHR", "vkUpdateDescriptorSetWithTemplateKHR"})
        CHECK(!api.gdpa(api.device, name));
    reinterpret_cast<PFN_vkDestroyDevice>(api.gdpa(api.device, "vkDestroyDevice"))(
        api.device, nullptr);

    api.device = create_test_device(api, true);
    const Table vk = load_table(api);
    test_limits(api);
    test_shader_modules(api, vk);
    test_pipeline_caches(api, vk);
    test_layouts(api, vk);
    test_descriptor_pools(api, vk);
    test_descriptor_updates(api, vk);
#ifdef OSVGPU_OBJECTS_FIXTURE
    test_render_passes(api, vk);
    test_framebuffers(api, vk);
    test_framebuffer_attachments(api, vk);
#else
    report_render_objects_not_run(api);
#endif
    reinterpret_cast<PFN_vkDestroyDevice>(api.gdpa(api.device, "vkDestroyDevice"))(
        api.device, nullptr);
#ifdef OSVGPU_OBJECTS_FIXTURE
    test_teardown_release(api);
#endif
    reinterpret_cast<PFN_vkDestroyInstance>(api.gipa(api.instance, "vkDestroyInstance"))(
        api.instance, nullptr);
    std::puts("RESULT PASS");
    return 0;
}
