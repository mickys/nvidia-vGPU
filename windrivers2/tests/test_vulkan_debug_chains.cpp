// SPDX-License-Identifier: MIT
// Offline checks, on the fixture ICD with mocked WDDM callbacks, for two things
// VK_EXT_debug_utils makes valid, and for vkCreateDevice, which walks its chain
// with the same walker and has to keep acting on VK_EXT_private_data requests:
//  - a debug name chained where vk.xml lets it be: VkSamplerCreateInfo, whose
//    sampler takes the name, and the VkPipelineShaderStageCreateInfo of compute
//    and graphics pipelines. Structures the ICD does not support are skipped.
//    Events and query pools use the same walker, so a name is skipped there;
//    a query pool is named with vkSetDebugUtilsObjectNameEXT instead;
//  - a primary command buffer that ends a label region it did not begin.
// The graphics and compute pipelines compile through vulkan_stub_compiler.cpp,
// built as osvgpu-shader-compiler.dll next to this executable. Nothing is
// compiled or executed; the checks cover what the ICD accepts and hands on.
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"

#include "vulkan_debug_split_label_checks.hpp"
#include <vulkan/vk_icd.h>

#include <string>
#include <vector>

// ---- mocked adapter ------------------------------------------------------
namespace {
unsigned char command_buffer_storage[4096];
D3DDDI_ALLOCATIONLIST allocation_list[8];
UINT next_allocation = 1;
unsigned live_allocations;

NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{ const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 0x11; return STATUS_SUCCESS; }
NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    if (args->PrivateDriverDataSize != sizeof(osvgpu_umd_adapter_info))
        return STATUS_INVALID_PARAMETER;
    auto *info = static_cast<osvgpu_umd_adapter_info *>(args->pPrivateDriverData);
    *info = {};
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY |
        OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    info->reserved = OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT;
    return STATUS_SUCCESS;
}
NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{ args->hDevice = 0x22; return STATUS_SUCCESS; }
NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 0x33;
    args->pCommandBuffer = command_buffer_storage;
    args->CommandBufferSize = sizeof(command_buffer_storage);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = 8;
    return STATUS_SUCCESS;
}
NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    if (args->NumAllocations != 1 || !args->pAllocationInfo) return STATUS_INVALID_PARAMETER;
    args->pAllocationInfo[0].hAllocation = next_allocation++;
    ++live_allocations;
    return STATUS_SUCCESS;
}
NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *)
{ --live_allocations; return STATUS_SUCCESS; }
NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
NTSTATUS APIENTRY render(D3DKMT_RENDER *) { return STATUS_NOT_SUPPORTED; }
NTSTATUS APIENTRY signal_event(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{ return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
NTSTATUS APIENTRY lock_allocation(D3DKMT_LOCK *) { return STATUS_NOT_SUPPORTED; }
NTSTATUS APIENTRY unlock_allocation(const D3DKMT_UNLOCK *) { return STATUS_NOT_SUPPORTED; }
bool adapter_at(void *, uint32_t index, LUID *luid, bool *candidate, bool *failed)
{
    *failed = false;
    if (index) return false;
    *luid = {0x1234, 0};
    *candidate = true;
    return true;
}
NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }
} // namespace

extern const osvgpu_wddm_calls fixture_wddm_calls{
    open_adapter, query_adapter, create_device, create_context, create_allocation,
    destroy_allocation, destroy_context, destroy_device, close_adapter, render,
    signal_event, lock_allocation, unlock_allocation};
bool fixture_wddm_candidate(LUID) { return true; }
bool fixture_wddm_pin_module() { return true; }

extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance,
    const char *);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_label_event(VkDevice, VkObjectType,
    uint64_t, uint32_t, uint32_t *, char *, size_t *, float[4]);
extern "C" bool WINAPI osvgpu_vulkan_fixture_copy_debug_utils_object_name(VkDevice,
    VkObjectType, uint64_t, char *, size_t *);
extern "C" uint32_t WINAPI osvgpu_vulkan_fixture_label_stack_depth(VkDevice, VkObjectType,
    uint64_t);
extern "C" uint32_t WINAPI osvgpu_vulkan_fixture_cmd_label_suppressed_depth(VkCommandBuffer);

#define INSTANCE_FN(name) \
    const auto name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); \
    WSI_CHECK(name)
#define DEVICE_FN(name) \
    const auto name = reinterpret_cast<PFN_##name>(gdpa(device, #name)); \
    WSI_CHECK(name)

static const PFN_vkGetInstanceProcAddr gipa = vk_icdGetInstanceProcAddr;

struct Device {
    VkInstance instance = VK_NULL_HANDLE;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    PFN_vkGetDeviceProcAddr gdpa = nullptr;
    wsi_checks::Allocator *blocks = nullptr;
    bool debug_utils = false;
};

// A private_data_chain is a device create chain for VK_EXT_private_data, which
// the device and the instance extension it depends on are then enabled for.
static Device open_device(bool debug_utils, const void *private_data_chain = nullptr)
{
    Device result;
    result.debug_utils = debug_utils;
    {
        const VkInstance instance = VK_NULL_HANDLE;
        INSTANCE_FN(vkCreateInstance);
        std::vector<const char *> extensions;
        if (debug_utils) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        if (private_data_chain)
            extensions.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
        VkInstanceCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
        info.ppEnabledExtensionNames = extensions.data();
        WSI_CHECK(vkCreateInstance(&info, nullptr, &result.instance) == VK_SUCCESS);
    }
    const VkInstance instance = result.instance;
    static const osvgpu_vulkan_discovery_backend backend{nullptr, adapter_at, probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
    INSTANCE_FN(vkEnumeratePhysicalDevices);
    INSTANCE_FN(vkCreateDevice);
    INSTANCE_FN(vkGetDeviceProcAddr);
    uint32_t count = 1;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    WSI_CHECK(vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS &&
        count == 1);
    const float priority = 1.0f;
    const VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0,
        0, 1, &priority};
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    const char *const private_data = VK_EXT_PRIVATE_DATA_EXTENSION_NAME;
    if (private_data_chain) {
        info.pNext = private_data_chain;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &private_data;
    }
    // The fixture's sampler path needs allocation callbacks from the call, the
    // device or the instance; give the device some.
    static wsi_checks::Allocator device_blocks;
    WSI_CHECK(vkCreateDevice(physical, &info, &device_blocks.callbacks, &result.device) ==
        VK_SUCCESS);
    result.blocks = &device_blocks;
    result.gdpa = vkGetDeviceProcAddr;
    const PFN_vkGetDeviceProcAddr gdpa = result.gdpa;
    const VkDevice device = result.device;
    DEVICE_FN(vkGetDeviceQueue);
    vkGetDeviceQueue(device, 0, 0, &result.queue);
    WSI_CHECK(result.queue);
    return result;
}

static void close_device(const Device &d)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkDestroyDevice);
    vkDestroyDevice(device, &d.blocks->callbacks);
    WSI_CHECK(!d.blocks->live());
    const VkInstance instance = d.instance;
    INSTANCE_FN(vkDestroyInstance);
    vkDestroyInstance(instance, nullptr);
}

// ---- label events --------------------------------------------------------
// The recorded label events of a command buffer: "B:name", "I:name", "E".
static std::string events(VkDevice device, VkCommandBuffer buffer)
{
    std::string result;
    for (uint32_t index = 0;; ++index) {
        uint32_t action = UINT32_MAX;
        char name[64]{};
        size_t size = sizeof(name);
        if (!osvgpu_vulkan_fixture_copy_label_event(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
                reinterpret_cast<uintptr_t>(buffer), index, &action, name, &size, nullptr))
            return result;
        if (!result.empty()) result += ' ';
        result += action == 0 ? "B" : action == 1 ? "E" : "I";
        if (size) result += std::string(":") + name;
    }
}

#define EXPECT_EVENTS(buffer, expected) \
    do { \
        const std::string actual = events(device, buffer); \
        if (actual != (expected)) \
            std::printf("events of " #buffer ": \"%s\", expected \"%s\"\n", actual.c_str(), \
                std::string(expected).c_str()); \
        WSI_CHECK(actual == (expected)); \
    } while (0)

static uint32_t depth(VkDevice device, VkCommandBuffer buffer)
{
    return osvgpu_vulkan_fixture_label_stack_depth(device, VK_OBJECT_TYPE_COMMAND_BUFFER,
        reinterpret_cast<uintptr_t>(buffer));
}

static void check_label_events(const Device &d)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkCmdBeginDebugUtilsLabelEXT);
    DEVICE_FN(vkCmdEndDebugUtilsLabelEXT);
    DEVICE_FN(vkCmdInsertDebugUtilsLabelEXT);
    DEVICE_FN(vkCreateCommandPool);
    DEVICE_FN(vkDestroyCommandPool);
    DEVICE_FN(vkResetCommandPool);
    DEVICE_FN(vkAllocateCommandBuffers);
    DEVICE_FN(vkBeginCommandBuffer);
    DEVICE_FN(vkEndCommandBuffer);
    DEVICE_FN(vkResetCommandBuffer);
    DEVICE_FN(vkCmdExecuteCommands);
    DEVICE_FN(vkQueueSubmit);

    wsi_checks::Allocator blocks;
    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
    VkCommandPool pool = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateCommandPool(device, &pool_info, &blocks.callbacks, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
    VkCommandBuffer primary[2]{};
    WSI_CHECK(vkAllocateCommandBuffers(device, &allocate, primary) == VK_SUCCESS);
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    WSI_CHECK(vkAllocateCommandBuffers(device, &allocate, &secondary) == VK_SUCCESS);
    const VkCommandBuffer a = primary[0], b = primary[1], s = secondary;
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    VkCommandBufferInheritanceInfo inheritance{};
    inheritance.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO;
    VkCommandBufferBeginInfo secondary_begin = begin;
    secondary_begin.pInheritanceInfo = &inheritance;
    VkDebugUtilsLabelEXT label{VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT, nullptr, "", {}};
    const auto open = [&](VkCommandBuffer buffer, const char *name) {
        label.pLabelName = name;
        vkCmdBeginDebugUtilsLabelEXT(buffer, &label);
    };

    // Begin in A, end in B, submitted together.
    WSI_CHECK(vkBeginCommandBuffer(a, &begin) == VK_SUCCESS);
    open(a, "outer");
    WSI_CHECK(vkEndCommandBuffer(a) == VK_SUCCESS);
    WSI_CHECK(vkBeginCommandBuffer(b, &begin) == VK_SUCCESS);
    vkCmdEndDebugUtilsLabelEXT(b);
    WSI_CHECK(vkEndCommandBuffer(b) == VK_SUCCESS);
    VkSubmitInfo submit{};
    submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 2;
    submit.pCommandBuffers = primary;
    WSI_CHECK(vkQueueSubmit(d.queue, 1, &submit, VK_NULL_HANDLE) == VK_SUCCESS);
    EXPECT_EVENTS(a, "B:outer");
    EXPECT_EVENTS(b, "E");
    std::puts("PASS split labels: B holds the end of the region A began");

    // Nesting across the two, with the local stack followed at every step.
    WSI_CHECK(vkResetCommandBuffer(a, 0) == VK_SUCCESS);
    WSI_CHECK(vkResetCommandBuffer(b, 0) == VK_SUCCESS);
    EXPECT_EVENTS(a, "");
    WSI_CHECK(vkBeginCommandBuffer(a, &begin) == VK_SUCCESS);
    open(a, "frame");
    open(a, "pass");
    WSI_CHECK(depth(device, a) == 2);
    open(a, "draw");
    vkCmdEndDebugUtilsLabelEXT(a);
    WSI_CHECK(depth(device, a) == 2);
    WSI_CHECK(vkEndCommandBuffer(a) == VK_SUCCESS);
    EXPECT_EVENTS(a, "B:frame B:pass B:draw E");
    WSI_CHECK(vkBeginCommandBuffer(b, &begin) == VK_SUCCESS);
    vkCmdEndDebugUtilsLabelEXT(b); // pass
    WSI_CHECK(depth(device, b) == 0);
    open(b, "local");
    WSI_CHECK(depth(device, b) == 1);
    open(b, "inner");
    WSI_CHECK(depth(device, b) == 2);
    vkCmdEndDebugUtilsLabelEXT(b);
    vkCmdEndDebugUtilsLabelEXT(b);
    WSI_CHECK(depth(device, b) == 0);
    label.pLabelName = "marker";
    vkCmdInsertDebugUtilsLabelEXT(b, &label);
    vkCmdEndDebugUtilsLabelEXT(b); // frame
    WSI_CHECK(depth(device, b) == 0);
    WSI_CHECK(vkEndCommandBuffer(b) == VK_SUCCESS);
    EXPECT_EVENTS(b, "E B:local B:inner E E I:marker E");
    EXPECT_EVENTS(a, "B:frame B:pass B:draw E");
    std::puts("PASS split labels: nesting across two primaries keeps both local stacks");

    // Ends only, then regions that still nest. begin resets implicitly.
    WSI_CHECK(vkBeginCommandBuffer(b, &begin) == VK_SUCCESS);
    EXPECT_EVENTS(b, "");
    for (int i = 0; i < 3; ++i) vkCmdEndDebugUtilsLabelEXT(b);
    open(b, "after");
    WSI_CHECK(depth(device, b) == 1);
    vkCmdEndDebugUtilsLabelEXT(b);
    WSI_CHECK(depth(device, b) == 0);
    WSI_CHECK(vkEndCommandBuffer(b) == VK_SUCCESS);
    EXPECT_EVENTS(b, "E E E B:after E");
    // Not recording: nothing is appended.
    vkCmdEndDebugUtilsLabelEXT(b);
    EXPECT_EVENTS(b, "E E E B:after E");
    WSI_CHECK(vkResetCommandPool(device, pool, 0) == VK_SUCCESS);
    EXPECT_EVENTS(a, "");
    EXPECT_EVENTS(b, "");
    WSI_CHECK(depth(device, a) == 0 && depth(device, b) == 0);
    vkCmdEndDebugUtilsLabelEXT(b);
    EXPECT_EVENTS(b, "");
    std::puts("PASS split labels: surplus ends, implicit and pool reset, ends outside recording");

    // Secondaries.
    WSI_CHECK(vkBeginCommandBuffer(s, &secondary_begin) == VK_SUCCESS);
    vkCmdEndDebugUtilsLabelEXT(s);
    EXPECT_EVENTS(s, "");
    open(s, "own");
    vkCmdEndDebugUtilsLabelEXT(s);
    vkCmdEndDebugUtilsLabelEXT(s);
    EXPECT_EVENTS(s, "B:own E");
    open(s, "left-open");
    WSI_CHECK(depth(device, s) == 1);
    WSI_CHECK(vkEndCommandBuffer(s) == VK_SUCCESS);
    WSI_CHECK(vkBeginCommandBuffer(a, &begin) == VK_SUCCESS);
    open(a, "caller");
    vkCmdExecuteCommands(a, 1, &s);
    WSI_CHECK(depth(device, a) == 1);
    vkCmdEndDebugUtilsLabelEXT(a);
    vkCmdEndDebugUtilsLabelEXT(a);
    WSI_CHECK(depth(device, a) == 0);
    WSI_CHECK(vkEndCommandBuffer(a) == VK_SUCCESS);
    EXPECT_EVENTS(a, "B:caller E E");
    EXPECT_EVENTS(s, "B:own E B:left-open");
    // Resetting the secondary leaves the primary's own events alone.
    WSI_CHECK(vkResetCommandBuffer(s, 0) == VK_SUCCESS);
    EXPECT_EVENTS(s, "");
    EXPECT_EVENTS(a, "B:caller E E");
    WSI_CHECK(depth(device, s) == 0);
    std::puts("PASS split labels: a secondary drops unmatched ends; its open region does not "
        "enter the primary's local stack");

    // Allocation failure, with and without a local region.
    WSI_CHECK(vkResetCommandBuffer(a, 0) == VK_SUCCESS);
    WSI_CHECK(vkBeginCommandBuffer(a, &begin) == VK_SUCCESS);
    blocks.fail = true;
    vkCmdEndDebugUtilsLabelEXT(a);
    blocks.fail = false;
    EXPECT_EVENTS(a, "");
    WSI_CHECK(depth(device, a) == 0 &&
        osvgpu_vulkan_fixture_cmd_label_suppressed_depth(a) == 0);
    WSI_CHECK(vkEndCommandBuffer(a) == VK_ERROR_OUT_OF_HOST_MEMORY);
    WSI_CHECK(vkResetCommandBuffer(a, 0) == VK_SUCCESS);
    WSI_CHECK(vkBeginCommandBuffer(a, &begin) == VK_SUCCESS);
    blocks.fail = true;
    open(a, "dropped");
    blocks.fail = false;
    WSI_CHECK(osvgpu_vulkan_fixture_cmd_label_suppressed_depth(a) == 1);
    vkCmdEndDebugUtilsLabelEXT(a); // matches the dropped begin: nothing to record
    EXPECT_EVENTS(a, "");
    WSI_CHECK(osvgpu_vulkan_fixture_cmd_label_suppressed_depth(a) == 0);
    vkCmdEndDebugUtilsLabelEXT(a); // closes an earlier command buffer's region
    EXPECT_EVENTS(a, "E");
    WSI_CHECK(vkEndCommandBuffer(a) == VK_ERROR_OUT_OF_HOST_MEMORY);
    std::puts("PASS split labels: allocation failure of an unmatched end, and ends after a "
        "dropped begin");

    vkDestroyCommandPool(device, pool, &blocks.callbacks);
    WSI_CHECK(!blocks.live());
}

// ---- creation chains -----------------------------------------------------
// A structure no registry defines, standing for one a layer adds for itself.
static constexpr VkStructureType unknown_type = static_cast<VkStructureType>(0x7fff0001);

// The other structures vk.xml (1.4.363) lets extend each base. The driver offers
// none of their providers, so it has to skip them. 1000134004 is
// PIPELINE_SHADER_STAGE_NODE_CREATE_INFO_AMDX, which the headers declare only
// for beta extensions.
static constexpr VkStructureType sampler_extenders[] = {
    VK_STRUCTURE_TYPE_SAMPLER_YCBCR_CONVERSION_INFO,
    VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO,
    VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_SAMPLER_CUSTOM_BORDER_COLOR_INDEX_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_SAMPLER_BORDER_COLOR_COMPONENT_MAPPING_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DESCRIPTOR_DATA_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_SAMPLER_CUBIC_WEIGHTS_CREATE_INFO_QCOM,
    VK_STRUCTURE_TYPE_SAMPLER_BLOCK_MATCH_WINDOW_CREATE_INFO_QCOM,
};
static constexpr VkStructureType stage_extenders[] = {
    VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
    VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
    VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO,
    VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_MODULE_IDENTIFIER_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO,
    static_cast<VkStructureType>(1000134004),
    VK_STRUCTURE_TYPE_SHADER_DESCRIPTOR_SET_AND_BINDING_MAPPING_INFO_EXT,
};

// Room for any of those structures; the ICD may read only sType and pNext.
struct SkippedNode {
    VkStructureType sType;
    const void *pNext;
    unsigned char payload[256];
};

// The name the driver holds for an object, or "<none>".
static std::string object_name(VkDevice device, VkObjectType type, uint64_t handle)
{
    char name[64]{};
    size_t size = sizeof(name);
    return osvgpu_vulkan_fixture_copy_debug_utils_object_name(device, type, handle, name, &size)
        ? std::string(name) : std::string("<none>");
}

static void link(std::vector<VkBaseInStructure> &nodes)
{
    for (size_t i = 0; i < nodes.size(); ++i)
        nodes[i] = {static_cast<VkStructureType>(0x7fff0100 + i),
            i + 1 < nodes.size() ? &nodes[i + 1] : nullptr};
}

static const VkBaseInStructure *base(const void *structure)
{
    return static_cast<const VkBaseInStructure *>(structure);
}

// Chains tried in front of one create structure. create(chain, result, name)
// creates, checks the result and, where the object can be named, that it holds
// `name` (null: no name).
template <size_t N, typename Create>
static void check_chains(const char *what, const VkStructureType (&extenders)[N],
    VkResult cycle_result, const Create &create)
{
    const char *const text = "named at creation";
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        nullptr, VK_OBJECT_TYPE_UNKNOWN, 0x1234, text};
    VkBaseInStructure unknown{unknown_type, nullptr};
    create(nullptr, VK_SUCCESS, nullptr);
    // A debug name.
    create(&name, VK_SUCCESS, text);
    // A typed name may leave the handle null: the object does not exist yet.
    VkDebugUtilsObjectNameInfoEXT typed = name;
    typed.objectType = VK_OBJECT_TYPE_SHADER_MODULE;
    typed.objectHandle = 0;
    create(&typed, VK_SUCCESS, text);
    // No string and an empty string name nothing.
    typed.pObjectName = nullptr;
    create(&typed, VK_SUCCESS, nullptr);
    typed.pObjectName = "";
    create(&typed, VK_SUCCESS, nullptr);
    // An unknown structure.
    create(&unknown, VK_SUCCESS, nullptr);
    // Both, in either order and with the name in the middle.
    unknown.pNext = base(&name);
    create(&unknown, VK_SUCCESS, text);
    unknown.pNext = nullptr;
    name.pNext = &unknown;
    create(&name, VK_SUCCESS, text);
    VkBaseInStructure head{unknown_type, base(&name)};
    create(&head, VK_SUCCESS, text);
    std::printf("PASS %s: debug name, unknown structure, and both in either order\n", what);

    // Each structure of a provider the driver does not offer: alone, then
    // between a name and an unknown structure.
    for (const VkStructureType type : extenders) {
        SkippedNode skipped{type, nullptr, {}};
        create(&skipped, VK_SUCCESS, nullptr);
        VkBaseInStructure tail{unknown_type, nullptr};
        skipped.pNext = &tail;
        name.pNext = &skipped;
        create(&name, VK_SUCCESS, text);
    }
    std::printf("PASS %s: all %u listed registry extenders skipped\n", what,
        static_cast<unsigned>(N));

    // Long acyclic chains have no limit, also with the name at the far end.
    for (const size_t length : {size_t{64}, size_t{65}, size_t{1000}}) {
        std::vector<VkBaseInStructure> nodes(length);
        link(nodes);
        create(nodes.data(), VK_SUCCESS, nullptr);
        name.pNext = nullptr;
        nodes.back().pNext = base(&name);
        create(nodes.data(), VK_SUCCESS, text);
    }
    std::printf("PASS %s: acyclic chains of 64, 65 and 1000 structures accepted\n", what);

    // A loop is not a legal chain: itself, two nodes, a loop that does not
    // return to the first node, and long ones.
    name.pNext = &name;
    create(&name, cycle_result, nullptr);
    name.pNext = &unknown;
    unknown.pNext = base(&name);
    create(&name, cycle_result, nullptr);
    VkBaseInStructure second{unknown_type, nullptr};
    unknown.pNext = &second;
    second.pNext = &unknown;
    create(&name, cycle_result, nullptr);
    for (const size_t back_to : {size_t{0}, size_t{100}, size_t{199}}) {
        std::vector<VkBaseInStructure> nodes(200);
        link(nodes);
        nodes.back().pNext = &nodes[back_to];
        create(nodes.data(), cycle_result, nullptr);
    }
    std::printf("PASS %s: cyclic chains refused (%d)\n", what, static_cast<int>(cycle_result));
}

static VkSamplerCreateInfo sampler_info()
{
    VkSamplerCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    info.addressModeU = info.addressModeV = info.addressModeW =
        VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.maxAnisotropy = 1.0f;
    return info;
}

static void check_sampler(const Device &d)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkCreateSampler);
    DEVICE_FN(vkDestroySampler);
    const auto sampler_name = [&](VkSampler sampler) {
        return object_name(device, VK_OBJECT_TYPE_SAMPLER, reinterpret_cast<uintptr_t>(sampler));
    };
    const auto create = [&](const void *chain, VkResult expected, const char *name) {
        VkSamplerCreateInfo info = sampler_info();
        info.pNext = chain;
        VkSampler sampler = reinterpret_cast<VkSampler>(uintptr_t{1});
        const unsigned before = d.blocks->live();
        const VkResult result = vkCreateSampler(device, &info, nullptr, &sampler);
        if (result != expected) std::printf("vkCreateSampler=%d expected %d\n", result, expected);
        WSI_CHECK(result == expected && (result == VK_SUCCESS) == (sampler != VK_NULL_HANDLE));
        if (result == VK_SUCCESS) {
            // Without debug utils the name is one more structure to skip.
            const std::string wanted = d.debug_utils && name ? name : "<none>";
            if (sampler_name(sampler) != wanted)
                std::printf("sampler name \"%s\", expected \"%s\"\n",
                    sampler_name(sampler).c_str(), wanted.c_str());
            WSI_CHECK(sampler_name(sampler) == wanted);
        }
        vkDestroySampler(device, sampler, nullptr);
        if (sampler) WSI_CHECK(sampler_name(sampler) == "<none>");
        WSI_CHECK(d.blocks->live() == before);
    };
    check_chains("vkCreateSampler", sampler_extenders, VK_ERROR_INITIALIZATION_FAILED, create);

    // The review's chain: a layer's private structure, then min reduction, a
    // provider the driver does not offer. Alone and behind a debug name.
    VkSamplerReductionModeCreateInfo reduction{
        VK_STRUCTURE_TYPE_SAMPLER_REDUCTION_MODE_CREATE_INFO, nullptr,
        VK_SAMPLER_REDUCTION_MODE_MIN};
    VkBaseInStructure layer{unknown_type, base(&reduction)};
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        nullptr, VK_OBJECT_TYPE_UNKNOWN, 7, "reduced"};
    create(&layer, VK_SUCCESS, nullptr);
    name.pNext = &layer;
    create(&name, VK_SUCCESS, "reduced");
    std::puts("PASS vkCreateSampler: layer structure then min reduction, with and without a name");

    // Skipping does not weaken the checks on the sampler state itself.
    for (const bool mirror : {false, true}) {
        VkSamplerCreateInfo info = sampler_info();
        info.pNext = &name;
        if (mirror) {
            info.addressModeW = VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
        } else {
            info.anisotropyEnable = VK_TRUE;
            info.maxAnisotropy = 4.0f;
        }
        VkSampler sampler = reinterpret_cast<VkSampler>(uintptr_t{1});
        const unsigned before = d.blocks->live();
        WSI_CHECK(vkCreateSampler(device, &info, nullptr, &sampler) ==
            VK_ERROR_FEATURE_NOT_PRESENT && !sampler && d.blocks->live() == before);
    }
    std::puts("PASS vkCreateSampler: anisotropy and mirror clamp still refused with a chain");
    if (!d.debug_utils) return;

    // The name belongs to the new sampler and is the driver's own copy.
    const unsigned before = d.blocks->live();
    VkSamplerCreateInfo info = sampler_info();
    VkSampler first = VK_NULL_HANDLE, second = VK_NULL_HANDLE;
    char text[32] = "first sampler";
    name = {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr,
        VK_OBJECT_TYPE_UNKNOWN, 7, text};
    info.pNext = &name;
    WSI_CHECK(vkCreateSampler(device, &info, nullptr, &first) == VK_SUCCESS);
    WSI_CHECK(name.pNext == nullptr && name.objectType == VK_OBJECT_TYPE_UNKNOWN &&
        name.objectHandle == 7 && name.pObjectName == text);
    std::strcpy(text, "overwritten");
    WSI_CHECK(sampler_name(first) == "first sampler");
    // objectType and objectHandle cannot refer to the object being created: even
    // when they point at another sampler, that one keeps its name.
    name.objectType = VK_OBJECT_TYPE_SAMPLER;
    name.objectHandle = reinterpret_cast<uintptr_t>(first);
    name.pObjectName = "second sampler";
    WSI_CHECK(vkCreateSampler(device, &info, nullptr, &second) == VK_SUCCESS);
    WSI_CHECK(sampler_name(first) == "first sampler" &&
        sampler_name(second) == "second sampler");
    {
        const VkInstance instance = d.instance;
        INSTANCE_FN(vkSetDebugUtilsObjectNameEXT);
        const VkDebugUtilsObjectNameInfoEXT renamed{
            VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, VK_OBJECT_TYPE_SAMPLER,
            reinterpret_cast<uintptr_t>(first), "renamed"};
        WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &renamed) == VK_SUCCESS &&
            sampler_name(first) == "renamed");
    }
    vkDestroySampler(device, first, nullptr);
    vkDestroySampler(device, second, nullptr);
    WSI_CHECK(sampler_name(first) == "<none>" && sampler_name(second) == "<none>" &&
        d.blocks->live() == before);

    // Without memory for the name, the sampler is still created, unnamed. The
    // sampler comes from its own callbacks; the name would come from the device.
    wsi_checks::Allocator sampler_blocks;
    VkSampler unnamed = VK_NULL_HANDLE;
    name.objectType = VK_OBJECT_TYPE_UNKNOWN;
    name.pObjectName = "dropped";
    d.blocks->fail = true;
    d.blocks->refused = 0;
    const VkResult result = vkCreateSampler(device, &info, &sampler_blocks.callbacks, &unnamed);
    d.blocks->fail = false;
    WSI_CHECK(result == VK_SUCCESS && unnamed && d.blocks->refused == 1 &&
        sampler_name(unnamed) == "<none>" && d.blocks->live() == before);
    vkDestroySampler(device, unnamed, &sampler_blocks.callbacks);
    WSI_CHECK(!sampler_blocks.live());
    std::puts("PASS vkCreateSampler: the name is copied to the new sampler only, can be "
        "replaced, is freed with it, and is dropped without failing when memory runs out");
}

// vk.xml (1.4.363): what may extend the two create infos that main's events and
// query pools walk with the same helper. The debug name extends neither.
static constexpr VkStructureType event_extenders[] = {
    VK_STRUCTURE_TYPE_EXPORT_METAL_OBJECT_CREATE_INFO_EXT,
    VK_STRUCTURE_TYPE_IMPORT_METAL_SHARED_EVENT_INFO_EXT,
};
static constexpr VkStructureType query_pool_extenders[] = {
    VK_STRUCTURE_TYPE_QUERY_POOL_PERFORMANCE_CREATE_INFO_KHR,
    VK_STRUCTURE_TYPE_QUERY_POOL_PERFORMANCE_QUERY_CREATE_INFO_INTEL,
    VK_STRUCTURE_TYPE_VIDEO_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_DECODE_USAGE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_DECODE_H264_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_DECODE_H265_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_DECODE_VP9_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_DECODE_AV1_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_ENCODE_USAGE_INFO_KHR,
    VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_FEEDBACK_CREATE_INFO_KHR,
    VK_STRUCTURE_TYPE_QUERY_POOL_VIDEO_ENCODE_PER_PARTITION_FEEDBACK_CREATE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_ENCODE_H264_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_ENCODE_H265_PROFILE_INFO_KHR,
    VK_STRUCTURE_TYPE_VIDEO_ENCODE_AV1_PROFILE_INFO_KHR,
};

static void check_events_and_query_pools(const Device &d)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkCreateEvent);
    DEVICE_FN(vkDestroyEvent);
    DEVICE_FN(vkCreateQueryPool);
    DEVICE_FN(vkDestroyQueryPool);
    const auto create_event = [&](const void *chain, VkResult expected, const char *) {
        const VkEventCreateInfo info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO, chain, 0};
        VkEvent event = reinterpret_cast<VkEvent>(uintptr_t{1});
        const unsigned before = d.blocks->live();
        const VkResult result = vkCreateEvent(device, &info, nullptr, &event);
        if (result != expected) std::printf("vkCreateEvent=%d expected %d\n", result, expected);
        WSI_CHECK(result == expected && (result == VK_SUCCESS) == (event != VK_NULL_HANDLE));
        if (event)
            WSI_CHECK(object_name(device, VK_OBJECT_TYPE_EVENT,
                reinterpret_cast<uintptr_t>(event)) == "<none>");
        vkDestroyEvent(device, event, nullptr);
        WSI_CHECK(d.blocks->live() == before);
    };
    check_chains("vkCreateEvent", event_extenders, VK_ERROR_INITIALIZATION_FAILED,
        create_event);

    VkQueryPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
    pool_info.queryType = VK_QUERY_TYPE_OCCLUSION;
    pool_info.queryCount = 4;
    const auto pool_name = [&](VkQueryPool pool) {
        return object_name(device, VK_OBJECT_TYPE_QUERY_POOL, reinterpret_cast<uintptr_t>(pool));
    };
    const auto create_pool = [&](const void *chain, VkResult expected, const char *) {
        VkQueryPoolCreateInfo info = pool_info;
        info.pNext = chain;
        VkQueryPool pool = reinterpret_cast<VkQueryPool>(uintptr_t{1});
        const unsigned before = d.blocks->live();
        const VkResult result = vkCreateQueryPool(device, &info, nullptr, &pool);
        if (result != expected)
            std::printf("vkCreateQueryPool=%d expected %d\n", result, expected);
        WSI_CHECK(result == expected && (result == VK_SUCCESS) == (pool != VK_NULL_HANDLE));
        if (pool) WSI_CHECK(pool_name(pool) == "<none>");
        vkDestroyQueryPool(device, pool, nullptr);
        WSI_CHECK(d.blocks->live() == before);
    };
    check_chains("vkCreateQueryPool", query_pool_extenders, VK_ERROR_INITIALIZATION_FAILED,
        create_pool);
    if (!d.debug_utils) return;

    // Query pool names are stored, like those of the other tracked types.
    const VkInstance instance = d.instance;
    INSTANCE_FN(vkSetDebugUtilsObjectNameEXT);
    const unsigned before = d.blocks->live();
    VkQueryPool pool = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateQueryPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        nullptr, VK_OBJECT_TYPE_QUERY_POOL, reinterpret_cast<uintptr_t>(pool), "occlusion"};
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_SUCCESS);
    WSI_CHECK(pool_name(pool) == "occlusion");
    vkDestroyQueryPool(device, pool, nullptr);
    WSI_CHECK(pool_name(pool) == "<none>" && d.blocks->live() == before);
    // The destroyed handle is no longer the device's: invalid usage, refused.
    WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &name) == VK_ERROR_VALIDATION_FAILED_EXT);
    std::puts("PASS query pool names: stored through vkSetDebugUtilsObjectNameEXT and freed "
        "with the pool");
}

struct PipelineObjects {
    VkShaderModule modules[3]{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout compute_layout{}, graphics_layout{};
    VkRenderPass render_pass{};
};

static PipelineObjects pipeline_objects(const Device &d, const VkAllocationCallbacks *allocator)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkCreateShaderModule);
    DEVICE_FN(vkCreateDescriptorSetLayout);
    DEVICE_FN(vkCreatePipelineLayout);
    DEVICE_FN(vkCreateRenderPass);
    PipelineObjects o;
    for (uint32_t i = 0; i < 3; ++i) {
        const uint32_t code[6] = {0x07230203u, 0x00010000u, 0, 2, 0, i};
        VkShaderModuleCreateInfo info{};
        info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
        info.codeSize = sizeof(code);
        info.pCode = code;
        WSI_CHECK(vkCreateShaderModule(device, &info, allocator, &o.modules[i]) == VK_SUCCESS);
    }
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set{};
    set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    set.bindingCount = 1;
    set.pBindings = &binding;
    WSI_CHECK(vkCreateDescriptorSetLayout(device, &set, allocator, &o.set_layout) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout{};
    layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    WSI_CHECK(vkCreatePipelineLayout(device, &layout, allocator, &o.graphics_layout) == VK_SUCCESS);
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &o.set_layout;
    WSI_CHECK(vkCreatePipelineLayout(device, &layout, allocator, &o.compute_layout) == VK_SUCCESS);
    VkAttachmentDescription color{};
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkRenderPassCreateInfo pass{};
    pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    pass.attachmentCount = 1;
    pass.pAttachments = &color;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    WSI_CHECK(vkCreateRenderPass(device, &pass, allocator, &o.render_pass) == VK_SUCCESS);
    return o;
}

static void destroy_pipeline_objects(const Device &d, const PipelineObjects &o,
    const VkAllocationCallbacks *allocator)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkDestroyShaderModule);
    DEVICE_FN(vkDestroyDescriptorSetLayout);
    DEVICE_FN(vkDestroyPipelineLayout);
    DEVICE_FN(vkDestroyRenderPass);
    vkDestroyRenderPass(device, o.render_pass, allocator);
    vkDestroyPipelineLayout(device, o.compute_layout, allocator);
    vkDestroyPipelineLayout(device, o.graphics_layout, allocator);
    vkDestroyDescriptorSetLayout(device, o.set_layout, allocator);
    for (const VkShaderModule module : o.modules)
        vkDestroyShaderModule(device, module, allocator);
}

static VkPipelineShaderStageCreateInfo stage_info(VkShaderStageFlagBits stage,
    VkShaderModule module, const char *entry)
{
    return {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, stage, module, entry,
        nullptr};
}

struct Stub {
    const char *(*log)();
    void (*clear)();
    unsigned (*live)();
};

static Stub load_stub()
{
    const HMODULE module = LoadLibraryA("osvgpu-shader-compiler.dll");
    WSI_CHECK(module);
    Stub stub{};
    stub.log = reinterpret_cast<const char *(*)()>(
        reinterpret_cast<void *>(GetProcAddress(module, "stub_compiler_log")));
    stub.clear = reinterpret_cast<void (*)()>(
        reinterpret_cast<void *>(GetProcAddress(module, "stub_compiler_clear_log")));
    stub.live = reinterpret_cast<unsigned (*)()>(
        reinterpret_cast<void *>(GetProcAddress(module, "stub_compiler_live_programs")));
    WSI_CHECK(stub.log && stub.clear && stub.live); // the stub, not a real compiler
    return stub;
}

// The review's shape for a stage: a layer's private structure, then required
// subgroup size, a provider the driver does not offer. Alone and behind a name.
template <typename Create>
static void check_review_stage_chain(const char *what, const Create &create)
{
    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo subgroup{
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO, nullptr, 32};
    VkBaseInStructure layer{unknown_type, base(&subgroup)};
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        &layer, VK_OBJECT_TYPE_UNKNOWN, 9, "sized"};
    create(&layer, VK_SUCCESS, nullptr);
    create(&name, VK_SUCCESS, "sized");
    std::printf("PASS %s: layer structure then subgroup size, with and without a name\n", what);
}

static void check_compute_stage(const Device &d, const PipelineObjects &o, const Stub &stub)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkCreateComputePipelines);
    DEVICE_FN(vkDestroyPipeline);
    VkComputePipelineCreateInfo base_info{};
    base_info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    base_info.stage = stage_info(VK_SHADER_STAGE_COMPUTE_BIT, o.modules[2], "main");
    base_info.layout = o.compute_layout;
    base_info.basePipelineIndex = -1;
    std::string unnamed;
    const auto create = [&](const void *chain, VkResult expected, const char *) {
        VkComputePipelineCreateInfo info = base_info;
        info.stage.pNext = chain;
        VkPipeline pipeline = reinterpret_cast<VkPipeline>(uintptr_t{1});
        stub.clear();
        const VkResult result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info,
            nullptr, &pipeline);
        if (result != expected)
            std::printf("vkCreateComputePipelines=%d expected %d\n", result, expected);
        WSI_CHECK(result == expected && (result == VK_SUCCESS) == (pipeline != VK_NULL_HANDLE));
        if (!chain) unnamed = stub.log();
        // Same compiler input as without a chain, or no compilation at all.
        WSI_CHECK(unnamed == (result == VK_SUCCESS ? stub.log() : unnamed.c_str()));
        WSI_CHECK(result == VK_SUCCESS || !stub.log()[0]);
        // A stage has no handle: the name must not move to the module.
        WSI_CHECK(object_name(device, VK_OBJECT_TYPE_SHADER_MODULE,
            reinterpret_cast<uintptr_t>(o.modules[2])) == "<none>");
        vkDestroyPipeline(device, pipeline, nullptr);
    };
    check_chains("compute shader stage", stage_extenders, VK_ERROR_FEATURE_NOT_PRESENT, create);
    check_review_stage_chain("compute shader stage", create);
    WSI_CHECK(unnamed.find("entry=main;") != std::string::npos);
    // The debug name does not extend the pipeline structure itself: like every
    // structure that cannot act there, it is skipped, and names nothing.
    VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        nullptr, VK_OBJECT_TYPE_UNKNOWN, 3, "misplaced"};
    VkComputePipelineCreateInfo info = base_info;
    info.pNext = &name;
    VkPipeline pipeline = VK_NULL_HANDLE;
    stub.clear();
    WSI_CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) ==
        VK_SUCCESS && pipeline);
    WSI_CHECK(unnamed == stub.log());
    WSI_CHECK(object_name(device, VK_OBJECT_TYPE_PIPELINE,
        reinterpret_cast<uintptr_t>(pipeline)) == "<none>");
    WSI_CHECK(object_name(device, VK_OBJECT_TYPE_SHADER_MODULE,
        reinterpret_cast<uintptr_t>(o.modules[2])) == "<none>");
    vkDestroyPipeline(device, pipeline, nullptr);

    name.pNext = &name;
    stub.clear();
    pipeline = reinterpret_cast<VkPipeline>(uintptr_t{1});
    WSI_CHECK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) ==
        VK_ERROR_FEATURE_NOT_PRESENT && !pipeline);
    WSI_CHECK(!stub.log()[0]);
    std::puts("PASS compute pipeline create chain: ignore inapplicable name, reject loop");
}

static void check_graphics_stages(const Device &d, const PipelineObjects &o, const Stub &stub)
{
    const VkDevice device = d.device;
    const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
    DEVICE_FN(vkCreateGraphicsPipelines);
    DEVICE_FN(vkDestroyPipeline);
    DEVICE_FN(vkCreateCommandPool);
    DEVICE_FN(vkDestroyCommandPool);
    DEVICE_FN(vkAllocateCommandBuffers);
    DEVICE_FN(vkBeginCommandBuffer);
    DEVICE_FN(vkCmdBindPipeline);
    DEVICE_FN(vkEndCommandBuffer);
    const VkPipelineShaderStageCreateInfo stages[2] = {
        stage_info(VK_SHADER_STAGE_VERTEX_BIT, o.modules[0], "vertex_main"),
        stage_info(VK_SHADER_STAGE_FRAGMENT_BIT, o.modules[1], "fragment_main")};
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo vertex{};
    vertex.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    vertex.vertexBindingDescriptionCount = 1;
    vertex.pVertexBindingDescriptions = &binding;
    vertex.vertexAttributeDescriptionCount = 1;
    vertex.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{};
    assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkViewport viewport{0, 0, 32, 24, 0, 1};
    const VkRect2D scissor{{0, 0}, {32, 24}};
    VkPipelineViewportStateCreateInfo view{};
    view.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    view.viewportCount = view.scissorCount = 1;
    view.pViewports = &viewport;
    view.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster{};
    raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo samples{};
    samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend{};
    blend.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blending{};
    blending.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    blending.attachmentCount = 1;
    blending.pAttachments = &blend;
    VkGraphicsPipelineCreateInfo base_info{};
    base_info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    base_info.stageCount = 2;
    base_info.pStages = stages;
    base_info.pVertexInputState = &vertex;
    base_info.pInputAssemblyState = &assembly;
    base_info.pViewportState = &view;
    base_info.pRasterizationState = &raster;
    base_info.pMultisampleState = &samples;
    base_info.pColorBlendState = &blending;
    base_info.layout = o.graphics_layout;
    base_info.renderPass = o.render_pass;
    base_info.basePipelineIndex = -1;

    std::string unnamed;
    // chained[i] goes in front of stage i; null leaves that stage unnamed.
    const auto build = [&](const void *chained_vertex, const void *chained_fragment,
                           VkResult expected) {
        VkPipelineShaderStageCreateInfo copy[2] = {stages[0], stages[1]};
        copy[0].pNext = chained_vertex;
        copy[1].pNext = chained_fragment;
        VkGraphicsPipelineCreateInfo info = base_info;
        info.pStages = copy;
        VkPipeline pipeline = reinterpret_cast<VkPipeline>(uintptr_t{1});
        stub.clear();
        const VkResult result = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info,
            nullptr, &pipeline);
        if (result != expected)
            std::printf("vkCreateGraphicsPipelines=%d expected %d\n", result, expected);
        WSI_CHECK(result == expected && (result == VK_SUCCESS) == (pipeline != VK_NULL_HANDLE));
        if (!chained_vertex && !chained_fragment) unnamed = stub.log();
        WSI_CHECK(unnamed == (result == VK_SUCCESS ? stub.log() : unnamed.c_str()));
        WSI_CHECK(result == VK_SUCCESS || !stub.log()[0]);
        for (int i = 0; i < 2; ++i)
            WSI_CHECK(object_name(device, VK_OBJECT_TYPE_SHADER_MODULE,
                reinterpret_cast<uintptr_t>(o.modules[i])) == "<none>");
        vkDestroyPipeline(device, pipeline, nullptr);
    };
    for (int stage = 0; stage < 2; ++stage) {
        const char *const what = stage ? "graphics fragment stage" : "graphics vertex stage";
        const auto create = [&](const void *chain, VkResult expected, const char *) {
            build(stage ? nullptr : chain, stage ? chain : nullptr, expected);
        };
        check_chains(what, stage_extenders, VK_ERROR_FEATURE_NOT_PRESENT, create);
        check_review_stage_chain(what, create);
    }
    VkDebugUtilsObjectNameInfoEXT names[2] = {
        {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, VK_OBJECT_TYPE_UNKNOWN, 1,
            "vertex shader"},
        {VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr, VK_OBJECT_TYPE_UNKNOWN, 2,
            "fragment shader"}};
    build(nullptr, nullptr, VK_SUCCESS);
    build(&names[0], &names[1], VK_SUCCESS);
    WSI_CHECK(unnamed.find("entry=vertex_main;") != std::string::npos &&
        unnamed.find("entry=fragment_main;") != std::string::npos);
    std::puts("PASS graphics pipeline with both stages named: same compiler input as unnamed");

    // One call, an accepted named pipeline beside a refused one (a looping
    // chain on its fragment stage).
    VkPipelineShaderStageCreateInfo named[2] = {stages[0], stages[1]};
    named[0].pNext = &names[0];
    named[1].pNext = &names[1];
    VkBaseInStructure loop{unknown_type, nullptr};
    loop.pNext = &loop;
    VkPipelineShaderStageCreateInfo refused[2] = {stages[0], stages[1]};
    refused[1].pNext = &loop;
    VkGraphicsPipelineCreateInfo batch[2] = {base_info, base_info};
    batch[0].pStages = named;
    batch[1].pStages = refused;
    VkPipeline pipelines[2]{};
    WSI_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 2, batch, nullptr, pipelines) ==
        VK_ERROR_FEATURE_NOT_PRESENT && pipelines[0] && !pipelines[1]);
    vkDestroyPipeline(device, pipelines[0], nullptr);
    {
        // A shader-stage name is inapplicable to the pipeline's own chain.
        VkGraphicsPipelineCreateInfo info = base_info;
        info.pNext = &names[0];
        stub.clear();
        VkPipeline pipeline = VK_NULL_HANDLE;
        WSI_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline) ==
            VK_SUCCESS && pipeline);
        WSI_CHECK(stub.log() == unnamed);
        WSI_CHECK(object_name(device, VK_OBJECT_TYPE_PIPELINE,
            reinterpret_cast<uintptr_t>(pipeline)) == "<none>");
        vkDestroyPipeline(device, pipeline, nullptr);
        std::puts("PASS graphics pipeline chain skips an inapplicable debug name");
    }

    DEVICE_FN(vkCreateRenderPass);
    DEVICE_FN(vkDestroyRenderPass);
    DEVICE_FN(vkCreateFramebuffer);
    DEVICE_FN(vkDestroyFramebuffer);
    DEVICE_FN(vkCreateImage);
    DEVICE_FN(vkDestroyImage);
    DEVICE_FN(vkCreateImageView);
    DEVICE_FN(vkDestroyImageView);
    DEVICE_FN(vkGetImageMemoryRequirements);
    DEVICE_FN(vkBindImageMemory);
    DEVICE_FN(vkCreateBuffer);
    DEVICE_FN(vkDestroyBuffer);
    DEVICE_FN(vkGetBufferMemoryRequirements);
    DEVICE_FN(vkBindBufferMemory);
    DEVICE_FN(vkAllocateMemory);
    DEVICE_FN(vkFreeMemory);
    DEVICE_FN(vkCmdBeginRenderPass);
    DEVICE_FN(vkCmdEndRenderPass);
    DEVICE_FN(vkCmdBindVertexBuffers);
    DEVICE_FN(vkCmdDraw);

    const VkAttachmentDescription attachments[] = {
        {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
        {0, VK_FORMAT_D16_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
    };
    const VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkSubpassDescription subpass{0, VK_PIPELINE_BIND_POINT_GRAPHICS, 0, nullptr,
        1, &color_ref, nullptr, &depth_ref, 0, nullptr};
    const VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr,
        0, 2, attachments, 1, &subpass, 0, nullptr};
    VkRenderPass pass = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);

    const auto allocate_memory = [&](const VkMemoryRequirements &requirements) {
        WSI_CHECK(requirements.memoryTypeBits & 1);
        const VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr,
            requirements.size, 0};
        VkDeviceMemory memory = VK_NULL_HANDLE;
        WSI_CHECK(vkAllocateMemory(device, &info, nullptr, &memory) == VK_SUCCESS);
        return memory;
    };
    VkImage images[2]{};
    VkImageView views[2]{};
    VkDeviceMemory memory[2]{};
    for (unsigned i = 0; i < 2; ++i) {
        const VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0,
            VK_IMAGE_TYPE_2D, attachments[i].format, {32, 24, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT,
            i ? VK_IMAGE_TILING_OPTIMAL : VK_IMAGE_TILING_LINEAR,
            i ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
        WSI_CHECK(vkCreateImage(device, &image, nullptr, &images[i]) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        vkGetImageMemoryRequirements(device, images[i], &requirements);
        memory[i] = allocate_memory(requirements);
        WSI_CHECK(vkBindImageMemory(device, images[i], memory[i], 0) == VK_SUCCESS);

        const VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            nullptr, 0, images[i], VK_IMAGE_VIEW_TYPE_2D, attachments[i].format, {},
            {i ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        WSI_CHECK(vkCreateImageView(device, &view_info, nullptr, &views[i]) == VK_SUCCESS);
    }
    const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        nullptr, 0, pass, 2, views, 32, 24, 1};
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);
    VkClearValue clears[2]{};
    clears[1].depthStencil.depth = 1.0f;
    const VkRenderPassBeginInfo pass_begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        nullptr, pass, framebuffer, scissor, 2, clears};

    const VkBufferCreateInfo buffer_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0,
        3 * binding.stride, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer vertices = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateBuffer(device, &buffer_info, nullptr, &vertices) == VK_SUCCESS);
    VkMemoryRequirements vertex_requirements{};
    vkGetBufferMemoryRequirements(device, vertices, &vertex_requirements);
    const VkDeviceMemory vertex_memory = allocate_memory(vertex_requirements);
    WSI_CHECK(vkBindBufferMemory(device, vertices, vertex_memory, 0) == VK_SUCCESS);
    const VkDeviceSize vertex_offset = 0;

    const VkCommandPoolCreateInfo pool_info{
        VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr,
        VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0};
    VkCommandPool pool = VK_NULL_HANDLE;
    WSI_CHECK(vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkCommandBufferAllocateInfo allocation{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool,
        VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    WSI_CHECK(vkAllocateCommandBuffers(device, &allocation, &cmd) == VK_SUCCESS);
    VkCommandBufferBeginInfo begin{};
    begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;

    VkPipelineDynamicStateCreateInfo dynamic{};
    dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    VkPipelineDepthStencilStateCreateInfo depth{};
    depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    VkGraphicsPipelineCreateInfo info = base_info;
    info.renderPass = pass;
    info.pDepthStencilState = &depth;

    // Graphics creation skips inapplicable nodes and refuses looping chains.
    for (auto chain : {&info.pNext, &vertex.pNext, &assembly.pNext, &view.pNext,
             &raster.pNext, &samples.pNext, &blending.pNext, &dynamic.pNext, &depth.pNext}) {
        info.pDynamicState = chain == &dynamic.pNext ? &dynamic : nullptr;
        *chain = &names[0];
        VkPipeline pipeline = VK_NULL_HANDLE;
        stub.clear();
        WSI_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr,
            &pipeline) == VK_SUCCESS && pipeline);
        WSI_CHECK(unnamed == stub.log());
        WSI_CHECK(vkBeginCommandBuffer(cmd, &begin) == VK_SUCCESS);
        vkCmdBeginRenderPass(cmd, &pass_begin, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &vertex_offset);
        vkCmdDraw(cmd, 3, 1, 0, 0);
        vkCmdEndRenderPass(cmd);
        WSI_CHECK(vkEndCommandBuffer(cmd) == VK_SUCCESS);
        vkDestroyPipeline(device, pipeline, nullptr);

        *chain = &loop;
        pipeline = reinterpret_cast<VkPipeline>(uintptr_t{1});
        stub.clear();
        WSI_CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr,
            &pipeline) == VK_ERROR_FEATURE_NOT_PRESENT && !pipeline);
        WSI_CHECK(!stub.log()[0]);
        *chain = nullptr;
    }
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyBuffer(device, vertices, nullptr);
    vkFreeMemory(device, vertex_memory, nullptr);
    vkDestroyFramebuffer(device, framebuffer, nullptr);
    for (unsigned i = 0; i < 2; ++i) {
        vkDestroyImageView(device, views[i], nullptr);
        vkDestroyImage(device, images[i], nullptr);
        vkFreeMemory(device, memory[i], nullptr);
    }
    vkDestroyRenderPass(device, pass, nullptr);
}

// ---- device creation chain -----------------------------------------------
// vk.xml does not let the debug name extend VkDeviceCreateInfo, so device
// creation skips it, as it skips any structure it does not read, and has to act
// on the private data reservations on both sides of it. The device made by that
// call then takes a name from a sampler's creation chain, while a reserved slot
// holds data for the same sampler.
static void check_device_chain(bool debug_utils)
{
    for (const bool name_first : {true, false}) {
        VkDevicePrivateDataCreateInfo two{
            VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO, nullptr, 2};
        VkDevicePrivateDataCreateInfo four{
            VK_STRUCTURE_TYPE_DEVICE_PRIVATE_DATA_CREATE_INFO, nullptr, 4};
        VkPhysicalDevicePrivateDataFeatures feature{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES, nullptr, VK_TRUE};
        VkDebugUtilsObjectNameInfoEXT name{VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
            nullptr, VK_OBJECT_TYPE_DEVICE, 0, "in the device chain"};
        VkBaseInStructure layer{unknown_type, nullptr};
        const void *head = nullptr;
        if (name_first) {
            // layer, name, feature, 4 slots, 2 slots
            four.pNext = &two;
            feature.pNext = &four;
            name.pNext = &feature;
            layer.pNext = base(&name);
            head = &layer;
        } else {
            // 4 slots, feature, name, layer, 2 slots
            layer.pNext = base(&two);
            name.pNext = &layer;
            feature.pNext = &name;
            four.pNext = &feature;
            head = &four;
        }
        const VkDebugUtilsObjectNameInfoEXT name_given = name;
        const Device d = open_device(debug_utils, head);
        const VkDevice device = d.device;
        const PFN_vkGetDeviceProcAddr gdpa = d.gdpa;
        DEVICE_FN(vkCreatePrivateDataSlotEXT);
        DEVICE_FN(vkDestroyPrivateDataSlotEXT);
        DEVICE_FN(vkSetPrivateDataEXT);
        DEVICE_FN(vkGetPrivateDataEXT);
        DEVICE_FN(vkCreateSampler);
        DEVICE_FN(vkDestroySampler);
        WSI_CHECK(name.pNext == name_given.pNext && name.objectType == name_given.objectType &&
            name.objectHandle == name_given.objectHandle &&
            name.pObjectName == name_given.pObjectName);
        const uint64_t device_key = reinterpret_cast<uintptr_t>(device);
        WSI_CHECK(object_name(device, VK_OBJECT_TYPE_DEVICE, device_key) == "<none>");

        // The reservation: 4 + 2 slots with no memory to be had, and no seventh.
        VkPrivateDataSlot slots[6] = {};
        const VkPrivateDataSlotCreateInfo slot_info{
            VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO, nullptr, 0};
        d.blocks->fail = true;
        d.blocks->refused = 0;
        for (VkPrivateDataSlot &slot : slots)
            WSI_CHECK(vkCreatePrivateDataSlotEXT(device, &slot_info, nullptr, &slot) ==
                VK_SUCCESS && slot);
        WSI_CHECK(!d.blocks->refused);
        VkPrivateDataSlot seventh = VK_NULL_HANDLE;
        WSI_CHECK(vkCreatePrivateDataSlotEXT(device, &slot_info, nullptr, &seventh) ==
            VK_ERROR_OUT_OF_HOST_MEMORY && !seventh && d.blocks->refused == 1);
        d.blocks->fail = false;

        // The name from a creation chain and a reserved slot, on one object.
        const VkDebugUtilsObjectNameInfoEXT sampler_name{
            VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr,
            VK_OBJECT_TYPE_UNKNOWN, 7, "named at creation"};
        VkSamplerCreateInfo info = sampler_info();
        info.pNext = &sampler_name;
        VkSampler sampler = VK_NULL_HANDLE;
        WSI_CHECK(vkCreateSampler(device, &info, nullptr, &sampler) == VK_SUCCESS && sampler);
        const uint64_t key = reinterpret_cast<uintptr_t>(sampler);
        const char *const wanted = debug_utils ? "named at creation" : "<none>";
        WSI_CHECK(vkSetPrivateDataEXT(device, VK_OBJECT_TYPE_SAMPLER, key, slots[5], 0x1122) ==
            VK_SUCCESS);
        uint64_t data = 0;
        vkGetPrivateDataEXT(device, VK_OBJECT_TYPE_SAMPLER, key, slots[5], &data);
        WSI_CHECK(data == 0x1122 &&
            object_name(device, VK_OBJECT_TYPE_SAMPLER, key) == wanted);
        if (debug_utils) {
            // The fixture does read a device name once one is set.
            const VkInstance instance = d.instance;
            INSTANCE_FN(vkSetDebugUtilsObjectNameEXT);
            const VkDebugUtilsObjectNameInfoEXT set{
                VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT, nullptr,
                VK_OBJECT_TYPE_DEVICE, device_key, "set afterwards"};
            WSI_CHECK(vkSetDebugUtilsObjectNameEXT(device, &set) == VK_SUCCESS &&
                object_name(device, VK_OBJECT_TYPE_DEVICE, device_key) == "set afterwards");
        }
        // Destroying the named object retires both annotations.
        vkDestroySampler(device, sampler, nullptr);
        data = 1;
        vkGetPrivateDataEXT(device, VK_OBJECT_TYPE_SAMPLER, key, slots[5], &data);
        WSI_CHECK(!data && object_name(device, VK_OBJECT_TYPE_SAMPLER, key) == "<none>");
        for (VkPrivateDataSlot slot : slots) vkDestroyPrivateDataSlotEXT(device, slot, nullptr);
        close_device(d);
        WSI_CHECK(!live_allocations);
    }
    std::puts("PASS vkCreateDevice: reservations on both sides of a debug name take effect, "
        "the device chain's name is skipped, and the device names a sampler at creation "
        "while a reserved slot holds its data");
}

int main()
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    // Optional: labels, sampler, events, compute, graphics or device.
    const char *only = __argc == 2 ? __argv[1] : nullptr;
    const auto selected = [only](const char *name) { return !only || !std::strcmp(only, name); };

    // With debug utils enabled, and again without it, where the name is one
    // more structure to skip.
    for (const bool debug_utils : {true, false}) {
        if (!debug_utils && only) break;
        std::printf("-- instance %s VK_EXT_debug_utils\n", debug_utils ? "with" : "without");
        // Opens and closes its own devices, so it runs while no other is open.
        if (selected("device")) check_device_chain(debug_utils);
        const Device d = open_device(debug_utils);
        if (debug_utils && selected("labels")) check_label_events(d);
        if (selected("sampler")) check_sampler(d);
        if (selected("events")) check_events_and_query_pools(d);
        if (selected("compute") || selected("graphics")) {
            const Stub stub = load_stub();
            wsi_checks::Allocator object_blocks;
            const PipelineObjects objects = pipeline_objects(d, &object_blocks.callbacks);
            WSI_CHECK(object_blocks.live());
            if (selected("compute")) check_compute_stage(d, objects, stub);
            if (selected("graphics")) check_graphics_stages(d, objects, stub);
            WSI_CHECK(!stub.live());
            // Every child goes before the device (VUID-vkDestroyDevice-device-05137).
            destroy_pipeline_objects(d, objects, &object_blocks.callbacks);
            WSI_CHECK(!object_blocks.live());
        }
        close_device(d);
        WSI_CHECK(!live_allocations);
    }
    std::puts("RESULT: PASS");
    return 0;
}
