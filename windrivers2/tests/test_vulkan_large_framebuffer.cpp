// SPDX-License-Identifier: MIT
// The framebuffer and viewport dimension limits at the Vulkan 1.0 required
// values: a whole 4096x4096 R8G8B8A8_UNORM linear colour target, and viewports
// up to maxViewportDimensions anywhere in viewportBoundsRange.
//
// Native (through the Vulkan loader and the installed ICD):
//   test_vulkan_large_framebuffer.exe <vulkan-1.dll> [--only=<group>] [--icd=<icd.dll>]
// Every one of the 16777216 pixels of every image is compared with the expected
// one. All native use is valid.
//
// Replay (OSVGPU_WDDM_FIXTURE): the ICD is linked in, and every submission goes
// through the miniport's encoder. No pixels are drawn, so the replay checks that
// each submission is accepted and that the viewport transform in its packet is
// the one asked for. It also covers what is not valid use (viewports and images
// past the limits) and a miniport without the large render bit.
//
// vertex.spv and uniform.spv (tests/spirv/) must be in the working directory.
//
// Groups:
//   limits           the four limits, their consistency, and the format query
//   corners          viewports in the four corners of the 4096x4096 framebuffer,
//                    256x256 and then 1x1, each drawing a covering triangle
//   full             a 4096x4096 viewport: a covering triangle, then a triangle
//                    over half of the target
//   bounds           viewports that reach outside the framebuffer, up to both
//                    ends of viewportBoundsRange, and edges between pixel centres
//   negative-height  the same with VK_KHR_maintenance1 negative heights
//   render-area      a load-op clear of a 96x96 render area in the far corner
#ifndef OSVGPU_WDDM_FIXTURE
#define VK_NO_PROTOTYPES
#endif
#define WIN32_NO_STATUS
#ifndef OSVGPU_WDDM_FIXTURE
#include "vulkan_native_probe.hpp"
#endif

#include <windows.h>
#undef WIN32_NO_STATUS
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#ifdef OSVGPU_WDDM_FIXTURE
#include <dxgi1_2.h>
#include <winternl.h>
#include <ntstatus.h>
extern "C" { // The encoder is C; the header declares it without linkage.
#include "osvgpu/spirv_graphics.h"
}
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#endif

static unsigned checks, failures;

[[noreturn]] static void probe_fatal()
{
#ifdef OSVGPU_WDDM_FIXTURE
    std::exit(1);
#else
    vulkan_probe::stop("vulkan checks", 1);
#endif
}

#define NEED(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::printf("RESULT FAIL\n"); \
        probe_fatal(); \
    } \
} while (0)
#define OK(call) NEED((call) == VK_SUCCESS)
#define EXPECT(expression) do { \
    ++checks; \
    if (!(expression)) { \
        ++failures; \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
    } \
} while (0)

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkEnumerateDeviceExtensionProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceImageFormatProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)
#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkAllocateMemory) X(vkFreeMemory) \
    X(vkMapMemory) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) X(vkGetImageMemoryRequirements) \
    X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateRenderPass) \
    X(vkDestroyRenderPass) X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) \
    X(vkDestroyPipelineLayout) X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) \
    X(vkDestroyDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkFreeCommandBuffers) X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkResetFences) X(vkWaitForFences) X(vkQueueSubmit) \
    X(vkCmdPipelineBarrier) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) \
    X(vkCmdBindPipeline) X(vkCmdBindVertexBuffers) X(vkCmdBindDescriptorSets) \
    X(vkCmdSetViewport) X(vkCmdDraw) X(vkCmdCopyImageToBuffer)

static PFN_vkGetInstanceProcAddr get_instance_proc;
#ifndef OSVGPU_WDDM_FIXTURE
static PFN_vkGetInstanceProcAddr direct_icd; // --icd
#endif
#define DECLARE(name) static PFN_##name p_##name;
static PFN_vkCreateInstance p_vkCreateInstance;
#ifndef OSVGPU_WDDM_FIXTURE
static PFN_vkEnumerateInstanceExtensionProperties p_vkEnumerateInstanceExtensionProperties;
#endif
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
#undef DECLARE

static constexpr uint32_t EXTENT = 4096;
// The readback is four copies of EXTENT x STRIPE pixels: 16 MiB each.
static constexpr uint32_t STRIPE = 1024, STRIPES = EXTENT / STRIPE;
static constexpr VkDeviceSize STRIPE_BYTES = VkDeviceSize(EXTENT) * STRIPE * 4;
static constexpr uint64_t FENCE_NS = 120000000000ull;
static constexpr VkImageUsageFlags USAGE =
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;

static const uint8_t CLEARED[4] = {10, 20, 30, 40};
static const uint8_t AREA[4] = {90, 100, 110, 120};
static const uint8_t COLORS[8][4] = {
    {255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}, {255, 255, 0, 255},
    {255, 0, 255, 255}, {0, 255, 255, 255}, {200, 150, 100, 50}, {1, 2, 3, 4}};
static constexpr VkDeviceSize COLOR_STRIDE = 256;

// Vertex ranges in one buffer.
static constexpr uint32_t COVER = 0, HALF = 3, RECTANGLE = 6;

// ------------------------------------------------------------------ replay --
#ifdef OSVGPU_WDDM_FIXTURE
namespace fake {
static bool large_bit = true; // features3 bit 23, with the large backing bit.
struct allocation { bool live; osvgpu_umd_resource_desc desc; void *backing; };
static allocation allocations[4096];
alignas(16) static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST refs[16];
struct submission {
    int status;
    uint32_t scale[3], offset[3], vertices, width, height;
    std::vector<uint32_t> push;
};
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
static std::vector<submission> submissions;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{ const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 0x11; return STATUS_SUCCESS; }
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
        OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM |
        OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE;
    info->features3 = OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING |
        (large_bit ? OSVGPU_UMD_FEATURE3_LARGE_RENDER_TARGET : 0u);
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
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    for (UINT i = 1; i < 4096; ++i) {
        if (allocations[i].live) continue;
        allocations[i] = {true, *desc, const_cast<void *>(info.pSystemMem)};
        info.hAllocation = i;
        desc->gpu_virtual_address = 0x100000000ull + (uint64_t{i} << 28);
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MEMORY;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{ allocations[args->phAllocationList[0]].live = false; return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_kernel_device(const D3DKMT_DESTROYDEVICE *)
{ return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }
// Byte copies succeed without moving anything; everything else must encode.
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    osvgpu_wddm_spirv_raster_draw wire{};
    uint32_t header[4]{};
    if (args->CommandLength >= sizeof(header))
        std::memcpy(header, command_buffer, sizeof(header));
    if (header[3] != OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        if (args->CommandLength > sizeof(wire) || args->AllocationCount > 16)
            return STATUS_INVALID_PARAMETER;
        std::memcpy(&wire, command_buffer, args->CommandLength);
        osvgpu_draw_allocation views[16]{};
        uint64_t write_mask = 0;
        for (UINT i = 0; i < args->AllocationCount; ++i) {
            const auto &a = allocations[refs[i].hAllocation];
            if (!a.live) return STATUS_INVALID_HANDLE;
            views[i] = {0x100000000ull + (uint64_t{refs[i].hAllocation} << 28),
                a.desc.allocation_bytes, a.desc.flags, a.desc.width, a.desc.height,
                a.desc.pitch, a.desc.format};
            if (refs[i].WriteOperation) write_mask |= 1ull << i;
        }
        static uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS];
        size_t words = 0;
        const auto &draw = wire.draw.work.pass.draw;
        submission s{};
        s.status = osvgpu_encode_c997_spirv_submission(&draw, args->CommandLength, views,
            args->AllocationCount, write_mask, push, ARRAYSIZE(push), &words);
        std::memcpy(s.scale, draw.state.scale, sizeof(s.scale));
        std::memcpy(s.offset, draw.state.offset, sizeof(s.offset));
        s.vertices = draw.state.vertex_count;
        s.width = views[0].width;
        s.height = views[0].height;
        if (s.status == OSVGPU_OK) s.push.assign(push, push + words);
        submissions.push_back(s);
        if (s.status != OSVGPU_OK) return STATUS_INVALID_PARAMETER;
    }
    args->pNewCommandBuffer = command_buffer;
    args->pNewAllocationList = refs;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{ return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    args->pData = allocations[args->hAllocation].backing;
    return allocations[args->hAllocation].live ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_SUCCESS; }
} // namespace fake

extern const osvgpu_wddm_calls fixture_wddm_calls{
    fake::open_adapter, fake::query_adapter, fake::create_device, fake::create_context,
    fake::create_allocation, fake::destroy_allocation, fake::destroy_context,
    fake::destroy_kernel_device, fake::close_adapter, fake::render, fake::signal,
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
#endif

// ------------------------------------------------------------------- setup --
template <class T> static void load(T &out, PFN_vkVoidFunction in)
{
    std::memcpy(&out, &in, sizeof(out));
}

struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t *data = nullptr;
};

struct Env {
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice physical = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkDescriptorPool descriptors = VK_NULL_HANDLE;
    VkDescriptorSet sets[8] = {};
    Buffer vertices, colors, readback[STRIPES];
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    // "load" keeps the contents outside its render area.
    VkRenderPass clear_pass = VK_NULL_HANDLE, load_pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE; // dynamic viewport
};

static VkDeviceMemory allocate(Env &env, const VkMemoryRequirements &requirements)
{
    VkPhysicalDeviceMemoryProperties memory{};
    p_vkGetPhysicalDeviceMemoryProperties(env.physical, &memory);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    while (info.memoryTypeIndex < memory.memoryTypeCount &&
        (!(requirements.memoryTypeBits & (1u << info.memoryTypeIndex)) ||
         (memory.memoryTypes[info.memoryTypeIndex].propertyFlags & wanted) != wanted))
        ++info.memoryTypeIndex;
    NEED(info.memoryTypeIndex < memory.memoryTypeCount);
    NEED(requirements.size <=
        memory.memoryHeaps[memory.memoryTypes[info.memoryTypeIndex].heapIndex].size);
    info.allocationSize = requirements.size;
    VkDeviceMemory out = VK_NULL_HANDLE;
    OK(p_vkAllocateMemory(env.device, &info, nullptr, &out));
    return out;
}

static Buffer create_buffer(Env &env, VkBufferUsageFlags usage, VkDeviceSize bytes)
{
    Buffer out;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = bytes;
    info.usage = usage;
    OK(p_vkCreateBuffer(env.device, &info, nullptr, &out.buffer));
    VkMemoryRequirements requirements{};
    p_vkGetBufferMemoryRequirements(env.device, out.buffer, &requirements);
    out.memory = allocate(env, requirements);
    OK(p_vkBindBufferMemory(env.device, out.buffer, out.memory, 0));
    void *mapped = nullptr;
    OK(p_vkMapMemory(env.device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.data = static_cast<uint8_t *>(mapped);
    return out;
}

static void destroy_buffer(Env &env, Buffer &buffer)
{
    p_vkDestroyBuffer(env.device, buffer.buffer, nullptr);
    p_vkFreeMemory(env.device, buffer.memory, nullptr);
    buffer = {};
}

static VkShaderModule load_shader(Env &env, const char *name)
{
    static uint32_t words[4096];
    FILE *file = std::fopen(name, "rb");
    NEED(file);
    const size_t bytes = std::fread(words, 1, sizeof(words), file);
    std::fclose(file);
    NEED(bytes && !(bytes % 4) && bytes < sizeof(words));
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = bytes;
    info.pCode = words;
    VkShaderModule out = VK_NULL_HANDLE;
    OK(p_vkCreateShaderModule(env.device, &info, nullptr, &out));
    return out;
}

static VkPhysicalDeviceLimits reported(Env &env)
{
    VkPhysicalDeviceProperties properties{};
    p_vkGetPhysicalDeviceProperties(env.physical, &properties);
    return properties.limits;
}

// Every limit and format feature the target, pipeline, descriptors and
// viewports of the rendering groups rely on.
static void need_limits(Env &env)
{
    const VkPhysicalDeviceLimits limits = reported(env);
    NEED(limits.maxVertexInputAttributes >= 1 && limits.maxVertexInputBindings >= 1 &&
        limits.maxVertexInputBindingStride >= 16 && limits.maxVertexOutputComponents >= 8);
    NEED(limits.maxViewports >= 1 && EXTENT <= limits.maxViewportDimensions[0] &&
        EXTENT <= limits.maxViewportDimensions[1] && limits.viewportBoundsRange[0] <= -8192.0f &&
        limits.viewportBoundsRange[1] >= 8191.0f);
    NEED(limits.maxColorAttachments >= 1 && limits.maxFragmentOutputAttachments >= 1);
    NEED(limits.maxBoundDescriptorSets >= 1 && limits.maxPerStageDescriptorUniformBuffers >= 1 &&
        limits.maxDescriptorSetUniformBuffers >= 1 && limits.maxPerStageResources >= 2 &&
        limits.maxUniformBufferRange >= 16 &&
        COLOR_STRIDE % limits.minUniformBufferOffsetAlignment == 0);
    NEED(EXTENT <= limits.maxImageDimension2D && EXTENT <= limits.maxFramebufferWidth &&
        EXTENT <= limits.maxFramebufferHeight && limits.maxFramebufferLayers >= 1 &&
        (limits.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT) &&
        limits.maxMemoryAllocationCount >= 16);
    VkFormatProperties position{}, color{};
    p_vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R32G32B32A32_SFLOAT, &position);
    NEED(position.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT);
    p_vkGetPhysicalDeviceFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM, &color);
    NEED(color.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT);
    VkImageFormatProperties image{};
    OK(p_vkGetPhysicalDeviceImageFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, USAGE, 0, &image));
    NEED(EXTENT <= image.maxExtent.width && EXTENT <= image.maxExtent.height &&
        (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT) && image.maxMipLevels >= 1 &&
        image.maxArrayLayers >= 1 &&
        image.maxResourceSize >= VkDeviceSize(EXTENT) * EXTENT * 4);
}

static bool device_extension(Env &env, const char *name)
{
    uint32_t count = 0;
    OK(p_vkEnumerateDeviceExtensionProperties(env.physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> list(count);
    OK(p_vkEnumerateDeviceExtensionProperties(env.physical, nullptr, &count, list.data()));
    return std::any_of(list.begin(), list.end(),
        [&](const auto &item) { return !std::strcmp(item.extensionName, name); });
}

static VkDevice create_vulkan_device(Env &env, bool maintenance1)
{
    const float priority = 1;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = env.family;
    queue.queueCount = 1;
    queue.pQueuePriorities = &priority;
    const char *extension = VK_KHR_MAINTENANCE1_EXTENSION_NAME;
    if (maintenance1) NEED(device_extension(env, extension));
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = maintenance1;
    info.ppEnabledExtensionNames = &extension;
    VkDevice out = VK_NULL_HANDLE;
    OK(p_vkCreateDevice(env.physical, &info, nullptr, &out));
#define LOAD(name) load(p_##name, p_vkGetDeviceProcAddr(out, #name)); NEED(p_##name);
    DEVICE_FUNCTIONS(LOAD)
#undef LOAD
    return out;
}

static VkImageCreateInfo target_info(uint32_t width, uint32_t height)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_R8G8B8A8_UNORM;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_LINEAR;
    info.usage = USAGE;
    return info;
}

static VkRenderPass create_pass(Env &env, VkImageLayout initial)
{
    VkAttachmentDescription attachment{};
    attachment.format = VK_FORMAT_R8G8B8A8_UNORM;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = initial;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference reference{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &reference;
    VkSubpassDependency dependencies[2]{};
    dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[0].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
    dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass out = VK_NULL_HANDLE;
    OK(p_vkCreateRenderPass(env.device, &info, nullptr, &out));
    return out;
}

// The pipeline's viewport is dynamic unless "fixed" gives one. Its scissor
// covers the whole framebuffer.
static VkResult create_pipeline(Env &env, const VkViewport *fixed, VkPipeline *out)
{
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (auto &stage : stages)
        stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = env.vertex;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = env.fragment;
    stages[1].pName = "shade";
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = input.vertexAttributeDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    const VkRect2D scissor{{0, 0}, {EXTENT, EXTENT}};
    VkPipelineViewportStateCreateInfo views{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    views.viewportCount = views.scissorCount = 1;
    views.pViewports = fixed;
    views.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo raster{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    const VkDynamicState dynamic_viewport = VK_DYNAMIC_STATE_VIEWPORT;
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 1;
    dynamic.pDynamicStates = &dynamic_viewport;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &views;
    info.pRasterizationState = &raster;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.pDynamicState = fixed ? nullptr : &dynamic;
    info.layout = env.layout;
    info.renderPass = env.clear_pass;
    info.basePipelineIndex = -1;
    return p_vkCreateGraphicsPipelines(env.device, VK_NULL_HANDLE, 1, &info, nullptr, out);
}

static void create_device(Env &env, bool maintenance1)
{
    need_limits(env);
    env.device = create_vulkan_device(env, maintenance1);
    p_vkGetDeviceQueue(env.device, env.family, 0, &env.queue);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.queueFamilyIndex = env.family;
    OK(p_vkCreateCommandPool(env.device, &pool, nullptr, &env.pool));
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    OK(p_vkCreateFence(env.device, &fence, nullptr, &env.fence));
    env.vertex = load_shader(env, "vertex.spv");
    env.fragment = load_shader(env, "uniform.spv");
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_layout{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_layout.bindingCount = 1;
    set_layout.pBindings = &binding;
    OK(p_vkCreateDescriptorSetLayout(env.device, &set_layout, nullptr, &env.set_layout));
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout.setLayoutCount = 1;
    layout.pSetLayouts = &env.set_layout;
    OK(p_vkCreatePipelineLayout(env.device, &layout, nullptr, &env.layout));
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8};
    VkDescriptorPoolCreateInfo descriptors{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    descriptors.maxSets = 8;
    descriptors.poolSizeCount = 1;
    descriptors.pPoolSizes = &size;
    OK(p_vkCreateDescriptorPool(env.device, &descriptors, nullptr, &env.descriptors));

    env.colors = create_buffer(env, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, 4096);
    for (unsigned i = 0; i < 8; ++i) {
        const float value[4] = {COLORS[i][0] / 255.0f, COLORS[i][1] / 255.0f,
            COLORS[i][2] / 255.0f, COLORS[i][3] / 255.0f};
        std::memcpy(env.colors.data + i * COLOR_STRIDE, value, sizeof(value));
        VkDescriptorSetAllocateInfo allocate_info{
            VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        allocate_info.descriptorPool = env.descriptors;
        allocate_info.descriptorSetCount = 1;
        allocate_info.pSetLayouts = &env.set_layout;
        OK(p_vkAllocateDescriptorSets(env.device, &allocate_info, &env.sets[i]));
        const VkDescriptorBufferInfo info{env.colors.buffer, i * COLOR_STRIDE, 16};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = env.sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &info;
        p_vkUpdateDescriptorSets(env.device, 1, &write, 0, nullptr);
    }
    // A covering triangle; a triangle over (0,0), (4095.5,0), (0,4095.5) of a
    // 4096 viewport, whose long edge passes no pixel centre; and the rectangle
    // [0, 0.5]^2 in normalized device coordinates.
    const float edge = 4095.5f / 2048.0f - 1.0f;
    const float corners[12][4] = {
        {-1, -1, 0, 1}, {3, -1, 0, 1}, {-1, 3, 0, 1},
        {-1, -1, 0, 1}, {edge, -1, 0, 1}, {-1, edge, 0, 1},
        {0, 0, 0, 1}, {0.5f, 0, 0, 1}, {0, 0.5f, 0, 1},
        {0, 0.5f, 0, 1}, {0.5f, 0, 0, 1}, {0.5f, 0.5f, 0, 1}};
    env.vertices = create_buffer(env, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, 4096);
    std::memcpy(env.vertices.data, corners, sizeof(corners));

    const VkImageCreateInfo image = target_info(EXTENT, EXTENT);
    OK(p_vkCreateImage(env.device, &image, nullptr, &env.image));
    VkMemoryRequirements requirements{};
    p_vkGetImageMemoryRequirements(env.device, env.image, &requirements);
    EXPECT(requirements.size >= VkDeviceSize(EXTENT) * EXTENT * 4);
    std::printf("  target %ux%u: %llu bytes\n", EXTENT, EXTENT,
        static_cast<unsigned long long>(requirements.size));
    env.memory = allocate(env, requirements);
    OK(p_vkBindImageMemory(env.device, env.image, env.memory, 0));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = env.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = image.format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    OK(p_vkCreateImageView(env.device, &view, nullptr, &env.view));
    env.clear_pass = create_pass(env, VK_IMAGE_LAYOUT_UNDEFINED);
    env.load_pass = create_pass(env, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = env.clear_pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &env.view;
    framebuffer.width = framebuffer.height = EXTENT;
    framebuffer.layers = 1;
    OK(p_vkCreateFramebuffer(env.device, &framebuffer, nullptr, &env.framebuffer));
    OK(create_pipeline(env, nullptr, &env.pipeline));
    for (auto &buffer : env.readback)
        buffer = create_buffer(env, VK_BUFFER_USAGE_TRANSFER_DST_BIT, STRIPE_BYTES);
}

static void destroy_device(Env &env)
{
    for (auto &buffer : env.readback) destroy_buffer(env, buffer);
    p_vkDestroyPipeline(env.device, env.pipeline, nullptr);
    p_vkDestroyFramebuffer(env.device, env.framebuffer, nullptr);
    p_vkDestroyRenderPass(env.device, env.clear_pass, nullptr);
    p_vkDestroyRenderPass(env.device, env.load_pass, nullptr);
    p_vkDestroyImageView(env.device, env.view, nullptr);
    p_vkDestroyImage(env.device, env.image, nullptr);
    p_vkFreeMemory(env.device, env.memory, nullptr);
    destroy_buffer(env, env.vertices);
    destroy_buffer(env, env.colors);
    p_vkDestroyDescriptorPool(env.device, env.descriptors, nullptr);
    p_vkDestroyPipelineLayout(env.device, env.layout, nullptr);
    p_vkDestroyDescriptorSetLayout(env.device, env.set_layout, nullptr);
    p_vkDestroyShaderModule(env.device, env.vertex, nullptr);
    p_vkDestroyShaderModule(env.device, env.fragment, nullptr);
    p_vkDestroyFence(env.device, env.fence, nullptr);
    p_vkDestroyCommandPool(env.device, env.pool, nullptr);
    p_vkDestroyDevice(env.device, nullptr);
}

// ------------------------------------------------------------------- cases --
struct Rect { int x0, y0, x1, y1; };

struct Draw {
    VkViewport viewport;
    uint32_t first, count;
    unsigned color;
    VkPipeline pipeline; // null: the dynamic viewport pipeline
};

struct Case {
    const char *name;
    std::vector<Draw> draws;
    // The expected colour of a pixel, over the clear colour.
    std::function<const uint8_t *(int, int)> expected;
    VkRect2D area{{0, 0}, {EXTENT, EXTENT}};
    bool keep = false; // Keep the contents outside the render area.
};

static std::function<const uint8_t *(int, int)> rects(
    std::vector<std::pair<Rect, unsigned>> list)
{
    return [list](int x, int y) -> const uint8_t * {
        for (const auto &item : list)
            if (x >= item.first.x0 && x < item.first.x1 && y >= item.first.y0 &&
                y < item.first.y1)
                return COLORS[item.second];
        return CLEARED;
    };
}

static VkResult submit(Env &env, const Case &item)
{
    VkCommandBufferAllocateInfo allocate_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate_info.commandPool = env.pool;
    allocate_info.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    OK(p_vkAllocateCommandBuffers(env.device, &allocate_info, &command));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    OK(p_vkBeginCommandBuffer(command, &begin));
    const uint8_t *color = item.keep ? AREA : CLEARED;
    VkClearValue clear{};
    for (int c = 0; c < 4; ++c) clear.color.float32[c] = color[c] / 255.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = item.keep ? env.load_pass : env.clear_pass;
    pass.framebuffer = env.framebuffer;
    pass.renderArea = item.area;
    pass.clearValueCount = 1;
    pass.pClearValues = &clear;
    p_vkCmdBeginRenderPass(command, &pass, VK_SUBPASS_CONTENTS_INLINE);
    for (const Draw &draw : item.draws) {
        const VkPipeline pipeline = draw.pipeline ? draw.pipeline : env.pipeline;
        p_vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
        if (!draw.pipeline) p_vkCmdSetViewport(command, 0, 1, &draw.viewport);
        const VkDeviceSize offset = 0;
        p_vkCmdBindVertexBuffers(command, 0, 1, &env.vertices.buffer, &offset);
        p_vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, env.layout, 0, 1,
            &env.sets[draw.color], 0, nullptr);
        p_vkCmdDraw(command, draw.count, 1, draw.first, 0);
    }
    p_vkCmdEndRenderPass(command);
    for (uint32_t i = 0; i < STRIPES; ++i) {
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {0, int32_t(i * STRIPE), 0};
        region.imageExtent = {EXTENT, STRIPE, 1};
        p_vkCmdCopyImageToBuffer(command, env.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            env.readback[i].buffer, 1, &region);
    }
    const VkMemoryBarrier host{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
    p_vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &host, 0, nullptr, 0, nullptr);
    VkResult result = p_vkEndCommandBuffer(command);
    if (result == VK_SUCCESS) {
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &command;
        result = p_vkQueueSubmit(env.queue, 1, &info, env.fence);
        if (result == VK_SUCCESS)
            result = p_vkWaitForFences(env.device, 1, &env.fence, VK_TRUE, FENCE_NS);
        if (result == VK_SUCCESS) result = p_vkResetFences(env.device, 1, &env.fence);
    }
    if (result == VK_SUCCESS)
        p_vkFreeCommandBuffers(env.device, env.pool, 1, &command);
    return result;
}

[[maybe_unused]] static unsigned compare(Env &env, const Case &item)
{
    unsigned wrong = 0, drawn = 0;
    for (int y = 0; y < int(EXTENT); ++y) {
        const uint8_t *row = env.readback[y / STRIPE].data + size_t(y % STRIPE) * EXTENT * 4;
        for (int x = 0; x < int(EXTENT); ++x) {
            const uint8_t *want = item.expected(x, y), *got = row + x * 4;
            drawn += want != CLEARED;
            if (std::memcmp(got, want, 4) && !wrong++)
                std::printf("  %s first wrong pixel (%d,%d): got %u,%u,%u,%u want %u,%u,%u,%u\n",
                    item.name, x, y, got[0], got[1], got[2], got[3], want[0], want[1], want[2],
                    want[3]);
        }
    }
    std::printf("  %s: %u wrong pixels of %u (%u not the clear colour)\n", item.name, wrong,
        EXTENT * EXTENT, drawn);
    return wrong;
}

#ifdef OSVGPU_WDDM_FIXTURE
static uint32_t bits(float value)
{
    uint32_t out;
    std::memcpy(&out, &value, sizeof(out));
    return out;
}
// The viewport clip rectangle's word for [low, high): the pixels of the target
// whose centres are inside.
static uint32_t clip_word(float low, float high)
{
    const auto first = [](float edge) {
        return uint32_t(std::min(std::max(std::ceil(double(edge) - 0.5), 0.0),
            double(EXTENT)));
    };
    const uint32_t start = first(low), end = first(high);
    return start | ((end > start ? end - start : 0u) << 16);
}

// Every submission encodes, and the draws carry the transforms asked for and
// clip to the viewport.
static void check_packets(const Case &item, const VkViewport *fixed)
{
    size_t next = 0;
    unsigned drawn = 0;
    for (const auto &s : fake::submissions) {
        EXPECT(s.status == OSVGPU_OK);
        EXPECT(s.width == EXTENT && s.height == EXTENT);
        if (!s.vertices) continue;
        NEED(next < item.draws.size());
        const Draw &draw = item.draws[next++];
        const VkViewport &v = draw.pipeline ? *fixed : draw.viewport;
        EXPECT(s.scale[0] == bits(v.width / 2) && s.scale[1] == bits(v.height / 2));
        EXPECT(s.offset[0] == bits(v.x + v.width / 2) &&
            s.offset[1] == bits(v.y + v.height / 2));
        const auto horizontal = fake::method_values(s.push, 0x0c00);
        const auto vertical = fake::method_values(s.push, 0x0c04);
        EXPECT(horizontal.size() == 1 && horizontal[0] == clip_word(v.x, v.x + v.width));
        EXPECT(vertical.size() == 1 && vertical[0] == clip_word(
            std::min(v.y, v.y + v.height), std::max(v.y, v.y + v.height)));
        ++drawn;
    }
    EXPECT(drawn == item.draws.size());
    std::printf("  %s: %zu submissions, %u draws\n", item.name, fake::submissions.size(), drawn);
}
#endif

static void run_case(Env &env, const Case &item, const VkViewport *fixed = nullptr)
{
    for (auto &buffer : env.readback) std::memset(buffer.data, 0x5a, size_t(STRIPE_BYTES));
#ifdef OSVGPU_WDDM_FIXTURE
    fake::submissions.clear();
#endif
    const DWORD started = GetTickCount();
    const VkResult result = submit(env, item);
    if (result != VK_SUCCESS) std::printf("  %s: result %d\n", item.name, int(result));
    EXPECT(result == VK_SUCCESS);
    if (result != VK_SUCCESS) return;
    std::printf("  %s: submitted and complete in %lu ms\n", item.name, GetTickCount() - started);
#ifdef OSVGPU_WDDM_FIXTURE
    check_packets(item, fixed);
#else
    (void)fixed;
    EXPECT(!compare(env, item));
#endif
}

static Draw cover(VkViewport viewport, unsigned color)
{
    return {viewport, COVER, 3, color, VK_NULL_HANDLE};
}

// ------------------------------------------------------------------ groups --
static void run_limits(Env &env)
{
    const VkPhysicalDeviceLimits l = reported(env);
    std::printf("  maxFramebufferWidth %u, maxFramebufferHeight %u, maxFramebufferLayers %u\n",
        l.maxFramebufferWidth, l.maxFramebufferHeight, l.maxFramebufferLayers);
    std::printf("  maxViewportDimensions %ux%u, viewportBoundsRange [%.1f, %.1f]\n",
        l.maxViewportDimensions[0], l.maxViewportDimensions[1], l.viewportBoundsRange[0],
        l.viewportBoundsRange[1]);
    EXPECT(l.maxFramebufferWidth >= 4096);
    EXPECT(l.maxFramebufferHeight >= 4096);
    EXPECT(l.maxViewportDimensions[0] >= 4096);
    EXPECT(l.maxViewportDimensions[1] >= 4096);
    EXPECT(l.viewportBoundsRange[0] <= -8192.0f);
    EXPECT(l.viewportBoundsRange[1] >= 8191.0f);
    // What Vulkan 1.0 requires between them.
    const uint32_t dimension = std::max(l.maxViewportDimensions[0], l.maxViewportDimensions[1]);
    EXPECT(l.viewportBoundsRange[0] <= -2.0f * dimension);
    EXPECT(l.viewportBoundsRange[1] >= 2.0f * dimension - 1);
    EXPECT(l.maxViewportDimensions[0] >= l.maxFramebufferWidth);
    EXPECT(l.maxViewportDimensions[1] >= l.maxFramebufferHeight);
    VkImageFormatProperties image{};
    OK(p_vkGetPhysicalDeviceImageFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, USAGE, 0, &image));
    std::printf("  R8G8B8A8_UNORM linear colour target: maxExtent %ux%u, maxResourceSize %llu\n",
        image.maxExtent.width, image.maxExtent.height,
        static_cast<unsigned long long>(image.maxResourceSize));
    EXPECT(image.maxExtent.width >= 4096 && image.maxExtent.height >= 4096);
    EXPECT(image.maxResourceSize >= VkDeviceSize(EXTENT) * EXTENT * 4);
}

static void run_corners(Env &env)
{
    constexpr int FAR_EDGE = int(EXTENT) - 256;
    run_case(env, {"corners-256",
        {cover({0, 0, 256, 256, 0, 1}, 0), cover({float(FAR_EDGE), 0, 256, 256, 0, 1}, 1),
         cover({0, float(FAR_EDGE), 256, 256, 0, 1}, 2),
         cover({float(FAR_EDGE), float(FAR_EDGE), 256, 256, 0, 1}, 3)},
        rects({{{0, 0, 256, 256}, 0}, {{FAR_EDGE, 0, 4096, 256}, 1},
            {{0, FAR_EDGE, 256, 4096}, 2}, {{FAR_EDGE, FAR_EDGE, 4096, 4096}, 3}})});
    run_case(env, {"corners-1",
        {cover({0, 0, 1, 1, 0, 1}, 4), cover({4095, 0, 1, 1, 0, 1}, 5),
         cover({0, 4095, 1, 1, 0, 1}, 6), cover({4095, 4095, 1, 1, 0, 1}, 7)},
        rects({{{0, 0, 1, 1}, 4}, {{4095, 0, 4096, 1}, 5}, {{0, 4095, 1, 4096}, 6},
            {{4095, 4095, 4096, 4096}, 7}})});
}

static void run_full(Env &env)
{
    const VkViewport whole{0, 0, 4096, 4096, 0, 1};
    run_case(env, {"full-cover", {cover(whole, 1)}, rects({{{0, 0, 4096, 4096}, 1}})});
    // Pixel centres below x + y = 4095.5.
    run_case(env, {"full-half", {{whole, HALF, 3, 6, VK_NULL_HANDLE}},
        [](int x, int y) { return x + y <= 4094 ? COLORS[6] : CLEARED; }});
}

static void run_bounds(Env &env)
{
    run_case(env, {"top-left-quadrant", {cover({-2048, -2048, 4096, 4096, 0, 1}, 0)},
        rects({{{0, 0, 2048, 2048}, 0}})});
    run_case(env, {"ends-at-upper-bound", {cover({4095, 4095, 4096, 4096, 0, 1}, 1)},
        rects({{{4095, 4095, 4096, 4096}, 1}})});
    run_case(env, {"one-pixel-at-origin", {cover({-4095, -4095, 4096, 4096, 0, 1}, 2)},
        rects({{{0, 0, 1, 1}, 2}})});
    // Starts at the lower bound: wholly outside, so nothing may be drawn.
    run_case(env, {"starts-at-lower-bound",
        {cover({-8192, -8192, 4096, 4096, 0, 1}, 3), cover({-8192, 0, 4096, 4096, 0, 1}, 4),
         cover({0, -8192, 4096, 4096, 0, 1}, 5)}, rects({})});
    // Edges between pixel centres: centres in [10.25, 110.25) x [20.75, 70.75).
    run_case(env, {"fractional", {cover({10.25f, 20.75f, 100, 50, 0, 1}, 7)},
        rects({{{10, 21, 110, 71}, 7}})});
    // [0, 0.5]^2 of this viewport is x 1048..2072 and y 1100..1600.
    run_case(env, {"mapping", {{{-1000, 100, 4096, 2000, 0, 1}, RECTANGLE, 6, 6,
        VK_NULL_HANDLE}}, rects({{{1048, 1100, 2072, 1600}, 6}})});
    const VkViewport fixed{4000, -4000, 4096, 4096, 0, 1};
    VkPipeline pipeline = VK_NULL_HANDLE;
    OK(create_pipeline(env, &fixed, &pipeline));
    run_case(env, {"static-viewport", {{fixed, COVER, 3, 3, pipeline}},
        rects({{{4000, 0, 4096, 96}, 3}})}, &fixed);
    p_vkDestroyPipeline(env.device, pipeline, nullptr);
}

static void run_negative_height(Env &env)
{
    // The half triangle upside down: pixel centres below y = x + 0.5.
    run_case(env, {"flipped-half", {{{0, 4096, 4096, -4096, 0, 1}, HALF, 3, 0,
        VK_NULL_HANDLE}}, [](int x, int y) { return y >= x + 1 ? COLORS[0] : CLEARED; }});
    run_case(env, {"flipped-ends-at-upper-bound", {cover({0, 8191, 4096, -4096, 0, 1}, 1)},
        rects({{{0, 4095, 4096, 4096}, 1}})});
    run_case(env, {"flipped-reaches-lower-bound", {cover({0, -4096, 4096, -4096, 0, 1}, 2)},
        rects({})});
    // [0, 0.5]^2 flipped: x 1048..2072, y 3000 - 500 .. 3000.
    run_case(env, {"flipped-mapping", {{{-1000, 4000, 4096, -2000, 0, 1}, RECTANGLE, 6, 5,
        VK_NULL_HANDLE}}, rects({{{1048, 2500, 2072, 3000}, 5}})});
}

static void run_render_area(Env &env)
{
    run_case(env, {"fill", {cover({0, 0, 4096, 4096, 0, 1}, 2)},
        rects({{{0, 0, 4096, 4096}, 2}})});
    Case area{"far-corner-clear", {}, [](int x, int y) {
        return x >= 4000 && y >= 4000 ? AREA : COLORS[2];
    }};
    area.area = {{4000, 4000}, {96, 96}};
    area.keep = true;
    run_case(env, area);
}

#ifdef OSVGPU_WDDM_FIXTURE
// Not valid use, so only the replay asks for it.
static void run_refusals(Env &env)
{
    const VkViewport invalid[] = {
        {-8193, 0, 4096, 4096, 0, 1}, {0, -8193, 4096, 4096, 0, 1},
        {4096, 0, 4096, 4096, 0, 1}, {0, 4096, 4096, 4096, 0, 1},
        {-8192.001f, 0, 16, 16, 0, 1}, {8191, 0, 0.001f, 16, 0, 1},
        {0, 0, 4097, 4096, 0, 1}, {0, 0, 4096, 4097, 0, 1},
        {0, 8192, 4096, -16, 0, 1}, {0, -4097, 4096, -4096, 0, 1},
        {0, -8191, 4096, -2, 0, 1}, {0, 0, 0, 16, 0, 1}};
    unsigned refused = 0;
    for (const VkViewport &viewport : invalid) {
        VkPipeline pipeline = VK_NULL_HANDLE;
        const VkResult result = create_pipeline(env, &viewport, &pipeline);
        EXPECT(result != VK_SUCCESS && !pipeline);
        refused += result != VK_SUCCESS;
        fake::submissions.clear();
        EXPECT(submit(env, {"refused-dynamic", {cover(viewport, 0)}, rects({})}) != VK_SUCCESS);
    }
    for (const VkExtent2D extent : {VkExtent2D{4097, 4}, VkExtent2D{4, 4097}}) {
        const VkImageCreateInfo info = target_info(extent.width, extent.height);
        VkImage image = VK_NULL_HANDLE;
        EXPECT(p_vkCreateImage(env.device, &info, nullptr, &image) != VK_SUCCESS && !image);
    }
    std::printf("  refused %u of %zu static viewports\n", refused,
        sizeof(invalid) / sizeof(invalid[0]));
}

// A miniport with the large backing bit alone keeps the earlier limits.
static void run_without_bit(Env &env)
{
    const VkPhysicalDeviceLimits l = reported(env);
    EXPECT(l.maxFramebufferWidth == 1024 && l.maxFramebufferHeight == 1024);
    EXPECT(l.maxViewportDimensions[0] == 1024 && l.maxViewportDimensions[1] == 1024);
    EXPECT(l.viewportBoundsRange[0] == 0 && l.viewportBoundsRange[1] == 1024);
    VkImageFormatProperties image{};
    OK(p_vkGetPhysicalDeviceImageFormatProperties(env.physical, VK_FORMAT_R8G8B8A8_UNORM,
        VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, USAGE, 0, &image));
    EXPECT(image.maxExtent.width == 1024 && image.maxExtent.height == 1024);
    env.device = create_vulkan_device(env, false);
    for (const uint32_t extent : {1025u, 4096u}) {
        const VkImageCreateInfo info = target_info(extent, 4);
        VkImage out = VK_NULL_HANDLE;
        EXPECT(p_vkCreateImage(env.device, &info, nullptr, &out) != VK_SUCCESS && !out);
    }
    p_vkDestroyDevice(env.device, nullptr);
}
#endif

// -------------------------------------------------------------------- main --
static void open_instance(Env &env)
{
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.pApplicationInfo = &application;
#ifndef OSVGPU_WDDM_FIXTURE
    const char *direct = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
    VkDirectDriverLoadingInfoLUNARG driver{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG list{VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (direct_icd) {
        uint32_t count = 0;
        OK(p_vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr));
        std::vector<VkExtensionProperties> offered(count);
        OK(p_vkEnumerateInstanceExtensionProperties(nullptr, &count, offered.data()));
        bool found = false;
        for (const auto &item : offered) found |= !std::strcmp(item.extensionName, direct);
        NEED(found);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &direct_icd, sizeof(direct_icd));
        list.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        list.driverCount = 1;
        list.pDrivers = &driver;
        info.pNext = &list;
        info.enabledExtensionCount = 1;
        info.ppEnabledExtensionNames = &direct;
    }
#endif
    OK(p_vkCreateInstance(&info, nullptr, &env.instance));
#ifdef OSVGPU_WDDM_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture_adapter,
        fixture_probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(env.instance, &backend);
#endif
#define LOAD(name) load(p_##name, get_instance_proc(env.instance, #name)); NEED(p_##name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 0;
    OK(p_vkEnumeratePhysicalDevices(env.instance, &count, nullptr));
    NEED(count == 1);
    OK(p_vkEnumeratePhysicalDevices(env.instance, &count, &env.physical));
    VkPhysicalDeviceProperties properties{};
    p_vkGetPhysicalDeviceProperties(env.physical, &properties);
    std::printf("device=%s\n", properties.deviceName);
    VkQueueFamilyProperties families[16];
    p_vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &count, nullptr);
    NEED(count && count <= 16);
    p_vkGetPhysicalDeviceQueueFamilyProperties(env.physical, &count, families);
    const VkQueueFlags needed = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_TRANSFER_BIT;
    for (env.family = 0; env.family < count; ++env.family)
        if ((families[env.family].queueFlags & needed) == needed) break;
    NEED(env.family < count);
}

int main(int argc, char **argv)
{
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    const char *only = nullptr;
#ifdef OSVGPU_WDDM_FIXTURE
    for (int i = 1; i < argc; ++i) {
        if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else NEED(!"unknown argument");
    }
    get_instance_proc = vk_icdGetInstanceProcAddr;
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse_large_framebuffer(argc, argv, args))
        return vulkan_probe::finish("arguments", 2);
    only = args.only;
    const char *icd_path = args.icd;
    const auto require_setup = [](bool ready) {
        if (!ready)
            vulkan_probe::stop("vulkan setup", 2);
    };
    if (icd_path) {
        const HMODULE icd = LoadLibraryA(icd_path);
        require_setup(icd != nullptr);
        const FARPROC entry = GetProcAddress(icd, "vk_icdGetInstanceProcAddr");
        require_setup(entry != nullptr);
        std::memcpy(&direct_icd, &entry, sizeof(entry));
        std::printf("direct driver loading: %s\n", icd_path);
    }
    const HMODULE loader = LoadLibraryA(args.positional[0]);
    require_setup(loader != nullptr);
    const FARPROC raw = GetProcAddress(loader, "vkGetInstanceProcAddr");
    require_setup(raw != nullptr);
    std::memcpy(&get_instance_proc, &raw, sizeof(raw));
#endif
    load(p_vkCreateInstance, get_instance_proc(VK_NULL_HANDLE, "vkCreateInstance"));
    NEED(p_vkCreateInstance);
#ifndef OSVGPU_WDDM_FIXTURE
    load(p_vkEnumerateInstanceExtensionProperties,
        get_instance_proc(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties"));
    NEED(p_vkEnumerateInstanceExtensionProperties);
#endif
    unsigned groups = 0;
    // maintenance1: 0 without, 1 with, -1 no device.
    const auto group = [&](const char *name, void (*body)(Env &), int maintenance1) {
        if (only && std::strcmp(only, name) != 0) return;
        const unsigned before_checks = checks, before = failures;
        Env env;
        open_instance(env);
        std::printf("group %s\n", name);
        if (maintenance1 >= 0) create_device(env, maintenance1 != 0);
        body(env);
        if (maintenance1 >= 0) destroy_device(env);
        p_vkDestroyInstance(env.instance, nullptr);
        ++groups;
        std::printf("%s group %s checks=%u failures=%u\n", failures == before ? "PASS" : "FAIL",
            name, checks - before_checks, failures - before);
    };
    group("limits", run_limits, -1);
    group("corners", run_corners, 0);
    group("full", run_full, 0);
    group("bounds", run_bounds, 0);
    group("negative-height", run_negative_height, 1);
    group("render-area", run_render_area, 0);
#ifdef OSVGPU_WDDM_FIXTURE
    group("refusals", run_refusals, 1);
    fake::large_bit = false;
    group("without-bit", run_without_bit, -1);
#endif
    NEED(groups);
    if (failures)
        std::printf("RESULT FAIL: %u groups, %u checks, %u failures\n", groups, checks, failures);
    else
        std::printf("RESULT PASS: %u groups, %u checks\n", groups, checks);
#ifdef OSVGPU_WDDM_FIXTURE
    return failures ? 1 : 0;
#else
    return vulkan_probe::finish("vulkan checks", failures ? 1 : 0);
#endif
}
