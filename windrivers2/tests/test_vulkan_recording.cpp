// SPDX-License-Identifier: MIT
// Command recording: vertex/index buffers, render scopes, descriptor sets, push
// constants, push descriptors, vkCreateRenderPass2, the descriptor update
// template core names and vkGetDescriptorSetLayoutSupport(KHR).
//
//   test_vulkan_recording_fixture.exe   (-DOSVGPU_RECORDING_TEST_FIXTURE)
//     links the ICD built with OSVGPU_RECORDING_FIXTURE: controlled WDDM
//     callbacks and a device with a graphics+compute queue family, so the
//     recording calls are valid usage on that device. Every buffer, image,
//     view, set and layout is created through the API. Recorded state is read
//     back through fixture hooks. Deliberately invalid calls check rejections.
//     Nothing renders.
//   test_vulkan_recording.exe <vulkan-1.dll> [<icd.dll>]
//     goes through a Khronos loader to the released ICD (with an ICD path,
//     VK_LUNARG_direct_driver_loading, exclusive). The released device is
//     transfer-only, so no recording command is called. It checks dispatch,
//     VK_KHR_maintenance3 and vkGetDescriptorSetLayoutSupportKHR.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_RECORDING_TEST_FIXTURE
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
#ifdef OSVGPU_RECORDING_TEST_FIXTURE
#include "../src/um/vulkan/draw_state.hpp"
static_assert(input_attachment_draw_supported(true, false, 0, 0));
static_assert(input_attachment_draw_supported(false, true, 1, 17));
static_assert(!input_attachment_draw_supported(true, true, 0, 0));
static_assert(!input_attachment_draw_supported(true, false, 1, 0));
static_assert(!input_attachment_draw_supported(true, false, 0, 17));
#include "../src/um/vulkan/dynamic_state.hpp"
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <utility>
#include <vector>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

#ifdef OSVGPU_RECORDING_TEST_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" const osvgpu_draw_state *osvgpu_vulkan_fixture_draw_state(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_recording_rejected(VkCommandBuffer);
extern "C" uint32_t osvgpu_vulkan_fixture_recorded_command_count(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_render_pass_input_aspects(VkDevice, VkRenderPass,
    uint32_t, uint32_t, const VkImageAspectFlags *);
extern "C" bool osvgpu_vulkan_fixture_render_pass_matches(VkDevice, VkRenderPass,
    const VkRenderPassCreateInfo *);
extern "C" bool osvgpu_vulkan_fixture_descriptor_binding_state(VkCommandBuffer, uint32_t,
    VkPipelineLayout, VkPipelineBindPoint, uint32_t, uint32_t, const VkDescriptorSet *,
    uint32_t, const uint32_t *, VkPipelineBindPoint);
extern "C" bool osvgpu_vulkan_fixture_push_descriptor_state(VkCommandBuffer, uint32_t,
    VkPipelineLayout, VkPipelineBindPoint, uint32_t, const VkWriteDescriptorSet *, uint32_t);
extern "C" bool osvgpu_vulkan_fixture_push_descriptor_stage_state(VkCommandBuffer, uint32_t,
    VkShaderStageFlags);
extern "C" bool osvgpu_vulkan_fixture_execute_push_constants(VkCommandBuffer);
extern "C" bool osvgpu_vulkan_fixture_push_constant_state(VkCommandBuffer,
    VkShaderStageFlagBits, uint32_t, uint32_t, void *);
extern "C" bool osvgpu_vulkan_fixture_copy_descriptor_payload(VkDevice, VkDescriptorSet,
    uint32_t, uint32_t, VkDescriptorType *, void *, size_t *);
extern "C" void osvgpu_vulkan_fixture_fail_command_record_allocation_after(int);
extern "C" uint32_t osvgpu_vulkan_fixture_live_children(VkDevice);
extern "C" uint32_t osvgpu_vulkan_fixture_command_state(VkCommandBuffer);
extern "C" const osvgpu_dynamic_state *osvgpu_vulkan_fixture_dynamic_state(VkCommandBuffer);
extern "C" void WINAPI osvgpu_vulkan_fixture_cmd_begin_label(VkCommandBuffer,
    const VkDebugUtilsLabelEXT *);
extern "C" void WINAPI osvgpu_vulkan_fixture_cmd_end_label(VkCommandBuffer);
extern "C" void WINAPI osvgpu_vulkan_fixture_cmd_insert_label(VkCommandBuffer,
    const VkDebugUtilsLabelEXT *);
extern "C" uint32_t WINAPI osvgpu_vulkan_fixture_label_stack_depth(VkDevice, VkObjectType,
    uint64_t);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_label_event(VkDevice, VkObjectType,
    uint64_t, uint32_t, uint32_t *, char *, size_t *, float *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_set_event(VkCommandBuffer,
    VkEvent, VkPipelineStageFlags);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_reset_event(VkCommandBuffer,
    VkEvent, VkPipelineStageFlags);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_wait_events(VkCommandBuffer,
    uint32_t, const VkEvent *, VkPipelineStageFlags, VkPipelineStageFlags, uint32_t,
    const VkMemoryBarrier *, uint32_t, const VkBufferMemoryBarrier *, uint32_t,
    const VkImageMemoryBarrier *);

namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
static D3DKMT_HANDLE next_allocation = 100;
static long live_allocations = 0;
static osvgpu_umd_resource_desc msaa_allocation{};
static const void *msaa_backing = nullptr;
static bool trace_resolve = false;
static bool fail_resolve_signal = false;
static D3DKMT_HANDLE source_allocation, destination_allocation;
static const void *destination_backing;
static uint32_t resolves, completions, readbacks;
static osvgpu_wddm_rgba8_4x_resolve last_resolve{};
static bool fail_msaa_allocation = false;
// Reports the WDDM graphics path's capabilities (test_graphics_path_precedence).
static bool spirv_render_pass = false;
static uint32_t spirv_capabilities = 0; // OSVGPU_UMD_FEATURE2_SPIRV_*
static uint32_t resolve_capabilities = 0; // OSVGPU_UMD_FEATURE3_*
// A staged resolve: the fake GPU writes resolve_pattern into the region of the
// scratch attachment it is given.
static bool write_resolve_pattern = false;
static unsigned char resolve_pattern(uint32_t x, uint32_t y, uint32_t channel)
{
    return static_cast<unsigned char>(x * 7 + y * 13 + channel * 61 + 1);
}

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
    if (spirv_render_pass) info->features |= OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    info->reserved = spirv_capabilities;
    info->features3 = resolve_capabilities;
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
    ++live_allocations;
    const auto &allocation = args->pAllocationInfo[0];
    if (allocation.PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc)) {
        const auto &desc = *static_cast<const osvgpu_umd_resource_desc *>(
            allocation.pPrivateDriverData);
        if (desc.flags == OSVGPU_UMD_RESOURCE_RGBA8_4X) {
            source_allocation = allocation.hAllocation;
            msaa_allocation = desc;
            msaa_backing = allocation.pSystemMem;
            if (fail_msaa_allocation) return STATUS_NO_MEMORY;
        } else if (trace_resolve && !desc.flags && desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM) {
            destination_allocation = allocation.hAllocation;
            destination_backing = allocation.pSystemMem;
        }
    }
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    if (!trace_resolve) return STATUS_NOT_SUPPORTED;
    const auto *refs = allocation_list;
    CHECK(args->hContext == 33 && args->AllocationCount == 2 &&
        args->CommandLength == sizeof(last_resolve));
    CHECK(refs[0].hAllocation == source_allocation && !refs[0].WriteOperation &&
        refs[1].hAllocation == destination_allocation && refs[1].WriteOperation);
    CHECK(resolves == completions);
    std::memcpy(&last_resolve, command_buffer, sizeof(last_resolve));
    CHECK(last_resolve.magic == OSVGPU_WDDM_COMMAND_MAGIC &&
        last_resolve.version == OSVGPU_WDDM_COMMAND_VERSION &&
        last_resolve.size == sizeof(last_resolve) &&
        last_resolve.operation == OSVGPU_WDDM_COMMAND_RGBA8_4X_RESOLVE);
    CHECK(last_resolve.src_width == 31 && last_resolve.src_height == 23 &&
        last_resolve.dst_width == 33 && last_resolve.dst_height == 24);
    const osvgpu_rgba8_resolve_region expected[] = {
        {3, 5, 9, 7, 18, 12}, {1, 2, 2, 3, 4, 5}, {6, 7, 7, 8, 5, 6},
        {1, 2, 2, 3, 4, 5}, {3, 5, 9, 7, 18, 12}, {3, 5, 9, 7, 18, 12}};
    CHECK(resolves < sizeof(expected) / sizeof(expected[0]) &&
        !std::memcmp(&last_resolve.region, &expected[resolves], sizeof(expected[0])));
    if (write_resolve_pattern) {
        // The scratch attachment has the destination's extent and the colour
        // attachment pitch.
        const auto layout = osvgpu_wddm_rgba8_attachment_layout(last_resolve.dst_width,
            last_resolve.dst_height);
        auto *bytes = static_cast<unsigned char *>(const_cast<void *>(destination_backing));
        const auto &r = last_resolve.region;
        for (uint32_t y = r.dst_y; y < r.dst_y + r.height; ++y)
            for (uint32_t x = r.dst_x; x < r.dst_x + r.width; ++x)
                for (uint32_t c = 0; c < 4; ++c)
                    bytes[y * layout.pitch + x * 4 + c] = resolve_pattern(x, y, c);
    }
    ++resolves;
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    CHECK(trace_resolve && resolves == completions + 1 &&
        args->BroadcastContextCount == 1 && args->BroadcastContextArray[0] == 33 &&
        args->Flags.EnqueueCpuEvent);
    MEMORY_BASIC_INFORMATION source{}, destination{};
    CHECK(VirtualQuery(msaa_backing, &source, sizeof(source)) && source.State == MEM_COMMIT &&
        VirtualQuery(destination_backing, &destination, sizeof(destination)) &&
        destination.State == MEM_COMMIT);
    if (fail_resolve_signal) return STATUS_UNSUCCESSFUL;
    ++completions;
    CHECK(SetEvent(args->CpuEventHandle));
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    CHECK(trace_resolve && resolves && resolves == completions &&
        args->hAllocation == destination_allocation && args->Flags.ReadOnly);
    args->pData = const_cast<void *>(destination_backing);
    ++readbacks;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *args)
{
    CHECK(trace_resolve && args->NumAllocations == 1 &&
        args->phAllocations[0] == destination_allocation);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *)
{
    --live_allocations;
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
    fixture::destroy_device, fixture::close_adapter, fixture::render, fixture::signal,
    fixture::lock, fixture::unlock};
bool fixture_wddm_candidate(LUID candidate)
{
    return candidate.LowPart == fixture::luid.LowPart &&
        candidate.HighPart == fixture::luid.HighPart;
}
bool fixture_wddm_pin_module() { return true; }
#endif

// Counts live application allocations, can fail the Nth one from now, and
// remembers the scope of every allocation.
struct Tracker {
    long live = 0;
    long total = 0;
    long fail_after = -1;
    long by_scope[8]{};
    VkAllocationCallbacks callbacks{};

    static void *VKAPI_CALL allocate(void *context, size_t size, size_t alignment,
        VkSystemAllocationScope scope)
    {
        auto *tracker = static_cast<Tracker *>(context);
        if (tracker->fail_after == 0) return nullptr;
        if (tracker->fail_after > 0) --tracker->fail_after;
        void *memory = _aligned_malloc(size ? size : 1, alignment < 16 ? 16 : alignment);
        if (memory) { ++tracker->live; ++tracker->total; ++tracker->by_scope[scope & 7]; }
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

struct Api {
    PFN_vkGetInstanceProcAddr gipa = nullptr;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
};

#define INSTANCE_PROC(api, name) \
    const auto name = reinterpret_cast<PFN_##name>((api).gipa((api).instance, #name)); \
    CHECK(name)
#define DEVICE_PROC(api, name) \
    const auto name = reinterpret_cast<PFN_##name>((api).gdpa((api).device, #name)); \
    CHECK(name)
// A command looked up under an alias, with the core function type.
#define NAMED_PROC(api, type, variable, text) \
    const auto variable = reinterpret_cast<PFN_##type>((api).gdpa((api).device, text)); \
    if (!variable) std::printf("missing %s\n", text); \
    CHECK(variable)

// Names that released builds must resolve (Vulkan 1.0).
static const char *const core10_names[] = {
    "vkCmdBindDescriptorSets", "vkCmdPushConstants", "vkCmdBindVertexBuffers",
    "vkCmdBindIndexBuffer", "vkCmdBeginRenderPass", "vkCmdNextSubpass",
    "vkCmdEndRenderPass",
};
struct CoreName { const char *name; uint32_t version; };
static const CoreName promoted_names[] = {
    {"vkCreateDescriptorUpdateTemplate", VK_API_VERSION_1_1},
    {"vkDestroyDescriptorUpdateTemplate", VK_API_VERSION_1_1},
    {"vkUpdateDescriptorSetWithTemplate", VK_API_VERSION_1_1},
    {"vkGetDescriptorSetLayoutSupport", VK_API_VERSION_1_1},
    {"vkCreateRenderPass2", VK_API_VERSION_1_2},
    {"vkCmdBeginRenderPass2", VK_API_VERSION_1_2},
    {"vkCmdNextSubpass2", VK_API_VERSION_1_2},
    {"vkCmdEndRenderPass2", VK_API_VERSION_1_2},
    {"vkCmdBeginRendering", VK_API_VERSION_1_3},
    {"vkCmdEndRendering", VK_API_VERSION_1_3},
    {"vkCmdBindVertexBuffers2", VK_API_VERSION_1_3},
    {"vkCmdBindIndexBuffer2", VK_API_VERSION_1_4},
    {"vkCmdBindDescriptorSets2", VK_API_VERSION_1_4},
    {"vkCmdPushConstants2", VK_API_VERSION_1_4},
    {"vkCmdPushDescriptorSet", VK_API_VERSION_1_4},
    {"vkCmdPushDescriptorSet2", VK_API_VERSION_1_4},
    {"vkCmdPushDescriptorSetWithTemplate", VK_API_VERSION_1_4},
    {"vkCmdPushDescriptorSetWithTemplate2", VK_API_VERSION_1_4},
};
// Extension names this group adds behind extensions the released ICD lacks.
static const char *const gated_extension_names[] = {
    "vkCreateRenderPass2KHR", "vkCmdBeginRenderPass2KHR", "vkCmdNextSubpass2KHR",
    "vkCmdEndRenderPass2KHR", "vkCmdBeginRenderingKHR", "vkCmdEndRenderingKHR",
    "vkCmdBindVertexBuffers2EXT", "vkCmdBindIndexBuffer2KHR",
    "vkCmdBindDescriptorSets2KHR", "vkCmdPushConstants2KHR",
    "vkCmdPushDescriptorSetKHR", "vkCmdPushDescriptorSet2KHR",
    "vkCmdPushDescriptorSetWithTemplateKHR", "vkCmdPushDescriptorSetWithTemplate2KHR",
};

static VkDevice make_device(const Api &api, const void *chain, uint32_t count,
    const char *const *extensions, VkResult *result = nullptr,
    const VkPhysicalDeviceFeatures *enabled_features = nullptr)
{
    INSTANCE_PROC(api, vkCreateDevice);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = chain;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = count;
    info.ppEnabledExtensionNames = extensions;
    info.pEnabledFeatures = enabled_features;
    VkDevice device = VK_NULL_HANDLE;
    const VkResult status = vkCreateDevice(api.physical, &info, nullptr, &device);
    if (result) *result = status;
    else CHECK(status == VK_SUCCESS && device);
    return device;
}

static void destroy_test_device(Api &api)
{
#ifdef OSVGPU_RECORDING_TEST_FIXTURE
    CHECK(osvgpu_vulkan_fixture_live_children(api.device) == 0);
#endif
    DEVICE_PROC(api, vkDestroyDevice);
    vkDestroyDevice(api.device, nullptr);
    api.device = VK_NULL_HANDLE;
}

static void queue_flags(const Api &api, VkQueueFlags *flags)
{
    INSTANCE_PROC(api, vkGetPhysicalDeviceQueueFamilyProperties);
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(api.physical, &count, &family);
    CHECK(count == 1);
    *flags = family.queueFlags;
}

// Layouts that a supported answer must be followed by a successful create.
static void expect_supported_and_creatable(const Api &api,
    PFN_vkGetDescriptorSetLayoutSupport query, const VkDescriptorSetLayoutCreateInfo &info)
{
    DEVICE_PROC(api, vkCreateDescriptorSetLayout);
    DEVICE_PROC(api, vkDestroyDescriptorSetLayout);
    VkDescriptorSetLayoutSupport support{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
    support.supported = 0x7777; // must be overwritten
    query(api.device, &info, &support);
    CHECK(support.supported == VK_TRUE);
    VkDescriptorSetLayout layout{};
    CHECK(vkCreateDescriptorSetLayout(api.device, &info, nullptr, &layout) == VK_SUCCESS &&
        layout);
    vkDestroyDescriptorSetLayout(api.device, layout, nullptr);
}

// Returns the number of layouts reported supported and then created.
static unsigned test_layout_support_positive(const Api &api,
    PFN_vkGetDescriptorSetLayoutSupport query)
{
    unsigned layouts = 0;
    const auto supported = [&](const VkDescriptorSetLayoutCreateInfo &layout) {
        expect_supported_and_creatable(api, query, layout);
        ++layouts;
    };
    static VkDescriptorSetLayoutBinding many[1024];
    for (uint32_t i = 0; i < 1024; ++i)
        many[i] = {1023 - i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
            VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    supported(info); // no bindings
    info.bindingCount = 1024; // maxPerSetDescriptors in 1024 bindings
    info.pBindings = many;
    supported(info);
    VkDescriptorSetLayoutBinding one{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1024,
        VK_SHADER_STAGE_ALL, nullptr};
    info.bindingCount = 1;
    info.pBindings = &one; // and in one binding
    supported(info);
    const VkDescriptorSetLayoutBinding mixed[] = {
        {5, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 3, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {9, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        // stageFlags are ignored when descriptorCount is 0
        {11, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 0, 0x7fff0000u, nullptr},
    };
    info.bindingCount = 4;
    info.pBindings = mixed;
    supported(info);
    // Immutable samplers, within maxPerSetDescriptors: one fragment-stage
    // descriptor with one ordinary nearest-filter sampler, then arrays. The
    // samplers use application allocation callbacks.
    DEVICE_PROC(api, vkCreateSampler);
    DEVICE_PROC(api, vkDestroySampler);
    Tracker tracker;
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.maxLod = 0.25f;
    VkSampler samplers[2]{};
    for (VkSampler &sampler : samplers)
        CHECK(vkCreateSampler(api.device, &sampler_info, &tracker.callbacks, &sampler) ==
            VK_SUCCESS && sampler);
    static VkSampler repeated[1024];
    for (uint32_t i = 0; i < 1024; ++i) repeated[i] = samplers[i & 1];
    for (const VkDescriptorType type : {VK_DESCRIPTOR_TYPE_SAMPLER,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER}) {
        VkDescriptorSetLayoutBinding immutable{0, type, 1, VK_SHADER_STAGE_FRAGMENT_BIT,
            &samplers[0]};
        info.bindingCount = 1;
        info.pBindings = &immutable;
        supported(info);
        immutable.descriptorCount = 1024;
        immutable.pImmutableSamplers = repeated;
        supported(info);
    }
    for (const VkSampler sampler : samplers)
        vkDestroySampler(api.device, sampler, &tracker.callbacks);
    CHECK(!tracker.live);
    // pImmutableSamplers is not read for a sampler binding of count 0 or for
    // another descriptor type (VUID 00282), so this pointer is never followed.
    const auto *unread = reinterpret_cast<const VkSampler *>(uintptr_t{1});
    const VkDescriptorSetLayoutBinding ignored[] = {
        {0, VK_DESCRIPTOR_TYPE_SAMPLER, 0, VK_SHADER_STAGE_FRAGMENT_BIT, unread},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
            unread},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, unread},
    };
    info.bindingCount = 3;
    info.pBindings = ignored;
    supported(info);
    return layouts;
}

static void check_maintenance3_properties(const Api &api)
{
    INSTANCE_PROC(api, vkGetPhysicalDeviceProperties2KHR);
    VkPhysicalDeviceMaintenance3Properties maintenance{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_3_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    properties.pNext = &maintenance;
    vkGetPhysicalDeviceProperties2KHR(api.physical, &properties);
    CHECK(maintenance.maxPerSetDescriptors == 1024);
    CHECK(maintenance.maxMemoryAllocationSize == (1ull << 30));
}

#ifndef OSVGPU_RECORDING_TEST_FIXTURE
// ---- released ICD through a loader ----

static bool has_device_extension(const Api &api, const char *name)
{
    INSTANCE_PROC(api, vkEnumerateDeviceExtensionProperties);
    VkExtensionProperties items[64]{};
    uint32_t count = 64;
    CHECK(vkEnumerateDeviceExtensionProperties(api.physical, nullptr, &count, items) ==
        VK_SUCCESS);
    for (uint32_t i = 0; i < count; ++i)
        if (!std::strcmp(items[i].extensionName, name)) return true;
    return false;
}

static void test_released_dispatch(Api &api)
{
    VkQueueFlags flags = 0;
    queue_flags(api, &flags);
    std::printf("queue_family_flags=0x%x\n", flags);
    CHECK(flags == VK_QUEUE_TRANSFER_BIT); // so no recording command is called here

    api.device = make_device(api, nullptr, 0, nullptr);
    unsigned missing = 0;
    for (const char *name : core10_names)
        if (!api.gdpa(api.device, name)) {
            std::printf("missing core 1.0 command %s\n", name);
            ++missing;
        }
    const bool offers_maintenance3 =
        has_device_extension(api, VK_KHR_MAINTENANCE3_EXTENSION_NAME);
    std::printf("missing_core10=%u maintenance3_advertised=%d\n", missing,
        offers_maintenance3);
    CHECK(!missing && offers_maintenance3);
    std::puts("PASS dispatch: 7 core 1.0 recording commands resolve on the released device");
    CHECK(!api.gdpa(api.device, "vkGetDescriptorSetLayoutSupportKHR"));
    for (const auto &item : promoted_names) {
        if (api.gdpa(api.device, item.name)) {
            std::printf("unexpected 1.x command %s\n", item.name);
            CHECK(false);
        }
    }
    for (const char *name : gated_extension_names) {
        if (api.gdpa(api.device, name)) {
            std::printf("unexpected extension command %s\n", name);
            CHECK(false);
        }
        std::printf("PASS %s does not resolve: extension not advertised\n", name);
    }
    std::puts("PASS dispatch: 18 core 1.1-1.4 names do not resolve on a 1.0 device");
    destroy_test_device(api);

    const char *const absent[] = {"VK_KHR_create_renderpass2",
        "VK_KHR_dynamic_rendering", "VK_KHR_push_descriptor", "VK_KHR_maintenance5",
        "VK_KHR_maintenance6", "VK_EXT_extended_dynamic_state"};
    for (const char *name : absent) {
        CHECK(!has_device_extension(api, name));
        VkResult result = VK_SUCCESS;
        const VkDevice device = make_device(api, nullptr, 1, &name, &result);
        CHECK(result == VK_ERROR_EXTENSION_NOT_PRESENT && !device);
    }

    const char *maintenance3 = VK_KHR_MAINTENANCE3_EXTENSION_NAME;
    api.device = make_device(api, nullptr, 1, &maintenance3);
    check_maintenance3_properties(api);
    NAMED_PROC(api, vkGetDescriptorSetLayoutSupport, query,
        "vkGetDescriptorSetLayoutSupportKHR");
    CHECK(!api.gdpa(api.device, "vkGetDescriptorSetLayoutSupport"));
    for (const char *name : gated_extension_names) CHECK(!api.gdpa(api.device, name));
    const unsigned layouts = test_layout_support_positive(api, query);
    CHECK(layouts == 9);
    std::printf("PASS vkGetDescriptorSetLayoutSupportKHR: %u layouts reported supported, "
        "then created and destroyed (4 of them with immutable samplers)\n", layouts);
    destroy_test_device(api);

    // No advertised extension unlocks any other name, even all together.
    INSTANCE_PROC(api, vkEnumerateDeviceExtensionProperties);
    VkExtensionProperties items[64]{};
    uint32_t count = 64;
    CHECK(vkEnumerateDeviceExtensionProperties(api.physical, nullptr, &count, items) ==
        VK_SUCCESS);
    const char *names[64]{};
    for (uint32_t i = 0; i < count; ++i) {
        names[i] = items[i].extensionName;
        std::printf("advertised device extension %s\n", names[i]);
    }
    api.device = make_device(api, nullptr, count, names);
    for (const char *name : gated_extension_names) CHECK(!api.gdpa(api.device, name));
    for (const auto &item : promoted_names) CHECK(!api.gdpa(api.device, item.name));
    std::printf("PASS dispatch: all %u advertised extensions enabled, 32 names still "
        "do not resolve\n", count);
    destroy_test_device(api);
}

// The ICD's own vkGetInstanceProcAddr, without the loader's trampolines.
static void test_icd_instance_lookup(PFN_vkGetInstanceProcAddr icd_gipa)
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        icd_gipa(nullptr, "vkCreateInstance"));
    CHECK(create);
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkInstance instance{};
    CHECK(create(&info, nullptr, &instance) == VK_SUCCESS);
    for (const char *name : core10_names) CHECK(icd_gipa(instance, name));
    CHECK(icd_gipa(instance, "vkGetDescriptorSetLayoutSupportKHR"));
    for (const auto &item : promoted_names) CHECK(!icd_gipa(instance, item.name));
    for (const char *name : gated_extension_names) CHECK(!icd_gipa(instance, name));
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(
        icd_gipa(instance, "vkDestroyInstance"));
    CHECK(destroy);
    destroy(instance, nullptr);
    std::puts("PASS dispatch: ICD vkGetInstanceProcAddr resolves 7 core 1.0 names and "
        "vkGetDescriptorSetLayoutSupportKHR, not the other 32");
}
#else
// ---- recording fixture ----

static const uint32_t all_versions[] = {VK_API_VERSION_1_0, VK_API_VERSION_1_1,
    VK_API_VERSION_1_2, VK_API_VERSION_1_3, VK_API_VERSION_1_4};
static const char *const all_extensions[] = {
    VK_KHR_MAINTENANCE1_EXTENSION_NAME, VK_KHR_MAINTENANCE3_EXTENSION_NAME,
    VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME,
    "VK_KHR_maintenance2", "VK_KHR_multiview", "VK_KHR_create_renderpass2",
    "VK_KHR_depth_stencil_resolve", "VK_KHR_dynamic_rendering",
    "VK_KHR_push_descriptor", "VK_KHR_maintenance5", "VK_KHR_maintenance6",
    "VK_EXT_extended_dynamic_state",
};
static constexpr uint32_t all_extension_count =
    sizeof(all_extensions) / sizeof(all_extensions[0]);

static VkInstance make_instance(Api &api, uint32_t version, bool debug_utils = false)
{
    api.gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(vk_icdGetInstanceProcAddr);
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        api.gipa(nullptr, "vkCreateInstance"));
    CHECK(create);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = version;
    const char *const extensions[] = {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_EXT_DEBUG_UTILS_EXTENSION_NAME};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = debug_utils ? 2 : 1;
    info.ppEnabledExtensionNames = extensions;
    CHECK(create(&info, nullptr, &api.instance) == VK_SUCCESS);
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(api.instance, &backend);
    INSTANCE_PROC(api, vkEnumeratePhysicalDevices);
    uint32_t count = 1;
    CHECK(vkEnumeratePhysicalDevices(api.instance, &count, &api.physical) == VK_SUCCESS &&
        count == 1);
    api.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        api.gipa(api.instance, "vkGetDeviceProcAddr"));
    CHECK(api.gdpa);
    return api.instance;
}

static void destroy_instance(Api &api)
{
    INSTANCE_PROC(api, vkDestroyInstance);
    vkDestroyInstance(api.instance, nullptr);
    api.instance = VK_NULL_HANDLE;
}

// The features this test enables. Each is queried first and must be reported.
struct Features {
    VkPhysicalDeviceDynamicRenderingFeatures rendering{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    VkPhysicalDeviceMaintenance5Features maintenance5{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES};
    VkPhysicalDeviceMaintenance6Features maintenance6{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES};
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT dynamic_state{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
};

static void query_features(const Api &api, void *chain)
{
    INSTANCE_PROC(api, vkGetPhysicalDeviceFeatures2KHR);
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    features.pNext = chain;
    std::memset(&features.features, 0xff, sizeof(features.features));
    vkGetPhysicalDeviceFeatures2KHR(api.physical, &features);
    const VkPhysicalDeviceFeatures none{};
    CHECK(!std::memcmp(&features.features, &none, sizeof(none)));
    CHECK(features.pNext == chain);
}

// All extensions, and the features the commands under test need: each one is
// read back from the query and the queried structures are what is requested.
static VkDevice make_full_device(const Api &api)
{
    Features f;
    f.rendering.pNext = &f.maintenance5;
    f.maintenance5.pNext = &f.maintenance6;
    f.maintenance6.pNext = &f.dynamic_state;
    query_features(api, &f.rendering);
    CHECK(f.rendering.dynamicRendering == VK_TRUE &&
        f.maintenance5.maintenance5 == VK_TRUE &&
        f.maintenance6.maintenance6 == VK_TRUE &&
        f.dynamic_state.extendedDynamicState == VK_TRUE);
    return make_device(api, &f.rendering, all_extension_count, all_extensions);
}

// ---- feature and extension negotiation ----

// The VkBool32 members of a structure, as indices after sType and pNext.
struct FeatureStruct {
    const char *label;
    VkStructureType type;
    uint32_t members;
    uint32_t offered[3]; // 1-based member numbers the fixture offers; 0 ends
    uint32_t version;    // instance version of the per-member cases
};
#define MEMBERS(type, first, last) \
    static_cast<uint32_t>((offsetof(type, last) - offsetof(type, first)) / \
        sizeof(VkBool32) + 1)
#define NUMBER(type, first, member) MEMBERS(type, first, member)
static const FeatureStruct feature_structs[] = {
    {"DynamicRendering", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
        1, {1}, VK_API_VERSION_1_2},
    {"Maintenance5", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_5_FEATURES,
        1, {1}, VK_API_VERSION_1_2},
    {"Maintenance6", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MAINTENANCE_6_FEATURES,
        1, {1}, VK_API_VERSION_1_2},
    {"ExtendedDynamicState",
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT,
        1, {1}, VK_API_VERSION_1_2},
    {"Vulkan13", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        MEMBERS(VkPhysicalDeviceVulkan13Features, robustImageAccess, maintenance4),
        {NUMBER(VkPhysicalDeviceVulkan13Features, robustImageAccess, dynamicRendering)},
        VK_API_VERSION_1_3},
    {"Vulkan14", VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        MEMBERS(VkPhysicalDeviceVulkan14Features, globalPriorityQuery, pushDescriptor),
        {NUMBER(VkPhysicalDeviceVulkan14Features, globalPriorityQuery, maintenance5),
            NUMBER(VkPhysicalDeviceVulkan14Features, globalPriorityQuery, maintenance6),
            NUMBER(VkPhysicalDeviceVulkan14Features, globalPriorityQuery, pushDescriptor)},
        VK_API_VERSION_1_4},
    {"ShaderDrawParameters",
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES,
        MEMBERS(VkPhysicalDeviceShaderDrawParametersFeatures, shaderDrawParameters,
            shaderDrawParameters),
        {0, 0, 0}, VK_API_VERSION_1_1},
};
#undef MEMBERS
#undef NUMBER

struct RawFeatures {
    VkStructureType sType;
    void *pNext;
    VkBool32 member[64];
};

static bool offers(const FeatureStruct &item, uint32_t number)
{
    for (const uint32_t value : item.offered)
        if (value == number) return true;
    return false;
}

static long negotiation_cases = 0;
static void expect_device(const Api &api, int line, VkResult expected, const void *chain,
    std::initializer_list<const char *> extensions,
    const VkPhysicalDeviceFeatures *enabled_features = nullptr)
{
    VkResult result = VK_ERROR_UNKNOWN;
    const VkDevice device = make_device(api, chain,
        static_cast<uint32_t>(extensions.size()),
        extensions.size() ? extensions.begin() : nullptr, &result, enabled_features);
    if (result != expected || (expected != VK_SUCCESS && device)) {
        std::printf("vkCreateDevice at line %d returned %d, expected %d\n", line,
            result, expected);
        CHECK(false);
    }
    if (device) {
        Api created = api;
        created.device = device;
        destroy_test_device(created);
    }
    ++negotiation_cases;
}
#define EXPECT_DEVICE(api, expected, chain, ...) \
    expect_device(api, __LINE__, expected, chain, __VA_ARGS__)

#define E_MAINTENANCE2 "VK_KHR_maintenance2"
#define E_MULTIVIEW "VK_KHR_multiview"
#define E_RENDERPASS2 "VK_KHR_create_renderpass2"
#define E_RESOLVE "VK_KHR_depth_stencil_resolve"
#define E_RENDERING "VK_KHR_dynamic_rendering"
#define E_MAINTENANCE5 "VK_KHR_maintenance5"
#define E_MAINTENANCE6 "VK_KHR_maintenance6"
#define E_DYNAMIC "VK_EXT_extended_dynamic_state"
#define E_PUSH "VK_KHR_push_descriptor"
#define E_RENDERING_CHAIN E_MAINTENANCE2, E_MULTIVIEW, E_RENDERPASS2, E_RESOLVE, E_RENDERING

static void test_feature_negotiation(Api &api)
{
    // Queries: exactly the offered members are VK_TRUE, whatever the caller's
    // structure held before.
    make_instance(api, VK_API_VERSION_1_4);
    for (const auto &item : feature_structs) {
        RawFeatures raw{item.type, nullptr, {}};
        for (auto &value : raw.member) value = 0x5a5a5a5a;
        query_features(api, &raw);
        for (uint32_t i = 0; i < item.members; ++i)
            if (raw.member[i] != (offers(item, i + 1) ? VK_TRUE : VK_FALSE)) {
                std::printf("%s member %u reported %u\n", item.label, i + 1,
                    raw.member[i]);
                CHECK(false);
            }
        CHECK(raw.sType == item.type && !raw.pNext);
    }
    destroy_instance(api);
    // Requests: each member alone succeeds exactly when the query reports it.
    for (const auto &item : feature_structs) {
        make_instance(api, item.version);
        std::initializer_list<const char *> extensions = {E_RENDERING_CHAIN,
            E_MAINTENANCE5, E_MAINTENANCE6, E_DYNAMIC};
        for (uint32_t i = 0; i < item.members; ++i) {
            RawFeatures raw{item.type, nullptr, {}};
            raw.member[i] = VK_TRUE;
            EXPECT_DEVICE(api, offers(item, i + 1) ? VK_SUCCESS
                : VK_ERROR_FEATURE_NOT_PRESENT, &raw, extensions);
        }
        RawFeatures raw{item.type, nullptr, {}};
        EXPECT_DEVICE(api, VK_SUCCESS, &raw, extensions); // nothing requested
        raw.member[0] = 2; // not a VkBool32
        EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &raw, extensions);
        raw.member[0] = VK_FALSE;
        RawFeatures again = raw;
        raw.pNext = &again;
        EXPECT_DEVICE(api, VK_ERROR_INITIALIZATION_FAILED, &raw, extensions);
        destroy_instance(api);
    }

    // A structure needs its core version or its extension.
    Features f;
    f.rendering.dynamicRendering = VK_TRUE;
    f.maintenance5.maintenance5 = VK_TRUE;
    f.maintenance6.maintenance6 = VK_TRUE;
    f.dynamic_state.extendedDynamicState = VK_TRUE;
    VkPhysicalDeviceVulkan13Features v13{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    VkPhysicalDeviceVulkan14Features v14{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    make_instance(api, VK_API_VERSION_1_2);
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &f.rendering, {});
    EXPECT_DEVICE(api, VK_SUCCESS, &f.rendering, {E_RENDERING});
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &f.maintenance5, {});
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &f.maintenance6, {});
    EXPECT_DEVICE(api, VK_SUCCESS, &f.maintenance6, {E_MAINTENANCE6});
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &f.dynamic_state, {});
    EXPECT_DEVICE(api, VK_SUCCESS, &f.dynamic_state, {E_DYNAMIC});
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &v13, {});
    destroy_instance(api);
    make_instance(api, VK_API_VERSION_1_3);
    EXPECT_DEVICE(api, VK_SUCCESS, &f.rendering, {}); // core in 1.3
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &v14, {});
    destroy_instance(api);
    make_instance(api, VK_API_VERSION_1_4);
    EXPECT_DEVICE(api, VK_SUCCESS, &f.maintenance5, {}); // core in 1.4
    EXPECT_DEVICE(api, VK_SUCCESS, &f.maintenance6, {});
    // A core-version structure excludes the structures it absorbed.
    v13.pNext = &f.rendering;
    f.rendering.pNext = nullptr;
    EXPECT_DEVICE(api, VK_ERROR_INITIALIZATION_FAILED, &v13, {});
    v14.pNext = &f.maintenance6;
    EXPECT_DEVICE(api, VK_ERROR_INITIALIZATION_FAILED, &v14, {});
    v14.pNext = nullptr;
    // With VK_KHR_push_descriptor a Vulkan14 structure must set pushDescriptor.
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &v14, {E_PUSH});
    v14.pushDescriptor = VK_TRUE;
    EXPECT_DEVICE(api, VK_SUCCESS, &v14, {E_PUSH});
    // Core features, and structures the fixture does not offer at all.
    VkPhysicalDeviceFeatures2 core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    EXPECT_DEVICE(api, VK_SUCCESS, &core, {});
    core.features.robustBufferAccess = VK_TRUE;
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &core, {});
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, nullptr, {}, &core.features);
    const VkPhysicalDeviceFeatures none{};
    core.features = none;
    EXPECT_DEVICE(api, VK_ERROR_INITIALIZATION_FAILED, &core, {}, &none);
    // A core 1.1 structure that asks for nothing is valid; its one member is
    // not offered.
    VkPhysicalDeviceShaderDrawParametersFeatures draw_parameters{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_DRAW_PARAMETERS_FEATURES};
    EXPECT_DEVICE(api, VK_SUCCESS, &draw_parameters, {});
    draw_parameters.shaderDrawParameters = VK_TRUE;
    EXPECT_DEVICE(api, VK_ERROR_FEATURE_NOT_PRESENT, &draw_parameters, {});
    destroy_instance(api);

    // Extension dependencies.
    const VkResult missing = VK_ERROR_EXTENSION_NOT_PRESENT;
    make_instance(api, VK_API_VERSION_1_0);
    EXPECT_DEVICE(api, missing, nullptr, {E_MAINTENANCE6});
    EXPECT_DEVICE(api, missing, nullptr, {E_MULTIVIEW, E_RENDERPASS2});
    EXPECT_DEVICE(api, missing, nullptr, {E_MAINTENANCE2, E_RENDERPASS2});
    EXPECT_DEVICE(api, missing, nullptr, {E_RESOLVE});
    EXPECT_DEVICE(api, missing, nullptr, {E_RENDERING_CHAIN, E_MAINTENANCE5});
    EXPECT_DEVICE(api, VK_SUCCESS, nullptr, {E_RENDERING_CHAIN});
    destroy_instance(api);
    make_instance(api, VK_API_VERSION_1_1);
    EXPECT_DEVICE(api, missing, nullptr, {E_RENDERING});
    EXPECT_DEVICE(api, missing, nullptr, {E_MAINTENANCE5});
    EXPECT_DEVICE(api, VK_SUCCESS, nullptr, {E_RESOLVE, E_RENDERING, E_RENDERPASS2});
    destroy_instance(api);
    make_instance(api, VK_API_VERSION_1_2);
    EXPECT_DEVICE(api, VK_SUCCESS, nullptr, {E_RENDERING});
    EXPECT_DEVICE(api, VK_SUCCESS, nullptr, {E_RENDERING, E_MAINTENANCE5});
    destroy_instance(api);
    std::printf("PASS negotiation: queries report 7 feature members (dynamicRendering "
        "twice, maintenance5 and 6 twice, pushDescriptor, extendedDynamicState); "
        "%ld vkCreateDevice cases\n", negotiation_cases);
}

// Vulkan 1.1 is required by maintenance5 (with these extensions) and maintenance6.
static bool extension_allowed(const char *name, uint32_t version)
{
    return version >= VK_API_VERSION_1_1 ||
        (std::strcmp(name, "VK_KHR_maintenance5") &&
            std::strcmp(name, "VK_KHR_maintenance6"));
}

static void test_dispatch(Api &api)
{
    struct Alias { const char *extension; const char *core; bool needs11; };
    const Alias aliases[] = {
        {"vkCreateRenderPass2KHR", "vkCreateRenderPass2", false},
        {"vkCmdBeginRenderPass2KHR", "vkCmdBeginRenderPass2", false},
        {"vkCmdNextSubpass2KHR", "vkCmdNextSubpass2", false},
        {"vkCmdEndRenderPass2KHR", "vkCmdEndRenderPass2", false},
        {"vkCmdBeginRenderingKHR", "vkCmdBeginRendering", false},
        {"vkCmdEndRenderingKHR", "vkCmdEndRendering", false},
        {"vkCmdBindVertexBuffers2EXT", "vkCmdBindVertexBuffers2", false},
        {"vkCmdBindIndexBuffer2KHR", "vkCmdBindIndexBuffer2", true},
        {"vkCmdBindDescriptorSets2KHR", "vkCmdBindDescriptorSets2", true},
        {"vkCmdPushConstants2KHR", "vkCmdPushConstants2", true},
        {"vkCmdPushDescriptorSetKHR", "vkCmdPushDescriptorSet", false},
        {"vkCmdPushDescriptorSet2KHR", "vkCmdPushDescriptorSet2", true},
        {"vkCmdPushDescriptorSetWithTemplateKHR", "vkCmdPushDescriptorSetWithTemplate",
            false},
        {"vkCmdPushDescriptorSetWithTemplate2KHR",
            "vkCmdPushDescriptorSetWithTemplate2", true},
    };
    for (const uint32_t version : all_versions) {
        make_instance(api, version);
        // No extensions: only core names up to the instance's version.
        api.device = make_device(api, nullptr, 0, nullptr);
        for (const char *name : core10_names) {
            CHECK(api.gdpa(api.device, name));
            CHECK(api.gipa(api.instance, name) == api.gdpa(api.device, name));
        }
        for (const auto &item : promoted_names) {
            const bool expected = version >= item.version;
            if (!api.gdpa(api.device, item.name) == expected) {
                std::printf("version 1.%u: wrong answer for %s\n",
                    VK_API_VERSION_MINOR(version), item.name);
                CHECK(false);
            }
            CHECK(api.gipa(api.instance, item.name) == api.gdpa(api.device, item.name));
        }
        for (const char *name : gated_extension_names) CHECK(!api.gdpa(api.device, name));
        CHECK(!api.gdpa(api.device, "vkGetDescriptorSetLayoutSupportKHR"));
        CHECK(!api.gdpa(api.device, "vkCmdSetCullModeEXT"));
        CHECK(!!api.gdpa(api.device, "vkCmdSetCullMode") ==
            (version >= VK_API_VERSION_1_3));
        destroy_test_device(api);
        // Every extension the version allows: aliases match their core function.
        const char *enabled[all_extension_count]{};
        uint32_t enabled_count = 0;
        for (const char *name : all_extensions)
            if (extension_allowed(name, version)) enabled[enabled_count++] = name;
        api.device = make_device(api, nullptr, enabled_count, enabled);
        for (const auto &alias : aliases) {
            const PFN_vkVoidFunction function = api.gdpa(api.device, alias.extension);
            if (alias.needs11 && version < VK_API_VERSION_1_1) {
                CHECK(!function);
                continue;
            }
            if (!function) std::printf("missing %s\n", alias.extension);
            CHECK(function);
            CHECK(api.gipa(api.instance, alias.extension) == function);
            const PFN_vkVoidFunction core = api.gdpa(api.device, alias.core);
            CHECK(!core || core == function);
        }
        const PFN_vkVoidFunction setter = api.gdpa(api.device, "vkCmdSetCullModeEXT");
        CHECK(setter && api.gipa(api.instance, "vkCmdSetCullModeEXT") == setter);
        CHECK(!!api.gdpa(api.device, "vkCmdSetCullMode") ==
            (version >= VK_API_VERSION_1_3));
        destroy_test_device(api);
        destroy_instance(api);
    }
    // Each extension name needs its own extension. Every set below includes the
    // extension dependencies for its instance version.
#define RENDERPASS2 "VK_KHR_maintenance2", "VK_KHR_multiview", "VK_KHR_create_renderpass2"
#define RENDERING RENDERPASS2, "VK_KHR_depth_stencil_resolve", "VK_KHR_dynamic_rendering"
    const char *const renderpass2[] = {RENDERPASS2};
    const char *const rendering[] = {RENDERING};
    const char *const maintenance5[] = {RENDERING, "VK_KHR_maintenance5"};
    const char *const maintenance6[] = {"VK_KHR_maintenance6"};
    const char *const state[] = {"VK_EXT_extended_dynamic_state"};
    const char *const push[] = {"VK_KHR_push_descriptor"};
    const char *const push_template[] = {"VK_KHR_push_descriptor",
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME};
    const char *const push2[] = {"VK_KHR_push_descriptor", "VK_KHR_maintenance6"};
#undef RENDERING
#undef RENDERPASS2
    struct Set {
        uint32_t version, count;
        const char *const *extensions;
        const char *resolves[4]; // exactly these gated names resolve
    };
#define SET(version, list, ...) \
    {version, sizeof(list) / sizeof(list[0]), list, {__VA_ARGS__}}
    const Set sets[] = {
        SET(VK_API_VERSION_1_0, renderpass2, "vkCreateRenderPass2KHR",
            "vkCmdBeginRenderPass2KHR", "vkCmdNextSubpass2KHR", "vkCmdEndRenderPass2KHR"),
        SET(VK_API_VERSION_1_0, state, "vkCmdBindVertexBuffers2EXT"),
        SET(VK_API_VERSION_1_0, push, "vkCmdPushDescriptorSetKHR"),
        SET(VK_API_VERSION_1_0, push_template, "vkCmdPushDescriptorSetKHR",
            "vkCmdPushDescriptorSetWithTemplateKHR"),
        SET(VK_API_VERSION_1_1, maintenance6, "vkCmdBindDescriptorSets2KHR",
            "vkCmdPushConstants2KHR"),
        SET(VK_API_VERSION_1_1, push, "vkCmdPushDescriptorSetKHR",
            "vkCmdPushDescriptorSetWithTemplateKHR"),
        SET(VK_API_VERSION_1_1, push2, "vkCmdPushDescriptorSetKHR",
            "vkCmdPushDescriptorSetWithTemplateKHR", nullptr, nullptr),
    };
#undef SET
    for (const auto &set : sets) {
        make_instance(api, set.version);
        api.device = make_device(api, nullptr, set.count, set.extensions);
        const bool both = set.extensions == push2;
        for (const char *name : gated_extension_names) {
            bool expected = false;
            for (const char *item : set.resolves)
                expected = expected || (item && !std::strcmp(item, name));
            // The two together add the push-descriptor "2" names and maintenance6's.
            if (both)
                expected = expected || !std::strcmp(name, "vkCmdBindDescriptorSets2KHR") ||
                    !std::strcmp(name, "vkCmdPushConstants2KHR") ||
                    !std::strcmp(name, "vkCmdPushDescriptorSet2KHR") ||
                    !std::strcmp(name, "vkCmdPushDescriptorSetWithTemplate2KHR");
            if (!api.gdpa(api.device, name) == expected) {
                std::printf("extension set starting %s: wrong answer for %s\n",
                    set.extensions[0], name);
                CHECK(false);
            }
        }
        destroy_test_device(api);
        destroy_instance(api);
    }
    // dynamic_rendering alone adds the rendering names; maintenance5 adds one more.
    make_instance(api, VK_API_VERSION_1_1);
    api.device = make_device(api, nullptr, 5, rendering);
    CHECK(api.gdpa(api.device, "vkCmdBeginRenderingKHR") &&
        api.gdpa(api.device, "vkCmdEndRenderingKHR") &&
        !api.gdpa(api.device, "vkCmdBindIndexBuffer2KHR"));
    destroy_test_device(api);
    api.device = make_device(api, nullptr, 6, maintenance5);
    CHECK(api.gdpa(api.device, "vkCmdBindIndexBuffer2KHR"));
    destroy_test_device(api);
    destroy_instance(api);
    std::puts("PASS dispatch: core names follow the API version (1.0-1.4), "
        "extension names follow the enabled extensions, aliases match");
}

#define DEVICE_FUNCTIONS(X) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkFreeCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkResetCommandBuffer) X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) \
    X(vkDestroyImageView) X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateDescriptorSetLayout) \
    X(vkDestroyDescriptorSetLayout) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCmdFillBuffer) X(vkCmdExecuteCommands) \
    X(vkGetDeviceQueue) X(vkQueueSubmit) X(vkQueueWaitIdle) X(vkResetCommandPool) \
    X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdBindVertexBuffers) \
    X(vkCmdBindIndexBuffer) X(vkCmdBeginRenderPass) X(vkCmdNextSubpass) \
    X(vkCmdEndRenderPass)

struct Table {
#define DECLARE(name) PFN_##name name = nullptr;
    DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE
};

static constexpr VkDeviceSize buffer_bytes = 1024;
static constexpr uint32_t image_extent = 64;

struct Buffer { VkBuffer handle; VkDeviceMemory memory; };
struct Image { VkImage handle; VkDeviceMemory memory; VkImageView view; };

struct World {
    Api api;
    Table vk;
    Tracker pool_tracker;
    VkCommandPool pool{};
    VkCommandBuffer primary{}, secondary{};
    Buffer vertex_a{}, vertex_b{}, index{}, plain{}, uniform{};
    VkBuffer unbound{};
    Image color_a{}, color_b{}, color_input{}, no_color{};
};

static Buffer make_buffer(World &w, VkBufferUsageFlags usage)
{
    Buffer item{};
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = buffer_bytes;
    info.usage = usage;
    CHECK(w.vk.vkCreateBuffer(w.api.device, &info, nullptr, &item.handle) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    w.vk.vkGetBufferMemoryRequirements(w.api.device, item.handle, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    CHECK(w.vk.vkAllocateMemory(w.api.device, &allocate, nullptr, &item.memory) == VK_SUCCESS);
    CHECK(w.vk.vkBindBufferMemory(w.api.device, item.handle, item.memory, 0) == VK_SUCCESS);
    return item;
}

static Image make_image(World &w, VkImageUsageFlags usage,
    VkFormat format = VK_FORMAT_R8_UNORM,
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, VkImageTiling tiling = VK_IMAGE_TILING_LINEAR)
{
    Image item{};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = format;
    info.extent = {image_extent, image_extent, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = samples;
    info.tiling = tiling;
    info.usage = usage;
    CHECK(w.vk.vkCreateImage(w.api.device, &info, nullptr, &item.handle) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    w.vk.vkGetImageMemoryRequirements(w.api.device, item.handle, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    CHECK(w.vk.vkAllocateMemory(w.api.device, &allocate, nullptr, &item.memory) == VK_SUCCESS);
    CHECK(w.vk.vkBindImageMemory(w.api.device, item.handle, item.memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = item.handle;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = format;
    view.subresourceRange = {format == VK_FORMAT_D16_UNORM ?
        VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    // Views need a usage the image was created with; the no_color control has
    // SAMPLED only.
    CHECK(w.vk.vkCreateImageView(w.api.device, &view, nullptr, &item.view) == VK_SUCCESS);
    return item;
}

static void make_world_pool(World &w, VkDevice device)
{
    w.api.device = device;
    unsigned missing = 0;
#define LOAD(name) \
    w.vk.name = reinterpret_cast<PFN_##name>(w.api.gdpa(w.api.device, #name)); \
    if (!w.vk.name) { std::printf("missing device command %s\n", #name); ++missing; }
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    CHECK(!missing);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    CHECK(w.vk.vkCreateCommandPool(w.api.device, &pool, &w.pool_tracker.callbacks,
        &w.pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = w.pool;
    allocate.commandBufferCount = 1;
    CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, &w.primary) == VK_SUCCESS);
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, &w.secondary) ==
        VK_SUCCESS);
}

static void make_world(World &w, VkDevice device)
{
    make_world_pool(w, device);
    w.vertex_a = make_buffer(w, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    w.vertex_b = make_buffer(w, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    w.index = make_buffer(w, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    w.plain = make_buffer(w, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    w.uniform = make_buffer(w, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    VkBufferCreateInfo unbound{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    unbound.size = buffer_bytes;
    unbound.usage = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    CHECK(w.vk.vkCreateBuffer(w.api.device, &unbound, nullptr, &w.unbound) == VK_SUCCESS);
    w.color_a = make_image(w, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    w.color_b = make_image(w, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT);
    w.color_input = make_image(w, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_INPUT_ATTACHMENT_BIT);
    w.no_color = make_image(w, VK_IMAGE_USAGE_SAMPLED_BIT);
}

static void begin(World &w, VkCommandBuffer buffer)
{
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if (buffer == w.secondary) info.pInheritanceInfo = &inheritance;
    CHECK(w.vk.vkBeginCommandBuffer(buffer, &info) == VK_SUCCESS);
}

// What the recording commands can change.
struct Snapshot {
    bool present;
    osvgpu_draw_state state;
    uint32_t commands;
};
static Snapshot snapshot(VkCommandBuffer buffer)
{
    Snapshot result;
    std::memset(&result, 0, sizeof(result));
    const osvgpu_draw_state *state = osvgpu_vulkan_fixture_draw_state(buffer);
    result.present = state != nullptr;
    if (state) std::memcpy(&result.state, state, sizeof(*state));
    result.commands = osvgpu_vulkan_fixture_recorded_command_count(buffer);
    return result;
}

// A fresh command buffer: `prepare` must be accepted, `bad` must be rejected,
// must leave the recorded state as it was and must make vkEndCommandBuffer fail.
// The state object itself may appear (zeroed) when nothing was stored before.
static long rejected_inputs = 0;
static void expect_rejected(World &w, int line, VkCommandBuffer buffer,
    const std::function<void()> &prepare, const std::function<void()> &bad)
{
    begin(w, buffer);
    if (prepare) prepare();
    if (osvgpu_vulkan_fixture_recording_rejected(buffer)) {
        std::printf("preparation rejected at line %d\n", line);
        CHECK(false);
    }
    const Snapshot before = snapshot(buffer);
    bad();
    if (!osvgpu_vulkan_fixture_recording_rejected(buffer)) {
        std::printf("accepted invalid input at line %d\n", line);
        CHECK(false);
    }
    const Snapshot after = snapshot(buffer);
    if (before.present && std::memcmp(&before.state, &after.state, sizeof(before.state))) {
        std::printf("rejected input changed the state at line %d\n", line);
        CHECK(false);
    }
    if (!before.present) {
        const osvgpu_draw_state zero{};
        CHECK(!after.present || (!after.state.vertex_valid && !after.state.index_valid &&
            after.state.scope.kind == zero.scope.kind && !after.state.render_work));
    }
    CHECK(w.vk.vkEndCommandBuffer(buffer) != VK_SUCCESS);
    CHECK(w.vk.vkResetCommandBuffer(buffer, 0) == VK_SUCCESS);
    ++rejected_inputs;
}
#define REJECT(w, buffer, prepare, ...) \
    expect_rejected(w, __LINE__, buffer, prepare, [&] { __VA_ARGS__; })

static const std::function<void()> nothing;

static void finish(World &w, VkCommandBuffer buffer)
{
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(buffer));
    CHECK(w.vk.vkEndCommandBuffer(buffer) == VK_SUCCESS);
}

static const osvgpu_draw_state &state_of(VkCommandBuffer buffer)
{
    const osvgpu_draw_state *state = osvgpu_vulkan_fixture_draw_state(buffer);
    CHECK(state);
    return *state;
}

static void test_vertex_buffers(World &w)
{
    const VkBuffer buffers[2] = {w.vertex_a.handle, w.vertex_b.handle};
    const VkDeviceSize offsets[2] = {16, 1023};
    {
        const auto bind = w.vk.vkCmdBindVertexBuffers;
        begin(w, w.primary);
        VkBuffer caller_buffers[2] = {buffers[0], buffers[1]};
        VkDeviceSize caller_offsets[2] = {offsets[0], offsets[1]};
        bind(w.primary, 3, 2, caller_buffers, caller_offsets);
        caller_buffers[0] = w.vertex_b.handle;
        caller_offsets[0] = 999; // the state holds copies
        const auto &state = state_of(w.primary);
        CHECK(state.vertex_valid == (3u << 3) && !state.vertex_stride_valid);
        CHECK(state.vertex[3].buffer == buffers[0] && state.vertex[3].offset == 16 &&
            state.vertex[3].size == buffer_bytes - 16);
        CHECK(state.vertex[4].buffer == buffers[1] && state.vertex[4].offset == 1023 &&
            state.vertex[4].size == 1);
        CHECK(!state.render_work);
        bind(w.primary, 15, 1, buffers, offsets); // last binding
        CHECK(state_of(w.primary).vertex_valid == ((3u << 3) | (1u << 15)));
        finish(w, w.primary);
        const VkDeviceSize past[1] = {buffer_bytes};
        REJECT(w, w.primary, nothing, bind(w.primary, 16, 1, buffers, offsets));
        REJECT(w, w.primary, nothing, bind(w.primary, 15, 2, buffers, offsets));
        REJECT(w, w.primary, nothing, bind(w.primary, 2, UINT32_MAX, buffers, offsets));
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 0, buffers, offsets));
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 1, nullptr, offsets));
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 1, buffers, nullptr));
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 1, buffers, past));
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 1, &w.plain.handle, offsets));
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 1, &w.unbound, offsets));
        const VkBuffer null_buffer = VK_NULL_HANDLE;
        const VkDeviceSize zero = 0;
        REJECT(w, w.primary, nothing, bind(w.primary, 0, 1, &null_buffer, &zero));
        // The second element is bad: the first must not be stored either.
        const VkBuffer half[2] = {w.vertex_a.handle, w.plain.handle};
        REJECT(w, w.primary, [&] { bind(w.primary, 0, 1, buffers, offsets); },
            bind(w.primary, 0, 2, half, offsets));
    }
    std::puts("PASS (fixture) vkCmdBindVertexBuffers");
    for (const char *name : {"vkCmdBindVertexBuffers2", "vkCmdBindVertexBuffers2EXT"}) {
        NAMED_PROC(w.api, vkCmdBindVertexBuffers2, bind2, name);
        begin(w, w.primary);
        VkDeviceSize sizes[2] = {100, VK_WHOLE_SIZE};
        VkDeviceSize strides[2] = {32, OSVGPU_MAX_VERTEX_STRIDE};
        bind2(w.primary, 1, 2, buffers, offsets, sizes, strides);
        sizes[0] = 1;
        strides[0] = 1;
        auto *state = &state_of(w.primary);
        CHECK(state->vertex_valid == 6u && state->vertex_stride_valid == 6u);
        CHECK(state->vertex[1].size == 100 && state->vertex[1].stride == 32);
        CHECK(state->vertex[2].size == 1 && state->vertex[2].stride == 2048);
        // Without pSizes the size runs to the end; without pStrides the stride stays.
        const VkDeviceSize moved[1] = {24};
        bind2(w.primary, 1, 1, buffers, moved, nullptr, nullptr);
        CHECK(state->vertex[1].offset == 24 && state->vertex[1].size == buffer_bytes - 24);
        CHECK(state->vertex[1].stride == 32 && state->vertex_stride_valid == 6u);
        w.vk.vkCmdBindVertexBuffers(w.primary, 2, 1, buffers, moved);
        CHECK(state->vertex[2].stride == 2048 && state->vertex[2].buffer == buffers[0]);
        bind2(w.primary, 0, 0, buffers, moved, nullptr, nullptr); // no-op
        CHECK(state->vertex_valid == 6u);
        const VkDeviceSize exact[1] = {buffer_bytes - 24};
        bind2(w.primary, 0, 1, buffers, moved, exact, nullptr);
        CHECK(state->vertex[0].size == buffer_bytes - 24);
        finish(w, w.primary);
        const VkDeviceSize too_long[1] = {buffer_bytes - 23};
        const VkDeviceSize wide[1] = {OSVGPU_MAX_VERTEX_STRIDE + 1};
        const VkDeviceSize past[1] = {buffer_bytes};
        REJECT(w, w.primary, nothing,
            bind2(w.primary, 0, 1, buffers, moved, too_long, nullptr));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, 0, 1, buffers, moved, nullptr, wide));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, 0, 1, buffers, past, exact, nullptr));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, 0, 0, buffers, moved, exact, nullptr));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, 16, 1, buffers, moved, nullptr, nullptr));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, 0, 1, &w.index.handle, moved, nullptr, nullptr));
        std::printf("PASS (fixture) %s\n", name);
    }
}

static void test_index_buffers(World &w)
{
    {
        const auto bind = w.vk.vkCmdBindIndexBuffer;
        begin(w, w.primary);
        bind(w.primary, w.index.handle, 6, VK_INDEX_TYPE_UINT16);
        auto *state = &state_of(w.primary);
        CHECK(state->index_valid && state->index.buffer == w.index.handle &&
            state->index.offset == 6 && state->index.size == buffer_bytes - 6 &&
            state->index.type == VK_INDEX_TYPE_UINT16 && !state->vertex_valid);
        bind(w.primary, w.index.handle, 1020, VK_INDEX_TYPE_UINT32);
        CHECK(state->index.offset == 1020 && state->index.size == 4 &&
            state->index.type == VK_INDEX_TYPE_UINT32);
        finish(w, w.primary);
        REJECT(w, w.primary, nothing,
            bind(w.primary, w.index.handle, 0, VK_INDEX_TYPE_UINT8));
        REJECT(w, w.primary, nothing,
            bind(w.primary, w.index.handle, 0, VK_INDEX_TYPE_NONE_KHR));
        REJECT(w, w.primary, nothing,
            bind(w.primary, w.index.handle, 1, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing,
            bind(w.primary, w.index.handle, 6, VK_INDEX_TYPE_UINT32));
        REJECT(w, w.primary, nothing,
            bind(w.primary, w.index.handle, buffer_bytes, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing,
            bind(w.primary, w.vertex_a.handle, 0, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing, bind(w.primary, w.unbound, 0, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing,
            bind(w.primary, VK_NULL_HANDLE, 2, VK_INDEX_TYPE_UINT16)); // offset
        begin(w, w.primary); // maintenance6: a null buffer at offset 0
        bind(w.primary, w.index.handle, 8, VK_INDEX_TYPE_UINT16);
        bind(w.primary, VK_NULL_HANDLE, 0, VK_INDEX_TYPE_UINT32);
        CHECK(state_of(w.primary).index_valid && !state_of(w.primary).index.buffer &&
            !state_of(w.primary).index.size &&
            state_of(w.primary).index.type == VK_INDEX_TYPE_UINT32);
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        REJECT(w, w.primary,
            [&] { bind(w.primary, w.index.handle, 8, VK_INDEX_TYPE_UINT16); },
            bind(w.primary, w.index.handle, 3, VK_INDEX_TYPE_UINT16));
    }
    std::puts("PASS (fixture) vkCmdBindIndexBuffer");
    for (const char *name : {"vkCmdBindIndexBuffer2", "vkCmdBindIndexBuffer2KHR"}) {
        NAMED_PROC(w.api, vkCmdBindIndexBuffer2, bind2, name);
        begin(w, w.primary);
        bind2(w.primary, w.index.handle, 4, 12, VK_INDEX_TYPE_UINT32);
        auto *state = &state_of(w.primary);
        CHECK(state->index_valid && state->index.offset == 4 && state->index.size == 12);
        bind2(w.primary, w.index.handle, 2, VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT16);
        CHECK(state->index.size == buffer_bytes - 2);
        bind2(w.primary, w.index.handle, 1000, 24, VK_INDEX_TYPE_UINT16); // ends at end
        CHECK(state->index.offset == 1000 && state->index.size == 24);
        bind2(w.primary, VK_NULL_HANDLE, 0, VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT16);
        CHECK(state->index_valid && !state->index.buffer && !state->index.size);
        finish(w, w.primary);
        REJECT(w, w.primary, nothing,
            bind2(w.primary, VK_NULL_HANDLE, 4, VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT32));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, w.index.handle, 1000, 26, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, w.index.handle, 0, 3, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, w.index.handle, 0, 6, VK_INDEX_TYPE_UINT32));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, w.index.handle, buffer_bytes, 0, VK_INDEX_TYPE_UINT16));
        REJECT(w, w.primary, nothing,
            bind2(w.primary, w.plain.handle, 0, 4, VK_INDEX_TYPE_UINT16));
        std::printf("PASS (fixture) %s\n", name);
    }
}

static VkResult submit(World &w, VkCommandBuffer buffer)
{
    VkQueue queue{};
    w.vk.vkGetDeviceQueue(w.api.device, 0, 0, &queue);
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = 1;
    info.pCommandBuffers = &buffer;
    return w.vk.vkQueueSubmit(queue, 1, &info, VK_NULL_HANDLE);
}

// Storage retained with a command buffer: object scope, one allocation for the
// state, released by reset; a failed allocation surfaces at end.
static void test_state_lifetime(World &w)
{
    const VkDeviceSize zero = 0;
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    const long live = w.pool_tracker.live;
    const long objects = w.pool_tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT];
    begin(w, w.primary);
    CHECK(!osvgpu_vulkan_fixture_draw_state(w.primary));
    w.vk.vkCmdBindVertexBuffers(w.primary, 0, 1, &w.vertex_a.handle, &zero);
    w.vk.vkCmdBindIndexBuffer(w.primary, w.index.handle, 0, VK_INDEX_TYPE_UINT16);
    CHECK(w.pool_tracker.live == live + 1);
    CHECK(w.pool_tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] == objects + 1);
    CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 0);
    finish(w, w.primary);
    CHECK(state_of(w.primary).vertex_valid == 1);
    // Bindings alone leave nothing to execute: submission succeeds. This is the
    // control for the refused submission in test_dynamic_rendering.
    CHECK(submit(w, w.primary) == VK_SUCCESS);
    VkQueue queue{};
    w.vk.vkGetDeviceQueue(w.api.device, 0, 0, &queue);
    CHECK(w.vk.vkQueueWaitIdle(queue) == VK_SUCCESS);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    CHECK(!osvgpu_vulkan_fixture_draw_state(w.primary) && w.pool_tracker.live == live);
    begin(w, w.primary);
    w.pool_tracker.fail_after = 0;
    w.vk.vkCmdBindIndexBuffer(w.primary, w.index.handle, 0, VK_INDEX_TYPE_UINT16);
    w.pool_tracker.fail_after = -1;
    CHECK(!osvgpu_vulkan_fixture_draw_state(w.primary));
    CHECK(w.vk.vkEndCommandBuffer(w.primary) == VK_ERROR_OUT_OF_HOST_MEMORY);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    CHECK(w.pool_tracker.live == live);
    // vkCmdExecuteCommands leaves the primary's bindings undefined.
    begin(w, w.secondary);
    w.vk.vkCmdBindVertexBuffers(w.secondary, 2, 1, &w.vertex_b.handle, &zero);
    finish(w, w.secondary);
    begin(w, w.primary);
    w.vk.vkCmdBindVertexBuffers(w.primary, 0, 1, &w.vertex_a.handle, &zero);
    w.vk.vkCmdBindIndexBuffer(w.primary, w.index.handle, 0, VK_INDEX_TYPE_UINT16);
    w.vk.vkCmdExecuteCommands(w.primary, 1, &w.secondary);
    CHECK(!state_of(w.primary).vertex_valid && !state_of(w.primary).index_valid);
    CHECK(state_of(w.secondary).vertex_valid == 4);
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    CHECK(w.vk.vkResetCommandBuffer(w.secondary, 0) == VK_SUCCESS);
    CHECK(w.pool_tracker.live == live);
    std::puts("PASS (fixture) draw state: object scope, reset release, allocation "
        "failure, discard after vkCmdExecuteCommands");
}

// Two subpasses over three attachments:
//   0: colour in subpass 0 and subpass 1 (cleared once, kept in between)
//   1: colour in subpass 1 only
//   2: colour in subpass 0, input attachment in subpass 1
struct PassDescription2 {
    VkAttachmentDescription2 attachments[3];
    VkAttachmentReference2 colors0[2], colors1[2], input1[1];
    uint32_t preserve[1];
    VkSubpassDescription2 subpasses[3];
    VkSubpassDependency2 dependencies[2];
    VkRenderPassCreateInfo2 info;

    static VkAttachmentReference2 reference(uint32_t attachment, VkImageLayout layout,
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT)
    {
        VkAttachmentReference2 item{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2};
        item.attachment = attachment;
        item.layout = layout;
        item.aspectMask = aspect;
        return item;
    }
    void fill()
    {
        std::memset(this, 0, sizeof(*this));
        for (uint32_t i = 0; i < 3; ++i) {
            auto &item = attachments[i];
            item.sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2;
            item.format = VK_FORMAT_R8_UNORM;
            item.samples = VK_SAMPLE_COUNT_1_BIT;
            item.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            item.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            item.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
            item.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            item.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        }
        attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        colors0[0] = reference(0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        colors0[1] = reference(2, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        colors1[0] = reference(1, VK_IMAGE_LAYOUT_GENERAL);
        colors1[1] = reference(0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        input1[0] = reference(2, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        for (auto &item : subpasses) {
            item.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
            item.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        }
        subpasses[0].colorAttachmentCount = 2;
        subpasses[0].pColorAttachments = colors0;
        subpasses[1].colorAttachmentCount = 2;
        subpasses[1].pColorAttachments = colors1;
        subpasses[1].inputAttachmentCount = 1;
        subpasses[1].pInputAttachments = input1;
        for (auto &item : dependencies) {
            item.sType = VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2;
            item.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            item.dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
            item.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
            item.dstAccessMask = VK_ACCESS_INPUT_ATTACHMENT_READ_BIT;
        }
        dependencies[0].srcSubpass = 0;
        dependencies[0].dstSubpass = 1;
        dependencies[1].srcSubpass = 1;
        dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
        info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2;
        info.attachmentCount = 3;
        info.pAttachments = attachments;
        info.subpassCount = 2;
        info.pSubpasses = subpasses;
        info.dependencyCount = 2;
        info.pDependencies = dependencies;
    }
};

// The same pass in 1.0 structures: the expected retained copy.
struct PassDescription1 {
    VkAttachmentDescription attachments[3];
    VkAttachmentReference colors0[2], colors1[2], input1[1];
    VkSubpassDescription subpasses[2];
    VkSubpassDependency dependencies[2];
    VkRenderPassCreateInfo info;
    void fill()
    {
        PassDescription2 source;
        source.fill();
        std::memset(this, 0, sizeof(*this));
        for (uint32_t i = 0; i < 3; ++i) {
            const auto &s = source.attachments[i];
            attachments[i] = {s.flags, s.format, s.samples, s.loadOp, s.storeOp,
                s.stencilLoadOp, s.stencilStoreOp, s.initialLayout, s.finalLayout};
        }
        for (uint32_t i = 0; i < 2; ++i) {
            colors0[i] = {source.colors0[i].attachment, source.colors0[i].layout};
            colors1[i] = {source.colors1[i].attachment, source.colors1[i].layout};
            const auto &d = source.dependencies[i];
            dependencies[i] = {d.srcSubpass, d.dstSubpass, d.srcStageMask, d.dstStageMask,
                d.srcAccessMask, d.dstAccessMask, d.dependencyFlags};
            subpasses[i].pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        }
        input1[0] = {source.input1[0].attachment, source.input1[0].layout};
        subpasses[0].colorAttachmentCount = 2;
        subpasses[0].pColorAttachments = colors0;
        subpasses[1].colorAttachmentCount = 2;
        subpasses[1].pColorAttachments = colors1;
        subpasses[1].inputAttachmentCount = 1;
        subpasses[1].pInputAttachments = input1;
        info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        info.attachmentCount = 3;
        info.pAttachments = attachments;
        info.subpassCount = 2;
        info.pSubpasses = subpasses;
        info.dependencyCount = 2;
        info.pDependencies = dependencies;
    }
};

static VkFramebuffer make_framebuffer(World &w, VkRenderPass pass, uint32_t count,
    const VkImageView *views);

// NONE in every operation member, on this 1.4 device: the retained pass keeps
// the values, an instance reports them per subpass, and a NONE load needs no
// clear value.
static void check_none_operations(World &w, PFN_vkCreateRenderPass2 create)
{
    const auto edit = [](auto *attachments) {
        attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_NONE;
        attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_NONE;
        attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_NONE;
        attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_NONE;
        attachments[2].loadOp = VK_ATTACHMENT_LOAD_OP_NONE;
        attachments[2].storeOp = VK_ATTACHMENT_STORE_OP_NONE;
    };
    PassDescription2 description;
    description.fill();
    edit(description.attachments);
    PassDescription1 expected;
    expected.fill();
    edit(expected.attachments);
    VkRenderPass pass{};
    CHECK(create(w.api.device, &description.info, nullptr, &pass) == VK_SUCCESS && pass);
    CHECK(osvgpu_vulkan_fixture_render_pass_matches(w.api.device, pass, &expected.info));
    const VkImageView views[3] = {w.color_a.view, w.color_b.view, w.color_input.view};
    const VkFramebuffer framebuffer = make_framebuffer(w, pass, 3, views);
    const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        pass, framebuffer, {{0, 0}, {64, 64}}, 0, nullptr};
    begin(w, w.primary);
    w.vk.vkCmdBeginRenderPass(w.primary, &info, VK_SUBPASS_CONTENTS_INLINE);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    const auto &scope = state_of(w.primary).scope;
    // Subpass 0: attachment 0 is used again later, attachment 2 only as input.
    CHECK(scope.colors[0].view == w.color_a.view &&
        scope.colors[0].load_op == VK_ATTACHMENT_LOAD_OP_NONE &&
        scope.colors[0].store_op == VK_ATTACHMENT_STORE_OP_STORE);
    CHECK(scope.colors[1].view == w.color_input.view &&
        scope.colors[1].load_op == VK_ATTACHMENT_LOAD_OP_NONE &&
        scope.colors[1].store_op == VK_ATTACHMENT_STORE_OP_STORE);
    w.vk.vkCmdNextSubpass(w.primary, VK_SUBPASS_CONTENTS_INLINE);
    CHECK(scope.colors[1].view == w.color_a.view &&
        scope.colors[1].load_op == VK_ATTACHMENT_LOAD_OP_LOAD &&
        scope.colors[1].store_op == VK_ATTACHMENT_STORE_OP_NONE);
    w.vk.vkCmdEndRenderPass(w.primary);
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    w.vk.vkDestroyFramebuffer(w.api.device, framebuffer, nullptr);
    w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);
}

static void test_create_render_pass2(World &w, const char *name)
{
    NAMED_PROC(w.api, vkCreateRenderPass2, create, name);
    auto *description = new PassDescription2;
    description->fill();
    PassDescription1 expected;
    expected.fill();
    VkRenderPass pass{};
    CHECK(create(w.api.device, &description->info, nullptr, &pass) == VK_SUCCESS && pass);
    std::memset(description, 0xa5, sizeof(*description)); // the object holds copies
    delete description;
    CHECK(osvgpu_vulkan_fixture_render_pass_matches(w.api.device, pass, &expected.info));
    const VkImageAspectFlags color = VK_IMAGE_ASPECT_COLOR_BIT, other =
        VK_IMAGE_ASPECT_DEPTH_BIT;
    CHECK(osvgpu_vulkan_fixture_render_pass_input_aspects(w.api.device, pass, 1, 1, &color));
    CHECK(!osvgpu_vulkan_fixture_render_pass_input_aspects(w.api.device, pass, 1, 1, &other));
    w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);

    PassDescription2 valid;
    valid.fill();
    // Application allocations: retained object storage, command-scoped scratch;
    // each failure reports host OOM and leaves nothing behind.
    Tracker tracker;
    long point = 0;
    for (;; ++point) {
        CHECK(point < 32);
        VkRenderPass out = reinterpret_cast<VkRenderPass>(~uintptr_t{0});
        tracker.fail_after = point;
        const VkResult result = create(w.api.device, &valid.info, &tracker.callbacks, &out);
        tracker.fail_after = -1;
        if (result == VK_SUCCESS) {
            CHECK(tracker.live > 0);
            w.vk.vkDestroyRenderPass(w.api.device, out, &tracker.callbacks);
            break;
        }
        CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && !out && tracker.live == 0);
    }
    CHECK(point == 3 && tracker.live == 0);
    CHECK(tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_COMMAND] >= 1);
    CHECK(tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] >= 2);

    long cases = 0;
    const auto rejected = [&](int line, const std::function<void(PassDescription2 &)> &edit) {
        PassDescription2 bad;
        bad.fill();
        edit(bad);
        VkRenderPass out = reinterpret_cast<VkRenderPass>(~uintptr_t{0});
        const VkResult result = create(w.api.device, &bad.info, nullptr, &out);
        if (result == VK_SUCCESS || out) {
            std::printf("render pass accepted invalid description at line %d\n", line);
            CHECK(false);
        }
        ++cases;
    };
#define BAD(...) rejected(__LINE__, [](PassDescription2 &d) { __VA_ARGS__; })
    BAD(d.info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO);
    BAD(d.info.pNext = &d.dependencies[0];
        d.dependencies[0].pNext = &d.dependencies[0]);
    BAD(d.dependencies[0].pNext = &d.dependencies[0]);
    BAD(d.info.flags = 1);
    BAD(d.info.subpassCount = 0);
    BAD(d.info.correlatedViewMaskCount = 1);
    BAD(d.attachments[0].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_STENCIL_LAYOUT);
    BAD(d.attachments[0].samples = static_cast<VkSampleCountFlagBits>(3));
    BAD(d.attachments[0].format = VK_FORMAT_UNDEFINED);
    BAD(d.attachments[0].finalLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    BAD(d.attachments[0].finalLayout = VK_IMAGE_LAYOUT_PREINITIALIZED);
    BAD(d.attachments[0].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    BAD(d.attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD); // from UNDEFINED
    BAD(d.attachments[0].loadOp = static_cast<VkAttachmentLoadOp>(77));
    BAD(d.attachments[0].storeOp = static_cast<VkAttachmentStoreOp>(77));
    BAD(d.subpasses[0].sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE);
    BAD(d.subpasses[0].viewMask = 1);
    BAD(d.subpasses[0].pipelineBindPoint = VK_PIPELINE_BIND_POINT_COMPUTE);
    BAD(d.subpasses[0].colorAttachmentCount = 9);
    BAD(d.colors0[0].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2);
    BAD(d.colors0[0].attachment = 3);
    BAD(d.colors0[0].layout = VK_IMAGE_LAYOUT_UNDEFINED);
    BAD(d.colors0[0].layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    BAD(d.colors0[0].layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    BAD(d.input1[0].aspectMask = 0);
    BAD(d.input1[0].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT);
    BAD(d.input1[0].layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    // one attachment, two layouts in a subpass
    BAD(d.input1[0].attachment = 0);
    BAD(d.preserve[0] = VK_ATTACHMENT_UNUSED;
        d.subpasses[0].preserveAttachmentCount = 1;
        d.subpasses[0].pPreserveAttachments = d.preserve);
    BAD(d.preserve[0] = 0; // also used as colour
        d.subpasses[0].preserveAttachmentCount = 1;
        d.subpasses[0].pPreserveAttachments = d.preserve);
    BAD(d.attachments[1].samples = VK_SAMPLE_COUNT_4_BIT; // resolve target
        static VkAttachmentReference2 resolve[2];
        resolve[0] = PassDescription2::reference(1, VK_IMAGE_LAYOUT_GENERAL);
        resolve[1] = PassDescription2::reference(VK_ATTACHMENT_UNUSED,
            VK_IMAGE_LAYOUT_UNDEFINED);
        d.subpasses[0].pResolveAttachments = resolve);
    BAD(d.dependencies[0].sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER_2);
    BAD(d.dependencies[0].viewOffset = 1);
    BAD(d.dependencies[0].dependencyFlags = VK_DEPENDENCY_VIEW_LOCAL_BIT);
    BAD(d.dependencies[0].srcSubpass = 1; d.dependencies[0].dstSubpass = 0);
    BAD(d.dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
        d.dependencies[0].dstSubpass = VK_SUBPASS_EXTERNAL);
#undef BAD
    VkRenderPass none{};
    CHECK(create(w.api.device, nullptr, nullptr, &none) != VK_SUCCESS && !none);
    VkBaseInStructure ignored{static_cast<VkStructureType>(0x7ffffffe)};
    valid.info.pNext = &ignored;
    valid.dependencies[0].pNext = &ignored;
    valid.attachments[0].pNext = &ignored;
    valid.colors0[0].pNext = &ignored;
    valid.subpasses[0].pNext = &ignored;
    CHECK(create(w.api.device, &valid.info, nullptr, &pass) == VK_SUCCESS);
    w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);
    valid.info.pNext = nullptr;
    valid.dependencies[0].pNext = nullptr;
    valid.attachments[0].pNext = nullptr;
    valid.colors0[0].pNext = nullptr;
    valid.subpasses[0].pNext = nullptr;

    // Subpass 1 may preserve attachment 2, written by subpass 0 (which it depends
    // on), when it does not otherwise use it.
    valid.preserve[0] = 2;
    valid.subpasses[1].inputAttachmentCount = 0;
    valid.subpasses[1].preserveAttachmentCount = 1;
    valid.subpasses[1].pPreserveAttachments = valid.preserve;
    CHECK(create(w.api.device, &valid.info, nullptr, &pass) == VK_SUCCESS);
    w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);
    check_none_operations(w, create);
    std::printf("PASS (fixture) %s rejected_descriptions=%ld oom_points=%ld, "
        "VK_ATTACHMENT_LOAD_OP_NONE and STORE_OP_NONE accepted and retained\n", name, cases,
        point);
}

struct PassObjects {
    VkRenderPass pass;
    VkFramebuffer framebuffer;
};

static VkFramebuffer make_framebuffer(World &w, VkRenderPass pass, uint32_t count,
    const VkImageView *views)
{
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = pass;
    info.attachmentCount = count;
    info.pAttachments = views;
    info.width = info.height = image_extent;
    info.layers = 1;
    VkFramebuffer framebuffer{};
    CHECK(w.vk.vkCreateFramebuffer(w.api.device, &info, nullptr, &framebuffer) == VK_SUCCESS);
    return framebuffer;
}

static PassObjects make_pass_objects(World &w, bool version2)
{
    PassObjects result{};
    if (version2) {
        NAMED_PROC(w.api, vkCreateRenderPass2, create, "vkCreateRenderPass2");
        PassDescription2 description;
        description.fill();
        CHECK(create(w.api.device, &description.info, nullptr, &result.pass) == VK_SUCCESS);
    } else {
        PassDescription1 description;
        description.fill();
        CHECK(w.vk.vkCreateRenderPass(w.api.device, &description.info, nullptr,
            &result.pass) == VK_SUCCESS);
    }
    const VkImageView views[3] = {w.color_a.view, w.color_b.view, w.color_input.view};
    result.framebuffer = make_framebuffer(w, result.pass, 3, views);
    return result;
}

// One way of recording a render pass instance.
struct PassCalls {
    const char *label;
    std::function<void(VkCommandBuffer, const VkRenderPassBeginInfo *, VkSubpassContents)> begin;
    std::function<void(VkCommandBuffer, VkSubpassContents)> next;
    std::function<void(VkCommandBuffer)> end;
};

static void test_render_pass_instance(World &w, const PassCalls &calls, bool version2_pass)
{
    const PassObjects objects = make_pass_objects(w, version2_pass);
    VkClearValue clears[3]{};
    clears[0].color.float32[0] = 0.25f;
    clears[2].color.float32[0] = 0.75f;
    VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    info.renderPass = objects.pass;
    info.framebuffer = objects.framebuffer;
    info.renderArea = {{8, 16}, {56, 48}}; // ends at the framebuffer edge
    info.clearValueCount = 3;
    info.pClearValues = clears;

    begin(w, w.primary);
    VkClearValue caller[3];
    std::memcpy(caller, clears, sizeof(caller));
    auto copy = info;
    copy.pClearValues = caller;
    calls.begin(w.primary, &copy, VK_SUBPASS_CONTENTS_INLINE);
    std::memset(caller, 0, sizeof(caller)); // clear values are copied
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    const auto &state = state_of(w.primary);
    const auto &scope = state.scope;
    CHECK(scope.kind == osvgpu_scope_kind::render_pass && scope.subpass == 0 &&
        scope.subpass_count == 2 && scope.contents == VK_SUBPASS_CONTENTS_INLINE);
    CHECK(scope.render_pass == objects.pass && scope.framebuffer == objects.framebuffer);
    CHECK(scope.area.offset.x == 8 && scope.area.offset.y == 16 &&
        scope.area.extent.width == 56 && scope.area.extent.height == 48 && scope.layers == 1);
    CHECK(state.render_work && state.clear_value_count == 3);
    CHECK(scope.color_count == 2 && scope.colors[0].view == w.color_a.view &&
        scope.colors[1].view == w.color_input.view && !scope.colors[0].resolve_view);
    CHECK(scope.colors[0].format == VK_FORMAT_R8_UNORM &&
        scope.colors[0].layout == VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    // First use takes the attachment's load op; it is used again, so it is stored.
    CHECK(scope.colors[0].load_op == VK_ATTACHMENT_LOAD_OP_CLEAR &&
        scope.colors[0].store_op == VK_ATTACHMENT_STORE_OP_STORE);
    CHECK(scope.colors[0].clear.color.float32[0] == 0.25f &&
        scope.colors[1].clear.color.float32[0] == 0.75f);
    // Binds are legal inside an inline subpass.
    const VkDeviceSize zero = 0;
    w.vk.vkCmdBindVertexBuffers(w.primary, 0, 1, &w.vertex_a.handle, &zero);
    calls.next(w.primary, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(scope.subpass == 1 &&
        scope.contents == VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    CHECK(scope.color_count == 2 && scope.colors[0].view == w.color_b.view &&
        scope.colors[0].layout == VK_IMAGE_LAYOUT_GENERAL);
    CHECK(scope.colors[0].load_op == VK_ATTACHMENT_LOAD_OP_DONT_CARE &&
        scope.colors[0].store_op == VK_ATTACHMENT_STORE_OP_STORE);
    // Attachment 0 was used before: keep its contents, then apply its store op.
    CHECK(scope.colors[1].view == w.color_a.view &&
        scope.colors[1].load_op == VK_ATTACHMENT_LOAD_OP_LOAD &&
        scope.colors[1].store_op == VK_ATTACHMENT_STORE_OP_DONT_CARE);
    CHECK(state.vertex_valid == 1);
    calls.end(w.primary);
    CHECK(scope.kind == osvgpu_scope_kind::none && state.render_work);
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    // Transfers are legal again after the instance ended.
    begin(w, w.primary);
    calls.begin(w.primary, &info, VK_SUBPASS_CONTENTS_INLINE);
    calls.next(w.primary, VK_SUBPASS_CONTENTS_INLINE);
    calls.end(w.primary);
    w.vk.vkCmdFillBuffer(w.primary, w.plain.handle, 0, 16, 1);
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);

    const auto begin_inline = [&] {
        calls.begin(w.primary, &info, VK_SUBPASS_CONTENTS_INLINE);
    };
    const auto at_last = [&] {
        begin_inline();
        calls.next(w.primary, VK_SUBPASS_CONTENTS_INLINE);
    };
    const auto begin_with = [&](const VkRenderPassBeginInfo &value) {
        calls.begin(w.primary, &value, VK_SUBPASS_CONTENTS_INLINE);
    };
    REJECT(w, w.primary, begin_inline, begin_inline());
    REJECT(w, w.secondary, nothing,
        calls.begin(w.secondary, &info, VK_SUBPASS_CONTENTS_INLINE));
    REJECT(w, w.primary, nothing,
        calls.begin(w.primary, &info, static_cast<VkSubpassContents>(9)));
    REJECT(w, w.primary, nothing, calls.next(w.primary, VK_SUBPASS_CONTENTS_INLINE));
    REJECT(w, w.primary, at_last, calls.next(w.primary, VK_SUBPASS_CONTENTS_INLINE));
    REJECT(w, w.primary, begin_inline,
        calls.next(w.primary, static_cast<VkSubpassContents>(9)));
    REJECT(w, w.primary, nothing, calls.end(w.primary));
    REJECT(w, w.primary, begin_inline, calls.end(w.primary)); // not the last subpass
    { auto bad = info; bad.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.clearValueCount = 2; // attachment 2 is cleared
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.pClearValues = nullptr;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.renderArea.extent.width = 57;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.renderArea.extent.height = 49;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.renderArea.extent.width = 0;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.renderArea.offset.x = -1;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.renderPass = VK_NULL_HANDLE;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    { auto bad = info; bad.framebuffer = VK_NULL_HANDLE;
      REJECT(w, w.primary, nothing, begin_with(bad)); }
    // A framebuffer of another, incompatible pass.
    {
        VkAttachmentDescription one{};
        one.format = VK_FORMAT_R8_UNORM;
        one.samples = VK_SAMPLE_COUNT_1_BIT;
        // The zero value is LOAD, which needs a defined initialLayout.
        one.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        one.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        pass_info.attachmentCount = 1;
        pass_info.pAttachments = &one;
        pass_info.subpassCount = 1;
        pass_info.pSubpasses = &subpass;
        VkRenderPass single{};
        CHECK(w.vk.vkCreateRenderPass(w.api.device, &pass_info, nullptr, &single) ==
            VK_SUCCESS);
        {   // VUID-VkAttachmentDescription-format-06699: LOAD from UNDEFINED is
            // refused; from a defined layout the same pass is created.
            auto loads = one;
            loads.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            auto loads_info = pass_info;
            loads_info.pAttachments = &loads;
            VkRenderPass other{};
            CHECK(w.vk.vkCreateRenderPass(w.api.device, &loads_info, nullptr, &other) !=
                VK_SUCCESS && !other);
            loads.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            CHECK(w.vk.vkCreateRenderPass(w.api.device, &loads_info, nullptr, &other) ==
                VK_SUCCESS);
            w.vk.vkDestroyRenderPass(w.api.device, other, nullptr);
        }
        VkFramebuffer one_view = make_framebuffer(w, single, 1, &w.color_a.view);
        auto bad = info;
        bad.framebuffer = one_view;
        REJECT(w, w.primary, nothing, begin_with(bad));
        w.vk.vkDestroyFramebuffer(w.api.device, one_view, nullptr);
        w.vk.vkDestroyRenderPass(w.api.device, single, nullptr);
    }
    // Commands that only work outside an instance, or only inline.
    REJECT(w, w.primary, begin_inline,
        w.vk.vkCmdFillBuffer(w.primary, w.plain.handle, 0, 16, 1));
    {
        begin(w, w.secondary);
        finish(w, w.secondary);
        REJECT(w, w.primary, begin_inline,
            w.vk.vkCmdExecuteCommands(w.primary, 1, &w.secondary));
        CHECK(w.vk.vkResetCommandBuffer(w.secondary, 0) == VK_SUCCESS);
    }
    const auto secondary_contents = [&] {
        calls.begin(w.primary, &info, VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
    };
    REJECT(w, w.primary, secondary_contents,
        w.vk.vkCmdBindVertexBuffers(w.primary, 0, 1, &w.vertex_a.handle, &zero));
    REJECT(w, w.primary, secondary_contents,
        w.vk.vkCmdBindIndexBuffer(w.primary, w.index.handle, 0, VK_INDEX_TYPE_UINT16));
    // vkEndCommandBuffer refuses an open instance.
    begin(w, w.primary);
    begin_inline();
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(w.vk.vkEndCommandBuffer(w.primary) != VK_SUCCESS);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    // Allocation failures: the state, then the clear value copy.
    for (long point = 0; point < 2; ++point) {
        begin(w, w.primary);
        const long live = w.pool_tracker.live;
        w.pool_tracker.fail_after = point;
        begin_inline();
        w.pool_tracker.fail_after = -1;
        CHECK(!osvgpu_vulkan_fixture_draw_state(w.primary) ||
            state_of(w.primary).scope.kind == osvgpu_scope_kind::none);
        CHECK(w.vk.vkEndCommandBuffer(w.primary) == VK_ERROR_OUT_OF_HOST_MEMORY);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        CHECK(w.pool_tracker.live == live);
    }
    w.vk.vkDestroyFramebuffer(w.api.device, objects.framebuffer, nullptr);
    w.vk.vkDestroyRenderPass(w.api.device, objects.pass, nullptr);
    std::printf("PASS (fixture) %s\n", calls.label);
}

#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
static void test_input_attachment_aspects(World &w)
{
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_D24_UNORM_S8_UINT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
    const VkAttachmentReference input{0, attachment.finalLayout};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.inputAttachmentCount = 1;
    subpass.pInputAttachments = &input;
    VkInputAttachmentAspectReference aspect{0, 0, VK_IMAGE_ASPECT_STENCIL_BIT};
    VkRenderPassInputAttachmentAspectCreateInfo aspects{
        VK_STRUCTURE_TYPE_RENDER_PASS_INPUT_ATTACHMENT_ASPECT_CREATE_INFO, nullptr, 1, &aspect};
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.pNext = &aspects;
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    VkRenderPass pass{};
    CHECK(w.vk.vkCreateRenderPass(w.api.device, &info, nullptr, &pass) == VK_SUCCESS);
    const VkImageAspectFlags expected = aspect.aspectMask;
    aspect.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    CHECK(osvgpu_vulkan_fixture_render_pass_input_aspects(w.api.device, pass, 0, 1, &expected));
    w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);
    const auto reject = [&] {
        pass = VK_NULL_HANDLE;
        CHECK(w.vk.vkCreateRenderPass(w.api.device, &info, nullptr, &pass) ==
            VK_ERROR_VALIDATION_FAILED);
        CHECK(!pass);
    };
    reject();
    aspect.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
    aspect.inputAttachmentIndex = 1;
    reject();
    aspect.inputAttachmentIndex = 0;
    aspect.subpass = 1;
    reject();
    std::printf("PASS maintenance2 input aspect storage and validation\n");
}
#endif

#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
// View masks need a device that enabled the multiview feature
// (VUID-VkRenderPassMultiviewCreateInfo-multiview-06555), and view 2 needs
// maxMultiviewViewCount >= 3. The test uses its own device for that, and skips
// when the device does not offer the feature: the recording fixture's
// negotiated profile does not include multiview, so in that build it skips.
static void test_view_local_dependencies(World &w)
{
    INSTANCE_PROC(w.api, vkGetPhysicalDeviceProperties2KHR);
    VkPhysicalDeviceMultiviewProperties limits{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
    vkGetPhysicalDeviceProperties2KHR(w.api.physical, &properties);
    VkPhysicalDeviceMultiviewFeatures feature{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    feature.multiview = VK_TRUE;
    static const char *const extensions[] = {"VK_KHR_multiview"};
    VkResult created = VK_ERROR_UNKNOWN;
    const VkDevice device = limits.maxMultiviewViewCount >= 3 ?
        make_device(w.api, &feature, 1, extensions, &created) : VK_NULL_HANDLE;
    if (!device) {
        std::printf("SKIP view-local dependencies: multiview feature not available "
            "(maxMultiviewViewCount=%u, vkCreateDevice=%d)\n", limits.maxMultiviewViewCount, created);
        return;
    }
    const auto create_pass = reinterpret_cast<PFN_vkCreateRenderPass>(
        w.api.gdpa(device, "vkCreateRenderPass"));
    const auto destroy_pass = reinterpret_cast<PFN_vkDestroyRenderPass>(
        w.api.gdpa(device, "vkDestroyRenderPass"));
    const auto destroy_device = reinterpret_cast<PFN_vkDestroyDevice>(
        w.api.gdpa(device, "vkDestroyDevice"));
    CHECK(create_pass && destroy_pass && destroy_device);
    uint32_t masks[] = {1u << 2, 1u << 0};
    int32_t offset = 2;
    uint32_t correlation[] = {1u << 0, 1u << 2};
    VkRenderPassMultiviewCreateInfo multiview{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
    multiview.subpassCount = 2;
    multiview.pViewMasks = masks;
    multiview.dependencyCount = 1;
    multiview.pViewOffsets = &offset;
    multiview.correlationMaskCount = 2;
    multiview.pCorrelationMasks = correlation;
    VkSubpassDescription subpasses[2]{};
    for (auto &subpass : subpasses) subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    VkSubpassDependency dependency{0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_DEPENDENCY_VIEW_LOCAL_BIT | VK_DEPENDENCY_BY_REGION_BIT};
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.pNext = &multiview;
    info.subpassCount = 2;
    info.pSubpasses = subpasses;
    info.dependencyCount = 1;
    info.pDependencies = &dependency;
    const auto check = [&](VkResult expected) {
        VkRenderPass pass{};
        CHECK(create_pass(device, &info, nullptr, &pass) == expected);
        if (pass) destroy_pass(device, pass, nullptr);
    };
    check(VK_SUCCESS);
    offset = -2;
    std::swap(masks[0], masks[1]);
    check(VK_SUCCESS);
    dependency.dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
    check(VK_ERROR_VALIDATION_FAILED);
    dependency.dependencyFlags |= VK_DEPENDENCY_VIEW_LOCAL_BIT;
    dependency.dstSubpass = 0;
    check(VK_ERROR_VALIDATION_FAILED);
    dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
    check(VK_ERROR_VALIDATION_FAILED);
    dependency.dstSubpass = 1;
    multiview.dependencyCount = 2;
    check(VK_ERROR_VALIDATION_FAILED);
    multiview.dependencyCount = 1;
    correlation[1] = correlation[0];
    check(VK_ERROR_VALIDATION_FAILED);
    destroy_device(device, nullptr);
    std::printf("PASS view-local dependencies (maxMultiviewViewCount=%u)\n",
        limits.maxMultiviewViewCount);
}
#endif

static void test_render_pass_instances(World &w)
{
    test_render_pass_instance(w, {"vkCmdBeginRenderPass vkCmdNextSubpass vkCmdEndRenderPass",
        [&](VkCommandBuffer b, const VkRenderPassBeginInfo *i, VkSubpassContents c) {
            w.vk.vkCmdBeginRenderPass(b, i, c);
        },
        [&](VkCommandBuffer b, VkSubpassContents c) { w.vk.vkCmdNextSubpass(b, c); },
        [&](VkCommandBuffer b) { w.vk.vkCmdEndRenderPass(b); }}, false);
    struct Variant { const char *label, *begin, *next, *end; };
    const Variant variants[] = {
        {"vkCmdBeginRenderPass2 vkCmdNextSubpass2 vkCmdEndRenderPass2",
            "vkCmdBeginRenderPass2", "vkCmdNextSubpass2", "vkCmdEndRenderPass2"},
        {"vkCmdBeginRenderPass2KHR vkCmdNextSubpass2KHR vkCmdEndRenderPass2KHR",
            "vkCmdBeginRenderPass2KHR", "vkCmdNextSubpass2KHR", "vkCmdEndRenderPass2KHR"},
    };
    for (const auto &variant : variants) {
        NAMED_PROC(w.api, vkCmdBeginRenderPass2, begin2, variant.begin);
        NAMED_PROC(w.api, vkCmdNextSubpass2, next2, variant.next);
        NAMED_PROC(w.api, vkCmdEndRenderPass2, end2, variant.end);
        const VkSubpassEndInfo end_info{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
        test_render_pass_instance(w, {variant.label,
            [&](VkCommandBuffer b, const VkRenderPassBeginInfo *i, VkSubpassContents c) {
                const VkSubpassBeginInfo s{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO, nullptr, c};
                begin2(b, i, &s);
            },
            [&](VkCommandBuffer b, VkSubpassContents c) {
                const VkSubpassBeginInfo s{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO, nullptr, c};
                next2(b, &s, &end_info);
            },
            [&](VkCommandBuffer b) { end2(b, &end_info); }}, true);
        // The subpass structures themselves are checked.
        const PassObjects objects = make_pass_objects(w, true);
        VkClearValue clears[3]{};
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
            objects.pass, objects.framebuffer, {{0, 0}, {64, 64}}, 3, clears};
        const VkSubpassBeginInfo good{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO, nullptr,
            VK_SUBPASS_CONTENTS_INLINE};
        const VkSubpassBeginInfo wrong_begin{VK_STRUCTURE_TYPE_SUBPASS_END_INFO, nullptr,
            VK_SUBPASS_CONTENTS_INLINE};
        const VkSubpassEndInfo wrong_end{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO};
        const auto start = [&] { begin2(w.primary, &info, &good); };
        const auto last = [&] { start(); next2(w.primary, &good, &end_info); };
        REJECT(w, w.primary, nothing, begin2(w.primary, &info, nullptr));
        REJECT(w, w.primary, nothing, begin2(w.primary, &info, &wrong_begin));
        REJECT(w, w.primary, start, next2(w.primary, &wrong_begin, &end_info));
        REJECT(w, w.primary, start, next2(w.primary, &good, &wrong_end));
        REJECT(w, w.primary, start, next2(w.primary, &good, nullptr));
        REJECT(w, w.primary, last, end2(w.primary, &wrong_end));
        REJECT(w, w.primary, last, end2(w.primary, nullptr));
        w.vk.vkDestroyFramebuffer(w.api.device, objects.framebuffer, nullptr);
        w.vk.vkDestroyRenderPass(w.api.device, objects.pass, nullptr);
    }
}

static void test_dynamic_rendering(World &w, const char *begin_name, const char *end_name)
{
    NAMED_PROC(w.api, vkCmdBeginRendering, begin_rendering, begin_name);
    NAMED_PROC(w.api, vkCmdEndRendering, end_rendering, end_name);
    VkRenderingAttachmentInfo colors[3]{};
    for (auto &item : colors) item.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colors[0].imageView = w.color_a.view;
    colors[0].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colors[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colors[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colors[0].clearValue.color.float32[0] = 0.5f;
    // colors[1] has a null view: its other members are ignored.
    colors[1].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    colors[2].imageView = w.color_b.view;
    colors[2].imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    colors[2].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    colors[2].storeOp = VK_ATTACHMENT_STORE_OP_NONE;
    VkRenderingAttachmentInfo no_depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{4, 0}, {60, 64}};
    info.layerCount = 1;
    info.colorAttachmentCount = 3;
    info.pColorAttachments = colors;
    info.pDepthAttachment = &no_depth;
    info.pStencilAttachment = &no_depth;

    for (VkCommandBuffer buffer : {w.primary, w.secondary}) {
        begin(w, buffer);
        VkRenderingAttachmentInfo caller[3];
        std::memcpy(caller, colors, sizeof(caller));
        auto copy = info;
        copy.pColorAttachments = caller;
        begin_rendering(buffer, &copy);
        std::memset(caller, 0, sizeof(caller));
        CHECK(!osvgpu_vulkan_fixture_recording_rejected(buffer));
        const auto &state = state_of(buffer);
        const auto &scope = state.scope;
        CHECK(scope.kind == osvgpu_scope_kind::dynamic && scope.layers == 1 &&
            scope.color_count == 3 && scope.flags == 0 && state.render_work);
        CHECK(scope.area.offset.x == 4 && scope.area.extent.width == 60);
        CHECK(scope.colors[0].view == w.color_a.view &&
            scope.colors[0].format == VK_FORMAT_R8_UNORM &&
            scope.colors[0].load_op == VK_ATTACHMENT_LOAD_OP_CLEAR &&
            scope.colors[0].store_op == VK_ATTACHMENT_STORE_OP_STORE &&
            scope.colors[0].clear.color.float32[0] == 0.5f);
        CHECK(!scope.colors[1].view);
        CHECK(scope.colors[2].view == w.color_b.view &&
            scope.colors[2].layout == VK_IMAGE_LAYOUT_GENERAL &&
            scope.colors[2].load_op == VK_ATTACHMENT_LOAD_OP_LOAD &&
            scope.colors[2].store_op == VK_ATTACHMENT_STORE_OP_NONE);
        end_rendering(buffer);
        CHECK(scope.kind == osvgpu_scope_kind::none && !state.suspended);
        finish(w, buffer);
        CHECK(w.vk.vkResetCommandBuffer(buffer, 0) == VK_SUCCESS);
    }

    {   // NONE loads and stores are legal on this 1.4 device and retained.
        VkRenderingAttachmentInfo none[3];
        std::memcpy(none, colors, sizeof(none));
        none[0].loadOp = VK_ATTACHMENT_LOAD_OP_NONE;
        none[0].storeOp = VK_ATTACHMENT_STORE_OP_NONE;
        none[2].loadOp = VK_ATTACHMENT_LOAD_OP_NONE;
        auto copy = info;
        copy.pColorAttachments = none;
        begin(w, w.primary);
        begin_rendering(w.primary, &copy);
        CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
        const auto &scope = state_of(w.primary).scope;
        CHECK(scope.colors[0].load_op == VK_ATTACHMENT_LOAD_OP_NONE &&
            scope.colors[0].store_op == VK_ATTACHMENT_STORE_OP_NONE &&
            scope.colors[2].load_op == VK_ATTACHMENT_LOAD_OP_NONE &&
            scope.colors[2].store_op == VK_ATTACHMENT_STORE_OP_NONE);
        end_rendering(w.primary);
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    }

    const auto start = [&] { begin_rendering(w.primary, &info); };
    auto suspending = info;
    suspending.flags = VK_RENDERING_SUSPENDING_BIT;
    auto resuming = info;
    resuming.flags = VK_RENDERING_RESUMING_BIT;
    // Suspend, resume, end; then ordinary commands are accepted again.
    begin(w, w.primary);
    begin_rendering(w.primary, &suspending);
    end_rendering(w.primary);
    CHECK(state_of(w.primary).suspended);
    begin_rendering(w.primary, &resuming);
    CHECK(!state_of(w.primary).suspended &&
        state_of(w.primary).scope.flags == VK_RENDERING_RESUMING_BIT);
    end_rendering(w.primary);
    CHECK(!state_of(w.primary).suspended);
    w.vk.vkCmdFillBuffer(w.primary, w.plain.handle, 0, 16, 1);
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    const auto suspend = [&] {
        begin_rendering(w.primary, &suspending);
        end_rendering(w.primary);
    };
    // VUID-VkSubmitInfo-pCommandBuffers-06014: nothing resumes this instance,
    // so the buffer must not be submitted. It is also the control for the
    // refusal of every buffer that holds render work.
    begin(w, w.primary);
    suspend();
    finish(w, w.primary);
    CHECK(submit(w, w.primary) != VK_SUCCESS);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    REJECT(w, w.primary, suspend, start());
    REJECT(w, w.primary, suspend,
        w.vk.vkCmdFillBuffer(w.primary, w.plain.handle, 0, 16, 1));

    const auto with = [&](const VkRenderingInfo &value) {
        begin_rendering(w.primary, &value);
    };
    REJECT(w, w.primary, start, start());
    REJECT(w, w.primary, nothing, end_rendering(w.primary));
    REJECT(w, w.primary, start, w.vk.vkCmdEndRenderPass(w.primary));
    REJECT(w, w.primary, start, w.vk.vkCmdNextSubpass(w.primary, VK_SUBPASS_CONTENTS_INLINE));
    REJECT(w, w.primary, start,
        w.vk.vkCmdFillBuffer(w.primary, w.plain.handle, 0, 16, 1));
    const VkDeviceSize zero = 0;
    auto contents = info;
    contents.flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
    REJECT(w, w.primary, [&] { with(contents); },
        w.vk.vkCmdBindVertexBuffers(w.primary, 0, 1, &w.vertex_a.handle, &zero));
    REJECT(w, w.secondary, nothing, begin_rendering(w.secondary, &contents));
    REJECT(w, w.primary, nothing, begin_rendering(w.primary, nullptr));
#define BAD_INFO(...) do { auto bad = info; __VA_ARGS__; \
        REJECT(w, w.primary, nothing, with(bad)); } while (0)
    BAD_INFO(bad.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO);
    BAD_INFO(bad.flags = 0x100);
    BAD_INFO(bad.viewMask = 1);
    BAD_INFO(bad.layerCount = 0);
    BAD_INFO(bad.layerCount = 2); // the views have one layer
    BAD_INFO(bad.colorAttachmentCount = 9);
    BAD_INFO(bad.pColorAttachments = nullptr);
    BAD_INFO(bad.renderArea.extent.width = 0);
    BAD_INFO(bad.renderArea.extent.height = 0);
    BAD_INFO(bad.renderArea.offset.y = -1);
    BAD_INFO(bad.renderArea.extent.width = 61); // past the view
    BAD_INFO(bad.renderArea.extent.height = 65);
#undef BAD_INFO
#define BAD_COLOR(...) do { VkRenderingAttachmentInfo local[3]; \
        std::memcpy(local, colors, sizeof(local)); __VA_ARGS__; \
        auto bad = info; bad.pColorAttachments = local; \
        REJECT(w, w.primary, nothing, with(bad)); } while (0)
    BAD_COLOR(local[1].sType = VK_STRUCTURE_TYPE_RENDERING_INFO);
    BAD_COLOR(local[0].imageView = w.no_color.view);
    BAD_COLOR(local[0].imageLayout = VK_IMAGE_LAYOUT_UNDEFINED);
    BAD_COLOR(local[0].imageLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    BAD_COLOR(local[0].imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
    BAD_COLOR(local[0].resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT);
    BAD_COLOR(local[0].loadOp = static_cast<VkAttachmentLoadOp>(55));
    BAD_COLOR(local[0].storeOp = static_cast<VkAttachmentStoreOp>(55));
#undef BAD_COLOR
    {
        auto depth = no_depth; // a colour view is not a depth attachment
        depth.imageView = w.color_a.view;
        depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        auto bad = info;
        bad.pDepthAttachment = &depth;
        REJECT(w, w.primary, nothing, with(bad));
        bad = info;
        bad.pStencilAttachment = &depth;
        REJECT(w, w.primary, nothing, with(bad));
    }
    begin(w, w.primary); // an open instance cannot be ended with the buffer
    start();
    CHECK(w.vk.vkEndCommandBuffer(w.primary) != VK_SUCCESS);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    std::printf("PASS (fixture) %s %s (NONE load and store accepted and retained)\n",
        begin_name, end_name);
}

struct Descriptors {
    VkDescriptorSetLayout set_layout, push_layout;
    VkPipelineLayout layout;       // set 0: dynamic, set 1: push
    VkDescriptorPool pool;
    VkDescriptorSet sets[2];       // [1] has a WHOLE_SIZE dynamic range
};

// Binding 3 is declared before binding 1: dynamic offsets follow binding order.
static const VkDescriptorSetLayoutBinding dynamic_bindings[] = {
    {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_ALL, nullptr},
    {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2, VK_SHADER_STAGE_ALL, nullptr},
};
static const VkDescriptorSetLayoutBinding push_bindings[] = {
    {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2, VK_SHADER_STAGE_ALL, nullptr},
    {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr},
};
static const VkPushConstantRange push_ranges[] = {
    {VK_SHADER_STAGE_VERTEX_BIT, 0, 64},
    {VK_SHADER_STAGE_FRAGMENT_BIT, 32, 64},
    {VK_SHADER_STAGE_COMPUTE_BIT, 96, 32},
};

static Descriptors make_descriptors(World &w)
{
    Descriptors d{};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 2;
    set_info.pBindings = dynamic_bindings;
    CHECK(w.vk.vkCreateDescriptorSetLayout(w.api.device, &set_info, nullptr,
        &d.set_layout) == VK_SUCCESS);
    set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    set_info.pBindings = push_bindings;
    CHECK(w.vk.vkCreateDescriptorSetLayout(w.api.device, &set_info, nullptr,
        &d.push_layout) == VK_SUCCESS);
    const VkDescriptorSetLayout layouts[2] = {d.set_layout, d.push_layout};
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 2;
    layout_info.pSetLayouts = layouts;
    layout_info.pushConstantRangeCount = 3;
    layout_info.pPushConstantRanges = push_ranges;
    CHECK(w.vk.vkCreatePipelineLayout(w.api.device, &layout_info, nullptr, &d.layout) ==
        VK_SUCCESS);
    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 4},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 2}};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 2;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    CHECK(w.vk.vkCreateDescriptorPool(w.api.device, &pool_info, nullptr, &d.pool) ==
        VK_SUCCESS);
    const VkDescriptorSetLayout twice[2] = {d.set_layout, d.set_layout};
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = d.pool;
    allocate.descriptorSetCount = 2;
    allocate.pSetLayouts = twice;
    CHECK(w.vk.vkAllocateDescriptorSets(w.api.device, &allocate, d.sets) == VK_SUCCESS);
    for (uint32_t s = 0; s < 2; ++s) {
        // Slack after offset+range: binding 1[0] 512, 1[1] 256, 3[0] 128.
        const VkDescriptorBufferInfo uniform[2] = {
            {w.uniform.handle, 256, 256}, {w.uniform.handle, 512, 256}};
        const VkDescriptorBufferInfo storage = {w.uniform.handle, 128,
            s ? VK_WHOLE_SIZE : buffer_bytes - 256};
        VkWriteDescriptorSet writes[2]{};
        writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, d.sets[s], 1, 0, 2,
            VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, nullptr, uniform, nullptr};
        writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, d.sets[s], 3, 0, 1,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, nullptr, &storage, nullptr};
        w.vk.vkUpdateDescriptorSets(w.api.device, 2, writes, 0, nullptr);
    }
    return d;
}

static void test_bind_descriptor_sets(World &w, const Descriptors &d)
{
    // Order: binding 1 element 0, element 1, then binding 3; each at its limit.
    const uint32_t limits[3] = {512, 256, 128};
    const auto bind = [&](VkCommandBuffer buffer, const uint32_t *offsets,
        uint32_t offset_count = 3, uint32_t set = 0, uint32_t first = 0,
        VkPipelineBindPoint point = VK_PIPELINE_BIND_POINT_GRAPHICS) {
        w.vk.vkCmdBindDescriptorSets(buffer, point, d.layout, first, 1, &d.sets[set],
            offset_count, offsets);
    };
    begin(w, w.primary);
    uint32_t caller[3] = {512, 256, 128};
    bind(w.primary, caller);
    caller[0] = 0;
    CHECK(osvgpu_vulkan_fixture_descriptor_binding_state(w.primary, 1, d.layout,
        VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1, &d.sets[0], 3, limits,
        VK_PIPELINE_BIND_POINT_MAX_ENUM));
    CHECK(!osvgpu_vulkan_fixture_descriptor_binding_state(w.primary, 1, d.layout,
        VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1, &d.sets[1], 3, limits,
        VK_PIPELINE_BIND_POINT_MAX_ENUM));
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    const uint32_t whole_ok[3] = {0, 0, 0}, whole_bad[3] = {0, 0, 4};
    begin(w, w.primary);
    bind(w.primary, whole_ok, 3, 1, 0, VK_PIPELINE_BIND_POINT_COMPUTE);
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    for (uint32_t i = 0; i < 3; ++i) {
        uint32_t over[3] = {limits[0], limits[1], limits[2]};
        over[i] += 4; // one alignment step past the end of the buffer
        REJECT(w, w.primary, nothing, bind(w.primary, over));
    }
    REJECT(w, w.primary, nothing, bind(w.primary, whole_bad, 3, 1));
    const uint32_t unaligned[3] = {2, 0, 0};
    REJECT(w, w.primary, nothing, bind(w.primary, unaligned));
    REJECT(w, w.primary, nothing, bind(w.primary, limits, 2));
    REJECT(w, w.primary, nothing, bind(w.primary, limits, 3, 0, 1)); // push set slot
    REJECT(w, w.primary, nothing, bind(w.primary, limits, 3, 0, 2)); // past the layout
    REJECT(w, w.primary, nothing,
        bind(w.primary, limits, 3, 0, 0, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR));
    REJECT(w, w.primary, nothing, w.vk.vkCmdBindDescriptorSets(w.primary,
        VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, 0, d.sets, 0, nullptr));
    std::puts("PASS (fixture) vkCmdBindDescriptorSets");

    for (const char *name : {"vkCmdBindDescriptorSets2", "vkCmdBindDescriptorSets2KHR"}) {
        NAMED_PROC(w.api, vkCmdBindDescriptorSets2, bind2, name);
        VkBindDescriptorSetsInfo info{VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO, nullptr,
            VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT, d.layout, 0, 1,
            &d.sets[0], 3, limits};
        begin(w, w.primary);
        bind2(w.primary, &info);
        CHECK(osvgpu_vulkan_fixture_descriptor_binding_state(w.primary, 2, d.layout,
            VK_PIPELINE_BIND_POINT_GRAPHICS, 0, 1, &d.sets[0], 3, limits,
            VK_PIPELINE_BIND_POINT_COMPUTE));
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        info.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
        begin(w, w.primary);
        bind2(w.primary, &info);
        CHECK(osvgpu_vulkan_fixture_descriptor_binding_state(w.primary, 1, d.layout,
            VK_PIPELINE_BIND_POINT_COMPUTE, 0, 1, &d.sets[0], 3, limits,
            VK_PIPELINE_BIND_POINT_MAX_ENUM));
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        { auto bad = info; bad.sType = VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO;
          REJECT(w, w.primary, nothing, bind2(w.primary, &bad)); }
        { auto bad = info; bad.stageFlags = 0;
          REJECT(w, w.primary, nothing, bind2(w.primary, &bad)); }
        { auto bad = info; bad.dynamicOffsetCount = 2;
          REJECT(w, w.primary, nothing, bind2(w.primary, &bad)); }
        { auto bad = info; bad.firstSet = 2;
          REJECT(w, w.primary, nothing, bind2(w.primary, &bad)); }
        REJECT(w, w.primary, nothing, bind2(w.primary, nullptr));
        std::printf("PASS (fixture) %s\n", name);
    }
}

static void expect_constants(VkCommandBuffer buffer, VkShaderStageFlagBits stage,
    uint32_t offset, uint32_t size, const uint8_t *expected)
{
    uint8_t actual[128]{};
    CHECK(osvgpu_vulkan_fixture_push_constant_state(buffer, stage, offset, size, actual));
    CHECK(!std::memcmp(actual, expected, size));
}

static void test_push_constants(World &w, const Descriptors &d)
{
    uint8_t data[128];
    for (uint32_t i = 0; i < 128; ++i) data[i] = static_cast<uint8_t>(i + 1);
    const VkShaderStageFlags both =
        VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    struct Variant { const char *label; const char *name2; };
    const Variant variants[] = {{"vkCmdPushConstants", nullptr},
        {"vkCmdPushConstants2", "vkCmdPushConstants2"},
        {"vkCmdPushConstants2KHR", "vkCmdPushConstants2KHR"}};
    for (const auto &variant : variants) {
        PFN_vkCmdPushConstants2 push2 = nullptr;
        if (variant.name2) {
            push2 = reinterpret_cast<PFN_vkCmdPushConstants2>(
                w.api.gdpa(w.api.device, variant.name2));
            CHECK(push2);
        }
        const auto push = [&](VkShaderStageFlags stages, uint32_t offset, uint32_t size,
            const void *values) {
            if (!push2) {
                w.vk.vkCmdPushConstants(w.primary, d.layout, stages, offset, size, values);
                return;
            }
            const VkPushConstantsInfo info{VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO, nullptr,
                d.layout, stages, offset, size, values};
            push2(w.primary, &info);
        };
        begin(w, w.primary);
        uint8_t caller[128];
        std::memcpy(caller, data, sizeof(caller));
        push(VK_SHADER_STAGE_VERTEX_BIT, 0, 32, caller);
        push(both, 32, 32, caller + 32);
        push(VK_SHADER_STAGE_FRAGMENT_BIT, 64, 32, caller + 64);
        push(VK_SHADER_STAGE_COMPUTE_BIT, 96, 32, caller + 96);
        std::memset(caller, 0, sizeof(caller)); // values are copied
        const uint8_t update[4] = {0xaa, 0xbb, 0xcc, 0xdd};
        push(both, 40, 4, update); // a later push wins
        CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 5);
        finish(w, w.primary);
        CHECK(osvgpu_vulkan_fixture_execute_push_constants(w.primary));
        uint8_t expected[128];
        std::memcpy(expected, data, sizeof(expected));
        std::memcpy(expected + 40, update, 4);
        expect_constants(w.primary, VK_SHADER_STAGE_VERTEX_BIT, 0, 64, expected);
        expect_constants(w.primary, VK_SHADER_STAGE_FRAGMENT_BIT, 32, 64, expected + 32);
        expect_constants(w.primary, VK_SHADER_STAGE_COMPUTE_BIT, 96, 32, expected + 96);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_VERTEX_BIT, 2, 4, data));
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_VERTEX_BIT, 0, 2, data));
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_VERTEX_BIT, 0, 0, data));
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_COMPUTE_BIT, 124, 8, data));
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_COMPUTE_BIT, 128, 4, data));
        // missing a stage of an overlapping range; naming one without a range
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_VERTEX_BIT, 32, 4, data));
        REJECT(w, w.primary, nothing, push(both, 0, 4, data));
        REJECT(w, w.primary, nothing, push(both, 60, 8, data));
        REJECT(w, w.primary, nothing, push(0, 0, 4, data));
        REJECT(w, w.primary, nothing, push(VK_SHADER_STAGE_VERTEX_BIT, 0, 4, nullptr));
        // Recording storage: object scope; failures surface as host OOM.
        for (int point = 0; point < 2; ++point) {
            begin(w, w.primary);
            const long live = w.pool_tracker.live;
            w.pool_tracker.fail_after = point;
            push(VK_SHADER_STAGE_VERTEX_BIT, 0, 16, data);
            w.pool_tracker.fail_after = -1;
            CHECK(w.vk.vkEndCommandBuffer(w.primary) == VK_ERROR_OUT_OF_HOST_MEMORY);
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
            CHECK(w.pool_tracker.live == live);
        }
        begin(w, w.primary);
        const long command = w.pool_tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_COMMAND];
        const long objects = w.pool_tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT];
        push(VK_SHADER_STAGE_VERTEX_BIT, 0, 16, data);
        CHECK(w.pool_tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_OBJECT] == objects + 2);
        CHECK(w.pool_tracker.by_scope[VK_SYSTEM_ALLOCATION_SCOPE_COMMAND] == command);
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        if (push2) {
            VkPushConstantsInfo wrong{VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO, nullptr,
                d.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, data};
            REJECT(w, w.primary, nothing, push2(w.primary, &wrong));
            REJECT(w, w.primary, nothing, push2(w.primary, nullptr));
        }
        std::printf("PASS (fixture) %s\n", variant.label);
    }
}

// Application data a push descriptor template reads: two uniform descriptors at
// a stride, then one storage descriptor.
struct TemplateData {
    uint64_t header;
    struct { VkDescriptorBufferInfo info; uint64_t gap; } uniform[2];
    VkDescriptorBufferInfo storage;
};

static TemplateData make_template_data(const World &w, VkDeviceSize base)
{
    TemplateData data{};
    data.header = 0x1234;
    data.uniform[0].info = {w.uniform.handle, base, 64};
    data.uniform[1].info = {w.uniform.handle, base + 64, 32};
    data.storage = {w.uniform.handle, base + 128, 16};
    return data;
}

static const VkDescriptorUpdateTemplateEntry template_entries[] = {
    {0, 0, 2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, offsetof(TemplateData, uniform),
        sizeof(TemplateData::uniform[0])},
    {4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, offsetof(TemplateData, storage), 0},
};

static VkDescriptorUpdateTemplate make_push_template(World &w, const Descriptors &d,
    VkPipelineBindPoint bind_point)
{
    DEVICE_PROC(w.api, vkCreateDescriptorUpdateTemplate);
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = 2;
    info.pDescriptorUpdateEntries = template_entries;
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS;
    info.pipelineBindPoint = bind_point;
    info.pipelineLayout = d.layout;
    info.set = 1;
    VkDescriptorUpdateTemplate result{};
    CHECK(vkCreateDescriptorUpdateTemplate(w.api.device, &info, nullptr, &result) ==
        VK_SUCCESS);
    return result;
}

static void test_push_descriptors(World &w, const Descriptors &d)
{
    const VkDescriptorBufferInfo uniform[2] = {
        {w.uniform.handle, 0, 64}, {w.uniform.handle, 64, VK_WHOLE_SIZE}};
    const VkDescriptorBufferInfo storage{w.uniform.handle, 256, 128};
    VkWriteDescriptorSet writes[2]{};
    writes[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 2,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, uniform, nullptr};
    writes[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 4, 0, 1,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &storage, nullptr};

    for (const char *name : {"vkCmdPushDescriptorSet", "vkCmdPushDescriptorSetKHR"}) {
        NAMED_PROC(w.api, vkCmdPushDescriptorSet, push, name);
        for (VkPipelineBindPoint point :
                {VK_PIPELINE_BIND_POINT_GRAPHICS, VK_PIPELINE_BIND_POINT_COMPUTE}) {
            begin(w, w.primary);
            VkDescriptorBufferInfo caller_info[2] = {uniform[0], uniform[1]};
            VkWriteDescriptorSet caller[2] = {writes[0], writes[1]};
            caller[0].pBufferInfo = caller_info;
            push(w.primary, point, d.layout, 1, 2, caller);
            std::memset(caller_info, 0, sizeof(caller_info));
            std::memset(caller, 0, sizeof(caller));
            CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, d.layout, point,
                1, writes, 2));
            CHECK(osvgpu_vulkan_fixture_push_descriptor_stage_state(w.primary, 1,
                point == VK_PIPELINE_BIND_POINT_COMPUTE ? VK_SHADER_STAGE_COMPUTE_BIT
                    : VK_SHADER_STAGE_ALL_GRAPHICS));
            finish(w, w.primary);
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        }
        const auto graphics = VK_PIPELINE_BIND_POINT_GRAPHICS;
        REJECT(w, w.primary, nothing, push(w.primary, graphics, d.layout, 0, 2, writes));
        REJECT(w, w.primary, nothing, push(w.primary, graphics, d.layout, 2, 2, writes));
        REJECT(w, w.primary, nothing, push(w.primary, graphics, d.layout, 1, 0, writes));
        REJECT(w, w.primary, nothing, push(w.primary, graphics, d.layout, 1, 1, nullptr));
        REJECT(w, w.primary, nothing,
            push(w.primary, VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR, d.layout, 1, 2, writes));
        { auto bad = writes[0]; bad.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          REJECT(w, w.primary, nothing, push(w.primary, graphics, d.layout, 1, 1, &bad)); }
        { auto bad = writes[1]; bad.dstArrayElement = 1;
          REJECT(w, w.primary, nothing, push(w.primary, graphics, d.layout, 1, 1, &bad)); }
        std::printf("PASS (fixture) %s\n", name);
    }

    for (const char *name : {"vkCmdPushDescriptorSet2", "vkCmdPushDescriptorSet2KHR"}) {
        NAMED_PROC(w.api, vkCmdPushDescriptorSet2, push2, name);
        VkPushDescriptorSetInfo info{VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO, nullptr,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT, d.layout, 1, 2, writes};
        begin(w, w.primary);
        push2(w.primary, &info);
        CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 2);
        CHECK(osvgpu_vulkan_fixture_push_descriptor_stage_state(w.primary, 2,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT));
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        info.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        begin(w, w.primary);
        push2(w.primary, &info);
        CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, d.layout,
            VK_PIPELINE_BIND_POINT_GRAPHICS, 1, writes, 2));
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        { auto bad = info; bad.sType = VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO;
          REJECT(w, w.primary, nothing, push2(w.primary, &bad)); }
        { auto bad = info; bad.stageFlags = 0;
          REJECT(w, w.primary, nothing, push2(w.primary, &bad)); }
        { auto bad = info; bad.set = 0;
          REJECT(w, w.primary, nothing, push2(w.primary, &bad)); }
        { auto bad = info; bad.descriptorWriteCount = 0;
          REJECT(w, w.primary, nothing, push2(w.primary, &bad)); }
        REJECT(w, w.primary, nothing, push2(w.primary, nullptr));
        std::printf("PASS (fixture) %s\n", name);
    }

    const VkDescriptorUpdateTemplate graphics_template =
        make_push_template(w, d, VK_PIPELINE_BIND_POINT_GRAPHICS);
    const VkDescriptorUpdateTemplate compute_template =
        make_push_template(w, d, VK_PIPELINE_BIND_POINT_COMPUTE);
    // The writes the template must decode from the application data.
    const TemplateData reference = make_template_data(w, 512);
    const VkDescriptorBufferInfo decoded[3] = {reference.uniform[0].info,
        reference.uniform[1].info, reference.storage};
    VkWriteDescriptorSet expected[3]{};
    for (uint32_t i = 0; i < 3; ++i)
        expected[i] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE,
            i < 2 ? 0u : 4u, i < 2 ? i : 0u, 1, i < 2 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER
                : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &decoded[i], nullptr};
    struct Variant { const char *name; bool version2; };
    const Variant variants[] = {{"vkCmdPushDescriptorSetWithTemplate", false},
        {"vkCmdPushDescriptorSetWithTemplateKHR", false},
        {"vkCmdPushDescriptorSetWithTemplate2", true},
        {"vkCmdPushDescriptorSetWithTemplate2KHR", true}};
    for (const auto &variant : variants) {
        const PFN_vkVoidFunction function = w.api.gdpa(w.api.device, variant.name);
        CHECK(function);
        const auto push = [&](VkDescriptorUpdateTemplate handle, uint32_t set,
            const void *data) {
            if (!variant.version2) {
                reinterpret_cast<PFN_vkCmdPushDescriptorSetWithTemplate>(function)(
                    w.primary, handle, d.layout, set, data);
                return;
            }
            const VkPushDescriptorSetWithTemplateInfo info{
                VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_WITH_TEMPLATE_INFO, nullptr, handle,
                d.layout, set, data};
            reinterpret_cast<PFN_vkCmdPushDescriptorSetWithTemplate2>(function)(
                w.primary, &info);
        };
        for (const auto &item : {graphics_template, compute_template}) {
            begin(w, w.primary);
            TemplateData data = reference;
            push(item, 1, &data);
            std::memset(&data, 0, sizeof(data));
            CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, d.layout,
                item == graphics_template ? VK_PIPELINE_BIND_POINT_GRAPHICS
                    : VK_PIPELINE_BIND_POINT_COMPUTE, 1, expected, 3));
            finish(w, w.primary);
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        }
        REJECT(w, w.primary, nothing, push(graphics_template, 0, &reference));
        REJECT(w, w.primary, nothing, push(VK_NULL_HANDLE, 1, &reference));
        REJECT(w, w.primary, nothing, push(graphics_template, 1, nullptr));
        if (variant.version2) {
            const VkPushDescriptorSetWithTemplateInfo wrong{
                VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO, nullptr, graphics_template,
                d.layout, 1, &reference};
            REJECT(w, w.primary, nothing,
                reinterpret_cast<PFN_vkCmdPushDescriptorSetWithTemplate2>(function)(
                    w.primary, &wrong));
        }
        std::printf("PASS (fixture) %s\n", variant.name);
    }
    DEVICE_PROC(w.api, vkDestroyDescriptorUpdateTemplate);
    vkDestroyDescriptorUpdateTemplate(w.api.device, graphics_template, nullptr);
    vkDestroyDescriptorUpdateTemplate(w.api.device, compute_template, nullptr);
}

static void test_template_core_names(World &w)
{
    DEVICE_PROC(w.api, vkCreateDescriptorUpdateTemplate);
    DEVICE_PROC(w.api, vkDestroyDescriptorUpdateTemplate);
    DEVICE_PROC(w.api, vkUpdateDescriptorSetWithTemplate);
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 2;
    set_info.pBindings = push_bindings;
    VkDescriptorSetLayout layout{};
    CHECK(w.vk.vkCreateDescriptorSetLayout(w.api.device, &set_info, nullptr, &layout) ==
        VK_SUCCESS);
    const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2},
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    VkDescriptorPool pool{};
    CHECK(w.vk.vkCreateDescriptorPool(w.api.device, &pool_info, nullptr, &pool) ==
        VK_SUCCESS);
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, pool, 1, &layout};
    VkDescriptorSet set{};
    CHECK(w.vk.vkAllocateDescriptorSets(w.api.device, &allocate, &set) == VK_SUCCESS);
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = 2;
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    info.descriptorSetLayout = layout;
    Tracker tracker;
    VkDescriptorUpdateTemplate handle{};
    VkDescriptorUpdateTemplateEntry caller[2] = {template_entries[0], template_entries[1]};
    info.pDescriptorUpdateEntries = caller;
    CHECK(vkCreateDescriptorUpdateTemplate(w.api.device, &info, &tracker.callbacks,
        &handle) == VK_SUCCESS && handle && tracker.live >= 2);
    std::memset(caller, 0, sizeof(caller)); // entries are copied
    const TemplateData data = make_template_data(w, 640);
    vkUpdateDescriptorSetWithTemplate(w.api.device, set, handle, &data);
    const auto expect = [&](uint32_t binding, uint32_t element, VkDescriptorType type,
        const VkDescriptorBufferInfo &value) {
        VkDescriptorType actual_type{};
        VkDescriptorBufferInfo actual{};
        size_t size = sizeof(actual);
        CHECK(osvgpu_vulkan_fixture_copy_descriptor_payload(w.api.device, set, binding,
            element, &actual_type, &actual, &size));
        CHECK(actual_type == type && size == sizeof(actual) &&
            actual.buffer == value.buffer && actual.offset == value.offset &&
            actual.range == value.range);
    };
    expect(0, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, data.uniform[0].info);
    expect(0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, data.uniform[1].info);
    expect(4, 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, data.storage);
    vkDestroyDescriptorUpdateTemplate(w.api.device, handle, &tracker.callbacks);
    CHECK(tracker.live == 0);
    info.pDescriptorUpdateEntries = template_entries;
    for (long point = 0;; ++point) {
        CHECK(point < 32);
        VkDescriptorUpdateTemplate out{};
        tracker.fail_after = point;
        const VkResult result = vkCreateDescriptorUpdateTemplate(w.api.device, &info,
            &tracker.callbacks, &out);
        tracker.fail_after = -1;
        if (result == VK_SUCCESS) {
            vkDestroyDescriptorUpdateTemplate(w.api.device, out, &tracker.callbacks);
            CHECK(tracker.live == 0 && point >= 2);
            break;
        }
        CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && !out && tracker.live == 0);
    }
    auto bad = info;
    bad.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    VkDescriptorUpdateTemplate out{};
    CHECK(vkCreateDescriptorUpdateTemplate(w.api.device, &bad, nullptr, &out) !=
        VK_SUCCESS && !out);
    w.vk.vkDestroyDescriptorPool(w.api.device, pool, nullptr);
    w.vk.vkDestroyDescriptorSetLayout(w.api.device, layout, nullptr);
    std::puts("PASS (fixture) vkCreateDescriptorUpdateTemplate "
        "vkDestroyDescriptorUpdateTemplate vkUpdateDescriptorSetWithTemplate");
}

static void test_layout_support(World &w)
{
    check_maintenance3_properties(w.api);
    for (const char *name : {"vkGetDescriptorSetLayoutSupport",
            "vkGetDescriptorSetLayoutSupportKHR"}) {
        NAMED_PROC(w.api, vkGetDescriptorSetLayoutSupport, query, name);
        test_layout_support_positive(w.api, query);
        // Unsupported answers agree with what create does.
        const auto unsupported = [&](const VkDescriptorSetLayoutCreateInfo &info) {
            VkDescriptorSetLayoutSupport support{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
            support.supported = VK_TRUE;
            query(w.api.device, &info, &support);
            CHECK(support.supported == VK_FALSE);
            VkDescriptorSetLayout layout{};
            CHECK(w.vk.vkCreateDescriptorSetLayout(w.api.device, &info, nullptr, &layout) !=
                VK_SUCCESS && !layout);
        };
        VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
            1, VK_SHADER_STAGE_ALL, nullptr};
        VkDescriptorSetLayoutCreateInfo info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 1, &binding};
        unsupported(info); // dynamic descriptors cannot be pushed
        info.flags = 0;
        binding.descriptorType = VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT;
        binding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        unsupported(info);
        const VkDescriptorSetLayoutBinding twice[2] = {
            {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr},
            {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr}};
        info.bindingCount = 2;
        info.pBindings = twice;
        unsupported(info);
        // No variable descriptor counts: a chained answer is cleared.
        VkDescriptorSetVariableDescriptorCountLayoutSupport variable{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_LAYOUT_SUPPORT,
            nullptr, 77};
        VkDescriptorSetLayoutSupport support{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT, &variable, VK_FALSE};
        info.bindingCount = 0;
        query(w.api.device, &info, &support);
        CHECK(support.supported == VK_TRUE && variable.maxVariableDescriptorCount == 0 &&
            support.pNext == &variable);
        std::printf("PASS (fixture) %s\n", name);
    }
}

// ---- teardown in valid order: every child before its parent ----

static void destroy_descriptors(World &w, const Descriptors &d)
{
    w.vk.vkDestroyDescriptorPool(w.api.device, d.pool, nullptr); // frees both sets
    w.vk.vkDestroyPipelineLayout(w.api.device, d.layout, nullptr);
    w.vk.vkDestroyDescriptorSetLayout(w.api.device, d.set_layout, nullptr);
    w.vk.vkDestroyDescriptorSetLayout(w.api.device, d.push_layout, nullptr);
}

static void destroy_buffer(World &w, const Buffer &item)
{
    w.vk.vkDestroyBuffer(w.api.device, item.handle, nullptr);
    w.vk.vkFreeMemory(w.api.device, item.memory, nullptr);
}

static void destroy_image(World &w, const Image &item)
{
    w.vk.vkDestroyImageView(w.api.device, item.view, nullptr);
    w.vk.vkDestroyImage(w.api.device, item.handle, nullptr);
    w.vk.vkFreeMemory(w.api.device, item.memory, nullptr);
}

// Command buffers, the pool, views, images, buffers, memory, then the device.
// The pool's application allocations and the WDDM allocations made for the
// world's memory are gone before the device is destroyed.
static void destroy_world(World &w, long wddm_allocations_before)
{
    // Control: the count is not vacuously zero.
    CHECK(osvgpu_vulkan_fixture_live_children(w.api.device) >= 20);
    const VkCommandBuffer buffers[2] = {w.primary, w.secondary};
    w.vk.vkFreeCommandBuffers(w.api.device, w.pool, 2, buffers);
    w.vk.vkDestroyCommandPool(w.api.device, w.pool, &w.pool_tracker.callbacks);
    CHECK(w.pool_tracker.live == 0);
    for (const Image *item : {&w.color_a, &w.color_b, &w.color_input, &w.no_color})
        destroy_image(w, *item);
    for (const Buffer *item : {&w.vertex_a, &w.vertex_b, &w.index, &w.plain, &w.uniform})
        destroy_buffer(w, *item);
    w.vk.vkDestroyBuffer(w.api.device, w.unbound, nullptr);
    CHECK(fixture::live_allocations == wddm_allocations_before);
    destroy_test_device(w.api); // asserts that no child object is left
}

// ---- every command class against every render scope ----

enum class ProbeClass { state, synchronization, outside_pass, execute };
enum class Where {
    outside, pass_inline, pass_secondary, pass_next_secondary, rendering_inline,
    rendering_secondary, suspended,
};
static const char *const where_names[] = {"outside", "subpass inline",
    "subpass secondary contents", "next subpass to secondary contents",
    "rendering inline", "rendering secondary contents", "suspended"};

struct Probe {
    const char *name;
    ProbeClass kind;
    std::function<void(VkCommandBuffer)> call;
    bool needs_open_label = false;
};

struct Observed {
    bool has_draw, has_dynamic;
    osvgpu_draw_state draw;
    osvgpu_dynamic_state dynamic;
    uint32_t records, label_depth, label_events;
    long live;
};

static Observed observe(World &w, VkCommandBuffer buffer)
{
    Observed result;
    std::memset(&result, 0, sizeof(result));
    if (const auto *state = osvgpu_vulkan_fixture_draw_state(buffer)) {
        result.has_draw = true;
        std::memcpy(&result.draw, state, sizeof(*state));
    }
    if (const auto *state = osvgpu_vulkan_fixture_dynamic_state(buffer)) {
        result.has_dynamic = true;
        std::memcpy(&result.dynamic, state, sizeof(*state));
    }
    result.records = osvgpu_vulkan_fixture_recorded_command_count(buffer);
    const uint64_t handle = reinterpret_cast<uint64_t>(buffer);
    result.label_depth = osvgpu_vulkan_fixture_label_stack_depth(w.api.device,
        VK_OBJECT_TYPE_COMMAND_BUFFER, handle);
    for (;;) {
        char name[64];
        size_t size = sizeof(name);
        uint32_t action = 0;
        if (!osvgpu_vulkan_fixture_copy_label_event(w.api.device,
                VK_OBJECT_TYPE_COMMAND_BUFFER, handle, result.label_events, &action,
                name, &size, nullptr)) break;
        ++result.label_events;
    }
    result.live = w.pool_tracker.live;
    return result;
}

static bool same(const Observed &a, const Observed &b)
{
    return a.has_draw == b.has_draw && a.has_dynamic == b.has_dynamic &&
        !std::memcmp(&a.draw, &b.draw, sizeof(a.draw)) &&
        !std::memcmp(&a.dynamic, &b.dynamic, sizeof(a.dynamic)) &&
        a.records == b.records && a.label_depth == b.label_depth &&
        a.label_events == b.label_events && a.live == b.live;
}

static const VkDebugUtilsLabelEXT probe_label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
    nullptr, "probe", {1.0f, 0.0f, 0.0f, 1.0f}};

// The viewport and scissor of the admission matrix. check_admission_limits
// asserts that they are inside the device's queried limits.
static const VkViewport probe_viewport{0, 0, 64, 64, 0, 1};
static const VkRect2D probe_scissor{{0, 0}, {64, 64}};

// The matrix's admitted cases show admission only if the calls are valid on this
// device: the arguments are checked against what the device reports.
static void check_admission_limits(World &w)
{
    INSTANCE_PROC(w.api, vkGetPhysicalDeviceProperties);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(w.api.physical, &properties);
    const VkPhysicalDeviceLimits &limits = properties.limits;
    // VUID 01223, 01224, 01225, 03394, 03395: one viewport, from index 0.
    CHECK(limits.maxViewports >= 1);
    const VkViewport &v = probe_viewport;
    // VUID-VkViewport-width-01770/01771, height-01773, x-01774/01232,
    // y-01775/01776/01777/01233, depth 01234/01235
    CHECK(v.width > 0 && v.width <= limits.maxViewportDimensions[0]);
    CHECK(v.height > 0 && v.height <= limits.maxViewportDimensions[1]);
    CHECK(v.x >= limits.viewportBoundsRange[0] &&
        v.x + v.width <= limits.viewportBoundsRange[1]);
    CHECK(v.y >= limits.viewportBoundsRange[0] &&
        v.y + v.height <= limits.viewportBoundsRange[1]);
    CHECK(v.minDepth >= 0 && v.minDepth <= 1 && v.maxDepth >= 0 && v.maxDepth <= 1);
    CHECK(probe_scissor.offset.x >= 0 && probe_scissor.offset.y >= 0);
    // The objects the other probes and the scopes use.
    CHECK(image_extent <= limits.maxFramebufferWidth &&
        image_extent <= limits.maxFramebufferHeight && limits.maxFramebufferLayers >= 1);
    CHECK(limits.maxColorAttachments >= 3 && limits.maxBoundDescriptorSets >= 2);
    CHECK(limits.maxPushConstantsSize >= 128);
    CHECK(limits.maxDescriptorSetUniformBuffersDynamic >= 2 &&
        limits.maxDescriptorSetStorageBuffersDynamic >= 1 &&
        limits.maxPerStageDescriptorUniformBuffers >= 4 &&
        limits.maxPerStageDescriptorStorageBuffers >= 2 &&
        limits.maxPerStageResources >= 6);
    CHECK(limits.minUniformBufferOffsetAlignment && limits.minStorageBufferOffsetAlignment &&
        !(256 % limits.minUniformBufferOffsetAlignment) &&
        !(128 % limits.minStorageBufferOffsetAlignment));
    // The alignment the descriptor checks of the fixture enforce, and buffers
    // within both descriptor range limits (VUIDs 00332 and 00333).
    CHECK(limits.minUniformBufferOffsetAlignment == 4 &&
        limits.minStorageBufferOffsetAlignment == 4);
    CHECK(buffer_bytes <= limits.maxUniformBufferRange &&
        buffer_bytes <= limits.maxStorageBufferRange);
    // Positive control: the admitted calls store exactly these arguments.
    DEVICE_PROC(w.api, vkCmdSetViewport);
    DEVICE_PROC(w.api, vkCmdSetScissor);
    begin(w, w.primary);
    vkCmdSetViewport(w.primary, 0, 1, &probe_viewport);
    vkCmdSetScissor(w.primary, 0, 1, &probe_scissor);
    const auto *dynamic = osvgpu_vulkan_fixture_dynamic_state(w.primary);
    CHECK(dynamic && dynamic->viewport_mask == 1 && dynamic->scissor_mask == 1 &&
        !std::memcmp(&dynamic->viewports[0], &probe_viewport, sizeof(probe_viewport)) &&
        !std::memcmp(&dynamic->scissors[0], &probe_scissor, sizeof(probe_scissor)));
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    std::printf("PASS (fixture) admission limits: maxViewports=%u "
        "maxViewportDimensions=%ux%u viewportBoundsRange=[%.0f, %.0f]; the probe viewport "
        "and scissor are inside them and are retained\n", limits.maxViewports,
        limits.maxViewportDimensions[0], limits.maxViewportDimensions[1],
        limits.viewportBoundsRange[0], limits.viewportBoundsRange[1]);
}

static std::vector<Probe> make_probes(World &w, const Descriptors &d,
    const Buffer &source, const Image &target, VkEvent event,
    VkDescriptorUpdateTemplate push_template)
{
    std::vector<Probe> probes;
    const auto state = [&](const char *name, std::function<void(VkCommandBuffer)> call) {
        probes.push_back({name, ProbeClass::state, std::move(call)});
    };
    const auto outside = [&](const char *name, std::function<void(VkCommandBuffer)> call) {
        probes.push_back({name, ProbeClass::outside_pass, std::move(call)});
    };
#define PROC(type, variable, text) \
    const auto variable = reinterpret_cast<PFN_##type>(w.api.gdpa(w.api.device, text)); \
    CHECK(variable)
    // Dynamic state: updated in place, no record. Core 1.0, then each 1.3 name
    // and its VK_EXT_extended_dynamic_state alias.
#define SETTER(type, text, ...) do { \
        PROC(type, function, text); \
        state(text, [=](VkCommandBuffer b) { function(b, __VA_ARGS__); }); \
    } while (0)
#define PROMOTED(type, text, ...) do { \
        SETTER(type, #type, __VA_ARGS__); \
        SETTER(type, text, __VA_ARGS__); \
    } while (0)
#define CORE13(type, ...) SETTER(type, #type, __VA_ARGS__)
    static const VkViewport viewport = probe_viewport;
    static const VkRect2D scissor = probe_scissor;
    static const float constants[4] = {0.5f, 0.5f, 0.5f, 0.5f};
    SETTER(vkCmdSetViewport, "vkCmdSetViewport", 0u, 1u, &viewport);
    SETTER(vkCmdSetScissor, "vkCmdSetScissor", 0u, 1u, &scissor);
    SETTER(vkCmdSetLineWidth, "vkCmdSetLineWidth", 1.0f);
    SETTER(vkCmdSetDepthBias, "vkCmdSetDepthBias", 1.0f, 0.0f, 1.0f);
    SETTER(vkCmdSetBlendConstants, "vkCmdSetBlendConstants", constants);
    SETTER(vkCmdSetDepthBounds, "vkCmdSetDepthBounds", 0.0f, 1.0f);
    SETTER(vkCmdSetStencilCompareMask, "vkCmdSetStencilCompareMask",
        VK_STENCIL_FACE_FRONT_AND_BACK, 1u);
    SETTER(vkCmdSetStencilWriteMask, "vkCmdSetStencilWriteMask",
        VK_STENCIL_FACE_FRONT_AND_BACK, 1u);
    SETTER(vkCmdSetStencilReference, "vkCmdSetStencilReference",
        VK_STENCIL_FACE_FRONT_AND_BACK, 1u);
    PROMOTED(vkCmdSetCullMode, "vkCmdSetCullModeEXT", VK_CULL_MODE_BACK_BIT);
    PROMOTED(vkCmdSetFrontFace, "vkCmdSetFrontFaceEXT", VK_FRONT_FACE_CLOCKWISE);
    PROMOTED(vkCmdSetPrimitiveTopology, "vkCmdSetPrimitiveTopologyEXT",
        VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST);
    PROMOTED(vkCmdSetViewportWithCount, "vkCmdSetViewportWithCountEXT", 1u, &viewport);
    PROMOTED(vkCmdSetScissorWithCount, "vkCmdSetScissorWithCountEXT", 1u, &scissor);
    PROMOTED(vkCmdSetDepthTestEnable, "vkCmdSetDepthTestEnableEXT", VK_TRUE);
    PROMOTED(vkCmdSetDepthWriteEnable, "vkCmdSetDepthWriteEnableEXT", VK_TRUE);
    PROMOTED(vkCmdSetDepthCompareOp, "vkCmdSetDepthCompareOpEXT", VK_COMPARE_OP_LESS);
    PROMOTED(vkCmdSetDepthBoundsTestEnable, "vkCmdSetDepthBoundsTestEnableEXT", VK_FALSE);
    PROMOTED(vkCmdSetStencilTestEnable, "vkCmdSetStencilTestEnableEXT", VK_TRUE);
    PROMOTED(vkCmdSetStencilOp, "vkCmdSetStencilOpEXT", VK_STENCIL_FACE_FRONT_AND_BACK,
        VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_STENCIL_OP_KEEP, VK_COMPARE_OP_ALWAYS);
    CORE13(vkCmdSetRasterizerDiscardEnable, VK_FALSE);
    CORE13(vkCmdSetDepthBiasEnable, VK_FALSE);
    CORE13(vkCmdSetPrimitiveRestartEnable, VK_FALSE);
#undef SETTER
#undef PROMOTED
#undef CORE13
    // Vertex and index bindings: in place.
    static VkBuffer vertex;
    vertex = w.vertex_a.handle;
    static const VkDeviceSize zero = 0;
    state("vkCmdBindVertexBuffers", [&w](VkCommandBuffer b) {
        w.vk.vkCmdBindVertexBuffers(b, 0, 1, &vertex, &zero);
    });
    for (const char *name : {"vkCmdBindVertexBuffers2", "vkCmdBindVertexBuffers2EXT"}) {
        PROC(vkCmdBindVertexBuffers2, bind, name);
        state(name, [=](VkCommandBuffer b) {
            bind(b, 0, 1, &vertex, &zero, nullptr, nullptr);
        });
    }
    const VkBuffer index = w.index.handle;
    state("vkCmdBindIndexBuffer", [&w, index](VkCommandBuffer b) {
        w.vk.vkCmdBindIndexBuffer(b, index, 0, VK_INDEX_TYPE_UINT16);
    });
    for (const char *name : {"vkCmdBindIndexBuffer2", "vkCmdBindIndexBuffer2KHR"}) {
        PROC(vkCmdBindIndexBuffer2, bind, name);
        state(name, [=](VkCommandBuffer b) {
            bind(b, index, 0, VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT16);
        });
    }
    // Descriptor and push constant commands: appended records.
    static const uint32_t offsets[3] = {0, 0, 0};
    state("vkCmdBindDescriptorSets", [&w, &d](VkCommandBuffer b) {
        w.vk.vkCmdBindDescriptorSets(b, VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 0, 1,
            &d.sets[0], 3, offsets);
    });
    for (const char *name : {"vkCmdBindDescriptorSets2", "vkCmdBindDescriptorSets2KHR"}) {
        PROC(vkCmdBindDescriptorSets2, bind, name);
        state(name, [=, &d](VkCommandBuffer b) {
            const VkBindDescriptorSetsInfo info{VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO,
                nullptr, VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
                d.layout, 0, 1, &d.sets[0], 3, offsets};
            bind(b, &info);
        });
    }
    static const uint32_t word = 7;
    state("vkCmdPushConstants", [&w, &d](VkCommandBuffer b) {
        w.vk.vkCmdPushConstants(b, d.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &word);
    });
    for (const char *name : {"vkCmdPushConstants2", "vkCmdPushConstants2KHR"}) {
        PROC(vkCmdPushConstants2, push, name);
        state(name, [=, &d](VkCommandBuffer b) {
            const VkPushConstantsInfo info{VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO, nullptr,
                d.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &word};
            push(b, &info);
        });
    }
    static VkDescriptorBufferInfo pushed_buffer;
    pushed_buffer = {w.uniform.handle, 256, 64};
    static const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        nullptr, VK_NULL_HANDLE, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr,
        &pushed_buffer, nullptr};
    for (const char *name : {"vkCmdPushDescriptorSet", "vkCmdPushDescriptorSetKHR"}) {
        PROC(vkCmdPushDescriptorSet, push, name);
        state(name, [=, &d](VkCommandBuffer b) {
            push(b, VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout, 1, 1, &write);
        });
    }
    for (const char *name : {"vkCmdPushDescriptorSet2", "vkCmdPushDescriptorSet2KHR"}) {
        PROC(vkCmdPushDescriptorSet2, push, name);
        state(name, [=, &d](VkCommandBuffer b) {
            const VkPushDescriptorSetInfo info{VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO,
                nullptr, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_COMPUTE_BIT,
                d.layout, 1, 1, &write};
            push(b, &info);
        });
    }
    static TemplateData template_data;
    template_data = make_template_data(w, 512);
    for (const char *name : {"vkCmdPushDescriptorSetWithTemplate",
            "vkCmdPushDescriptorSetWithTemplateKHR"}) {
        PROC(vkCmdPushDescriptorSetWithTemplate, push, name);
        state(name, [=, &d](VkCommandBuffer b) {
            push(b, push_template, d.layout, 1, &template_data);
        });
    }
    for (const char *name : {"vkCmdPushDescriptorSetWithTemplate2",
            "vkCmdPushDescriptorSetWithTemplate2KHR"}) {
        PROC(vkCmdPushDescriptorSetWithTemplate2, push, name);
        state(name, [=, &d](VkCommandBuffer b) {
            const VkPushDescriptorSetWithTemplateInfo info{
                VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_WITH_TEMPLATE_INFO, nullptr,
                push_template, d.layout, 1, &template_data};
            push(b, &info);
        });
    }
    // Debug labels (reached through the fixture exports).
    state("vkCmdBeginDebugUtilsLabelEXT", [](VkCommandBuffer b) {
        osvgpu_vulkan_fixture_cmd_begin_label(b, &probe_label);
    });
    state("vkCmdInsertDebugUtilsLabelEXT", [](VkCommandBuffer b) {
        osvgpu_vulkan_fixture_cmd_insert_label(b, &probe_label);
    });
    state("vkCmdEndDebugUtilsLabelEXT", [](VkCommandBuffer b) {
        osvgpu_vulkan_fixture_cmd_end_label(b);
    });
    probes.back().needs_open_label = true;

    // Transfers and event set/reset: only outside an instance.
    PROC(vkCmdCopyBuffer, copy_buffer, "vkCmdCopyBuffer");
    PROC(vkCmdUpdateBuffer, update_buffer, "vkCmdUpdateBuffer");
    PROC(vkCmdCopyBufferToImage, copy_to_image, "vkCmdCopyBufferToImage");
    PROC(vkCmdCopyImageToBuffer, copy_to_buffer, "vkCmdCopyImageToBuffer");
    PROC(vkCmdCopyImage, copy_image, "vkCmdCopyImage");
    const VkBuffer from = source.handle, to = w.plain.handle;
    const VkImage image_from = w.color_a.handle, image_to = target.handle;
    outside("vkCmdFillBuffer", [&w, to](VkCommandBuffer b) {
        w.vk.vkCmdFillBuffer(b, to, 0, 16, 1);
    });
    outside("vkCmdCopyBuffer", [=](VkCommandBuffer b) {
        const VkBufferCopy region{0, 0, 16};
        copy_buffer(b, from, to, 1, &region);
    });
    outside("vkCmdUpdateBuffer", [=](VkCommandBuffer b) {
        update_buffer(b, to, 0, 4, &word);
    });
    static VkBufferImageCopy image_region;
    image_region = {};
    image_region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    image_region.imageExtent = {16, 16, 1};
    outside("vkCmdCopyBufferToImage", [=](VkCommandBuffer b) {
        copy_to_image(b, from, image_to, VK_IMAGE_LAYOUT_GENERAL, 1, &image_region);
    });
    outside("vkCmdCopyImageToBuffer", [=](VkCommandBuffer b) {
        copy_to_buffer(b, image_from, VK_IMAGE_LAYOUT_GENERAL, to, 1, &image_region);
    });
    outside("vkCmdCopyImage", [=](VkCommandBuffer b) {
        VkImageCopy region{};
        region.srcSubresource = region.dstSubresource =
            {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.extent = {16, 16, 1};
        copy_image(b, image_from, VK_IMAGE_LAYOUT_GENERAL, image_to,
            VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    });
    outside("vkCmdSetEvent", [event](VkCommandBuffer b) {
        osvgpu_vulkan_fixture_cmd_set_event(b, event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    });
    outside("vkCmdResetEvent", [event](VkCommandBuffer b) {
        osvgpu_vulkan_fixture_cmd_reset_event(b, event, VK_PIPELINE_STAGE_TRANSFER_BIT);
    });
    // Synchronization.
    PROC(vkCmdPipelineBarrier, barrier, "vkCmdPipelineBarrier");
    probes.push_back({"vkCmdPipelineBarrier", ProbeClass::synchronization,
        [=](VkCommandBuffer b) {
            const VkMemoryBarrier item{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT};
            barrier(b, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                1, &item, 0, nullptr, 0, nullptr);
        }});
    probes.push_back({"vkCmdWaitEvents", ProbeClass::synchronization,
        [event](VkCommandBuffer b) {
            const VkEvent events[1] = {event};
            osvgpu_vulkan_fixture_cmd_wait_events(b, 1, events,
                VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
                nullptr, 0, nullptr, 0, nullptr);
        }});
    probes.push_back({"vkCmdExecuteCommands", ProbeClass::execute,
        [&w](VkCommandBuffer b) { w.vk.vkCmdExecuteCommands(b, 1, &w.secondary); }});
#undef PROC
    return probes;
}

static void test_scope_admission(World &w, const Descriptors &d)
{
    check_admission_limits(w);
    const Buffer source = make_buffer(w, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    const Image target = make_image(w,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
    DEVICE_PROC(w.api, vkCreateEvent);
    DEVICE_PROC(w.api, vkDestroyEvent);
    const VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event{};
    CHECK(vkCreateEvent(w.api.device, &event_info, nullptr, &event) == VK_SUCCESS);
    const VkDescriptorUpdateTemplate push_template =
        make_push_template(w, d, VK_PIPELINE_BIND_POINT_GRAPHICS);
    const PassObjects objects = make_pass_objects(w, false);
    const VkClearValue clears[3]{};
    const VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        objects.pass, objects.framebuffer, {{0, 0}, {64, 64}}, 3, clears};
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = w.color_a.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea = {{0, 0}, {64, 64}};
    rendering.layerCount = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments = &color;
    DEVICE_PROC(w.api, vkCmdBeginRendering);
    DEVICE_PROC(w.api, vkCmdEndRendering);

    const auto enter = [&](Where where) {
        VkRenderingInfo info = rendering;
        switch (where) {
        case Where::outside: break;
        case Where::pass_inline:
            w.vk.vkCmdBeginRenderPass(w.primary, &pass, VK_SUBPASS_CONTENTS_INLINE);
            break;
        case Where::pass_secondary:
            w.vk.vkCmdBeginRenderPass(w.primary, &pass,
                VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            break;
        case Where::pass_next_secondary:
            w.vk.vkCmdBeginRenderPass(w.primary, &pass, VK_SUBPASS_CONTENTS_INLINE);
            w.vk.vkCmdNextSubpass(w.primary,
                VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS);
            break;
        case Where::rendering_inline:
            vkCmdBeginRendering(w.primary, &info);
            break;
        case Where::rendering_secondary:
            info.flags = VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
            vkCmdBeginRendering(w.primary, &info);
            break;
        case Where::suspended:
            info.flags = VK_RENDERING_SUSPENDING_BIT;
            vkCmdBeginRendering(w.primary, &info);
            vkCmdEndRendering(w.primary);
            break;
        }
    };
    const auto leave = [&](Where where) {
        VkRenderingInfo info = rendering;
        switch (where) {
        case Where::outside: break;
        case Where::pass_inline:
        case Where::pass_secondary:
            w.vk.vkCmdNextSubpass(w.primary, VK_SUBPASS_CONTENTS_INLINE);
            w.vk.vkCmdEndRenderPass(w.primary);
            break;
        case Where::pass_next_secondary:
            w.vk.vkCmdEndRenderPass(w.primary);
            break;
        case Where::rendering_inline:
        case Where::rendering_secondary:
            vkCmdEndRendering(w.primary);
            break;
        case Where::suspended:
            info.flags = VK_RENDERING_RESUMING_BIT;
            vkCmdBeginRendering(w.primary, &info);
            vkCmdEndRendering(w.primary);
            break;
        }
    };

    begin(w, w.secondary);
    finish(w, w.secondary);
    const std::vector<Probe> probes =
        make_probes(w, d, source, target, event, push_template);
    long admitted_cases = 0, refused_cases = 0, skipped = 0;
    long by_class[4]{};
    for (const auto &probe : probes) ++by_class[static_cast<int>(probe.kind)];
    for (const Where where : {Where::outside, Where::pass_inline, Where::pass_secondary,
            Where::pass_next_secondary, Where::rendering_inline,
            Where::rendering_secondary, Where::suspended}) {
        const bool in_inline =
            where == Where::pass_inline || where == Where::rendering_inline;
        for (const auto &probe : probes) {
            // A barrier inside an inline instance is valid only with a matching
            // self-dependency, which is not checked here: neither case is run.
            if (in_inline && probe.kind == ProbeClass::synchronization) {
                ++skipped;
                continue;
            }
            const bool expected = where == Where::outside ||
                (in_inline && probe.kind == ProbeClass::state) ||
                // The execute probe's secondary is empty: no action or
                // synchronization command splits the suspended instance.
                (where == Where::suspended && (probe.kind == ProbeClass::state ||
                    probe.kind == ProbeClass::execute));
            begin(w, w.primary);
            if (probe.needs_open_label)
                osvgpu_vulkan_fixture_cmd_begin_label(w.primary, &probe_label);
            enter(where);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            const Observed before = observe(w, w.primary);
            probe.call(w.primary);
            const bool rejected = osvgpu_vulkan_fixture_recording_rejected(w.primary);
            const Observed after = observe(w, w.primary);
            // Admitted: accepted with a visible effect. Refused: nothing in the
            // command buffer or in its pool's allocations has changed.
            if (rejected == expected || same(before, after) == expected) {
                std::printf("%s %s: rejected=%d unchanged=%d expected_admitted=%d\n",
                    probe.name, where_names[static_cast<int>(where)], rejected,
                    same(before, after), expected);
                CHECK(false);
            }
            // The instance can still be closed; only the refusal fails the end,
            // and it is not reported as an allocation failure.
            leave(where);
            const VkResult ended = w.vk.vkEndCommandBuffer(w.primary);
            if (ended != (expected ? VK_SUCCESS : VK_ERROR_INITIALIZATION_FAILED)) {
                std::printf("%s %s: vkEndCommandBuffer %d\n", probe.name,
                    where_names[static_cast<int>(where)], ended);
                CHECK(false);
            }
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
            ++(expected ? admitted_cases : refused_cases);
        }
        std::printf("PASS (fixture) admission: %s\n",
            where_names[static_cast<int>(where)]);
    }
    CHECK(w.vk.vkResetCommandBuffer(w.secondary, 0) == VK_SUCCESS);
    w.vk.vkDestroyFramebuffer(w.api.device, objects.framebuffer, nullptr);
    w.vk.vkDestroyRenderPass(w.api.device, objects.pass, nullptr);
    DEVICE_PROC(w.api, vkDestroyDescriptorUpdateTemplate);
    vkDestroyDescriptorUpdateTemplate(w.api.device, push_template, nullptr);
    vkDestroyEvent(w.api.device, event, nullptr);
    destroy_image(w, target);
    destroy_buffer(w, source);
    std::printf("PASS (fixture) scope admission: %zu commands (state %ld, "
        "synchronization %ld, outside-only %ld, execute %ld) x 7 scopes: %ld admitted, "
        "%ld refused without change, %ld barrier-in-inline cases not run\n",
        probes.size(), by_class[0], by_class[1], by_class[2], by_class[3],
        admitted_cases, refused_cases, skipped);
}

// ---- release of live recorded state ----

struct Loaded {
    PassObjects objects;
    const Descriptors *descriptors;
};

// Puts every kind of retained storage on a primary: dynamic state, draw state,
// appended records with payloads, a published execute record, debug labels, and
// an open render pass instance holding copied clear values.
static void load_state(World &w, const Loaded &loaded, VkCommandBuffer primary,
    VkCommandBuffer secondary, bool leave_open)
{
    begin(w, secondary);
    finish(w, secondary);
    begin(w, primary);
    DEVICE_PROC(w.api, vkCmdSetLineWidth);
    vkCmdSetLineWidth(primary, 1.0f);
    osvgpu_vulkan_fixture_cmd_begin_label(primary, &probe_label);
    w.vk.vkCmdExecuteCommands(primary, 1, &secondary);
    const VkDeviceSize zero = 0;
    w.vk.vkCmdBindVertexBuffers(primary, 0, 1, &w.vertex_a.handle, &zero);
    const uint32_t word = 3;
    w.vk.vkCmdPushConstants(primary, loaded.descriptors->layout,
        VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &word);
    VkClearValue clears[3]{};
    clears[0].color.float32[0] = 0.125f;
    const VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        loaded.objects.pass, loaded.objects.framebuffer, {{0, 0}, {64, 64}}, 3, clears};
    w.vk.vkCmdBeginRenderPass(primary, &info, VK_SUBPASS_CONTENTS_INLINE);
    if (!leave_open) {
        w.vk.vkCmdNextSubpass(primary, VK_SUBPASS_CONTENTS_INLINE);
        w.vk.vkCmdEndRenderPass(primary);
        finish(w, primary);
    }
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(primary));
    const auto &state = state_of(primary);
    CHECK(state.clear_values && state.clear_value_count == 3 &&
        state.clear_values[0].color.float32[0] == 0.125f);
    CHECK(osvgpu_vulkan_fixture_dynamic_state(primary));
}

// osvgpu_command_state in the ICD
static constexpr uint32_t command_state_executable = 2, command_state_invalid = 3;

// dynamic state, label (record and name), execute record and its array, draw
// state, push record and payload, clear values
static constexpr long loaded_allocations = 9;

static void test_release_paths(World &w, const Descriptors &d)
{
    const Loaded loaded{make_pass_objects(w, false), &d};
    Tracker tracker;
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VkCommandPool pool{};
    CHECK(w.vk.vkCreateCommandPool(w.api.device, &pool_info, &tracker.callbacks, &pool) ==
        VK_SUCCESS);
    const long pool_only = tracker.live;
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.commandBufferCount = 1;
    VkCommandBuffer primary{};
    VkCommandBuffer secondary{};
    CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, &primary) == VK_SUCCESS);
    // The secondary comes from the world's pool, so it outlives the primary.
    secondary = w.secondary;
    const long allocated = tracker.live;
    const long secondary_live = w.pool_tracker.live;

    for (const bool open : {true, false}) {
        // vkResetCommandBuffer
        load_state(w, loaded, primary, secondary, open);
        CHECK(tracker.live == allocated + loaded_allocations);
        CHECK(w.vk.vkResetCommandBuffer(primary, 0) == VK_SUCCESS);
        CHECK(tracker.live == allocated && !osvgpu_vulkan_fixture_draw_state(primary) &&
            !osvgpu_vulkan_fixture_dynamic_state(primary) &&
            !osvgpu_vulkan_fixture_recorded_command_count(primary));
        // vkResetCommandPool
        CHECK(w.vk.vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
        load_state(w, loaded, primary, secondary, open);
        CHECK(w.vk.vkResetCommandPool(w.api.device, pool, 0) == VK_SUCCESS);
        CHECK(tracker.live == allocated && !osvgpu_vulkan_fixture_draw_state(primary) &&
            !osvgpu_vulkan_fixture_recorded_command_count(primary));
        CHECK(w.vk.vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
    }
    // vkBeginCommandBuffer on an executable buffer resets it implicitly.
    load_state(w, loaded, primary, secondary, false);
    begin(w, primary);
    CHECK(tracker.live == allocated && !osvgpu_vulkan_fixture_draw_state(primary) &&
        !osvgpu_vulkan_fixture_dynamic_state(primary) &&
        !osvgpu_vulkan_fixture_recorded_command_count(primary));
    finish(w, primary);
    CHECK(w.vk.vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
    // Resetting a secondary invalidates the primary that published its use; the
    // primary then still releases everything.
    // (The command state is read directly: this driver cannot execute the
    // render pass instance in this primary.)
    load_state(w, loaded, primary, secondary, false);
    CHECK(osvgpu_vulkan_fixture_command_state(primary) == command_state_executable);
    CHECK(w.vk.vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
    CHECK(osvgpu_vulkan_fixture_command_state(primary) == command_state_invalid);
    CHECK(w.vk.vkResetCommandBuffer(primary, 0) == VK_SUCCESS);
    CHECK(tracker.live == allocated);
    // vkFreeCommandBuffers, recording with the instance open and executable
    for (const bool open : {true, false}) {
        load_state(w, loaded, primary, secondary, open);
        w.vk.vkFreeCommandBuffers(w.api.device, pool, 1, &primary);
        CHECK(tracker.live == pool_only);
        CHECK(w.vk.vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
        CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, &primary) ==
            VK_SUCCESS);
        CHECK(tracker.live == allocated);
    }
    // vkDestroyCommandPool with two loaded command buffers
    VkCommandBuffer other{};
    CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, &other) == VK_SUCCESS);
    load_state(w, loaded, primary, secondary, true);
    begin(w, other);
    const VkDeviceSize zero = 0;
    w.vk.vkCmdBindVertexBuffers(other, 0, 1, &w.vertex_b.handle, &zero);
    CHECK(tracker.live > allocated + loaded_allocations);
    w.vk.vkDestroyCommandPool(w.api.device, pool, &tracker.callbacks);
    CHECK(tracker.live == 0);
    CHECK(w.vk.vkResetCommandBuffer(secondary, 0) == VK_SUCCESS);
    CHECK(w.pool_tracker.live == secondary_live);
    w.vk.vkDestroyFramebuffer(w.api.device, loaded.objects.framebuffer, nullptr);
    w.vk.vkDestroyRenderPass(w.api.device, loaded.objects.pass, nullptr);
    std::puts("PASS (fixture) release of live recorded state and retained clear values: "
        "vkResetCommandBuffer, vkResetCommandPool, re-begin, vkFreeCommandBuffers, "
        "vkDestroyCommandPool");
}

// ---- devices that enable less, or enable by core features only ----

// A world on its own instance and device, torn down in order.
static void with_world(uint32_t version, const void *chain, uint32_t count,
    const char *const *extensions,
    const std::function<void(World &, const Descriptors &)> &body, bool push)
{
    World w;
    make_instance(w.api, version, true);
    const VkDevice device = make_device(w.api, chain, count, extensions);
    const long wddm_before_world = fixture::live_allocations;
    make_world(w, device);
    Descriptors d{};
    if (push) d = make_descriptors(w);
    body(w, d);
    if (push) destroy_descriptors(w, d);
    destroy_world(w, wddm_before_world);
    destroy_instance(w.api);
}

// A call on a command buffer that is accepted, or refused without change.
static void expect_call(World &w, int line, bool admitted,
    const std::function<void()> &call)
{
    begin(w, w.primary);
    const Observed before = observe(w, w.primary);
    call();
    const bool rejected = osvgpu_vulkan_fixture_recording_rejected(w.primary);
    if (rejected == admitted || (!admitted && !same(before, observe(w, w.primary)))) {
        std::printf("line %d: rejected=%d expected_admitted=%d\n", line, rejected,
            admitted);
        CHECK(false);
    }
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
}
#define EXPECT_CALL(w, admitted, ...) \
    expect_call(w, __LINE__, admitted, [&] { __VA_ARGS__; })

// ---- vkCmdExecuteCommands between a suspended instance and its resumption ----

// vkCmdExecuteCommands is neither an action nor a synchronization command, so
// what the secondaries record decides whether it may stand there.
static void test_execute_between_suspended(World &w, const Descriptors &d)
{
    DEVICE_PROC(w.api, vkCmdBeginRendering);
    DEVICE_PROC(w.api, vkCmdEndRendering);
    DEVICE_PROC(w.api, vkCreateEvent);
    DEVICE_PROC(w.api, vkDestroyEvent);
    DEVICE_PROC(w.api, vkCmdPipelineBarrier);
    const VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event{};
    CHECK(vkCreateEvent(w.api.device, &event_info, nullptr, &event) == VK_SUCCESS);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = w.color_a.view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {64, 64}};
    info.layerCount = 1;
    info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    const auto suspend = [&] {
        auto first = info;
        first.flags = VK_RENDERING_SUSPENDING_BIT;
        vkCmdBeginRendering(w.primary, &first);
        vkCmdEndRendering(w.primary);
    };
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = w.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer empty{};
    CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, &empty) == VK_SUCCESS);
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo begin_empty{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin_empty.pInheritanceInfo = &inheritance;
    CHECK(w.vk.vkBeginCommandBuffer(empty, &begin_empty) == VK_SUCCESS);
    finish(w, empty);

    struct Content {
        const char *name;
        bool state_only;
        std::function<void()> record;
    };
    const uint32_t word = 7;
    const VkDeviceSize zero = 0;
    const uint32_t offsets[3] = {0, 0, 0};
    const Content contents[] = {
        {"binds and push constants", true, [&] {
            w.vk.vkCmdBindVertexBuffers(w.secondary, 0, 1, &w.vertex_a.handle, &zero);
            w.vk.vkCmdPushConstants(w.secondary, d.layout, VK_SHADER_STAGE_VERTEX_BIT,
                0, 4, &word);
            w.vk.vkCmdBindDescriptorSets(w.secondary, VK_PIPELINE_BIND_POINT_GRAPHICS,
                d.layout, 0, 1, &d.sets[0], 3, offsets);
        }},
        {"a fill", false, [&] {
            w.vk.vkCmdFillBuffer(w.secondary, w.plain.handle, 0, 16, 1);
        }},
        {"a pipeline barrier", false, [&] {
            vkCmdPipelineBarrier(w.secondary, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
        }},
        {"an event set", false, [&] {
            // vkCmdSetEvent's private fixture entry, as in the admission matrix.
            osvgpu_vulkan_fixture_cmd_set_event(w.secondary, event,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        }},
        {"a rendering instance", false, [&] {
            vkCmdBeginRendering(w.secondary, &info);
            vkCmdEndRendering(w.secondary);
        }},
    };
    for (const auto &content : contents) {
        begin(w, w.secondary);
        content.record();
        finish(w, w.secondary);
        // Control: the secondary can be executed outside any instance.
        EXPECT_CALL(w, true, w.vk.vkCmdExecuteCommands(w.primary, 1, &w.secondary));
        if (content.state_only) {
            begin(w, w.primary);
            suspend();
            w.vk.vkCmdExecuteCommands(w.primary, 1, &w.secondary);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 1);
            auto second = info;
            second.flags = VK_RENDERING_RESUMING_BIT;
            vkCmdBeginRendering(w.primary, &second);
            vkCmdEndRendering(w.primary);
            finish(w, w.primary);
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        } else {
            // VUID-vkCmdExecuteCommands-pCommandBuffers-06021 and 06022, also
            // when an acceptable secondary comes first in the same call.
            REJECT(w, w.primary, suspend,
                w.vk.vkCmdExecuteCommands(w.primary, 1, &w.secondary));
            const VkCommandBuffer both[2] = {empty, w.secondary};
            REJECT(w, w.primary, suspend,
                w.vk.vkCmdExecuteCommands(w.primary, 2, both));
        }
        CHECK(w.vk.vkResetCommandBuffer(w.secondary, 0) == VK_SUCCESS);
        std::printf("PASS (fixture) between suspended instances, a secondary with %s "
            "is %s\n", content.name, content.state_only ? "executed" : "refused");
    }
    w.vk.vkFreeCommandBuffers(w.api.device, w.pool, 1, &empty);
    vkDestroyEvent(w.api.device, event, nullptr);
}

// ---- immutable samplers ----

// The sampler and view held by one image descriptor.
static VkDescriptorImageInfo image_payload(World &w, VkDescriptorSet set,
    uint32_t binding, uint32_t element, VkDescriptorType type)
{
    VkDescriptorImageInfo value{};
    VkDescriptorType actual{};
    size_t size = sizeof(value);
    CHECK(osvgpu_vulkan_fixture_copy_descriptor_payload(w.api.device, set, binding,
        element, &actual, &value, &size));
    CHECK(actual == type && size == sizeof(value));
    return value;
}

#define EXPECT_IMAGE(set, binding, element, type, expected_sampler, expected_view) do { \
        const VkDescriptorImageInfo got = image_payload(w, set, binding, element, type); \
        if (got.sampler != (expected_sampler) || \
            ((type) != VK_DESCRIPTOR_TYPE_SAMPLER && got.imageView != (expected_view))) { \
            std::printf("descriptor payload differs at line %d\n", __LINE__); \
            CHECK(false); \
        } \
    } while (0)

static void test_immutable_samplers(World &w)
{
    DEVICE_PROC(w.api, vkCreateSampler);
    DEVICE_PROC(w.api, vkDestroySampler);
    DEVICE_PROC(w.api, vkCreateDescriptorUpdateTemplate);
    DEVICE_PROC(w.api, vkDestroyDescriptorUpdateTemplate);
    DEVICE_PROC(w.api, vkUpdateDescriptorSetWithTemplate);
    DEVICE_PROC(w.api, vkCmdPushDescriptorSet);
    DEVICE_PROC(w.api, vkCmdPushDescriptorSetWithTemplate);
    NAMED_PROC(w.api, vkGetDescriptorSetLayoutSupport, core_query,
        "vkGetDescriptorSetLayoutSupport");
    NAMED_PROC(w.api, vkGetDescriptorSetLayoutSupport, khr_query,
        "vkGetDescriptorSetLayoutSupportKHR");
    const auto &vk = w.vk;
    const VkDevice device = w.api.device;
    // Ordinary nearest-filter samplers with explicit allocation callbacks.
    Tracker sampler_tracker;
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler_info.maxLod = 0.25f;
    VkSampler a{}, b{}, dead{};
    for (VkSampler *item : {&a, &dead})
        CHECK(vkCreateSampler(device, &sampler_info, &sampler_tracker.callbacks, item) ==
            VK_SUCCESS && *item);
    const VkSamplerCreateInfo a_info = sampler_info;
    // b is defined differently from a: layouts that exchange them are not
    // identically defined, whatever an implementation does with equal samplers.
    sampler_info.addressModeU = sampler_info.addressModeV = sampler_info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    // The refusals below that exchange a and b are required only because of this.
    CHECK(a_info.addressModeU != sampler_info.addressModeU);
    CHECK(vkCreateSampler(device, &sampler_info, &sampler_tracker.callbacks, &b) ==
        VK_SUCCESS && b);
    vkDestroySampler(device, dead, &sampler_tracker.callbacks);
    const auto garbage = reinterpret_cast<VkSampler>(uintptr_t{0xdead0});

    // -- guaranteed layouts: both queries say TRUE and creation succeeds
    static VkSampler repeated[1024];
    static VkDescriptorSetLayoutBinding many[1024];
    for (uint32_t i = 0; i < 1024; ++i) {
        repeated[i] = i & 1 ? b : a;
        many[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, &repeated[i]};
    }
    long guaranteed = 0;
    const auto supported = [&](const VkDescriptorSetLayoutCreateInfo &info) {
        expect_supported_and_creatable(w.api, core_query, info);
        expect_supported_and_creatable(w.api, khr_query, info);
        ++guaranteed;
    };
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    for (const VkDescriptorType type : {VK_DESCRIPTOR_TYPE_SAMPLER,
            VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER}) {
        // One fragment-stage descriptor with one immutable sampler, flags 0.
        VkDescriptorSetLayoutBinding one{0, type, 1, VK_SHADER_STAGE_FRAGMENT_BIT, &a};
        info.bindingCount = 1;
        info.pBindings = &one;
        supported(info);
        one.descriptorCount = 1024; // maxPerSetDescriptors in one array
        one.pImmutableSamplers = repeated;
        supported(info);
        one.stageFlags = VK_SHADER_STAGE_ALL;
        info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
        one.descriptorCount = 4; // within maxPushDescriptors
        supported(info);
        // Core since 1.2 and, without binding flags, needs no feature.
        info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
        one.stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        one.descriptorCount = 1;
        one.pImmutableSamplers = &a;
        supported(info);
        one.descriptorCount = 1024;
        one.pImmutableSamplers = repeated;
        supported(info);
        one.pImmutableSamplers = nullptr;
        one.descriptorCount = 1;
        supported(info);
        info.flags = 0;
    }
    info.bindingCount = 1024; // and in 1024 bindings
    info.pBindings = many;
    supported(info);
    {   // Binding flags of zero need no feature on a 1.2 or later device.
        VkDescriptorSetLayoutBinding one{3, VK_DESCRIPTOR_TYPE_SAMPLER, 1,
            VK_SHADER_STAGE_FRAGMENT_BIT, &a};
        const VkDescriptorBindingFlags zero = 0;
        VkDescriptorSetLayoutBindingFlagsCreateInfo flags{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr,
            1, &zero};
        info.pNext = &flags;
        info.bindingCount = 1;
        info.pBindings = &one;
        supported(info);
        flags.bindingCount = 0;
        flags.pBindingFlags = nullptr;
        supported(info);
    }

    // -- unsupported answers agree with creation
    long refused = 0;
    const auto unsupported = [&](int line, const VkDescriptorSetLayoutCreateInfo &bad) {
        for (const auto query : {core_query, khr_query}) {
            VkDescriptorSetLayoutSupport support{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT, nullptr, VK_TRUE};
            query(device, &bad, &support);
            if (support.supported != VK_FALSE) {
                std::printf("layout reported supported at line %d\n", line);
                CHECK(false);
            }
        }
        VkDescriptorSetLayout layout{};
        CHECK(vk.vkCreateDescriptorSetLayout(device, &bad, nullptr, &layout) !=
            VK_SUCCESS && !layout);
        ++refused;
    };
    {
        const VkSampler pair[2] = {a, dead};
        VkDescriptorSetLayoutBinding one{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2,
            VK_SHADER_STAGE_FRAGMENT_BIT, pair};
        info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &one};
        unsupported(__LINE__, info); // a destroyed sampler
        const VkSampler stranger[1] = {garbage};
        one.descriptorCount = 1;
        one.pImmutableSamplers = stranger;
        unsupported(__LINE__, info); // not a sampler of this device
        // A feature-gated binding flag is not offered.
        one.pImmutableSamplers = &a;
        const VkDescriptorBindingFlags partially = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
        const VkDescriptorSetLayoutBindingFlagsCreateInfo flags{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr,
            1, &partially};
        info.pNext = &flags;
        unsupported(__LINE__, info);
    }

    // -- the layout owns its handles
    // 2, 3: immutable combined; 4, 9: ordinary combined; 5: immutable sampler;
    // 6: ordinary sampler.
    VkSampler caller2[2] = {a, b}, caller3 = b, caller5 = b;
    const VkShaderStageFlags stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding shape[6] = {
        {6, VK_DESCRIPTOR_TYPE_SAMPLER, 1, stage, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2, stage, caller2},
        {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stage, &caller3},
        {4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stage, nullptr},
        {5, VK_DESCRIPTOR_TYPE_SAMPLER, 1, stage, &caller5},
        {9, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, stage, nullptr},
    };
    info = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 6, shape};
    const auto make_layout = [&](const VkAllocationCallbacks *callbacks = nullptr) {
        VkDescriptorSetLayout layout{};
        CHECK(vk.vkCreateDescriptorSetLayout(device, &info, callbacks, &layout) ==
            VK_SUCCESS);
        return layout;
    };
    Tracker layout_tracker;
    long oom_points = 0;
    for (;; ++oom_points) { // allocation failures leave nothing behind
        CHECK(oom_points < 8);
        VkDescriptorSetLayout layout{};
        layout_tracker.fail_after = oom_points;
        const VkResult result = vk.vkCreateDescriptorSetLayout(device, &info,
            &layout_tracker.callbacks, &layout);
        layout_tracker.fail_after = -1;
        if (result == VK_SUCCESS) {
            vk.vkDestroyDescriptorSetLayout(device, layout, &layout_tracker.callbacks);
            break;
        }
        CHECK(result == VK_ERROR_OUT_OF_HOST_MEMORY && !layout && !layout_tracker.live);
    }
    CHECK(oom_points == 2 && !layout_tracker.live);
    const VkDescriptorSetLayout original = make_layout();
    // Identically defined; the other two differ in one handle or in presence.
    const VkDescriptorSetLayout identical = make_layout();
    caller2[1] = a;
    const VkDescriptorSetLayout other_sampler = make_layout();
    caller2[1] = b;
    shape[4].pImmutableSamplers = nullptr;
    const VkDescriptorSetLayout without = make_layout();
    shape[4].pImmutableSamplers = &caller5;
    caller2[0] = caller2[1] = caller3 = caller5 = garbage; // the layouts hold copies

    const VkDescriptorPoolSize sizes[] = {
        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32}, {VK_DESCRIPTOR_TYPE_SAMPLER, 16}};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 3;
    pool_info.poolSizeCount = 2;
    pool_info.pPoolSizes = sizes;
    VkDescriptorPool pool{};
    CHECK(vk.vkCreateDescriptorPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkDescriptorSetLayout allocated[3] = {original, original, without};
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        nullptr, pool, 3, allocated};
    VkDescriptorSet sets[3]{};
    CHECK(vk.vkAllocateDescriptorSets(device, &allocate, sets) == VK_SUCCESS);
    const VkDescriptorSet set = sets[0];
    const auto pipeline_layout = [&](VkDescriptorSetLayout item) {
        VkPipelineLayoutCreateInfo create{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        create.setLayoutCount = 1;
        create.pSetLayouts = &item;
        VkPipelineLayout result{};
        CHECK(vk.vkCreatePipelineLayout(device, &create, nullptr, &result) == VK_SUCCESS);
        return result;
    };
    const VkPipelineLayout from_original = pipeline_layout(original);
    const VkPipelineLayout from_identical = pipeline_layout(identical);
    const VkPipelineLayout from_other = pipeline_layout(other_sampler);
    const VkPipelineLayout from_without = pipeline_layout(without);
    // Sets and pipeline layouts outlive the set layouts they came from.
    for (const VkDescriptorSetLayout item : {original, identical, other_sampler, without})
        vk.vkDestroyDescriptorSetLayout(device, item, nullptr);

    // Allocation put the immutable samplers into the descriptors.
    const auto combined = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const auto sampler_type = VK_DESCRIPTOR_TYPE_SAMPLER;
    EXPECT_IMAGE(set, 2, 0, combined, a, VK_NULL_HANDLE);
    EXPECT_IMAGE(set, 2, 1, combined, b, VK_NULL_HANDLE);
    EXPECT_IMAGE(set, 3, 0, combined, b, VK_NULL_HANDLE);
    EXPECT_IMAGE(set, 4, 0, combined, VK_NULL_HANDLE, VK_NULL_HANDLE);
    EXPECT_IMAGE(set, 5, 0, sampler_type, b, VK_NULL_HANDLE);

    const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    // VUID-VkWriteDescriptorSet-descriptorType-00337: the views written as
    // combined image samplers come from images created with SAMPLED usage. The
    // fixture refuses a write or push whose image lacks it.
    const Image sampled[3] = {make_image(w, VK_IMAGE_USAGE_SAMPLED_BIT),
        make_image(w, VK_IMAGE_USAGE_SAMPLED_BIT),
        make_image(w, VK_IMAGE_USAGE_SAMPLED_BIT)};
    const VkImageView va = sampled[0].view, vb = sampled[1].view, vc = sampled[2].view;
    CHECK(va != vb && vb != vc && va != vc);
    const auto write_of = [&](VkDescriptorSet target, uint32_t binding, uint32_t element,
        uint32_t count, VkDescriptorType type, const VkDescriptorImageInfo *images) {
        // VUIDs 06494 (push) and 06493 (update): every image write passes an
        // array, also where the driver ignores its contents.
        CHECK(images);
        return VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
            target, binding, element, count, type, images, nullptr, nullptr};
    };
    const auto copy_of = [&](uint32_t from, uint32_t to) {
        return VkCopyDescriptorSet{VK_STRUCTURE_TYPE_COPY_DESCRIPTOR_SET, nullptr, set,
            from, 0, set, to, 0, 1};
    };
    {   // One write across bindings 2 and 3, both immutable with different
        // arrays: the sampler members are ignored, the views are written.
        const VkDescriptorImageInfo images[3] = {{garbage, va, read},
            {VK_NULL_HANDLE, vb, read}, {garbage, vc, read}};
        const auto write = write_of(set, 2, 0, 3, combined, images);
        vk.vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        EXPECT_IMAGE(set, 2, 0, combined, a, va);
        EXPECT_IMAGE(set, 2, 1, combined, b, vb);
        EXPECT_IMAGE(set, 3, 0, combined, b, vc);
    }
    {   // VUID 00318: a range from immutable into ordinary bindings is refused.
        const VkDescriptorImageInfo images[2] = {{a, vb, read}, {a, vb, read}};
        const auto write = write_of(set, 3, 0, 2, combined, images);
        vk.vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        EXPECT_IMAGE(set, 3, 0, combined, b, vc);
        EXPECT_IMAGE(set, 4, 0, combined, VK_NULL_HANDLE, VK_NULL_HANDLE);
    }
    {   // VUID 02752: no sampler write to an immutable sampler binding; the
        // whole call is dropped. An ordinary sampler binding takes it.
        const VkDescriptorImageInfo image{a, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        const VkWriteDescriptorSet writes[2] = {
            write_of(set, 6, 0, 1, sampler_type, &image),
            write_of(set, 5, 0, 1, sampler_type, &image)};
        vk.vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
        EXPECT_IMAGE(set, 6, 0, sampler_type, VK_NULL_HANDLE, VK_NULL_HANDLE);
        EXPECT_IMAGE(set, 5, 0, sampler_type, b, VK_NULL_HANDLE);
        vk.vkUpdateDescriptorSets(device, 1, writes, 0, nullptr);
        EXPECT_IMAGE(set, 6, 0, sampler_type, a, VK_NULL_HANDLE);
        // VUID 02753: nor a copy into it. The valid copy in the same call
        // (sampler a, now in binding 6, to the second set) is dropped with it.
        VkCopyDescriptorSet copies[2] = {copy_of(6, 6), copy_of(6, 5)};
        copies[0].dstSet = sets[1];
        vk.vkUpdateDescriptorSets(device, 0, nullptr, 2, copies);
        EXPECT_IMAGE(sets[1], 6, 0, sampler_type, VK_NULL_HANDLE, VK_NULL_HANDLE);
        EXPECT_IMAGE(set, 5, 0, sampler_type, b, VK_NULL_HANDLE);
        vk.vkUpdateDescriptorSets(device, 0, nullptr, 1, copies); // alone it is fine
        EXPECT_IMAGE(sets[1], 6, 0, sampler_type, a, VK_NULL_HANDLE);
    }
    {   // A copy into an immutable binding keeps its sampler; a copy out of one
        // takes the sampler along.
        const VkDescriptorImageInfo image{a, va, read};
        const auto write = write_of(set, 4, 0, 1, combined, &image);
        const auto into = copy_of(4, 3);
        vk.vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        vk.vkUpdateDescriptorSets(device, 0, nullptr, 1, &into);
        EXPECT_IMAGE(set, 3, 0, combined, b, va);
        const auto out = copy_of(3, 9);
        vk.vkUpdateDescriptorSets(device, 0, nullptr, 1, &out);
        EXPECT_IMAGE(set, 9, 0, combined, b, va);
    }
    {   // In one call: a write with an ignored sampler member, then two copies
        // that read it before it reaches the set.
        const VkDescriptorImageInfo image{garbage, vc, read};
        const auto write = write_of(set, 2, 0, 1, combined, &image);
        const VkCopyDescriptorSet copies[2] = {copy_of(2, 4), copy_of(4, 9)};
        vk.vkUpdateDescriptorSets(device, 1, &write, 2, copies);
        EXPECT_IMAGE(set, 2, 0, combined, a, vc);
        EXPECT_IMAGE(set, 4, 0, combined, a, vc);
        EXPECT_IMAGE(set, 9, 0, combined, a, vc);
    }
    {   // The same rule through an update template.
        struct Data { VkDescriptorImageInfo images[2]; } data{{{garbage, vb, read},
            {garbage, va, read}}};
        const VkDescriptorUpdateTemplateEntry entry{2, 0, 2, combined, 0,
            sizeof(VkDescriptorImageInfo)};
        // The template needs a live set layout of the same definition.
        VkDescriptorSetLayout again{};
        VkSampler two[2] = {a, b}, second = b;
        shape[1].pImmutableSamplers = two;
        shape[2].pImmutableSamplers = &second;
        shape[4].pImmutableSamplers = &second;
        again = make_layout();
        VkDescriptorUpdateTemplateCreateInfo create{
            VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
        create.descriptorUpdateEntryCount = 1;
        create.pDescriptorUpdateEntries = &entry;
        create.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
        create.descriptorSetLayout = again;
        VkDescriptorUpdateTemplate handle{};
        CHECK(vkCreateDescriptorUpdateTemplate(device, &create, nullptr, &handle) ==
            VK_SUCCESS);
        vkUpdateDescriptorSetWithTemplate(device, set, handle, &data);
        EXPECT_IMAGE(set, 2, 0, combined, a, vb);
        EXPECT_IMAGE(set, 2, 1, combined, b, va);
        vkDestroyDescriptorUpdateTemplate(device, handle, nullptr);
        vk.vkDestroyDescriptorSetLayout(device, again, nullptr);
    }
    // Set and pipeline layout compatibility includes the immutable samplers.
    const auto bind = [&](VkPipelineLayout layout, VkDescriptorSet item) {
        vk.vkCmdBindDescriptorSets(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0,
            1, &item, 0, nullptr);
    };
    EXPECT_CALL(w, true, bind(from_original, set));
    EXPECT_CALL(w, true, bind(from_identical, set));
    EXPECT_CALL(w, false, bind(from_other, set));
    EXPECT_CALL(w, false, bind(from_without, set));
    EXPECT_CALL(w, false, bind(from_original, sets[2]));
    EXPECT_CALL(w, true, bind(from_without, sets[2]));

    // At count 0 the pointer is not part of the definition: layouts that differ
    // only in it are identical.
    {
        VkDescriptorSetLayoutBinding unused{0, sampler_type, 0, stage,
            reinterpret_cast<const VkSampler *>(uintptr_t{1})};
        const VkDescriptorSetLayoutCreateInfo create{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &unused};
        VkDescriptorSetLayout layouts[2]{};
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[0]) ==
            VK_SUCCESS);
        unused.pImmutableSamplers = nullptr;
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[1]) ==
            VK_SUCCESS);
        const VkDescriptorPoolSize size{sampler_type, 1};
        VkDescriptorPoolCreateInfo empty_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        empty_info.maxSets = 1;
        empty_info.poolSizeCount = 1;
        empty_info.pPoolSizes = &size;
        VkDescriptorPool empty_pool{};
        CHECK(vk.vkCreateDescriptorPool(device, &empty_info, nullptr, &empty_pool) ==
            VK_SUCCESS);
        const VkDescriptorSetAllocateInfo one{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, empty_pool, 1,
            &layouts[0]};
        VkDescriptorSet empty_set{};
        CHECK(vk.vkAllocateDescriptorSets(device, &one, &empty_set) == VK_SUCCESS);
        const VkPipelineLayout other = pipeline_layout(layouts[1]);
        EXPECT_CALL(w, true, bind(other, empty_set));
        vk.vkDestroyPipelineLayout(device, other, nullptr);
        vk.vkDestroyDescriptorPool(device, empty_pool, nullptr);
        for (const VkDescriptorSetLayout item : layouts)
            vk.vkDestroyDescriptorSetLayout(device, item, nullptr);
    }

    // An update-after-bind layout allocates from an update-after-bind pool, and
    // its flag is part of the definition that compatibility compares.
    {
        const VkDescriptorSetLayoutBinding one{0, sampler_type, 1, stage, &a};
        VkDescriptorSetLayoutCreateInfo create{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 1, &one};
        VkDescriptorSetLayout layouts[2]{}; // [0] update-after-bind, [1] flags 0
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[0]) ==
            VK_SUCCESS);
        create.flags = 0;
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[1]) ==
            VK_SUCCESS);
        const VkDescriptorPoolSize size{sampler_type, 1};
        VkDescriptorPool pools[2]{};
        VkDescriptorSet allocated_sets[2]{};
        VkPipelineLayout used[2]{};
        for (int i = 0; i < 2; ++i) {
            VkDescriptorPoolCreateInfo from{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            from.flags = i ? 0 : VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
            from.maxSets = 1;
            from.poolSizeCount = 1;
            from.pPoolSizes = &size;
            CHECK(vk.vkCreateDescriptorPool(device, &from, nullptr, &pools[i]) ==
                VK_SUCCESS);
            const VkDescriptorSetAllocateInfo request{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pools[i], 1,
                &layouts[i]};
            CHECK(vk.vkAllocateDescriptorSets(device, &request, &allocated_sets[i]) ==
                VK_SUCCESS);
            used[i] = pipeline_layout(layouts[i]);
            EXPECT_IMAGE(allocated_sets[i], 0, 0, sampler_type, a, VK_NULL_HANDLE);
        }
        {   // VUID-VkDescriptorSetAllocateInfo-pSetLayouts-03044
            VkDescriptorPoolCreateInfo plain{
                VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            plain.maxSets = 1;
            plain.poolSizeCount = 1;
            plain.pPoolSizes = &size;
            VkDescriptorPool plain_pool{};
            CHECK(vk.vkCreateDescriptorPool(device, &plain, nullptr, &plain_pool) ==
                VK_SUCCESS);
            const VkDescriptorSetAllocateInfo request{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, plain_pool, 1,
                &layouts[0]};
            VkDescriptorSet refused_set{};
            CHECK(vk.vkAllocateDescriptorSets(device, &request, &refused_set) !=
                VK_SUCCESS && !refused_set);
            vk.vkDestroyDescriptorPool(device, plain_pool, nullptr);
        }
        EXPECT_CALL(w, true, bind(used[0], allocated_sets[0]));
        EXPECT_CALL(w, true, bind(used[1], allocated_sets[1]));
        EXPECT_CALL(w, false, bind(used[0], allocated_sets[1]));
        EXPECT_CALL(w, false, bind(used[1], allocated_sets[0]));
        for (int i = 0; i < 2; ++i) {
            vk.vkDestroyPipelineLayout(device, used[i], nullptr);
            vk.vkDestroyDescriptorPool(device, pools[i], nullptr);
            vk.vkDestroyDescriptorSetLayout(device, layouts[i], nullptr);
        }
    }

    // -- push descriptors: binding 0 combined x2, binding 1 immutable sampler,
    // binding 2 ordinary sampler, binding 3 immutable sampler
    {
        VkSampler first[2] = {a, b}, second = a;
        VkDescriptorSetLayoutBinding push[4] = {
            {0, combined, 2, stage, first}, {1, sampler_type, 1, stage, &second},
            {2, sampler_type, 1, stage, nullptr}, {3, sampler_type, 1, stage, &second}};
        VkDescriptorSetLayoutCreateInfo create{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 4, push};
        VkDescriptorSetLayout layouts[3]{};
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[0]) ==
            VK_SUCCESS);
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[1]) ==
            VK_SUCCESS);
        first[1] = a; // differs in one handle
        CHECK(vk.vkCreateDescriptorSetLayout(device, &create, nullptr, &layouts[2]) ==
            VK_SUCCESS);
        VkPipelineLayout pipelines[3]{};
        for (int i = 0; i < 3; ++i) {
            pipelines[i] = pipeline_layout(layouts[i]);
            vk.vkDestroyDescriptorSetLayout(device, layouts[i], nullptr);
        }
        VkDescriptorImageInfo supplied[2], expected[2];
        std::memset(supplied, 0, sizeof(supplied));
        std::memset(expected, 0, sizeof(expected));
        supplied[0].sampler = garbage;
        supplied[1].sampler = garbage;
        supplied[0].imageView = va;
        supplied[1].imageView = vb;
        supplied[0].imageLayout = supplied[1].imageLayout = read;
        std::memcpy(expected, supplied, sizeof(expected));
        expected[0].sampler = a;
        expected[1].sampler = b;
        const auto pushed = write_of(VK_NULL_HANDLE, 0, 0, 2, combined, supplied);
        const auto recorded = write_of(VK_NULL_HANDLE, 0, 0, 2, combined, expected);
        begin(w, w.primary);
        vkCmdPushDescriptorSet(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[0], 0,
            1, &pushed);
        CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, pipelines[0],
            VK_PIPELINE_BIND_POINT_GRAPHICS, 0, &recorded, 1));
        finish(w, w.primary);
        CHECK(vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        // A pure immutable sampler is pushed with the sampler of the pipeline
        // layout; the contents of pImageInfo are ignored. The pointer is valid
        // (VUID 06494) and every member differs from what must be recorded.
        VkDescriptorImageInfo ignored, from_layout;
        std::memset(&ignored, 0, sizeof(ignored));
        std::memset(&from_layout, 0, sizeof(from_layout));
        ignored.sampler = garbage;
        ignored.imageView = va;
        ignored.imageLayout = read;
        from_layout.sampler = a;
        const auto sampler_record = write_of(VK_NULL_HANDLE, 1, 0, 1, sampler_type,
            &from_layout);
        {
            const auto sampler_push = write_of(VK_NULL_HANDLE, 1, 0, 1, sampler_type,
                &ignored);
            begin(w, w.primary);
            vkCmdPushDescriptorSet(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS,
                pipelines[0], 0, 1, &sampler_push);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, pipelines[0],
                VK_PIPELINE_BIND_POINT_GRAPHICS, 0, &sampler_record, 1));
            finish(w, w.primary);
            CHECK(vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        }
        {   // An ordinary sampler binding records the caller's sampler.
            VkDescriptorImageInfo own;
            std::memset(&own, 0, sizeof(own));
            own.sampler = b;
            const auto own_push = write_of(VK_NULL_HANDLE, 2, 0, 1, sampler_type, &own);
            begin(w, w.primary);
            vkCmdPushDescriptorSet(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS,
                pipelines[0], 0, 1, &own_push);
            CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, pipelines[0],
                VK_PIPELINE_BIND_POINT_GRAPHICS, 0, &own_push, 1));
            finish(w, w.primary);
            CHECK(vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        }
        // VUID-VkWriteDescriptorSet-descriptorCount-00318: one write must not run
        // from an immutable into an ordinary sampler binding, or the reverse.
        for (const uint32_t from : {1u, 2u}) {
            const VkDescriptorImageInfo two[2] = {{a, VK_NULL_HANDLE,
                VK_IMAGE_LAYOUT_UNDEFINED}, {a, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED}};
            const auto mixed = write_of(VK_NULL_HANDLE, from, 0, 2, sampler_type, two);
            EXPECT_CALL(w, false, vkCmdPushDescriptorSet(w.primary,
                VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[0], 0, 1, &mixed));
        }
        {   // The same push through a template, with the retained sampler of the
            // template's layout and of an identically defined one.
            const VkDescriptorUpdateTemplateEntry sampler_entry{1, 0, 1, sampler_type, 0,
                sizeof(VkDescriptorImageInfo)};
            VkDescriptorUpdateTemplateCreateInfo sampler_update{
                VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
            sampler_update.descriptorUpdateEntryCount = 1;
            sampler_update.pDescriptorUpdateEntries = &sampler_entry;
            sampler_update.templateType =
                VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS;
            sampler_update.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sampler_update.pipelineLayout = pipelines[0];
            VkDescriptorUpdateTemplate sampler_handle{};
            CHECK(vkCreateDescriptorUpdateTemplate(device, &sampler_update, nullptr,
                &sampler_handle) == VK_SUCCESS);
            for (int i = 0; i < 2; ++i) {
                begin(w, w.primary);
                vkCmdPushDescriptorSetWithTemplate(w.primary, sampler_handle,
                    pipelines[i], 0, &ignored);
                CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
                CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1,
                    pipelines[i], VK_PIPELINE_BIND_POINT_GRAPHICS, 0, &sampler_record,
                    1));
                finish(w, w.primary);
                CHECK(vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
            }
            vkDestroyDescriptorUpdateTemplate(device, sampler_handle, nullptr);
        }

        const VkDescriptorUpdateTemplateEntry entry{0, 0, 2, combined, 0,
            sizeof(VkDescriptorImageInfo)};
        VkDescriptorUpdateTemplateCreateInfo update{
            VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
        update.descriptorUpdateEntryCount = 1;
        update.pDescriptorUpdateEntries = &entry;
        update.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS;
        update.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        update.pipelineLayout = pipelines[0];
        update.set = 0;
        VkDescriptorUpdateTemplate handle{};
        CHECK(vkCreateDescriptorUpdateTemplate(device, &update, nullptr, &handle) ==
            VK_SUCCESS);
        // A template push records one write per descriptor.
        const VkWriteDescriptorSet by_element[2] = {
            write_of(VK_NULL_HANDLE, 0, 0, 1, combined, &expected[0]),
            write_of(VK_NULL_HANDLE, 0, 1, 1, combined, &expected[1])};
        for (int i = 0; i < 2; ++i) { // the template's layout, then an identical one
            begin(w, w.primary);
            vkCmdPushDescriptorSetWithTemplate(w.primary, handle, pipelines[i], 0,
                supplied);
            CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, pipelines[i],
                VK_PIPELINE_BIND_POINT_GRAPHICS, 0, by_element, 2));
            finish(w, w.primary);
            CHECK(vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        }
        EXPECT_CALL(w, false, vkCmdPushDescriptorSetWithTemplate(w.primary, handle,
            pipelines[2], 0, supplied));
        vkDestroyDescriptorUpdateTemplate(device, handle, nullptr);
        for (const VkPipelineLayout item : pipelines)
            vk.vkDestroyPipelineLayout(device, item, nullptr);
    }

    for (const VkPipelineLayout item : {from_original, from_identical, from_other,
            from_without})
        vk.vkDestroyPipelineLayout(device, item, nullptr);
    vk.vkDestroyDescriptorPool(device, pool, nullptr);
    for (const Image &item : sampled) destroy_image(w, item);
    vkDestroySampler(device, a, &sampler_tracker.callbacks);
    vkDestroySampler(device, b, &sampler_tracker.callbacks);
    CHECK(!sampler_tracker.live);
    std::printf("PASS (fixture) immutable samplers: %ld guaranteed layouts supported by "
        "both queries and created, %ld refused by both and by creation; set layouts, "
        "pipeline layouts, sets, writes, copies, templates, pushes and compatibility "
        "keep them\n", guaranteed, refused);
}

// ---- robustness: a null pImageInfo in an immutable sampler push ----

// NOT conformance evidence. VUID-vkCmdPushDescriptorSet-pDescriptorWrites-06494
// requires the pointer, although the command description says its contents are
// ignored. This only checks that the recorder does not read it.
static void test_robustness_null_image_info(World &w)
{
    DEVICE_PROC(w.api, vkCreateSampler);
    DEVICE_PROC(w.api, vkDestroySampler);
    DEVICE_PROC(w.api, vkCmdPushDescriptorSet);
    VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler sampler{};
    CHECK(vkCreateSampler(w.api.device, &sampler_info, nullptr, &sampler) == VK_SUCCESS);
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, &sampler};
    const VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 1, &binding};
    VkDescriptorSetLayout set_layout{};
    CHECK(w.vk.vkCreateDescriptorSetLayout(w.api.device, &set_info, nullptr,
        &set_layout) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    VkPipelineLayout layout{};
    CHECK(w.vk.vkCreatePipelineLayout(w.api.device, &layout_info, nullptr, &layout) ==
        VK_SUCCESS);
    VkDescriptorImageInfo from_layout;
    std::memset(&from_layout, 0, sizeof(from_layout));
    from_layout.sampler = sampler;
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
        VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, nullptr, nullptr, nullptr};
    auto recorded = write;
    recorded.pImageInfo = &from_layout;
    begin(w, w.primary);
    vkCmdPushDescriptorSet(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
        &write);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(osvgpu_vulkan_fixture_push_descriptor_state(w.primary, 1, layout,
        VK_PIPELINE_BIND_POINT_GRAPHICS, 0, &recorded, 1));
    finish(w, w.primary);
    CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
    w.vk.vkDestroyPipelineLayout(w.api.device, layout, nullptr);
    w.vk.vkDestroyDescriptorSetLayout(w.api.device, set_layout, nullptr);
    vkDestroySampler(w.api.device, sampler, nullptr);
    std::puts("ROBUSTNESS ONLY (invalid by VUID 06494, not evidence for any command): "
        "an immutable sampler push with a null pImageInfo recorded the layout's sampler "
        "without reading it");
}

// ---- what a descriptor write or push may reference ----

// The recording fixture checks the sampler, image usage and layout, and the
// buffer's memory, usage, offset and range. Each refused case below breaks one
// valid-usage rule of an otherwise accepted descriptor.
static void test_descriptor_references(World &w)
{
    DEVICE_PROC(w.api, vkCreateSampler);
    DEVICE_PROC(w.api, vkDestroySampler);
    DEVICE_PROC(w.api, vkCmdPushDescriptorSet);
    DEVICE_PROC(w.api, vkCmdPushDescriptorSetWithTemplate);
    DEVICE_PROC(w.api, vkCreateDescriptorUpdateTemplate);
    DEVICE_PROC(w.api, vkDestroyDescriptorUpdateTemplate);
    DEVICE_PROC(w.api, vkUpdateDescriptorSetWithTemplate);
    const VkDevice device = w.api.device;
    const VkSamplerCreateInfo sampler_info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    VkSampler sampler{}, dead{};
    for (VkSampler *item : {&sampler, &dead})
        CHECK(vkCreateSampler(device, &sampler_info, nullptr, item) == VK_SUCCESS);
    vkDestroySampler(device, dead, nullptr);
    const Image sampled = make_image(w, VK_IMAGE_USAGE_SAMPLED_BIT);
    const VkImageView unsampled = w.color_b.view; // colour attachment usage only
    const Buffer uniform_only = make_buffer(w, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const Buffer storage_only = make_buffer(w, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
    const Buffer destroyed = make_buffer(w, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    destroy_buffer(w, destroyed);
    VkBufferCreateInfo unbound_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    unbound_info.size = buffer_bytes;
    unbound_info.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    VkBuffer unbound{};
    CHECK(w.vk.vkCreateBuffer(device, &unbound_info, nullptr, &unbound) == VK_SUCCESS);

    const VkDescriptorType types[7] = {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC};
    VkDescriptorSetLayoutBinding bindings[7];
    VkDescriptorPoolSize sizes[7];
    for (uint32_t i = 0; i < 7; ++i) {
        bindings[i] = {i, types[i], 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        sizes[i] = {types[i], 1};
    }
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 7, bindings};
    VkDescriptorSetLayout set_layout{}, push_set_layout{};
    CHECK(w.vk.vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout) ==
        VK_SUCCESS);
    set_info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    set_info.bindingCount = 5; // dynamic descriptors cannot be pushed
    CHECK(w.vk.vkCreateDescriptorSetLayout(device, &set_info, nullptr,
        &push_set_layout) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &push_set_layout;
    VkPipelineLayout push_layout{};
    CHECK(w.vk.vkCreatePipelineLayout(device, &layout_info, nullptr, &push_layout) ==
        VK_SUCCESS);
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 1;
    pool_info.poolSizeCount = 7;
    pool_info.pPoolSizes = sizes;
    VkDescriptorPool pool{};
    CHECK(w.vk.vkCreateDescriptorPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkDescriptorSetAllocateInfo allocate{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 1, &set_layout};
    VkDescriptorSet set{};
    CHECK(w.vk.vkAllocateDescriptorSets(device, &allocate, &set) == VK_SUCCESS);

    long accepted = 0, refused = 0;
    // The bytes the set holds for a binding.
    struct Held { uint8_t bytes[32]; size_t size; };
    const auto held = [&](uint32_t binding) {
        Held result;
        std::memset(&result, 0, sizeof(result));
        result.size = sizeof(result.bytes);
        VkDescriptorType type{};
        CHECK(osvgpu_vulkan_fixture_copy_descriptor_payload(device, set, binding, 0,
            &type, result.bytes, &result.size));
        return result;
    };
    const auto write_to = [&](uint32_t binding, const VkDescriptorImageInfo *image,
        const VkDescriptorBufferInfo *buffer) {
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set,
            binding, 0, 1, types[binding], image, buffer, nullptr};
        w.vk.vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    };
    // An accepted write is held; a refused one changes nothing.
    const auto image_case = [&](int line, bool legal, uint32_t binding,
        VkSampler item, VkImageView view, VkImageLayout layout) {
        VkDescriptorImageInfo info;
        std::memset(&info, 0, sizeof(info));
        info.sampler = item;
        info.imageView = view;
        info.imageLayout = layout;
        const Held before = held(binding);
        write_to(binding, &info, nullptr);
        const Held after = held(binding);
        VkDescriptorImageInfo got{};
        std::memcpy(&got, after.bytes, sizeof(got));
        const bool landed = got.sampler == info.sampler &&
            got.imageView == info.imageView && got.imageLayout == info.imageLayout;
        const bool unchanged = !std::memcmp(&before, &after, sizeof(before));
        if (legal ? !landed : !unchanged) {
            std::printf("image descriptor at line %d: expected_accepted=%d\n", line, legal);
            CHECK(false);
        }
        ++(legal ? accepted : refused);
    };
    const auto buffer_case = [&](int line, bool legal, uint32_t binding,
        VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range) {
        const VkDescriptorBufferInfo info{buffer, offset, range};
        const Held before = held(binding);
        write_to(binding, nullptr, &info);
        const Held after = held(binding);
        VkDescriptorBufferInfo got{};
        std::memcpy(&got, after.bytes, sizeof(got));
        const bool landed = got.buffer == buffer && got.offset == offset &&
            got.range == range;
        const bool unchanged = !std::memcmp(&before, &after, sizeof(before));
        if (legal ? !landed : !unchanged) {
            std::printf("buffer descriptor at line %d: expected_accepted=%d\n", line,
                legal);
            CHECK(false);
        }
        ++(legal ? accepted : refused);
    };
#define IMAGE_CASE(...) image_case(__LINE__, __VA_ARGS__)
#define BUFFER_CASE(...) buffer_case(__LINE__, __VA_ARGS__)
    const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkImageLayout general = VK_IMAGE_LAYOUT_GENERAL;
    const VkImageLayout none = VK_IMAGE_LAYOUT_UNDEFINED;
    // 0 combined, 1 sampled image, 2 sampler
    IMAGE_CASE(true, 0, sampler, sampled.view, read);
    IMAGE_CASE(true, 0, sampler, sampled.view, general);
    IMAGE_CASE(true, 0, sampler, sampled.view, VK_IMAGE_LAYOUT_READ_ONLY_OPTIMAL);
    IMAGE_CASE(false, 0, sampler, unsampled, read);           // VUID 00337
    IMAGE_CASE(false, 0, sampler, sampled.view, none);        // VUID 04150
    IMAGE_CASE(false, 0, sampler, VK_NULL_HANDLE, read);      // VUID 02997
    IMAGE_CASE(false, 0, dead, sampled.view, read);           // VUID 00325
    IMAGE_CASE(true, 1, VK_NULL_HANDLE, sampled.view, read);
    IMAGE_CASE(false, 1, VK_NULL_HANDLE, unsampled, read);    // VUID 00337
    IMAGE_CASE(false, 1, VK_NULL_HANDLE, sampled.view, none); // VUID 04149
    IMAGE_CASE(true, 2, sampler, VK_NULL_HANDLE, none);
    IMAGE_CASE(false, 2, dead, VK_NULL_HANDLE, none);         // VUID 00325
    // 3 uniform, 4 storage, 5 dynamic uniform, 6 dynamic storage
    for (const uint32_t binding : {3u, 5u}) {
        BUFFER_CASE(true, binding, uniform_only.handle, 0, 16);
        BUFFER_CASE(false, binding, storage_only.handle, 0, 32); // VUID 00330
    }
    for (const uint32_t binding : {4u, 6u}) {
        BUFFER_CASE(true, binding, storage_only.handle, 0, 16);
        BUFFER_CASE(false, binding, uniform_only.handle, 0, 32); // VUID 00331
    }
    BUFFER_CASE(true, 3, uniform_only.handle, 4, VK_WHOLE_SIZE);
    BUFFER_CASE(true, 3, uniform_only.handle, buffer_bytes - 4, 4); // ends at the end
    BUFFER_CASE(false, 3, unbound, 0, 16);                          // VUID 00329
    BUFFER_CASE(false, 3, destroyed.handle, 0, 16);                 // a destroyed handle
    BUFFER_CASE(false, 3, uniform_only.handle, buffer_bytes, VK_WHOLE_SIZE); // 00340
    BUFFER_CASE(false, 3, uniform_only.handle, 2, 16);              // VUID 00327
    BUFFER_CASE(false, 4, storage_only.handle, 2, 16);              // VUID 00328
    BUFFER_CASE(false, 3, uniform_only.handle, 8, 0);               // VUID 00341
    BUFFER_CASE(false, 3, uniform_only.handle, buffer_bytes - 4, 8); // VUID 00342
#undef IMAGE_CASE
#undef BUFFER_CASE

    // The same rules reach set updates through a template.
    const VkDescriptorUpdateTemplateEntry entry{0, 0, 1,
        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 0, sizeof(VkDescriptorImageInfo)};
    VkDescriptorUpdateTemplateCreateInfo template_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    template_info.descriptorUpdateEntryCount = 1;
    template_info.pDescriptorUpdateEntries = &entry;
    template_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_DESCRIPTOR_SET;
    template_info.descriptorSetLayout = set_layout;
    VkDescriptorUpdateTemplate set_template{};
    CHECK(vkCreateDescriptorUpdateTemplate(device, &template_info, nullptr,
        &set_template) == VK_SUCCESS);
    template_info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS;
    template_info.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    template_info.pipelineLayout = push_layout;
    VkDescriptorUpdateTemplate push_template{};
    CHECK(vkCreateDescriptorUpdateTemplate(device, &template_info, nullptr,
        &push_template) == VK_SUCCESS);
    const VkDescriptorImageInfo good{sampler, sampled.view, read};
    const VkDescriptorImageInfo bad{sampler, unsampled, read};
    const Held before = held(0);
    vkUpdateDescriptorSetWithTemplate(device, set, set_template, &bad);
    const Held kept = held(0);
    CHECK(!std::memcmp(&before, &kept, sizeof(before)));
    vkUpdateDescriptorSetWithTemplate(device, set, set_template, &good);
    const Held changed = held(0);
    CHECK(std::memcmp(&before, &changed, sizeof(before)));

    // And pushes, direct and through a template.
    const auto push = [&](uint32_t binding, const VkDescriptorImageInfo *image,
        const VkDescriptorBufferInfo *buffer) {
        const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr,
            VK_NULL_HANDLE, binding, 0, 1, types[binding], image, buffer, nullptr};
        vkCmdPushDescriptorSet(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS, push_layout, 0,
            1, &write);
    };
    const VkDescriptorImageInfo sampled_only{VK_NULL_HANDLE, sampled.view, read};
    const VkDescriptorImageInfo not_sampled{VK_NULL_HANDLE, unsampled, read};
    const VkDescriptorImageInfo dead_sampler{dead, VK_NULL_HANDLE, none};
    const VkDescriptorBufferInfo right{uniform_only.handle, 0, 16};
    const VkDescriptorBufferInfo wrong{storage_only.handle, 0, 16};
    EXPECT_CALL(w, true, push(0, &good, nullptr));
    EXPECT_CALL(w, false, push(0, &bad, nullptr));
    EXPECT_CALL(w, true, push(1, &sampled_only, nullptr));
    EXPECT_CALL(w, false, push(1, &not_sampled, nullptr));
    EXPECT_CALL(w, false, push(2, &dead_sampler, nullptr));
    EXPECT_CALL(w, true, push(3, nullptr, &right));
    EXPECT_CALL(w, false, push(3, nullptr, &wrong));
    EXPECT_CALL(w, true, vkCmdPushDescriptorSetWithTemplate(w.primary, push_template,
        push_layout, 0, &good));
    EXPECT_CALL(w, false, vkCmdPushDescriptorSetWithTemplate(w.primary, push_template,
        push_layout, 0, &bad));

    vkDestroyDescriptorUpdateTemplate(device, set_template, nullptr);
    vkDestroyDescriptorUpdateTemplate(device, push_template, nullptr);
    w.vk.vkDestroyDescriptorPool(device, pool, nullptr);
    w.vk.vkDestroyPipelineLayout(device, push_layout, nullptr);
    w.vk.vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
    w.vk.vkDestroyDescriptorSetLayout(device, push_set_layout, nullptr);
    w.vk.vkDestroyBuffer(device, unbound, nullptr);
    destroy_buffer(w, storage_only);
    destroy_buffer(w, uniform_only);
    destroy_image(w, sampled);
    vkDestroySampler(device, sampler, nullptr);
    std::printf("PASS (fixture) descriptor references: %ld set writes accepted, %ld "
        "refused without change; the same rules through templates and pushes\n",
        accepted, refused);
}

// ---- resuming a suspended rendering instance, also from a secondary ----

static void test_resumption(World &w, const Descriptors &d)
{
    DEVICE_PROC(w.api, vkCmdBeginRendering);
    DEVICE_PROC(w.api, vkCmdEndRendering);
    DEVICE_PROC(w.api, vkCmdPipelineBarrier);
    VkRenderingAttachmentInfo colors[2]{};
    for (auto &item : colors) item.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    colors[0].imageView = w.color_a.view;
    colors[0].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colors[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colors[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    colors[0].clearValue.color.float32[0] = 0.5f;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {64, 64}};
    info.layerCount = 1;
    info.colorAttachmentCount = 2; // the second slot is unused
    info.pColorAttachments = colors;
    const auto instance = [&](VkCommandBuffer buffer, const VkRenderingInfo &value,
        VkRenderingFlags flags) {
        auto copy = value;
        copy.flags = flags;
        vkCmdBeginRendering(buffer, &copy);
        vkCmdEndRendering(buffer);
    };
    const VkRenderingFlags suspending = VK_RENDERING_SUSPENDING_BIT;
    const VkRenderingFlags resuming = VK_RENDERING_RESUMING_BIT;

    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = w.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate.commandBufferCount = 8;
    VkCommandBuffer secondaries[8]{};
    CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &allocate, secondaries) ==
        VK_SUCCESS);
    const auto record = [&](VkCommandBuffer buffer, const std::function<void()> &body) {
        VkCommandBufferInheritanceInfo inheritance{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
        VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        begin_info.pInheritanceInfo = &inheritance;
        CHECK(w.vk.vkBeginCommandBuffer(buffer, &begin_info) == VK_SUCCESS);
        body();
        finish(w, buffer);
    };
    const VkCommandBuffer empty = secondaries[0], resume = secondaries[1],
        resume_suspend = secondaries[2], suspend_only = secondaries[3],
        state_resume_fill = secondaries[4], fill = secondaries[5],
        fill_resume = secondaries[6], other = secondaries[7];
    const uint32_t word = 5;
    const auto do_fill = [&](VkCommandBuffer buffer) {
        w.vk.vkCmdFillBuffer(buffer, w.plain.handle, 0, 16, 1);
    };
    record(empty, [] {});
    record(resume, [&] { instance(resume, info, resuming); });
    record(resume_suspend,
        [&] { instance(resume_suspend, info, resuming | suspending); });
    record(suspend_only, [&] { instance(suspend_only, info, suspending); });
    record(state_resume_fill, [&] {
        // Binds and push data may stand before the resumption, anything after it.
        const VkDeviceSize zero = 0;
        w.vk.vkCmdBindVertexBuffers(state_resume_fill, 0, 1, &w.vertex_a.handle, &zero);
        w.vk.vkCmdPushConstants(state_resume_fill, d.layout, VK_SHADER_STAGE_VERTEX_BIT,
            0, 4, &word);
        instance(state_resume_fill, info, resuming);
        do_fill(state_resume_fill);
    });
    record(fill, [&] { do_fill(fill); });
    record(fill_resume, [&] {
        do_fill(fill_resume);
        instance(fill_resume, info, resuming);
    });

    const auto execute = [&](std::initializer_list<VkCommandBuffer> list) {
        w.vk.vkCmdExecuteCommands(w.primary, static_cast<uint32_t>(list.size()),
            list.begin());
    };
    const auto suspended = [&] {
        const osvgpu_draw_state *state = osvgpu_vulkan_fixture_draw_state(w.primary);
        return state && state->suspended;
    };
    const auto primary_suspends = [&] { instance(w.primary, info, suspending); };
    long positive = 0;
    // `steps` records into a primary, which must stay accepted and end cleanly
    // with nothing left suspended.
    const auto accept = [&](int line, const std::function<void()> &steps) {
        begin(w, w.primary);
        steps();
        if (osvgpu_vulkan_fixture_recording_rejected(w.primary) || suspended()) {
            std::printf("resumption case at line %d: rejected=%d suspended=%d\n", line,
                osvgpu_vulkan_fixture_recording_rejected(w.primary), suspended());
            CHECK(false);
        }
        finish(w, w.primary);
        CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
        ++positive;
    };
#define ACCEPT(...) accept(__LINE__, [&] { __VA_ARGS__; })
    ACCEPT(primary_suspends(); execute({resume}); CHECK(!suspended()); do_fill(w.primary));
    // The secondary suspends again; the primary resumes that.
    ACCEPT(primary_suspends(); execute({resume_suspend}); CHECK(suspended());
        instance(w.primary, info, resuming));
    ACCEPT(primary_suspends(); execute({state_resume_fill}); do_fill(w.primary));
    // Several secondaries of one call run in order.
    ACCEPT(primary_suspends(); execute({empty, resume, fill}); do_fill(w.primary));
    ACCEPT(primary_suspends(); execute({resume_suspend, resume}); do_fill(w.primary));
    ACCEPT(execute({suspend_only, resume}); do_fill(w.primary));
    // Across two calls, and from an instance only a secondary suspended.
    ACCEPT(primary_suspends(); execute({resume_suspend}); execute({resume}));
    ACCEPT(execute({suspend_only}); CHECK(suspended());
        instance(w.primary, info, resuming); do_fill(w.primary));
    // The secondary-contents flag may differ, like the other two.
    ACCEPT(instance(w.primary, info,
        suspending | VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT);
        execute({resume}));
    // In one command buffer.
    ACCEPT(primary_suspends(); instance(w.primary, info, resuming | suspending);
        instance(w.primary, info, resuming); do_fill(w.primary));
#undef ACCEPT

    // VUIDs vkCmdExecuteCommands-pCommandBuffers-06021 and 06022.
    REJECT(w, w.primary, primary_suspends, execute({fill_resume}));
    record(other, [&] {
        vkCmdPipelineBarrier(other, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 0, nullptr);
        instance(other, info, resuming);
    });
    REJECT(w, w.primary, primary_suspends, execute({other}));
    CHECK(w.vk.vkResetCommandBuffer(other, 0) == VK_SUCCESS);
    record(other, [&] { // an unrelated instance before the resuming one
        instance(other, info, 0);
        instance(other, info, resuming);
    });
    REJECT(w, w.primary, primary_suspends, execute({other}));
    CHECK(w.vk.vkResetCommandBuffer(other, 0) == VK_SUCCESS);
    REJECT(w, w.primary, primary_suspends, execute({fill, resume}));
    REJECT(w, w.primary, nothing, execute({suspend_only, fill}));
    // What the secondaries leave suspended stays suspended in the primary.
    REJECT(w, w.primary, [&] { execute({suspend_only}); }, do_fill(w.primary));
    REJECT(w, w.primary, [&] { primary_suspends(); execute({resume_suspend}); },
        do_fill(w.primary));

    // A resumption with other contents, from a secondary, in the same command
    // buffer, and after a secondary suspended. Each resumed pRenderingInfo is
    // valid by itself.
    long mismatches = 0;
    const auto mismatch = [&](int line, const std::function<void(VkRenderingInfo &,
        VkRenderingAttachmentInfo *)> &change, bool no_views = false) {
        VkRenderingAttachmentInfo base_colors[2], changed_colors[2];
        std::memcpy(base_colors, colors, sizeof(colors));
        if (no_views) base_colors[0].imageView = VK_NULL_HANDLE;
        std::memcpy(changed_colors, base_colors, sizeof(base_colors));
        auto base = info;
        base.pColorAttachments = base_colors;
        auto changed = info;
        changed.pColorAttachments = changed_colors;
        change(changed, changed_colors);
        EXPECT_CALL(w, true, instance(w.primary, changed, 0));
        record(other, [&] { instance(other, changed, resuming); });
        const auto suspend_base = [&] { instance(w.primary, base, suspending); };
        const long counted = rejected_inputs;
        std::printf("checking that mismatched resumption case %d is refused\n", line);
        REJECT(w, w.primary, suspend_base, execute({other}));
        REJECT(w, w.primary, suspend_base, instance(w.primary, changed, resuming));
        CHECK(w.vk.vkResetCommandBuffer(other, 0) == VK_SUCCESS);
        record(other, [&] { instance(other, base, suspending); });
        REJECT(w, w.primary, [&] { execute({other}); },
            instance(w.primary, changed, resuming));
        CHECK(w.vk.vkResetCommandBuffer(other, 0) == VK_SUCCESS);
        CHECK(rejected_inputs == counted + 3);
        ++mismatches;
    };
#define MISMATCH(...) mismatch(__LINE__, \
    [&](VkRenderingInfo &r, VkRenderingAttachmentInfo *c) { (void)r; (void)c; __VA_ARGS__; })
    MISMATCH(r.renderArea.offset.y = 8; r.renderArea.extent.height = 56);
    MISMATCH(r.renderArea.extent.width = 56);
    MISMATCH(r.colorAttachmentCount = 1);
    MISMATCH(c[0].imageView = w.color_b.view);
    MISMATCH(c[1].imageView = w.color_b.view;
        c[1].imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    MISMATCH(c[0].imageLayout = VK_IMAGE_LAYOUT_GENERAL);
    MISMATCH(c[0].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD);
    MISMATCH(c[0].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE);
    MISMATCH(c[0].clearValue.color.float32[0] = 0.25f);
#undef MISMATCH
    // Layers can differ only where no view limits them.
    mismatch(__LINE__, [](VkRenderingInfo &r, VkRenderingAttachmentInfo *) {
        r.layerCount = 2;
    }, true);

    w.vk.vkFreeCommandBuffers(w.api.device, w.pool, 8, secondaries);
    std::printf("PASS (fixture) resumption: %ld accepted sequences with a matching "
        "resumption, in secondaries and across them; %ld kinds of mismatched contents "
        "refused from a secondary, in one command buffer and after a secondary "
        "suspended\n", positive, mismatches);
}

// This ICD creates images only with VK_KHR_maintenance1 enabled.
static const char *const images_only[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME};

// The commands whose valid usage needs a feature, with the feature on and off.
static void test_feature_gated_commands()
{
    struct Case {
        const char *label;
        uint32_t version;
        bool rendering, maintenance6, dynamic_state;
    };
    const Case cases[] = {
        {"1.2 instance, extensions only, no feature", VK_API_VERSION_1_2,
            false, false, false},
        {"1.2 instance, dynamicRendering only", VK_API_VERSION_1_2, true, false, false},
        {"1.2 instance, maintenance6 only", VK_API_VERSION_1_2, false, true, false},
        {"1.2 instance, extendedDynamicState only", VK_API_VERSION_1_2,
            false, false, true},
        {"1.3 instance, extensions only, no feature", VK_API_VERSION_1_3,
            false, false, false},
    };
    for (const auto &item : cases) {
        Features f;
        f.rendering.dynamicRendering = item.rendering;
        f.maintenance6.maintenance6 = item.maintenance6;
        f.dynamic_state.extendedDynamicState = item.dynamic_state;
        f.rendering.pNext = &f.maintenance6;
        f.maintenance6.pNext = &f.dynamic_state;
        // VUID-vkCmdBindVertexBuffers2-None-08971
        const bool vertex2 = item.dynamic_state || item.version >= VK_API_VERSION_1_3;
        with_world(item.version, &f.rendering, all_extension_count, all_extensions,
            [&](World &w, const Descriptors &) {
                const char *const suffix_or_core =
                    item.version >= VK_API_VERSION_1_3 ? "vkCmdBeginRendering"
                        : "vkCmdBeginRenderingKHR";
                NAMED_PROC(w.api, vkCmdBeginRendering, begin_rendering, suffix_or_core);
                NAMED_PROC(w.api, vkCmdBindVertexBuffers2, bind_vertex2,
                    "vkCmdBindVertexBuffers2EXT");
                NAMED_PROC(w.api, vkCmdBindIndexBuffer2, bind_index2,
                    "vkCmdBindIndexBuffer2KHR");
                VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
                info.renderArea = {{0, 0}, {64, 64}};
                info.layerCount = 1;
                const VkDeviceSize zero = 0;
                EXPECT_CALL(w, item.rendering, begin_rendering(w.primary, &info));
                EXPECT_CALL(w, vertex2, bind_vertex2(w.primary, 0, 1,
                    &w.vertex_a.handle, &zero, nullptr, nullptr));
                EXPECT_CALL(w, item.maintenance6, w.vk.vkCmdBindIndexBuffer(w.primary,
                    VK_NULL_HANDLE, 0, VK_INDEX_TYPE_UINT16));
                EXPECT_CALL(w, item.maintenance6, bind_index2(w.primary, VK_NULL_HANDLE,
                    0, VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT32));
                // Core 1.0 and non-null binds need none of these features.
                EXPECT_CALL(w, true, w.vk.vkCmdBindVertexBuffers(w.primary, 0, 1,
                    &w.vertex_a.handle, &zero));
                EXPECT_CALL(w, true, bind_index2(w.primary, w.index.handle, 0,
                    VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT16));
            }, false);
        std::printf("PASS (fixture) features: %s\n", item.label);
    }

    // Push descriptors need VK_KHR_push_descriptor or pushDescriptor: without
    // either, no push set layout (so no push layout or template) can exist.
    with_world(VK_API_VERSION_1_4, nullptr, 1, images_only,
        [&](World &w, const Descriptors &) {
            VkDescriptorSetLayoutCreateInfo info{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
                VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, 2, push_bindings};
            VkDescriptorSetLayout layout{};
            CHECK(w.vk.vkCreateDescriptorSetLayout(w.api.device, &info, nullptr, &layout) ==
                VK_ERROR_FEATURE_NOT_PRESENT && !layout);
            DEVICE_PROC(w.api, vkGetDescriptorSetLayoutSupport);
            VkDescriptorSetLayoutSupport support{
                VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT, nullptr, VK_TRUE};
            vkGetDescriptorSetLayoutSupport(w.api.device, &info, &support);
            CHECK(support.supported == VK_FALSE);
            DEVICE_PROC(w.api, vkCreateDescriptorUpdateTemplate);
            VkDescriptorUpdateTemplateCreateInfo update{
                VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
            update.descriptorUpdateEntryCount = 2;
            update.pDescriptorUpdateEntries = template_entries;
            update.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS;
            VkDescriptorUpdateTemplate handle{};
            CHECK(vkCreateDescriptorUpdateTemplate(w.api.device, &update, nullptr,
                &handle) == VK_ERROR_FEATURE_NOT_PRESENT && !handle);
            // No feature on a core 1.4 device: rendering and null binds refused.
            DEVICE_PROC(w.api, vkCmdBeginRendering);
            DEVICE_PROC(w.api, vkCmdBindIndexBuffer2);
            VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
            rendering.renderArea = {{0, 0}, {64, 64}};
            rendering.layerCount = 1;
            EXPECT_CALL(w, false, vkCmdBeginRendering(w.primary, &rendering));
            EXPECT_CALL(w, false, vkCmdBindIndexBuffer2(w.primary, VK_NULL_HANDLE, 0,
                VK_WHOLE_SIZE, VK_INDEX_TYPE_UINT16));
        }, false);
    std::puts("PASS (fixture) features: 1.4 device without features (only "
        "VK_KHR_maintenance1) refuses push set layouts, push templates, rendering and "
        "null index buffers");
}

// Every load and store operation value, on devices that differ in what makes
// NONE legal. Load NONE: core 1.4 (the load_store_op_none extensions are not
// offered). Store NONE: core 1.3 or VK_KHR_dynamic_rendering.
static const char *const renderpass2_only[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
    "VK_KHR_maintenance2", "VK_KHR_multiview", "VK_KHR_create_renderpass2"};
static const char *const rendering_extension[] = {VK_KHR_MAINTENANCE1_EXTENSION_NAME,
    "VK_KHR_maintenance2", "VK_KHR_multiview", "VK_KHR_create_renderpass2",
    "VK_KHR_depth_stencil_resolve", "VK_KHR_dynamic_rendering"};

static void test_attachment_operations_by_device()
{
    struct Profile {
        const char *label;
        uint32_t version;
        bool rendering; // dynamicRendering enabled
        uint32_t extension_count;
        const char *const *extensions;
        bool load_none, store_none;
    };
    const Profile profiles[] = {
        {"1.2, VK_KHR_create_renderpass2 only", VK_API_VERSION_1_2, false, 4,
            renderpass2_only, false, false},
        {"1.2, VK_KHR_dynamic_rendering", VK_API_VERSION_1_2, true, 6,
            rendering_extension, false, true},
        {"1.3 core", VK_API_VERSION_1_3, true, 1, images_only, false, true},
        {"1.4 core", VK_API_VERSION_1_4, true, 1, images_only, true, true},
    };
    for (const auto &profile : profiles) {
        Features f;
        f.rendering.dynamicRendering = VK_TRUE;
        with_world(profile.version, profile.rendering ? &f.rendering : nullptr,
            profile.extension_count, profile.extensions,
            [&](World &w, const Descriptors &) {
                const char *const create_name = profile.version >= VK_API_VERSION_1_2
                    ? "vkCreateRenderPass2" : "vkCreateRenderPass2KHR";
                NAMED_PROC(w.api, vkCreateRenderPass2, create, create_name);
                const struct { VkAttachmentLoadOp op; bool legal; } loads[] = {
                    {VK_ATTACHMENT_LOAD_OP_LOAD, true},
                    {VK_ATTACHMENT_LOAD_OP_CLEAR, true},
                    {VK_ATTACHMENT_LOAD_OP_DONT_CARE, true},
                    {VK_ATTACHMENT_LOAD_OP_NONE, profile.load_none}};
                const struct { VkAttachmentStoreOp op; bool legal; } stores[] = {
                    {VK_ATTACHMENT_STORE_OP_STORE, true},
                    {VK_ATTACHMENT_STORE_OP_DONT_CARE, true},
                    {VK_ATTACHMENT_STORE_OP_NONE, profile.store_none}};
                const auto expect = [&](const PassDescription2 &description, bool legal,
                    int member, int value) {
                    VkRenderPass pass{};
                    const VkResult result = create(w.api.device, &description.info,
                        nullptr, &pass);
                    if ((result == VK_SUCCESS) != legal || !pass == legal) {
                        std::printf("%s: member %d value %d returned %d\n",
                            profile.label, member, value, result);
                        CHECK(false);
                    }
                    if (pass) w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);
                };
                // Attachment 0 starts UNDEFINED; give it a layout so LOAD is valid.
                for (const auto &load : loads)
                    for (int member = 0; member < 2; ++member) {
                        PassDescription2 d;
                        d.fill();
                        d.attachments[0].initialLayout =
                            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                        (member ? d.attachments[0].stencilLoadOp
                            : d.attachments[0].loadOp) = load.op;
                        expect(d, load.legal, member, load.op);
                    }
                for (const auto &store : stores)
                    for (int member = 2; member < 4; ++member) {
                        PassDescription2 d;
                        d.fill();
                        (member == 3 ? d.attachments[0].stencilStoreOp
                            : d.attachments[0].storeOp) = store.op;
                        expect(d, store.legal, member, store.op);
                    }
                if (!profile.rendering) return;
                const char *const begin_name = profile.version >= VK_API_VERSION_1_3
                    ? "vkCmdBeginRendering" : "vkCmdBeginRenderingKHR";
                const char *const end_name = profile.version >= VK_API_VERSION_1_3
                    ? "vkCmdEndRendering" : "vkCmdEndRenderingKHR";
                NAMED_PROC(w.api, vkCmdBeginRendering, begin_rendering, begin_name);
                NAMED_PROC(w.api, vkCmdEndRendering, end_rendering, end_name);
                VkRenderingAttachmentInfo color{
                    VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
                color.imageView = w.color_a.view;
                color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
                info.renderArea = {{0, 0}, {64, 64}};
                info.layerCount = 1;
                info.colorAttachmentCount = 1;
                info.pColorAttachments = &color;
                const auto record = [&] {
                    begin_rendering(w.primary, &info);
                    if (!osvgpu_vulkan_fixture_recording_rejected(w.primary))
                        end_rendering(w.primary);
                };
                for (const auto &load : loads) {
                    color.loadOp = load.op;
                    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                    EXPECT_CALL(w, load.legal, record());
                }
                for (const auto &store : stores) {
                    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                    color.storeOp = store.op;
                    EXPECT_CALL(w, store.legal, record());
                }
            }, false);
        std::printf("PASS (fixture) attachment operations: %s accepts load NONE=%d "
            "store NONE=%d and every 1.0 value\n", profile.label, profile.load_none,
            profile.store_none);
    }
}

// The update-after-bind layout and pool flags exist from 1.2 (the fixture does
// not offer VK_EXT_descriptor_indexing).
static void test_update_after_bind_by_device()
{
    for (const uint32_t version : {VK_API_VERSION_1_1, VK_API_VERSION_1_2}) {
        const bool core12 = version >= VK_API_VERSION_1_2;
        Api api;
        make_instance(api, version);
        api.device = make_device(api, nullptr, 0, nullptr);
        DEVICE_PROC(api, vkCreateDescriptorSetLayout);
        DEVICE_PROC(api, vkDestroyDescriptorSetLayout);
        DEVICE_PROC(api, vkCreateDescriptorPool);
        DEVICE_PROC(api, vkDestroyDescriptorPool);
        DEVICE_PROC(api, vkGetDescriptorSetLayoutSupport);
        const VkDescriptorSetLayoutBinding one{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
            VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        const VkDescriptorSetLayoutCreateInfo layout_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr,
            VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, 1, &one};
        VkDescriptorSetLayoutSupport support{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_SUPPORT};
        support.supported = 0x7777;
        vkGetDescriptorSetLayoutSupport(api.device, &layout_info, &support);
        CHECK(support.supported == (core12 ? VK_TRUE : VK_FALSE));
        VkDescriptorSetLayout layout{};
        const VkResult made = vkCreateDescriptorSetLayout(api.device, &layout_info,
            nullptr, &layout);
        CHECK((made == VK_SUCCESS) == core12 && !layout == !core12);
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
        VkDescriptorPoolCreateInfo pool_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool_info.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        pool_info.maxSets = 1;
        pool_info.poolSizeCount = 1;
        pool_info.pPoolSizes = &size;
        VkDescriptorPool pool{};
        const VkResult pooled = vkCreateDescriptorPool(api.device, &pool_info, nullptr,
            &pool);
        CHECK((pooled == VK_SUCCESS) == core12 && !pool == !core12);
        if (layout) vkDestroyDescriptorSetLayout(api.device, layout, nullptr);
        if (pool) vkDestroyDescriptorPool(api.device, pool, nullptr);
        destroy_test_device(api);
        destroy_instance(api);
    }
    std::puts("PASS (fixture) update-after-bind layout and pool flags: accepted on a "
        "1.2 device, refused on a 1.1 device");
}

// A 1.4 device that enables everything through core feature structures, with no
// extension that provides a command under test: each core 1.1-1.4 name of this
// group records.
static void test_core_names_by_features()
{
    VkPhysicalDeviceVulkan14Features v14{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES};
    v14.maintenance5 = v14.maintenance6 = v14.pushDescriptor = VK_TRUE;
    VkPhysicalDeviceVulkan13Features v13{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &v14};
    v13.dynamicRendering = VK_TRUE;
    with_world(VK_API_VERSION_1_4, &v13, 1, images_only,
        [&](World &w, const Descriptors &d) {
            test_template_core_names(w);
            const PassObjects objects = make_pass_objects(w, true);
            const VkDescriptorUpdateTemplate push_template =
                make_push_template(w, d, VK_PIPELINE_BIND_POINT_GRAPHICS);
            const VkClearValue clears[3]{};
            const VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                nullptr, objects.pass, objects.framebuffer, {{0, 0}, {64, 64}}, 3, clears};
            DEVICE_PROC(w.api, vkCmdBeginRenderPass2);
            DEVICE_PROC(w.api, vkCmdNextSubpass2);
            DEVICE_PROC(w.api, vkCmdEndRenderPass2);
            DEVICE_PROC(w.api, vkCmdBeginRendering);
            DEVICE_PROC(w.api, vkCmdEndRendering);
            DEVICE_PROC(w.api, vkCmdBindVertexBuffers2);
            DEVICE_PROC(w.api, vkCmdBindIndexBuffer2);
            DEVICE_PROC(w.api, vkCmdBindDescriptorSets2);
            DEVICE_PROC(w.api, vkCmdPushConstants2);
            DEVICE_PROC(w.api, vkCmdPushDescriptorSet);
            DEVICE_PROC(w.api, vkCmdPushDescriptorSet2);
            DEVICE_PROC(w.api, vkCmdPushDescriptorSetWithTemplate);
            DEVICE_PROC(w.api, vkCmdPushDescriptorSetWithTemplate2);
            CHECK(!w.api.gdpa(w.api.device, "vkCmdBeginRenderingKHR") &&
                !w.api.gdpa(w.api.device, "vkCmdPushDescriptorSetKHR"));
            begin(w, w.primary);
            const VkSubpassBeginInfo subpass{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO,
                nullptr, VK_SUBPASS_CONTENTS_INLINE};
            const VkSubpassEndInfo subpass_end{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
            vkCmdBeginRenderPass2(w.primary, &pass, &subpass);
            vkCmdNextSubpass2(w.primary, &subpass, &subpass_end);
            vkCmdEndRenderPass2(w.primary, &subpass_end);
            VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
            rendering.renderArea = {{0, 0}, {64, 64}};
            rendering.layerCount = 1;
            vkCmdBeginRendering(w.primary, &rendering);
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers2(w.primary, 0, 1, &w.vertex_a.handle, &zero, nullptr,
                nullptr);
            vkCmdBindIndexBuffer2(w.primary, w.index.handle, 0, VK_WHOLE_SIZE,
                VK_INDEX_TYPE_UINT16);
            vkCmdBindIndexBuffer2(w.primary, VK_NULL_HANDLE, 0, VK_WHOLE_SIZE,
                VK_INDEX_TYPE_UINT16);
            const uint32_t offsets[3] = {0, 0, 0}, word = 1;
            const VkBindDescriptorSetsInfo sets{
                VK_STRUCTURE_TYPE_BIND_DESCRIPTOR_SETS_INFO, nullptr,
                VK_SHADER_STAGE_FRAGMENT_BIT, d.layout, 0, 1, &d.sets[0], 3, offsets};
            vkCmdBindDescriptorSets2(w.primary, &sets);
            const VkPushConstantsInfo constants{VK_STRUCTURE_TYPE_PUSH_CONSTANTS_INFO,
                nullptr, d.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &word};
            vkCmdPushConstants2(w.primary, &constants);
            const VkDescriptorBufferInfo buffer{w.uniform.handle, 256, 64};
            const VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                nullptr, VK_NULL_HANDLE, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
                nullptr, &buffer, nullptr};
            vkCmdPushDescriptorSet(w.primary, VK_PIPELINE_BIND_POINT_GRAPHICS, d.layout,
                1, 1, &write);
            const VkPushDescriptorSetInfo push{
                VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_INFO, nullptr,
                VK_SHADER_STAGE_FRAGMENT_BIT, d.layout, 1, 1, &write};
            vkCmdPushDescriptorSet2(w.primary, &push);
            const TemplateData data = make_template_data(w, 512);
            vkCmdPushDescriptorSetWithTemplate(w.primary, push_template, d.layout, 1,
                &data);
            const VkPushDescriptorSetWithTemplateInfo with_template{
                VK_STRUCTURE_TYPE_PUSH_DESCRIPTOR_SET_WITH_TEMPLATE_INFO, nullptr,
                push_template, d.layout, 1, &data};
            vkCmdPushDescriptorSetWithTemplate2(w.primary, &with_template);
            vkCmdEndRendering(w.primary);
            CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 6);
            finish(w, w.primary);
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
            DEVICE_PROC(w.api, vkDestroyDescriptorUpdateTemplate);
            vkDestroyDescriptorUpdateTemplate(w.api.device, push_template, nullptr);
            w.vk.vkDestroyFramebuffer(w.api.device, objects.framebuffer, nullptr);
            w.vk.vkDestroyRenderPass(w.api.device, objects.pass, nullptr);
        }, true);
    std::puts("PASS (fixture) core 1.1-1.4 names on a 1.4 device enabled by "
        "VkPhysicalDeviceVulkan13Features and VkPhysicalDeviceVulkan14Features, with "
        "no extension that provides one of them");
}

// On a capable adapter the WDDM graphics path (vulkan/spirv_graphics.inc) has
// its own begin/next/end render pass and vertex binding. Device and instance lookup
// must both give those precedence over the general recorders, the other
// recorders must stay, and the path's recording must pass the admission gate.
static void test_graphics_path_precedence()
{
    const char *const replaced[] = {"vkCmdBeginRenderPass", "vkCmdEndRenderPass",
        "vkCmdBindVertexBuffers", "vkCmdNextSubpass"};
    const char *const kept[] = {"vkCmdBindDescriptorSets", "vkCmdPushConstants"};
    PFN_vkVoidFunction recorder[4]{};
    PFN_vkVoidFunction other[2]{};
    PFN_vkVoidFunction index_recorder = nullptr, index_graphics = nullptr;
    // The first profile has no graphics path and yields the general recorders.
    // The graphics path takes vkCmdBindIndexBuffer only where the adapter has
    // both the extended and the indexed capability (the ICD ignores indexed
    // without extended).
    struct Adapter { const char *label; bool graphics; uint32_t capabilities; bool indexed; };
    const Adapter adapters[] = {
        {"transfer only", false, 0, false},
        {"graphics, no further capability", true, 0, false},
        {"graphics, extended, not indexed", true,
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED, false},
        {"graphics, indexed bit without extended", true,
            OSVGPU_UMD_FEATURE2_SPIRV_INDEXED, false},
        {"graphics, extended and indexed", true,
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_INDEXED, true},
        {"graphics, extended, indexed and attachment work", true,
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
            OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK, true},
        // The graphics path also resolves vkCmdBindDescriptorSets here; it is
        // the same recorder, so the pointer must not differ between adapters.
        {"graphics, all of the above and graphics uniforms", true,
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
            OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
            OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM, true},
    };
    for (const auto &adapter : adapters) {
        const bool graphics = adapter.graphics;
        fixture::spirv_render_pass = graphics;
        fixture::spirv_capabilities = adapter.capabilities;
        World w;
        make_instance(w.api, VK_API_VERSION_1_0);
        const char *const maintenance1 = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
        w.api.device = make_device(w.api, nullptr, 1, &maintenance1);
        for (int i = 0; i < 4; ++i) {
            const PFN_vkVoidFunction device = w.api.gdpa(w.api.device, replaced[i]);
            CHECK(device && w.api.gipa(w.api.instance, replaced[i]) == device);
            if (!graphics) recorder[i] = device;
            else CHECK(device != recorder[i]);
        }
        for (int i = 0; i < 2; ++i) {
            const PFN_vkVoidFunction device = w.api.gdpa(w.api.device, kept[i]);
            CHECK(device && w.api.gipa(w.api.instance, kept[i]) == device);
            if (!graphics) other[i] = device;
            else CHECK(device == other[i]);
        }
        CHECK(!!w.api.gdpa(w.api.device, "vkCmdDraw") == graphics);
        CHECK(!!w.api.gdpa(w.api.device, "vkCmdDrawIndexed") == adapter.indexed);
        CHECK(!!w.api.gipa(w.api.instance, "vkCmdDrawIndexed") == adapter.indexed);
        {
            const PFN_vkVoidFunction device =
                w.api.gdpa(w.api.device, "vkCmdBindIndexBuffer");
            CHECK(device &&
                w.api.gipa(w.api.instance, "vkCmdBindIndexBuffer") == device);
            if (!graphics) index_recorder = device;
            else if (!adapter.indexed) CHECK(device == index_recorder);
            else {
                CHECK(device != index_recorder);
                if (!index_graphics) index_graphics = device;
                CHECK(device == index_graphics);
            }
        }
        if (graphics) {
            unsigned missing = 0;
#define LOAD(name) \
    w.vk.name = reinterpret_cast<PFN_##name>(w.api.gdpa(w.api.device, #name)); \
    if (!w.vk.name) { std::printf("missing device command %s\n", #name); ++missing; }
            DEVICE_FUNCTIONS(LOAD)
#undef LOAD
            CHECK(!missing);
            VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            image_info.imageType = VK_IMAGE_TYPE_2D;
            image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
            image_info.extent = {32, 24, 1};
            image_info.mipLevels = image_info.arrayLayers = 1;
            image_info.samples = VK_SAMPLE_COUNT_1_BIT;
            image_info.tiling = VK_IMAGE_TILING_LINEAR;
            image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
            Image target{};
            CHECK(w.vk.vkCreateImage(w.api.device, &image_info, nullptr,
                &target.handle) == VK_SUCCESS);
            VkMemoryRequirements requirements{};
            w.vk.vkGetImageMemoryRequirements(w.api.device, target.handle, &requirements);
            VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
            allocate.allocationSize = requirements.size;
            CHECK(w.vk.vkAllocateMemory(w.api.device, &allocate, nullptr,
                &target.memory) == VK_SUCCESS);
            CHECK(w.vk.vkBindImageMemory(w.api.device, target.handle, target.memory, 0) ==
                VK_SUCCESS);
            VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            view.image = target.handle;
            view.viewType = VK_IMAGE_VIEW_TYPE_2D;
            view.format = image_info.format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            CHECK(w.vk.vkCreateImageView(w.api.device, &view, nullptr, &target.view) ==
                VK_SUCCESS);
            const VkAttachmentDescription attachment{0, image_info.format,
                VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
                VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
            const VkAttachmentReference color{0,
                VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &color;
            VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            pass_info.attachmentCount = 1;
            pass_info.pAttachments = &attachment;
            pass_info.subpassCount = 1;
            pass_info.pSubpasses = &subpass;
            VkRenderPass pass{};
            CHECK(w.vk.vkCreateRenderPass(w.api.device, &pass_info, nullptr, &pass) ==
                VK_SUCCESS);
            VkFramebufferCreateInfo framebuffer_info{
                VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
            framebuffer_info.renderPass = pass;
            framebuffer_info.attachmentCount = 1;
            framebuffer_info.pAttachments = &target.view;
            framebuffer_info.width = 32;
            framebuffer_info.height = 24;
            framebuffer_info.layers = 1;
            VkFramebuffer framebuffer{};
            CHECK(w.vk.vkCreateFramebuffer(w.api.device, &framebuffer_info, nullptr,
                &framebuffer) == VK_SUCCESS);
            VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
            pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            CHECK(w.vk.vkCreateCommandPool(w.api.device, &pool, nullptr, &w.pool) ==
                VK_SUCCESS);
            VkCommandBufferAllocateInfo buffers{
                VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, w.pool,
                VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
            CHECK(w.vk.vkAllocateCommandBuffers(w.api.device, &buffers, &w.primary) ==
                VK_SUCCESS);
            // The resolved index bind records into its own path: the general
            // recorder stores draw state, the indexed graphics path does not.
            const Buffer indices = make_buffer(w, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
            begin(w, w.primary);
            w.vk.vkCmdBindIndexBuffer(w.primary, indices.handle, 4, VK_INDEX_TYPE_UINT16);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            const osvgpu_draw_state *bound = osvgpu_vulkan_fixture_draw_state(w.primary);
            if (adapter.indexed) CHECK(!bound);
            else CHECK(bound && bound->index_valid &&
                bound->index.buffer == indices.handle && bound->index.offset == 4);
            finish(w, w.primary);
            CHECK(w.vk.vkResetCommandBuffer(w.primary, 0) == VK_SUCCESS);
            begin(w, w.primary);
            const VkClearValue clear{};
            const VkRenderPassBeginInfo begin_pass{
                VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr, pass, framebuffer,
                {{0, 0}, {32, 24}}, 1, &clear};
            w.vk.vkCmdBeginRenderPass(w.primary, &begin_pass, VK_SUBPASS_CONTENTS_INLINE);
            w.vk.vkCmdEndRenderPass(w.primary);
            CHECK(!osvgpu_vulkan_fixture_draw_state(w.primary)); // its own tracking
            // One clear of the empty pass; with attachment work, also the two
            // layout transitions.
            CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) ==
                ((adapter.capabilities & OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK)
                    ? 3u : 1u));
            finish(w, w.primary);
            w.vk.vkDestroyCommandPool(w.api.device, w.pool, nullptr);
            w.vk.vkDestroyFramebuffer(w.api.device, framebuffer, nullptr);
            w.vk.vkDestroyRenderPass(w.api.device, pass, nullptr);
            destroy_image(w, target);
            destroy_buffer(w, indices);
        }
        destroy_test_device(w.api);
        destroy_instance(w.api);
        std::printf("PASS (fixture) lookup precedence: %s: index bind and indexed draw "
            "from the graphics path=%d (device and instance lookup)\n", adapter.label,
            adapter.indexed);
    }
    fixture::spirv_render_pass = false;
    fixture::spirv_capabilities = 0;
    std::puts("PASS (fixture) graphics-capable adapters: the WDDM graphics path keeps "
        "its begin/next/end render pass and vertex binding at device and instance lookup, "
        "and its index binding where indexed; 2 other recorders unchanged, one empty "
        "pass records");
}

// NOT conformance evidence. vkDestroyDevice with a live command pool breaks
// VUID-vkDestroyDevice-device-05137. This only checks that the driver's
// fallback releases the application allocations of what the caller leaked. No
// command's claim rests on it; the release paths above are the evidence.
static void test_robustness_leaked_pool()
{
    Api api;
    make_instance(api, VK_API_VERSION_1_4, true);
    api.device = make_device(api, nullptr, 0, nullptr);
    DEVICE_PROC(api, vkCreateCommandPool);
    DEVICE_PROC(api, vkAllocateCommandBuffers);
    DEVICE_PROC(api, vkBeginCommandBuffer);
    DEVICE_PROC(api, vkCmdSetLineWidth);
    DEVICE_PROC(api, vkDestroyDevice);
    Tracker tracker;
    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    CHECK(vkCreateCommandPool(api.device, &pool_info, &tracker.callbacks, &pool) ==
        VK_SUCCESS);
    const VkCommandBufferAllocateInfo allocate{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer buffer{};
    CHECK(vkAllocateCommandBuffers(api.device, &allocate, &buffer) == VK_SUCCESS);
    const VkCommandBufferBeginInfo begin_info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(buffer, &begin_info) == VK_SUCCESS);
    vkCmdSetLineWidth(buffer, 1.0f);
    osvgpu_vulkan_fixture_cmd_begin_label(buffer, &probe_label);
    CHECK(tracker.live >= 4);
    CHECK(osvgpu_vulkan_fixture_live_children(api.device) == 1); // the pool
    vkDestroyDevice(api.device, nullptr); // deliberately invalid
    CHECK(tracker.live == 0);
    destroy_instance(api);
    std::puts("ROBUSTNESS ONLY (deliberately invalid teardown, not evidence for any "
        "command): vkDestroyDevice with a live command pool released its application "
        "allocations");
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_create_msaa_image(
    VkDevice, const VkImageCreateInfo *, VkImage *);

static int test_msaa_image_storage()
{
    fixture::spirv_render_pass = true;
    Api api;
    make_instance(api, VK_API_VERSION_1_0, true);
    api.device = make_device(api, nullptr, 0, nullptr);
    DEVICE_PROC(api, vkCreateImage);
    DEVICE_PROC(api, vkDestroyImage);
    DEVICE_PROC(api, vkGetImageMemoryRequirements);
    DEVICE_PROC(api, vkAllocateMemory);
    DEVICE_PROC(api, vkFreeMemory);
    DEVICE_PROC(api, vkMapMemory);
    DEVICE_PROC(api, vkUnmapMemory);
    DEVICE_PROC(api, vkBindImageMemory);
    INSTANCE_PROC(api, vkGetPhysicalDeviceImageFormatProperties);
    INSTANCE_PROC(api, vkGetPhysicalDeviceProperties);

    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {31, 23, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_4_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

    VkPhysicalDeviceProperties physical{};
    vkGetPhysicalDeviceProperties(api.physical, &physical);
    CHECK(physical.limits.framebufferColorSampleCounts == VK_SAMPLE_COUNT_1_BIT);
    VkImageFormatProperties format{};
    CHECK(vkGetPhysicalDeviceImageFormatProperties(api.physical, info.format,
        info.imageType, info.tiling, info.usage, 0, &format) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    CHECK(vkGetPhysicalDeviceImageFormatProperties(api.physical, info.format,
        info.imageType, VK_IMAGE_TILING_LINEAR, info.usage, 0, &format) == VK_SUCCESS);
    CHECK(format.sampleCounts == VK_SAMPLE_COUNT_1_BIT);
    CHECK(api.gdpa(api.device, "vkCmdResolveImage"));
    CHECK(!api.gdpa(api.device, "vkCmdResolveImage2"));
    CHECK(!api.gdpa(api.device, "vkCmdResolveImage2KHR"));

    VkImage image{};
    CHECK(vkCreateImage(api.device, &info, nullptr, &image) == VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK(!image);
    auto invalid = info;
    invalid.tiling = VK_IMAGE_TILING_LINEAR;
    CHECK(osvgpu_vulkan_fixture_create_msaa_image(api.device, &invalid, &image) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !image);
    invalid = info;
    invalid.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    CHECK(osvgpu_vulkan_fixture_create_msaa_image(api.device, &invalid, &image) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !image);

    CHECK(osvgpu_vulkan_fixture_create_msaa_image(api.device, &info, &image) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(api.device, image, &requirements);
    CHECK(requirements.size == 12288 && requirements.alignment == 4096 &&
        requirements.memoryTypeBits == 1);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size + requirements.alignment;
    VkDeviceMemory memory{};
    CHECK(vkAllocateMemory(api.device, &allocate, nullptr, &memory) == VK_SUCCESS);
    void *mapped{};
    CHECK(vkMapMemory(api.device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    const long before = fixture::live_allocations;
    CHECK(vkBindImageMemory(api.device, image, memory, 1) == VK_ERROR_MEMORY_MAP_FAILED);
    CHECK(vkBindImageMemory(api.device, image, memory, 8192) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(fixture::live_allocations == before && !fixture::msaa_backing);

    fixture::fail_msaa_allocation = true;
    CHECK(vkBindImageMemory(api.device, image, memory, 4096) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    CHECK(fixture::live_allocations == before);
    fixture::fail_msaa_allocation = false;
    CHECK(vkBindImageMemory(api.device, image, memory, 4096) == VK_SUCCESS);
    CHECK(fixture::live_allocations == before + 1);
    const auto &desc = fixture::msaa_allocation;
    CHECK(desc.flags == OSVGPU_UMD_RESOURCE_RGBA8_4X &&
        desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM &&
        desc.width == 31 && desc.height == 23 && desc.pitch == 256 &&
        desc.allocation_bytes == requirements.size);
    CHECK(fixture::msaa_backing == static_cast<unsigned char *>(mapped) + 4096 &&
        desc.user_address == reinterpret_cast<uintptr_t>(fixture::msaa_backing));
    CHECK(vkBindImageMemory(api.device, image, memory, 0) == VK_ERROR_MEMORY_MAP_FAILED);
    vkUnmapMemory(api.device, memory);
    vkDestroyImage(api.device, image, nullptr);
    CHECK(fixture::live_allocations == before);
    vkFreeMemory(api.device, memory, nullptr);
    destroy_test_device(api);
    destroy_instance(api);
    std::puts("PASS RGBA8 4x image requirements, tiled WDDM binding, retry, teardown and public gates");
    return 0;
}

extern "C" VKAPI_ATTR VkResult VKAPI_CALL osvgpu_vulkan_fixture_create_resolve_destination(
    VkDevice, const VkImageCreateInfo *, VkImage *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_resolve_image(
    VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t,
    const VkImageResolve *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_resolve_image2(
    VkCommandBuffer, const VkResolveImageInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_resolve_image2_khr(
    VkCommandBuffer, const VkResolveImageInfo2KHR *);

static int test_image_resolve()
{
    fixture::spirv_render_pass = true;
    fixture::spirv_capabilities = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED;
    fixture::trace_resolve = true;
    const long initial_allocations = fixture::live_allocations;
    World w;
    make_instance(w.api, VK_API_VERSION_1_0, true);
    const char *maintenance = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    make_world(w, make_device(w.api, nullptr, 1, &maintenance));
    DEVICE_PROC(w.api, vkCmdPipelineBarrier);
    DEVICE_PROC(w.api, vkCmdCopyImageToBuffer);
    const auto public_resolve = reinterpret_cast<PFN_vkCmdResolveImage>(
        w.api.gdpa(w.api.device, "vkCmdResolveImage"));
    CHECK(public_resolve && !w.api.gdpa(w.api.device, "vkCmdResolveImage2") &&
        !w.api.gdpa(w.api.device, "vkCmdResolveImage2KHR"));

    const auto device = w.api.device;
    auto buffer = w.primary;
    VkImageCreateInfo create{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    create.imageType = VK_IMAGE_TYPE_2D;
    create.format = VK_FORMAT_R8G8B8A8_UNORM;
    create.extent = {31, 23, 1};
    create.mipLevels = create.arrayLayers = 1;
    create.samples = VK_SAMPLE_COUNT_4_BIT;
    create.tiling = VK_IMAGE_TILING_OPTIMAL;
    create.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    Image source{}, destination{};
    CHECK(w.vk.vkCreateImage(device, &create, nullptr, &source.handle) ==
        VK_ERROR_FEATURE_NOT_PRESENT);
    CHECK(osvgpu_vulkan_fixture_create_msaa_image(device, &create, &source.handle) == VK_SUCCESS);
    create.extent = {33, 24, 1};
    create.samples = VK_SAMPLE_COUNT_1_BIT;
    create.tiling = VK_IMAGE_TILING_LINEAR;
    create.usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImage public_transfer{};
    CHECK(w.vk.vkCreateImage(device, &create, nullptr, &public_transfer) == VK_SUCCESS);
    w.vk.vkDestroyImage(device, public_transfer, nullptr);
    CHECK(osvgpu_vulkan_fixture_create_resolve_destination(device, &create,
        &destination.handle) == VK_SUCCESS);
    const auto bind = [&](Image &image) {
        VkMemoryRequirements requirements{};
        w.vk.vkGetImageMemoryRequirements(device, image.handle, &requirements);
        VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        allocate.allocationSize = requirements.size;
        CHECK(w.vk.vkAllocateMemory(device, &allocate, nullptr, &image.memory) == VK_SUCCESS);
        CHECK(w.vk.vkBindImageMemory(device, image.handle, image.memory, 0) == VK_SUCCESS);
    };
    bind(source);

    const VkImageSubresourceLayers color{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    const VkImageResolve region{color, {3, 5, 0}, color, {9, 7, 0}, {18, 12, 1}};
    constexpr auto src_layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    constexpr auto dst_layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    // The public command records the same resolve as the fixture export.
    begin(w, buffer);
    public_resolve(buffer, source.handle, src_layout, destination.handle, dst_layout, 1, &region);
    CHECK(w.vk.vkEndCommandBuffer(buffer) == VK_SUCCESS);
    const auto transition = [&](VkImage image, VkImageLayout old_layout, VkImageLayout new_layout,
        VkAccessFlags src, VkAccessFlags dst) {
        VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        barrier.srcAccessMask = src;
        barrier.dstAccessMask = dst;
        barrier.oldLayout = old_layout;
        barrier.newLayout = new_layout;
        barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = image;
        barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdPipelineBarrier(buffer, src ? VK_PIPELINE_STAGE_TRANSFER_BIT :
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0,
            0, nullptr, 0, nullptr, 1, &barrier);
    };
    const auto legacy = [&](const VkImageResolve &r) {
        osvgpu_vulkan_fixture_cmd_resolve_image(buffer, source.handle, src_layout,
            destination.handle, dst_layout, 1, &r);
    };
    const auto reject_submit = [&] {
        finish(w, buffer);
        CHECK(submit(w, buffer) == VK_ERROR_INITIALIZATION_FAILED && !fixture::resolves);
    };

    begin(w, buffer);
    legacy(region);
    reject_submit(); // Unbound destination.
    VkImage alias{};
    CHECK(osvgpu_vulkan_fixture_create_resolve_destination(device, &create, &alias) == VK_SUCCESS);
    CHECK(w.vk.vkBindImageMemory(device, alias, source.memory, 0) == VK_SUCCESS);
    begin(w, buffer);
    transition(source.handle, VK_IMAGE_LAYOUT_UNDEFINED, src_layout, 0, VK_ACCESS_TRANSFER_READ_BIT);
    transition(alias, VK_IMAGE_LAYOUT_UNDEFINED, dst_layout, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    osvgpu_vulkan_fixture_cmd_resolve_image(buffer, source.handle, src_layout, alias,
        dst_layout, 1, &region);
    reject_submit(); // Overlapping bindings.
    begin(w, buffer);
    osvgpu_vulkan_fixture_cmd_resolve_image(buffer, source.handle, src_layout, alias,
        dst_layout, 1, &region);
    w.vk.vkDestroyImage(device, alias, nullptr);
    reject_submit(); // Destroyed image in a recorded resolve.
    bind(destination);
    begin(w, buffer);
    legacy(region);
    reject_submit(); // Missing layout transitions.
    for (auto invalid : {0, 1, 2}) {
        auto bad = region;
        if (invalid == 0) bad.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        if (invalid == 1) bad.dstSubresource.baseArrayLayer = 1;
        if (invalid == 2) bad.dstOffset.x = 16;
        begin(w, buffer);
        legacy(bad);
        CHECK(w.vk.vkEndCommandBuffer(buffer) == VK_ERROR_INITIALIZATION_FAILED);
    }

    VkImageResolve2 regions[2] = {{VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2, nullptr,
        color, {1, 2, 0}, color, {2, 3, 0}, {4, 5, 1}}, {VK_STRUCTURE_TYPE_IMAGE_RESOLVE_2,
        nullptr, color, {6, 7, 0}, color, {7, 8, 0}, {5, 6, 1}}};
    VkResolveImageInfo2 info{VK_STRUCTURE_TYPE_RESOLVE_IMAGE_INFO_2, nullptr,
        source.handle, src_layout, destination.handle, dst_layout, 2, regions};
    begin(w, buffer);
    regions[1].pNext = &regions[0];
    osvgpu_vulkan_fixture_cmd_resolve_image2_khr(buffer, &info);
    CHECK(w.vk.vkEndCommandBuffer(buffer) == VK_ERROR_INITIALIZATION_FAILED);
    regions[1].pNext = nullptr;

    begin(w, buffer);
    transition(source.handle, VK_IMAGE_LAYOUT_UNDEFINED, src_layout, 0, VK_ACCESS_TRANSFER_READ_BIT);
    transition(destination.handle, VK_IMAGE_LAYOUT_UNDEFINED, dst_layout, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
    legacy(region);
    osvgpu_vulkan_fixture_cmd_resolve_image2(buffer, &info);
    info.regionCount = 1;
    osvgpu_vulkan_fixture_cmd_resolve_image2_khr(buffer, &info);
    regions[0].dstOffset.x = -1; // Recorded region data must be independent of the caller.
    transition(destination.handle, dst_layout, src_layout,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    const VkBufferImageCopy copy{0, 0, 0, color, {2, 3, 0}, {4, 5, 1}};
    vkCmdCopyImageToBuffer(buffer, destination.handle, src_layout, w.plain.handle, 1, &copy);
    finish(w, buffer);
    CHECK(submit(w, buffer) == VK_SUCCESS);
    CHECK(fixture::resolves == 4 && fixture::completions == 4 && fixture::readbacks == 1);

    // vkCmdResolveImage into a linear transfer image: the miniport resolves into
    // a scratch attachment of the destination's extent, and the driver copies
    // exactly the region into the image's memory.
    {
        DEVICE_PROC(w.api, vkMapMemory);
        DEVICE_PROC(w.api, vkUnmapMemory);
        DEVICE_PROC(w.api, vkGetImageSubresourceLayout);
        Image staged{};
        CHECK(w.vk.vkCreateImage(device, &create, nullptr, &staged.handle) == VK_SUCCESS);
        bind(staged);
        void *mapped = nullptr;
        CHECK(vkMapMemory(device, staged.memory, 0, VK_WHOLE_SIZE, 0, &mapped) ==
            VK_SUCCESS);
        VkSubresourceLayout subresource{};
        const VkImageSubresource base{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
        vkGetImageSubresourceLayout(device, staged.handle, &base, &subresource);
        auto *pixels = static_cast<unsigned char *>(mapped) + subresource.offset;
        std::memset(pixels, 0x5a, static_cast<size_t>(subresource.rowPitch) * 24);
        begin(w, buffer);
        transition(source.handle, src_layout, src_layout, 0, VK_ACCESS_TRANSFER_READ_BIT);
        transition(staged.handle, VK_IMAGE_LAYOUT_UNDEFINED, dst_layout, 0,
            VK_ACCESS_TRANSFER_WRITE_BIT);
        public_resolve(buffer, source.handle, src_layout, staged.handle, dst_layout, 1,
            &region);
        finish(w, buffer);
        const long before = fixture::live_allocations;
        const auto attachment = fixture::destination_allocation;
        const void *attachment_backing = fixture::destination_backing;
        fixture::write_resolve_pattern = true;
        CHECK(submit(w, buffer) == VK_SUCCESS);
        fixture::write_resolve_pattern = false;
        CHECK(fixture::resolves == 5 && fixture::completions == 5 && fixture::readbacks == 2);
        CHECK(fixture::live_allocations == before); // the scratch is released
        CHECK(fixture::destination_allocation != attachment); // the scratch was used
        fixture::destination_allocation = attachment;
        fixture::destination_backing = attachment_backing;
        unsigned wrong = 0;
        for (uint32_t y = 0; y < 24; ++y)
            for (uint32_t x = 0; x < 33; ++x)
                for (uint32_t c = 0; c < 4; ++c) {
                    const bool inside = x >= 9 && x < 27 && y >= 7 && y < 19;
                    wrong += pixels[y * subresource.rowPitch + x * 4 + c] !=
                        (inside ? fixture::resolve_pattern(x, y, c) : 0x5a);
                }
        CHECK(!wrong);
        vkUnmapMemory(device, staged.memory);
        w.vk.vkDestroyImage(device, staged.handle, nullptr);
        w.vk.vkFreeMemory(device, staged.memory, nullptr);
    }

    // A transport failure stops the stream before a dependent readback.
    begin(w, buffer);
    transition(destination.handle, src_layout, dst_layout,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT);
    legacy(region);
    transition(destination.handle, dst_layout, src_layout,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    vkCmdCopyImageToBuffer(buffer, destination.handle, src_layout, w.plain.handle, 1, &copy);
    finish(w, buffer);
    fixture::fail_resolve_signal = true;
    CHECK(submit(w, buffer) == VK_ERROR_DEVICE_LOST);
    CHECK(fixture::resolves == 6 && fixture::completions == 5 && fixture::readbacks == 2);
    CHECK(submit(w, buffer) == VK_ERROR_DEVICE_LOST);

    w.vk.vkDestroyImage(device, destination.handle, nullptr);
    w.vk.vkDestroyImage(device, source.handle, nullptr);
    w.vk.vkFreeMemory(device, destination.memory, nullptr);
    w.vk.vkFreeMemory(device, source.memory, nullptr);
    destroy_world(w, initial_allocations);
    destroy_instance(w.api);
    std::puts("PASS private resolve aliases, validation, FIFO completion, readback and device loss");
    return 0;
}

// The command pool and primary of a world without its other objects.
static void make_command_world(World &w, VkDevice device)
{
    w.api.device = device;
    unsigned missing = 0;
#define LOAD(name) \
    w.vk.name = reinterpret_cast<PFN_##name>(w.api.gdpa(w.api.device, #name)); \
    if (!w.vk.name) { std::printf("missing device command %s\n", #name); ++missing; }
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    CHECK(!missing);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    CHECK(w.vk.vkCreateCommandPool(device, &pool, &w.pool_tracker.callbacks, &w.pool) ==
        VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = w.pool;
    allocate.commandBufferCount = 1;
    CHECK(w.vk.vkAllocateCommandBuffers(device, &allocate, &w.primary) == VK_SUCCESS);
}

// A bound optimal RGBA8 image with a colour view.
static Image make_color_image(World &w, VkImageUsageFlags usage, VkSampleCountFlagBits samples)
{
    Image item{};
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {image_extent, image_extent, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    CHECK(w.vk.vkCreateImage(w.api.device, &info, nullptr, &item.handle) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    w.vk.vkGetImageMemoryRequirements(w.api.device, item.handle, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    CHECK(w.vk.vkAllocateMemory(w.api.device, &allocate, nullptr, &item.memory) == VK_SUCCESS);
    CHECK(w.vk.vkBindImageMemory(w.api.device, item.handle, item.memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = item.handle;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = VK_FORMAT_R8G8B8A8_UNORM;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    CHECK(w.vk.vkCreateImageView(w.api.device, &view, nullptr, &item.view) == VK_SUCCESS);
    return item;
}

// Color 4x: nothing is reported or created without the miniport's bit 5, and the
// recorded pass has the clear, partial clear and subpass resolve with it.
static void test_msaa_color_capabilities()
{
    fixture::spirv_render_pass = true;
    fixture::spirv_capabilities = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT |
        OSVGPU_UMD_FEATURE2_D16_READBACK;
    constexpr VkImageUsageFlags usage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    const uint32_t cases[] = {0, OSVGPU_UMD_FEATURE3_D16_MSAA4,
        OSVGPU_UMD_FEATURE3_RGBA8_MSAA4,
        OSVGPU_UMD_FEATURE3_D16_MSAA4 | OSVGPU_UMD_FEATURE3_RGBA8_MSAA4};
    for (unsigned mode = 0; mode < 4; ++mode) {
        const bool on = mode == 3;
        fixture::resolve_capabilities = cases[mode];
        World w;
        make_instance(w.api, VK_API_VERSION_1_0);
        INSTANCE_PROC(w.api, vkGetPhysicalDeviceProperties);
        INSTANCE_PROC(w.api, vkGetPhysicalDeviceImageFormatProperties);
        INSTANCE_PROC(w.api, vkGetPhysicalDeviceFormatProperties);
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(w.api.physical, &properties);
        const auto &limits = properties.limits;
        CHECK(limits.framebufferColorSampleCounts == (on ? 5u : 1u));
        CHECK(!(limits.sampledImageColorSampleCounts & VK_SAMPLE_COUNT_4_BIT));
        VkImageFormatProperties image{};
        const VkResult status = vkGetPhysicalDeviceImageFormatProperties(w.api.physical,
            VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0, &image);
        CHECK(status == VK_SUCCESS ? (image.sampleCounts == (on ? 5u : 1u)) : !on);
        if (on) CHECK(image.maxExtent.width >= 1024 && image.maxExtent.height >= 1024 &&
            image.maxResourceSize >= 1024u * 1024u * 16u);
        if (vkGetPhysicalDeviceImageFormatProperties(w.api.physical, VK_FORMAT_R8G8B8A8_UNORM,
                VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT, 0, &image) == VK_SUCCESS)
            CHECK(!(image.sampleCounts & VK_SAMPLE_COUNT_4_BIT));
        if (on) {
            VkFormatProperties format{};
            vkGetPhysicalDeviceFormatProperties(w.api.physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
            CHECK((format.optimalTilingFeatures &
                (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) ==
                (VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT));
        }
        const auto device = make_device(w.api, nullptr, 0, nullptr);
        const long initial = fixture::live_allocations;
        make_command_world(w, device);
        VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        info.imageType = VK_IMAGE_TYPE_2D;
        info.format = VK_FORMAT_R8G8B8A8_UNORM;
        info.extent = {1024, 1024, 1};
        info.mipLevels = info.arrayLayers = 1;
        info.samples = VK_SAMPLE_COUNT_4_BIT;
        info.tiling = VK_IMAGE_TILING_OPTIMAL;
        info.usage = usage;
        VkImage created{};
        CHECK((w.vk.vkCreateImage(device, &info, nullptr, &created) == VK_SUCCESS) == on);
        if (created) w.vk.vkDestroyImage(device, created, nullptr);
        if (on) {
            created = VK_NULL_HANDLE;
            info.usage = usage | VK_IMAGE_USAGE_TRANSFER_DST_BIT; // invalid usage control
            CHECK(w.vk.vkCreateImage(device, &info, nullptr, &created) != VK_SUCCESS);
            Image targets[] = {
                make_color_image(w, usage, VK_SAMPLE_COUNT_4_BIT),
                make_color_image(w, usage, VK_SAMPLE_COUNT_1_BIT)};
            VkAttachmentDescription attachments[2]{};
            for (unsigned i = 0; i < 2; ++i) {
                attachments[i].format = VK_FORMAT_R8G8B8A8_UNORM;
                attachments[i].samples = i ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT;
                attachments[i].loadOp = i ? VK_ATTACHMENT_LOAD_OP_DONT_CARE :
                    VK_ATTACHMENT_LOAD_OP_CLEAR;
                attachments[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                attachments[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
                attachments[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
                attachments[i].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
                attachments[i].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            }
            const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            const VkAttachmentReference resolve{1, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
            VkSubpassDescription subpass{};
            subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            subpass.colorAttachmentCount = 1;
            subpass.pColorAttachments = &color;
            subpass.pResolveAttachments = &resolve;
            VkRenderPassCreateInfo description{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
            description.attachmentCount = 2;
            description.pAttachments = attachments;
            description.subpassCount = 1;
            description.pSubpasses = &subpass;
            VkRenderPass pass{};
            CHECK(w.vk.vkCreateRenderPass(device, &description, nullptr, &pass) == VK_SUCCESS);
            const VkImageView views[] = {targets[0].view, targets[1].view};
            const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
                nullptr, 0, pass, 2, views, image_extent, image_extent, 1};
            VkFramebuffer framebuffer{};
            CHECK(w.vk.vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) ==
                VK_SUCCESS);
            VkClearValue clear[2]{};
            const VkRenderPassBeginInfo begin_info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
                nullptr, pass, framebuffer, {{0, 0}, {image_extent, image_extent}}, 2, clear};
            DEVICE_PROC(w.api, vkCmdClearAttachments);
            begin(w, w.primary);
            w.vk.vkCmdBeginRenderPass(w.primary, &begin_info, VK_SUBPASS_CONTENTS_INLINE);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            const uint32_t begun = osvgpu_vulkan_fixture_recorded_command_count(w.primary);
            const VkClearAttachment attachment{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
            const VkClearRect rect{{{3, 5}, {7, 9}}, 0, 1};
            vkCmdClearAttachments(w.primary, 1, &attachment, 1, &rect);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            const uint32_t cleared = osvgpu_vulkan_fixture_recorded_command_count(w.primary);
            w.vk.vkCmdEndRenderPass(w.primary);
            CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
            std::printf("msaa4 color pass commands: begin %u, partial clear %u, end %u\n", begun,
                cleared, osvgpu_vulkan_fixture_recorded_command_count(w.primary));
            CHECK(cleared > begun &&
                osvgpu_vulkan_fixture_recorded_command_count(w.primary) > cleared);
            finish(w, w.primary);
            w.vk.vkDestroyFramebuffer(device, framebuffer, nullptr);
            w.vk.vkDestroyRenderPass(device, pass, nullptr);
            for (const auto &target : targets) destroy_image(w, target);
        }
        w.vk.vkDestroyCommandPool(device, w.pool, &w.pool_tracker.callbacks);
        CHECK(w.pool_tracker.live == 0 && fixture::live_allocations == initial);
        destroy_test_device(w.api); // asserts that no child object is left
        destroy_instance(w.api);
    }
    fixture::spirv_render_pass = false;
    fixture::spirv_capabilities = fixture::resolve_capabilities = 0;
    std::puts("PASS (fixture) color 4x is gated on both miniport bits; clear and subpass resolve record");
}

#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2)
static void test_d16_resolve_graphics_recording()
{
    fixture::spirv_render_pass = true;
    fixture::spirv_capabilities = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT |
        OSVGPU_UMD_FEATURE2_D16_READBACK;
    fixture::resolve_capabilities = OSVGPU_UMD_FEATURE3_D16_MSAA4 | OSVGPU_UMD_FEATURE3_RGBA8_MSAA4;
    World w;
    make_instance(w.api, VK_API_VERSION_1_4, true);
    const VkPhysicalDeviceDynamicRenderingFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, nullptr, VK_TRUE};
    const auto device = make_device(w.api, &feature, 0, nullptr);
    const long initial = fixture::live_allocations;
    make_world_pool(w, device);
    Image targets[] = {
        make_image(w, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_FORMAT_R8G8B8A8_UNORM,
            VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_TILING_OPTIMAL),
        make_image(w, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_FORMAT_D16_UNORM,
            VK_SAMPLE_COUNT_4_BIT, VK_IMAGE_TILING_OPTIMAL),
        make_image(w, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_FORMAT_D16_UNORM,
            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL)};
    const VkAttachmentReference2 refs[] = {
        {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 0,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
        {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 1,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT},
        {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 2,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT}};
    VkAttachmentDescription2 attachments[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        attachments[i] = {VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, nullptr, 0,
            i ? VK_FORMAT_D16_UNORM : VK_FORMAT_R8G8B8A8_UNORM,
            i == 2 ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT,
            i == 2 ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : VK_ATTACHMENT_LOAD_OP_CLEAR,
            i == 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_UNDEFINED, refs[i].layout};
    }
    const VkSubpassDescriptionDepthStencilResolve resolve{
        VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE, nullptr,
        VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, VK_RESOLVE_MODE_NONE, &refs[2]};
    VkSubpassDescription2 subpass{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, &resolve};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = refs;
    subpass.pDepthStencilAttachment = &refs[1];
    VkRenderPassCreateInfo2 description{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
    description.attachmentCount = 3;
    description.pAttachments = attachments;
    description.subpassCount = 1;
    description.pSubpasses = &subpass;
    DEVICE_PROC(w.api, vkCreateRenderPass2);
    DEVICE_PROC(w.api, vkCmdBeginRenderPass2);
    DEVICE_PROC(w.api, vkCmdEndRenderPass2);
    VkRenderPass pass{};
    CHECK(vkCreateRenderPass2(device, &description, nullptr, &pass) == VK_SUCCESS);
    const VkImageView views[] = {targets[0].view, targets[1].view, targets[2].view};
    const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        nullptr, 0, pass, 3, views, image_extent, image_extent, 1};
    VkFramebuffer framebuffer{};
    CHECK(w.vk.vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);
    VkClearValue clear[2]{};
    clear[1].depthStencil.depth = 1;
    const VkRenderPassBeginInfo begin_info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        pass, framebuffer, {{0, 0}, {image_extent, image_extent}}, 2, clear};
    const VkSubpassBeginInfo start{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO, nullptr, VK_SUBPASS_CONTENTS_INLINE};
    const VkSubpassEndInfo end{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
    begin(w, w.primary);
    vkCmdBeginRenderPass2(w.primary, &begin_info, &start);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 4);
    vkCmdEndRenderPass2(w.primary, &end);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 7);
    finish(w, w.primary);
    w.vk.vkDestroyFramebuffer(device, framebuffer, nullptr);
    w.vk.vkDestroyRenderPass(device, pass, nullptr);
    for (const auto &target : targets) destroy_image(w, target);
    w.vk.vkDestroyCommandPool(device, w.pool, &w.pool_tracker.callbacks);
    CHECK(w.pool_tracker.live == 0 && fixture::live_allocations == initial);
    destroy_test_device(w.api);
    destroy_instance(w.api);
    fixture::spirv_render_pass = false;
    fixture::spirv_capabilities = fixture::resolve_capabilities = 0;
    std::puts("PASS (fixture) D16 4x pass records SAMPLE_ZERO resolve before final depth transition");
}
#endif

#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
static void test_dynamic_graphics_recording()
{
    fixture::spirv_render_pass = true;
    fixture::spirv_capabilities = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK;
    World w;
    make_instance(w.api, VK_API_VERSION_1_4, true);
    const VkPhysicalDeviceDynamicRenderingFeatures feature{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES, nullptr, VK_TRUE};
    const auto device = make_device(w.api, &feature, 0, nullptr);
    const long initial = fixture::live_allocations;
    make_world_pool(w, device);
    auto target = make_image(w, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_FORMAT_R8G8B8A8_UNORM);
    DEVICE_PROC(w.api, vkCmdBeginRendering);
    DEVICE_PROC(w.api, vkCmdEndRendering);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = target.view;
    color.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color.float32[0] = 1;
    VkRenderingInfo scope{VK_STRUCTURE_TYPE_RENDERING_INFO};
    scope.renderArea.extent = {image_extent, image_extent};
    scope.layerCount = scope.colorAttachmentCount = 1;
    scope.pColorAttachments = &color;
    scope.flags = VK_RENDERING_SUSPENDING_BIT;
    begin(w, w.primary);
    vkCmdBeginRendering(w.primary, &scope);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(state_of(w.primary).live_render_work);
    CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 2);
    vkCmdEndRendering(w.primary);
    CHECK(state_of(w.primary).suspended);
    scope.flags = VK_RENDERING_RESUMING_BIT;
    vkCmdBeginRendering(w.primary, &scope);
    CHECK(!osvgpu_vulkan_fixture_recording_rejected(w.primary));
    CHECK(osvgpu_vulkan_fixture_recorded_command_count(w.primary) == 3);
    vkCmdEndRendering(w.primary);
    finish(w, w.primary);
    destroy_image(w, target);
    w.vk.vkDestroyCommandPool(device, w.pool, &w.pool_tracker.callbacks);
    CHECK(w.pool_tracker.live == 0 && fixture::live_allocations == initial);
    destroy_test_device(w.api);
    destroy_instance(w.api);
    fixture::spirv_render_pass = false;
    fixture::spirv_capabilities = 0;
    std::puts("PASS (fixture) live dynamic GENERAL clear records once across suspension");
}
#endif

static int run_fixture()
{
    test_msaa_color_capabilities();
    std::puts("mode=offline-recording-fixture");
#if defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && defined(OSVGPU_INTERNAL_VULKAN_RENDERPASS2)
    test_d16_resolve_graphics_recording();
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    test_dynamic_graphics_recording();
#endif
    Api api;
    test_dispatch(api);
    test_feature_negotiation(api);
    World w;
    make_instance(w.api, VK_API_VERSION_1_4, true);
    VkQueueFlags flags = 0;
    queue_flags(w.api, &flags);
    std::printf("fixture queue_family_flags=0x%x\n", flags);
    CHECK((flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) ==
        (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT));
    const VkDevice device = make_full_device(w.api);
    const long wddm_before_world = fixture::live_allocations;
    make_world(w, device);
    test_vertex_buffers(w);
    test_index_buffers(w);
    test_state_lifetime(w);
    test_create_render_pass2(w, "vkCreateRenderPass2");
    test_create_render_pass2(w, "vkCreateRenderPass2KHR");
    test_render_pass_instances(w);
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    test_input_attachment_aspects(w);
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    test_view_local_dependencies(w);
#endif
    test_dynamic_rendering(w, "vkCmdBeginRendering", "vkCmdEndRendering");
    test_dynamic_rendering(w, "vkCmdBeginRenderingKHR", "vkCmdEndRenderingKHR");
    const Descriptors descriptors = make_descriptors(w);
    test_bind_descriptor_sets(w, descriptors);
    test_push_constants(w, descriptors);
    test_push_descriptors(w, descriptors);
    test_template_core_names(w);
    test_layout_support(w);
    test_immutable_samplers(w);
    test_descriptor_references(w);
    test_resumption(w, descriptors);
    test_robustness_null_image_info(w);
    test_scope_admission(w, descriptors);
    test_execute_between_suspended(w, descriptors);
    test_release_paths(w, descriptors);
    destroy_descriptors(w, descriptors);
    destroy_world(w, wddm_before_world);
    destroy_instance(w.api);
    std::puts("PASS (fixture) teardown: command buffers, pool (no allocation left), "
        "descriptors, views, images, buffers and memory destroyed before the device; "
        "every vkDestroyDevice outside the robustness check had no child left");
    test_feature_gated_commands();
    test_attachment_operations_by_device();
    test_update_after_bind_by_device();
    test_core_names_by_features();
    test_graphics_path_precedence();
    test_robustness_leaked_pool();
    std::printf("RESULT PASS commands=40 rejected_recordings=%ld\n", rejected_inputs);
    return 0;
}
#endif

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_RECORDING_TEST_FIXTURE
    if (argc == 2 && !std::strcmp(argv[1], "msaa-image-storage"))
        return test_msaa_image_storage();
    if (argc == 2 && !std::strcmp(argv[1], "image-resolve"))
        return test_image_resolve();
    return run_fixture();
#else
    if (argc != 2 && argc != 3) {
        std::fprintf(stderr, "usage: %s <vulkan-1.dll> [<icd.dll>]\n", argv[0]);
        return 2;
    }
    Api api;
    const char *instance_extensions[2] = {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, nullptr};
    uint32_t extension_count = 1;
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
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
    PFN_vkGetInstanceProcAddr icd_gipa = nullptr;
    if (argc == 3) {
        const HMODULE icd = LoadLibraryA(argv[2]);
        CHECK(icd);
        const FARPROC raw = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        CHECK(raw);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &raw, sizeof(raw));
        std::memcpy(&icd_gipa, &raw, sizeof(raw));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        instance_extensions[extension_count++] =
            VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
        instance_info.pNext = &list;
        char path[MAX_PATH]{};
        GetModuleFileNameA(icd, path, sizeof(path));
        std::printf("mode=loader-direct icd=%s\n", path);
    } else {
        std::puts("mode=loader-discovery");
    }
    instance_info.enabledExtensionCount = extension_count;
    instance_info.ppEnabledExtensionNames = instance_extensions;
    CHECK(api.gipa);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_0;
    instance_info.pApplicationInfo = &app;
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        api.gipa(nullptr, "vkCreateInstance"));
    CHECK(create && create(&instance_info, nullptr, &api.instance) == VK_SUCCESS);
    INSTANCE_PROC(api, vkEnumeratePhysicalDevices);
    uint32_t count = 1;
    CHECK(vkEnumeratePhysicalDevices(api.instance, &count, &api.physical) == VK_SUCCESS);
    CHECK(count == 1 && api.physical);
    INSTANCE_PROC(api, vkGetPhysicalDeviceProperties);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(api.physical, &properties);
    std::printf("device=\"%s\" vendor=0x%04x device_id=0x%04x api=%u.%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion));
    CHECK(properties.vendorID == 0x10de && properties.apiVersion == VK_API_VERSION_1_0);
    api.gdpa = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        api.gipa(api.instance, "vkGetDeviceProcAddr"));
    CHECK(api.gdpa);
    test_released_dispatch(api);
    if (icd_gipa) test_icd_instance_lookup(icd_gipa);
    INSTANCE_PROC(api, vkDestroyInstance);
    vkDestroyInstance(api.instance, nullptr);
    std::puts("RESULT PASS");
    return 0;
#endif
}
