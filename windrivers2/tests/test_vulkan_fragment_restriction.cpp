// SPDX-License-Identifier: MIT
// VK_EXT_discard_rectangles, VK_EXT_color_write_enable and the sample mask
// (static, and VK_EXT_extended_dynamic_state3 vkCmdSetSampleMaskEXT) on the
// graphics path.
//
// Every call that counts as a result is valid usage. Requests and recordings that
// break a valid usage rule are only how this driver answers them: the lines they
// print start with POLICY (the driver's refusal is required here, the
// specification requires nothing) or ROBUSTNESS (printed, never a failure).
//
// Each pixel check compares all pixels of a 64x48 target with an image computed
// here, pixel by pixel from the definition of each test, not with the driver's
// own decomposition. A draw covers its whole viewport with one of four layers;
// the layers differ in blue, so a pixel shows which draw wrote it last.
//
//   test_vulkan_fragment_restriction.exe <vulkan-1.dll> [<icd.dll>]
//       [--require-graphics] [--only=<group>]
//     goes through a Khronos loader. With an ICD path the loader uses
//     VK_LUNARG_direct_driver_loading in exclusive mode. Reads vertex.spv and
//     fragment.spv (assembled from tests/spirv/) from the current directory.
//     On a device without the capability it checks that none of the three
//     extensions is offered, prints SKIP and exits 0 (3 with
//     --require-graphics).
//   test_vulkan_fragment_restriction_fixture.exe
//       [--profile=full|depth|transfer|no-attachment] [--only=<group>]
//       [--output-state] [--depth-state=test|write|compare] [--no-depth-bias]
//     The depth-bias groups check the packet each D16 draw sends; the fake GPU
//     has no depth buffer, so none of them shows the effect of an offset.
//     --no-depth-bias is a miniport without the depth bias capability; it takes
//     the group depth-bias-unavailable.
//     --output-state also reports the raster and output state capabilities, so
//     that D16 runs on a device that has them. Use it with the depth groups:
//     the fake GPU does not execute raster or output state packets.
//     (-DOSVGPU_FRAGMENT_RESTRICTION_FIXTURE) links the ICD with a fake WDDM
//     backend. The shader compiler is the real one: its DLLs must be beside
//     the program. The fake GPU clears and rasterizes what the ICD's packets
//     describe. It also records every draw packet, so the test checks that the
//     scissor boxes of one draw do not overlap (two writes of one color look
//     like one) and cover exactly the passing pixels.
//
// Groups: gating, instance-dependency, boxes, core-mask, static, dynamic-rects,
// enable-mode, zero-rectangles, rectangle-edges, color-write, color-mask,
// sample-mask, interplay, viewport, state, rejections.
#ifndef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
#include "vulkan_native_probe.hpp"
#endif

#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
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
#include "../src/um/vulkan/fragment_restriction.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

[[noreturn]] static void probe_fatal()
{
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    std::exit(1);
#else
    vulkan_probe::stop("vulkan checks", 1);
#endif
}

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        probe_fatal(); \
    } \
} while (0)
#define OK(call) CHECK((call) == VK_SUCCESS)

// One draw packet the fake GPU received.
struct SeenDraw {
    uint32_t first, count, instances, element_bytes;
    int32_t vertex_offset;
    int32_t scissor[4];
};

#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

namespace fixture {
static const LUID luid{0x1234, 0};
static std::string profile = "full";
static bool output_state = false;
static std::string depth_state;
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
struct Allocation { unsigned char *backing; UINT bytes, width, height, pitch; };
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static D3DKMT_HANDLE next_allocation = 100;
static std::vector<SeenDraw> draws;
static unsigned depth_clears;
static unsigned depth_draws;
static bool depth_bias_capable = true;
struct SeenDepth { uint32_t first, compare, write, operation, constant, slope, clamp; };
static std::vector<SeenDepth> depth_packets;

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
    if (profile != "transfer") {
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED;
        if (profile == "full" || profile == "depth")
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK;
        if (profile == "depth")
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW |
                OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT;
        if (profile == "depth" && depth_bias_capable)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_BIAS;
        if (output_state)
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM |
                OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
                OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE;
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
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    info.hAllocation = next_allocation++;
    desc->gpu_virtual_address = 0x100000000ull + (uint64_t{info.hAllocation} << 24);
    allocations[info.hAllocation] = {static_cast<unsigned char *>(
        const_cast<void *>(info.pSystemMem)), desc->allocation_bytes,
        desc->width, desc->height, desc->pitch};
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    allocations.erase(args->phAllocationList[0]);
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

static float as_float(uint32_t bits)
{
    float value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}
static unsigned char unorm(float value)
{
    return static_cast<unsigned char>(std::fmin(std::fmax(value, 0.0f), 1.0f) * 255.0f + 0.5f);
}

// Attachment work: a zero vertex count clears the scissor rectangle; otherwise
// it is a triangle list drawn with the vertex shader "copyPosition" and the
// fragment shader "shade" (color = position * (.5, .5, .5, 1)).
static bool attachment_work(const osvgpu_wddm_spirv_indexed_pass &work, UINT refs)
{
    const auto &state = work.pass.draw.state;
    if (refs != 1 && refs != 4 && refs != 5) return false;
    const auto found = allocations.find(allocation_list[0].hAllocation);
    if (found == allocations.end()) return false;
    const Allocation &target = found->second;
    const int left = std::max(state.scissor[0], 0), top = std::max(state.scissor[1], 0);
    const int right = std::min<int>(state.scissor[2], target.width);
    const int bottom = std::min<int>(state.scissor[3], target.height);
    if (!state.vertex_count) {
        if (refs != 1) return false;
        for (int y = top; y < bottom; ++y)
            for (int x = left; x < right; ++x)
                for (int c = 0; c < 4; ++c)
                    target.backing[y * target.pitch + x * 4 + c] =
                        unorm(as_float(work.pass.rgba[c]));
        return true;
    }
    if (refs < 4) return false;
    const Allocation &vertices = allocations.at(allocation_list[3].hAllocation);
    const bool indexed = work.index.element_bytes != 0;
    const Allocation *indices = indexed ?
        &allocations.at(allocation_list[refs == 5 ? 4 : 3].hAllocation) : nullptr;
    draws.push_back({state.first_vertex, state.vertex_count, work.pass.instances,
        work.index.element_bytes, indexed ? work.index.vertex_offset : 0,
        {state.scissor[0], state.scissor[1], state.scissor[2], state.scissor[3]}});
    // A draw packet with an empty or unclipped scissor is an ICD defect.
    if (state.scissor[0] < 0 || state.scissor[1] < 0 ||
        state.scissor[2] <= state.scissor[0] || state.scissor[3] <= state.scissor[1] ||
        state.scissor[2] > static_cast<int>(target.width) ||
        state.scissor[3] > static_cast<int>(target.height)) return false;
    const float sx = as_float(state.scale[0]), sy = as_float(state.scale[1]);
    const float ox = as_float(state.offset[0]), oy = as_float(state.offset[1]);
    if (state.vertex_count % 3) return false;
    for (uint32_t triangle = 0; work.pass.instances && triangle < state.vertex_count / 3;
         ++triangle) {
        float position[3][4], px[3], py[3];
        for (int corner = 0; corner < 3; ++corner) {
            uint64_t vertex = uint64_t{state.first_vertex} + triangle * 3 + corner;
            if (indexed) {
                const uint64_t at = work.index.offset + vertex * work.index.element_bytes;
                if (at + work.index.element_bytes > work.index.index_bytes) return false;
                uint32_t value = 0;
                std::memcpy(&value, indices->backing + at, work.index.element_bytes);
                vertex = static_cast<uint64_t>(static_cast<int64_t>(value) +
                    work.index.vertex_offset);
            }
            if ((vertex + 1) * 16 > vertices.bytes) return false;
            std::memcpy(position[corner], vertices.backing + vertex * 16, 16);
            px[corner] = ox + position[corner][0] * sx;
            py[corner] = oy + position[corner][1] * sy;
        }
        const float area = (px[1] - px[0]) * (py[2] - py[0]) - (px[2] - px[0]) * (py[1] - py[0]);
        if (area == 0) continue;
        for (int y = top; y < bottom; ++y) {
            for (int x = left; x < right; ++x) {
                const float cx = x + 0.5f, cy = y + 0.5f;
                float weight[3];
                bool inside = true;
                for (int i = 0; i < 3; ++i) {
                    const int a = (i + 1) % 3, b = (i + 2) % 3;
                    weight[i] = ((px[a] - cx) * (py[b] - cy) - (px[b] - cx) * (py[a] - cy)) / area;
                    inside = inside && weight[i] >= 0;
                }
                if (!inside) continue;
                for (int c = 0; c < 4; ++c) {
                    float value = 0;
                    for (int i = 0; i < 3; ++i) value += weight[i] * position[i][c];
                    target.backing[y * target.pitch + x * 4 + c] =
                        unorm(value * (c == 3 ? 1.0f : 0.5f));
                }
            }
        }
    }
    return true;
}

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    if (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        const Allocation &from = allocations.at(allocation_list[0].hAllocation);
        const Allocation &to = allocations.at(allocation_list[1].hAllocation);
        if (uint64_t{copy.source_offset} + copy.bytes > from.bytes ||
            uint64_t{copy.destination_offset} + copy.bytes > to.bytes)
            return STATUS_INVALID_PARAMETER;
        std::memmove(to.backing + copy.destination_offset, from.backing + copy.source_offset,
            copy.bytes);
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK) {
        osvgpu_wddm_spirv_indexed_pass work;
        std::memcpy(&work, command_buffer, sizeof(work));
        if (args->CommandLength != sizeof(work) ||
            !attachment_work(work, args->AllocationCount)) return STATUS_INVALID_PARAMETER;
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT) {
        if (profile != "depth" || args->CommandLength != sizeof(osvgpu_wddm_spirv_depth_clear_rect) ||
            args->AllocationCount != 1 || !allocation_list[0].WriteOperation)
            return STATUS_INVALID_PARAMETER;
        ++depth_clears;
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW ||
               header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW) {
        // The biased packet starts with the unbiased one.
        const bool biased = header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW;
        osvgpu_wddm_spirv_depth_bias_draw wide{};
        const size_t bytes = biased ? sizeof(wide) : sizeof(wide.draw.depth);
        if (args->CommandLength != bytes) return STATUS_INVALID_PARAMETER;
        std::memcpy(&wide, command_buffer, bytes);
        const osvgpu_wddm_spirv_depth_draw &packet = wide.draw.depth;
        const osvgpu_spirv_uniform_binding unused[2]{};
        if (profile != "depth" || packet.draw.size != bytes ||
            (biased && (!depth_bias_capable || !osvgpu_spirv_depth_bias_present(&wide.bias) ||
                std::memcmp(wide.draw.uniform, unused, sizeof(unused)))) ||
            args->AllocationCount != 6 || packet.instances != 1 ||
            packet.draw.state.vertex_count != 3 || packet.depth_write > 1 ||
            (packet.compare != VK_COMPARE_OP_ALWAYS + 1 && packet.compare != VK_COMPARE_OP_NEVER + 1) ||
            bool(packet.depth_write) != bool(allocation_list[4].WriteOperation) ||
            !allocation_list[5].WriteOperation)
            return STATUS_INVALID_PARAMETER;
        depth_packets.push_back({packet.draw.state.first_vertex, packet.compare, packet.depth_write,
            header[3], wide.bias.constant, wide.bias.slope, wide.bias.clamp});
        ++depth_draws;
        if (packet.compare == VK_COMPARE_OP_ALWAYS + 1) {
            // Compare ALWAYS makes the color rasterizer applicable to this test.
            // The real depth packet stages color through ref 0 and copies back to ref 5.
            const auto tiled = allocation_list[0];
            allocation_list[0] = allocation_list[5];
            osvgpu_wddm_spirv_indexed_pass work{};
            work.pass.draw = packet.draw;
            work.pass.instances = packet.instances;
            const bool ok = attachment_work(work, 4);
            allocation_list[0] = tiled;
            if (!ok) return STATUS_INVALID_PARAMETER;
        }
    } else {
        std::printf("fake GPU: unexpected operation %u\n", header[3]);
        return STATUS_INVALID_PARAMETER;
    }
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = 16;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
    return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    args->pData = allocations.at(args->hAllocation).backing;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_SUCCESS; }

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
static constexpr bool offline = true;
#else
static constexpr bool offline = false;
#endif

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceFormatProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkEnumerateDeviceExtensionProperties) \
    X(vkGetPhysicalDeviceFeatures2KHR) X(vkGetPhysicalDeviceProperties2KHR) \
    X(vkCreateDevice) X(vkGetDeviceProcAddr)

#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkDeviceWaitIdle) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) X(vkUnmapMemory) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateShaderModule) X(vkDestroyShaderModule) \
    X(vkCreatePipelineLayout) X(vkDestroyPipelineLayout) \
    X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) \
    X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) \
    X(vkQueueSubmit) X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) \
    X(vkCmdClearAttachments) X(vkCmdExecuteCommands) X(vkCmdSetScissor) \
    X(vkCmdSetViewport)

#define RESTRICTION_FUNCTIONS(X) \
    X(vkCmdSetDiscardRectangleEXT) X(vkCmdSetDiscardRectangleEnableEXT) \
    X(vkCmdSetDiscardRectangleModeEXT) X(vkCmdSetColorWriteEnableEXT) \
    X(vkCmdSetSampleMaskEXT)

#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
RESTRICTION_FUNCTIONS(DECLARE)
#undef DECLARE

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t family;

enum { WIDTH = 64, HEIGHT = 48, PIXELS = WIDTH * HEIGHT, PIXEL_BYTES = PIXELS * 4 };
static const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;

// ---------------------------------------------------------------------------
// Resources.

static VkDeviceMemory allocate_memory(const VkMemoryRequirements &requirements)
{
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if (!(requirements.memoryTypeBits & (1u << i)) ||
            (properties.memoryTypes[i].propertyFlags & wanted) != wanted) continue;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = requirements.size;
        info.memoryTypeIndex = i;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        OK(vkAllocateMemory(device, &info, nullptr, &memory));
        return memory;
    }
    CHECK(!"no host-visible coherent memory type");
    return VK_NULL_HANDLE;
}

struct HostBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *mapped = nullptr;
    VkDeviceSize size = 0;
    uint32_t *words() { return reinterpret_cast<uint32_t *>(mapped); }
};

static HostBuffer create_buffer(VkDeviceSize size, VkBufferUsageFlags usage)
{
    HostBuffer out;
    out.size = size;
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    OK(vkCreateBuffer(device, &info, nullptr, &out.buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, out.buffer, &requirements);
    out.memory = allocate_memory(requirements);
    OK(vkBindBufferMemory(device, out.buffer, out.memory, 0));
    void *mapped = nullptr;
    OK(vkMapMemory(device, out.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    out.mapped = static_cast<unsigned char *>(mapped);
    std::memset(out.mapped, 0, size);
    return out;
}

static void destroy_buffer(HostBuffer &b)
{
    vkUnmapMemory(device, b.memory);
    vkDestroyBuffer(device, b.buffer, nullptr);
    vkFreeMemory(device, b.memory, nullptr);
}

static std::vector<uint32_t> read_words(const char *path)
{
    FILE *file = std::fopen(path, "rb");
    CHECK(file);
    std::vector<uint32_t> words(4096);
    const size_t bytes = std::fread(words.data(), 1, words.size() * 4, file);
    CHECK(bytes && !(bytes % 4) && std::feof(file) && !std::ferror(file));
    std::fclose(file);
    words.resize(bytes / 4);
    return words;
}

static VkShaderModule create_module(const char *path)
{
    const std::vector<uint32_t> words = read_words(path);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4;
    info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(device, &info, nullptr, &module));
    return module;
}

// The clear pass discards the old contents; the load pass keeps them.
static VkRenderPass create_pass(bool load, bool depth)
{
    VkAttachmentDescription attachments[2]{};
    auto &attachment = attachments[0];
    attachment.format = color_format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = load ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL :
        VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    attachments[1] = {0, VK_FORMAT_D16_UNORM, VK_SAMPLE_COUNT_1_BIT,
        load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR,
        VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        VK_ATTACHMENT_STORE_OP_DONT_CARE,
        load ? VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    const VkAttachmentReference depth_ref{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    subpass.pDepthStencilAttachment = depth ? &depth_ref : nullptr;
    const VkSubpassDependency dependencies[2] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, 0}};
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = depth ? 2 : 1;
    info.pAttachments = attachments;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass pass = VK_NULL_HANDLE;
    OK(vkCreateRenderPass(device, &info, nullptr, &pass));
    return pass;
}

// ---------------------------------------------------------------------------
// Scene.

enum { LAYERS = 4, LAYER_VERTICES = 6, VERTICES = LAYERS * LAYER_VERTICES };
// Layer l has z = (l + 1) / 4, which the shaders turn into blue.
static const unsigned char clear_color[4] = {255, 0, 255, 255};

struct Scene {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass clear_pass = VK_NULL_HANDLE, load_pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    HostBuffer readback, vertices, indices;
    std::vector<VkPipeline> pipelines;
    VkImage depth_image = VK_NULL_HANDLE;
    VkDeviceMemory depth_memory = VK_NULL_HANDLE;
    VkImageView depth_view = VK_NULL_HANDLE;
};

// What a test pipeline fixes. Pointers left null are not chained.
struct PipelineOptions {
    std::vector<VkDynamicState> dynamic;
    const void *discard = nullptr;
    const void *color = nullptr;
    const VkSampleMask *sample_mask = nullptr;
    VkRect2D scissor{{0, 0}, {WIDTH, HEIGHT}};
    VkViewport viewport{0, 0, WIDTH, HEIGHT, 0, 1};
    VkColorComponentFlags write_mask = 15;
    VkBool32 depth_test = VK_TRUE, depth_write = VK_TRUE;
    VkCompareOp depth_compare = VK_COMPARE_OP_ALWAYS;
    VkBool32 depth_bias = VK_FALSE;
    float bias_constant = 0, bias_clamp = 0, bias_slope = 0;
};

static VkResult try_pipeline(const Scene &scene, const PipelineOptions &options,
    VkPipeline *out)
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = scene.vertex;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = scene.fragment;
    stages[1].pName = "shade";
    const VkVertexInputBindingDescription binding{0, 16, VK_VERTEX_INPUT_RATE_VERTEX};
    const VkVertexInputAttributeDescription attribute{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0};
    VkPipelineVertexInputStateCreateInfo input{
        VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 1;
    input.pVertexBindingDescriptions = &binding;
    input.vertexAttributeDescriptionCount = 1;
    input.pVertexAttributeDescriptions = &attribute;
    VkPipelineInputAssemblyStateCreateInfo assembly{
        VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    view.viewportCount = 1;
    view.pViewports = &options.viewport;
    view.scissorCount = 1;
    view.pScissors = &options.scissor;
    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterization.lineWidth = 1.0f;
    rasterization.depthBiasEnable = options.depth_bias;
    rasterization.depthBiasConstantFactor = options.bias_constant;
    rasterization.depthBiasClamp = options.bias_clamp;
    rasterization.depthBiasSlopeFactor = options.bias_slope;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    multisample.pSampleMask = options.sample_mask;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = options.write_mask;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.pNext = options.color;
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkPipelineDynamicStateCreateInfo dynamic{
        VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = static_cast<uint32_t>(options.dynamic.size());
    dynamic.pDynamicStates = options.dynamic.data();
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = options.discard;
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &view;
    info.pRasterizationState = &rasterization;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    VkPipelineDepthStencilStateCreateInfo depth{
        VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable = options.depth_test;
    depth.depthWriteEnable = options.depth_write;
    depth.depthCompareOp = options.depth_compare;
    info.pDepthStencilState = scene.depth_image ? &depth : nullptr;
    info.pDynamicState = options.dynamic.empty() ? nullptr : &dynamic;
    info.layout = scene.layout;
    info.renderPass = scene.clear_pass;
    info.basePipelineIndex = -1;
    *out = VK_NULL_HANDLE;
    return vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, out);
}

static VkPipeline pipeline_for(Scene &scene, const PipelineOptions &options)
{
    VkPipeline pipeline = VK_NULL_HANDLE;
    OK(try_pipeline(scene, options, &pipeline));
    CHECK(pipeline);
    scene.pipelines.push_back(pipeline);
    return pipeline;
}

static void create_scene(Scene &scene, bool depth = false)
{
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = color_format;
    image.extent = {WIDTH, HEIGHT, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_LINEAR;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    OK(vkCreateImage(device, &image, nullptr, &scene.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, scene.image, &requirements);
    scene.image_memory = allocate_memory(requirements);
    OK(vkBindImageMemory(device, scene.image, scene.image_memory, 0));
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = scene.image;
    view.viewType = VK_IMAGE_VIEW_TYPE_2D;
    view.format = color_format;
    view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    OK(vkCreateImageView(device, &view, nullptr, &scene.view));
    if (depth) {
        image.format = VK_FORMAT_D16_UNORM;
        image.tiling = VK_IMAGE_TILING_OPTIMAL;
        image.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
        OK(vkCreateImage(device, &image, nullptr, &scene.depth_image));
        vkGetImageMemoryRequirements(device, scene.depth_image, &requirements);
        scene.depth_memory = allocate_memory(requirements);
        OK(vkBindImageMemory(device, scene.depth_image, scene.depth_memory, 0));
        view.image = scene.depth_image;
        view.format = image.format;
        view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        OK(vkCreateImageView(device, &view, nullptr, &scene.depth_view));
    }
    scene.clear_pass = create_pass(false, depth);
    scene.load_pass = create_pass(true, depth);
    const VkImageView views[] = {scene.view, scene.depth_view};
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = scene.clear_pass;
    framebuffer.attachmentCount = depth ? 2 : 1;
    framebuffer.pAttachments = views;
    framebuffer.width = WIDTH;
    framebuffer.height = HEIGHT;
    framebuffer.layers = 1;
    OK(vkCreateFramebuffer(device, &framebuffer, nullptr, &scene.framebuffer));
    scene.vertex = create_module("vertex.spv");
    scene.fragment = create_module("fragment.spv");
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    OK(vkCreatePipelineLayout(device, &layout, nullptr, &scene.layout));
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool.queueFamilyIndex = family;
    OK(vkCreateCommandPool(device, &pool, nullptr, &scene.pool));
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = scene.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    OK(vkAllocateCommandBuffers(device, &allocate, &scene.cmd));
    scene.readback = create_buffer(PIXEL_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    scene.vertices = create_buffer(VERTICES * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    float *out = reinterpret_cast<float *>(scene.vertices.mapped);
    for (int layer = 0; layer < LAYERS; ++layer) {
        const float corners[LAYER_VERTICES][2] = {
            {-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
        for (auto &corner : corners) {
            *out++ = corner[0];
            *out++ = corner[1];
            *out++ = (layer + 1) * 0.25f;
            *out++ = 1.0f;
        }
    }
    scene.indices = create_buffer(VERTICES * 2, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    for (uint16_t i = 0; i < VERTICES; ++i)
        reinterpret_cast<uint16_t *>(scene.indices.mapped)[i] = i;
}

static void destroy_pipelines(Scene &scene)
{
    for (VkPipeline pipeline : scene.pipelines) vkDestroyPipeline(device, pipeline, nullptr);
    scene.pipelines.clear();
}

static void destroy_scene(Scene &scene)
{
    destroy_pipelines(scene);
    destroy_buffer(scene.readback);
    destroy_buffer(scene.vertices);
    destroy_buffer(scene.indices);
    vkDestroyCommandPool(device, scene.pool, nullptr);
    vkDestroyPipelineLayout(device, scene.layout, nullptr);
    vkDestroyShaderModule(device, scene.fragment, nullptr);
    vkDestroyShaderModule(device, scene.vertex, nullptr);
    vkDestroyFramebuffer(device, scene.framebuffer, nullptr);
    vkDestroyRenderPass(device, scene.load_pass, nullptr);
    vkDestroyRenderPass(device, scene.clear_pass, nullptr);
    vkDestroyImageView(device, scene.view, nullptr);
    vkDestroyImage(device, scene.image, nullptr);
    vkFreeMemory(device, scene.image_memory, nullptr);
    if (scene.depth_image) {
        vkDestroyImageView(device, scene.depth_view, nullptr);
        vkDestroyImage(device, scene.depth_image, nullptr);
        vkFreeMemory(device, scene.depth_memory, nullptr);
    }
}

// ---------------------------------------------------------------------------
// The reference: what each recorded step must do to the image, from the
// definitions of the tests. A pixel is a sample at its center.

struct Step {
    bool clear = false;          // vkCmdClearAttachments or a load operation
    int layer = 0;               // draw
    VkRect2D box{{0, 0}, {WIDTH, HEIGHT}}; // scissor, or the cleared rectangle
    VkRect2D viewport{{0, 0}, {WIDTH, HEIGHT}}; // draws only; whole pixels
    bool covered = true;         // the sample mask keeps the only sample
    // The channels a draw writes: colorWriteMask, or none while color writes
    // are disabled. Bit i is byte i of a pixel.
    uint32_t channels = 15;
    bool test = false;           // discard rectangle test enabled
    VkDiscardRectangleModeEXT mode = VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT;
    std::vector<VkRect2D> rects;
    unsigned char color[4] = {};
    uint32_t instances = 1;
};

static bool in_rect(const VkRect2D &r, int x, int y)
{
    return x >= int64_t{r.offset.x} && y >= int64_t{r.offset.y} &&
        x < int64_t{r.offset.x} + r.extent.width &&
        y < int64_t{r.offset.y} + r.extent.height;
}

static bool passes(const Step &step, int x, int y)
{
    if (!in_rect(step.box, x, y)) return false;
    if (step.clear) return true;
    if (!in_rect(step.viewport, x, y)) return false;
    if (!step.covered) return false;
    // "If no discard rectangles are specified, the coverage mask is unaffected",
    // in either mode. Specified rectangles that are empty are listed in rects.
    if (!step.test || step.rects.empty()) return true;
    bool inside = false;
    for (const VkRect2D &rect : step.rects) inside = inside || in_rect(rect, x, y);
    return step.mode == VK_DISCARD_RECTANGLE_MODE_INCLUSIVE_EXT ? inside : !inside;
}

static Step draw_step(int layer)
{
    Step step;
    step.layer = layer;
    return step;
}
static Step discard_step(int layer, VkDiscardRectangleModeEXT mode,
    std::vector<VkRect2D> rects)
{
    Step step = draw_step(layer);
    step.test = true;
    step.mode = mode;
    step.rects = rects;
    return step;
}
// A draw whose only sample the sample mask removes.
static Step hidden_step(int layer)
{
    Step step = draw_step(layer);
    step.covered = false;
    return step;
}
// A draw that writes only these channels; zero while color writes are disabled.
static Step masked_step(int layer, uint32_t channels)
{
    Step step = draw_step(layer);
    step.channels = channels;
    return step;
}
static Step clear_step(VkRect2D box, unsigned char r, unsigned char g, unsigned char b)
{
    Step step;
    step.clear = true;
    step.box = box;
    step.color[0] = r;
    step.color[1] = g;
    step.color[2] = b;
    step.color[3] = 255;
    return step;
}

static const VkDiscardRectangleModeEXT INCLUSIVE = VK_DISCARD_RECTANGLE_MODE_INCLUSIVE_EXT;
static const VkDiscardRectangleModeEXT EXCLUSIVE = VK_DISCARD_RECTANGLE_MODE_EXCLUSIVE_EXT;

// ---------------------------------------------------------------------------
// Recording and submission.

static void begin_commands(Scene &scene)
{
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(scene.cmd, &begin));
}

static void begin_pass(Scene &scene, bool load = false,
    VkRect2D area = {{0, 0}, {WIDTH, HEIGHT}})
{
    VkClearValue values[2]{};
    values[0].color.float32[0] = values[0].color.float32[2] = values[0].color.float32[3] = 1.0f;
    values[1].depthStencil.depth = 1.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = load ? scene.load_pass : scene.clear_pass;
    pass.framebuffer = scene.framebuffer;
    pass.renderArea = area;
    pass.clearValueCount = scene.depth_image ? 2 : 1;
    pass.pClearValues = values;
    vkCmdBeginRenderPass(scene.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
}

static void bind(Scene &scene, VkPipeline pipeline)
{
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(scene.cmd, 0, 1, &scene.vertices.buffer, &offset);
}

static void draw(Scene &scene, int layer, uint32_t instances = 1)
{
    vkCmdDraw(scene.cmd, LAYER_VERTICES, instances, layer * LAYER_VERTICES, 0);
}

static void clear_attachment(Scene &scene, const Step &step)
{
    VkClearAttachment attachment{};
    attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    for (int c = 0; c < 4; ++c) attachment.clearValue.color.float32[c] = step.color[c] / 255.0f;
    const VkClearRect rect{step.box, 0, 1};
    vkCmdClearAttachments(scene.cmd, 1, &attachment, 1, &rect);
}

// Appends the readback and ends the command buffer.
static void end_commands(Scene &scene)
{
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {WIDTH, HEIGHT, 1};
    vkCmdCopyImageToBuffer(scene.cmd, scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        scene.readback.buffer, 1, &region);
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    memory.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
    OK(vkEndCommandBuffer(scene.cmd));
}

static unsigned submissions, images_checked, packets_checked;

static void submit(Scene &scene)
{
    // A stale readback cannot satisfy a check.
    std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    fixture::draws.clear();
#endif
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    OK(vkCreateFence(device, &info, nullptr, &fence));
    VkSubmitInfo work{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    work.commandBufferCount = 1;
    work.pCommandBuffers = &scene.cmd;
    OK(vkQueueSubmit(queue, 1, &work, fence));
    OK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
    vkDestroyFence(device, fence, nullptr);
    ++submissions;
}

// Compares every pixel with the steps applied to the clear color, which the
// first pass of every checked command buffer loads over the whole target.
static void check_image(Scene &scene, const std::vector<Step> &steps, const char *label,
    int line)
{
    int wrong = 0, first = -1;
    unsigned char first_expected[4] = {};
    for (int y = 0; y < HEIGHT; ++y) {
        for (int x = 0; x < WIDTH; ++x) {
            unsigned char expected[4];
            std::memcpy(expected, clear_color, 4);
            // Cleared values are exact; interpolated ones may differ by one.
            int tolerance[4] = {};
            for (const Step &step : steps) {
                if (!passes(step, x, y)) continue;
                if (step.clear) {
                    std::memcpy(expected, step.color, 4);
                    std::memset(tolerance, 0, sizeof(tolerance));
                    continue;
                }
                const float nx = (x + 0.5f - step.viewport.offset.x) /
                    (step.viewport.extent.width / 2.0f) - 1;
                const float ny = (y + 0.5f - step.viewport.offset.y) /
                    (step.viewport.extent.height / 2.0f) - 1;
                const float values[4] = {nx * 0.5f, ny * 0.5f, (step.layer + 1) * 0.125f, 1};
                for (int c = 0; c < 4; ++c) {
                    if (!(step.channels & (1u << c))) continue;
                    expected[c] = static_cast<unsigned char>(
                        std::fmin(std::fmax(values[c], 0.0f), 1.0f) * 255.0f + 0.5f);
                    tolerance[c] = 1;
                }
            }
            const unsigned char *actual = scene.readback.mapped + (y * WIDTH + x) * 4;
            bool same = true;
            for (int c = 0; c < 4; ++c)
                same = same && std::abs(actual[c] - expected[c]) <= tolerance[c];
            if (!same && !wrong++) {
                first = y * WIDTH + x;
                std::memcpy(first_expected, expected, 4);
            }
        }
    }
    if (wrong) {
        const unsigned char *a = scene.readback.mapped + first * 4;
        std::printf("FAIL line %d (%s): %d pixels differ; first (%d,%d): got %u %u %u %u, "
            "expected %u %u %u %u\n", line, label, wrong, first % WIDTH, first / WIDTH,
            a[0], a[1], a[2], a[3], first_expected[0], first_expected[1], first_expected[2],
            first_expected[3]);
        std::fflush(stdout);
        probe_fatal();
    }
    ++images_checked;

#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    if (scene.depth_image) return; // The depth test checks its per-triangle packets.
    // Offline: the packets of each draw, in order, tile its passing pixels
    // exactly once; a draw with no passing pixel sends nothing. A draw that
    // writes no channel still runs, so it is tiled like any other. (The full
    // viewport is assumed where packets are matched: with a smaller viewport the
    // scissor, which the packets tile, is larger than the written area.)
    size_t next = 0;
    for (const Step &step : steps) {
        if (step.clear) continue;
        std::vector<unsigned char> covered(PIXELS), wanted(PIXELS);
        int remaining = 0;
        Step scissored = step;
        scissored.viewport = {{0, 0}, {WIDTH, HEIGHT}};
        for (int y = 0; y < HEIGHT; ++y)
            for (int x = 0; x < WIDTH; ++x)
                remaining += wanted[y * WIDTH + x] = passes(scissored, x, y);
        uint32_t pieces = 0;
        while (remaining) {
            bool good = next < fixture::draws.size() && ++pieces <= osvgpu_max_fragment_boxes;
            if (good) {
                const SeenDraw &seen = fixture::draws[next++];
                good = seen.count == LAYER_VERTICES && seen.instances == step.instances &&
                    seen.first + (seen.element_bytes ? seen.vertex_offset : 0) ==
                        static_cast<uint32_t>(step.layer * LAYER_VERTICES);
                for (int y = seen.scissor[1]; good && y < seen.scissor[3]; ++y)
                    for (int x = seen.scissor[0]; good && x < seen.scissor[2]; ++x) {
                        const int at = y * WIDTH + x;
                        good = wanted[at] && !covered[at];
                        covered[at] = 1;
                        --remaining;
                    }
            }
            if (!good) {
                std::printf("FAIL line %d (%s): draw of layer %d: packet %u does not tile the "
                    "passing pixels\n", line, label, step.layer,
                    static_cast<unsigned>(next));
                probe_fatal();
            }
            ++packets_checked;
        }
    }
    if (next != fixture::draws.size()) {
        std::printf("FAIL line %d (%s): %u draw packets, %u expected\n", line, label,
            static_cast<unsigned>(fixture::draws.size()), static_cast<unsigned>(next));
        probe_fatal();
    }
#endif
}
#define IMAGE(label, ...) check_image(scene, __VA_ARGS__, (label), __LINE__)

// Offline only: the number of draw packets the last submission sent.
static void check_packet_count(size_t wanted, int line)
{
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    if (fixture::draws.size() != wanted) {
        std::printf("FAIL line %d: %u draw packets, expected %u\n", line,
            static_cast<unsigned>(fixture::draws.size()), static_cast<unsigned>(wanted));
        probe_fatal();
    }
#else
    (void)wanted;
    (void)line;
#endif
}
#define PACKET_COUNT(wanted) check_packet_count((wanted), __LINE__)

// Records the steps' commands between begin and end, submits and compares.
template <typename Record>
static void run(Scene &scene, const char *label, Record record,
    const std::vector<Step> &steps, int line)
{
    begin_commands(scene);
    record();
    end_commands(scene);
    submit(scene);
    check_image(scene, steps, label, line);
}

// ---------------------------------------------------------------------------
// The decomposition the ICD uses, against the definition, on random input.

static uint32_t random_state = 0x2f6e2b1;
static uint32_t random_below(uint32_t limit)
{
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state % limit;
}

static void test_boxes()
{
    unsigned most = 0;
    for (int round = 0; round < 40000; ++round) {
        const osvgpu_fragment_box scissor{static_cast<int32_t>(random_below(6)),
            static_cast<int32_t>(random_below(6)), static_cast<int32_t>(6 + random_below(14)),
            static_cast<int32_t>(6 + random_below(14))};
        const uint32_t count = random_below(osvgpu_max_discard_rectangles + 1);
        VkRect2D rects[osvgpu_max_discard_rectangles]{};
        for (uint32_t i = 0; i < count; ++i) {
            rects[i] = {{static_cast<int32_t>(random_below(28)) - 6,
                static_cast<int32_t>(random_below(28)) - 6},
                {random_below(16), random_below(16)}};
            // Extremes a static rectangle may hold.
            if (!random_below(50)) rects[i] = {{INT32_MIN, INT32_MIN}, {UINT32_MAX, UINT32_MAX}};
            if (!random_below(50)) rects[i] = {{INT32_MAX, 0}, {UINT32_MAX, UINT32_MAX}};
            if (!random_below(50)) rects[i] = {{0, 0}, {UINT32_MAX, UINT32_MAX}};
        }
        const VkDiscardRectangleModeEXT mode = random_below(2) ? INCLUSIVE : EXCLUSIVE;
        osvgpu_fragment_box boxes[osvgpu_max_fragment_boxes + 1];
        std::memset(boxes, 0x5a, sizeof(boxes));
        osvgpu_fragment_box out[osvgpu_max_fragment_boxes];
        const uint32_t written = osvgpu_discard_boxes(scissor, rects, count, mode, out);
        CHECK(written <= osvgpu_max_fragment_boxes);
        if (written > most) most = written;
        int hits[24][24]{};
        for (uint32_t i = 0; i < written; ++i) {
            CHECK(out[i].x0 >= scissor.x0 && out[i].x1 <= scissor.x1 && out[i].x0 < out[i].x1);
            CHECK(out[i].y0 >= scissor.y0 && out[i].y1 <= scissor.y1 && out[i].y0 < out[i].y1);
            for (int y = out[i].y0; y < out[i].y1; ++y)
                for (int x = out[i].x0; x < out[i].x1; ++x) ++hits[y][x];
        }
        Step step;
        step.box = {{scissor.x0, scissor.y0}, {static_cast<uint32_t>(scissor.x1 - scissor.x0),
            static_cast<uint32_t>(scissor.y1 - scissor.y0)}};
        step.test = true;
        step.mode = mode;
        step.rects.assign(rects, rects + count);
        for (int y = 0; y < 24; ++y)
            for (int x = 0; x < 24; ++x) CHECK(hits[y][x] == (passes(step, x, y) ? 1 : 0));
        // A test that cuts nothing leaves the scissor in one piece.
        bool all = true;
        for (int y = scissor.y0; y < scissor.y1; ++y)
            for (int x = scissor.x0; x < scissor.x1; ++x) all = all && passes(step, x, y);
        if (all) CHECK(written == 1);
    }
    const VkRect2D none{};
    osvgpu_fragment_box out[osvgpu_max_fragment_boxes];
    CHECK(!osvgpu_discard_boxes({4, 4, 4, 9}, &none, 1, EXCLUSIVE, out));
    CHECK(!osvgpu_discard_boxes({4, 9, 8, 9}, nullptr, 0, EXCLUSIVE, out));
    // No rectangle specified: the scissor in one piece, in both modes.
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        CHECK(osvgpu_discard_boxes({1, 2, 8, 9}, nullptr, 0, mode, out) == 1);
        CHECK(out[0].x0 == 1 && out[0].y0 == 2 && out[0].x1 == 8 && out[0].y1 == 9);
    }
    // One rectangle specified and empty: nothing is included.
    CHECK(!osvgpu_discard_boxes({0, 0, 8, 8}, &none, 1, INCLUSIVE, out));
    CHECK(osvgpu_discard_boxes({0, 0, 8, 8}, &none, 1, EXCLUSIVE, out) == 1);
    CHECK(most >= 8);
    std::printf("PASS boxes (40000 random cases, at most %u boxes)\n", most);
}

// ---------------------------------------------------------------------------

static const VkRect2D RA{{8, 6}, {20, 14}}, RB{{20, 12}, {28, 24}}, RC{{40, 2}, {18, 12}},
    RD{{2, 30}, {30, 15}};
static const VkRect2D FULL{{0, 0}, {WIDTH, HEIGHT}};

static VkPipelineDiscardRectangleStateCreateInfoEXT discard_info(
    VkDiscardRectangleModeEXT mode, uint32_t count, const VkRect2D *rects)
{
    VkPipelineDiscardRectangleStateCreateInfoEXT info{
        VK_STRUCTURE_TYPE_PIPELINE_DISCARD_RECTANGLE_STATE_CREATE_INFO_EXT};
    info.discardRectangleMode = mode;
    info.discardRectangleCount = count;
    info.pDiscardRectangles = rects;
    return info;
}

static VkPipelineColorWriteCreateInfoEXT color_info(const VkBool32 *enables)
{
    VkPipelineColorWriteCreateInfoEXT info{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_WRITE_CREATE_INFO_EXT};
    info.attachmentCount = 1;
    info.pColorWriteEnables = enables;
    return info;
}

// One pass: layer 0 everywhere through "plain", then layer 1 through
// "pipeline", so pixels that fail keep layer 0 and not just the clear color.
template <typename Before>
static void two_layers(Scene &scene, const char *label, VkPipeline plain, VkPipeline pipeline,
    Before before, Step second, int line)
{
    run(scene, label, [&] {
        begin_pass(scene);
        bind(scene, plain);
        draw(scene, 0);
        bind(scene, pipeline);
        before();
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(0), second}, line);
}
#define TWO_LAYERS(label, pipeline, before, second) \
    two_layers(scene, (label), plain, (pipeline), (before), (second), __LINE__)
static const auto nothing_before = [] {};

// Static state: pipelines carry the rectangles and the mode.
static void test_static(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const VkRect2D four[4] = {RA, RB, RC, RD};
    for (uint32_t count = 1; count <= 4; ++count) {
        for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
            const auto discard = discard_info(mode, count, four);
            PipelineOptions options;
            options.discard = &discard;
            TWO_LAYERS("static rectangles", pipeline_for(scene, options), nothing_before,
                discard_step(1, mode, {four, four + count}));
        }
    }
    // A count of zero leaves the test off, in either mode.
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        const auto discard = discard_info(mode, 0, nullptr);
        PipelineOptions options;
        options.discard = &discard;
        TWO_LAYERS("count zero", pipeline_for(scene, options), nothing_before, draw_step(1));
        PACKET_COUNT(2);
    }
    // Static rectangles may start below zero, end past any coordinate, be
    // empty or lie outside the target.
    const VkRect2D wild[4] = {{{-100, -50}, {110, 60}}, {{50, 40}, {UINT32_MAX, UINT32_MAX}},
        {{30, 20}, {0, 10}}, {{1000, 1000}, {5, 5}}};
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        const auto discard = discard_info(mode, 4, wild);
        PipelineOptions options;
        options.discard = &discard;
        TWO_LAYERS("wild static rectangles", pipeline_for(scene, options), nothing_before,
            discard_step(1, mode, {wild, wild + 4}));
    }
    // Exclusive over everything and inclusive over nothing: no packet.
    const VkRect2D whole = {{-1, -1}, {WIDTH + 2, HEIGHT + 2}};
    const auto all_out = discard_info(EXCLUSIVE, 1, &whole);
    PipelineOptions options;
    options.discard = &all_out;
    TWO_LAYERS("everything discarded", pipeline_for(scene, options), nothing_before,
        discard_step(1, EXCLUSIVE, {whole}));
    PACKET_COUNT(1);
    const auto none_in = discard_info(INCLUSIVE, 1, &wild[3]);
    options.discard = &none_in;
    TWO_LAYERS("nothing included", pipeline_for(scene, options), nothing_before,
        discard_step(1, INCLUSIVE, {wild[3]}));
    PACKET_COUNT(1);
    // Rectangles that miss the passing area do not split the draw.
    const auto outside = discard_info(EXCLUSIVE, 2, &wild[2]);
    options.discard = &outside;
    TWO_LAYERS("rectangles outside", pipeline_for(scene, options), nothing_before, draw_step(1));
    PACKET_COUNT(2);
    std::printf("PASS static\n");
}

// Dynamic rectangles, static mode and enable.
static void test_dynamic_rects(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const auto two = discard_info(EXCLUSIVE, 2, nullptr);
    PipelineOptions options;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT};
    options.discard = &two;
    const VkPipeline excluding = pipeline_for(scene, options);
    const auto included = discard_info(INCLUSIVE, 3, nullptr);
    options.discard = &included;
    const VkPipeline including = pipeline_for(scene, options);

    const VkRect2D ab[2] = {RA, RB};
    TWO_LAYERS("dynamic pair", excluding,
        [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 2, ab); },
        discard_step(1, EXCLUSIVE, {RA, RB}));

    // Several updates in one pass. Each draw takes the values current when it
    // is recorded; a partial update keeps the other rectangle.
    run(scene, "updates between draws", [&] {
        begin_pass(scene);
        // Set before the pipeline is bound.
        const VkRect2D first[2] = {FULL, RC};
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 2, first);
        bind(scene, excluding);
        draw(scene, 0);                                  // all but FULL: nothing
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &RA);
        draw(scene, 1);                                  // outside RA and RC
        vkCmdSetDiscardRectangleEXT(scene.cmd, 1, 1, &RD);
        VkRect2D scratch = RB;
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &scratch);
        scratch = FULL;                                  // the call copied it
        draw(scene, 2);                                  // outside RB and RD
        vkCmdEndRenderPass(scene.cmd);
        // The values outlive the pass.
        begin_pass(scene, true);
        draw(scene, 3);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(0, EXCLUSIVE, {FULL, RC}), discard_step(1, EXCLUSIVE, {RA, RC}),
        discard_step(2, EXCLUSIVE, {RB, RD}), discard_step(3, EXCLUSIVE, {RB, RD})},
        __LINE__);

    // A pipeline that uses three rectangles, set by two calls in any order.
    // The fourth, set but beyond the pipeline's count, takes no part.
    run(scene, "pipeline count", [&] {
        begin_pass(scene);
        bind(scene, including);
        const VkRect2D tail[2] = {RC, FULL};
        vkCmdSetDiscardRectangleEXT(scene.cmd, 2, 2, tail);
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 2, ab);
        draw(scene, 1);
        const VkRect2D empty{{4, 4}, {0, 0}};
        const VkRect2D empties[3] = {empty, empty, empty};
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 3, empties);
        draw(scene, 2);                                  // inside nothing
        vkCmdSetDiscardRectangleEXT(scene.cmd, 1, 1, &RD);
        draw(scene, 3);                                  // inside RD
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(1, INCLUSIVE, {RA, RB, RC}),
        discard_step(2, INCLUSIVE, {{{4, 4}, {0, 0}}, {{4, 4}, {0, 0}}, {{4, 4}, {0, 0}}}),
        discard_step(3, INCLUSIVE, {RD})}, __LINE__);

    // Without the structure, a dynamic-rectangle pipeline has no test.
    options.discard = nullptr;
    TWO_LAYERS("no structure, static enable", pipeline_for(scene, options), nothing_before,
        draw_step(1));
    std::printf("PASS dynamic-rects\n");
}

// vkCmdSetDiscardRectangleEnableEXT and vkCmdSetDiscardRectangleModeEXT.
static void test_enable_mode(Scene &scene)
{
    const VkRect2D ab[2] = {RA, RC};
    const auto stat = discard_info(EXCLUSIVE, 2, ab);
    PipelineOptions options;
    options.discard = &stat;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT};
    const VkPipeline enabled = pipeline_for(scene, options);
    run(scene, "enable between draws", [&] {
        begin_pass(scene);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_FALSE);
        bind(scene, enabled);
        draw(scene, 0);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        draw(scene, 1);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_FALSE);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        draw(scene, 2);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(0), discard_step(1, EXCLUSIVE, {RA, RC}),
        discard_step(2, EXCLUSIVE, {RA, RC})}, __LINE__);
    run(scene, "enable ends false", [&] {
        begin_pass(scene);
        bind(scene, enabled);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        draw(scene, 0);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_FALSE);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(0, EXCLUSIVE, {RA, RC}), draw_step(1)}, __LINE__);

    // The static mode of this pipeline's structure is ignored.
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT};
    const VkPipeline moded = pipeline_for(scene, options);
    run(scene, "mode between draws", [&] {
        begin_pass(scene);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, INCLUSIVE);
        bind(scene, moded);
        draw(scene, 0);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, EXCLUSIVE);
        draw(scene, 1);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, INCLUSIVE);
        draw(scene, 2);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(0, INCLUSIVE, {RA, RC}), discard_step(1, EXCLUSIVE, {RA, RC}),
        discard_step(2, INCLUSIVE, {RA, RC})}, __LINE__);
    run(scene, "mode ends exclusive", [&] {
        begin_pass(scene);
        bind(scene, moded);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, EXCLUSIVE);
        draw(scene, 0);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, INCLUSIVE);
        draw(scene, 1);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, EXCLUSIVE);
        draw(scene, 2);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(0, EXCLUSIVE, {RA, RC}), discard_step(1, INCLUSIVE, {RA, RC}),
        discard_step(2, EXCLUSIVE, {RA, RC})}, __LINE__);

    // All three dynamic.
    options.discard = nullptr;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT};
    // Without the structure every rectangle the device has takes part.
    const VkPipeline all_dynamic = pipeline_for(scene, options);
    const VkRect2D four[4] = {RA, RB, RC, RD};
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        run(scene, "all dynamic, no structure", [&] {
            begin_pass(scene);
            bind(scene, all_dynamic);
            vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 4, four);
            vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
            vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
            draw(scene, 1);
            vkCmdEndRenderPass(scene.cmd);
        }, {discard_step(1, mode, {RA, RB, RC, RD})}, __LINE__);
    }
    // Disabled: neither the mode nor any rectangle need be set.
    run(scene, "disabled needs nothing else", [&] {
        begin_pass(scene);
        bind(scene, all_dynamic);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_FALSE);
        draw(scene, 2);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(2)}, __LINE__);
    PACKET_COUNT(1);
    // Enable true over a static count of zero: no rectangle is specified, so
    // coverage is unaffected although the mode is inclusive.
    const auto zero = discard_info(INCLUSIVE, 0, nullptr);
    options.discard = &zero;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT};
    const VkPipeline none = pipeline_for(scene, options);
    run(scene, "inclusive with zero rectangles", [&] {
        begin_pass(scene);
        bind(scene, none);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_FALSE);
        draw(scene, 0);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(0), discard_step(1, INCLUSIVE, {})}, __LINE__);
    std::printf("PASS enable-mode\n");
}

// "If no discard rectangles are specified, the coverage mask is unaffected."
// A pipeline specifies as many rectangles as discardRectangleCount says (none
// without the structure and without dynamic rectangles). Every combination with
// the enable, the mode and dynamic rectangles, each in both modes.
static void test_zero_rectangles(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const VkDynamicState RECTANGLES = VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        ENABLE = VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT,
        MODE = VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT;
    // Never read: the count is zero, or the rectangles are dynamic.
    const VkRect2D *const unreadable = reinterpret_cast<const VkRect2D *>(uintptr_t{8});
    unsigned cases = 0;
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        for (int bits = 0; bits < 16; ++bits) {
            const bool structure = bits & 1, dynamic_rects = bits & 2,
                dynamic_enable = bits & 4, dynamic_mode = bits & 8;
            // Without the structure, dynamic rectangles make all four take part
            // once enabled (VUID-vkCmdDraw-rasterizerDiscardEnable-09236): not a
            // case of zero rectangles. And without the structure and a dynamic
            // mode there is no mode to vary.
            if (!structure && dynamic_rects && dynamic_enable) continue;
            if (!structure && !dynamic_mode && mode != EXCLUSIVE) continue;
            // The static mode is ignored while the state is dynamic.
            const auto zero = discard_info(
                dynamic_mode ? (mode == EXCLUSIVE ? INCLUSIVE : EXCLUSIVE) : mode, 0,
                bits & 8 ? unreadable : nullptr);
            PipelineOptions options;
            if (structure) options.discard = &zero;
            if (dynamic_rects) options.dynamic.push_back(RECTANGLES);
            if (dynamic_enable) options.dynamic.push_back(ENABLE);
            if (dynamic_mode) options.dynamic.push_back(MODE);
            const VkPipeline pipeline = pipeline_for(scene, options);
            TWO_LAYERS("zero rectangles", pipeline, [&] {
                if (dynamic_enable) vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
                if (dynamic_mode) vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
            }, discard_step(1, mode, {}));
            PACKET_COUNT(2);
            ++cases;
        }
    }
    // Rectangles that commands set beyond a pipeline's count of zero take no
    // part either.
    const VkRect2D four[4] = {RA, RB, RC, RD};
    const auto zero = discard_info(INCLUSIVE, 0, unreadable);
    PipelineOptions options;
    options.discard = &zero;
    options.dynamic = {RECTANGLES, ENABLE, MODE};
    const VkPipeline pipeline = pipeline_for(scene, options);
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        TWO_LAYERS("rectangles beyond a count of zero", pipeline, [&] {
            vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 4, four);
            vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
            vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
        }, discard_step(1, mode, {}));
        PACKET_COUNT(2);
    }
    // Zero rectangles is not "rectangles that include nothing": one specified
    // rectangle that is empty or entirely outside discards everything in
    // inclusive mode, static and dynamic, and nothing in exclusive mode.
    const VkRect2D nowhere[] = {{{0, 0}, {0, 0}}, {{5, 5}, {0, 7}}, {{5, 5}, {7, 0}},
        {{WIDTH, 0}, {10, 10}}, {{0, HEIGHT}, {10, 10}}, {{1000, 1000}, {5, 5}},
        {{INT32_MAX, INT32_MAX}, {0, 0}}};
    const auto one_dynamic = discard_info(INCLUSIVE, 1, unreadable);
    options.discard = &one_dynamic;
    const VkPipeline one = pipeline_for(scene, options);
    for (const VkRect2D &rect : nowhere) {
        for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
            TWO_LAYERS("one dynamic rectangle that covers nothing", one, [&] {
                vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &rect);
                vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
                vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
            }, discard_step(1, mode, {rect}));
            PACKET_COUNT(mode == INCLUSIVE ? 1 : 2);
            const auto stat = discard_info(mode, 1, &rect);
            PipelineOptions fixed;
            fixed.discard = &stat;
            TWO_LAYERS("one static rectangle that covers nothing", pipeline_for(scene, fixed),
                nothing_before, discard_step(1, mode, {rect}));
            PACKET_COUNT(mode == INCLUSIVE ? 1 : 2);
        }
    }
    // 32, less 4 without the structure that make four rectangles take part and
    // 3 without a mode to vary.
    CHECK(cases == 25);
    std::printf("PASS zero-rectangles (%u pipeline combinations)\n", cases);
}

// Every kind of value vkCmdSetDiscardRectangleEXT accepts, at the maximum count
// and in each slot, and the empty and degenerate scissors that meet them.
static void test_rectangle_edges(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const auto four_dynamic = discard_info(EXCLUSIVE, 4, nullptr);
    PipelineOptions options;
    options.discard = &four_dynamic;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT, VK_DYNAMIC_STATE_SCISSOR};
    const VkPipeline pipeline = pipeline_for(scene, options);
    const VkRect2D empty{{9, 9}, {0, 0}};
    const uint32_t most = INT32_MAX;
    struct Set { const char *name; VkRect2D r[4]; };
    const Set sets[] = {
        {"all four empty", {empty, {{0, 0}, {0, HEIGHT}}, {{0, 0}, {WIDTH, 0}}, empty}},
        {"all four outside", {{{WIDTH, 0}, {8, 8}}, {{0, HEIGHT}, {8, 8}},
            {{WIDTH, HEIGHT}, {1, 1}}, {{100000, 100000}, {64, 48}}}},
        {"across the far edges", {{{60, 44}, {100, 100}}, {{63, 0}, {2, 3}},
            {{0, 47}, {3, 2}}, {{32, 40}, {1000, 8}}}},
        {"single pixels in the corners", {{{0, 0}, {1, 1}}, {{63, 0}, {1, 1}},
            {{0, 47}, {1, 1}}, {{63, 47}, {1, 1}}}},
        {"largest offsets", {{{INT32_MAX, 0}, {0, HEIGHT}}, {{0, INT32_MAX}, {WIDTH, 0}},
            {{INT32_MAX - 1, INT32_MAX - 1}, {1, 1}}, {{10, 10}, {5, 5}}}},
        {"largest extents", {{{0, 40}, {most, 1}}, {{50, 0}, {1, most}},
            {{63, 47}, {most - 63, most - 47}}, empty}},
        {"the whole target and more", {{{0, 0}, {most, most}}, empty, empty, empty}},
        {"identical", {RA, RA, RA, RA}},
        {"nested", {{{4, 4}, {40, 30}}, {{8, 8}, {30, 20}}, {{12, 12}, {20, 10}},
            {{16, 16}, {4, 2}}}},
        {"touching", {{{0, 0}, {16, 12}}, {{16, 0}, {16, 12}}, {{16, 12}, {16, 12}},
            {{0, 12}, {16, 12}}}},
        {"a grid that makes many boxes", {{{4, 4}, {40, 4}}, {{4, 20}, {40, 4}},
            {{10, 0}, {4, HEIGHT}}, {{30, 0}, {4, HEIGHT}}}},
    };
    for (const Set &set : sets) {
        for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
            TWO_LAYERS(set.name, pipeline, [&] {
                vkCmdSetScissor(scene.cmd, 0, 1, &FULL);
                vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 4, set.r);
                vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
            }, discard_step(1, mode, {set.r, set.r + 4}));
        }
    }
    // One rectangle at a time into each slot, from the last to the first: the
    // largest firstDiscardRectangle the command accepts with a count of one.
    const VkRect2D four[4] = {RA, RB, RC, RD};
    TWO_LAYERS("slot by slot", pipeline, [&] {
        vkCmdSetScissor(scene.cmd, 0, 1, &FULL);
        for (uint32_t slot = 4; slot--;)
            vkCmdSetDiscardRectangleEXT(scene.cmd, slot, 1, &four[slot]);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, INCLUSIVE);
    }, discard_step(1, INCLUSIVE, {RA, RB, RC, RD}));
    // Empty scissors and one beyond the target: nothing is drawn, whatever the
    // rectangles include, and nothing is sent. Then a pipeline with a partial
    // component mask over the same scissors.
    PipelineOptions masked = options;
    masked.write_mask = VK_COLOR_COMPONENT_R_BIT;
    const VkPipeline masked_pipeline = pipeline_for(scene, masked);
    const VkRect2D scissors[] = {{{10, 10}, {0, 5}}, {{10, 10}, {5, 0}},
        {{WIDTH, 0}, {10, 10}}, {{100, 100}, {20, 20}}};
    const VkRect2D all[4] = {FULL, FULL, FULL, FULL};
    for (const VkRect2D &scissor : scissors) {
        for (VkPipeline chosen : {pipeline, masked_pipeline}) {
            Step second = discard_step(1, INCLUSIVE, {FULL, FULL, FULL, FULL});
            second.box = scissor;
            TWO_LAYERS("empty scissor", chosen, [&] {
                vkCmdSetScissor(scene.cmd, 0, 1, &scissor);
                vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 4, all);
                vkCmdSetDiscardRectangleModeEXT(scene.cmd, INCLUSIVE);
            }, second);
            PACKET_COUNT(1);
        }
    }
    std::printf("PASS rectangle-edges\n");
}

// Viewports smaller than the target and away from its corner: the draw covers
// the viewport, restrictions apply inside it, and nothing outside changes.
static void test_viewport(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const VkRect2D viewports[] = {{{8, 4}, {40, 32}}, {{30, 20}, {34, 28}}, {{0, 0}, {16, 12}}};
    const VkRect2D rects[2] = {{{4, 2}, {20, 16}}, {{36, 24}, {24, 20}}};
    for (const VkRect2D &viewport : viewports) {
        for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
            for (uint32_t mask : {15u, 6u}) {
                const auto discard = discard_info(mode, 2, rects);
                PipelineOptions options;
                options.discard = &discard;
                options.write_mask = mask;
                options.viewport = {static_cast<float>(viewport.offset.x),
                    static_cast<float>(viewport.offset.y),
                    static_cast<float>(viewport.extent.width),
                    static_cast<float>(viewport.extent.height), 0, 1};
                Step second = discard_step(1, mode, {rects[0], rects[1]});
                second.viewport = viewport;
                second.channels = mask;
                TWO_LAYERS("viewport", pipeline_for(scene, options), nothing_before, second);
            }
        }
    }
    // Seven dynamic states in one pipeline, the most this profile accepts:
    // viewport, scissor and the five states of the three extensions.
    const auto two = discard_info(EXCLUSIVE, 2, nullptr);
    PipelineOptions options;
    options.discard = &two;
    options.write_mask = 11;
    options.dynamic = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT,
        VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    const VkPipeline all = pipeline_for(scene, options);
    const VkBool32 on = VK_TRUE;
    const VkSampleMask one = 1u;
    const VkViewport moved{8, 4, 40, 32, 0, 1};
    Step second = discard_step(1, EXCLUSIVE, {rects[0], rects[1]});
    second.viewport = viewports[0];
    second.channels = 11;
    TWO_LAYERS("seven dynamic states", all, [&] {
        vkCmdSetViewport(scene.cmd, 0, 1, &moved);
        vkCmdSetScissor(scene.cmd, 0, 1, &FULL);
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 2, rects);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, EXCLUSIVE);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &one);
    }, second);
    std::printf("PASS viewport\n");
}

// vkCmdSetColorWriteEnableEXT and the pipeline structure.
static void test_color_write(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const VkBool32 on = VK_TRUE, off = VK_FALSE;
    auto color = color_info(&off);
    PipelineOptions options;
    options.color = &color;
    TWO_LAYERS("static disabled", pipeline_for(scene, options), nothing_before,
        masked_step(1, 0));
    PACKET_COUNT(2);
    color = color_info(&on);
    TWO_LAYERS("static enabled", pipeline_for(scene, options), nothing_before, draw_step(1));
    // The static array is ignored while the state is dynamic.
    color = color_info(&off);
    options.dynamic = {VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT};
    const VkPipeline dynamic = pipeline_for(scene, options);
    options.color = nullptr;
    const VkPipeline dynamic_bare = pipeline_for(scene, options);
    for (VkPipeline pipeline : {dynamic, dynamic_bare}) {
        run(scene, "dynamic enable between draws", [&] {
            begin_pass(scene);
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
            bind(scene, pipeline);
            draw(scene, 0);
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
            draw(scene, 1);
            VkBool32 scratch = VK_TRUE;
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &scratch);
            scratch = VK_FALSE; // the call copied it
            const Step green = clear_step(RA, 0, 255, 0);
            clear_attachment(scene, green);
            draw(scene, 2);
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
            draw(scene, 3);
            // Attachment clears are not color writes of the pipeline.
            const Step blue = clear_step(RC, 0, 0, 255);
            clear_attachment(scene, blue);
            vkCmdEndRenderPass(scene.cmd);
        }, {draw_step(0), masked_step(1, 0), clear_step(RA, 0, 255, 0), draw_step(2),
            masked_step(3, 0), clear_step(RC, 0, 0, 255)}, __LINE__);
    }
    // With writes disabled for the whole pass the load operation still clears.
    run(scene, "disabled keeps the load clear", [&] {
        begin_pass(scene);
        bind(scene, plain);
        draw(scene, 3);
        vkCmdEndRenderPass(scene.cmd);
        begin_pass(scene);
        bind(scene, dynamic);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(3), clear_step(FULL, 255, 0, 255), masked_step(1, 0)}, __LINE__);
    std::printf("PASS color-write\n");
}

// A color whose four bytes differ from everything a layer writes: red and green
// of a draw are at most 127, blue at most 128, and alpha is 255.
static const Step sentinel = clear_step({{0, 0}, {WIDTH, HEIGHT}}, 200, 210, 150);

static Step sentinel_step()
{
    Step step = sentinel;
    step.color[3] = 37;
    return step;
}

// All sixteen colorWriteMask values over destination channels that differ from
// the fragment's: each written channel must change and each other one must not.
static void check_static_write_masks(Scene &scene)
{
    for (uint32_t mask = 0; mask < 16; ++mask) {
        PipelineOptions options;
        options.write_mask = mask;
        const VkPipeline pipeline = pipeline_for(scene, options);
        const Step under = sentinel_step();
        run(scene, "static colorWriteMask", [&] {
            begin_pass(scene);
            clear_attachment(scene, under);
            bind(scene, pipeline);
            draw(scene, 1);
            vkCmdEndRenderPass(scene.cmd);
        }, {under, masked_step(1, mask)}, __LINE__);
        PACKET_COUNT(1);
    }
    // Successive draws with different masks over the same pixels, kept across
    // passes; the last draw covers part of what the earlier ones left.
    PipelineOptions options;
    options.write_mask = VK_COLOR_COMPONENT_R_BIT;
    const VkPipeline red = pipeline_for(scene, options);
    options.write_mask = VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    const VkPipeline blue_alpha = pipeline_for(scene, options);
    options.write_mask = 15;
    options.scissor = {{5, 7}, {33, 22}};
    const VkPipeline part = pipeline_for(scene, options);
    const Step under = sentinel_step();
    Step last = masked_step(3, 15);
    last.box = options.scissor;
    run(scene, "masked draws accumulate", [&] {
        begin_pass(scene);
        clear_attachment(scene, under);
        bind(scene, red);
        draw(scene, 0);
        bind(scene, blue_alpha);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
        begin_pass(scene, true);
        bind(scene, blue_alpha);
        draw(scene, 2);
        bind(scene, part);
        draw(scene, 3);
        vkCmdEndRenderPass(scene.cmd);
    }, {under, masked_step(0, 1), masked_step(1, 12), masked_step(2, 12), last}, __LINE__);
    // Nothing is consumed by a submission.
    submit(scene);
    check_image(scene, {under, masked_step(0, 1), masked_step(1, 12), masked_step(2, 12), last},
        "masked resubmitted", __LINE__);
}

// colorWriteMask together with color write enable, discard rectangles (several
// boxes for one draw), a smaller scissor and the sample mask.
static void test_color_mask(Scene &scene)
{
    const VkBool32 on = VK_TRUE, off = VK_FALSE;
    check_static_write_masks(scene);
    for (const uint32_t mask : {1u, 2u, 4u, 8u, 5u, 10u, 14u, 0u}) {
        // Static enable, true and false, over a partial mask.
        for (const VkBool32 enable : {on, off}) {
            const auto color = color_info(&enable);
            PipelineOptions options;
            options.color = &color;
            options.write_mask = mask;
            const VkPipeline pipeline = pipeline_for(scene, options);
            const Step under = sentinel_step();
            run(scene, "static enable and mask", [&] {
                begin_pass(scene);
                clear_attachment(scene, under);
                bind(scene, pipeline);
                draw(scene, 1);
                vkCmdEndRenderPass(scene.cmd);
            }, {under, masked_step(1, enable ? mask : 0u)}, __LINE__);
        }
        PipelineOptions options;
        options.write_mask = mask;
        options.dynamic = {VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT};
        const VkPipeline pipeline = pipeline_for(scene, options);
        const Step under = sentinel_step();
        run(scene, "dynamic enable and mask", [&] {
            begin_pass(scene);
            clear_attachment(scene, under);
            bind(scene, pipeline);
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
            draw(scene, 0);
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
            draw(scene, 1);
            vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
            draw(scene, 2);
            vkCmdEndRenderPass(scene.cmd);
        }, {under, masked_step(0, 0), masked_step(1, mask), masked_step(2, 0)}, __LINE__);
        PACKET_COUNT(3);
    }
    // Several boxes of one draw, cut by a scissor with odd edges.
    const VkRect2D ab[2] = {RA, RB};
    for (VkDiscardRectangleModeEXT mode : {EXCLUSIVE, INCLUSIVE}) {
        const auto discard = discard_info(mode, 2, ab);
        PipelineOptions options;
        options.discard = &discard;
        options.write_mask = VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_A_BIT;
        options.scissor = {{3, 5}, {41, 29}};
        const VkPipeline pipeline = pipeline_for(scene, options);
        const Step under = sentinel_step();
        Step second = discard_step(1, mode, {RA, RB});
        second.box = options.scissor;
        second.channels = options.write_mask;
        run(scene, "mask over discard boxes", [&] {
            begin_pass(scene);
            clear_attachment(scene, under);
            bind(scene, pipeline);
            draw(scene, 1);
            vkCmdEndRenderPass(scene.cmd);
        }, {under, second}, __LINE__);
    }
    // No coverage wins over any mask.
    const VkSampleMask none = 0u;
    PipelineOptions options;
    options.write_mask = VK_COLOR_COMPONENT_R_BIT;
    options.sample_mask = &none;
    const VkPipeline uncovered = pipeline_for(scene, options);
    const Step under = sentinel_step();
    run(scene, "mask and no coverage", [&] {
        begin_pass(scene);
        clear_attachment(scene, under);
        bind(scene, uncovered);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {under, hidden_step(1)}, __LINE__);
    PACKET_COUNT(0);
    // A mask with unknown bits is invalid.
    VkPipeline refused = VK_NULL_HANDLE;
    PipelineOptions bad;
    bad.write_mask = 16;
    CHECK(try_pipeline(scene, bad, &refused) != VK_SUCCESS && !refused);
    std::printf("POLICY colorWriteMask 16 refused\n");
    std::printf("PASS color-mask\n");
}

// Core 1.0: a static sample mask and every colorWriteMask on a device with no
// extension.
static void test_core_mask(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    const VkSampleMask values[] = {1u, ~0u, 0u, 0xfffffffeu};
    for (const VkSampleMask value : values) {
        PipelineOptions options;
        options.sample_mask = &value;
        TWO_LAYERS("static sample mask", pipeline_for(scene, options), nothing_before,
            (value & 1) ? draw_step(1) : hidden_step(1));
        PACKET_COUNT((value & 1) ? 2 : 1);
    }
    check_static_write_masks(scene);
    std::printf("PASS core-mask\n");
}

// vkCmdSetSampleMaskEXT.
static void test_sample_mask(Scene &scene)
{
    const VkPipeline plain = pipeline_for(scene, {});
    PipelineOptions options;
    options.dynamic = {VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    const VkSampleMask ignored = 0;
    // The static mask is ignored while the state is dynamic.
    options.sample_mask = &ignored;
    const VkPipeline dynamic = pipeline_for(scene, options);
    const VkSampleMask all = ~0u, one = 1u, none = 0u, others = 0xfffffffeu;
    run(scene, "sample mask between draws", [&] {
        begin_pass(scene);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &all);
        bind(scene, dynamic);
        draw(scene, 0);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &none);
        draw(scene, 1);
        VkSampleMask scratch = one;
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &scratch);
        scratch = 0; // the call copied it
        const Step green = clear_step(RB, 0, 255, 0);
        clear_attachment(scene, green);
        draw(scene, 2);
        // More samples than the pipeline has: only the first bit counts.
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_4_BIT, &others);
        draw(scene, 3);
        const Step blue = clear_step(RC, 0, 0, 255);
        clear_attachment(scene, blue);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(0), hidden_step(1), clear_step(RB, 0, 255, 0), draw_step(2),
        hidden_step(3), clear_step(RC, 0, 0, 255)}, __LINE__);
    run(scene, "sample mask ends set", [&] {
        begin_pass(scene);
        bind(scene, dynamic);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &none);
        draw(scene, 0);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &one);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {hidden_step(0), draw_step(1)}, __LINE__);
    PACKET_COUNT(1);
    // 64 samples: two words.
    const VkSampleMask two[2] = {1u, 0u};
    TWO_LAYERS("two words", dynamic,
        [&] { vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_64_BIT, two); }, draw_step(1));
    // Every sample count the command accepts. The pipeline has one sample, so
    // bit 0 of the first word alone decides coverage.
    const VkSampleMask patterns[] = {0u, 1u, ~0u, 0xfffffffeu, 0x80000000u, 0x80000001u, 2u};
    const VkSampleCountFlagBits counts[] = {VK_SAMPLE_COUNT_1_BIT, VK_SAMPLE_COUNT_2_BIT,
        VK_SAMPLE_COUNT_4_BIT, VK_SAMPLE_COUNT_8_BIT, VK_SAMPLE_COUNT_16_BIT,
        VK_SAMPLE_COUNT_32_BIT, VK_SAMPLE_COUNT_64_BIT};
    for (const VkSampleCountFlagBits samples : counts) {
        for (const VkSampleMask value : patterns) {
            // The second word of 64 samples says the opposite and never counts.
            const VkSampleMask words[2] = {value, (value & 1u) ? 0u : ~0u};
            TWO_LAYERS("sample counts", dynamic,
                [&] { vkCmdSetSampleMaskEXT(scene.cmd, samples, words); },
                (value & 1u) ? draw_step(1) : hidden_step(1));
            PACKET_COUNT((value & 1u) ? 2 : 1);
        }
    }
    std::printf("PASS sample-mask\n");
}

static VkRect2D intersect(VkRect2D a, VkRect2D b)
{
    const int x0 = std::max(a.offset.x, b.offset.x), y0 = std::max(a.offset.y, b.offset.y);
    const int x1 = std::min<int>(a.offset.x + a.extent.width, b.offset.x + b.extent.width);
    const int y1 = std::min<int>(a.offset.y + a.extent.height, b.offset.y + b.extent.height);
    return {{x0, y0}, {static_cast<uint32_t>(std::max(x1 - x0, 0)),
        static_cast<uint32_t>(std::max(y1 - y0, 0))}};
}

// The restrictions together with scissor, render area, load operations,
// attachment clears, indexed and instanced draws.
static void test_interplay(Scene &scene)
{
    const VkBool32 on = VK_TRUE, off = VK_FALSE;
    const VkSampleMask one = 1u, none = 0u;
    PipelineOptions options;
    options.dynamic = {VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT,
        VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    const auto two = discard_info(EXCLUSIVE, 2, nullptr);
    options.discard = &two;
    const VkPipeline pipeline = pipeline_for(scene, options);
    const VkRect2D ab[2] = {{{10, 8}, {16, 12}}, {{30, 20}, {20, 10}}};
    const auto set_all = [&](VkDiscardRectangleModeEXT mode) {
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 2, ab);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &one);
    };

    // Scissor and discard rectangles cut each other; several scissor updates
    // within one pass.
    const VkRect2D scissors[3] = {{{4, 4}, {30, 20}}, {{20, 10}, {40, 30}}, {{12, 10}, {8, 6}}};
    Step first = discard_step(0, EXCLUSIVE, {ab[0], ab[1]});
    first.box = scissors[0];
    Step second = discard_step(1, EXCLUSIVE, {ab[0], ab[1]});
    second.box = scissors[1];
    Step third = discard_step(2, EXCLUSIVE, {ab[0], ab[1]});
    third.box = scissors[2]; // inside a discarded rectangle
    Step fourth = discard_step(3, INCLUSIVE, {ab[0], ab[1]});
    fourth.box = scissors[1];
    run(scene, "scissor updates", [&] {
        begin_pass(scene);
        set_all(EXCLUSIVE);
        bind(scene, pipeline);
        vkCmdSetScissor(scene.cmd, 0, 1, &scissors[0]);
        draw(scene, 0);
        vkCmdSetScissor(scene.cmd, 0, 1, &scissors[1]);
        draw(scene, 1);
        vkCmdSetScissor(scene.cmd, 0, 1, &scissors[2]);
        draw(scene, 2);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, INCLUSIVE);
        vkCmdSetScissor(scene.cmd, 0, 1, &scissors[1]);
        draw(scene, 3);
        vkCmdEndRenderPass(scene.cmd);
    }, {first, second, third, fourth}, __LINE__);

    // A render area smaller than the target; the second pass loads what the
    // first drew. The application has to keep rendering inside the render area,
    // so the scissor is set to the intersection.
    const VkRect2D area{{14, 6}, {34, 26}};
    const VkRect2D confined = intersect(area, scissors[1]);
    Step bounded = discard_step(2, EXCLUSIVE, {ab[0], ab[1]});
    bounded.box = confined;
    Step clear_inside = clear_step({{16, 8}, {6, 6}}, 0, 255, 0);
    // Writes no channel, but runs: its packets tile the same pixels.
    Step disabled = bounded;
    disabled.layer = 3;
    disabled.channels = 0;
    run(scene, "render area and load", [&] {
        begin_pass(scene);
        set_all(EXCLUSIVE);
        bind(scene, pipeline);
        vkCmdSetScissor(scene.cmd, 0, 1, &FULL);
        draw(scene, 0);
        vkCmdEndRenderPass(scene.cmd);
        begin_pass(scene, true, area);
        vkCmdSetScissor(scene.cmd, 0, 1, &confined);
        draw(scene, 2);
        // Inside a discarded rectangle: clears are not tested.
        clear_attachment(scene, clear_inside);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
        draw(scene, 3);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &none);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(0, EXCLUSIVE, {ab[0], ab[1]}), bounded, clear_inside, disabled,
        hidden_step(1)}, __LINE__);

    // Indexed and instanced draws are split the same way.
    Step indexed = discard_step(1, INCLUSIVE, {ab[0], ab[1]});
    indexed.instances = 3;
    Step plain_indexed = discard_step(2, EXCLUSIVE, {ab[0], ab[1]});
    run(scene, "indexed", [&] {
        begin_pass(scene);
        set_all(INCLUSIVE);
        bind(scene, pipeline);
        vkCmdSetScissor(scene.cmd, 0, 1, &FULL);
        vkCmdBindIndexBuffer(scene.cmd, scene.indices.buffer, 0, VK_INDEX_TYPE_UINT16);
        vkCmdDrawIndexed(scene.cmd, LAYER_VERTICES, 3, 0, LAYER_VERTICES, 0);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, EXCLUSIVE);
        vkCmdDrawIndexed(scene.cmd, LAYER_VERTICES, 1, 2 * LAYER_VERTICES, 0, 0);
        vkCmdEndRenderPass(scene.cmd);
    }, {indexed, plain_indexed}, __LINE__);

    // The same command buffer again: nothing is consumed by a submission.
    submit(scene);
    check_image(scene, {indexed, plain_indexed}, "resubmitted", __LINE__);
    std::printf("PASS interplay\n");
}

static VkCommandBuffer state_secondary(Scene &scene)
{
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = scene.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_SECONDARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer secondary = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(device, &allocate, &secondary));
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.pInheritanceInfo = &inheritance;
    OK(vkBeginCommandBuffer(secondary, &begin));
    // State a secondary sets is not inherited by the primary.
    const VkBool32 off = VK_FALSE;
    vkCmdSetColorWriteEnableEXT(secondary, 1, &off);
    vkCmdSetDiscardRectangleEnableEXT(secondary, VK_FALSE);
    OK(vkEndCommandBuffer(secondary));
    return secondary;
}

// How long dynamic values last: they survive rebinding a pipeline that keeps
// them dynamic, and are set anew after a pipeline that fixes them or after
// vkCmdExecuteCommands.
static void test_state(Scene &scene)
{
    const VkBool32 on = VK_TRUE, off = VK_FALSE;
    const VkSampleMask one = 1u, none = 0u;
    PipelineOptions options;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT,
        VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    const auto one_rect = discard_info(EXCLUSIVE, 1, nullptr);
    options.discard = &one_rect;
    const VkPipeline a = pipeline_for(scene, options);
    const VkPipeline a2 = pipeline_for(scene, options);
    const VkRect2D fixed_rect = RD;
    const auto fixed_discard = discard_info(INCLUSIVE, 1, &fixed_rect);
    const auto fixed_color = color_info(&on);
    PipelineOptions fixed_options;
    fixed_options.discard = &fixed_discard;
    fixed_options.color = &fixed_color;
    const VkPipeline fixed = pipeline_for(scene, fixed_options);
    const VkCommandBuffer secondary = state_secondary(scene);

    const auto set_all = [&](const VkRect2D &rect, VkDiscardRectangleModeEXT mode) {
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &rect);
        vkCmdSetDiscardRectangleModeEXT(scene.cmd, mode);
        vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &one);
    };
    run(scene, "state lifetimes", [&] {
        begin_pass(scene);
        set_all(RA, EXCLUSIVE);
        bind(scene, a);
        draw(scene, 0);
        bind(scene, a2);                       // still dynamic: values stay
        draw(scene, 1);
        bind(scene, fixed);                    // its static values apply
        draw(scene, 2);
        bind(scene, a);
        set_all(RB, EXCLUSIVE);                // everything again
        draw(scene, 3);
        vkCmdEndRenderPass(scene.cmd);
        vkCmdExecuteCommands(scene.cmd, 1, &secondary);
        begin_pass(scene, true);
        bind(scene, a);                        // bindings and state again
        set_all(RC, INCLUSIVE);
        draw(scene, 0);
        vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &off);
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &none);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(0, EXCLUSIVE, {RA}), discard_step(1, EXCLUSIVE, {RA}),
        discard_step(2, INCLUSIVE, {RD}), discard_step(3, EXCLUSIVE, {RB}),
        discard_step(0, INCLUSIVE, {RC}), hidden_step(1)}, __LINE__);
    // vkCmdSetColorWriteEnableEXT false and the sample mask were both applied to
    // the last draw above; the sample mask alone decides that nothing is sent.
    // Nothing is left over from the previous recording of this buffer.
    run(scene, "next recording", [&] {
        begin_pass(scene);
        bind(scene, fixed);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {discard_step(1, INCLUSIVE, {RD})}, __LINE__);
    std::printf("PASS state\n");
}

// A recording that breaks a rule the driver must not guess its way around.
template <typename Record>
static void rejected(Scene &scene, const char *label, Record record, int line)
{
    begin_commands(scene);
    record();
    const VkResult result = vkEndCommandBuffer(scene.cmd);
    if (result == VK_SUCCESS) {
        std::printf("FAIL line %d (%s): recording succeeded\n", line, label);
        probe_fatal();
    }
}
#define REJECTED(label, ...) rejected(scene, (label), __VA_ARGS__, __LINE__)

// Each rejected case breaks a valid usage rule. The specification requires no
// result for it, so these lines prove only this driver's policy: it fails the
// command buffer and never runs a draw with a value it was not given.
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
static void test_create_chains(Scene &scene)
{
    const auto unknown_type = static_cast<VkStructureType>(0x7fff0000);
    VkBaseInStructure pipeline_tail{unknown_type, nullptr};
    VkBaseInStructure blend_tail{unknown_type, nullptr};
    auto discard = discard_info(INCLUSIVE, 1, &RA);
    const VkBool32 off = VK_FALSE;
    auto color = color_info(&off);
    discard.pNext = &pipeline_tail;
    color.pNext = &blend_tail;
    VkBaseInStructure pipeline_head{unknown_type,
        reinterpret_cast<const VkBaseInStructure *>(&discard)};
    VkBaseInStructure blend_head{unknown_type,
        reinterpret_cast<const VkBaseInStructure *>(&color)};
    PipelineOptions options;
    options.discard = &pipeline_head;
    options.color = &blend_head;
    const auto create = [&](VkResult expected) {
        VkPipeline pipeline = VK_NULL_HANDLE;
        CHECK(try_pipeline(scene, options, &pipeline) == expected);
        CHECK((pipeline != VK_NULL_HANDLE) == (expected == VK_SUCCESS));
        if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    };

    create(VK_SUCCESS);
    // Invalid recognized values must still be seen past the unknown heads.
    discard.discardRectangleMode = VK_DISCARD_RECTANGLE_MODE_MAX_ENUM_EXT;
    create(VK_ERROR_FEATURE_NOT_PRESENT);
    discard.discardRectangleMode = INCLUSIVE;
    color.attachmentCount = 0;
    create(VK_ERROR_FEATURE_NOT_PRESENT);
    color.attachmentCount = 1;

    pipeline_tail.pNext = &pipeline_head;
    create(VK_ERROR_FEATURE_NOT_PRESENT);
    pipeline_tail.pNext = nullptr;
    blend_tail.pNext = &blend_head;
    create(VK_ERROR_FEATURE_NOT_PRESENT);
    std::puts("PASS create-chains: unknown heads and tails skipped, recognized nodes validated, loops refused on both chains");
}
#endif

static void test_rejections(Scene &scene)
{
    const VkBool32 on = VK_TRUE;
    const VkSampleMask one = 1u;
    const auto two = discard_info(EXCLUSIVE, 2, nullptr);
    PipelineOptions options;
    options.dynamic = {VK_DYNAMIC_STATE_DISCARD_RECTANGLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_ENABLE_EXT,
        VK_DYNAMIC_STATE_DISCARD_RECTANGLE_MODE_EXT,
        VK_DYNAMIC_STATE_COLOR_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    options.discard = &two;
    const VkPipeline pipeline = pipeline_for(scene, options);
    const VkPipeline fixed = pipeline_for(scene, {});
    const VkRect2D ab[2] = {RA, RB};
    const VkCommandBuffer secondary = state_secondary(scene);
    // Everything but the one value named by "skip".
    const auto set_but = [&](int skip) {
        if (skip != 0) vkCmdSetDiscardRectangleEXT(scene.cmd, 0, skip == 5 ? 1 : 2, ab);
        if (skip != 1) vkCmdSetDiscardRectangleEnableEXT(scene.cmd, VK_TRUE);
        if (skip != 2) vkCmdSetDiscardRectangleModeEXT(scene.cmd, EXCLUSIVE);
        if (skip != 3) vkCmdSetColorWriteEnableEXT(scene.cmd, 1, &on);
        if (skip != 4) vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &one);
    };
    const auto complete = [&] {
        begin_pass(scene);
        bind(scene, pipeline);
        set_but(-1);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    };
    run(scene, "complete", complete, {discard_step(1, EXCLUSIVE, {RA, RB})}, __LINE__);
    for (int skip = 0; skip <= 5; ++skip) {
        REJECTED("value not set", [&] {
            begin_pass(scene);
            bind(scene, pipeline);
            set_but(skip);
            draw(scene, 1);
            vkCmdEndRenderPass(scene.cmd);
        });
    }
    REJECTED("values from before a static pipeline", [&] {
        begin_pass(scene);
        set_but(-1);
        bind(scene, fixed);
        bind(scene, pipeline);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    });
    REJECTED("values from before vkCmdExecuteCommands", [&] {
        set_but(-1);
        vkCmdExecuteCommands(scene.cmd, 1, &secondary);
        begin_pass(scene);
        bind(scene, pipeline);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    });
    // Arguments the valid usage rules forbid.
    const VkRect2D five[5] = {RA, RA, RA, RA, RA};
    REJECTED("five rectangles", [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 5, five); });
    REJECTED("range past the end", [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 3, 2, five); });
    REJECTED("no rectangle", [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 0, five); });
    REJECTED("no rectangle at the end",
        [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 4, 0, five); });
    REJECTED("first that overflows the sum",
        [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, UINT32_MAX, 2, five); });
    REJECTED("no sample mask", [&] { vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT,
        nullptr); });
    REJECTED("no sample count", [&] { vkCmdSetSampleMaskEXT(scene.cmd,
        static_cast<VkSampleCountFlagBits>(0), &one); });
    REJECTED("two sample counts", [&] { vkCmdSetSampleMaskEXT(scene.cmd,
        static_cast<VkSampleCountFlagBits>(3), &one); });
    const VkRect2D negative{{-1, 0}, {4, 4}};
    REJECTED("negative offset", [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &negative); });
    const VkRect2D overflow{{1, 0}, {INT32_MAX, 4}};
    REJECTED("overflow", [&] { vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &overflow); });
    REJECTED("bad boolean", [&] { vkCmdSetDiscardRectangleEnableEXT(scene.cmd, 2); });
    REJECTED("bad mode", [&] { vkCmdSetDiscardRectangleModeEXT(scene.cmd,
        static_cast<VkDiscardRectangleModeEXT>(1000)); });
    const VkBool32 pair[2] = {VK_TRUE, VK_TRUE};
    REJECTED("more than maxColorAttachments",
        [&] { vkCmdSetColorWriteEnableEXT(scene.cmd, 2, pair); });
    REJECTED("no attachment", [&] { vkCmdSetColorWriteEnableEXT(scene.cmd, 0, pair); });
    // The edge of the legal range is accepted.
    const VkRect2D edge{{1, 1}, {INT32_MAX - 1u, INT32_MAX - 1u}};
    Step all_but = discard_step(1, EXCLUSIVE, {edge, edge});
    run(scene, "largest rectangle", [&] {
        begin_pass(scene);
        bind(scene, pipeline);
        set_but(0);
        vkCmdSetDiscardRectangleEXT(scene.cmd, 0, 1, &edge);
        vkCmdSetDiscardRectangleEXT(scene.cmd, 1, 1, &edge);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {all_but}, __LINE__);

    // Pipelines the valid usage rules forbid.
    VkPipeline refused = VK_NULL_HANDLE;
    const auto too_many = discard_info(EXCLUSIVE, 5, five);
    PipelineOptions bad;
    bad.discard = &too_many;
    CHECK(try_pipeline(scene, bad, &refused) != VK_SUCCESS && !refused);
    const auto bad_mode = discard_info(static_cast<VkDiscardRectangleModeEXT>(1000), 1, five);
    bad.discard = &bad_mode;
    CHECK(try_pipeline(scene, bad, &refused) != VK_SUCCESS && !refused);
    PipelineOptions twice;
    twice.dynamic = {VK_DYNAMIC_STATE_SAMPLE_MASK_EXT, VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    CHECK(try_pipeline(scene, twice, &refused) != VK_SUCCESS && !refused);
    std::printf("POLICY rejections: every invalid recording or pipeline above was refused\n");
    std::printf("PASS rejections\n");
}

// ---------------------------------------------------------------------------
// Reporting, enabling and dispatch.

static const char *const extension_names[3] = {VK_EXT_DISCARD_RECTANGLES_EXTENSION_NAME,
    VK_EXT_COLOR_WRITE_ENABLE_EXTENSION_NAME,
    VK_EXT_EXTENDED_DYNAMIC_STATE_3_EXTENSION_NAME};
static const uint32_t extension_versions[3] = {2, 1, 2};
static const std::vector<const char *> extension_commands[3] = {
    {"vkCmdSetDiscardRectangleEXT", "vkCmdSetDiscardRectangleEnableEXT",
        "vkCmdSetDiscardRectangleModeEXT"},
    {"vkCmdSetColorWriteEnableEXT"},
    // Every command the third extension provides with no other extension.
    {"vkCmdSetDepthClampEnableEXT", "vkCmdSetPolygonModeEXT",
        "vkCmdSetRasterizationSamplesEXT", "vkCmdSetSampleMaskEXT",
        "vkCmdSetAlphaToCoverageEnableEXT", "vkCmdSetAlphaToOneEnableEXT",
        "vkCmdSetLogicOpEnableEXT", "vkCmdSetColorBlendEnableEXT",
        "vkCmdSetColorBlendEquationEXT", "vkCmdSetColorWriteMaskEXT"}};
// Commands of the third extension that need a further extension.
static const char *const conditional_commands[] = {"vkCmdSetTessellationDomainOriginEXT",
    "vkCmdSetRasterizationStreamEXT", "vkCmdSetConservativeRasterizationModeEXT",
    "vkCmdSetExtraPrimitiveOverestimationSizeEXT", "vkCmdSetDepthClipEnableEXT",
    "vkCmdSetSampleLocationsEnableEXT", "vkCmdSetColorBlendAdvancedEXT",
    "vkCmdSetProvokingVertexModeEXT", "vkCmdSetLineRasterizationModeEXT",
    "vkCmdSetLineStippleEnableEXT", "vkCmdSetDepthClipNegativeOneToOneEXT"};

static VkResult try_device_on(VkPhysicalDevice target, uint32_t extensions, const void *next,
    VkDevice *out)
{
    std::vector<const char *> names;
    for (int i = 0; i < 3; ++i)
        if (extensions & (1u << i)) names.push_back(extension_names[i]);
    if (extensions & 8u) names.push_back(VK_EXT_MULTI_DRAW_EXTENSION_NAME);
    if (extensions & 16u) names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_EXTENSION_NAME);
    if (extensions & 32u) names.push_back(VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = next;
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    *out = VK_NULL_HANDLE;
    return vkCreateDevice(target, &info, nullptr, out);
}
static VkResult try_device(uint32_t extensions, const void *next, VkDevice *out)
{
    return try_device_on(physical, extensions, next, out);
}

static void destroy_created(VkDevice created)
{
    reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(created, "vkDestroyDevice"))(
        created, nullptr);
}

// The device extension names of one physical device, checked four ways: count
// only, a full array, a larger array and every array that is too short.
static std::vector<std::string> listed_extensions(PFN_vkEnumerateDeviceExtensionProperties
    enumerate, VkPhysicalDevice target)
{
    uint32_t count = 0;
    OK(enumerate(target, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> list(count + 2);
    std::memset(list.data(), 0x5a, list.size() * sizeof(list[0]));
    uint32_t written = count + 2;
    OK(enumerate(target, nullptr, &written, list.data()));
    CHECK(written == count);
    CHECK(static_cast<unsigned char>(list[count].extensionName[0]) == 0x5a);
    std::vector<std::string> names;
    for (uint32_t at = 0; at < count; ++at) {
        names.push_back(list[at].extensionName);
        for (uint32_t other = 0; other < at; ++other)
            CHECK(names[other] != names[at]);
        for (int i = 0; i < 3; ++i)
            if (names[at] == extension_names[i])
                CHECK(list[at].specVersion == extension_versions[i]);
    }
    // A short array reports VK_INCOMPLETE and writes only what fits.
    for (uint32_t capacity = 0; capacity < count; ++capacity) {
        std::vector<VkExtensionProperties> part(count + 1);
        std::memset(part.data(), 0x5a, part.size() * sizeof(part[0]));
        uint32_t fits = capacity;
        CHECK(enumerate(target, nullptr, &fits, part.data()) == VK_INCOMPLETE);
        CHECK(fits == capacity);
        CHECK(static_cast<unsigned char>(part[capacity].extensionName[0]) == 0x5a);
        for (uint32_t i = 0; i < fits; ++i) CHECK(names[i] == part[i].extensionName);
    }
    return names;
}

static bool contains(const std::vector<std::string> &names, const char *name)
{
    return std::find(names.begin(), names.end(), name) != names.end();
}

// Bit i: extension_names[i] is listed.
static uint32_t advertised_extensions()
{
    const std::vector<std::string> names =
        listed_extensions(vkEnumerateDeviceExtensionProperties, physical);
    uint32_t mask = 0;
    for (int i = 0; i < 3; ++i)
        if (contains(names, extension_names[i])) mask |= 1u << i;
    return mask;
}

static VkInstance make_instance(bool properties2);
#ifndef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
static HMODULE tested_icd;
#endif

// Every feature of VK_EXT_extended_dynamic_state3, named one by one: the
// members of a structure are not an array.
using State3 = VkPhysicalDeviceExtendedDynamicState3FeaturesEXT;
struct State3Feature { const char *name; VkBool32 State3::*member; };
#define STATE3(suffix) {#suffix, &State3::extendedDynamicState3##suffix},
static const State3Feature state3_features[] = {
    STATE3(TessellationDomainOrigin)
    STATE3(DepthClampEnable)
    STATE3(PolygonMode)
    STATE3(RasterizationSamples)
    STATE3(SampleMask)
    STATE3(AlphaToCoverageEnable)
    STATE3(AlphaToOneEnable)
    STATE3(LogicOpEnable)
    STATE3(ColorBlendEnable)
    STATE3(ColorBlendEquation)
    STATE3(ColorWriteMask)
    STATE3(RasterizationStream)
    STATE3(ConservativeRasterizationMode)
    STATE3(ExtraPrimitiveOverestimationSize)
    STATE3(DepthClipEnable)
    STATE3(SampleLocationsEnable)
    STATE3(ColorBlendAdvanced)
    STATE3(ProvokingVertexMode)
    STATE3(LineRasterizationMode)
    STATE3(LineStippleEnable)
    STATE3(DepthClipNegativeOneToOne)
    STATE3(ViewportWScalingEnable)
    STATE3(ViewportSwizzle)
    STATE3(CoverageToColorEnable)
    STATE3(CoverageToColorLocation)
    STATE3(CoverageModulationMode)
    STATE3(CoverageModulationTableEnable)
    STATE3(CoverageModulationTable)
    STATE3(CoverageReductionMode)
    STATE3(RepresentativeFragmentTestEnable)
    STATE3(ShadingRateImageEnable)
};
#undef STATE3
// The list is complete: only the header precedes and padding follows it.
static_assert(sizeof(state3_features) / sizeof(state3_features[0]) == 31, "31 features");
static_assert(sizeof(State3) - offsetof(State3, extendedDynamicState3TessellationDomainOrigin)
    - 31 * sizeof(VkBool32) < alignof(State3), "a feature is missing from the list");

static void test_gating()
{
    CHECK(advertised_extensions() == 7);

    VkPhysicalDeviceColorWriteEnableFeaturesEXT color{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT};
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT state3{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
    std::memset(&state3, 0xff, sizeof(state3));
    state3.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT;
    state3.pNext = &color;
    color.colorWriteEnable = 7;
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &state3};
    vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    CHECK(features.pNext == &state3 && state3.pNext == &color && !color.pNext);
    CHECK(color.colorWriteEnable == VK_TRUE);
    CHECK(state3.extendedDynamicState3SampleMask == VK_TRUE);
    // With the miniport's output state (the driver then also lists
    // VK_EXT_extended_dynamic_state2) the polygon mode and color blend features
    // of vulkan/output_state.inc are offered next to the sample mask.
    const bool output_features = contains(
        listed_extensions(vkEnumerateDeviceExtensionProperties, physical),
        VK_EXT_EXTENDED_DYNAMIC_STATE_2_EXTENSION_NAME);
    std::printf("output state features expected: %s\n", output_features ? "yes" : "no");
    const auto output_feature = [output_features](VkBool32 State3::*member) {
        return output_features &&
            (member == &State3::extendedDynamicState3PolygonMode ||
             member == &State3::extendedDynamicState3ColorBlendEnable ||
             member == &State3::extendedDynamicState3ColorBlendEquation ||
             member == &State3::extendedDynamicState3ColorWriteMask);
    };
    for (const State3Feature &feature : state3_features) {
        const VkBool32 wanted =
            feature.member == &State3::extendedDynamicState3SampleMask ||
            output_feature(feature.member) ? VK_TRUE : VK_FALSE;
        if (state3.*feature.member != wanted) {
            std::printf("FAIL line %d: extendedDynamicState3%s reported %u\n", __LINE__,
                feature.name, state3.*feature.member);
            probe_fatal();
        }
    }

    VkPhysicalDeviceExtendedDynamicState3PropertiesEXT state3_limits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_PROPERTIES_EXT};
    state3_limits.dynamicPrimitiveTopologyUnrestricted = 7;
    VkPhysicalDeviceDiscardRectanglePropertiesEXT discard_limits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DISCARD_RECTANGLE_PROPERTIES_EXT, &state3_limits};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        &discard_limits};
    vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    CHECK(discard_limits.maxDiscardRectangles == osvgpu_max_discard_rectangles);
    CHECK(discard_limits.pNext == &state3_limits);
    CHECK(state3_limits.dynamicPrimitiveTopologyUnrestricted == VK_FALSE);
    CHECK(properties.properties.limits.maxColorAttachments == 1);

    // Each extension alone resolves its own commands and no other.
    VkDevice created = VK_NULL_HANDLE;
    for (int enabled = -1; enabled < 3; ++enabled) {
        OK(try_device(enabled < 0 ? 0u : 1u << enabled, nullptr, &created));
        for (int i = 0; i < 3; ++i)
            for (const char *name : extension_commands[i]) {
                const bool found = vkGetDeviceProcAddr(created, name) != nullptr;
                if (found != (i == enabled)) {
                    std::printf("FAIL line %d: %s %s with extension %d\n", __LINE__, name,
                        found ? "resolved" : "missing", enabled);
                    probe_fatal();
                }
                CHECK(gipa(instance, name));
            }
        for (const char *name : conditional_commands)
            CHECK(!vkGetDeviceProcAddr(created, name));
        destroy_created(created);
    }

    // The features, in their structures and inside VkPhysicalDeviceFeatures2.
    VkPhysicalDeviceColorWriteEnableFeaturesEXT want_color{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT};
    want_color.colorWriteEnable = VK_TRUE;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT want_state3{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, &want_color};
    want_state3.extendedDynamicState3SampleMask = VK_TRUE;
    OK(try_device(7, &want_state3, &created));
    destroy_created(created);
    VkPhysicalDeviceFeatures2 wrapped{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        &want_state3};
    OK(try_device(7, &wrapped, &created));
    destroy_created(created);
    // Requesting a feature that is reported false must fail with
    // VK_ERROR_FEATURE_NOT_PRESENT: each of the 30 besides the sample mask (26
    // with the output state), one at a time. A reported one is accepted.
    unsigned unsupported = 0, offered = 0;
    for (const State3Feature &feature : state3_features) {
        if (feature.member == &State3::extendedDynamicState3SampleMask) continue;
        State3 other{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT};
        other.*feature.member = VK_TRUE;
        if (output_feature(feature.member)) {
            OK(try_device(7, &other, &created));
            destroy_created(created);
            ++offered;
            continue;
        }
        const VkResult result = try_device(7, &other, &created);
        if (result != VK_ERROR_FEATURE_NOT_PRESENT || created) {
            std::printf("FAIL line %d: extendedDynamicState3%s requested, result %d\n",
                __LINE__, feature.name, result);
            probe_fatal();
        }
        ++unsupported;
    }
    CHECK(offered == (output_features ? 4u : 0u) && unsupported + offered == 30);

    // Invalid requests from here on: a structure of an extension that is not
    // enabled. Only this driver's policy; the specification requires nothing.
    CHECK(try_device(0, &want_color, &created) == VK_ERROR_FEATURE_NOT_PRESENT && !created);
    CHECK(try_device(5, &want_state3, &created) == VK_ERROR_FEATURE_NOT_PRESENT && !created);
    want_state3.pNext = nullptr;
    CHECK(try_device(3, &want_state3, &created) == VK_ERROR_FEATURE_NOT_PRESENT && !created);
    std::printf("POLICY a feature without its extension is refused\n");
    // Also invalid, so only printed: structures that ask for nothing, chained
    // without their extensions.
    want_state3.extendedDynamicState3SampleMask = VK_FALSE;
    want_color.colorWriteEnable = VK_FALSE;
    want_state3.pNext = &want_color;
    const VkResult nothing = try_device(0, &want_state3, &created);
    std::printf("ROBUSTNESS empty feature structures without their extensions: %d\n", nothing);
    if (nothing == VK_SUCCESS) destroy_created(created);
    std::printf("PASS gating\n");
}

// Device extensions whose "depends" in vk.xml names
// VK_KHR_get_physical_device_properties2 (or Vulkan 1.1).
static const char *const needs_properties2[] = {"VK_EXT_discard_rectangles",
    "VK_EXT_color_write_enable", "VK_EXT_extended_dynamic_state3", "VK_EXT_private_data",
    "VK_EXT_extended_dynamic_state", "VK_EXT_extended_dynamic_state2",
    "VK_KHR_timeline_semaphore", "VK_KHR_maintenance3", "VK_EXT_conditional_rendering",
    "VK_EXT_multi_draw", "VK_KHR_pipeline_executable_properties",
    "VK_EXT_pipeline_properties", "VK_EXT_pipeline_creation_cache_control",
    "VK_EXT_shader_module_identifier",
    "VK_KHR_copy_commands2", "VK_KHR_format_feature_flags2",
    "VK_EXT_host_image_copy", "VK_EXT_memory_priority",
    "VK_EXT_pageable_device_local_memory", "VK_EXT_host_query_reset",
    "VK_EXT_memory_budget", "VK_KHR_push_descriptor",
    "VK_KHR_synchronization2", "VK_KHR_global_priority", "VK_EXT_global_priority_query"};
static const char *const private_data_commands[] = {"vkCreatePrivateDataSlotEXT",
    "vkDestroyPrivateDataSlotEXT", "vkSetPrivateDataEXT", "vkGetPrivateDataEXT"};

// Every command of the extensions this test can see that need the dependency.
static std::vector<const char *> dependent_commands()
{
    std::vector<const char *> names;
    for (const auto &list : extension_commands)
        names.insert(names.end(), list.begin(), list.end());
    names.insert(names.end(), std::begin(private_data_commands),
        std::end(private_data_commands));
    return names;
}

// The driver's own vkGetInstanceProcAddr, with no loader in between: on an
// instance without the dependency no command of a dependent extension resolves.
static void check_driver_instance_lookups(PFN_vkGetInstanceProcAddr driver)
{
    VkInstance instances[2] = {};
    for (int dependency = 0; dependency < 2; ++dependency) {
        const char *name = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
        VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        application.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        info.pApplicationInfo = &application;
        info.enabledExtensionCount = dependency;
        info.ppEnabledExtensionNames = &name;
        const auto create = reinterpret_cast<PFN_vkCreateInstance>(
            driver(VK_NULL_HANDLE, "vkCreateInstance"));
        CHECK(create);
        OK(create(&info, nullptr, &instances[dependency]));
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
        const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
            fixture::probe, nullptr};
        osvgpu_vulkan_set_discovery_backend(instances[dependency], &backend);
#endif
    }
    // Both instances live; the answers are per instance, in both orders.
    unsigned looked_up = 0;
    for (const int dependency : {1, 0, 1}) {
        CHECK(driver(instances[dependency], "vkCreateDevice"));
        for (const char *name : dependent_commands()) {
            const bool found = driver(instances[dependency], name) != nullptr;
            if (found != (dependency == 1)) {
                std::printf("FAIL line %d: driver instance lookup of %s %s on an instance %s "
                    "VK_KHR_get_physical_device_properties2\n", __LINE__, name,
                    found ? "resolved" : "returned NULL", dependency ? "with" : "without");
                probe_fatal();
            }
            ++looked_up;
        }
    }
    for (const VkInstance each : instances)
        reinterpret_cast<PFN_vkDestroyInstance>(driver(each, "vkDestroyInstance"))(each,
            nullptr);
    std::printf("driver instance lookups: %u as expected, with and without the dependency\n",
        looked_up);
}

// A device extension with an instance dependency that vkCreateInstance did not
// enable is unsupported: not listed, so not usable.
static void test_instance_dependency()
{
    const std::vector<std::string> with =
        listed_extensions(vkEnumerateDeviceExtensionProperties, physical);
    const VkInstance bare = make_instance(false);
    uint32_t count = 1;
    VkPhysicalDevice bare_physical = VK_NULL_HANDLE;
    const auto enumerate_physical = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(bare, "vkEnumeratePhysicalDevices"));
    OK(enumerate_physical(bare, &count, &bare_physical));
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gipa(bare, "vkEnumerateDeviceExtensionProperties"));
    CHECK(enumerate);
    const std::vector<std::string> without = listed_extensions(enumerate, bare_physical);
    // Without the dependency: the same list less every dependent extension.
    std::vector<std::string> wanted;
    for (const std::string &name : with) {
        bool dependent = false;
        for (const char *other : needs_properties2) dependent = dependent || name == other;
        if (!dependent) wanted.push_back(name);
    }
    for (const char *name : needs_properties2)
        if (contains(without, name)) {
            std::printf("FAIL line %d: %s is listed on an instance without "
                "VK_KHR_get_physical_device_properties2\n", __LINE__, name);
            probe_fatal();
        }
    CHECK(without == wanted);
    for (int i = 0; i < 3; ++i) CHECK(contains(with, extension_names[i]));
    CHECK(contains(with, "VK_EXT_private_data"));
    CHECK(contains(without, VK_KHR_MAINTENANCE1_EXTENSION_NAME));
    std::printf("device extensions: %u with the dependency, %u without\n",
        static_cast<unsigned>(with.size()), static_cast<unsigned>(without.size()));
    // The list on the first instance is unchanged by the second.
    CHECK(listed_extensions(vkEnumerateDeviceExtensionProperties, physical) == with);

    // A device without extensions is created, and resolves none of the commands.
    const auto create = vkCreateDevice;
    vkCreateDevice = reinterpret_cast<PFN_vkCreateDevice>(gipa(bare, "vkCreateDevice"));
    const auto lookup = vkGetDeviceProcAddr;
    vkGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(bare, "vkGetDeviceProcAddr"));
    VkDevice created = VK_NULL_HANDLE;
    OK(try_device_on(bare_physical, 0, nullptr, &created));
    for (const char *name : dependent_commands()) CHECK(!vkGetDeviceProcAddr(created, name));
    destroy_created(created);
    // Enabling one is invalid usage; this driver's policy is to refuse it.
    for (int i = 0; i < 3; ++i)
        CHECK(try_device_on(bare_physical, 1u << i, nullptr, &created) ==
            VK_ERROR_EXTENSION_NOT_PRESENT && !created);
    std::printf("POLICY enabling a dependent extension without the dependency is refused\n");
    vkCreateDevice = create;
    vkGetDeviceProcAddr = lookup;
    reinterpret_cast<PFN_vkDestroyInstance>(gipa(bare, "vkDestroyInstance"))(bare, nullptr);

#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    check_driver_instance_lookups(gipa);
#else
    if (tested_icd) {
        auto entry = GetProcAddress(tested_icd, "vk_icdGetInstanceProcAddr");
        CHECK(entry);
        PFN_vkGetInstanceProcAddr driver = nullptr;
        std::memcpy(&driver, &entry, sizeof(entry));
        check_driver_instance_lookups(driver);
    } else {
        std::printf("driver instance lookups: not run without an ICD path\n");
    }
#endif
    std::printf("PASS instance-dependency\n");
}

// A device without the capability offers nothing of this group.
static void check_not_offered()
{
    VkDevice created = VK_NULL_HANDLE;
    for (int i = 0; i < 3; ++i) {
        CHECK(try_device(1u << i, nullptr, &created) == VK_ERROR_EXTENSION_NOT_PRESENT);
        CHECK(!created);
    }
    OK(try_device(0, nullptr, &created));
    for (const auto &list : extension_commands)
        for (const char *name : list) CHECK(!vkGetDeviceProcAddr(created, name));
    for (const char *name : conditional_commands) CHECK(!vkGetDeviceProcAddr(created, name));
    destroy_created(created);
}

#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
static void test_depth_restrictions(Scene &scene, bool multi)
{
    const VkRect2D middle{{16, 0}, {32, HEIGHT}};
    const auto discard = discard_info(EXCLUSIVE, 1, &middle);
    PipelineOptions options;
    options.discard = &discard;
    options.write_mask = VK_COLOR_COMPONENT_B_BIT;
    options.dynamic = {VK_DYNAMIC_STATE_SAMPLE_MASK_EXT};
    const auto pipeline = pipeline_for(scene, options);
    const auto clears = fixture::depth_clears;
    const auto draws = fixture::depth_draws;
    fixture::depth_packets.clear();
    Step visible = discard_step(0, EXCLUSIVE, {middle});
    visible.channels = options.write_mask;
    Step second = discard_step(1, EXCLUSIVE, {middle});
    second.channels = options.write_mask;
    const auto draw_multi = multi ? reinterpret_cast<PFN_vkCmdDrawMultiEXT>(
        vkGetDeviceProcAddr(device, "vkCmdDrawMultiEXT")) : nullptr;
    if (multi) CHECK(draw_multi);
    run(scene, "D16 discard, channel preservation and sample suppression", [&] {
        begin_pass(scene);
        bind(scene, pipeline);
        const VkSampleMask on = 1, off = 0;
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &on);
        if (multi) {
            const VkMultiDrawInfoEXT draws[] = {{0, LAYER_VERTICES}, {LAYER_VERTICES, LAYER_VERTICES}};
            draw_multi(scene.cmd, 2, draws, 1, 0, sizeof(draws[0]));
        } else {
            draw(scene, 0);
        }
        vkCmdSetSampleMaskEXT(scene.cmd, VK_SAMPLE_COUNT_1_BIT, &off);
        if (multi) {
            const VkMultiDrawInfoEXT suppressed{2 * LAYER_VERTICES, LAYER_VERTICES};
            draw_multi(scene.cmd, 1, &suppressed, 1, 0, sizeof(suppressed));
        } else {
            draw(scene, 1);
        }
        vkCmdEndRenderPass(scene.cmd);
    }, multi ? std::vector<Step>{visible, second, hidden_step(2)} :
        std::vector<Step>{visible, hidden_step(1)}, __LINE__);
    CHECK(fixture::depth_clears == clears + 1);
    const unsigned packets = multi ? 8 : 4;
    CHECK(fixture::depth_draws == draws + packets);
    for (const auto &packet : fixture::depth_packets) {
        CHECK(packet.compare == VK_COMPARE_OP_ALWAYS + 1);
        CHECK(packet.write == 1);
    }
    PACKET_COUNT(packets);
    for (unsigned i = 0; i < packets; ++i) {
        const auto &draw = fixture::draws[i];
        CHECK(draw.first == (i / 4) * LAYER_VERTICES + (i % 2) * 3);
        CHECK(draw.scissor[0] == (i % 4 < 2 ? 0 : 48));
        CHECK(draw.scissor[1] == 0);
        CHECK(draw.scissor[2] == (i % 4 < 2 ? 16 : WIDTH));
        CHECK(draw.scissor[3] == HEIGHT);
    }
    packets_checked += packets;
    std::printf("PASS D16 %s (%u depth packets, 1 depth clear, 3072 pixels)\n",
        multi ? "multi-draw restrictions" : "restrictions", packets);
}

static void test_depth_direct(Scene &scene)
{
    test_depth_restrictions(scene, false);
}

static void test_depth_multi(Scene &scene)
{
    test_depth_restrictions(scene, true);
}

static void test_dynamic_depth(Scene &scene, PFN_vkCmdDrawMultiEXT multi,
    PFN_vkCmdDrawIndirect indirect)
{
    const auto set_test = reinterpret_cast<PFN_vkCmdSetDepthTestEnableEXT>(
        vkGetDeviceProcAddr(device, "vkCmdSetDepthTestEnableEXT"));
    const auto set_write = reinterpret_cast<PFN_vkCmdSetDepthWriteEnableEXT>(
        vkGetDeviceProcAddr(device, "vkCmdSetDepthWriteEnableEXT"));
    const auto set_compare = reinterpret_cast<PFN_vkCmdSetDepthCompareOpEXT>(
        vkGetDeviceProcAddr(device, "vkCmdSetDepthCompareOpEXT"));
    CHECK(set_test && set_write && set_compare);
    HostBuffer arguments;
    if (indirect) {
        const VkDrawIndirectCommand commands[] = {
            {LAYER_VERTICES, 1, 0, 0}, {LAYER_VERTICES, 1, LAYER_VERTICES, 0}};
        arguments = create_buffer(sizeof(commands), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        std::memcpy(arguments.mapped, commands, sizeof(commands));
    }
    unsigned cases = 0;
    for (VkDynamicState state : {VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT,
            VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT}) {
        const char *name = state == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT ? "test" :
            state == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT ? "write" : "compare";
        if (!fixture::depth_state.empty() && fixture::depth_state != name) continue;
        PipelineOptions options;
        options.dynamic = {state};
        if (state == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT) options.depth_test = VK_FALSE;
        if (state == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT) options.depth_write = VK_FALSE;
        if (state == VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT) options.depth_compare = VK_COMPARE_OP_NEVER;
        const auto pipeline = pipeline_for(scene, options);
        fixture::depth_packets.clear();
        const char *label = state == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT ? "dynamic depth test" :
            state == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT ? "dynamic depth write" : "dynamic depth compare";
        const bool disables_depth = state == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT;
        const bool rejects_second = state == VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT;
        const unsigned draws_per_call = multi ? 2 : 1;
        std::printf("D16 %s (%s)\n", label, multi ? "multi" : indirect ? "indirect" : "direct");
        run(scene, label, [&] {
            begin_pass(scene);
            bind(scene, pipeline);
            for (uint32_t layer = 0; layer < 2; ++layer) {
                if (state == VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT) set_test(scene.cmd, layer == 0);
                if (state == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT) set_write(scene.cmd, layer == 0);
                if (state == VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT)
                    set_compare(scene.cmd, layer == 0 ? VK_COMPARE_OP_ALWAYS : VK_COMPARE_OP_NEVER);
                if (multi) {
                    const VkMultiDrawInfoEXT entries[] = {
                        {layer * LAYER_VERTICES, LAYER_VERTICES}, {layer * LAYER_VERTICES, LAYER_VERTICES}};
                    multi(scene.cmd, draws_per_call, entries, 1, 0, sizeof(entries[0]));
                } else if (indirect) {
                    indirect(scene.cmd, arguments.buffer, layer * sizeof(VkDrawIndirectCommand), 1, 0);
                } else {
                    draw(scene, layer);
                }
            }
            vkCmdEndRenderPass(scene.cmd);
        }, {draw_step(0), rejects_second ? hidden_step(1) : draw_step(1)}, __LINE__);
        const unsigned packets_per_layer = 2 * draws_per_call;
        CHECK(fixture::depth_packets.size() == packets_per_layer * (disables_depth ? 1 : 2));
        PACKET_COUNT(packets_per_layer + (rejects_second ? 0u :
            disables_depth ? draws_per_call : packets_per_layer));
        for (unsigned i = 0; i < fixture::depth_packets.size(); ++i) {
            const auto &packet = fixture::depth_packets[i];
            const bool second = i >= packets_per_layer;
            CHECK(packet.first == (second ? LAYER_VERTICES : 0) + (i % 2) * 3);
            CHECK(packet.compare == (second && rejects_second ? VK_COMPARE_OP_NEVER : VK_COMPARE_OP_ALWAYS) + 1u);
            CHECK(packet.write == !(second && state == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT));
        }
        std::printf("PASS D16 %s\n", label);
        ++cases;
    }
    CHECK(cases);
    if (indirect) destroy_buffer(arguments);
}

static void test_dynamic_depth_direct(Scene &scene) { test_dynamic_depth(scene, nullptr, nullptr); }

static void test_dynamic_depth_multi(Scene &scene)
{
    const auto multi = reinterpret_cast<PFN_vkCmdDrawMultiEXT>(
        vkGetDeviceProcAddr(device, "vkCmdDrawMultiEXT"));
    CHECK(multi);
    test_dynamic_depth(scene, multi, nullptr);
}

static void test_dynamic_depth_indirect(Scene &scene)
{
    const auto indirect = reinterpret_cast<PFN_vkCmdDrawIndirect>(
        vkGetDeviceProcAddr(device, "vkCmdDrawIndirect"));
    CHECK(indirect);
    test_dynamic_depth(scene, nullptr, indirect);
}
// ---------------------------------------------------------------------------
// D16 depth bias. The fake GPU has no depth buffer, so these tests check what
// each draw's packet carries: its operation and the factors' bits.

// The offset a recorded draw must be sent with. Two zeros: no offset.
struct BiasDraw { int layer; float constant, slope; };

static uint32_t float_bits(float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// Each draw is one triangle per packet, "calls" times in order.
static void check_bias_packets(const std::vector<BiasDraw> &draws, unsigned calls, int line)
{
    const unsigned per_draw = 2 * calls;
    if (fixture::depth_packets.size() != draws.size() * per_draw) {
        std::printf("FAIL line %d: %u depth packets, expected %u\n", line,
            unsigned(fixture::depth_packets.size()), unsigned(draws.size() * per_draw));
        probe_fatal();
    }
    for (unsigned i = 0; i < fixture::depth_packets.size(); ++i) {
        const auto &seen = fixture::depth_packets[i];
        const BiasDraw &draw = draws[i / per_draw];
        const bool biased = draw.constant != 0 || draw.slope != 0;
        const uint32_t operation = biased ? OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW :
            OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW;
        const uint32_t constant = biased ? float_bits(draw.constant) : 0;
        const uint32_t slope = biased ? float_bits(draw.slope) : 0;
        if (seen.first != uint32_t(draw.layer * LAYER_VERTICES) + (i % 2) * 3 ||
            seen.compare != VK_COMPARE_OP_ALWAYS + 1 || seen.write != 1 ||
            seen.operation != operation || seen.constant != constant || seen.slope != slope ||
            seen.clamp != 0) {
            std::printf("FAIL line %d: draw %u packet %u: first %u operation %u constant %08x "
                "slope %08x clamp %08x, expected operation %u constant %08x slope %08x\n", line,
                i / per_draw, i % per_draw, seen.first, seen.operation, seen.constant,
                seen.slope, seen.clamp, operation, constant, slope);
            probe_fatal();
        }
    }
}
#define BIAS_PACKETS(draws, calls) check_bias_packets((draws), (calls), __LINE__)

static std::vector<Step> bias_steps(const std::vector<BiasDraw> &draws)
{
    std::vector<Step> steps;
    for (const BiasDraw &item : draws) steps.push_back(draw_step(item.layer));
    return steps;
}

static PipelineOptions bias_options(VkBool32 enable, float constant, float slope,
    float clamp = 0, std::vector<VkDynamicState> dynamic = {})
{
    PipelineOptions options;
    options.depth_bias = enable;
    options.bias_constant = constant;
    options.bias_slope = slope;
    options.bias_clamp = clamp;
    options.dynamic = dynamic;
    return options;
}

// Static enable and factors, on a device with or without raster and output state.
static void test_depth_bias_static(Scene &scene)
{
    const float nan = std::nanf("");
    const auto biased = pipeline_for(scene, bias_options(VK_TRUE, 2.0f, 1.5f));
    // A disabled bias ignores its factors, legal or not.
    const auto disabled = pipeline_for(scene, bias_options(VK_FALSE, 7.0f, 7.0f, 3.0f));
    const auto disabled_nan = pipeline_for(scene, bias_options(VK_FALSE, nan, nan, nan));
    const auto constant = pipeline_for(scene, bias_options(VK_TRUE, -4.5f, 0.0f));
    const auto slope = pipeline_for(scene, bias_options(VK_TRUE, 0.0f, -0.25f));
    const auto zero = pipeline_for(scene, bias_options(VK_TRUE, -0.0f, 0.0f, -0.0f));
    const auto limit = pipeline_for(scene, bias_options(VK_TRUE, -2147483648.0f, 0.0f));
    const VkPipeline order[] = {biased, disabled, constant, zero, slope, disabled_nan, limit,
        biased};
    const std::vector<BiasDraw> expected = {{0, 2.0f, 1.5f}, {1, 0, 0}, {2, -4.5f, 0.0f},
        {3, 0, 0}, {0, 0.0f, -0.25f}, {1, 0, 0}, {2, -2147483648.0f, 0.0f}, {3, 2.0f, 1.5f}};
    fixture::depth_packets.clear();
    run(scene, "static depth bias", [&] {
        begin_pass(scene);
        for (unsigned i = 0; i < expected.size(); ++i) {
            bind(scene, order[i]);
            draw(scene, expected[i].layer);
        }
        vkCmdEndRenderPass(scene.cmd);
    }, bias_steps(expected), __LINE__);
    BIAS_PACKETS(expected, 1);
    std::printf("PASS D16 static depth bias (%u packets)\n",
        unsigned(fixture::depth_packets.size()));

    // Without the depth test nothing reads the offset: the color-only packet.
    auto untested = bias_options(VK_TRUE, 2.0f, 1.5f, 1.0f);
    untested.depth_test = VK_FALSE;
    const auto no_test = pipeline_for(scene, untested);
    fixture::depth_packets.clear();
    run(scene, "static depth bias without the depth test", [&] {
        begin_pass(scene);
        bind(scene, no_test);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, {draw_step(1)}, __LINE__);
    CHECK(fixture::depth_packets.empty());
    PACKET_COUNT(1);
    std::printf("PASS D16 depth bias without the depth test\n");
}

struct BiasCommands {
    PFN_vkCmdSetDepthBias factors;
    PFN_vkCmdSetDepthBiasEnableEXT enable;
};

static BiasCommands bias_commands()
{
    BiasCommands commands{
        reinterpret_cast<PFN_vkCmdSetDepthBias>(vkGetDeviceProcAddr(device, "vkCmdSetDepthBias")),
        reinterpret_cast<PFN_vkCmdSetDepthBiasEnableEXT>(
            vkGetDeviceProcAddr(device, "vkCmdSetDepthBiasEnableEXT"))};
    CHECK(commands.factors && commands.enable);
    return commands;
}

// One command buffer. Each draw keeps the state at its own record time, through
// later setters and binds of pipelines that make some of it static.
static void test_depth_bias_dynamic(Scene &scene, PFN_vkCmdDrawMultiEXT multi,
    PFN_vkCmdDrawIndirect indirect)
{
    const BiasCommands set = bias_commands();
    HostBuffer arguments;
    if (indirect) {
        VkDrawIndirectCommand commands[LAYERS];
        for (uint32_t layer = 0; layer < LAYERS; ++layer)
            commands[layer] = {LAYER_VERTICES, 1, layer * LAYER_VERTICES, 0};
        arguments = create_buffer(sizeof(commands), VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
        std::memcpy(arguments.mapped, commands, sizeof(commands));
    }
    const unsigned calls = multi ? 2 : 1;
    // Static values of a dynamic state are ignored, even ones no draw could use.
    const auto both = pipeline_for(scene, bias_options(VK_FALSE, 99.0f, 99.0f, 5.0f,
        {VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT}));
    const auto factors = pipeline_for(scene, bias_options(VK_TRUE, 99.0f, 99.0f, 5.0f,
        {VK_DYNAMIC_STATE_DEPTH_BIAS}));
    const auto enable = pipeline_for(scene, bias_options(VK_FALSE, 3.0f, 0.5f, 0.0f,
        {VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT}));
    std::vector<BiasDraw> expected;
    const auto emit = [&](int layer, float constant, float slope) {
        if (multi) {
            const VkMultiDrawInfoEXT entries[] = {
                {uint32_t(layer) * LAYER_VERTICES, LAYER_VERTICES},
                {uint32_t(layer) * LAYER_VERTICES, LAYER_VERTICES}};
            multi(scene.cmd, calls, entries, 1, 0, sizeof(entries[0]));
        } else if (indirect) {
            indirect(scene.cmd, arguments.buffer, layer * sizeof(VkDrawIndirectCommand), 1, 0);
        } else {
            draw(scene, layer);
        }
        expected.push_back({layer, constant, slope});
    };
    begin_commands(scene);
    begin_pass(scene);
    bind(scene, both);
    set.enable(scene.cmd, VK_TRUE);
    set.factors(scene.cmd, 2.0f, 0.0f, 1.5f);
    emit(0, 2.0f, 1.5f);
    set.factors(scene.cmd, -4.0f, 0.0f, -0.25f);
    emit(1, -4.0f, -0.25f);
    set.enable(scene.cmd, VK_FALSE);
    emit(0, 0, 0);
    set.enable(scene.cmd, VK_TRUE); // The factors survived the disabled draw.
    emit(1, -4.0f, -0.25f);
    set.factors(scene.cmd, 0.0f, 0.0f, -0.0f);
    emit(2, 0, 0);
    set.factors(scene.cmd, 0.0f, 0.0f, 8.0f);
    emit(3, 0.0f, 8.0f);
    set.factors(scene.cmd, 5.0f, 0.0f, 0.0f);
    bind(scene, factors); // Static enable; the dynamic factors stay set.
    emit(0, 5.0f, 0.0f);
    set.factors(scene.cmd, 6.0f, 0.0f, 7.0f);
    emit(1, 6.0f, 7.0f);
    bind(scene, enable); // Static factors; a static enable left this one unset.
    set.enable(scene.cmd, VK_TRUE);
    emit(2, 3.0f, 0.5f);
    set.enable(scene.cmd, VK_FALSE);
    emit(3, 0, 0);
    bind(scene, both); // The static factors made the dynamic ones undefined.
    set.enable(scene.cmd, VK_TRUE);
    set.factors(scene.cmd, 1.0f, 0.0f, 2.0f);
    emit(0, 1.0f, 2.0f);
    // No draw consumes these.
    set.factors(scene.cmd, 123.0f, 0.0f, 123.0f);
    set.enable(scene.cmd, VK_FALSE);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    // Pipeline destruction aside, a second submission replays the same state.
    for (int submission = 0; submission < 2; ++submission) {
        fixture::depth_packets.clear();
        submit(scene);
        check_image(scene, bias_steps(expected), "dynamic depth bias", __LINE__);
        BIAS_PACKETS(expected, calls);
    }
    std::printf("PASS D16 dynamic depth bias (%s, %u draws, %u packets, 2 submissions)\n",
        multi ? "multi" : indirect ? "indirect" : "direct", unsigned(expected.size()),
        unsigned(fixture::depth_packets.size()));
    if (indirect) destroy_buffer(arguments);
}

static void test_depth_bias_direct(Scene &scene) { test_depth_bias_dynamic(scene, nullptr, nullptr); }

static void test_depth_bias_multi(Scene &scene)
{
    const auto multi = reinterpret_cast<PFN_vkCmdDrawMultiEXT>(
        vkGetDeviceProcAddr(device, "vkCmdDrawMultiEXT"));
    CHECK(multi);
    test_depth_bias_dynamic(scene, multi, nullptr);
}

static void test_depth_bias_indirect(Scene &scene)
{
    const auto indirect = reinterpret_cast<PFN_vkCmdDrawIndirect>(
        vkGetDeviceProcAddr(device, "vkCmdDrawIndirect"));
    CHECK(indirect);
    test_depth_bias_dynamic(scene, nullptr, indirect);
}

// This driver's policy for state a biased draw cannot be given.
static void test_depth_bias_rejections(Scene &scene)
{
    const BiasCommands set = bias_commands();
    const auto both = pipeline_for(scene, bias_options(VK_FALSE, 0, 0, 0,
        {VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT}));
    const auto factors = pipeline_for(scene, bias_options(VK_TRUE, 1.0f, 1.0f, 0,
        {VK_DYNAMIC_STATE_DEPTH_BIAS}));
    const auto fixed = pipeline_for(scene, bias_options(VK_FALSE, 0, 0));
    unsigned refused = 0;
    const auto refuse = [&](const char *label, VkPipeline pipeline, auto state, int line) {
        rejected(scene, label, [&] {
            begin_pass(scene);
            bind(scene, pipeline);
            state();
            draw(scene, 0);
            vkCmdEndRenderPass(scene.cmd);
        }, line);
        ++refused;
    };
    refuse("unset factors, static enable", factors, [] {}, __LINE__);
    refuse("unset enable", both, [&] { set.factors(scene.cmd, 1, 0, 1); }, __LINE__);
    refuse("unset factors, dynamic enable", both,
        [&] { set.enable(scene.cmd, VK_TRUE); }, __LINE__);
    const float inf = HUGE_VALF, nan = std::nanf("");
    // Each of constant, clamp and slope, in vkCmdSetDepthBias order.
    const float values[][3] = {{1, 0.5f, 1}, {1, -0.5f, 0}, {0, 0.5f, 0},
        {3.0e9f, 0, 0}, {-3.0e9f, 0, 1}, {nan, 0, 0}, {0, nan, 0}, {0, 0, inf}};
    for (const auto &v : values) {
        refuse("dynamic value", both, [&] {
            set.enable(scene.cmd, VK_TRUE);
            set.factors(scene.cmd, v[0], v[1], v[2]);
        }, __LINE__);
        const auto pipeline = pipeline_for(scene, bias_options(VK_TRUE, v[0], v[2], v[1]));
        refuse("static value", pipeline, [] {}, __LINE__);
    }
    refuse("factors stale after a static pipeline", both, [&] {
        set.enable(scene.cmd, VK_TRUE);
        set.factors(scene.cmd, 1, 0, 1);
        bind(scene, fixed);
        bind(scene, both);
        set.enable(scene.cmd, VK_TRUE);
    }, __LINE__);

    // Controls: a disabled draw needs no factors and reads none.
    const std::vector<BiasDraw> expected = {{0, 0, 0}, {1, 0, 0}};
    fixture::depth_packets.clear();
    run(scene, "disabled bias needs no factors", [&] {
        begin_pass(scene);
        bind(scene, both);
        set.enable(scene.cmd, VK_FALSE);
        draw(scene, 0);
        set.factors(scene.cmd, 3.0e9f, 1.0f, 1.0f);
        draw(scene, 1);
        vkCmdEndRenderPass(scene.cmd);
    }, bias_steps(expected), __LINE__);
    BIAS_PACKETS(expected, 1);
    std::printf("PASS D16 depth bias policy (%u refusals, 2 disabled controls)\n", refused);
}

// A miniport without the capability: no offset is ever dropped silently.
static void test_depth_bias_unavailable(Scene &scene)
{
    CHECK(!fixture::depth_bias_capable);
    if (!fixture::output_state) {
        VkPipeline pipeline = VK_NULL_HANDLE;
        CHECK(try_pipeline(scene, bias_options(VK_TRUE, 2.0f, 1.5f), &pipeline) ==
            VK_ERROR_FEATURE_NOT_PRESENT && !pipeline);
        const std::vector<BiasDraw> expected = {{1, 0, 0}};
        const auto disabled = pipeline_for(scene, bias_options(VK_FALSE, 2.0f, 1.5f));
        fixture::depth_packets.clear();
        run(scene, "disabled bias without the capability", [&] {
            begin_pass(scene);
            bind(scene, disabled);
            draw(scene, 1);
            vkCmdEndRenderPass(scene.cmd);
        }, bias_steps(expected), __LINE__);
        BIAS_PACKETS(expected, 1);
        std::printf("PASS D16 depth bias unavailable: static enable refused at creation\n");
        return;
    }
    const BiasCommands set = bias_commands();
    const auto biased = pipeline_for(scene, bias_options(VK_TRUE, 2.0f, 1.5f));
    const auto zero = pipeline_for(scene, bias_options(VK_TRUE, 0, 0));
    const auto both = pipeline_for(scene, bias_options(VK_FALSE, 0, 0, 0,
        {VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE_EXT}));
    fixture::depth_packets.clear();
    const auto sent = fixture::depth_draws;
    REJECTED("static offset without the capability", [&] {
        begin_pass(scene);
        bind(scene, biased);
        draw(scene, 0);
        vkCmdEndRenderPass(scene.cmd);
    });
    REJECTED("dynamic offset without the capability", [&] {
        begin_pass(scene);
        bind(scene, both);
        set.enable(scene.cmd, VK_TRUE);
        set.factors(scene.cmd, 0, 0, 1);
        draw(scene, 0);
        vkCmdEndRenderPass(scene.cmd);
    });
    CHECK(fixture::depth_draws == sent);
    const std::vector<BiasDraw> expected = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
    run(scene, "no offset without the capability", [&] {
        begin_pass(scene);
        bind(scene, zero);
        draw(scene, 0);
        bind(scene, both);
        set.enable(scene.cmd, VK_FALSE);
        set.factors(scene.cmd, 4, 0, 4);
        draw(scene, 1);
        set.enable(scene.cmd, VK_TRUE);
        set.factors(scene.cmd, 0, 0, 0);
        draw(scene, 2);
        vkCmdEndRenderPass(scene.cmd);
    }, bias_steps(expected), __LINE__);
    BIAS_PACKETS(expected, 1);
    std::printf("PASS D16 depth bias unavailable: offsets refused, unbiased draws unchanged\n");
}

// The user-mode packet builder: layout and reference list with uniforms, which
// the scenes above do not use.
namespace wire {
static unsigned char commands[512], sent[512];
static D3DDDI_ALLOCATIONLIST references[OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS];
static UINT bytes, count, renders;
static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    ++renders;
    bytes = args->CommandLength;
    count = args->AllocationCount;
    std::memcpy(sent, commands, bytes);
    args->pNewCommandBuffer = commands;
    args->NewCommandBufferSize = sizeof(commands);
    args->pNewAllocationList = references;
    args->NewAllocationListSize = OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS;
    return STATUS_SUCCESS;
}
}

static void test_depth_bias_wire()
{
    osvgpu_wddm_calls calls{};
    calls.render = wire::render;
    calls.signal = fixture::signal;
    osvgpu_wddm_probe_state state{};
    state.context = 33;
    state.command_buffer = wire::commands;
    state.command_buffer_bytes = sizeof(wire::commands);
    state.allocation_list = wire::references;
    state.allocation_list_size = OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS;
    state.spirv_depth_draw = state.spirv_depth_uniform_draw = state.spirv_depth_bias = true;
    const osvgpu_spirv_depth_bias none{}, offset{float_bits(2), float_bits(-1), 0},
        negative_zero{0x80000000u, 0x80000000u, 0};
    unsigned cases = 0;
    for (const bool biased : {false, true}) {
        // No uniforms, one buffer for both stages, two buffers.
        for (int uniforms = 0; uniforms < 3; ++uniforms) {
            for (uint32_t write = 0; write < 2; ++write) {
                osvgpu_wddm_spirv_depth_draw packet{};
                packet.instances = 1;
                packet.compare = 2;
                packet.depth_write = write;
                const osvgpu_spirv_uniform_binding bindings[2] = {{0, 1, 0, 16}, {0, 2, 256, 32}};
                const D3DKMT_HANDLE buffers[2] = {7, uniforms == 1 ? 7u : 8u};
                CHECK(osvgpu_submit_wddm_depth_draw(state, calls, packet, 1, 2, 3, 4, 5, 6,
                    uniforms ? bindings : nullptr, uniforms ? buffers : nullptr,
                    biased ? offset : negative_zero) == STATUS_SUCCESS);
                const UINT extra = uniforms;
                CHECK(wire::count == 6 + extra);
                for (UINT i = 0; i < 5; ++i)
                    CHECK(wire::references[i].hAllocation == i + 1);
                for (UINT i = 0; i < extra; ++i)
                    CHECK(wire::references[5 + i].hAllocation == 7 + i &&
                        !wire::references[5 + i].WriteOperation);
                CHECK(wire::references[5 + extra].hAllocation == 6);
                CHECK(wire::references[0].WriteOperation &&
                    wire::references[5 + extra].WriteOperation &&
                    wire::references[4].WriteOperation == write);
                osvgpu_wddm_spirv_depth_bias_draw seen{};
                std::memcpy(&seen, wire::sent, wire::bytes);
                const size_t size = biased ? sizeof(seen) :
                    uniforms ? sizeof(seen.draw) : sizeof(seen.draw.depth);
                const uint32_t operation = biased ? OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW :
                    uniforms ? OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW :
                    OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW;
                CHECK(wire::bytes == size && seen.draw.depth.draw.size == size &&
                    seen.draw.depth.draw.operation == operation);
                const osvgpu_spirv_uniform_binding empty{};
                const osvgpu_spirv_uniform_binding first{5, 1, 0, 16},
                    second{uniforms == 1 ? 5u : 6u, 2, 256, 32};
                if (biased || uniforms) {
                    CHECK(!std::memcmp(&seen.draw.uniform[0], uniforms ? &first : &empty,
                        sizeof(empty)));
                    CHECK(!std::memcmp(&seen.draw.uniform[1], uniforms ? &second : &empty,
                        sizeof(empty)));
                }
                CHECK(!std::memcmp(&seen.bias, biased ? &offset : &none, sizeof(none)));
                ++cases;
            }
        }
    }
    const auto renders = wire::renders;
    state.spirv_depth_bias = false;
    osvgpu_wddm_spirv_depth_draw packet{};
    CHECK(osvgpu_submit_wddm_depth_draw(state, calls, packet, 1, 2, 3, 4, 5, 6, nullptr,
        nullptr, offset) == STATUS_NOT_SUPPORTED && wire::renders == renders);
    // Every replacement command buffer fits the biased packet.
    state = {};
    state.spirv_indexed = state.spirv_attachment_work = true;
    state.spirv_depth_draw = state.spirv_depth_bias = true;
    CHECK(osvgpu_wddm_command_capacity(state) >= sizeof(osvgpu_wddm_spirv_depth_bias_draw));
    std::printf("PASS D16 depth bias wire layout (%u packet cases)\n", cases);
}
#endif

static void check_attachment_formats(bool depth)
{
    VkFormatProperties d16{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &d16);
    if (depth) CHECK(d16.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT);
    for (VkFormat format : {VK_FORMAT_X8_D24_UNORM_PACK32,
            VK_FORMAT_D32_SFLOAT, VK_FORMAT_S8_UINT, VK_FORMAT_D16_UNORM_S8_UINT,
            VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT}) {
        VkFormatProperties properties{};
        vkGetPhysicalDeviceFormatProperties(physical, format, &properties);
        CHECK(!((properties.linearTilingFeatures | properties.optimalTilingFeatures) &
            VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT));
    }
}

// ---------------------------------------------------------------------------

static VkInstance make_instance(bool properties2)
{
    const char *instance_extensions[2] = {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME, nullptr};
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
    uint32_t enabled = properties2 ? 1 : 0;
    VkInstance out = VK_NULL_HANDLE;
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    create.enabledExtensionCount = enabled;
    create.ppEnabledExtensionNames = instance_extensions;
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    OK(create_instance(&create, nullptr, &out));
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out, &backend);
#else
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(create_instance);
    VkDirectDriverLoadingInfoLUNARG driver{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_INFO_LUNARG};
    VkDirectDriverLoadingListLUNARG drivers{
        VK_STRUCTURE_TYPE_DIRECT_DRIVER_LOADING_LIST_LUNARG};
    if (tested_icd) {
        auto entry = GetProcAddress(tested_icd, "vk_icdGetInstanceProcAddr");
        CHECK(entry);
        std::memcpy(&driver.pfnGetInstanceProcAddr, &entry, sizeof(entry));
        drivers.mode = VK_DIRECT_DRIVER_LOADING_MODE_EXCLUSIVE_LUNARG;
        drivers.driverCount = 1;
        drivers.pDrivers = &driver;
        instance_extensions[enabled++] = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
        create.pNext = &drivers;
    }
    create.enabledExtensionCount = enabled;
    create.ppEnabledExtensionNames = instance_extensions;
    OK(create_instance(&create, nullptr, &out));
#endif
    return out;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    bool require_graphics = false;
    const char *only = nullptr;
    std::vector<const char *> paths;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-graphics")) require_graphics = true;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else if (!std::strncmp(argv[i], "--profile=", 10)) fixture::profile = argv[i] + 10;
        else if (!std::strncmp(argv[i], "--depth-state=", 14)) fixture::depth_state = argv[i] + 14;
        else if (!std::strcmp(argv[i], "--output-state")) fixture::output_state = true;
        else if (!std::strcmp(argv[i], "--no-depth-bias")) fixture::depth_bias_capable = false;
        else paths.push_back(argv[i]);
    }
    CHECK(paths.empty());
    gipa = vk_icdGetInstanceProcAddr;
    std::printf("backend: fake WDDM, profile %s%s\n", fixture::profile.c_str(),
        fixture::output_state ? ", raster and output state" : "");
#else
    vulkan_probe::Arguments args;
    if (!vulkan_probe::parse_fragment(argc, argv, args))
        return vulkan_probe::finish("arguments", 2);
    const bool require_graphics = args.require_graphics;
    const char *only = args.only;
    HMODULE loader = LoadLibraryA(args.positional[0]);
    if (!loader) return vulkan_probe::finish("vulkan setup", 2);
    auto symbol = GetProcAddress(loader, "vkGetInstanceProcAddr");
    if (!symbol) return vulkan_probe::finish("vulkan setup", 2);
    std::memcpy(&gipa, &symbol, sizeof(gipa));
    if (args.count == 2) {
        tested_icd = LoadLibraryA(args.positional[1]);
        if (!tested_icd) return vulkan_probe::finish("vulkan setup", 2);
        std::printf("ICD: %s (direct driver loading)\n", args.positional[1]);
    }
#endif
    // The boxes group needs no device.
    const auto wants = [only](const char *name) { return !only || !std::strcmp(only, name); };
    unsigned groups = 0;
    if (wants("boxes")) { test_boxes(); ++groups; }
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    if (only && wants("depth-bias-wire")) {
        test_depth_bias_wire();
        std::printf("PASS: depth-bias-wire\n");
        return 0;
    }
#endif

    instance = make_instance(true);
#define LOAD(name) name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    std::printf("device: %s (api %u.%u)\n", properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion), VK_API_VERSION_MINOR(properties.apiVersion));
    uint32_t families = 1;
    VkQueueFamilyProperties queue_properties{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &queue_properties);
    CHECK(families == 1);
    const uint32_t mask = advertised_extensions();
    if (!mask) {
        check_not_offered();
        vkDestroyInstance(instance, nullptr);
        std::printf("SKIP: the device offers none of the three extensions (queue flags 0x%x); "
            "verified that it refuses them\n", queue_properties.queueFlags);
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
        return require_graphics ? 3 : 0;
#else
        return vulkan_probe::finish("vulkan checks", require_graphics ? 3 : 0);
#endif
    }
    CHECK(mask == 7);
    CHECK(queue_properties.queueFlags & VK_QUEUE_GRAPHICS_BIT);
    bool depth = false;
    bool depth_multi = false;
    bool dynamic_depth = false;
    bool bias_state2 = false; // The groups that call vkCmdSetDepthBiasEnableEXT.
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    depth = fixture::profile == "depth";
    dynamic_depth = depth && only && (wants("dynamic-depth-direct") ||
        wants("dynamic-depth-multi") || wants("dynamic-depth-indirect"));
    const bool dynamic_bias = depth && only && (wants("depth-bias-direct") ||
        wants("depth-bias-multi") || wants("depth-bias-indirect") ||
        wants("depth-bias-rejections"));
    const bool other_bias = depth && only && (wants("depth-bias-static") ||
        wants("depth-bias-unavailable"));
    bias_state2 = dynamic_bias || (depth && only && wants("depth-bias-unavailable") &&
        fixture::output_state);
    depth_multi = depth && only && (wants("depth-multi") || wants("dynamic-depth-multi") ||
        wants("depth-bias-multi"));
    CHECK(!depth || (only && (wants("depth-restrictions") || depth_multi || dynamic_depth ||
        dynamic_bias || other_bias)));
    CHECK(!(dynamic_depth || dynamic_bias) || fixture::output_state);
#endif
    check_attachment_formats(depth);

    if (wants("gating")) { test_gating(); ++groups; }
    if (wants("instance-dependency")) { test_instance_dependency(); ++groups; }

    VkPhysicalDeviceColorWriteEnableFeaturesEXT color{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COLOR_WRITE_ENABLE_FEATURES_EXT};
    color.colorWriteEnable = VK_TRUE;
    VkPhysicalDeviceExtendedDynamicState3FeaturesEXT state3{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_3_FEATURES_EXT, &color};
    state3.extendedDynamicState3SampleMask = VK_TRUE;

    VkPhysicalDeviceMultiDrawFeaturesEXT multi_draw{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT};
    if (depth_multi) {
        multi_draw.multiDraw = VK_TRUE;
        color.pNext = &multi_draw;
    }

    VkPhysicalDeviceExtendedDynamicStateFeaturesEXT eds{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_FEATURES_EXT, &state3};
    eds.extendedDynamicState = VK_TRUE;
    const void *features = dynamic_depth ? static_cast<const void *>(&eds) : &state3;
    VkPhysicalDeviceExtendedDynamicState2FeaturesEXT eds2{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTENDED_DYNAMIC_STATE_2_FEATURES_EXT, &state3};
    eds2.extendedDynamicState2 = VK_TRUE;
    if (bias_state2) features = &eds2;
    const uint32_t extensions = 7u | (depth_multi ? 8u : 0u) | (dynamic_depth ? 16u : 0u) |
        (bias_state2 ? 32u : 0u);

    // core-mask runs on a device with no extension, the rest with all three.
    for (int pass = 0; pass < 2; ++pass) {
        OK(try_device(pass ? extensions : 0u, pass ? features : nullptr,
            &device));
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
#define COMMAND_FAILURE() 1
#else
#define COMMAND_FAILURE() vulkan_probe::finish("vulkan checks", 1)
#endif
#define LOAD_DEVICE(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    if (!name) { std::printf("FAIL: vkGetDeviceProcAddr(%s) is null\n", #name); return COMMAND_FAILURE(); }
        DEVICE_FUNCTIONS(LOAD_DEVICE)
        if (pass) { RESTRICTION_FUNCTIONS(LOAD_DEVICE) }
#undef COMMAND_FAILURE
#undef LOAD_DEVICE
        vkGetDeviceQueue(device, family, 0, &queue);
        CHECK(queue);
        Scene scene;
        create_scene(scene, depth);
        struct group { const char *name; void (*test)(Scene &); int pass; };
        static const group list[] = {{"core-mask", test_core_mask, 0},
            {"static", test_static, 1}, {"dynamic-rects", test_dynamic_rects, 1},
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
            {"create-chains", test_create_chains, 1},
            {"depth-restrictions", test_depth_direct, 1},
            {"depth-multi", test_depth_multi, 1},
            {"dynamic-depth-direct", test_dynamic_depth_direct, 1},
            {"dynamic-depth-multi", test_dynamic_depth_multi, 1},
            {"dynamic-depth-indirect", test_dynamic_depth_indirect, 1},
            {"depth-bias-static", test_depth_bias_static, 1},
            {"depth-bias-direct", test_depth_bias_direct, 1},
            {"depth-bias-multi", test_depth_bias_multi, 1},
            {"depth-bias-indirect", test_depth_bias_indirect, 1},
            {"depth-bias-rejections", test_depth_bias_rejections, 1},
            {"depth-bias-unavailable", test_depth_bias_unavailable, 1},
#endif
            {"enable-mode", test_enable_mode, 1},
            {"zero-rectangles", test_zero_rectangles, 1},
            {"rectangle-edges", test_rectangle_edges, 1},
            {"color-write", test_color_write, 1}, {"color-mask", test_color_mask, 1},
            {"viewport", test_viewport, 1},
            {"sample-mask", test_sample_mask, 1}, {"interplay", test_interplay, 1},
            {"state", test_state, 1}, {"rejections", test_rejections, 1}};
        for (const group &item : list)
            if (item.pass == pass && wants(item.name) &&
                (depth || std::strcmp(item.name, "depth-restrictions")) &&
                (depth_multi || std::strcmp(item.name, "depth-multi")) &&
                (dynamic_depth || std::strncmp(item.name, "dynamic-depth-", 14)) &&
                ((depth && only) || std::strncmp(item.name, "depth-bias-", 11))) {
                item.test(scene);
                destroy_pipelines(scene);
                ++groups;
            }
        OK(vkDeviceWaitIdle(device));
        destroy_scene(scene);
        vkDestroyDevice(device, nullptr);
    }
    CHECK(groups);
    vkDestroyInstance(instance, nullptr);
    std::printf("PASS: %u groups, %u submissions, %u images of %ux%u compared, "
        "%u draw packets tiled\n", groups, submissions, images_checked, unsigned(WIDTH),
        unsigned(HEIGHT), packets_checked);
#ifdef OSVGPU_FRAGMENT_RESTRICTION_FIXTURE
    return 0;
#else
    return vulkan_probe::finish("vulkan checks", 0);
#endif
}
