// SPDX-License-Identifier: MIT
// Cull mode, front face, triangle topology, the vertex binding and
// VK_EXT_extended_dynamic_state on the WDDM graphics path.
//
// Native (pixels, through a Vulkan loader; vertex.spv and fragment.spv, and for
// raster-push also push-constant.spv and uniform.spv, in the current
// directory):
//   test_vulkan_raster_state.exe raster|raster-push|absent <vulkan-1.dll> [<icd.dll>]
// "raster" needs a miniport with the raster state capability. "raster-push" adds
// culled draws with a push constant, which need a shader compiler that exports
// osvgpu_compiler_compile_spirv_graphics_resources. "absent" needs a miniport
// without the capability and checks that nothing changed for it.
//
// Fixture (the ICD linked with a fake KMT). Draws are not executed: every
// submitted packet is passed to the miniport's encoder and the resulting C997
// methods are checked. Recording rejections (invalid usage) are tested only here.
//   test_vulkan_raster_state_fixture.exe [push-constants | no-raster-bit]
// From windrivers2, run make vulkan-raster-state-replay BUILD=<output-dir>
// VULKAN_FIXTURE_COMPILER_DIR=<staged-x64-compiler-dir>. It assembles the
// shaders and stages the compiler and its runtime DLLs beside the executable.
#ifndef OSVGPU_WDDM_FIXTURE
#include "vulkan_native_probe.hpp"
#endif

#include <vulkan/vulkan.h>
#include <algorithm>

#ifdef OSVGPU_WDDM_FIXTURE
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
extern "C" { // The encoder is C; the header declares it without linkage.
#include "osvgpu/spirv_graphics.h"
}
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#else
#include <windows.h>
#endif

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <set>
#include <string>
#include <vector>

static int checks, failures;
static const char *current_case = "setup";
#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
    std::printf("FAIL %s line %d: %s\n", current_case, __LINE__, #condition); } } while (0)
[[noreturn]] static void probe_fatal()
{
#ifdef OSVGPU_WDDM_FIXTURE
    std::exit(1);
#else
    vulkan_probe::stop("vulkan checks", 1);
#endif
}

#define NEED(condition) do { ++checks; if (!(condition)) { \
    std::printf("FATAL %s line %d: %s\n", current_case, __LINE__, #condition); \
    std::printf("summary checks=%d failures=%d\n", checks, failures + 1); \
    probe_fatal(); } } while (0)

#ifdef OSVGPU_WDDM_FIXTURE
// ---------------------------------------------------------------- fake KMT --
namespace fake {
static bool raster_bit = true;
static bool uniform_bit = true;
static bool occlusion_bit;
static bool d24s8_bit; // Depth draws plus the D24S8 stencil packet (features3 bit 6).
static unsigned reports;
static bool output_bit = false; // tests/test_vulkan_output_state.cpp sets it.
struct allocation { bool live; osvgpu_umd_resource_desc desc; void *backing; };
static allocation allocations[4096];
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
static unsigned allocations_until_failure;
static std::vector<uintptr_t> color_targets;
static std::vector<std::vector<uint8_t>> fragment_programs;
#endif
alignas(16) static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST refs[16];
struct submission {
    osvgpu_wddm_spirv_raster_draw packet;
    osvgpu_spirv_output_state output; // Zero unless the packet has it.
    UINT bytes, count;
    std::vector<uint32_t> push;
    int status;
    // The last reference of a draw with a fragment uniform: its allocation, size
    // and bytes at submission.
    D3DKMT_HANDLE uniform;
    std::vector<unsigned char> uniform_bytes;
};
static std::vector<submission> draws; // Only submissions that draw.
// The color allocation and vertex count of every submission, clears included.
// tests/test_vulkan_native_subpass.cpp reads it.
static std::vector<std::pair<D3DKMT_HANDLE, uint32_t>> targets;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{ const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 0x11; return STATUS_SUCCESS; }
static bool optimal_target_profile;
static bool optimal_target_bit;
static bool optimal_target_16bit;
static bool optimal_target_32bit;
static bool optimal_target_packed;
static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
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
        OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        (uniform_bit ? OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM : 0u) |
        (occlusion_bit ? OSVGPU_UMD_FEATURE2_VULKAN_OCCLUSION : 0u) |
        (raster_bit ? OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE : 0u) |
        (output_bit ? OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE : 0u) |
        // With instancing offered, only the D24S8 rule refuses an instance-rate pipeline.
        (d24s8_bit ? OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT |
            OSVGPU_UMD_FEATURE2_D16_READBACK | OSVGPU_UMD_FEATURE2_SPIRV_INSTANCING |
            OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_INSTANCING : 0u);
    info->features3 = d24s8_bit ? OSVGPU_UMD_FEATURE3_D24S8 : 0u;
    if (optimal_target_profile)
        info->reserved |= OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY |
            OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS;
    if (optimal_target_bit)
        info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_RGBA8_TARGET;
    if (optimal_target_16bit)
        info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_16BIT_TARGET;
    if (optimal_target_32bit)
        info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_32BIT_TARGET;
    if (optimal_target_packed)
        info->features3 |= OSVGPU_UMD_FEATURE3_OPTIMAL_PACKED_TARGET;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{ args->hDevice = 0x22; return STATUS_SUCCESS; }
static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 0x33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = refs;
    args->AllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (allocations_until_failure && !--allocations_until_failure)
        return STATUS_NO_MEMORY;
#endif
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    for (UINT i = 1; i < 4096; ++i) {
        if (allocations[i].live) continue;
        allocations[i] = {true, *desc, const_cast<void *>(info.pSystemMem)};
        info.hAllocation = i;
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MEMORY;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{ allocations[args->phAllocationList[0]].live = false; return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

// The miniport's side of a SPIR-V submission: allocation views from the
// allocation descriptions, then the shared kernel encoder.
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    submission s{};
    s.bytes = args->CommandLength;
    s.count = args->AllocationCount;
    osvgpu_wddm_spirv_output_draw wire{};
    const unsigned char *inner = command_buffer;
    void *report = nullptr;
    uint32_t header[4]{};
    if (s.bytes >= sizeof(header)) std::memcpy(header, inner, sizeof(header));
    if (header[3] == OSVGPU_WDDM_COMMAND_OCCLUSION_DRAW) {
        if (!occlusion_bit || header[0] != OSVGPU_WDDM_COMMAND_MAGIC ||
            header[1] != OSVGPU_WDDM_COMMAND_VERSION || header[2] != s.bytes ||
            s.count < 2 || s.count > 16)
            return STATUS_INVALID_PARAMETER;
        const auto &ref = refs[--s.count];
        if (!ref.WriteOperation || ref.hAllocation >= 4096)
            return STATUS_INVALID_PARAMETER;
        const auto &a = allocations[ref.hAllocation];
        if (!a.live || a.desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
            a.desc.width < OSVGPU_OCCLUSION_REPORT_BYTES || !a.backing)
            return STATUS_INVALID_PARAMETER;
        report = a.backing;
        s.bytes -= sizeof(header);
        inner += sizeof(header);
    }
    if (s.bytes > sizeof(wire) || s.count > OSVGPU_SPIRV_UNIFORM_MAX_REFS)
        return STATUS_INVALID_PARAMETER;
    std::memcpy(&wire, inner, s.bytes);
    s.packet = wire.draw;
    s.output = wire.output;
    const auto &draw = wire.draw.draw.work.pass.draw;
    osvgpu_draw_allocation views[OSVGPU_SPIRV_UNIFORM_MAX_REFS]{};
    uint64_t write_mask = 0;
    for (UINT i = 0; i < s.count; ++i) {
        const auto &a = allocations[refs[i].hAllocation];
        if (!a.live) return STATUS_INVALID_HANDLE;
        views[i] = {0x100000000ull + (uint64_t{refs[i].hAllocation} << 24),
            a.desc.allocation_bytes, a.desc.flags, a.desc.width, a.desc.height,
            a.desc.pitch, a.desc.format};
        if (refs[i].WriteOperation) write_mask |= 1ull << i;
    }
    s.push.resize(OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS);
    size_t words = 0;
    s.status = osvgpu_encode_c997_spirv_submission(&draw, s.bytes, views, s.count,
        write_mask, s.push.data(), s.push.size(), &words);
    s.push.resize(words);
    if (draw.state.vertex_count && s.count >= 5) {
        const auto &last = allocations[refs[s.count - 1].hAllocation];
        const auto *bytes = static_cast<const unsigned char *>(last.backing);
        s.uniform = refs[s.count - 1].hAllocation;
        if (bytes) s.uniform_bytes.assign(bytes, bytes + last.desc.width);
    }
    if (draw.state.vertex_count) draws.push_back(s);
    if (s.count) targets.push_back({refs[0].hAllocation, draw.state.vertex_count});
    if (s.status != OSVGPU_OK) return STATUS_INVALID_PARAMETER;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    if (draw.state.vertex_count && s.count >= 3) {
        const auto *program = static_cast<const uint8_t *>(allocations[refs[2].hAllocation].backing);
        fragment_programs.emplace_back(program, program + OSVGPU_SHADER_HEADER_BYTES + draw.fragment_bytes);
    }
    for (UINT i = 0; i < s.count; ++i) {
        const auto &allocation = allocations[refs[i].hAllocation];
        if (refs[i].WriteOperation && allocation.desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM)
            color_targets.push_back(reinterpret_cast<uintptr_t>(allocation.backing));
    }
#endif
    if (report) {
        // Use distinct high and low halves to exercise 64-bit accumulation.
        const uint64_t value = 0x100000015ull + reports++;
        std::memcpy(report, &value, sizeof(value));
    }
    // The next buffer has exactly the sizes the ICD asked for, so a request too
    // small for a later packet makes that submission fail.
    if (args->NewCommandBufferSize > sizeof(command_buffer) || args->NewAllocationListSize > 16)
        return STATUS_INVALID_PARAMETER;
    args->pNewCommandBuffer = command_buffer;
    args->pNewAllocationList = refs;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{ return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *) { return STATUS_NOT_SUPPORTED; }
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_NOT_SUPPORTED; }

// Values written to one C997 method by the pushbuffer, in order.
static std::vector<uint32_t> method_values(const std::vector<uint32_t> &push, uint32_t method)
{
    std::vector<uint32_t> values;
    for (size_t i = 0; i < push.size();) {
        const uint32_t header = push[i++], kind = header >> 29;
        const uint32_t address = (header & 0x1fffu) << 2, count = (header >> 16) & 0x1fffu;
        if (kind == 4) { // Immediate data.
            if (address == method) values.push_back(count);
            continue;
        }
        for (uint32_t n = 0; n < count && i < push.size(); ++n, ++i)
            if (address + (kind == 1 ? n * 4 : 0) == method) values.push_back(push[i]);
    }
    return values;
}
} // namespace fake

extern const osvgpu_wddm_calls fixture_wddm_calls{
    fake::open_adapter, fake::query_adapter, fake::create_device, fake::create_context,
    fake::create_allocation, fake::destroy_allocation, fake::destroy_context,
    fake::destroy_device, fake::close_adapter, fake::render, fake::signal,
    fake::lock, fake::unlock};
bool fixture_wddm_candidate(LUID) { return true; }
bool fixture_wddm_pin_module() { return true; }
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance,
    const char *);
static bool fixture_adapter(void *, uint32_t index, LUID *luid, bool *candidate, bool *failed)
{
    *failed = false;
    if (index) return false;
    *luid = {0x1234, 0};
    *candidate = true;
    return true;
}
static NTSTATUS fixture_probe(void *, LUID) { return STATUS_SUCCESS; }
static constexpr bool fixture_build = true;
#else
static constexpr bool fixture_build = false;
#endif

// ------------------------------------------------------------------- entry --
#define INSTANCE_FUNCTIONS(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr) \
    X(vkGetPhysicalDeviceFeatures2KHR) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceFormatProperties)
#define DEVICE_FUNCTIONS(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateImage) \
    X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkGetImageSubresourceLayout) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkBindImageMemory) X(vkCreateBuffer) X(vkDestroyBuffer) \
    X(vkGetBufferMemoryRequirements) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) X(vkCreateShaderModule) \
    X(vkDestroyShaderModule) X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreateCommandPool) \
    X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
    X(vkEndCommandBuffer) X(vkResetCommandBuffer) X(vkCmdBeginRenderPass) \
    X(vkCmdEndRenderPass) X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) X(vkCmdDraw) \
    X(vkCmdBindIndexBuffer) X(vkCmdDrawIndexed) X(vkCmdSetViewport) X(vkCmdSetScissor) \
    X(vkCmdCopyImageToBuffer) X(vkCmdPipelineBarrier) X(vkCmdExecuteCommands) \
    X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkQueueSubmit) X(vkWaitForFences) \
    X(vkCmdPushConstants) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) \
    X(vkUpdateDescriptorSets) X(vkCmdBindDescriptorSets) X(vkCmdSetLineWidth) \
    X(vkCmdSetDepthBias) X(vkCmdSetBlendConstants) X(vkCmdSetDepthBounds) \
    X(vkCmdSetStencilCompareMask) X(vkCmdSetStencilWriteMask) X(vkCmdSetStencilReference)
// The commands of VK_EXT_extended_dynamic_state.
#define EXTENDED_FUNCTIONS(X) X(vkCmdSetCullModeEXT) X(vkCmdSetFrontFaceEXT) \
    X(vkCmdSetPrimitiveTopologyEXT) X(vkCmdSetViewportWithCountEXT) \
    X(vkCmdSetScissorWithCountEXT) X(vkCmdBindVertexBuffers2EXT) \
    X(vkCmdSetDepthTestEnableEXT) X(vkCmdSetDepthWriteEnableEXT) \
    X(vkCmdSetDepthCompareOpEXT) X(vkCmdSetDepthBoundsTestEnableEXT) \
    X(vkCmdSetStencilTestEnableEXT) X(vkCmdSetStencilOpEXT)

#define DECLARE(name) static PFN_##name p_##name;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
EXTENDED_FUNCTIONS(DECLARE)
#undef DECLARE
static PFN_vkGetInstanceProcAddr gipa;

static bool push_cases;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;

static int raster_finish(int status)
{
#ifdef OSVGPU_WDDM_FIXTURE
    return status;
#else
    return vulkan_probe::finish("vulkan checks", status);
#endif
}

#ifndef OSVGPU_WDDM_FIXTURE
static void require_setup(bool ready)
{
    ++checks;
    if (!ready)
        vulkan_probe::stop("vulkan setup", 2);
}
#endif

static void create_instance(const char *loader, const char *icd, bool properties2 = true,
    uint32_t api_version = VK_API_VERSION_1_0)
{
#ifdef OSVGPU_WDDM_FIXTURE
    (void)loader;
    (void)icd;
    gipa = vk_icdGetInstanceProcAddr;
#else
    HMODULE module = LoadLibraryA(loader);
    require_setup(module != nullptr);
    gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(
        reinterpret_cast<void *>(GetProcAddress(module, "vkGetInstanceProcAddr")));
    require_setup(gipa != nullptr);
#endif
    auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
#ifdef OSVGPU_WDDM_FIXTURE
    NEED(create);
#else
    require_setup(create != nullptr);
#endif
    const char *names[2] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME};
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = api_version;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = properties2;
    info.ppEnabledExtensionNames = properties2 ? names : names + 1;
#ifndef OSVGPU_WDDM_FIXTURE
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (icd) {
        HMODULE module_icd = LoadLibraryA(icd);
        require_setup(module_icd != nullptr);
#ifdef OSVGPU_OUTPUT_STATE_TEST
        char path[MAX_PATH]{};
        NEED(GetModuleFileNameA(module_icd, path, MAX_PATH));
        std::printf("icd=%s\n", path);
#endif
        driver.pfnGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddrLUNARG>(
            reinterpret_cast<void *>(GetProcAddress(module_icd, "vk_icdGetInstanceProcAddr")));
        require_setup(driver.pfnGetInstanceProcAddr != nullptr);
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        info.pNext = &list;
        info.enabledExtensionCount = properties2 ? 2 : 1;
    }
#endif
#ifdef OSVGPU_WDDM_FIXTURE
    NEED(create(&info, nullptr, &instance) == VK_SUCCESS);
#else
    require_setup(create(&info, nullptr, &instance) == VK_SUCCESS);
#endif
#ifdef OSVGPU_WDDM_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture_adapter,
        fixture_probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#endif
#define LOAD(name) p_##name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); \
    NEED(p_##name || (!properties2 && !std::strcmp(#name, "vkGetPhysicalDeviceFeatures2KHR")));
    // The properties2 command is absent on an instance without its extension.
    const auto features2 = p_vkGetPhysicalDeviceFeatures2KHR;
    INSTANCE_FUNCTIONS(LOAD)
    if (!properties2) p_vkGetPhysicalDeviceFeatures2KHR = features2;
#undef LOAD
    uint32_t count = 1;
    NEED(p_vkEnumeratePhysicalDevices(instance, &count, &physical) == VK_SUCCESS && count == 1);
}

static bool extension_listed()
{
    uint32_t count = 0;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()) ==
        VK_SUCCESS);
    bool found = false;
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME)) {
            CHECK(!found && item.specVersion == VK_EXT_EXTENDED_DYNAMIC_STATE_SPEC_VERSION);
            found = true;
        }
    if (count > 1) { // A short array must report VK_INCOMPLETE.
        uint32_t fewer = count - 1;
        CHECK(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &fewer, list.data()) ==
            VK_INCOMPLETE && fewer == count - 1);
    }
    return found;
}

static VkBool32 reported_feature()
{
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT extended{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    extended.extendedDynamicState = 0x5a;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &extended};
    p_vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    return extended.extendedDynamicState;
}

static bool with_maintenance1; // make_device also enables VK_KHR_maintenance1.

// -1 chains no extended dynamic state feature struct.
static VkResult make_device(bool extension, int feature
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    , bool multiview = false, bool maintenance2 = false, bool renderpass2 = false
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    , bool depth_resolve = false
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    , bool dynamic_rendering = false
#endif
#endif
)
{
    const float priority = 1;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT extended{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT};
    extended.extendedDynamicState = feature > 0 ? VK_TRUE : VK_FALSE;
    const char *names[7];
    uint32_t name_count = 0;
    if (extension) names[name_count++] = VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME;
    if (with_maintenance1) names[name_count++] = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = feature >= 0 ? &extended : nullptr;
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
    VkPhysicalDeviceMultiviewFeatures views{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES};
    if (multiview) {
        const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            gipa(instance, "vkEnumerateDeviceExtensionProperties"));
        NEED(enumerate);
        uint32_t count = 0;
        NEED(enumerate(physical, nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> extensions(count);
        NEED(enumerate(physical, nullptr, &count, extensions.data()) == VK_SUCCESS);
        const auto advertised = std::find_if(extensions.begin(), extensions.end(), [](const auto &entry) {
            return !std::strcmp(entry.extensionName, VK_KHR_MULTIVIEW_EXTENSION_NAME);
        });
        NEED(advertised != extensions.end() && advertised->specVersion >= VK_KHR_MULTIVIEW_SPEC_VERSION);
        VkPhysicalDeviceFeatures2 supported{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &views};
        p_vkGetPhysicalDeviceFeatures2KHR(physical, &supported);
        if (!views.multiview || views.multiviewGeometryShader || views.multiviewTessellationShader)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        const auto query = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
            gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
        if (!query) return VK_ERROR_EXTENSION_NOT_PRESENT;
        VkPhysicalDeviceMultiviewProperties view_limits{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_PROPERTIES};
        VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
            &view_limits};
        query(physical, &properties);
        NEED(properties.properties.limits.maxImageArrayLayers >= 6);
        std::printf("VK_KHR_multiview advertised spec=%u feature=%u views=%u instanceIndex=%u imageLayers=%u\n",
            advertised->specVersion, views.multiview, view_limits.maxMultiviewViewCount,
            view_limits.maxMultiviewInstanceIndex, properties.properties.limits.maxImageArrayLayers);
        if (view_limits.maxMultiviewViewCount < 6 ||
            view_limits.maxMultiviewInstanceIndex < (1u << 27) - 1)
            return VK_ERROR_FEATURE_NOT_PRESENT;
        views.multiview = VK_TRUE;
        views.multiviewGeometryShader = VK_FALSE;
        views.multiviewTessellationShader = VK_FALSE;
        views.pNext = info.pNext ? &extended : nullptr;
        info.pNext = &views;
        names[name_count++] = VK_KHR_MULTIVIEW_EXTENSION_NAME;
    }
    if (maintenance2 || renderpass2) names[name_count++] = VK_KHR_MAINTENANCE_2_EXTENSION_NAME;
    if (maintenance2 || renderpass2) {
        auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            gipa(instance, "vkEnumerateDeviceExtensionProperties"));
        NEED(enumerate);
        uint32_t count = 0;
        NEED(enumerate(physical, nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> entries(count);
        NEED(enumerate(physical, nullptr, &count, entries.data()) == VK_SUCCESS);
        const auto advertised = [&](const char *name, uint32_t version) {
            for (const auto &entry : entries)
                if (!std::strcmp(entry.extensionName, name) && entry.specVersion >= version)
                    return true;
            return false;
        };
        NEED(advertised(VK_KHR_MAINTENANCE_2_EXTENSION_NAME, VK_KHR_MAINTENANCE_2_SPEC_VERSION));
        if (renderpass2)
            NEED(advertised(VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_SPEC_VERSION));
    }
    if (renderpass2) names[name_count++] = VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME;
#ifdef OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE
    if (depth_resolve) {
        uint32_t count = 0;
        NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> entries(count);
        NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, entries.data()) == VK_SUCCESS);
        NEED(std::any_of(entries.begin(), entries.end(), [](const auto &item) {
            return !std::strcmp(item.extensionName, VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME);
        }));
        names[name_count++] = VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME;
    }
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    VkPhysicalDeviceDynamicRenderingFeatures dynamic{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    if (dynamic_rendering) {
        uint32_t count = 0;
        NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> entries(count);
        NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, entries.data()) == VK_SUCCESS);
        const auto has = [&](const char *name) {
            return std::any_of(entries.begin(), entries.end(), [&](const auto &item) {
                return !std::strcmp(item.extensionName, name);
            });
        };
        NEED(has(VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME));
        NEED(has(VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME));
        VkPhysicalDeviceFeatures2 queried{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &dynamic};
        p_vkGetPhysicalDeviceFeatures2KHR(physical, &queried);
        NEED(dynamic.dynamicRendering == VK_TRUE);
        names[name_count++] = VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME;
        names[name_count++] = VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME;
        dynamic.pNext = const_cast<void *>(info.pNext);
        info.pNext = &dynamic;
    }
#endif
#endif
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = name_count;
    info.ppEnabledExtensionNames = names;
    return p_vkCreateDevice(physical, &info, nullptr, &device);
}

template <typename Function>
static void load_one(Function &function, const char *name)
{
    function = reinterpret_cast<Function>(p_vkGetDeviceProcAddr(device, name));
    if (!function) std::printf("missing %s\n", name);
    NEED(function);
}

static void load_device_functions()
{
#define LOAD(name) load_one(p_##name, #name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    p_vkGetDeviceQueue(device, 0, 0, &queue);
}

static int extended_resolved()
{
    int resolved = 0;
#define LOAD(name) p_##name = reinterpret_cast<PFN_##name>(p_vkGetDeviceProcAddr(device, #name)); \
    resolved += p_##name != nullptr;
    EXTENDED_FUNCTIONS(LOAD)
#undef LOAD
    return resolved;
}

// ------------------------------------------------------------------- scene --
static constexpr uint32_t extent = 64;
static constexpr VkDeviceSize vertex_bytes = 65536 * 16; // Index 0xffff is a vertex.
// Byte offsets of the vertex sets.
static constexpr VkDeviceSize at_pair = 0, at_strip = 96, at_fan = 160, at_odd = 228;

static VkImage image;
static VkImageView view;
static VkBuffer readback, vertex, indices;
static VkDeviceMemory image_memory, readback_memory, vertex_memory, index_memory;
static const unsigned char *pixels;
static VkRenderPass pass;
static VkFramebuffer framebuffer;
static VkShaderModule vertex_shader, fragment_shader;
// Vertices and indices in one buffer: the triangle pair at 0, the indices 0..5
// at byte 96, past the vertices.
static VkBuffer both;
static VkDeviceMemory both_memory;
static constexpr VkDeviceSize both_bytes = 256, both_indices = 96;
static VkPipelineLayout layout;
static VkCommandPool pool;
static VkCommandBuffer command, secondary;
static VkFence fence;

static uint32_t memory_type(uint32_t bits)
{
    VkPhysicalDeviceMemoryProperties memory;
    p_vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    const VkMemoryPropertyFlags wanted =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & wanted) == wanted)
            return i;
    NEED(false);
    return 0;
}

static VkDeviceMemory allocate(const VkMemoryRequirements &requirements)
{
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    info.allocationSize = requirements.size;
    info.memoryTypeIndex = memory_type(requirements.memoryTypeBits);
    VkDeviceMemory memory = VK_NULL_HANDLE;
    NEED(p_vkAllocateMemory(device, &info, nullptr, &memory) == VK_SUCCESS);
    return memory;
}

static VkBuffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkDeviceMemory &memory)
{
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    VkBuffer buffer;
    NEED(p_vkCreateBuffer(device, &info, nullptr, &buffer) == VK_SUCCESS);
    VkMemoryRequirements requirements;
    p_vkGetBufferMemoryRequirements(device, buffer, &requirements);
    memory = allocate(requirements);
    NEED(p_vkBindBufferMemory(device, buffer, memory, 0) == VK_SUCCESS);
    return buffer;
}

static VkShaderModule load_shader(const char *file)
{
    static uint32_t code[4096];
    char path[MAX_PATH];
    if (fixture_build) { // Beside the executable.
        NEED(GetModuleFileNameA(nullptr, path, sizeof(path)));
        std::strcpy(std::strrchr(path, '\\') + 1, file);
    } else {
        std::strcpy(path, file);
    }
    FILE *input = std::fopen(path, "rb");
    NEED(input);
    const size_t bytes = std::fread(code, 1, sizeof(code), input);
    std::fclose(input);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = code;
    VkShaderModule module;
    NEED(p_vkCreateShaderModule(device, &info, nullptr, &module) == VK_SUCCESS);
    return module;
}

static void fill_geometry()
{
    void *data;
    NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    std::memset(data, 0, vertex_bytes);
    auto put = [&](VkDeviceSize at, std::initializer_list<std::pair<float, float>> points) {
        for (const auto &point : points) {
            const float value[4] = {point.first, point.second, 0.5f, 1};
            std::memcpy(static_cast<unsigned char *>(data) + at, value, sizeof(value));
            at += sizeof(value);
        }
    };
    // Framebuffer coordinates have y down. On screen the left triangle winds
    // counter-clockwise and the right one clockwise.
    put(at_pair, {{-0.9f, -0.8f}, {-0.9f, 0.8f}, {-0.1f, -0.8f},
        {0.1f, -0.8f}, {0.9f, -0.8f}, {0.1f, 0.8f}});
    // A quad in strip order; both strip triangles wind counter-clockwise.
    put(at_strip, {{-0.8f, -0.8f}, {-0.8f, 0.8f}, {0.8f, -0.8f}, {0.8f, 0.8f}});
    // The quad in fan order: top left, bottom left, bottom right, top right.
    put(at_fan, {{-0.8f, -0.8f}, {-0.8f, 0.8f}, {0.8f, 0.8f}, {0.8f, -0.8f}});
    // The right triangle again, at an offset that no stride divides.
    put(at_odd, {{0.1f, -0.8f}, {0.9f, -0.8f}, {0.1f, 0.8f}});
    // The strip's last corner as vertex 0xffff after the strip's first three.
    put(65535 * 16, {{0.8f, 0.8f}});
    p_vkUnmapMemory(device, vertex_memory);
    NEED(p_vkMapMemory(device, index_memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    const uint16_t values[8] = {0, 1, 2, 0xffff, 0, 1, 2, 3};
    std::memcpy(data, values, sizeof(values));
    // Indices 8..11: the strip quad, relative to the start of the buffer.
    const uint16_t strip[4] = {at_strip / 16, at_strip / 16 + 1, at_strip / 16 + 2, 0xffff};
    std::memcpy(static_cast<unsigned char *>(data) + sizeof(values), strip, sizeof(strip));
    p_vkUnmapMemory(device, index_memory);
    NEED(p_vkMapMemory(device, both_memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    void *source;
    NEED(p_vkMapMemory(device, vertex_memory, 0, VK_WHOLE_SIZE, 0, &source) == VK_SUCCESS);
    std::memset(data, 0, both_bytes);
    std::memcpy(data, source, both_indices);
    p_vkUnmapMemory(device, vertex_memory);
    const uint16_t six[6] = {0, 1, 2, 3, 4, 5};
    std::memcpy(static_cast<unsigned char *>(data) + both_indices, six, sizeof(six));
    p_vkUnmapMemory(device, both_memory);
}

#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_OUTPUT_STATE_TEST)
static VkPipeline make_layered_test_pipeline(VkRenderPass layered_pass, uint32_t subpass, bool with_depth);

#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
static bool renderpass2_trial;
#endif
#ifndef OSVGPU_WDDM_FIXTURE
static void check_layered_image_limits(const VkImageCreateInfo &image, const char *format)
{
    auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(properties);
    VkImageFormatProperties limits{};
    NEED(properties(physical, image.format, image.imageType, image.tiling,
        image.usage, image.flags, &limits) == VK_SUCCESS);
    std::printf("%s reported array layers=%u, requested=%u\n",
        format, limits.maxArrayLayers, image.arrayLayers);
    NEED(limits.maxArrayLayers >= image.arrayLayers);
    NEED(limits.maxMipLevels >= image.mipLevels && (limits.sampleCounts & image.samples));
    NEED(limits.maxExtent.width >= image.extent.width &&
        limits.maxExtent.height >= image.extent.height &&
        limits.maxExtent.depth >= image.extent.depth);

}
#endif

static void check_layered_storage(bool view_local, [[maybe_unused]] bool maintenance2,
    bool with_depth, bool split_depth = false)
{
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.extent = {extent, extent, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage single;
    NEED(p_vkCreateImage(device, &image_info, nullptr, &single) == VK_SUCCESS);
    VkMemoryRequirements requirements;
    p_vkGetImageMemoryRequirements(device, single, &requirements);
    p_vkDestroyImage(device, single, nullptr);
    VkImage layered;
    image_info.arrayLayers = 6;
    if (!fixture_build) std::printf("sparse view mask=0x%x with attachment base layer 1\n",
        view_local ? 0x1u : 0x11u);
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    if (maintenance2) {
        PFN_vkGetPhysicalDeviceImageFormatProperties image_format_properties;
        image_format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
            gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
        NEED(image_format_properties);
        auto get_features = reinterpret_cast<PFN_vkGetPhysicalDeviceFeatures>(
            gipa(instance, "vkGetPhysicalDeviceFeatures"));
        NEED(get_features);
        VkPhysicalDeviceFeatures features{};
        get_features(physical, &features);
        NEED(features.tessellationShader == VK_FALSE);
        VkImageFormatProperties properties{};
        const VkImageCreateFlags block = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT |
            VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT;
        NEED(image_format_properties(physical, VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT, block, &properties) ==
            VK_ERROR_FORMAT_NOT_SUPPORTED);
        image_info.format = VK_FORMAT_B8G8R8A8_UNORM;
        image_info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
        NEED(image_format_properties(physical, image_info.format, VK_IMAGE_TYPE_2D,
            image_info.tiling, image_info.usage, 0, &properties) == VK_ERROR_FORMAT_NOT_SUPPORTED);
        NEED(image_format_properties(physical, image_info.format, VK_IMAGE_TYPE_2D,
            image_info.tiling, image_info.usage, image_info.flags, &properties) == VK_SUCCESS);
    }
#else
    (void)maintenance2;
#endif
#ifndef OSVGPU_WDDM_FIXTURE
    check_layered_image_limits(image_info, "RGBA8");
#endif
    NEED(p_vkCreateImage(device, &image_info, nullptr, &layered) == VK_SUCCESS);
    VkMemoryRequirements layered_requirements;
    p_vkGetImageMemoryRequirements(device, layered, &layered_requirements);
    NEED(layered_requirements.size == requirements.size * image_info.arrayLayers);
    auto layered_memory = allocate(layered_requirements);
#ifdef OSVGPU_WDDM_FIXTURE
    const auto live_allocations = [] {
        std::set<uintptr_t> backing;
        for (const auto &allocation : fake::allocations)
            if (allocation.live)
                backing.insert(reinterpret_cast<uintptr_t>(allocation.backing));
        return backing;
    };
    const auto before = live_allocations();
    fake::allocations_until_failure = 4;
    NEED(p_vkBindImageMemory(device, layered, layered_memory, 0) == VK_ERROR_OUT_OF_DEVICE_MEMORY);
    NEED(live_allocations() == before);
#endif
    NEED(p_vkBindImageMemory(device, layered, layered_memory, 0) == VK_SUCCESS);
    void *mapping = nullptr;
    NEED(p_vkMapMemory(device, layered_memory, 0, VK_WHOLE_SIZE, 0, &mapping) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    const auto bound = live_allocations();
#endif
    for (uint32_t layer = 0; layer < image_info.arrayLayers; ++layer) {
        const VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, layer};
        VkSubresourceLayout layout;
        p_vkGetImageSubresourceLayout(device, layered, &subresource, &layout);
        NEED(layout.offset == requirements.size * layer);
#ifdef OSVGPU_WDDM_FIXTURE
        NEED(bound.count(reinterpret_cast<uintptr_t>(mapping) + layout.offset) == 1);
#endif
        NEED(layout.arrayPitch == requirements.size && layout.rowPitch >= extent * 4);
    }
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = layered;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
#ifdef OSVGPU_INTERNAL_VULKAN_MAINTENANCE2
    VkImageViewUsageCreateInfo restricted{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    if (maintenance2) {
        view_info.pNext = &restricted;
        restricted.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }
#endif
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 1, 5};
    VkImageView layered_view;
    NEED(p_vkCreateImageView(device, &view_info, nullptr, &layered_view) == VK_SUCCESS);
    const VkAttachmentDescription attachment{0, view_info.format, VK_SAMPLE_COUNT_1_BIT,
        VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL};
    VkImage depth_image{};
    VkDeviceMemory depth_memory{};
    VkImageView depth_view{};
    if (with_depth) {
        auto depth_info = image_info;
        depth_info.format = VK_FORMAT_D16_UNORM;
        depth_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        depth_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
#ifndef OSVGPU_WDDM_FIXTURE
        check_layered_image_limits(depth_info, "D16");
#endif
        NEED(p_vkCreateImage(device, &depth_info, nullptr, &depth_image) == VK_SUCCESS);
        VkMemoryRequirements depth_requirements;
        p_vkGetImageMemoryRequirements(device, depth_image, &depth_requirements);
        depth_memory = allocate(depth_requirements);
        NEED(p_vkBindImageMemory(device, depth_image, depth_memory, 0) == VK_SUCCESS);
        auto depth_view_info = view_info;
        depth_view_info.image = depth_image;
        depth_view_info.format = depth_info.format;
        depth_view_info.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 6};
        NEED(p_vkCreateImageView(device, &depth_view_info, nullptr, &depth_view) == VK_SUCCESS);
    }
    const VkAttachmentDescription attachments[] = {attachment,
        {0, VK_FORMAT_D16_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
         VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
         VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL}};
    const VkAttachmentReference depth_ref{1, split_depth ?
        VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_STENCIL_READ_ONLY_OPTIMAL :
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    if (with_depth) subpass.pDepthStencilAttachment = &depth_ref;
    const VkSubpassDescription subpasses[] = {subpass, subpass};
    const uint32_t masks[] = {view_local ? 1u : 0x11u, 0x10u};
    const int32_t offsets[] = {-4, 0, 0};
    VkSubpassDependency dependencies[] = {
        {0, 1, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_DEPENDENCY_VIEW_LOCAL_BIT | VK_DEPENDENCY_BY_REGION_BIT},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, 0},
        {1, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, 0},
    };
    if (with_depth) {
        dependencies[1].srcStageMask |= VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
        dependencies[1].srcAccessMask |= VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    }
    VkRenderPassMultiviewCreateInfo multiview{VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO};
    multiview.subpassCount = view_local ? 2 : 1;
    multiview.pViewMasks = masks;
    if (view_local) {
        multiview.dependencyCount = 3;
        multiview.pViewOffsets = offsets;
    }
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, &multiview};
    pass_info.attachmentCount = with_depth ? 2 : 1;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = multiview.subpassCount;
    pass_info.pSubpasses = subpasses;
    pass_info.dependencyCount = view_local ? multiview.dependencyCount : 1;
    pass_info.pDependencies = view_local ? dependencies : &dependencies[1];
    VkRenderPass layered_pass;
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    PFN_vkCmdBeginRenderPass2KHR begin2{};
    PFN_vkCmdNextSubpass2KHR next2{};
    PFN_vkCmdEndRenderPass2KHR end2{};
    if (renderpass2_trial) {
        PFN_vkCreateRenderPass2KHR create2;
        load_one(create2, "vkCreateRenderPass2KHR");
        load_one(begin2, "vkCmdBeginRenderPass2KHR");
        load_one(next2, "vkCmdNextSubpass2KHR");
        load_one(end2, "vkCmdEndRenderPass2KHR");
        const VkAttachmentDescription2 attachment2{VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2,
            nullptr, attachment.flags, attachment.format, attachment.samples, attachment.loadOp,
            attachment.storeOp, attachment.stencilLoadOp, attachment.stencilStoreOp,
            attachment.initialLayout, attachment.finalLayout};
        const VkAttachmentReference2 color2{VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr,
            color.attachment, color.layout, VK_IMAGE_ASPECT_COLOR_BIT};
        VkSubpassDescription2 subpasses2[2]{};
        for (unsigned i = 0; i < 2; ++i) {
            auto &description = subpasses2[i];
            description.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2;
            description.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            description.viewMask = masks[i];
            description.colorAttachmentCount = 1;
            description.pColorAttachments = &color2;
        }
        VkSubpassDependency2 dependencies2[3]{};
        for (unsigned i = 0; i < 3; ++i) {
            const auto &d = dependencies[i];
            dependencies2[i] = {VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, nullptr,
                d.srcSubpass, d.dstSubpass, d.srcStageMask, d.dstStageMask,
                d.srcAccessMask, d.dstAccessMask, d.dependencyFlags, offsets[i]};
        }
        const VkRenderPassCreateInfo2 pass2{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2,
            nullptr, 0, 1, &attachment2, 2, subpasses2, 3, dependencies2, 0, nullptr};
        NEED(create2(device, &pass2, nullptr, &layered_pass) == VK_SUCCESS);
    } else
#endif
    {
        NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &layered_pass) == VK_SUCCESS);
    }
    const VkImageView views[] = {layered_view, depth_view};
    const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        nullptr, 0, layered_pass, pass_info.attachmentCount, views, extent, extent, 1};
    VkFramebuffer layered_framebuffer;
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &layered_framebuffer) == VK_SUCCESS);
#ifndef OSVGPU_WDDM_FIXTURE
    auto untouched_view_info = view_info;
    untouched_view_info.pNext = nullptr;
    untouched_view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    untouched_view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView untouched_view{};
    NEED(p_vkCreateImageView(device, &untouched_view_info, nullptr, &untouched_view) == VK_SUCCESS);
    auto untouched_subpass = subpass;
    untouched_subpass.pDepthStencilAttachment = nullptr;
    auto untouched_pass_info = pass_info;
    untouched_pass_info.attachmentCount = 1;
    untouched_pass_info.pSubpasses = &untouched_subpass;
    untouched_pass_info.pNext = nullptr;
    untouched_pass_info.subpassCount = 1;
    untouched_pass_info.dependencyCount = 1;
    untouched_pass_info.pDependencies = &dependencies[1];
    VkRenderPass untouched_pass{};
    NEED(p_vkCreateRenderPass(device, &untouched_pass_info, nullptr, &untouched_pass) == VK_SUCCESS);
    auto untouched_framebuffer_info = framebuffer_info;
    untouched_framebuffer_info.renderPass = untouched_pass;
    untouched_framebuffer_info.attachmentCount = 1;
    untouched_framebuffer_info.pAttachments = &untouched_view;
    VkFramebuffer untouched_framebuffer{};
    NEED(p_vkCreateFramebuffer(device, &untouched_framebuffer_info, nullptr, &untouched_framebuffer) == VK_SUCCESS);
#endif
    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool layered_pool;
    NEED(p_vkCreateCommandPool(device, &pool_info, nullptr, &layered_pool) == VK_SUCCESS);
    const VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, layered_pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer layered_command;
    NEED(p_vkAllocateCommandBuffers(device, &allocate_info, &layered_command) == VK_SUCCESS);
    PFN_vkCreateQueryPool create_query;
    PFN_vkDestroyQueryPool destroy_query;
    PFN_vkCmdResetQueryPool reset_query;
    PFN_vkCmdBeginQuery begin_query;
    PFN_vkCmdEndQuery end_query;
    PFN_vkGetQueryPoolResults get_query;
    load_one(create_query, "vkCreateQueryPool");
    load_one(destroy_query, "vkDestroyQueryPool");
    load_one(reset_query, "vkCmdResetQueryPool");
    load_one(begin_query, "vkCmdBeginQuery");
    load_one(end_query, "vkCmdEndQuery");
    load_one(get_query, "vkGetQueryPoolResults");
    const VkQueryPoolCreateInfo query_info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
        nullptr, 0, VK_QUERY_TYPE_OCCLUSION, 4, 0};
    VkQueryPool query_pool;
    NEED(create_query(device, &query_info, nullptr, &query_pool) == VK_SUCCESS);
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(layered_command, &begin) == VK_SUCCESS);
    reset_query(layered_command, query_pool, 0, 4);
    VkClearValue clears[2]{{{{0, 1, 0, 1}}}};
    clears[1].depthStencil = {1.0f, 0};
    const VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        layered_pass, layered_framebuffer, {{0, 0}, {extent, extent}}, pass_info.attachmentCount, clears};
    VkPipeline layered_pipeline = make_layered_test_pipeline(layered_pass, 0, with_depth);
    VkPipeline second_pipeline{};
    if (view_local) second_pipeline = make_layered_test_pipeline(layered_pass, 1, false);
    VkDeviceMemory triangle_memory;
    const VkBuffer triangle = make_buffer(48, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, triangle_memory);
    void *geometry = nullptr;
    NEED(p_vkMapMemory(device, triangle_memory, 0, VK_WHOLE_SIZE, 0, &geometry) == VK_SUCCESS);
    const float vertices[] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1};
    std::memcpy(geometry, vertices, sizeof(vertices));
    p_vkUnmapMemory(device, triangle_memory);
    const VkDeviceSize offset = 0;
#ifndef OSVGPU_WDDM_FIXTURE
    const VkClearValue untouched_clear{{{0, 0, 1, 1}}};
    const VkRenderPassBeginInfo untouched_render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        nullptr, untouched_pass, untouched_framebuffer, render.renderArea, 1, &untouched_clear};
    p_vkCmdBeginRenderPass(layered_command, &untouched_render, VK_SUBPASS_CONTENTS_INLINE);
    p_vkCmdEndRenderPass(layered_command);
#endif
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    const VkSubpassBeginInfo begin_info{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO, nullptr,
        VK_SUBPASS_CONTENTS_INLINE};
    const VkSubpassEndInfo end_info{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
    if (renderpass2_trial) begin2(layered_command, &render, &begin_info);
    else
#endif
        p_vkCmdBeginRenderPass(layered_command, &render, VK_SUBPASS_CONTENTS_INLINE);
    p_vkCmdBindPipeline(layered_command, VK_PIPELINE_BIND_POINT_GRAPHICS, layered_pipeline);
    p_vkCmdBindVertexBuffers(layered_command, 0, 1, &triangle, &offset);
    if (!view_local && !with_depth) begin_query(layered_command, query_pool, 1, 0);
    p_vkCmdDraw(layered_command, 3, 1, 0, 0);
    if (!view_local && !with_depth) end_query(layered_command, query_pool, 1);
    if (view_local) {
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
        if (renderpass2_trial) next2(layered_command, &begin_info, &end_info);
        else
#endif
        {
            PFN_vkCmdNextSubpass next;
            load_one(next, "vkCmdNextSubpass");
            next(layered_command, VK_SUBPASS_CONTENTS_INLINE);
        }
        p_vkCmdBindPipeline(layered_command, VK_PIPELINE_BIND_POINT_GRAPHICS, second_pipeline);
        p_vkCmdBindVertexBuffers(layered_command, 0, 1, &triangle, &offset);
        p_vkCmdDraw(layered_command, 3, 1, 0, 0);
    }
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    if (renderpass2_trial) end2(layered_command, &end_info);
    else
#endif
        p_vkCmdEndRenderPass(layered_command);
#ifndef OSVGPU_WDDM_FIXTURE
    constexpr VkDeviceSize layer_bytes = extent * extent * 4;
    VkDeviceMemory readback_memory;
    const VkDeviceSize readback_size = (with_depth ? 4 : 3) * layer_bytes;
    VkBuffer readback = make_buffer(readback_size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        readback_memory);
    VkBufferImageCopy copies[3]{};
    for (unsigned i = 0; i < 2; ++i) {
        copies[i].bufferOffset = i * layer_bytes;
        copies[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1 + 4 * i, 1};
        copies[i].imageExtent = {extent, extent, 1};
    }
    copies[2].bufferOffset = 2 * layer_bytes;
    copies[2].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copies[2].imageExtent = {extent, extent, 1};
    p_vkCmdCopyImageToBuffer(layered_command, layered, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        readback, 3, copies);
    if (with_depth) {
        for (unsigned i = 0; i < 2; ++i) {
            VkBufferImageCopy depth_copy{};
            depth_copy.bufferOffset = 3 * layer_bytes + i * layer_bytes / 2;
            depth_copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 4 * i, 1};
            depth_copy.imageExtent = {extent, extent, 1};
            p_vkCmdCopyImageToBuffer(layered_command, depth_image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                readback, 1, &depth_copy);
        }
    }
    const VkBufferMemoryBarrier host_read{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, readback, 0, readback_size};
    p_vkCmdPipelineBarrier(layered_command, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host_read, 0, nullptr);
#endif
    NEED(p_vkEndCommandBuffer(layered_command) == VK_SUCCESS);
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr,
        1, &layered_command, 0, nullptr};
    VkFence completion;
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NEED(p_vkCreateFence(device, &fence_info, nullptr, &completion) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    fake::color_targets.clear();
    fake::fragment_programs.clear();
    fake::reports = 0;
#endif
    p_vkGetDeviceQueue(device, 0, 0, &queue);
    NEED(p_vkQueueSubmit(queue, 1, &submit, completion) == VK_SUCCESS);
    NEED(p_vkWaitForFences(device, 1, &completion, VK_TRUE, 1000000000) == VK_SUCCESS);
#ifdef OSVGPU_WDDM_FIXTURE
    const auto address = reinterpret_cast<uintptr_t>(mapping);
    const auto first = address + requirements.size;
    const auto fifth = address + 5 * requirements.size;
    const std::vector<uintptr_t> expected{first, fifth, first, fifth};
    NEED(fake::color_targets == expected);
    NEED(fake::fragment_programs.size() == 2);
    NEED(fake::fragment_programs[0] != fake::fragment_programs[1]);
#else
    void *readback_mapping = nullptr;
    NEED(p_vkMapMemory(device, readback_memory, 0, VK_WHOLE_SIZE, 0, &readback_mapping) == VK_SUCCESS);
    const auto *pixels = static_cast<const uint8_t *>(readback_mapping);
    for (unsigned i = 0; i < 2; ++i) {
        const auto *pixel = pixels + i * layer_bytes + (2 * extent + 2) * 4;
        std::printf("layer %u pixel %u %u %u %u\n", 1 + 4 * i, pixel[0], pixel[1], pixel[2], pixel[3]);
        NEED(pixel[0] == (i ? 255 : 0) && pixel[1] == 0 && pixel[2] == 0 && pixel[3] == 255);
        const auto *clear_pixel = pixels + i * layer_bytes +
            ((extent - 2) * extent + extent - 2) * 4;
        std::printf("layer %u clear %u %u %u %u\n", 1 + 4 * i,
            clear_pixel[0], clear_pixel[1], clear_pixel[2], clear_pixel[3]);
        NEED(clear_pixel[0] == 0 && clear_pixel[1] == 255 &&
             clear_pixel[2] == 0 && clear_pixel[3] == 255);
    }
    const uint8_t blue[] = {0, 0, 255, 255};
    for (uint32_t pixel = 0; pixel < extent * extent; ++pixel)
        NEED(!std::memcmp(pixels + 2 * layer_bytes + pixel * 4, blue, sizeof(blue)));
    std::printf("layer 0 unchanged blue pixels=%u\n", extent * extent);
    if (with_depth) {
        for (unsigned i = 0; i < 2; ++i) {
            uint16_t depth_value = 0;
            std::memcpy(&depth_value, pixels + 3 * layer_bytes + i * layer_bytes / 2 +
                (2 * extent + 2) * 2, sizeof(depth_value));
            const int expected = i ? 49151 : 16384;
            std::printf("depth layer %u = %u\n", 4 * i, depth_value);
            NEED(std::abs(int(depth_value) - expected) <= 1);
            uint16_t depth_clear = 0;
            std::memcpy(&depth_clear, pixels + 3 * layer_bytes + i * layer_bytes / 2 +
                ((extent - 2) * extent + extent - 2) * 2, sizeof(depth_clear));
            std::printf("depth layer %u clear = %u\n", 4 * i, depth_clear);
            NEED(depth_clear == 65535);
        }
    }
    p_vkUnmapMemory(device, readback_memory);
    p_vkDestroyBuffer(device, readback, nullptr);
    p_vkFreeMemory(device, readback_memory, nullptr);
#endif
    if (!view_local && !with_depth) {
    uint64_t results[4][2]{};
    NEED(get_query(device, query_pool, 0, 4, sizeof(results), results, sizeof(results[0]),
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_NOT_READY);
    NEED(results[0][1] == 0 && results[1][1] == 1 && results[2][1] == 1 && results[3][1] == 0);
#ifdef OSVGPU_WDDM_FIXTURE
    NEED(results[1][0] == 0x100000015ull && results[2][0] == 0x100000016ull);
#else
    NEED(results[1][0] && results[1][0] == results[2][0]);
#endif
    }
    destroy_query(device, query_pool, nullptr);
    p_vkDestroyFence(device, completion, nullptr);
    p_vkDestroyCommandPool(device, layered_pool, nullptr);
    p_vkDestroyBuffer(device, triangle, nullptr);
    p_vkFreeMemory(device, triangle_memory, nullptr);
    p_vkDestroyPipeline(device, layered_pipeline, nullptr);
    if (second_pipeline) p_vkDestroyPipeline(device, second_pipeline, nullptr);
    p_vkDestroyPipelineLayout(device, layout, nullptr);
    p_vkDestroyShaderModule(device, vertex_shader, nullptr);
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
#ifndef OSVGPU_WDDM_FIXTURE
    p_vkDestroyFramebuffer(device, untouched_framebuffer, nullptr);
    p_vkDestroyRenderPass(device, untouched_pass, nullptr);
    p_vkDestroyImageView(device, untouched_view, nullptr);
#endif
    p_vkDestroyFramebuffer(device, layered_framebuffer, nullptr);
    p_vkDestroyRenderPass(device, layered_pass, nullptr);
    p_vkDestroyImageView(device, layered_view, nullptr);
    if (with_depth) {
        p_vkDestroyImageView(device, depth_view, nullptr);
        p_vkDestroyImage(device, depth_image, nullptr);
        p_vkFreeMemory(device, depth_memory, nullptr);
    }
    p_vkUnmapMemory(device, layered_memory);
    p_vkDestroyImage(device, layered, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    NEED(live_allocations() == before);
#endif
    p_vkFreeMemory(device, layered_memory, nullptr);
}
#endif


static void create_resources(VkFormat format = VK_FORMAT_R8G8B8A8_UNORM,
    VkImageTiling tiling = VK_IMAGE_TILING_LINEAR, VkDeviceSize max_bytes = VK_WHOLE_SIZE, uint32_t texel_bytes = 4)
{
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {extent, extent, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = tiling;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    NEED(p_vkCreateImage(device, &image_info, nullptr, &image) == VK_SUCCESS);
    VkMemoryRequirements requirements;
    p_vkGetImageMemoryRequirements(device, image, &requirements);
    NEED(requirements.size <= max_bytes);
    image_memory = allocate(requirements);
    NEED(p_vkBindImageMemory(device, image, image_memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = image;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = image_info.format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    NEED(p_vkCreateImageView(device, &view_info, nullptr, &view) == VK_SUCCESS);
    readback = make_buffer(extent * extent * texel_bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        readback_memory);
    void *mapped;
    NEED(p_vkMapMemory(device, readback_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
    pixels = static_cast<const unsigned char *>(mapped);
    vertex = make_buffer(vertex_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vertex_memory);
    indices = make_buffer(256, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, index_memory);
    both = make_buffer(both_bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT, both_memory);
    fill_geometry();

    VkAttachmentDescription attachment{};
    attachment.format = image_info.format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    const VkSubpassDependency dependency{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, 0};
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &attachment;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &dependency;
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = pass;
    framebuffer_info.attachmentCount = 1;
    framebuffer_info.pAttachments = &view;
    framebuffer_info.width = framebuffer_info.height = extent;
    framebuffer_info.layers = 1;
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);
    vertex_shader = load_shader("vertex.spv");
    fragment_shader = load_shader("fragment.spv");
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    NEED(p_vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = pool;
    allocate_info.commandBufferCount = 1;
    NEED(p_vkAllocateCommandBuffers(device, &allocate_info, &command) == VK_SUCCESS);
    allocate_info.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    NEED(p_vkAllocateCommandBuffers(device, &allocate_info, &secondary) == VK_SUCCESS);
    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    NEED(p_vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
}

static void destroy_resources()
{
    p_vkDestroyFence(device, fence, nullptr);
    p_vkDestroyCommandPool(device, pool, nullptr);
    p_vkDestroyPipelineLayout(device, layout, nullptr);
    p_vkDestroyShaderModule(device, vertex_shader, nullptr);
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
    p_vkDestroyFramebuffer(device, framebuffer, nullptr);
    p_vkDestroyRenderPass(device, pass, nullptr);
    p_vkDestroyImageView(device, view, nullptr);
    p_vkDestroyImage(device, image, nullptr);
    p_vkUnmapMemory(device, readback_memory);
    for (VkBuffer buffer : {readback, vertex, indices, both})
        p_vkDestroyBuffer(device, buffer, nullptr);
    for (VkDeviceMemory memory : {image_memory, readback_memory, vertex_memory, index_memory,
            both_memory})
        p_vkFreeMemory(device, memory, nullptr);
}

static const VkViewport full_viewport{0, 0, extent, extent, 0, 1};
static const VkRect2D full_scissor{{0, 0}, {extent, extent}};

struct pipeline_state {
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    VkFrontFace face = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    std::vector<VkDynamicState> dynamic;
    uint32_t stride = 16;
    const VkPipelineDepthStencilStateCreateInfo *depth_stencil = nullptr;
    int viewports = -1, scissors = -1; // -1 derives the count from "dynamic".
    VkViewport viewport{0, 0, 64, 64, 0, 1}; // The static viewport.
    float line_width = 1;
    VkBool32 depth_bias = VK_FALSE;
    float depth_bias_constant = 0;
    uint32_t subpass = 0;
    VkBool32 primitive_restart = VK_FALSE;
    const void *raster_next = nullptr;
    const void *viewport_next = nullptr;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    VkVertexInputRate rate = VK_VERTEX_INPUT_RATE_VERTEX;
    uint32_t color_attachments = 1;
};

static VkResult make_pipeline(const pipeline_state &state, VkPipeline &pipeline,
    const VkPipelineRenderingCreateInfo *rendering = nullptr)
{
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto &stage : stages)
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex_shader;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment_shader;
    stages[1].pName = "shade";
    const VkVertexInputBindingDescription binding{0, state.stride, state.rate};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = state.topology;
    assembly.primitiveRestartEnable = state.primitive_restart;
    bool viewport = false, scissor = false, viewport_count = false, scissor_count = false;
    for (VkDynamicState item : state.dynamic) {
        viewport |= item == VK_DYNAMIC_STATE_VIEWPORT;
        scissor |= item == VK_DYNAMIC_STATE_SCISSOR;
        viewport_count |= item == VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT;
        scissor_count |= item == VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT;
    }
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.pNext = state.viewport_next;
    views.viewportCount = state.viewports >= 0 ? state.viewports : viewport_count ? 0 : 1;
    views.scissorCount = state.scissors >= 0 ? state.scissors : scissor_count ? 0 : 1;
    views.pViewports = viewport || viewport_count ? nullptr : &state.viewport;
    views.pScissors = scissor || scissor_count ? nullptr : &full_scissor;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.pNext = state.raster_next;
    raster.lineWidth = state.line_width;
    raster.depthBiasEnable = state.depth_bias;
    raster.depthBiasConstantFactor = state.depth_bias_constant;
    raster.cullMode = state.cull;
    raster.frontFace = state.face;
    VkPipelineMultisampleStateCreateInfo samples{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    samples.rasterizationSamples = state.samples;
    VkPipelineColorBlendAttachmentState blend_attachments[4]{};
    for (auto &attachment : blend_attachments) attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = state.color_attachments;
    blend.pAttachments = blend_attachments;
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32_t>(state.dynamic.size());
    dynamic.pDynamicStates = state.dynamic.data();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &views;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &samples;
    info.pDepthStencilState = state.depth_stencil;
    info.pColorBlendState = &blend;
    info.pDynamicState = state.dynamic.empty() ? nullptr : &dynamic;
    info.layout = layout;
    info.pNext = rendering;
    info.renderPass = rendering ? VK_NULL_HANDLE : pass;
    info.subpass = state.subpass;
    info.basePipelineIndex = -1;
    pipeline = VK_NULL_HANDLE;
    return p_vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline);
}

#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_OUTPUT_STATE_TEST)
static VkPipeline make_layered_test_pipeline(VkRenderPass layered_pass, uint32_t subpass, bool with_depth)
{
    if (!subpass) {
        vertex_shader = load_shader(with_depth ? "multiview-depth-vertex.spv" : "vertex.spv");
        fragment_shader = load_shader("multiview-fragment.spv");
        const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    }
    pass = layered_pass;
    VkPipeline pipeline;
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    pipeline_state state;
    state.depth_stencil = with_depth ? &depth : nullptr;
    state.subpass = subpass;
    NEED(make_pipeline(state, pipeline) == VK_SUCCESS);
    return pipeline;
}
#endif

static VkPipeline need_pipeline(const pipeline_state &state)
{
    VkPipeline pipeline;
    NEED(make_pipeline(state, pipeline) == VK_SUCCESS);
    return pipeline;
}

#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_OUTPUT_STATE_TEST)
static void check_ordinary_layers()
{
    constexpr uint32_t layers = fixture_build ? 6 : 256;
    constexpr uint32_t selected[] = {1, layers - 1};
    [[maybe_unused]] constexpr VkDeviceSize layer_bytes = extent * extent * 4;
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    image_info.extent = {extent, extent, 1};
    image_info.mipLevels = 1;
    image_info.arrayLayers = layers;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_LINEAR;
    image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
#ifndef OSVGPU_WDDM_FIXTURE
    VkPhysicalDeviceProperties properties{};
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    NEED(properties.limits.maxImageArrayLayers >= layers);
    NEED(properties.limits.maxFramebufferLayers >= layers);
    check_layered_image_limits(image_info, "ordinary RGBA8");
#endif
    VkImage target{};
    NEED(p_vkCreateImage(device, &image_info, nullptr, &target) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    p_vkGetImageMemoryRequirements(device, target, &requirements);
    auto memory = allocate(requirements);
    NEED(p_vkBindImageMemory(device, target, memory, 0) == VK_SUCCESS);

    VkAttachmentDescription color{};
    color.format = image_info.format;
    color.samples = image_info.samples;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &ref;
    const VkSubpassDependency dependencies[] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, 0},
    };
    VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass_info.attachmentCount = 1;
    pass_info.pAttachments = &color;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 2;
    pass_info.pDependencies = dependencies;
    VkRenderPass clear_pass{}, draw_pass{};
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &clear_pass) == VK_SUCCESS);
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.initialLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &draw_pass) == VK_SUCCESS);

    VkFramebuffer framebuffers[3]{};
    VkImageView views[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = target;
        view.viewType = i ? VK_IMAGE_VIEW_TYPE_2D : VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        view.format = image_info.format;
        view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1,
            i ? selected[i - 1] : 0, i ? 1 : layers};
        NEED(p_vkCreateImageView(device, &view, nullptr, &views[i]) == VK_SUCCESS);
        VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fb.renderPass = i ? draw_pass : clear_pass;
        fb.attachmentCount = 1;
        fb.pAttachments = &views[i];
        fb.width = fb.height = extent;
        fb.layers = view.subresourceRange.layerCount;
        NEED(p_vkCreateFramebuffer(device, &fb, nullptr, &framebuffers[i]) == VK_SUCCESS);
    }

    pass = draw_pass;
    vertex_shader = load_shader("vertex.spv");
    fragment_shader = load_shader("layered-red.spv");
    const VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    pipeline_state state;
    state.cull = VK_CULL_MODE_NONE;
    const auto pipeline = need_pipeline(state);
    constexpr float vertices[] = {-1, -1, 0, 1, 1, -1, 0, 1, -1, 1, 0, 1};
    VkDeviceMemory triangle_memory{};
    const auto triangle = make_buffer(sizeof(vertices), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, triangle_memory);
    void *mapping{};
    NEED(p_vkMapMemory(device, triangle_memory, 0, VK_WHOLE_SIZE, 0, &mapping) == VK_SUCCESS);
    std::memcpy(mapping, vertices, sizeof(vertices));
    p_vkUnmapMemory(device, triangle_memory);

    const VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    VkCommandPool pool{};
    NEED(p_vkCreateCommandPool(device, &pool_info, nullptr, &pool) == VK_SUCCESS);
    const VkCommandBufferAllocateInfo alloc_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer command{};
    NEED(p_vkAllocateCommandBuffers(device, &alloc_info, &command) == VK_SUCCESS);
    const VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
    VkClearValue green{};
    green.color.float32[1] = green.color.float32[3] = 1;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        clear_pass, framebuffers[0], {{0, 0}, {extent, extent}}, 1, &green};
    const VkDeviceSize offset = 0;
    const auto draw_triangle = [&] {
        p_vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        p_vkCmdBindVertexBuffers(command, 0, 1, &triangle, &offset);
        p_vkCmdDraw(command, 3, 1, 0, 0);
    };
    p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
    // Without a shader Layer output the draw addresses framebuffer layer zero.
    draw_triangle();
    p_vkCmdEndRenderPass(command);
    render.renderPass = draw_pass;
    render.clearValueCount = 0;
    render.pClearValues = nullptr;
    for (unsigned i = 1; i < 3; ++i) {
        render.framebuffer = framebuffers[i];
        p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
        draw_triangle();
        p_vkCmdEndRenderPass(command);
    }
#ifndef OSVGPU_WDDM_FIXTURE
    VkDeviceMemory readback_memory{};
    const auto readback = make_buffer(layer_bytes * layers,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT, readback_memory);
    for (uint32_t i = 0; i < layers; ++i) {
        VkBufferImageCopy copy{};
        copy.bufferOffset = layer_bytes * i;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, i, 1};
        copy.imageExtent = {extent, extent, 1};
        p_vkCmdCopyImageToBuffer(command, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            readback, 1, &copy);
    }
    const VkBufferMemoryBarrier host_read{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, readback, 0, VK_WHOLE_SIZE};
    p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 0, nullptr, 1, &host_read, 0, nullptr);
#else
    fake::color_targets.clear();
#endif
    NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
    p_vkGetDeviceQueue(device, 0, 0, &queue);
    const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr,
        1, &command, 0, nullptr};
    const VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence{};
    NEED(p_vkCreateFence(device, &fence_info, nullptr, &fence) == VK_SUCCESS);
    NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 60000000000ull) == VK_SUCCESS);
    p_vkDestroyFence(device, fence, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    NEED(fake::color_targets.size() == layers + 3);
    for (uint32_t i = 0; i < layers; ++i)
        NEED(fake::color_targets[i] == fake::color_targets[0] + i * (requirements.size / layers));
    NEED(fake::color_targets[layers] == fake::color_targets[0]);
    for (unsigned i = 0; i < 2; ++i)
        NEED(fake::color_targets[layers + 1 + i] == fake::color_targets[selected[i]]);
#else
    NEED(p_vkMapMemory(device, readback_memory, 0, VK_WHOLE_SIZE, 0, &mapping) == VK_SUCCESS);
    const auto pixels = static_cast<const uint8_t *>(mapping);
    constexpr uint8_t green_pixel[] = {0, 255, 0, 255};
    constexpr uint8_t red_pixel[] = {255, 0, 0, 255};
    for (uint32_t i = 0; i < layers; ++i) {
        const bool drawn = i == 0 || i == selected[0] || i == selected[1];
        const auto layer = pixels + layer_bytes * i;
        const bool good = !std::memcmp(layer + (2 * extent + 2) * 4,
            drawn ? red_pixel : green_pixel, 4) &&
            !std::memcmp(layer + (extent * extent - 1) * 4, green_pixel, 4);
        if (!good) std::printf("RGBA8 mismatch in array layer %u\n", i);
        NEED(good);
    }
    p_vkUnmapMemory(device, readback_memory);
    p_vkDestroyBuffer(device, readback, nullptr);
    p_vkFreeMemory(device, readback_memory, nullptr);
#endif
    p_vkDestroyCommandPool(device, pool, nullptr);
    p_vkDestroyBuffer(device, triangle, nullptr);
    p_vkFreeMemory(device, triangle_memory, nullptr);
    p_vkDestroyPipeline(device, pipeline, nullptr);
    p_vkDestroyPipelineLayout(device, layout, nullptr);
    p_vkDestroyShaderModule(device, vertex_shader, nullptr);
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
    for (unsigned i = 0; i < 3; ++i) {
        p_vkDestroyFramebuffer(device, framebuffers[i], nullptr);
        p_vkDestroyImageView(device, views[i], nullptr);
    }
    p_vkDestroyRenderPass(device, draw_pass, nullptr);
    p_vkDestroyRenderPass(device, clear_pass, nullptr);
    p_vkDestroyImage(device, target, nullptr);
    p_vkFreeMemory(device, memory, nullptr);
}
#endif

static void begin_commands(PFN_vkCmdResetQueryPool reset = nullptr, VkQueryPool pool = {})
{
    NEED(p_vkResetCommandBuffer(command, 0) == VK_SUCCESS);
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(command, &info) == VK_SUCCESS);
    if (reset) reset(command, pool, 0, 2);
    VkClearValue clear{};
    clear.color.float32[0] = clear.color.float32[2] = clear.color.float32[3] = 1;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass = pass;
    render.framebuffer = framebuffer;
    render.renderArea = full_scissor;
    render.clearValueCount = 1;
    render.pClearValues = &clear;
    p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
}

static void bind(VkPipeline pipeline)
{ p_vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline); }
static void vertices_at(VkDeviceSize offset)
{ p_vkCmdBindVertexBuffers(command, 0, 1, &vertex, &offset); }
static void vertices2_at(VkDeviceSize offset, VkDeviceSize size, int stride)
{
    const VkDeviceSize stride_value = static_cast<VkDeviceSize>(stride < 0 ? 0 : stride);
    p_vkCmdBindVertexBuffers2EXT(command, 0, 1, &vertex, &offset, &size,
        stride < 0 ? nullptr : &stride_value);
}
static void draw(uint32_t count, uint32_t first = 0)
{ p_vkCmdDraw(command, count, 1, first, 0); }

static void dynamic_cull(VkCullModeFlags cull, VkFrontFace face)
{
    p_vkCmdSetCullModeEXT(command, cull);
    p_vkCmdSetFrontFaceEXT(command, face);
}

// Sample points. "a" lies in the left triangle, "b" in the right one; T, L, R
// and B lie in the four regions that the quad's two diagonals make.
struct sample { const char *name; uint32_t x, y; };
static const sample samples[] = {{"a", 9, 16}, {"b", 41, 16},
    {"T", 32, 13}, {"L", 13, 32}, {"R", 50, 32}, {"B", 32, 50}};
static const sample moved[] = {{"a", 36, 16}, {"b", 52, 16}, {"old-a", 9, 16}};

// What the miniport should receive for one draw.
struct expected_draw {
    uint32_t flags, topology, offset;
    uint32_t push_bytes = 0;
    // The draw's own viewport, where one case uses several.
    const VkViewport *viewport = nullptr;
    // One buffer for vertices and indices: the two bounds of the packet.
    uint32_t vertex_bytes = 0, index_bytes = 0, index_offset = 0;
};

#ifdef OSVGPU_WDDM_FIXTURE
static uint32_t hardware_primitive(uint32_t topology)
{ return topology == 0 ? 4u : topology == 1 ? 5u : 6u; }
#endif

static void check_packets(const std::vector<expected_draw> &expected,
    const VkViewport &case_viewport, const VkRect2D &scissor)
{
#ifdef OSVGPU_WDDM_FIXTURE
    CHECK(fake::draws.size() == expected.size());
    for (size_t i = 0; i < fake::draws.size() && i < expected.size(); ++i) {
        const auto &s = fake::draws[i];
        const auto &e = expected[i];
        const uint32_t operation = s.packet.draw.work.pass.draw.operation;
        CHECK(s.status == OSVGPU_OK);
        const auto &state = s.packet.draw.work.pass.draw.state;
        const VkViewport &viewport = e.viewport ? *e.viewport : case_viewport;
        auto bits = [](float value) {
            uint32_t out;
            std::memcpy(&out, &value, 4);
            return out;
        };
        const uint32_t transform[6] = {bits(viewport.width / 2), bits(viewport.height / 2),
            bits(viewport.maxDepth - viewport.minDepth),
            bits(viewport.x + viewport.width / 2), bits(viewport.y + viewport.height / 2),
            bits(viewport.minDepth)};
        CHECK(!std::memcmp(state.scale, transform, 12) &&
            !std::memcmp(state.offset, transform + 3, 8));
        // The words that reach the hardware: scale, offset and depth clamp.
        for (uint32_t word = 0; word < 6; ++word) {
            const auto written = fake::method_values(s.push, 0x0a00 + word * 4);
            CHECK(written.size() == 1 && written[0] == transform[word]);
        }
        const uint32_t low = bits(viewport.minDepth < viewport.maxDepth ?
            viewport.minDepth : viewport.maxDepth);
        const uint32_t high = bits(viewport.minDepth < viewport.maxDepth ?
            viewport.maxDepth : viewport.minDepth);
        const auto clamp_low = fake::method_values(s.push, 0x0c08);
        const auto clamp_high = fake::method_values(s.push, 0x0c0c);
        CHECK(clamp_low.size() == 1 && clamp_high.size() == 1 && clamp_low[0] == low &&
            clamp_high[0] == high);
        const bool free_viewport = viewport.height < 0 || viewport.minDepth != 0 ||
            viewport.maxDepth != 1;
        const bool narrow = e.index_bytes && e.vertex_bytes != e.index_bytes;
        if (e.index_bytes) {
            // Separate bounds of the two views of one allocation.
            CHECK(s.count == 4);
            CHECK(s.packet.draw.work.index.vertex_bytes == e.vertex_bytes &&
                s.packet.draw.work.index.index_bytes == e.index_bytes);
            const auto vertex_limit = fake::method_values(s.push, 0x0604);
            const auto index_limit = fake::method_values(s.push, 0x023c);
            CHECK(vertex_limit.size() == 1 && vertex_limit[0] == e.vertex_bytes - e.offset);
            CHECK(index_limit.size() == 1 &&
                index_limit[0] == e.index_bytes - e.index_offset);
        }
        CHECK(state.scissor[0] == scissor.offset.x && state.scissor[2] ==
            scissor.offset.x + static_cast<int32_t>(scissor.extent.width));
        const bool wide = e.flags || e.topology || e.offset || free_viewport || narrow;
        // Default state keeps the packet that older miniports accept.
        CHECK(operation == (wide ? OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW :
            OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK));
        CHECK(s.bytes == (wide ? sizeof(osvgpu_wddm_spirv_raster_draw) :
            sizeof(osvgpu_wddm_spirv_indexed_pass)));
        if (wide) {
            CHECK(s.packet.raster.flags == e.flags && s.packet.raster.topology == e.topology &&
                s.packet.raster.vertex_offset == e.offset && !s.packet.raster.reserved);
            CHECK(s.packet.raster.depth_min == low && s.packet.raster.depth_max == high);
            CHECK(!s.packet.draw.uniform[0].range &&
                s.packet.draw.uniform[1].range == e.push_bytes);
            const auto selector = fake::method_values(s.push, 0x2380);
            CHECK(selector.size() == (e.push_bytes ? 1u : 0u));
        }
        const auto cull = fake::method_values(s.push, 0x1918);
        const auto front = fake::method_values(s.push, 0x191c);
        const auto face = fake::method_values(s.push, 0x1920);
        CHECK(cull.size() == 1 && front.size() == 1 && face.size() == 1);
        if (cull.size() != 1 || front.size() != 1 || face.size() != 1) continue;
        CHECK(cull[0] == ((e.flags & 3u) ? 1u : 0u));
        CHECK(front[0] == ((e.flags & 4u) ? 0x901u : 0x900u));
        CHECK(face[0] == ((e.flags & 1u) ? 0x404u : 0x405u));
        const auto begin = fake::method_values(s.push, 0x0260);
        CHECK(!begin.empty() &&
            (begin[0] & 0xffu) == hardware_primitive(e.topology));
        const auto restart = fake::method_values(s.push, 0x1644);
        CHECK(restart.size() == 1 && restart[0] == 0);
        // The vertex stream starts at the bound offset.
        const auto start_high = fake::method_values(s.push, 0x1c04);
        const auto start_low = fake::method_values(s.push, 0x1c08);
        CHECK(start_high.size() == 1 && start_low.size() == 1 && start_high[0] == 1 &&
            (start_low[0] & 0xffffffu) == e.offset);
    }
#else
    (void)expected;
    (void)case_viewport;
    (void)scissor;
#endif
}

static void check_pixels(const sample *points, size_t count, const std::set<std::string> &covered,
    const VkViewport &viewport, bool green)
{
    for (size_t i = 0; i < count; ++i) {
        const auto &point = points[i];
        const unsigned char *actual = pixels + (point.y * extent + point.x) * 4;
        int want[4] = {255, 0, 255, 255}, tolerance = 0;
        if (covered.count(point.name)) {
            // The fragment color is half the interpolated position.
            const double x = (point.x + 0.5 - viewport.x) / viewport.width * 2 - 1;
            const double y = (point.y + 0.5 - viewport.y) / viewport.height * 2 - 1;
            want[0] = x > 0 ? static_cast<int>(x * 127.5 + 0.5) : 0;
            want[1] = y > 0 ? static_cast<int>(y * 127.5 + 0.5) : 0;
            want[2] = 64;
            tolerance = 1;
            if (green) { // The pushed color, exactly.
                want[0] = want[2] = 0;
                want[1] = 255;
                tolerance = 0;
            }
        }
        bool matches = true;
        for (int c = 0; c < 4; ++c) matches &= std::abs(actual[c] - want[c]) <= tolerance;
        CHECK(matches);
        std::printf("%s %s %s (%u,%u) = %u %u %u %u want %d %d %d %d\n",
            matches ? "pixel" : "BADPIXEL", current_case, point.name, point.x, point.y,
            actual[0], actual[1], actual[2], actual[3], want[0], want[1], want[2], want[3]);
    }
}

struct scene_case {
    const char *name;
    std::function<void()> record;
    std::set<std::string> covered;
    std::vector<expected_draw> packets; // Empty: no draw reaches the miniport.
    VkViewport viewport = full_viewport; // What the draws should use.
    VkRect2D scissor = full_scissor;
    bool green = false; // Covered samples show the pushed color.
    const sample *points = nullptr; // Sample points other than the defaults.
    size_t point_count = 0;
    std::function<void()> inspect; // Replaces the sample check.
};

static VkResult end_commands()
{
    p_vkCmdEndRenderPass(command);
    if (!fixture_build) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {extent, extent, 1};
        p_vkCmdCopyImageToBuffer(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            readback, 1, &region);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
    }
    return p_vkEndCommandBuffer(command);
}

static int cases_run;
static void run_case(const scene_case &item)
{
    current_case = item.name;
    const int before = failures;
    begin_commands();
    item.record();
    const VkResult ended = end_commands();
    CHECK(ended == VK_SUCCESS);
    if (ended == VK_SUCCESS) {
#ifdef OSVGPU_WDDM_FIXTURE
        fake::draws.clear();
#endif
        NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        const VkResult submitted = p_vkQueueSubmit(queue, 1, &submit, fence);
        CHECK(submitted == VK_SUCCESS);
        if (submitted == VK_SUCCESS) {
            NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
            if (fixture_build) {
                check_packets(item.packets, item.viewport, item.scissor);
            } else if (item.inspect) {
                item.inspect();
            } else if (item.points) {
                check_pixels(item.points, item.point_count, item.covered, item.viewport,
                    item.green);
            } else if (item.viewport.x) {
                check_pixels(moved, 3, item.covered, item.viewport, item.green);
            } else {
                check_pixels(samples, 6, item.covered, full_viewport, item.green);
            }
        }
    }
    ++cases_run;
    std::printf("case %s %s\n", item.name, failures == before ? "ok" : "FAILED");
}

// The samples the triangle pair covers. The left triangle also reaches L.
static std::set<std::string> pair_coverage(bool left, bool right)
{
    std::set<std::string> covered;
    if (left) covered = {"a", "L"};
    if (right) covered.insert("b");
    return covered;
}

static const std::set<std::string> list_quad{"a", "L", "B"};
static const std::set<std::string> strip_quad{"a", "L", "B", "R"};
static const std::set<std::string> fan_quad{"a", "b", "T", "L", "R", "B"};

struct combo { VkCullModeFlags cull; VkFrontFace face; bool left, right; uint32_t flags;
    const char *name; };
static const VkFrontFace ccw = VK_FRONT_FACE_COUNTER_CLOCKWISE, cw = VK_FRONT_FACE_CLOCKWISE;
static const combo combos[] = {
    {VK_CULL_MODE_NONE, ccw, true, true, 0, "none-ccw"},
    {VK_CULL_MODE_NONE, cw, true, true, 0, "none-cw"},
    {VK_CULL_MODE_BACK_BIT, ccw, true, false, 2 | 4, "back-ccw"},
    {VK_CULL_MODE_BACK_BIT, cw, false, true, 2, "back-cw"},
    {VK_CULL_MODE_FRONT_BIT, ccw, false, true, 1 | 4, "front-ccw"},
    {VK_CULL_MODE_FRONT_BIT, cw, true, false, 1, "front-cw"},
    {VK_CULL_MODE_FRONT_AND_BACK, ccw, false, false, 0, "both-ccw"},
    {VK_CULL_MODE_FRONT_AND_BACK, cw, false, false, 0, "both-cw"},
};

static std::vector<expected_draw> combo_packets(const combo &c)
{
    if (c.cull == VK_CULL_MODE_FRONT_AND_BACK) return {};
    return {{c.flags, 0, 0}};
}

// Every cull mode with both front faces, then topology and buffer offsets.
static void static_state_cases()
{
    static std::string names[32];
    int n = 0;
    for (const auto &c : combos) {
        pipeline_state state;
        state.cull = c.cull;
        state.face = c.face;
        const VkPipeline pipeline = need_pipeline(state);
        names[n] = std::string("static-") + c.name;
        run_case({names[n++].c_str(), [&] { bind(pipeline); vertices_at(at_pair); draw(6); },
            pair_coverage(c.left, c.right), combo_packets(c)});
        p_vkDestroyPipeline(device, pipeline, nullptr);
    }
    pipeline_state list, strip, fan;
    strip.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    fan.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    const VkPipeline pipelines[3] = {need_pipeline(list), need_pipeline(strip),
        need_pipeline(fan)};
    // The same four vertices: list, strip and fan cover different regions.
    run_case({"static-list-quad", [&] { bind(pipelines[0]); vertices_at(at_fan); draw(4); },
        list_quad, {{0, 0, at_fan}}});
    run_case({"static-strip-quad", [&] { bind(pipelines[1]); vertices_at(at_fan); draw(4); },
        strip_quad, {{0, 1, at_fan}}});
    run_case({"static-fan-quad", [&] { bind(pipelines[2]); vertices_at(at_fan); draw(4); },
        fan_quad, {{0, 2, at_fan}}});
    for (VkPipeline pipeline : pipelines) p_vkDestroyPipeline(device, pipeline, nullptr);
    // Winding alternates inside strips and fans, so back-face culling keeps all
    // triangles and front-face culling removes all of them.
    strip.cull = fan.cull = VK_CULL_MODE_BACK_BIT;
    const VkPipeline back_strip = need_pipeline(strip), back_fan = need_pipeline(fan);
    strip.cull = fan.cull = VK_CULL_MODE_FRONT_BIT;
    const VkPipeline front_strip = need_pipeline(strip), front_fan = need_pipeline(fan);
    run_case({"static-strip-cull-back", [&] { bind(back_strip); vertices_at(at_strip); draw(4); },
        fan_quad, {{2 | 4, 1, at_strip}}});
    run_case({"static-strip-cull-front",
        [&] { bind(front_strip); vertices_at(at_strip); draw(4); }, {}, {{1 | 4, 1, at_strip}}});
    run_case({"static-fan-cull-back", [&] { bind(back_fan); vertices_at(at_fan); draw(4); },
        fan_quad, {{2 | 4, 2, at_fan}}});
    run_case({"static-fan-cull-front", [&] { bind(front_fan); vertices_at(at_fan); draw(4); },
        {}, {{1 | 4, 2, at_fan}}});
    for (VkPipeline pipeline : {back_strip, back_fan, front_strip, front_fan})
        p_vkDestroyPipeline(device, pipeline, nullptr);
    // vkCmdBindVertexBuffers with a nonzero offset, on a default pipeline.
    const VkPipeline plain = need_pipeline(pipeline_state{});
    run_case({"static-default", [&] { bind(plain); vertices_at(at_pair); draw(6); },
        pair_coverage(true, true), {{0, 0, 0}}});
    run_case({"static-bind-offset-48", [&] { bind(plain); vertices_at(48); draw(3); },
        pair_coverage(false, true), {{0, 0, 48}}});
    run_case({"static-bind-offset-odd", [&] { bind(plain); vertices_at(at_odd); draw(3); },
        pair_coverage(false, true), {{0, 0, at_odd}}});
    p_vkDestroyPipeline(device, plain, nullptr);
    // pDepthStencilState is ignored without a depth/stencil attachment.
    VkPipelineDepthStencilStateCreateInfo depth{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = depth.depthWriteEnable = depth.stencilTestEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_NEVER;
    pipeline_state ignored;
    ignored.depth_stencil = &depth;
    const VkPipeline with_depth = need_pipeline(ignored);
    run_case({"static-depth-state-ignored",
        [&] { bind(with_depth); vertices_at(at_pair); draw(6); },
        pair_coverage(true, true), {{0, 0, 0}}});
    p_vkDestroyPipeline(device, with_depth, nullptr);
}

static const std::vector<VkDynamicState> all_dynamic{
    VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT, VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT,
    VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE,
    VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE,
    VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE,
    VK_DYNAMIC_STATE_DEPTH_COMPARE_OP, VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE,
    VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP};

// Depth and stencil values that would discard every fragment if a depth or
// stencil attachment existed.
static void set_depth_stencil(VkBool32 enable)
{
    p_vkCmdSetDepthTestEnableEXT(command, enable);
    p_vkCmdSetDepthWriteEnableEXT(command, enable);
    p_vkCmdSetDepthCompareOpEXT(command,
        enable ? VK_COMPARE_OP_NEVER : VK_COMPARE_OP_ALWAYS);
    p_vkCmdSetDepthBoundsTestEnableEXT(command, VK_FALSE); // depthBounds is not offered.
    p_vkCmdSetStencilTestEnableEXT(command, enable);
    p_vkCmdSetStencilOpEXT(command, VK_STENCIL_FACE_FRONT_AND_BACK, VK_STENCIL_OP_ZERO,
        VK_STENCIL_OP_ZERO, VK_STENCIL_OP_ZERO,
        enable ? VK_COMPARE_OP_NEVER : VK_COMPARE_OP_ALWAYS);
}

struct dynamic_values {
    VkCullModeFlags cull = VK_CULL_MODE_NONE;
    VkFrontFace face = ccw;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkViewport viewport = full_viewport;
    VkRect2D scissor = full_scissor;
    VkBool32 depth = VK_FALSE;
};

static void set_all(const dynamic_values &values)
{
    p_vkCmdSetViewportWithCountEXT(command, 1, &values.viewport);
    p_vkCmdSetScissorWithCountEXT(command, 1, &values.scissor);
    dynamic_cull(values.cull, values.face);
    p_vkCmdSetPrimitiveTopologyEXT(command, values.topology);
    set_depth_stencil(values.depth);
}

static void extended_state_cases()
{
    pipeline_state state;
    state.dynamic = all_dynamic;
    state.stride = 4; // Ignored: the stride is dynamic.
    state.cull = VK_CULL_MODE_FRONT_AND_BACK; // Ignored: the cull mode is dynamic.
    const VkPipeline pipeline = need_pipeline(state);
    auto pair = [&](const dynamic_values &values) {
        bind(pipeline);
        vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
        set_all(values);
        draw(6);
    };
    static std::string names[16];
    int n = 0;
    for (const auto &c : combos) {
        dynamic_values values;
        values.cull = c.cull;
        values.face = c.face;
        names[n] = std::string("dynamic-") + c.name;
        run_case({names[n++].c_str(), [&] { pair(values); },
            pair_coverage(c.left, c.right), combo_packets(c)});
    }
    run_case({"dynamic-last-setter-wins", [&] {
            bind(pipeline);
            vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
            set_all(dynamic_values{});
            dynamic_cull(VK_CULL_MODE_FRONT_AND_BACK, cw);
            dynamic_cull(VK_CULL_MODE_BACK_BIT, cw);
            draw(6);
        }, pair_coverage(false, true), {{2, 0, 0}}});
    // Each draw culls its own triangle. A driver that applies one draw's state
    // to both would show a triangle.
    run_case({"dynamic-state-per-draw", [&] {
            bind(pipeline);
            vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
            set_all(dynamic_values{});
            dynamic_cull(VK_CULL_MODE_FRONT_BIT, ccw);
            draw(3, 0);
            dynamic_cull(VK_CULL_MODE_FRONT_BIT, cw);
            draw(3, 3);
        }, {}, {{1 | 4, 0, 0}, {1, 0, 0}}});
    const struct { const char *name; VkPrimitiveTopology topology; uint32_t packet;
        const std::set<std::string> *covered; } topologies[] = {
        {"dynamic-topology-list", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, 0, &list_quad},
        {"dynamic-topology-strip", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, 1, &strip_quad},
        {"dynamic-topology-fan", VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN, 2, &fan_quad}};
    for (const auto &item : topologies) {
        dynamic_values values;
        values.topology = item.topology;
        run_case({item.name, [&] {
                bind(pipeline);
                vertices2_at(at_fan, VK_WHOLE_SIZE, 16);
                set_all(values);
                draw(4);
            }, *item.covered, {{0, item.packet, at_fan}}});
    }
    // The pipeline's static topology is strip; the dynamic list must replace it.
    pipeline_state from_strip = state;
    from_strip.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    const VkPipeline strip_pipeline = need_pipeline(from_strip);
    run_case({"dynamic-topology-replaces-static", [&] {
            bind(strip_pipeline);
            vertices2_at(at_fan, VK_WHOLE_SIZE, 16);
            set_all(dynamic_values{});
            draw(4);
        }, list_quad, {{0, 0, at_fan}}});
    p_vkDestroyPipeline(device, strip_pipeline, nullptr);

    dynamic_values right;
    right.viewport = {32, 0, 32, 64, 0, 1};
    run_case({"dynamic-viewport-with-count", [&] { pair(right); },
        {"a", "b"}, {{0, 0, 0}}, right.viewport});
    dynamic_values clipped;
    clipped.scissor = {{0, 0}, {32, 64}};
    run_case({"dynamic-scissor-with-count", [&] { pair(clipped); },
        pair_coverage(true, false), {{0, 0, 0}}, full_viewport, clipped.scissor});
    clipped.scissor = {{32, 0}, {32, 64}};
    run_case({"dynamic-scissor-with-count-right", [&] { pair(clipped); },
        pair_coverage(false, true), {{0, 0, 0}}, full_viewport, clipped.scissor});

    auto binding_case = [&](const char *name, VkDeviceSize offset, VkDeviceSize size,
            int stride, std::set<std::string> covered, std::vector<expected_draw> packets) {
        run_case({name, [&] {
                bind(pipeline);
                set_all(dynamic_values{});
                vertices2_at(offset, size, stride);
                draw(3);
            }, covered, packets});
    };
    binding_case("buffers2-offset-0", 0, VK_WHOLE_SIZE, 16, {"a", "L"}, {{0, 0, 0}});
    binding_case("buffers2-offset-48", 48, VK_WHOLE_SIZE, 16, {"b"}, {{0, 0, 48}});
    binding_case("buffers2-offset-odd", at_odd, VK_WHOLE_SIZE, 16, {"b"}, {{0, 0, at_odd}});
    binding_case("buffers2-exact-size", 48, 48, 16, {"b"}, {{0, 0, 48}});
    // Stride zero: all three vertices are the first one, so nothing is drawn.
    binding_case("buffers2-stride-0", 0, VK_WHOLE_SIZE, 0, {}, {});
    // A null stride array leaves the stride that was set before.
    run_case({"buffers2-null-strides-keep", [&] {
            bind(pipeline);
            set_all(dynamic_values{});
            vertices2_at(0, VK_WHOLE_SIZE, 16);
            vertices2_at(48, VK_WHOLE_SIZE, -1);
            draw(3);
        }, {"b"}, {{0, 0, 48}}});
    // With a static stride, a null stride array binds buffer, offset and size.
    pipeline_state static_stride;
    static_stride.dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipeline fixed_stride = need_pipeline(static_stride);
    run_case({"buffers2-static-stride", [&] {
            bind(fixed_stride);
            p_vkCmdSetViewport(command, 0, 1, &full_viewport);
            p_vkCmdSetScissor(command, 0, 1, &full_scissor);
            vertices2_at(48, VK_WHOLE_SIZE, -1);
            draw(3);
        }, {"b"}, {{0, 0, 48}}});
    p_vkDestroyPipeline(device, fixed_stride, nullptr);
    run_case({"buffers2-indexed-offset", [&] {
            bind(pipeline);
            set_all(dynamic_values{});
            vertices2_at(48, 48, 16);
            p_vkCmdBindIndexBuffer(command, indices, 0, VK_INDEX_TYPE_UINT16);
            p_vkCmdDrawIndexed(command, 3, 1, 0, 0, 0);
        }, {"b"}, {{0, 0, 48}}});
    // Primitive restart is off: index 0xffff is the strip's fourth vertex. With
    // restart on, the second triangle would be missing.
    dynamic_values indexed_strip;
    indexed_strip.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    run_case({"indexed-strip-no-restart", [&] {
            bind(pipeline);
            set_all(indexed_strip);
            vertices2_at(0, VK_WHOLE_SIZE, 16);
            p_vkCmdBindIndexBuffer(command, indices, 16, VK_INDEX_TYPE_UINT16);
            p_vkCmdDrawIndexed(command, 4, 1, 0, 0, 0);
        }, fan_quad, {{0, 1, 0}}});

    // The six depth and stencil commands: without a depth/stencil attachment
    // the tests are not performed, whatever the state says. This shows that the
    // calls are harmless. It cannot show that the values are consumed.
    for (VkBool32 enable : {VK_TRUE, VK_FALSE}) {
        dynamic_values values;
        values.depth = enable;
        run_case({enable ? "depth-stencil-no-attachment-never" :
            "depth-stencil-no-attachment-off", [&] { pair(values); },
            pair_coverage(true, true), {{0, 0, 0}}});
    }
    p_vkDestroyPipeline(device, pipeline, nullptr);
}

// A culled draw with a push constant: the raster packet carries a uniform
// buffer as well. push-constant.spv reads a vec4 at byte 16.
static void push_constant_cases()
{
    const VkPushConstantRange range{VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16};
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.pushConstantRangeCount = 1;
    layout_info.pPushConstantRanges = &range;
    const VkPipelineLayout plain_layout = layout;
    const VkShaderModule plain_shader = fragment_shader;
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    fragment_shader = load_shader("push-constant.spv");
    const float green[4] = {0, 1, 0, 1};
    for (VkFrontFace face : {ccw, cw}) {
        pipeline_state state;
        state.cull = VK_CULL_MODE_BACK_BIT;
        state.face = face;
        const VkPipeline pipeline = need_pipeline(state);
        scene_case item{face == ccw ? "push-constant-cull-back-ccw" :
            "push-constant-cull-back-cw", [&] {
                bind(pipeline);
                p_vkCmdPushConstants(command, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 16, 16,
                    green);
                vertices_at(at_pair);
                draw(6);
            }, pair_coverage(face == ccw, face == cw), {{face == ccw ? 6u : 2u, 0, 0, 32}}};
        item.green = true;
        run_case(item);
        p_vkDestroyPipeline(device, pipeline, nullptr);
    }
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
    p_vkDestroyPipelineLayout(device, layout, nullptr);
    layout = plain_layout;
    fragment_shader = plain_shader;
}

// ------------------------------------------------------------- depth range --
// Any minDepth and maxDepth in [0,1] must draw. No shader or attachment of this
// driver can read the resulting depth (there is no depth attachment, and the
// compiler's graphics profile has no FragCoord), so on the target these cases
// show that such a draw renders; the fixture checks the transform and clamp
// words that reach the hardware.
struct range_case { const char *name; float near_depth, far_depth; };
static const range_case ranges[] = {{"0-1", 0, 1}, {"half-1", 0.5f, 1},
    {"0-half", 0, 0.5f}, {"reversed", 1, 0.2f}, {"flat", 0.9f, 0.9f},
    {"quarter", 0.25f, 0.75f}};

static VkViewport depth_viewport(float near_depth, float far_depth)
{
    VkViewport out = full_viewport;
    out.minDepth = near_depth;
    out.maxDepth = far_depth;
    return out;
}

static const char *keep_name(const std::string &name)
{
    static std::vector<std::string *> kept;
    kept.push_back(new std::string(name));
    return kept.back()->c_str();
}

// A pipeline whose refusal fails one check and leaves the other cases running.
static VkPipeline wanted_pipeline(const pipeline_state &state)
{
    VkPipeline pipeline = VK_NULL_HANDLE;
    CHECK(make_pipeline(state, pipeline) == VK_SUCCESS && pipeline);
    return pipeline;
}

static void depth_range_cases()
{
    pipeline_state dynamic;
    dynamic.dynamic = {VK_DYNAMIC_STATE_VIEWPORT};
    const VkPipeline core = need_pipeline(dynamic);
    dynamic.dynamic = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT};
    const VkPipeline counted = need_pipeline(dynamic);
    for (const auto &range : ranges) {
        const VkViewport viewport = depth_viewport(range.near_depth, range.far_depth);
        pipeline_state fixed;
        fixed.viewport = viewport;
        const VkPipeline still = wanted_pipeline(fixed);
        for (int path = still ? 0 : 1; path < 3; ++path) {
            static const char *paths[3] = {"static", "set-viewport", "with-count"};
            run_case({keep_name(std::string("depth-") + paths[path] + "-" + range.name),
                [&, path] {
                    bind(path == 0 ? still : path == 1 ? core : counted);
                    if (path == 1) p_vkCmdSetViewport(command, 0, 1, &viewport);
                    if (path == 2) p_vkCmdSetViewportWithCountEXT(command, 1, &viewport);
                    vertices_at(at_pair);
                    draw(6);
                }, pair_coverage(true, true), {{0, 0, 0}}, viewport});
        }
        p_vkDestroyPipeline(device, still, nullptr);
    }
    const VkViewport first = depth_viewport(0.5f, 1), second = depth_viewport(1, 0);
    run_case({"depth-per-draw", [&] {
            bind(core);
            vertices_at(at_pair);
            p_vkCmdSetViewport(command, 0, 1, &first);
            draw(3, 0);
            p_vkCmdSetViewport(command, 0, 1, &second);
            draw(3, 3);
        }, pair_coverage(true, true), {{0, 0, 0, 0, &first}, {0, 0, 0, 0, &second}}});
    p_vkDestroyPipeline(device, core, nullptr);
    p_vkDestroyPipeline(device, counted, nullptr);
}

// Every cull combination again, with a viewport that has its own depth range.
static void depth_range_dynamic_cases()
{
    pipeline_state state;
    state.dynamic = all_dynamic;
    const VkPipeline pipeline = need_pipeline(state);
    for (const auto &c : combos) {
        dynamic_values values;
        values.cull = c.cull;
        values.face = c.face;
        values.viewport = depth_viewport(0.25f, 0.75f);
        run_case({keep_name(std::string("dynamic-depth-range-") + c.name), [&] {
                bind(pipeline);
                vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
                set_all(values);
                draw(6);
            }, pair_coverage(c.left, c.right), combo_packets(c), values.viewport});
    }
    p_vkDestroyPipeline(device, pipeline, nullptr);
}

// --------------------------------------------------------- negative height --
// With VK_KHR_maintenance1. The flipped viewport mirrors the picture, so the
// sample points are mirrored, and it reverses each triangle's winding.
static const VkViewport flipped{0, 64, 64, -64, 0, 1};
static const sample mirrored[] = {{"a", 9, 47}, {"b", 41, 47}, {"T", 32, 50},
    {"L", 13, 31}, {"R", 50, 31}, {"B", 32, 13}};

static void negative_height_cases()
{
    pipeline_state dynamic;
    dynamic.dynamic = all_dynamic;
    const VkPipeline counted = need_pipeline(dynamic);
    for (const auto &c : combos) {
        pipeline_state state;
        state.cull = c.cull;
        state.face = c.face;
        state.viewport = flipped;
        const VkPipeline still = wanted_pipeline(state);
        state.dynamic = {VK_DYNAMIC_STATE_VIEWPORT};
        const VkPipeline core = need_pipeline(state);
        for (int path = still ? 0 : 1; path < 3; ++path) {
            static const char *paths[3] = {"static", "set-viewport", "with-count"};
            scene_case item{keep_name(std::string("flipped-") + paths[path] + "-" + c.name),
                [&, path] {
                    if (path == 2) {
                        dynamic_values values;
                        values.cull = c.cull;
                        values.face = c.face;
                        values.viewport = flipped;
                        bind(counted);
                        vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
                        set_all(values);
                    } else {
                        bind(path == 0 ? still : core);
                        if (path == 1) p_vkCmdSetViewport(command, 0, 1, &flipped);
                        vertices_at(at_pair);
                    }
                    draw(6);
                }, pair_coverage(c.right, c.left), combo_packets(c), flipped};
            item.points = mirrored;
            item.point_count = 6;
            run_case(item);
        }
        p_vkDestroyPipeline(device, still, nullptr);
        p_vkDestroyPipeline(device, core, nullptr);
    }
    // The strip quad covers the same mirrored region, culled by the other face.
    static const sample quadrant[] = {{"a", 36, 55}, {"b", 52, 55}, {"old-a", 9, 16}};
    const VkViewport lower{32, 64, 32, -32, 0, 1};
    pipeline_state plain;
    plain.dynamic = {VK_DYNAMIC_STATE_VIEWPORT};
    const VkPipeline core = need_pipeline(plain);
    {
        scene_case item{"flipped-quadrant", [&] {
                bind(core);
                p_vkCmdSetViewport(command, 0, 1, &lower);
                vertices_at(at_pair);
                draw(6);
            }, {"a", "b"}, {{0, 0, 0}}, lower};
        item.points = quadrant;
        item.point_count = 3;
        run_case(item);
    }
    // A zero height has no area.
    const VkViewport flat{0, 32, 64, 0, 0, 1};
    run_case({"zero-height", [&] {
            bind(core);
            p_vkCmdSetViewport(command, 0, 1, &flat);
            vertices_at(at_pair);
            draw(6);
        }, {}, {}});
    // Both orientations in one command buffer.
    {
        scene_case item{"flipped-per-draw", [&] {
                bind(core);
                vertices_at(at_pair);
                p_vkCmdSetViewport(command, 0, 1, &full_viewport);
                draw(3, 0);
                p_vkCmdSetViewport(command, 0, 1, &flipped);
                draw(3, 3);
            }, {}, {{0, 0, 0, 0, &full_viewport}, {0, 0, 0, 0, &flipped}}};
        item.inspect = [] {
            const std::set<std::string> upright{"a", "L"}, turned{"b"};
            check_pixels(samples, 1, upright, full_viewport, false);
            check_pixels(mirrored + 1, 1, turned, flipped, false);
        };
        run_case(item);
    }
    // A flipped viewport with a reversed depth range.
    {
        VkViewport both_free = flipped;
        both_free.minDepth = 1;
        both_free.maxDepth = 0.2f;
        pipeline_state state;
        state.viewport = both_free;
        const VkPipeline pipeline = wanted_pipeline(state);
        scene_case item{"flipped-reversed-depth", [&] {
                bind(pipeline);
                vertices_at(at_pair);
                draw(6);
            }, pair_coverage(true, true), {{0, 0, 0}}, both_free};
        item.points = mirrored;
        item.point_count = 6;
        if (pipeline) run_case(item);
        p_vkDestroyPipeline(device, pipeline, nullptr);
    }
    p_vkDestroyPipeline(device, core, nullptr);
    p_vkDestroyPipeline(device, counted, nullptr);
}

// ------------------------------------------------------------ binding rules --
// An offset that no draw consumes may be anything inside the buffer.
static void binding_rule_cases()
{
    const VkPipeline plain = need_pipeline(pipeline_state{});
    run_case({"bind-unaligned-then-replaced", [&] {
            bind(plain);
            vertices_at(2);
            vertices_at(at_pair);
            draw(6);
        }, pair_coverage(true, true), {{0, 0, 0}}});
    run_case({"bind2-unaligned-then-replaced", [&] {
            bind(plain);
            vertices2_at(2, VK_WHOLE_SIZE, -1);
            vertices2_at(at_pair, VK_WHOLE_SIZE, -1);
            draw(6);
        }, pair_coverage(true, true), {{0, 0, 0}}});
    // An empty range without size and stride arrays binds nothing.
    run_case({"bind2-empty-range", [&] {
            bind(plain);
            vertices_at(48);
            p_vkCmdBindVertexBuffers2EXT(command, 0, 0, nullptr, nullptr, nullptr, nullptr);
            draw(3);
        }, {"b"}, {{0, 0, 48}}});
    // A static stride of zero is a legal pipeline: all vertices are one point.
    pipeline_state zero;
    zero.stride = 0;
    const VkPipeline still = need_pipeline(zero);
    run_case({"static-stride-0", [&] {
            bind(still);
            vertices_at(at_pair);
            draw(6);
        }, {}, {}});
    p_vkDestroyPipeline(device, still, nullptr);
    p_vkDestroyPipeline(device, plain, nullptr);
}

// One buffer for vertices and indices, with a vertex range that ends before the
// indices.
static void shared_buffer_cases()
{
    pipeline_state state;
    state.dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipeline pipeline = need_pipeline(state);
    auto draw_shared = [&](VkDeviceSize offset, VkDeviceSize size, uint32_t count) {
        return [&, offset, size, count] {
            bind(pipeline);
            p_vkCmdSetViewport(command, 0, 1, &full_viewport);
            p_vkCmdSetScissor(command, 0, 1, &full_scissor);
            if (size) p_vkCmdBindVertexBuffers2EXT(command, 0, 1, &both, &offset, &size,
                nullptr);
            else p_vkCmdBindVertexBuffers(command, 0, 1, &both, &offset);
            p_vkCmdBindIndexBuffer(command, both, both_indices, VK_INDEX_TYPE_UINT16);
            p_vkCmdDrawIndexed(command, count, 1, 0, 0, 0);
        };
    };
    const uint32_t at = static_cast<uint32_t>(both_indices);
    const uint32_t whole = static_cast<uint32_t>(both_bytes);
    run_case({"shared-narrow-vertex-range", draw_shared(0, 96, 6), pair_coverage(true, true),
        {{0, 0, 0, 0, nullptr, 96, whole, at}}});
    run_case({"shared-offset-and-range", draw_shared(48, 48, 3), {"b"},
        {{0, 0, 48, 0, nullptr, 96, whole, at}}});
    run_case({"shared-whole-buffer", draw_shared(0, 0, 6), pair_coverage(true, true),
        {{0, 0, 0, 0, nullptr, whole, whole, at}}});
    p_vkDestroyPipeline(device, pipeline, nullptr);
}

// --------------------------------------------------- dynamic state mixtures --
static const std::vector<VkDynamicState> core_states{VK_DYNAMIC_STATE_LINE_WIDTH,
    VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
    VK_DYNAMIC_STATE_DEPTH_BOUNDS, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
    VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE};

// Values that would change the picture if anything consumed them. The line
// width is the only one without wideLines.
static void set_core_states()
{
    p_vkCmdSetLineWidth(command, 1.0f);
    p_vkCmdSetDepthBias(command, 1e6f, 0, 1e3f);
    const float constants[4] = {};
    p_vkCmdSetBlendConstants(command, constants);
    p_vkCmdSetDepthBounds(command, 0, 0);
    p_vkCmdSetStencilCompareMask(command, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    p_vkCmdSetStencilWriteMask(command, VK_STENCIL_FACE_FRONT_AND_BACK, 0);
    p_vkCmdSetStencilReference(command, VK_STENCIL_FACE_FRONT_AND_BACK, 255);
}

static void dynamic_mixture_cases(bool extended)
{
    // Core dynamic state alone, with ignored static values next to it.
    pipeline_state core;
    core.dynamic = core_states;
    core.dynamic.push_back(VK_DYNAMIC_STATE_VIEWPORT);
    core.dynamic.push_back(VK_DYNAMIC_STATE_SCISSOR);
    core.line_width = 7;
    core.depth_bias = VK_TRUE;
    const VkPipeline plain = wanted_pipeline(core);
    if (plain) run_case({"mixed-core-states", [&] {
            bind(plain);
            set_core_states();
            p_vkCmdSetViewport(command, 0, 1, &full_viewport);
            p_vkCmdSetScissor(command, 0, 1, &full_scissor);
            vertices_at(at_pair);
            draw(6);
        }, pair_coverage(true, true), {{0, 0, 0}}});
    p_vkDestroyPipeline(device, plain, nullptr);
    // Static depth bias is legal on a colour-only pipeline.
    pipeline_state biased;
    biased.depth_bias = VK_TRUE;
    const VkPipeline still = wanted_pipeline(biased);
    if (still) run_case({"static-depth-bias-no-attachment", [&] {
            bind(still);
            vertices_at(at_pair);
            draw(6);
        }, pair_coverage(true, true), {{0, 0, 0}}});
    p_vkDestroyPipeline(device, still, nullptr);
    if (!extended) return;
    pipeline_state two;
    two.dynamic = {VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_LINE_WIDTH};
    two.line_width = 7;
    const VkPipeline pair = wanted_pipeline(two);
    if (pair) run_case({"mixed-cull-and-line-width", [&] {
            bind(pair);
            p_vkCmdSetLineWidth(command, 1.0f);
            p_vkCmdSetCullModeEXT(command, VK_CULL_MODE_BACK_BIT);
            vertices_at(at_pair);
            draw(6);
        }, pair_coverage(true, false), {{6, 0, 0}}});
    p_vkDestroyPipeline(device, pair, nullptr);
    // Every dynamic state this pipeline can have, at once.
    pipeline_state every;
    every.dynamic = all_dynamic;
    every.dynamic.insert(every.dynamic.end(), core_states.begin(), core_states.end());
    every.line_width = 3;
    every.depth_bias = VK_TRUE;
    const VkPipeline all = wanted_pipeline(every);
    if (all) run_case({"mixed-all-states", [&] {
            bind(all);
            set_core_states();
            vertices2_at(at_pair, VK_WHOLE_SIZE, 16);
            set_all(dynamic_values{});
            draw(6);
        }, pair_coverage(true, true), {{0, 0, 0}}});
    p_vkDestroyPipeline(device, all, nullptr);
}

// A culled draw whose fragment colour comes from a descriptor uniform buffer:
// the raster packet carries the buffer.
static void uniform_cases()
{
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    VkDescriptorSetLayout set_layout;
    NEED(p_vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    const VkPipelineLayout plain_layout = layout;
    const VkShaderModule plain_shader = fragment_shader;
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    fragment_shader = load_shader("uniform.spv");
    VkDeviceMemory memory;
    const VkBuffer colour = make_buffer(256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, memory);
    void *data;
    NEED(p_vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data) == VK_SUCCESS);
    const float green[4] = {0, 1, 0, 1};
    std::memcpy(data, green, sizeof(green));
    p_vkUnmapMemory(device, memory);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    VkDescriptorPool descriptors;
    NEED(p_vkCreateDescriptorPool(device, &pool_info, nullptr, &descriptors) == VK_SUCCESS);
    VkDescriptorSetAllocateInfo allocate_info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate_info.descriptorPool = descriptors;
    allocate_info.descriptorSetCount = 1;
    allocate_info.pSetLayouts = &set_layout;
    VkDescriptorSet set;
    NEED(p_vkAllocateDescriptorSets(device, &allocate_info, &set) == VK_SUCCESS);
    const VkDescriptorBufferInfo buffer_info{colour, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.descriptorCount = 1;
    write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo = &buffer_info;
    p_vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    for (VkFrontFace face : {ccw, cw}) {
        pipeline_state state;
        state.cull = VK_CULL_MODE_BACK_BIT;
        state.face = face;
        const VkPipeline pipeline = need_pipeline(state);
        scene_case item{face == ccw ? "uniform-cull-back-ccw" : "uniform-cull-back-cw", [&] {
                bind(pipeline);
                p_vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0,
                    1, &set, 0, nullptr);
                vertices_at(at_pair);
                draw(6);
            }, pair_coverage(face == ccw, face == cw), {{face == ccw ? 6u : 2u, 0, 0, 256}}};
        item.green = true;
        run_case(item);
        p_vkDestroyPipeline(device, pipeline, nullptr);
    }
    p_vkDestroyDescriptorPool(device, descriptors, nullptr);
    p_vkDestroyBuffer(device, colour, nullptr);
    p_vkFreeMemory(device, memory, nullptr);
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
    p_vkDestroyPipelineLayout(device, layout, nullptr);
    p_vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
    layout = plain_layout;
    fragment_shader = plain_shader;
}

#ifdef OSVGPU_WDDM_FIXTURE
// Uniform buffers of any size and ranges of any length up to the limit: bound in
// place where the miniport takes the buffer, else copied, exactly the range and
// zeros to the next 16 bytes. Ranges above the limit and misaligned offsets stay
// refused (invalid usage).
static void uniform_buffer_cases()
{
    current_case = "uniform-buffers";
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    VkDescriptorSetLayout set_layout;
    NEED(p_vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout) == VK_SUCCESS);
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    const VkPipelineLayout plain_layout = layout;
    const VkShaderModule plain_shader = fragment_shader;
    NEED(p_vkCreatePipelineLayout(device, &layout_info, nullptr, &layout) == VK_SUCCESS);
    fragment_shader = load_shader("uniform.spv");
    const VkPipeline pipeline = need_pipeline(pipeline_state{});
    struct entry {
        VkDeviceSize bytes, offset, range;
        bool accepted, copied;
        uint32_t width;
    };
    const entry entries[] = {
        {256, 0, VK_WHOLE_SIZE, true, false, 256},
        {65536, 0, 65536, true, false, 65536},
        {4096, 256, 1000, true, true, 1008},
        {65540, 64512, 1000, true, true, 1008},
        {131072, 256, 65536, true, true, 65536},
        {131072, 130048, VK_WHOLE_SIZE, true, true, 1024},
        {1000, 256, VK_WHOLE_SIZE, true, true, 752},
        {65540, 4, 0, false, false, 0}, // offset not aligned
        {131072, 128, 16, false, false, 0},
        {131072, 0, 65537, false, false, 0}, // above maxUniformBufferRange
        {131072, 0, VK_WHOLE_SIZE, false, false, 0},
    };
    for (const entry &item : entries) {
        VkDeviceMemory memory;
        const VkBuffer buffer = make_buffer(item.bytes, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
            memory);
        void *mapped;
        NEED(p_vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        auto *data = static_cast<unsigned char *>(mapped);
        for (VkDeviceSize i = 0; i < item.bytes; ++i)
            data[i] = static_cast<unsigned char>(i * 7 + 3);
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1};
        VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pool_info.maxSets = pool_info.poolSizeCount = 1;
        pool_info.pPoolSizes = &size;
        VkDescriptorPool descriptors;
        NEED(p_vkCreateDescriptorPool(device, &pool_info, nullptr, &descriptors) == VK_SUCCESS);
        VkDescriptorSetAllocateInfo allocate_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate_info.descriptorPool = descriptors;
        allocate_info.descriptorSetCount = 1;
        allocate_info.pSetLayouts = &set_layout;
        VkDescriptorSet set;
        NEED(p_vkAllocateDescriptorSets(device, &allocate_info, &set) == VK_SUCCESS);
        const VkDeviceSize range = item.range ? item.range : 16;
        const VkDescriptorBufferInfo buffer_info{buffer, item.offset, range};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = set;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &buffer_info;
        p_vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
        begin_commands();
        bind(pipeline);
        p_vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set,
            0, nullptr);
        vertices_at(at_pair);
        draw(6);
        VkResult result = end_commands();
        // Written after recording: the copy is of the bytes at execution.
        if (item.offset < item.bytes) data[item.offset] = 0xee;
        fake::draws.clear();
        if (result == VK_SUCCESS) {
            NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            submit.commandBufferCount = 1;
            submit.pCommandBuffers = &command;
            result = p_vkQueueSubmit(queue, 1, &submit, fence);
            if (result == VK_SUCCESS)
                NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
        }
        std::printf("uniform buffer=%llu offset=%llu range=%llu result=%d\n",
            (unsigned long long)item.bytes, (unsigned long long)item.offset,
            (unsigned long long)range, int(result));
        CHECK((result == VK_SUCCESS) == item.accepted);
        CHECK(fake::draws.size() == (item.accepted ? 1u : 0u));
        if (item.accepted && fake::draws.size() == 1) {
            const auto &sent = fake::draws[0];
            CHECK(sent.status == OSVGPU_OK && sent.uniform_bytes.size() == item.width);
            const VkDeviceSize length = range == VK_WHOLE_SIZE ? item.bytes - item.offset : range;
            if (item.copied && sent.uniform_bytes.size() == item.width) {
                CHECK(!std::memcmp(sent.uniform_bytes.data(), data + item.offset, length));
                bool zeros = true;
                for (size_t i = length; i < item.width; ++i) zeros &= !sent.uniform_bytes[i];
                CHECK(zeros);
            }
        }
        p_vkUnmapMemory(device, memory);
        p_vkDestroyDescriptorPool(device, descriptors, nullptr);
        p_vkDestroyBuffer(device, buffer, nullptr);
        p_vkFreeMemory(device, memory, nullptr);
    }
    p_vkDestroyPipeline(device, pipeline, nullptr);
    p_vkDestroyShaderModule(device, fragment_shader, nullptr);
    p_vkDestroyPipelineLayout(device, layout, nullptr);
    p_vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
    layout = plain_layout;
    fragment_shader = plain_shader;
    ++cases_run;
}

// -------------------------------------------- invalid usage and refusals --
static void rejected(const char *name, const std::function<void()> &record)
{
    current_case = name;
    begin_commands();
    record();
    CHECK(end_commands() != VK_SUCCESS);
    ++cases_run;
}

static void rejection_cases()
{
    pipeline_state state;
    state.dynamic = all_dynamic;
    const VkPipeline pipeline = need_pipeline(state);
    const VkPipeline plain = need_pipeline(pipeline_state{});
    auto prologue = [&] { bind(pipeline); vertices2_at(0, VK_WHOLE_SIZE, 16); };
    // Every required dynamic state: leave exactly one unset.
    for (int missing = 0; missing < 5; ++missing) {
        rejected("missing-dynamic-state", [&] {
            prologue();
            const dynamic_values v;
            if (missing != 0) p_vkCmdSetViewportWithCountEXT(command, 1, &v.viewport);
            if (missing != 1) p_vkCmdSetScissorWithCountEXT(command, 1, &v.scissor);
            if (missing != 2) p_vkCmdSetCullModeEXT(command, v.cull);
            if (missing != 3) p_vkCmdSetFrontFaceEXT(command, v.face);
            if (missing != 4) p_vkCmdSetPrimitiveTopologyEXT(command, v.topology);
            draw(3);
        });
    }
    rejected("viewport-without-count", [&] {
        prologue();
        const dynamic_values v;
        p_vkCmdSetViewport(command, 0, 1, &v.viewport);
        p_vkCmdSetScissorWithCountEXT(command, 1, &v.scissor);
        dynamic_cull(v.cull, v.face);
        p_vkCmdSetPrimitiveTopologyEXT(command, v.topology);
        draw(3);
    });
    rejected("two-viewports", [&] {
        prologue();
        set_all(dynamic_values{});
        const VkViewport two[2] = {full_viewport, full_viewport};
        p_vkCmdSetViewportWithCountEXT(command, 2, two);
        draw(3);
    });
    for (VkPrimitiveTopology topology : {VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
            VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
            VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY})
        rejected("topology-class", [&] {
            prologue();
            dynamic_values v;
            v.topology = topology;
            set_all(v);
            draw(3);
        });
    // Binding a pipeline with static state makes the dynamic value undefined.
    rejected("static-bind-invalidates", [&] {
        prologue();
        set_all(dynamic_values{});
        bind(plain);
        bind(pipeline);
        vertices2_at(0, VK_WHOLE_SIZE, 16);
        draw(3);
    });
    // Even with viewport and scissor set again, so only the new states are missing.
    rejected("static-bind-invalidates-raster-values", [&] {
        prologue();
        set_all(dynamic_values{});
        bind(plain);
        bind(pipeline);
        vertices2_at(0, VK_WHOLE_SIZE, 16);
        const dynamic_values v;
        p_vkCmdSetViewportWithCountEXT(command, 1, &v.viewport);
        p_vkCmdSetScissorWithCountEXT(command, 1, &v.scissor);
        draw(3);
    });
    rejected("static-bind-invalidates-stride", [&] {
        prologue();
        set_all(dynamic_values{});
        bind(plain);
        bind(pipeline);
        set_all(dynamic_values{});
        vertices2_at(0, VK_WHOLE_SIZE, -1);
        draw(3);
    });
    rejected("stride-never-set", [&] {
        bind(pipeline);
        set_all(dynamic_values{});
        vertices_at(0);
        draw(3);
    });
    // Rules of the bind command itself.
    const struct { const char *name; VkDeviceSize offset, size; int stride; } bindings[] = {
        {"offset-at-end", vertex_bytes, VK_WHOLE_SIZE, 16},
        {"size-past-end", 16, vertex_bytes, 16}, {"stride-32", 0, VK_WHOLE_SIZE, 32},
        {"stride-17", 0, VK_WHOLE_SIZE, 17}};
    for (const auto &item : bindings)
        rejected(item.name, [&] {
            bind(pipeline);
            set_all(dynamic_values{});
            vertices2_at(item.offset, item.size, item.stride);
        });
    // Rules of the draw that consumes the binding.
    const struct { const char *name; VkDeviceSize offset, size; int stride; uint32_t count; }
        consumed[] = {{"draw-offset-unaligned", 2, VK_WHOLE_SIZE, 16, 3},
            {"draw-stride-unaligned", 0, VK_WHOLE_SIZE, 6, 3},
            {"draw-range-stride-8", 0, 40, 8, 5}};
    for (const auto &item : consumed)
        rejected(item.name, [&] {
            bind(pipeline);
            set_all(dynamic_values{});
            vertices2_at(item.offset, item.size, item.stride);
            draw(item.count);
        });
    rejected("draw-offset-unaligned-legacy-bind", [&] {
        bind(plain);
        vertices_at(2);
        draw(3);
    });
    // The last vertex ends exactly at the range's end.
    {
        current_case = "draw-range-stride-8-exact";
        begin_commands();
        bind(pipeline);
        set_all(dynamic_values{});
        vertices2_at(0, 40, 8);
        draw(4);
        CHECK(end_commands() == VK_SUCCESS);
        ++cases_run;
    }
    rejected("bind2-empty-range-with-sizes", [&] {
        const VkDeviceSize size = 16;
        p_vkCmdBindVertexBuffers2EXT(command, 0, 0, &vertex, &size, &size, nullptr);
    });
    rejected("bind2-empty-range-past-bindings", [&] {
        p_vkCmdBindVertexBuffers2EXT(command, 1, 0, nullptr, nullptr, nullptr, nullptr);
    });
    rejected("bind-empty-range", [&] {
        p_vkCmdBindVertexBuffers(command, 0, 0, nullptr, nullptr);
    });
    // Without VK_KHR_maintenance1 the height is positive.
    for (float height : {-64.0f, 0.0f})
        rejected("height-without-maintenance1", [&] {
            bind(pipeline);
            vertices2_at(0, VK_WHOLE_SIZE, 16);
            dynamic_values values;
            values.viewport = {0, 64, 64, height, 0, 1};
            set_all(values);
            draw(3);
        });
    rejected("depth-past-one", [&] {
        const VkViewport past{0, 0, 64, 64, 0, 1.5f};
        p_vkCmdSetViewportWithCountEXT(command, 1, &past);
    });
    rejected("range-too-small-for-draw", [&] {
        bind(pipeline);
        set_all(dynamic_values{});
        vertices2_at(48, 32, 16);
        draw(3);
    });
    rejected("range-too-small-for-stride-0", [&] {
        bind(pipeline);
        set_all(dynamic_values{});
        vertices2_at(48, 12, 0);
        draw(3);
    });
    rejected("binding-one", [&] {
        const VkDeviceSize zero = 0;
        p_vkCmdBindVertexBuffers2EXT(command, 1, 1, &vertex, &zero, nullptr, nullptr);
    });
    // Executing a secondary leaves the primary without pipeline and bindings.
    VkCommandBufferInheritanceInfo inherit{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.pInheritanceInfo = &inherit;
    NEED(p_vkBeginCommandBuffer(secondary, &begin) == VK_SUCCESS);
    NEED(p_vkEndCommandBuffer(secondary) == VK_SUCCESS);
    for (int step = 0; step < 2; ++step) {
        current_case = "state-after-execute";
        NEED(p_vkResetCommandBuffer(command, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo primary{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        NEED(p_vkBeginCommandBuffer(command, &primary) == VK_SUCCESS);
        bind(plain);
        vertices_at(0);
        p_vkCmdExecuteCommands(command, 1, &secondary);
        VkClearValue clear{};
        VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        render.renderPass = pass;
        render.framebuffer = framebuffer;
        render.renderArea = full_scissor;
        render.clearValueCount = 1;
        render.pClearValues = &clear;
        p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
        if (step == 0) vertices_at(0); // Only the pipeline is missing.
        else bind(plain);              // Only the vertex binding is missing.
        draw(3);
        p_vkCmdEndRenderPass(command);
        CHECK(p_vkEndCommandBuffer(command) != VK_SUCCESS);
        ++cases_run;
    }
    p_vkDestroyPipeline(device, pipeline, nullptr);
    p_vkDestroyPipeline(device, plain, nullptr);

    // Pipeline shapes outside the profile.
    current_case = "pipeline-refusals";
    auto refused = [&](pipeline_state bad) {
        VkPipeline out;
        CHECK(make_pipeline(bad, out) == VK_ERROR_FEATURE_NOT_PRESENT && !out);
    };
    pipeline_state bad;
    bad.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    refused(bad);
    bad.dynamic = {VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY}; // The class stays static.
    refused(bad);
    bad = {};
    bad.cull = 4;
    refused(bad);
    bad = {};
    bad.face = static_cast<VkFrontFace>(2);
    refused(bad);
    bad = {};
    bad.dynamic = {VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_CULL_MODE};
    refused(bad);
    bad.dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT};
    bad.viewports = 0;
    refused(bad);
    bad = {};
    bad.dynamic = {VK_DYNAMIC_STATE_VIEWPORT_WITH_COUNT};
    bad.viewports = 1;
    refused(bad);
    bad = {};
    bad.dynamic = {VK_DYNAMIC_STATE_SCISSOR_WITH_COUNT};
    bad.scissors = 1;
    refused(bad);
    bad = {};
    bad.dynamic = {VK_DYNAMIC_STATE_LINE_WIDTH, VK_DYNAMIC_STATE_LINE_WIDTH};
    refused(bad);
    bad = {};
    bad.dynamic = {VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    refused(bad);
    bad = {};
    bad.line_width = 2; // Static, so wideLines would be needed.
    refused(bad);
    bad = {};
    bad.dynamic = {VK_DYNAMIC_STATE_RASTERIZER_DISCARD_ENABLE};
    refused(bad);
    bad = {};
    bad.stride = 32;
    refused(bad);
    // A static viewport outside what the device allows.
    bad = {};
    bad.viewport = {0, 64, 64, -64, 0, 1};
    refused(bad);
    bad.viewport = {0, 0, 64, 64, 0, 1.5f};
    refused(bad);
}
#endif

// D16 with optimal tiling is the one depth attachment: its draws consume the
// depth test, write and compare states. D16 with linear tiling, and every other
// depth or stencil format with either tiling, may not be one: the stencil and
// depth bounds states have no consumer. If this fails, see
// vulkan/raster_state.inc.
static void no_depth_attachment_format()
{
    current_case = "no-other-depth-stencil-attachment";
    VkFormatProperties d16{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &d16);
    CHECK(!(d16.linearTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT));
    for (VkFormat format : {VK_FORMAT_X8_D24_UNORM_PACK32,
            VK_FORMAT_D32_SFLOAT, VK_FORMAT_S8_UINT, VK_FORMAT_D16_UNORM_S8_UINT,
            VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkFormatProperties properties{};
        p_vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        CHECK(!((properties.linearTilingFeatures | properties.optimalTilingFeatures) &
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT));
    }
}

// VK_EXT_extended_dynamic_state depends on an instance extension. An instance
// that did not enable it is offered neither the extension nor, from the ICD,
// its commands.
static void dependency_cases(const char *loader, const char *icd)
{
    current_case = "instance-dependency";
    const VkInstance main_instance = instance;
    const VkPhysicalDevice main_physical = physical;
    create_instance(loader, icd, false);
    uint32_t count = 0;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr) ==
        VK_SUCCESS);
    std::vector<VkExtensionProperties> list(count);
    uint32_t filled = count;
    NEED(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &filled, list.data()) ==
        VK_SUCCESS);
    CHECK(filled == count);
    for (const auto &item : list)
        CHECK(std::strncmp(item.extensionName, "VK_EXT_extended_dynamic_state", 29));
    for (uint32_t capacity = 0; capacity < count; ++capacity) { // Short arrays.
        uint32_t written = capacity;
        CHECK(p_vkEnumerateDeviceExtensionProperties(physical, nullptr, &written,
            list.data()) == VK_INCOMPLETE && written == capacity);
    }
    CHECK(make_device(true, -1) == VK_ERROR_EXTENSION_NOT_PRESENT);
    // A loader may answer instance lookup with its own trampoline.
    if (fixture_build)
        for (const char *name : {"vkCmdSetCullModeEXT", "vkCmdBindVertexBuffers2EXT",
                "vkCmdSetStencilOpEXT", "vkCmdSetRasterizerDiscardEnableEXT",
                "vkCmdSetPatchControlPointsEXT", "vkCmdSetPolygonModeEXT",
                "vkCmdSetColorBlendEnableEXT"})
            CHECK(gipa(instance, name) == nullptr);
    p_vkDestroyInstance(instance, nullptr);
    instance = main_instance;
    physical = main_physical;
    std::printf("case instance-dependency done\n");
    ++cases_run;
}

static void capable_suite()
{
    current_case = "capability";
    CHECK(extension_listed());
    CHECK(reported_feature() == VK_TRUE);
    no_depth_attachment_format();
    for (const char *name : {"vkCmdSetCullModeEXT", "vkCmdSetFrontFaceEXT",
            "vkCmdSetPrimitiveTopologyEXT", "vkCmdSetViewportWithCountEXT",
            "vkCmdBindVertexBuffers2EXT", "vkCmdSetStencilOpEXT"})
        CHECK(gipa(instance, name) != nullptr);

    // A device that did not enable the extension keeps the static state only.
    current_case = "extension-not-enabled";
    NEED(make_device(false, -1) == VK_SUCCESS);
    load_device_functions();
    CHECK(extended_resolved() == 0);
    create_resources();
    {
        pipeline_state dynamic;
        dynamic.dynamic = {VK_DYNAMIC_STATE_CULL_MODE};
        VkPipeline out;
        if (fixture_build) // Invalid usage: the state needs the extension.
            CHECK(make_pipeline(dynamic, out) == VK_ERROR_FEATURE_NOT_PRESENT);
        pipeline_state back;
        back.cull = VK_CULL_MODE_BACK_BIT;
        const VkPipeline pipeline = need_pipeline(back);
        run_case({"no-extension-static-back", [&] {
                bind(pipeline);
                vertices_at(at_pair);
                draw(6);
            }, pair_coverage(true, false), {{2 | 4, 0, 0}}});
        p_vkDestroyPipeline(device, pipeline, nullptr);
        dynamic_mixture_cases(false);
    }
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);

    current_case = "device";
    if (fixture_build) { // Invalid usage: the feature without its extension.
        CHECK(make_device(false, 1) == VK_ERROR_FEATURE_NOT_PRESENT);
        CHECK(make_device(false, 0) == VK_SUCCESS);
        p_vkDestroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(
            p_vkGetDeviceProcAddr(device, "vkDestroyDevice"));
        p_vkDestroyDevice(device, nullptr);
    }
    NEED(make_device(true, 1) == VK_SUCCESS);
    load_device_functions();
    CHECK(extended_resolved() == 12);
    // The Vulkan 1.3 names stay absent on this 1.0 device.
    for (const char *name : {"vkCmdSetCullMode", "vkCmdSetFrontFace",
            "vkCmdSetPrimitiveTopology", "vkCmdBindVertexBuffers2",
            "vkCmdSetViewportWithCount", "vkCmdSetDepthTestEnable"})
        CHECK(p_vkGetDeviceProcAddr(device, name) == nullptr);
    create_resources();
    static_state_cases();
    extended_state_cases();
    depth_range_cases();
    depth_range_dynamic_cases();
    binding_rule_cases();
    shared_buffer_cases();
    dynamic_mixture_cases(true);
    if (push_cases) {
        push_constant_cases();
        uniform_cases();
#ifdef OSVGPU_WDDM_FIXTURE
        uniform_buffer_cases();
#endif
    }
#ifdef OSVGPU_WDDM_FIXTURE
    rejection_cases();
#endif
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);

    // VK_KHR_maintenance1: negative and zero viewport heights.
    current_case = "maintenance1";
    with_maintenance1 = true;
    NEED(make_device(true, 1) == VK_SUCCESS);
    with_maintenance1 = false;
    load_device_functions();
    CHECK(extended_resolved() == 12);
    create_resources();
    negative_height_cases();
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}

// A miniport without the capability: nothing new is offered, and the default
// pipeline draws with the packet it used before.
static void absent_suite()
{
    current_case = "capability-absent";
    CHECK(!extension_listed());
    // A driver that knows the structure writes FALSE; an older one leaves it.
    CHECK(reported_feature() != VK_TRUE);
    CHECK(make_device(true, 1) == VK_ERROR_EXTENSION_NOT_PRESENT);
    CHECK(make_device(true, -1) == VK_ERROR_EXTENSION_NOT_PRESENT);
    NEED(make_device(false, -1) == VK_SUCCESS);
    p_vkDestroyDevice = reinterpret_cast<PFN_vkDestroyDevice>(
        p_vkGetDeviceProcAddr(device, "vkDestroyDevice"));
    CHECK(extended_resolved() == 0);
    uint32_t count = 1;
    VkQueueFamilyProperties family{};
    p_vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, &family);
    if (!(family.queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
        std::printf("no graphics queue on this miniport: no draws to compare\n");
        p_vkDestroyDevice(device, nullptr);
        return;
    }
    load_device_functions();
    create_resources();
    current_case = "capability-absent";
    pipeline_state bad;
    VkPipeline out;
    bad.cull = VK_CULL_MODE_BACK_BIT;
    CHECK(make_pipeline(bad, out) == VK_ERROR_FEATURE_NOT_PRESENT && !out);
    bad = {};
    bad.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    CHECK(make_pipeline(bad, out) == VK_ERROR_FEATURE_NOT_PRESENT && !out);
    bad = {};
    VkPipelineDepthStencilStateCreateInfo depth{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    bad.depth_stencil = &depth;
    CHECK(make_pipeline(bad, out) == VK_ERROR_FEATURE_NOT_PRESENT && !out);
    const VkPipeline plain = need_pipeline(pipeline_state{});
    run_case({"absent-default", [&] { bind(plain); vertices_at(at_pair); draw(6); },
        pair_coverage(true, true), {{0, 0, 0}}});
    run_case({"absent-offset-replaced", [&] {
            bind(plain);
            vertices_at(48);
            vertices_at(at_pair);
            draw(6);
        }, pair_coverage(true, true), {{0, 0, 0}}});
#ifdef OSVGPU_WDDM_FIXTURE
    current_case = "absent-offset-refused";
    begin_commands();
    bind(plain);
    vertices_at(48);
    draw(3);
    CHECK(end_commands() != VK_SUCCESS);
    ++cases_run;
#endif
    p_vkDestroyPipeline(device, plain, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}

#if defined(OSVGPU_WDDM_FIXTURE) && !defined(OSVGPU_OUTPUT_STATE_TEST)
static void occlusion_fixture()
{
    current_case = "occlusion";
    NEED(make_device(false, -1) == VK_SUCCESS);
    load_device_functions();
    create_resources();
    const VkPipeline pipeline = need_pipeline(pipeline_state{});
    PFN_vkCreateQueryPool create;
    PFN_vkDestroyQueryPool destroy;
    PFN_vkCmdResetQueryPool reset;
    PFN_vkCmdBeginQuery begin;
    PFN_vkCmdEndQuery end;
    PFN_vkGetQueryPoolResults get;
    PFN_vkCmdCopyQueryPoolResults copy;
    load_one(create, "vkCreateQueryPool");
    load_one(destroy, "vkDestroyQueryPool");
    load_one(reset, "vkCmdResetQueryPool");
    load_one(begin, "vkCmdBeginQuery");
    load_one(end, "vkCmdEndQuery");
    load_one(get, "vkGetQueryPoolResults");
    load_one(copy, "vkCmdCopyQueryPoolResults");
    VkQueryPoolCreateInfo info{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    info.queryType = VK_QUERY_TYPE_OCCLUSION;
    info.queryCount = 2;
    VkQueryPool pool;
    NEED(create(device, &info, nullptr, &pool) == VK_SUCCESS);
    begin_commands(reset, pool);
    bind(pipeline);
    vertices_at(at_pair);
    begin(command, pool, 0, 0);
    draw(3);
    draw(3);
    end(command, pool, 0);
    p_vkCmdEndRenderPass(command);
    constexpr VkQueryResultFlags flags =
        VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT;
    copy(command, pool, 0, 2, readback, 0, 16, flags);
    NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
    uint64_t results[4] = {};
    CHECK(get(device, pool, 0, 2, sizeof(results), results, 16, flags) == VK_NOT_READY);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull) == VK_SUCCESS);
    CHECK(fake::reports == 2);
    CHECK(get(device, pool, 0, 1, sizeof(results), results, 16,
        flags | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS);
    CHECK(results[0] == 0x20000002bull && results[1] == 1);
    CHECK(get(device, pool, 1, 1, sizeof(results) / 2, results + 2, 16, flags) == VK_NOT_READY);
    CHECK(results[3] == 0 && !std::memcmp(results, pixels, sizeof(results)));
    destroy(device, pool, nullptr);
    p_vkDestroyPipeline(device, pipeline, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
}
#endif

#ifdef OSVGPU_WDDM_FIXTURE
// Command 48 carries one non-instanced triangle. A D24S8 pass refuses an
// instance-rate pipeline at creation, and an instance count above one or a
// non-zero first instance at recording; the same pipeline and plain draws pass.
static void d24s8_refusal_fixture()
{
    current_case = "d24s8-instanced-refusal";
    constexpr auto format = VK_FORMAT_D24_UNORM_S8_UINT;
    VkFormatProperties properties{};
    p_vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
    NEED(properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    NEED(make_device(false, -1) == VK_SUCCESS);
    load_device_functions();
    create_resources();
    p_vkDestroyFramebuffer(device, framebuffer, nullptr);
    p_vkDestroyRenderPass(device, pass, nullptr);
    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {extent, extent, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = VK_SAMPLE_COUNT_1_BIT;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    VkImage depth;
    NEED(p_vkCreateImage(device, &image_info, nullptr, &depth) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    p_vkGetImageMemoryRequirements(device, depth, &requirements);
    auto depth_memory = allocate(requirements);
    NEED(p_vkBindImageMemory(device, depth, depth_memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = depth;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT, 0, 1, 0, 1};
    VkImageView depth_view;
    NEED(p_vkCreateImageView(device, &view_info, nullptr, &depth_view) == VK_SUCCESS);
    const VkAttachmentDescription attachments[] = {
        {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
        {0, format, VK_SAMPLE_COUNT_1_BIT, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL},
    };
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    subpass.pDepthStencilAttachment = &depth_ref;
    const VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0,
        2, attachments, 1, &subpass, 0, nullptr};
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    const VkImageView views[] = {view, depth_view};
    const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        nullptr, 0, pass, 2, views, extent, extent, 1};
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);

    VkPipelineDepthStencilStateCreateInfo stencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    stencil.depthTestEnable = stencil.depthWriteEnable = stencil.stencilTestEnable = VK_TRUE;
    stencil.depthCompareOp = VK_COMPARE_OP_LESS;
    stencil.front = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP,
        VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 1};
    stencil.back = stencil.front;
    pipeline_state state{};
    state.depth_stencil = &stencil;
    VkPipeline instanced = VK_NULL_HANDLE;
    state.rate = VK_VERTEX_INPUT_RATE_INSTANCE;
    CHECK(make_pipeline(state, instanced) == VK_ERROR_FEATURE_NOT_PRESENT);
    state.rate = VK_VERTEX_INPUT_RATE_VERTEX;
    const auto pipeline = need_pipeline(state);
    auto record = [&](uint32_t instances, uint32_t first_instance) {
        NEED(p_vkResetCommandBuffer(command, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        NEED(p_vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
        VkClearValue clears[2]{};
        clears[1].depthStencil = {1.0f, 0};
        const VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
            pass, framebuffer, full_scissor, 2, clears};
        p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
        bind(pipeline);
        vertices_at(0);
        p_vkCmdDraw(command, 3, instances, 0, first_instance);
        p_vkCmdEndRenderPass(command);
        return p_vkEndCommandBuffer(command);
    };
    CHECK(record(1, 0) == VK_SUCCESS);   // control: one non-instanced triangle
    CHECK(record(2, 0) != VK_SUCCESS);   // instance count above one
    CHECK(record(1, 1) != VK_SUCCESS);   // non-zero first instance
    CHECK(record(1, 0) == VK_SUCCESS);   // the buffer records again after a refusal
    std::printf("case d24s8-instanced-refusal done\n");
    ++cases_run;
    p_vkDestroyPipeline(device, pipeline, nullptr);
    destroy_resources();
    p_vkDestroyImageView(device, depth_view, nullptr);
    p_vkDestroyImage(device, depth, nullptr);
    p_vkFreeMemory(device, depth_memory, nullptr);
    p_vkDestroyDevice(device, nullptr);
}
#endif

#ifndef OSVGPU_WDDM_FIXTURE
static void d24s8_native(bool multisample = false)
{
    current_case = multisample ? "d24s8-msaa-paired" : "d24s8-dynamic-stencil";
    const auto sample_count = multisample ? VK_SAMPLE_COUNT_4_BIT : VK_SAMPLE_COUNT_1_BIT;
    constexpr auto format = VK_FORMAT_D24_UNORM_S8_UINT;
    constexpr VkImageAspectFlags aspects = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT |
        (multisample ? 0u : VkImageUsageFlags(VK_IMAGE_USAGE_TRANSFER_SRC_BIT));
    VkFormatProperties format_properties{};
    p_vkGetPhysicalDeviceFormatProperties(physical, format, &format_properties);
    NEED((format_properties.optimalTilingFeatures & (VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_TRANSFER_SRC_BIT)) ==
        (VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT));
    PFN_vkGetPhysicalDeviceImageFormatProperties formats = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(formats);
    VkImageFormatProperties supported{};
    NEED(formats(physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, 0,
        &supported) == VK_SUCCESS);
    NEED(supported.maxExtent.width >= extent && supported.maxExtent.height >= extent &&
        supported.maxArrayLayers >= 1 && supported.maxMipLevels >= 1 &&
        (supported.sampleCounts & sample_count));
    VkPhysicalDeviceProperties properties{};
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    NEED(properties.limits.maxColorAttachments >= 1 &&
        (properties.limits.framebufferStencilSampleCounts & sample_count) &&
        (properties.limits.framebufferDepthSampleCounts & sample_count) &&
        (properties.limits.framebufferColorSampleCounts & sample_count));
    std::printf("D24S8 optimalFeatures=%#x samples=%#x stencilFramebufferSamples=%#x\n",
        format_properties.optimalTilingFeatures, supported.sampleCounts,
        properties.limits.framebufferStencilSampleCounts);
    // Every limit and tuple this case relies on, before any resource exists.
    const VkPhysicalDeviceLimits &limits = properties.limits;
    NEED(limits.maxViewports >= 1 && extent <= limits.maxViewportDimensions[0] &&
        extent <= limits.maxViewportDimensions[1] && limits.viewportBoundsRange[0] <= 0 &&
        float(extent) <= limits.viewportBoundsRange[1]);
    // One binding, one R32G32B32A32_SFLOAT attribute at offset 0, stride 16.
    NEED(limits.maxVertexInputBindings >= 1 && limits.maxVertexInputAttributes >= 1 &&
        limits.maxVertexInputBindingStride >= 16);
    VkFormatProperties position{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &position);
    NEED(position.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    NEED(extent <= limits.maxFramebufferWidth && extent <= limits.maxFramebufferHeight &&
        limits.maxFramebufferLayers >= 1);
    // Harness (colour image, readback, vertex, index, shared buffers), the
    // depth image, and the aspect buffer or the 4x colour and resolve images.
    NEED(limits.maxMemoryAllocationCount >= 9);
    // The harness colour image: linear RGBA8 attachment and transfer source.
    VkFormatProperties rgba8{};
    p_vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &rgba8);
    const VkFormatFeatureFlags attachment_source =
        VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT;
    NEED((rgba8.linearTilingFeatures & attachment_source) == attachment_source);
    VkImageFormatProperties harness{};
    NEED(formats(physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &harness) == VK_SUCCESS);
    NEED((harness.sampleCounts & VK_SAMPLE_COUNT_1_BIT) && harness.maxExtent.width >= extent &&
        harness.maxExtent.height >= extent && harness.maxMipLevels >= 1 && harness.maxArrayLayers >= 1);
    if (multisample) {
        // 4x optimal colour target (resolve source) and linear resolve destination.
        NEED((rgba8.optimalTilingFeatures & attachment_source) == attachment_source);
        const VkFormatFeatureFlags transfer = VK_FORMAT_FEATURE_TRANSFER_SRC_BIT |
            VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        NEED((rgba8.linearTilingFeatures & transfer) == transfer);
        // make_device enables VK_KHR_maintenance1 for this case, so it must be advertised.
        const auto extensions = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
            gipa(instance, "vkEnumerateDeviceExtensionProperties"));
        NEED(extensions);
        uint32_t count = 0;
        NEED(extensions(physical, nullptr, &count, nullptr) == VK_SUCCESS);
        std::vector<VkExtensionProperties> listed(count);
        NEED(extensions(physical, nullptr, &count, listed.data()) == VK_SUCCESS);
        bool maintenance1 = false;
        for (const auto &extension : listed)
            maintenance1 |= !std::strcmp(extension.extensionName, VK_KHR_MAINTENANCE1_EXTENSION_NAME);
        NEED(maintenance1);
    }

    with_maintenance1 = multisample;
    NEED(make_device(false, -1) == VK_SUCCESS);
    load_device_functions();
    create_resources();
    p_vkDestroyFramebuffer(device, framebuffer, nullptr);
    p_vkDestroyRenderPass(device, pass, nullptr);
    PFN_vkCmdSetStencilCompareMask compare_mask;
    PFN_vkCmdSetStencilWriteMask write_mask;
    PFN_vkCmdSetStencilReference reference;
    load_one(compare_mask, "vkCmdSetStencilCompareMask");
    load_one(write_mask, "vkCmdSetStencilWriteMask");
    load_one(reference, "vkCmdSetStencilReference");

    VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image_info.imageType = VK_IMAGE_TYPE_2D;
    image_info.format = format;
    image_info.extent = {extent, extent, 1};
    image_info.mipLevels = image_info.arrayLayers = 1;
    image_info.samples = sample_count;
    image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
    image_info.usage = usage;
    VkImage depth;
    NEED(p_vkCreateImage(device, &image_info, nullptr, &depth) == VK_SUCCESS);
    VkMemoryRequirements requirements{};
    p_vkGetImageMemoryRequirements(device, depth, &requirements);
    auto depth_memory = allocate(requirements);
    NEED(requirements.size <= supported.maxResourceSize);
    NEED(p_vkBindImageMemory(device, depth, depth_memory, 0) == VK_SUCCESS);
    VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view_info.image = depth;
    view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view_info.format = format;
    view_info.subresourceRange = {aspects, 0, 1, 0, 1};
    VkImageView depth_view;
    NEED(p_vkCreateImageView(device, &view_info, nullptr, &depth_view) == VK_SUCCESS);

    VkImage color_target = image, resolve_target = VK_NULL_HANDLE;
    VkImageView color_view = view;
    VkDeviceMemory color_memory = VK_NULL_HANDLE, resolve_memory = VK_NULL_HANDLE;
    PFN_vkCmdResolveImage resolve_image = nullptr;
    if (multisample) {
        auto make_color = [&](VkSampleCountFlagBits samples, VkImageTiling tiling,
                VkImageUsageFlags usage, VkDeviceMemory &allocation) {
            image_info.format = VK_FORMAT_R8G8B8A8_UNORM;
            image_info.samples = samples;
            image_info.tiling = tiling;
            image_info.usage = usage;
            VkImageFormatProperties tuple{};
            NEED(formats(physical, image_info.format, VK_IMAGE_TYPE_2D, tiling, usage, 0,
                &tuple) == VK_SUCCESS);
            NEED((tuple.sampleCounts & samples) && tuple.maxArrayLayers >= 1 &&
                tuple.maxMipLevels >= 1 && tuple.maxExtent.width >= extent &&
                tuple.maxExtent.height >= extent);
            VkImage output;
            NEED(p_vkCreateImage(device, &image_info, nullptr, &output) == VK_SUCCESS);
            VkMemoryRequirements memory_requirements{};
            p_vkGetImageMemoryRequirements(device, output, &memory_requirements);
            NEED(memory_requirements.size <= tuple.maxResourceSize);
            allocation = allocate(memory_requirements);
            NEED(p_vkBindImageMemory(device, output, allocation, 0) == VK_SUCCESS);
            return output;
        };
        color_target = make_color(sample_count, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, color_memory);
        resolve_target = make_color(VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, resolve_memory);
        view_info.image = color_target;
        view_info.format = VK_FORMAT_R8G8B8A8_UNORM;
        view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        NEED(p_vkCreateImageView(device, &view_info, nullptr, &color_view) == VK_SUCCESS);
        load_one(resolve_image, "vkCmdResolveImage");
    }

    const VkAttachmentDescription attachments[] = {
        {0, VK_FORMAT_R8G8B8A8_UNORM, sample_count, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
        {0, format, sample_count, VK_ATTACHMENT_LOAD_OP_CLEAR,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
            VK_IMAGE_LAYOUT_UNDEFINED, multisample ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL :
                VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL},
    };
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    subpass.pDepthStencilAttachment = &depth_ref;
    const VkSubpassDependency dependency{0, VK_SUBPASS_EXTERNAL,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, 0};
    const VkRenderPassCreateInfo pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, nullptr, 0,
        2, attachments, 1, &subpass, 1, &dependency};
    NEED(p_vkCreateRenderPass(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
    const VkImageView views[] = {color_view, depth_view};
    const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        nullptr, 0, pass, 2, views, extent, extent, 1};
    NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer) == VK_SUCCESS);

    VkPipelineDepthStencilStateCreateInfo stencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    stencil.depthTestEnable = stencil.depthWriteEnable = stencil.stencilTestEnable = VK_TRUE;
    stencil.depthCompareOp = VK_COMPARE_OP_LESS;
    stencil.front = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP,
        VK_COMPARE_OP_EQUAL, 0xff, 0xff, 0};
    stencil.back = stencil.front;
    pipeline_state state{};
    state.depth_stencil = &stencil;
    state.samples = sample_count;
    state.dynamic = {VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
        VK_DYNAMIC_STATE_STENCIL_REFERENCE};
    const auto pipeline = need_pipeline(state);
    VkDeviceMemory aspect_memory;
    constexpr auto stencil_offset = extent * extent * 4;
    const auto aspect_buffer = multisample ? VK_NULL_HANDLE : make_buffer(stencil_offset + extent * extent,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT, aspect_memory);

    auto run = [&](float depth_clear, bool passes_depth, bool front_passes) {
        NEED(p_vkResetCommandBuffer(command, 0) == VK_SUCCESS);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        NEED(p_vkBeginCommandBuffer(command, &begin) == VK_SUCCESS);
        VkClearValue clears[2]{};
        clears[0].color.float32[0] = clears[0].color.float32[2] = clears[0].color.float32[3] = 1;
        clears[1].depthStencil = {depth_clear, 0xa5};
        const VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
            pass, framebuffer, full_scissor, 2, clears};
        p_vkCmdBeginRenderPass(command, &render, VK_SUBPASS_CONTENTS_INLINE);
        bind(pipeline);
        vertices_at(0);
        compare_mask(command, VK_STENCIL_FACE_FRONT_BIT, front_passes ? 0xf0 : 0xff);
        compare_mask(command, VK_STENCIL_FACE_BACK_BIT, front_passes ? 0xff : 0x0f);
        write_mask(command, VK_STENCIL_FACE_FRONT_BIT, 0x0f);
        write_mask(command, VK_STENCIL_FACE_BACK_BIT, 0xf0);
        reference(command, VK_STENCIL_FACE_FRONT_BIT, 0xab);
        reference(command, VK_STENCIL_FACE_BACK_BIT, front_passes ? 0xab : 0xb5);
        draw(6);
        p_vkCmdEndRenderPass(command);
        VkBufferImageCopy copy[2]{};
        copy[0].imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
        copy[0].imageExtent = {extent, extent, 1};
        copy[1] = copy[0];
        copy[1].bufferOffset = stencil_offset;
        copy[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
        if (multisample) {
            VkImageMemoryBarrier transition{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
                0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED,
                VK_QUEUE_FAMILY_IGNORED, resolve_target, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &transition);
            const VkImageSubresourceLayers color_layers{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            const VkImageResolve region{color_layers, {}, color_layers, {}, {extent, extent, 1}};
            resolve_image(command, color_target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                resolve_target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            transition.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            transition.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            transition.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            transition.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                0, 0, nullptr, 0, nullptr, 1, &transition);
        } else p_vkCmdCopyImageToBuffer(command, depth, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, aspect_buffer, 2, copy);
        copy[0].imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        p_vkCmdCopyImageToBuffer(command, multisample ? resolve_target : image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, copy);
        const VkMemoryBarrier read_barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &read_barrier, 0, nullptr, 0, nullptr);
        NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
        NEED(p_vkResetFences(device, 1, &fence) == VK_SUCCESS);
        const VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr,
            1, &command, 0, nullptr};
        NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
        NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ULL) == VK_SUCCESS);
        const uint32_t left = 16 * extent + 9, right = 16 * extent + 41, outside = 0;
        const bool left_passes = passes_depth && front_passes;
        const bool right_passes = passes_depth && !front_passes;
        if (!multisample) {
            void *mapped;
            NEED(p_vkMapMemory(device, aspect_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
            const auto *depth_pixels = static_cast<const uint32_t *>(mapped);
            const auto *stencil_pixels = static_cast<const uint8_t *>(mapped) + stencil_offset;
            const uint32_t clear_z = static_cast<uint32_t>(depth_clear * 16777215.f + 0.5f);
            auto check_depth = [&](uint32_t pixel, uint32_t want) {
                CHECK(std::abs(static_cast<int>(depth_pixels[pixel]) - static_cast<int>(want)) <= 1);
            };
            std::printf("D24S8 clear=%g stencil=%02x/%02x/%02x depth=%06x/%06x/%06x\n",
                depth_clear, stencil_pixels[left], stencil_pixels[right], stencil_pixels[outside],
                depth_pixels[left], depth_pixels[right], depth_pixels[outside]);
            CHECK(stencil_pixels[left] == (left_passes ? 0xab : 0xa5));
            CHECK(stencil_pixels[right] == (right_passes ? 0xb5 : 0xa5));
            CHECK(stencil_pixels[outside] == 0xa5);
            check_depth(left, left_passes ? 0x800000 : clear_z);
            check_depth(right, right_passes ? 0x800000 : clear_z);
            check_depth(outside, clear_z);
            p_vkUnmapMemory(device, aspect_memory);
        } else {
            std::printf("D24S8 4x color blue=%u/%u/%u expected=%u/%u/255\n",
                pixels[left * 4 + 2], pixels[right * 4 + 2], pixels[outside * 4 + 2],
                left_passes ? 64u : 255u, right_passes ? 64u : 255u);
        }
        CHECK(pixels[left * 4 + 2] == (left_passes ? 64 : 255));
        CHECK(pixels[right * 4 + 2] == (right_passes ? 64 : 255));
        CHECK(pixels[outside * 4 + 2] == 255);
    };
    run(0.75f, true, true);
    run(0.75f, true, false);
    run(0.25f, false, true);
    p_vkDestroyPipeline(device, pipeline, nullptr);
    if (!multisample) {
        p_vkDestroyBuffer(device, aspect_buffer, nullptr);
        p_vkFreeMemory(device, aspect_memory, nullptr);
    }
    destroy_resources();
    if (multisample) {
        p_vkDestroyImageView(device, color_view, nullptr);
        p_vkDestroyImage(device, color_target, nullptr);
        p_vkFreeMemory(device, color_memory, nullptr);
        p_vkDestroyImage(device, resolve_target, nullptr);
        p_vkFreeMemory(device, resolve_memory, nullptr);
    }
    p_vkDestroyImageView(device, depth_view, nullptr);
    p_vkDestroyImage(device, depth, nullptr);
    p_vkFreeMemory(device, depth_memory, nullptr);
    p_vkDestroyDevice(device, nullptr);
}
#endif

#ifndef OSVGPU_OUTPUT_STATE_TEST
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && !defined(OSVGPU_WDDM_FIXTURE)
static int test_public_depth_resolve(const char *loader, bool stencil, [[maybe_unused]] bool dynamic = false)
{
    current_case = stencil ? "render-pass-2-d24s8-sample-zero" : "render-pass-2-d16-sample-zero";
    const VkFormat depth_format = stencil ? VK_FORMAT_D24_UNORM_S8_UINT : VK_FORMAT_D16_UNORM;
    const VkImageAspectFlags depth_aspects = VK_IMAGE_ASPECT_DEPTH_BIT |
        (stencil ? static_cast<VkImageAspectFlags>(VK_IMAGE_ASPECT_STENCIL_BIT) : 0u);
    create_instance(loader, nullptr);
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    NEED(make_device(false, -1, true, true, true, !dynamic, dynamic) == VK_SUCCESS);
#else
    NEED(make_device(false, -1, true, true, true, true) == VK_SUCCESS);
#endif
    load_device_functions();
    const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2KHR>(
        gipa(instance, "vkGetPhysicalDeviceProperties2KHR"));
    const auto format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
        gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
    NEED(properties2 && format_properties);
    VkPhysicalDeviceDepthStencilResolveProperties resolve_properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DEPTH_STENCIL_RESOLVE_PROPERTIES};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &resolve_properties};
    properties2(physical, &properties);
    NEED(resolve_properties.supportedDepthResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
    NEED(resolve_properties.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT);
    const auto &limits = properties.properties.limits;
    NEED(!stencil || (limits.framebufferStencilSampleCounts & VK_SAMPLE_COUNT_4_BIT));
    NEED((limits.framebufferDepthSampleCounts & limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_4_BIT) &&
        limits.maxFramebufferWidth >= extent && limits.maxFramebufferHeight >= extent &&
        limits.maxFramebufferLayers >= 1 && limits.maxColorAttachments >= 1 &&
        limits.maxViewportDimensions[0] >= extent && limits.maxViewportDimensions[1] >= extent);

    create_resources();
    VkImage targets[3]{};
    VkDeviceMemory memory[3]{};
    VkImageView views[3]{};
    const VkAttachmentReference2 refs[] = {
        {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 0,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_COLOR_BIT},
        {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 1,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, depth_aspects},
        {VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2, nullptr, 2,
            VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, depth_aspects}};
    VkAttachmentDescription2 attachments[3]{};
    for (unsigned i = 0; i < 3; ++i) {
        VkImageCreateInfo image_info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        image_info.imageType = VK_IMAGE_TYPE_2D;
        image_info.format = i ? depth_format : VK_FORMAT_R8G8B8A8_UNORM;
        image_info.extent = {extent, extent, 1};
        image_info.mipLevels = image_info.arrayLayers = 1;
        image_info.samples = i == 2 ? VK_SAMPLE_COUNT_1_BIT : VK_SAMPLE_COUNT_4_BIT;
        image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
        image_info.usage = i ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        if (i == 2) image_info.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        VkImageFormatProperties format{};
        NEED(format_properties(physical, image_info.format, image_info.imageType, image_info.tiling,
            image_info.usage, 0, &format) == VK_SUCCESS);
        NEED((format.sampleCounts & image_info.samples) && format.maxArrayLayers >= 1 &&
            format.maxMipLevels >= 1 && format.maxExtent.width >= extent && format.maxExtent.height >= extent);
        NEED(p_vkCreateImage(device, &image_info, nullptr, &targets[i]) == VK_SUCCESS);
        VkMemoryRequirements requirements{};
        p_vkGetImageMemoryRequirements(device, targets[i], &requirements);
        NEED(requirements.size <= format.maxResourceSize);
        memory[i] = allocate(requirements);
        NEED(p_vkBindImageMemory(device, targets[i], memory[i], 0) == VK_SUCCESS);
        VkImageViewCreateInfo view_info{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view_info.image = targets[i];
        view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view_info.format = image_info.format;
        view_info.subresourceRange = {refs[i].aspectMask, 0, 1, 0, 1};
        NEED(p_vkCreateImageView(device, &view_info, nullptr, &views[i]) == VK_SUCCESS);
        attachments[i] = {VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2, nullptr, 0,
            image_info.format, image_info.samples, i < 2 ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            i == 2 ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            i == 1 && stencil ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            i == 2 && stencil ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE,
            VK_IMAGE_LAYOUT_UNDEFINED, i == 2 ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL : refs[i].layout};
    }

    const VkSubpassDescriptionDepthStencilResolve resolve{
        VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE, nullptr,
        VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, stencil ? VK_RESOLVE_MODE_SAMPLE_ZERO_BIT : VK_RESOLVE_MODE_NONE, &refs[2]};
    VkSubpassDescription2 subpass{VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2, &resolve};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = refs;
    subpass.pDepthStencilAttachment = &refs[1];
    // Depth/stencil resolves write in COLOR_ATTACHMENT_OUTPUT with
    // COLOR_ATTACHMENT_WRITE, so the copy of the resolve target needs that scope too.
    const VkSubpassDependency2 dependency{VK_STRUCTURE_TYPE_SUBPASS_DEPENDENCY_2, nullptr,
        0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_ACCESS_TRANSFER_READ_BIT, 0, 0};
    VkRenderPassCreateInfo2 pass_info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2};
    pass_info.attachmentCount = 3;
    pass_info.pAttachments = attachments;
    pass_info.subpassCount = 1;
    pass_info.pSubpasses = &subpass;
    pass_info.dependencyCount = 1;
    pass_info.pDependencies = &dependency;
    PFN_vkCreateRenderPass2KHR create2;
    PFN_vkCmdBeginRenderPass2KHR begin2;
    PFN_vkCmdEndRenderPass2KHR end2;
    load_one(create2, "vkCreateRenderPass2KHR");
    load_one(begin2, "vkCmdBeginRenderPass2KHR");
    load_one(end2, "vkCmdEndRenderPass2KHR");
    const auto original_pass = pass;
    VkFramebuffer resolved_framebuffer{};
    if (!dynamic) {
        NEED(create2(device, &pass_info, nullptr, &pass) == VK_SUCCESS);
        const VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
            nullptr, 0, pass, 3, views, extent, extent, 1};
        NEED(p_vkCreateFramebuffer(device, &framebuffer_info, nullptr, &resolved_framebuffer) == VK_SUCCESS);
    }
    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp = VK_COMPARE_OP_LESS;
    depth.stencilTestEnable = stencil;
    depth.front = depth.back = {VK_STENCIL_OP_KEEP, VK_STENCIL_OP_REPLACE, VK_STENCIL_OP_KEEP,
        VK_COMPARE_OP_ALWAYS, 0xff, 0xff, 0x95};
    pipeline_state state{};
    state.depth_stencil = &depth;
    state.samples = VK_SAMPLE_COUNT_4_BIT;
    VkPipeline pipeline{};
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    const VkFormat rgba = VK_FORMAT_R8G8B8A8_UNORM;
    const VkPipelineRenderingCreateInfo signature{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        nullptr, 0, 1, &rgba, depth_format, stencil ? depth_format : VK_FORMAT_UNDEFINED};
    NEED(make_pipeline(state, pipeline, dynamic ? &signature : nullptr) == VK_SUCCESS);
#else
    NEED(make_pipeline(state, pipeline) == VK_SUCCESS);
#endif
    const VkCommandBufferBeginInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(command, &commands) == VK_SUCCESS);
    VkClearValue clears[2]{};
    clears[1].depthStencil = {1, 0x3c};
    const VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, nullptr,
        pass, resolved_framebuffer, full_scissor, 2, clears};
    const VkSubpassBeginInfo start{VK_STRUCTURE_TYPE_SUBPASS_BEGIN_INFO, nullptr, VK_SUBPASS_CONTENTS_INLINE};
    const VkSubpassEndInfo end{VK_STRUCTURE_TYPE_SUBPASS_END_INFO};
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    PFN_vkCmdBeginRenderingKHR begin_rendering{};
    PFN_vkCmdEndRenderingKHR end_rendering{};
    VkImageMemoryBarrier barriers[3]{};
    if (dynamic) {
        load_one(begin_rendering, "vkCmdBeginRenderingKHR");
        load_one(end_rendering, "vkCmdEndRenderingKHR");
        for (unsigned i = 0; i < 3; ++i) {
            barriers[i] = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0,
                i ? VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, refs[i].layout, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                targets[i], {refs[i].aspectMask, 0, 1, 0, 1}};
        }
        // The resolve target is written by the resolve (COLOR_ATTACHMENT_WRITE).
        barriers[2].dstAccessMask |= VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 3, barriers);
        const VkRenderingAttachmentInfo color_scope{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            nullptr, views[0], refs[0].layout, VK_RESOLVE_MODE_NONE, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED,
            VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, clears[0]};
        const VkRenderingAttachmentInfo depth_scope{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
            nullptr, views[1], refs[1].layout, VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, views[2], refs[2].layout,
            VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_DONT_CARE, clears[1]};
        const VkRenderingInfo scope{VK_STRUCTURE_TYPE_RENDERING_INFO, nullptr, 0,
            full_scissor, 1, 0, 1, &color_scope, &depth_scope, stencil ? &depth_scope : nullptr};
        begin_rendering(command, &scope);
    } else
#endif
        begin2(command, &begin, &start);
    bind(pipeline);
    vertices_at(at_pair);
    draw(3);
#ifdef OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING
    if (dynamic) {
        end_rendering(command);
        auto barrier = barriers[2];
        barrier.srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT |
            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        barrier.oldLayout = refs[2].layout;
        barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
            VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &barrier);
    } else
#endif
        end2(command, &end);
    VkBufferImageCopy copies[2]{};
    auto &copy = copies[0];
    copy.imageSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    copy.imageExtent = {extent, extent, 1};
    VkDeviceMemory resolve_memory{};
    constexpr VkDeviceSize stencil_offset = extent * extent * sizeof(uint32_t);
    VkBuffer resolve_buffer = readback;
    if (stencil) {
        resolve_buffer = make_buffer(stencil_offset + extent * extent, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
            resolve_memory);
        copies[1] = copy;
        copies[1].bufferOffset = stencil_offset;
        copies[1].imageSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT;
    }
    p_vkCmdCopyImageToBuffer(command, targets[2], VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, resolve_buffer,
        stencil ? 2 : 1, copies);
    const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host, 0, nullptr, 0, nullptr);
    NEED(p_vkEndCommandBuffer(command) == VK_SUCCESS);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &command;
    NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    constexpr uint32_t covered_pixel = 16 * extent + 9;
    constexpr uint32_t clear_pixel = 16 * extent + 41;
    if (stencil) {
        void *mapped;
        NEED(p_vkMapMemory(device, resolve_memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS);
        const auto *z = static_cast<const uint32_t *>(mapped);
        const auto *s = static_cast<const uint8_t *>(mapped) + stencil_offset;
        CHECK(z[covered_pixel] == 0x800000 || z[covered_pixel] == 0x7fffff);
        CHECK(z[clear_pixel] == 0xffffff);
        CHECK(s[covered_pixel] == 0x95);
        CHECK(s[clear_pixel] == 0x3c);
        std::printf("D24S8 Vulkan SAMPLE_ZERO drawn=%06x/%02x clear=%06x/%02x\n",
            z[covered_pixel], s[covered_pixel], z[clear_pixel], s[clear_pixel]);
        p_vkUnmapMemory(device, resolve_memory);
        p_vkDestroyBuffer(device, resolve_buffer, nullptr);
        p_vkFreeMemory(device, resolve_memory, nullptr);
    } else {
        uint16_t covered{}, untouched{};
        std::memcpy(&covered, pixels + covered_pixel * 2, sizeof(covered));
        std::memcpy(&untouched, pixels + clear_pixel * 2, sizeof(untouched));
        CHECK(covered == 32768 || covered == 32767);
        CHECK(untouched == 65535);
        std::printf("D16 Vulkan SAMPLE_ZERO drawn=%u clear=%u\n", covered, untouched);
    }
    p_vkDestroyPipeline(device, pipeline, nullptr);
    if (!dynamic) {
        p_vkDestroyFramebuffer(device, resolved_framebuffer, nullptr);
        p_vkDestroyRenderPass(device, pass, nullptr);
        pass = original_pass;
    }
    for (unsigned i = 0; i < 3; ++i) {
        p_vkDestroyImageView(device, views[i], nullptr);
        p_vkDestroyImage(device, targets[i], nullptr);
        p_vkFreeMemory(device, memory[i], nullptr);
    }
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
    p_vkDestroyInstance(instance, nullptr);
    return raster_finish(failures ? 1 : 0);
}
#endif

#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && !defined(OSVGPU_WDDM_FIXTURE)
static int test_live_dynamic_rendering(const char *loader)
{
    current_case = "dynamic-suspend-secondary-resume";
    create_instance(loader, nullptr);
    NEED(make_device(false, -1, true, true, true, false, true) == VK_SUCCESS);
    load_device_functions();
    PFN_vkCmdBeginRenderingKHR begin_rendering;
    PFN_vkCmdEndRenderingKHR end_rendering;
    load_one(begin_rendering, "vkCmdBeginRenderingKHR");
    load_one(end_rendering, "vkCmdEndRenderingKHR");
    create_resources();
    const VkFormat rgba = VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo signature{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    signature.colorAttachmentCount = 1;
    signature.pColorAttachmentFormats = &rgba;
    VkPipeline pipeline{};
    const pipeline_state state{};
    NEED(make_pipeline(state, pipeline, &signature) == VK_SUCCESS);
    const VkCommandBufferAllocateInfo primary_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer resumed{};
    NEED(p_vkAllocateCommandBuffers(device, &primary_info, &resumed) == VK_SUCCESS);
    const auto first = command;

    VkCommandBufferInheritanceRenderingInfo inherited{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_RENDERING_INFO};
    inherited.flags = VK_RENDERING_RESUMING_BIT;
    inherited.colorAttachmentCount = 1;
    inherited.pColorAttachmentFormats = &rgba;
    inherited.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO, &inherited};
    VkCommandBufferBeginInfo secondary_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        nullptr, VK_COMMAND_BUFFER_USAGE_RENDER_PASS_CONTINUE_BIT, &inheritance};
    NEED(p_vkBeginCommandBuffer(secondary, &secondary_info) == VK_SUCCESS);
    command = secondary;
    bind(pipeline);
    vertices_at(at_pair);
    draw(3, 3);
    NEED(p_vkEndCommandBuffer(secondary) == VK_SUCCESS);

    command = first;
    VkCommandBufferBeginInfo command_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    NEED(p_vkBeginCommandBuffer(first, &command_info) == VK_SUCCESS);
    VkImageMemoryBarrier attachment_barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    attachment_barrier.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    attachment_barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    attachment_barrier.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment_barrier.srcQueueFamilyIndex = attachment_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    attachment_barrier.image = image;
    attachment_barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    p_vkCmdPipelineBarrier(first, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &attachment_barrier);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = view;
    color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color.float32[0] = color.clearValue.color.float32[2] =
        color.clearValue.color.float32[3] = 1;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = full_scissor;
    info.layerCount = info.colorAttachmentCount = 1;
    info.pColorAttachments = &color;
    info.flags = VK_RENDERING_SUSPENDING_BIT;
    begin_rendering(first, &info);
    bind(pipeline);
    vertices_at(at_pair);
    draw(3);
    end_rendering(first);
    NEED(p_vkEndCommandBuffer(first) == VK_SUCCESS);

    NEED(p_vkBeginCommandBuffer(resumed, &command_info) == VK_SUCCESS);
    info.flags = VK_RENDERING_RESUMING_BIT | VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT;
    begin_rendering(resumed, &info);
    p_vkCmdExecuteCommands(resumed, 1, &secondary);
    end_rendering(resumed);
    attachment_barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    attachment_barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    attachment_barrier.oldLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    attachment_barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    p_vkCmdPipelineBarrier(resumed, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &attachment_barrier);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent, extent, 1};
    p_vkCmdCopyImageToBuffer(resumed, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, readback, 1, &copy);
    const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    p_vkCmdPipelineBarrier(resumed, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host, 0, nullptr, 0, nullptr);
    NEED(p_vkEndCommandBuffer(resumed) == VK_SUCCESS);
    const VkCommandBuffer commands[] = {first, resumed};
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 2;
    submit.pCommandBuffers = commands;
    NEED(p_vkQueueSubmit(queue, 1, &submit, fence) == VK_SUCCESS);
    NEED(p_vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX) == VK_SUCCESS);
    check_pixels(samples, std::size(samples), {"a", "b", "L"}, state.viewport, false);
    p_vkDestroyPipeline(device, pipeline, nullptr);
    destroy_resources();
    p_vkDestroyDevice(device, nullptr);
    p_vkDestroyInstance(instance, nullptr);
    std::printf("dynamic rendering checks=%d failures=%d\n", checks, failures);
    return raster_finish(failures ? 1 : 0);
}
#endif

int main(int argc, char **argv)
{
#ifndef OSVGPU_WDDM_FIXTURE
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse(argc, argv, {2, {}, false, false, true}, args))
        return vulkan_probe::finish("arguments", 2);
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_DEPTH_STENCIL_RESOLVE) && !defined(OSVGPU_WDDM_FIXTURE)
    if (argc == 3 && !std::strcmp(argv[1], "depth-stencil-resolve"))
        return test_public_depth_resolve(argv[2], false);
    if (argc == 3 && !std::strcmp(argv[1], "stencil-resolve"))
        return test_public_depth_resolve(argv[2], true);
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && defined(OSVGPU_INTERNAL_VULKAN_DYNAMIC_RENDERING) && !defined(OSVGPU_WDDM_FIXTURE)
    if (argc == 3 && !std::strcmp(argv[1], "dynamic-stencil-resolve"))
        return test_public_depth_resolve(argv[2], true, true);
    if (argc == 3 && !std::strcmp(argv[1], "dynamic-rendering"))
        return test_live_dynamic_rendering(argv[2]);
#endif
#if defined(OSVGPU_INTERNAL_VULKAN_MULTIVIEW) && !defined(OSVGPU_OUTPUT_STATE_TEST)
    if (argc == (fixture_build ? 2 : 3) && !std::strcmp(argv[1], "ordinary-layers")) {
        create_instance(fixture_build ? nullptr : argv[2], nullptr);
        NEED(make_device(false, -1) == VK_SUCCESS);
        load_device_functions();
        check_ordinary_layers();
        p_vkDestroyDevice(device, nullptr);
        p_vkDestroyInstance(instance, nullptr);
        std::printf("ordinary-layers checks=%d failures=%d\n", checks, failures);
        return raster_finish(failures ? 1 : 0);
    }
#endif
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_INTERNAL_VULKAN_MULTIVIEW
#ifdef OSVGPU_WDDM_FIXTURE
    if (argc == 2 && !std::strcmp(argv[1], "layered-storage")) {
        fake::occlusion_bit = true;
        create_instance(nullptr, nullptr);
#else
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
    renderpass2_trial = argc == 3 && !std::strcmp(argv[1], "renderpass2");
#endif
    if (argc == 3 && (!std::strcmp(argv[1], "layered-storage") ||
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
        renderpass2_trial ||
#endif
        !std::strcmp(argv[1], "view-local") ||
        !std::strcmp(argv[1], "maintenance2") ||
        (!std::strcmp(argv[1], "layered-depth") || !std::strcmp(argv[1], "maintenance2-depth")))) {
        create_instance(argv[2], nullptr);
#endif
        current_case = "layered-storage";
#ifdef OSVGPU_WDDM_FIXTURE
        NEED(make_device(false, -1) == VK_SUCCESS);
#else
        bool use_renderpass2 = false;
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
        use_renderpass2 = renderpass2_trial;
#endif
        NEED(make_device(false, -1, true, !std::strcmp(argv[1], "maintenance2") ||
            !std::strcmp(argv[1], "maintenance2-depth"),
            use_renderpass2) == VK_SUCCESS);
#endif
        load_device_functions();
        bool view_local = !std::strcmp(argv[1], "view-local");
#ifdef OSVGPU_INTERNAL_VULKAN_RENDERPASS2
        view_local |= renderpass2_trial;
#endif
        check_layered_storage(view_local, !std::strcmp(argv[1], "maintenance2"),
            !std::strcmp(argv[1], "layered-depth") || !std::strcmp(argv[1], "maintenance2-depth"),
            !std::strcmp(argv[1], "maintenance2-depth"));
        p_vkDestroyDevice(device, nullptr);
        p_vkDestroyInstance(instance, nullptr);
        std::printf("layered-storage checks=%d failures=%d\n", checks, failures);
        return raster_finish(failures ? 1 : 0);
    }
#endif
#ifdef OSVGPU_WDDM_FIXTURE
    const bool absent = argc == 2 && !std::strcmp(argv[1], "no-raster-bit");
    push_cases = argc == 2 && !std::strcmp(argv[1], "push-constants");
    const bool occlusion = argc == 2 && !std::strcmp(argv[1], "occlusion");
    const bool d24s8_refusal = argc == 2 && !std::strcmp(argv[1], "d24s8-refusal");
    if (argc > (absent || push_cases || occlusion || d24s8_refusal ? 2 : 1)) return 2;
    fake::occlusion_bit = occlusion;
    fake::d24s8_bit = d24s8_refusal;
    fake::raster_bit = !absent;
    create_instance(nullptr, nullptr);
    // maxPushConstantsSize is 128 exactly where a push constant draw can run:
    // with the graphics uniform packet.
    for (const bool uniform : {false, true}) {
        fake::uniform_bit = uniform;
        VkPhysicalDeviceProperties reported;
        p_vkGetPhysicalDeviceProperties(physical, &reported);
        CHECK(reported.limits.maxPushConstantsSize == (uniform ? 128u : 0u));
        std::printf("fixture graphics uniform=%d maxPushConstantsSize=%u\n", int(uniform),
            reported.limits.maxPushConstantsSize);
    }
#else
    const bool d24s8_msaa = argc > 1 && !std::strcmp(argv[1], "d24s8-msaa");
    const bool d24s8 = d24s8_msaa || (argc > 1 && !std::strcmp(argv[1], "d24s8"));
    push_cases = argc > 1 && !std::strcmp(argv[1], "raster-push");
    if (argc < 3 || argc > 4 || (!d24s8 && !push_cases && std::strcmp(argv[1], "raster") &&
            std::strcmp(argv[1], "absent"))) {
        std::fprintf(stderr, "usage: %s raster|raster-push|absent <vulkan-1.dll> [<icd.dll>]\n", argv[0]);
        return vulkan_probe::finish("arguments", 2);
    }
    const bool absent = !std::strcmp(argv[1], "absent");
    create_instance(argv[2], argc == 4 ? argv[3] : nullptr);
    VkPhysicalDeviceProperties properties;
    p_vkGetPhysicalDeviceProperties(physical, &properties);
    std::printf("device '%s' vendor=0x%04x device=0x%04x api=%u.%u driver=%u\n",
        properties.deviceName, properties.vendorID, properties.deviceID,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion), properties.driverVersion);
    NEED(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    if (d24s8) {
        d24s8_native(d24s8_msaa);
        p_vkDestroyInstance(instance, nullptr);
        std::printf("summary checks=%d failures=%d mode=d24s8\n", checks, failures);
        return raster_finish(failures ? 1 : 0);
    }
#endif
#ifdef OSVGPU_WDDM_FIXTURE
    if (d24s8_refusal) {
        d24s8_refusal_fixture();
        p_vkDestroyInstance(instance, nullptr);
        std::printf("summary checks=%d failures=%d cases=%d mode=d24s8-refusal\n", checks, failures,
            cases_run);
        return raster_finish(failures ? 1 : 0);
    }
    if (occlusion) {
        occlusion_fixture();
        p_vkDestroyInstance(instance, nullptr);
        std::printf("summary checks=%d failures=%d mode=occlusion\n", checks, failures);
        return raster_finish(failures ? 1 : 0);
    }
#endif
    if (absent) absent_suite();
    else capable_suite();
#ifdef OSVGPU_WDDM_FIXTURE
    if (!absent) dependency_cases(nullptr, nullptr);
#else
    if (!absent) dependency_cases(argv[2], argc == 4 ? argv[3] : nullptr);
#endif
    p_vkDestroyInstance(instance, nullptr);
    std::printf("summary checks=%d failures=%d cases=%d mode=%s\n", checks, failures,
        cases_run, absent ? "absent" : "raster");
    return raster_finish(failures ? 1 : 0);
}
#endif
