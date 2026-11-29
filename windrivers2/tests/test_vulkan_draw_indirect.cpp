// SPDX-License-Identifier: MIT
// Indirect draws, VK_KHR_draw_indirect_count, its predecessor
// VK_AMD_draw_indirect_count, VK_EXT_multi_draw and
// VK_EXT_conditional_rendering on the graphics path.
//
// Calls that count as results are valid usage. What this driver does with calls
// that break a rule is printed on lines that start with POLICY. Each check compares all pixels of a 64x48 target
// with an image computed here. The target holds a 4x3 grid of rectangles, six
// vertices each, so the set of lit rectangles shows which draws ran and with
// which first vertex, first index and vertex offset. Parameter buffers carry
// decoy records that light other rectangles if the offset, stride or count is
// wrong. Every render pass but the ones that say LOAD clears the target.
//
//   test_vulkan_draw_indirect.exe <vulkan-1.dll> [<icd.dll>]
//       [--require-graphics] [--only=<group>]
//     goes through a Khronos loader. With an ICD path the loader uses
//     VK_LUNARG_direct_driver_loading in exclusive mode. Reads vertex.spv and
//     fragment.spv (assembled from tests/spirv/) from the current directory.
//     "uniform" also reads uniform.spv and needs a compiler with the resources
//     export.
//     On a device without the capability it checks that nothing of the four
//     extensions is offered, prints SKIP and exits 0 (3 with
//     --require-graphics).
//   test_vulkan_draw_indirect_fixture.exe
//       [--profile=full|graphics|compute|transfer|no-attachment] [--only=<group>]
//     (-DOSVGPU_DRAW_INDIRECT_FIXTURE) links the ICD with a fake WDDM backend.
//     The shader compiler is the real one: its DLLs must be beside the
//     program. The fake GPU runs the ICD's buffer copy and attachment work
//     packets: it clears, and rasterizes the triangles it fetches from the
//     vertex and index allocations, shading them as the test's fragment shaders
//     do. It also records each draw packet, so instance counts are checked,
//     and the shader programs each draw packet references.
//   With --compiler=<dll> the fixture also runs "multi-introspection": one
//     device with the three draw extensions and the four pipeline
//     introspection extensions, and multi draws on pipelines created with both
//     capture flags. The program compiles the same SPIR-V with that DLL itself;
//     what the introspection queries report and the code each submitted draw
//     references must both equal that output. The fake GPU does not execute
//     the programs, so images are compared only where every bound pipeline
//     has the shaders it models.
//
// Both take --require-compute. "full" is graphics and compute, "graphics" is
// graphics alone. Groups: gating, instance-dependency, indirect, indexed,
// late-read, count (both spellings), count-order, count-alone (each draw count
// extension by itself), count-invalid, multi, conditional, uniform (skipped without
// maxUniformBufferRange), stride, zero-records, maximum, secondary, sync,
// features, order-transfer, order-compute (needs a compute queue and
// compute.spv). A device without the draw profile gets the refusal checks and a
// table of the stage and access declarations it accepts ("sync-off" lines), to
// be compared between drivers.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#include "../include/osvgpu/compiler.h"
#else
#include <windows.h>
#endif
#include <vulkan/vulkan.h>
#include <vulkan/vk_icd.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <map>
#include <string>
#include <vector>

#define CHECK(expression) do { \
    if (!(expression)) { \
        std::printf("FAIL line %d: %s\n", __LINE__, #expression); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)
#define OK(call) CHECK((call) == VK_SUCCESS)

// One draw packet the fake GPU received.
struct SeenDraw {
    uint32_t first, count, instances, element_bytes;
    int32_t vertex_offset;
};

#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

namespace fixture {
static const LUID luid{0x1234, 0};
static std::string profile = "full";
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
struct Allocation { unsigned char *backing; UINT bytes, width, height, pitch; };
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static D3DKMT_HANDLE next_allocation = 100;
static std::vector<SeenDraw> draws;
// The programs one draw packet referenced, copied when the packet arrived: the
// sizes in the packet and the code in its second and third allocations.
struct SeenProgram {
    uint32_t bytes[2], gprs[2];
    std::vector<unsigned char> code[2];
};
static std::vector<SeenProgram> programs;
// The memory a compute packet wrote: what a lock of that allocation returns,
// apart from the application's own pages, so a missing readback shows.
static std::map<D3DKMT_HANDLE, std::vector<unsigned char>> written;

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
        if (profile == "full" || profile == "graphics")
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
                OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM;
    }
    if (profile == "compute") {
        info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
        info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
    }
    if (profile == "full" || profile == "compute")
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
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
// fragment shader "shade" (color = position * (.5, .5, .5, 1)), or, given a
// uniform color, the fragment shader of uniform.spvasm.
static bool attachment_work(const osvgpu_wddm_spirv_indexed_pass &work, UINT refs,
    const float *uniform = nullptr)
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
    SeenProgram program{{work.pass.draw.vertex_bytes, work.pass.draw.fragment_bytes},
        {work.pass.draw.vertex_gprs, work.pass.draw.fragment_gprs}, {}};
    for (int stage = 0; stage < 2; ++stage) {
        const Allocation &image = allocations.at(allocation_list[1 + stage].hAllocation);
        const uint64_t end = uint64_t{OSVGPU_SHADER_HEADER_BYTES} + program.bytes[stage];
        if (!program.bytes[stage] || end > image.bytes) return false;
        program.code[stage].assign(image.backing + OSVGPU_SHADER_HEADER_BYTES,
            image.backing + end);
    }
    programs.push_back(std::move(program));
    draws.push_back({state.first_vertex, state.vertex_count, work.pass.instances,
        work.index.element_bytes, indexed ? work.index.vertex_offset : 0});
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
                        unorm(uniform ? uniform[c] : value * (c == 3 ? 1.0f : 0.5f));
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
    } else if (header[3] == OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE) {
        // The kernel runs its own copy of the one program, which stores 60.
        osvgpu_wddm_compute_prepare compute;
        std::memcpy(&compute, command_buffer, sizeof(compute));
        if (args->CommandLength != sizeof(compute) || args->AllocationCount != 2)
            return STATUS_INVALID_PARAMETER;
        const D3DKMT_HANDLE handle = allocation_list[1].hAllocation;
        const Allocation &storage = allocations.at(handle);
        const uint64_t at = uint64_t{compute.first_element} * 4 + compute.storage_offset;
        if (at + 4 > storage.bytes) return STATUS_INVALID_PARAMETER;
        auto &memory = written[handle];
        memory.assign(storage.backing, storage.backing + storage.bytes);
        const uint32_t value = 60;
        std::memcpy(memory.data() + at, &value, 4);
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK) {
        osvgpu_wddm_spirv_indexed_pass work;
        std::memcpy(&work, command_buffer, sizeof(work));
        if (args->CommandLength != sizeof(work) ||
            !attachment_work(work, args->AllocationCount)) return STATUS_INVALID_PARAMETER;
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW) {
        osvgpu_wddm_spirv_uniform_draw work;
        std::memcpy(&work, command_buffer, sizeof(work));
        const auto &fragment = work.uniform[1];
        if (args->CommandLength != sizeof(work) || fragment.range < 16 ||
            fragment.allocation >= args->AllocationCount) return STATUS_INVALID_PARAMETER;
        float color[4];
        std::memcpy(color, allocations.at(allocation_list[fragment.allocation].hAllocation)
            .backing + fragment.offset, sizeof(color));
        if (!attachment_work(work.work, work.draw_refs, color)) return STATUS_INVALID_PARAMETER;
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
    const auto memory = written.find(args->hAllocation);
    args->pData = memory != written.end() ? memory->second.data() :
        allocations.at(args->hAllocation).backing;
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *args)
{
    written.erase(args->phAllocations[0]);
    return STATUS_SUCCESS;
}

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
    X(vkGetPhysicalDeviceFeatures) X(vkGetPhysicalDeviceQueueFamilyProperties) \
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
    X(vkCmdCopyBuffer) X(vkCmdUpdateBuffer) X(vkCmdFillBuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdDraw) X(vkCmdDrawIndexed) \
    X(vkCmdClearAttachments) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCmdBindDescriptorSets) \
    X(vkCreateEvent) X(vkDestroyEvent) X(vkCmdSetEvent) X(vkCmdResetEvent) \
    X(vkCmdWaitEvents) X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCmdExecuteCommands)
// Resolved on a device with a compute queue.
#define COMPUTE_FUNCTIONS(X) X(vkCreateComputePipelines) X(vkCmdDispatch)

#define DRAW_FUNCTIONS(X) \
    X(vkCmdDrawIndirect) X(vkCmdDrawIndexedIndirect) \
    X(vkCmdDrawIndirectCountKHR) X(vkCmdDrawIndexedIndirectCountKHR) \
    X(vkCmdDrawMultiEXT) X(vkCmdDrawMultiIndexedEXT) \
    X(vkCmdBeginConditionalRenderingEXT) X(vkCmdEndConditionalRenderingEXT)

#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
DRAW_FUNCTIONS(DECLARE)
COMPUTE_FUNCTIONS(DECLARE)
#undef DECLARE
static bool compute_queue, require_compute;
#ifndef OSVGPU_DRAW_INDIRECT_FIXTURE
static HMODULE tested_icd;
#endif
static VkInstance make_instance(bool properties2);
static VkInstance make_driver_instance(PFN_vkGetInstanceProcAddr driver, bool properties2);

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static uint32_t family;

enum { EXTENSION_KHR_COUNT = 1, EXTENSION_MULTI_DRAW = 2, EXTENSION_CONDITIONAL = 4,
    EXTENSION_AMD_COUNT = 8, EXTENSIONS = 4, ALL_EXTENSIONS = 15 };
static const char *const extension_names[EXTENSIONS] = {
    VK_KHR_DRAW_INDIRECT_COUNT_EXTENSION_NAME, VK_EXT_MULTI_DRAW_EXTENSION_NAME,
    VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME, VK_AMD_DRAW_INDIRECT_COUNT_EXTENSION_NAME};
// The spec versions in vk.xml.
static const uint32_t extension_versions[EXTENSIONS] = {1, 1, 2, 2};
// The device commands each of those extensions adds.
static const char *const extension_commands[EXTENSIONS][2] = {
    {"vkCmdDrawIndirectCountKHR", "vkCmdDrawIndexedIndirectCountKHR"},
    {"vkCmdDrawMultiEXT", "vkCmdDrawMultiIndexedEXT"},
    {"vkCmdBeginConditionalRenderingEXT", "vkCmdEndConditionalRenderingEXT"},
    {"vkCmdDrawIndirectCountAMD", "vkCmdDrawIndexedIndirectCountAMD"}};
// Dependencies in vk.xml: the two EXT extensions need the instance extension.
static const uint32_t extensions_without_dependency =
    EXTENSION_KHR_COUNT | EXTENSION_AMD_COUNT;

enum { WIDTH = 64, HEIGHT = 48, PIXELS = WIDTH * HEIGHT, PIXEL_BYTES = PIXELS * 4 };
enum { COLUMNS = 4, ROWS = 3, TILES = COLUMNS * ROWS, VERTICES = TILES * 6 };
static const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;

// ---------------------------------------------------------------------------
// Expected images.

struct Rect { int x, y, w, h; };
static Rect tile_rect(int tile)
{
    return {tile % COLUMNS * 16 + 2, tile / COLUMNS * 16 + 2, 12, 12};
}

// A filled rectangle painted over the draws, in this order.
struct Patch { Rect rect; unsigned char color[4]; };

static unsigned char to_unorm(float value)
{
    return static_cast<unsigned char>(std::fmin(std::fmax(value, 0.0f), 1.0f) * 255.0f + 0.5f);
}

// "mirrored" is the second vertex buffer: rectangle t sits where TILES-1-t does.
static void expected_image(uint32_t tiles, const std::vector<Patch> &patches,
    unsigned char *out, unsigned char *tolerance)
{
    for (int y = 0; y < HEIGHT; ++y) {
        for (int x = 0; x < WIDTH; ++x) {
            const int at = y * WIDTH + x;
            unsigned char *pixel = out + at * 4;
            pixel[0] = 255; pixel[1] = 0; pixel[2] = 255; pixel[3] = 255;
            tolerance[at] = 0;
            for (int tile = 0; tile < TILES; ++tile) {
                const Rect r = tile_rect(tile);
                if (!(tiles & (1u << tile)) || x < r.x || y < r.y || x >= r.x + r.w ||
                    y >= r.y + r.h) continue;
                const float nx = (x + 0.5f) / (WIDTH / 2) - 1;
                const float ny = (y + 0.5f) / (HEIGHT / 2) - 1;
                pixel[0] = to_unorm(nx * 0.5f);
                pixel[1] = to_unorm(ny * 0.5f);
                pixel[2] = to_unorm(0.25f);
                pixel[3] = 255;
                tolerance[at] = 1;
            }
            for (const Patch &patch : patches) {
                const Rect &r = patch.rect;
                if (x < r.x || y < r.y || x >= r.x + r.w || y >= r.y + r.h) continue;
                std::memcpy(pixel, patch.color, 4);
                tolerance[at] = 0;
            }
        }
    }
}

static uint32_t tiles(std::initializer_list<int> list)
{
    uint32_t mask = 0;
    for (int tile : list) {
        CHECK(tile >= 0 && tile < TILES);
        mask |= 1u << tile;
    }
    return mask;
}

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

enum { PARAMETER_BYTES = 1024, INDEX_PREFIX_BYTES = 8 };

struct Scene {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass clear_pass = VK_NULL_HANDLE, load_pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    HostBuffer readback, vertices, mirrored, index16, index32;
    // Parameters: indirect arguments, counts and predicates. "source" feeds
    // vkCmdCopyBuffer.
    HostBuffer parameters, source;
};

static void write_vertices(HostBuffer &buffer, bool mirror)
{
    float *out = reinterpret_cast<float *>(buffer.mapped);
    for (int tile = 0; tile < TILES; ++tile) {
        const Rect r = tile_rect(mirror ? TILES - 1 - tile : tile);
        const float x0 = static_cast<float>(r.x) / (WIDTH / 2) - 1;
        const float x1 = static_cast<float>(r.x + r.w) / (WIDTH / 2) - 1;
        const float y0 = static_cast<float>(r.y) / (HEIGHT / 2) - 1;
        const float y1 = static_cast<float>(r.y + r.h) / (HEIGHT / 2) - 1;
        const float corners[6][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}};
        for (auto &corner : corners) {
            *out++ = corner[0];
            *out++ = corner[1];
            *out++ = 0.5f;
            *out++ = 1.0f;
        }
    }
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
static VkRenderPass create_pass(bool load)
{
    VkAttachmentDescription attachment{};
    attachment.format = color_format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = load ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = load ? VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL :
        VK_IMAGE_LAYOUT_UNDEFINED;
    attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    const VkAttachmentReference color{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription subpass{};
    subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    subpass.colorAttachmentCount = 1;
    subpass.pColorAttachments = &color;
    const VkSubpassDependency dependencies[2] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_TRANSFER_READ_BIT,
            VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            VK_ACCESS_TRANSFER_READ_BIT, 0}};
    VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    info.attachmentCount = 1;
    info.pAttachments = &attachment;
    info.subpassCount = 1;
    info.pSubpasses = &subpass;
    info.dependencyCount = 2;
    info.pDependencies = dependencies;
    VkRenderPass pass = VK_NULL_HANDLE;
    OK(vkCreateRenderPass(device, &info, nullptr, &pass));
    return pass;
}

// With "create" the caller makes the call from the filled description.
static VkPipeline create_pipeline(const Scene &scene, VkShaderModule fragment,
    VkPipelineLayout layout,
    const std::function<void(const VkGraphicsPipelineCreateInfo &)> &create = {})
{
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = scene.vertex;
    stages[0].pName = "copyPosition";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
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
    const VkViewport viewport{0, 0, WIDTH, HEIGHT, 0, 1};
    const VkRect2D scissor{{0, 0}, {WIDTH, HEIGHT}};
    VkPipelineViewportStateCreateInfo view{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    view.viewportCount = 1;
    view.pViewports = &viewport;
    view.scissorCount = 1;
    view.pScissors = &scissor;
    VkPipelineRasterizationStateCreateInfo rasterization{
        VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rasterization.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{
        VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState blend_attachment{};
    blend_attachment.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo blend{
        VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments = &blend_attachment;
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.stageCount = 2;
    info.pStages = stages;
    info.pVertexInputState = &input;
    info.pInputAssemblyState = &assembly;
    info.pViewportState = &view;
    info.pRasterizationState = &rasterization;
    info.pMultisampleState = &multisample;
    info.pColorBlendState = &blend;
    info.layout = layout;
    info.renderPass = scene.clear_pass;
    info.basePipelineIndex = -1;
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (create) {
        create(info);
        return pipeline;
    }
    OK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipeline));
    CHECK(pipeline);
    return pipeline;
}

static void create_scene(Scene &scene)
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
    scene.clear_pass = create_pass(false);
    scene.load_pass = create_pass(true);
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = scene.clear_pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &scene.view;
    framebuffer.width = WIDTH;
    framebuffer.height = HEIGHT;
    framebuffer.layers = 1;
    OK(vkCreateFramebuffer(device, &framebuffer, nullptr, &scene.framebuffer));
    scene.vertex = create_module("vertex.spv");
    scene.fragment = create_module("fragment.spv");
    VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    OK(vkCreatePipelineLayout(device, &layout, nullptr, &scene.layout));
    scene.pipeline = create_pipeline(scene, scene.fragment, scene.layout);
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
    scene.mirrored = create_buffer(VERTICES * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    write_vertices(scene.vertices, false);
    write_vertices(scene.mirrored, true);
    // Index i holds i, after a prefix that is bound away and points elsewhere.
    scene.index16 = create_buffer(INDEX_PREFIX_BYTES + VERTICES * 2,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    scene.index32 = create_buffer(INDEX_PREFIX_BYTES + VERTICES * 4,
        VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    for (int i = 0; i < INDEX_PREFIX_BYTES / 2; ++i)
        reinterpret_cast<uint16_t *>(scene.index16.mapped)[i] = static_cast<uint16_t>(66 + i);
    for (int i = 0; i < INDEX_PREFIX_BYTES / 4; ++i)
        reinterpret_cast<uint32_t *>(scene.index32.mapped)[i] = 66 + i;
    for (uint32_t i = 0; i < VERTICES; ++i) {
        reinterpret_cast<uint16_t *>(scene.index16.mapped + INDEX_PREFIX_BYTES)[i] =
            static_cast<uint16_t>(i);
        reinterpret_cast<uint32_t *>(scene.index32.mapped + INDEX_PREFIX_BYTES)[i] = i;
    }
}

static void destroy_scene(Scene &scene)
{
    destroy_buffer(scene.readback);
    destroy_buffer(scene.vertices);
    destroy_buffer(scene.mirrored);
    destroy_buffer(scene.index16);
    destroy_buffer(scene.index32);
    vkDestroyCommandPool(device, scene.pool, nullptr);
    vkDestroyPipeline(device, scene.pipeline, nullptr);
    vkDestroyPipelineLayout(device, scene.layout, nullptr);
    vkDestroyShaderModule(device, scene.fragment, nullptr);
    vkDestroyShaderModule(device, scene.vertex, nullptr);
    vkDestroyFramebuffer(device, scene.framebuffer, nullptr);
    vkDestroyRenderPass(device, scene.load_pass, nullptr);
    vkDestroyRenderPass(device, scene.clear_pass, nullptr);
    vkDestroyImageView(device, scene.view, nullptr);
    vkDestroyImage(device, scene.image, nullptr);
    vkFreeMemory(device, scene.image_memory, nullptr);
}

// ---------------------------------------------------------------------------
// Recording and submission.

static void begin_commands(Scene &scene)
{
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(scene.cmd, &begin));
}

static void begin_pass(Scene &scene, bool load = false)
{
    VkClearValue value{};
    value.color.float32[0] = value.color.float32[2] = value.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = load ? scene.load_pass : scene.clear_pass;
    pass.framebuffer = scene.framebuffer;
    pass.renderArea = {{0, 0}, {WIDTH, HEIGHT}};
    pass.clearValueCount = 1;
    pass.pClearValues = &value;
    vkCmdBeginRenderPass(scene.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
}

static void bind(Scene &scene, VkIndexType type = VK_INDEX_TYPE_UINT16,
    const HostBuffer *vertices = nullptr)
{
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, scene.pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(scene.cmd, 0, 1,
        vertices ? &vertices->buffer : &scene.vertices.buffer, &offset);
    vkCmdBindIndexBuffer(scene.cmd, type == VK_INDEX_TYPE_UINT16 ?
        scene.index16.buffer : scene.index32.buffer, INDEX_PREFIX_BYTES, type);
}

static void barrier(Scene &scene, VkPipelineStageFlags from, VkAccessFlags written,
    VkPipelineStageFlags to, VkAccessFlags read)
{
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = written;
    memory.dstAccessMask = read;
    vkCmdPipelineBarrier(scene.cmd, from, to, 0, 1, &memory, 0, nullptr, 0, nullptr);
}

// Appends the readback and ends the command buffer.
static void end_commands(Scene &scene)
{
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {WIDTH, HEIGHT, 1};
    vkCmdCopyImageToBuffer(scene.cmd, scene.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        scene.readback.buffer, 1, &region);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
    OK(vkEndCommandBuffer(scene.cmd));
}

static unsigned submissions, images_checked;

static void submit(Scene &scene)
{
    // A stale readback cannot satisfy a check.
    std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    fixture::draws.clear();
    fixture::programs.clear();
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

static void check_image(Scene &scene, uint32_t lit, const std::vector<Patch> &patches,
    const char *label, int line)
{
    static unsigned char expected[PIXEL_BYTES], tolerance[PIXELS];
    expected_image(lit, patches, expected, tolerance);
    int wrong = 0, first = -1;
    for (int i = 0; i < PIXELS; ++i) {
        bool same = true;
        for (int c = 0; c < 4; ++c)
            same = same && std::abs(scene.readback.mapped[i * 4 + c] - expected[i * 4 + c]) <=
                tolerance[i];
        if (!same && !wrong++) first = i;
    }
    if (wrong) {
        // Report which rectangle centers are lit.
        uint32_t seen = 0;
        for (int tile = 0; tile < TILES; ++tile) {
            const Rect r = tile_rect(tile);
            const unsigned char *p = scene.readback.mapped + ((r.y + 6) * WIDTH + r.x + 6) * 4;
            if (!(p[0] == 255 && p[1] == 0 && p[2] == 255)) seen |= 1u << tile;
        }
        const unsigned char *a = scene.readback.mapped + first * 4, *e = expected + first * 4;
        std::printf("FAIL line %d (%s): %d pixels differ; lit rectangles 0x%03x, wanted 0x%03x; "
            "first (%d,%d): got %u %u %u %u, expected %u %u %u %u\n", line, label, wrong, seen,
            lit, first % WIDTH, first / WIDTH, a[0], a[1], a[2], a[3], e[0], e[1], e[2], e[3]);
        std::fflush(stdout);
        std::exit(1);
    }
    ++images_checked;
}
#define IMAGE(lit, label) check_image(scene, (lit), {}, (label), __LINE__)

// Offline only: the exact direct draw packets, in order.
static void check_packets(const std::vector<SeenDraw> &wanted, int line)
{
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    bool same = fixture::draws.size() == wanted.size();
    for (size_t i = 0; same && i < wanted.size(); ++i) {
        const SeenDraw &a = fixture::draws[i], &b = wanted[i];
        same = a.first == b.first && a.count == b.count && a.instances == b.instances &&
            a.element_bytes == b.element_bytes && a.vertex_offset == b.vertex_offset;
    }
    if (!same) {
        std::printf("FAIL line %d: draw packets differ; got %u:\n", line,
            static_cast<unsigned>(fixture::draws.size()));
        for (const SeenDraw &d : fixture::draws)
            std::printf("  first=%u count=%u instances=%u element=%u offset=%d\n", d.first,
                d.count, d.instances, d.element_bytes, d.vertex_offset);
        std::exit(1);
    }
#else
    (void)wanted;
    (void)line;
#endif
}
#define PACKETS(...) check_packets(__VA_ARGS__, __LINE__)

// ---------------------------------------------------------------------------
// Parameter records.

static void put(HostBuffer &buffer, VkDeviceSize offset, std::initializer_list<uint32_t> words)
{
    CHECK(offset + words.size() * 4 <= buffer.size);
    std::memcpy(buffer.mapped + offset, words.begin(), words.size() * 4);
}

// VkDrawIndirectCommand for `rects` rectangles starting at rectangle `tile`.
static void put_draw(HostBuffer &buffer, VkDeviceSize offset, int tile, uint32_t instances = 1,
    int rects = 1)
{
    put(buffer, offset, {static_cast<uint32_t>(rects * 6), instances,
        static_cast<uint32_t>(tile * 6), 0});
}

// VkDrawIndexedIndirectCommand: first index 6*block, vertex offset in rectangles.
static void put_indexed(HostBuffer &buffer, VkDeviceSize offset, int block, int shift,
    uint32_t instances = 1, int rects = 1)
{
    put(buffer, offset, {static_cast<uint32_t>(rects * 6), instances,
        static_cast<uint32_t>(block * 6), static_cast<uint32_t>(shift * 6), 0});
}

// Every word pair of the parameter buffer becomes a record drawing `tile`, so a
// read at a wrong offset lights that rectangle or fails the bounds check.
static void fill_decoys(HostBuffer &buffer, int tile)
{
    for (VkDeviceSize at = 0; at + 16 <= buffer.size; at += 16) put_draw(buffer, at, tile);
}

// ---------------------------------------------------------------------------
// vkCmdDrawIndirect.
static void test_indirect(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    // One record at a nonzero offset, between decoys.
    fill_decoys(p, 11);
    put_draw(p, 48, 1);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 48, 1, sizeof(VkDrawIndirectCommand));
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({1}), "single record at offset 48");
    PACKETS({{6, 6, 1, 0, 0}});

    // drawCount 3 with stride 32: the records between them are decoys.
    fill_decoys(p, 11);
    put_draw(p, 64, 0);
    put_draw(p, 96, 5);
    put_draw(p, 128, 10);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 64, 3, 32);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({0, 5, 10}), "three records, stride 32");
    PACKETS({{0, 6, 1, 0, 0}, {30, 6, 1, 0, 0}, {60, 6, 1, 0, 0}});

    // Zero vertex counts and zero instance counts draw nothing; the records
    // after them still run. Several rectangles and instances in one record.
    fill_decoys(p, 11);
    put_draw(p, 0, 2);
    put(p, 16, {0, 1, 18, 0});
    put_draw(p, 32, 4, 0);
    put_draw(p, 48, 6, 3, 2);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 4, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({2, 6, 7}), "zero counts and instances");
    PACKETS({{12, 6, 1, 0, 0}, {36, 12, 3, 0, 0}});

    // drawCount 0 draws nothing; with drawCount 1 the stride is ignored; the
    // indirect draws mix with direct ones in order.
    fill_decoys(p, 11);
    put_draw(p, 16, 3);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDraw(scene.cmd, 6, 1, 48, 0);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 0, 0);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 16, 1, 0);
    vkCmdDraw(scene.cmd, 6, 1, 54, 0);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({8, 3, 9}), "drawCount 0 and ignored stride");
    PACKETS({{48, 6, 1, 0, 0}, {18, 6, 1, 0, 0}, {54, 6, 1, 0, 0}});

    // The draw keeps the vertex buffer bound when it was recorded, and a later
    // pass that loads the target keeps the earlier rectangles.
    put_draw(p, 0, 0);
    put_draw(p, 16, 1);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
    bind(scene, VK_INDEX_TYPE_UINT16, &scene.mirrored);
    vkCmdEndRenderPass(scene.cmd);
    begin_pass(scene, true);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 16, 1, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({0, TILES - 2}), "bound vertex buffer at record time");
    std::printf("PASS indirect\n");
}

// vkCmdDrawIndexedIndirect with 16- and 32-bit indices.
static void test_indexed(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    for (VkIndexType type : {VK_INDEX_TYPE_UINT16, VK_INDEX_TYPE_UINT32}) {
        const uint32_t element = type == VK_INDEX_TYPE_UINT16 ? 2u : 4u;
        // First index only, positive vertex offset, negative vertex offset,
        // with a stride of 32 bytes over decoy records.
        fill_decoys(p, 11);
        put_indexed(p, 32, 2, 0);
        put_indexed(p, 64, 0, 5);
        put_indexed(p, 96, 9, -8);
        put_indexed(p, 128, 6, 1, 0);
        put_indexed(p, 160, 6, 4, 2);
        begin_commands(scene);
        begin_pass(scene);
        bind(scene, type);
        vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 32, 5, 32);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        submit(scene);
        IMAGE(tiles({2, 5, 1, 10}), type == VK_INDEX_TYPE_UINT16 ? "uint16" : "uint32");
        PACKETS({{12, 6, 1, element, 0}, {0, 6, 1, element, 30}, {54, 6, 1, element, -48},
            {36, 6, 2, element, 24}});

        // One record, stride ignored, offset past a decoy.
        fill_decoys(p, 11);
        put_indexed(p, 20, 7, 0, 1, 2);
        begin_commands(scene);
        begin_pass(scene);
        bind(scene, type);
        vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 20, 1, 0);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        submit(scene);
        IMAGE(tiles({7, 8}), "single indexed record");
        PACKETS({{42, 12, 1, element, 0}});
    }
    std::printf("PASS indexed\n");
}

// The parameters are those in the buffer when the draw executes.
static void test_late_read(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    // Host writes after vkEndCommandBuffer, then again before resubmitting.
    put_draw(p, 0, 0);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    put_draw(p, 0, 3);
    submit(scene);
    IMAGE(tiles({3}), "host write after recording");
    put_draw(p, 0, 6, 1, 2);
    submit(scene);
    IMAGE(tiles({6, 7}), "same command buffer, new parameters");
    put_draw(p, 0, 6, 0);
    submit(scene);
    IMAGE(0, "same command buffer, zero instances");

    // vkCmdUpdateBuffer in the same command buffer writes the parameters.
    put_draw(p, 0, 0);
    begin_commands(scene);
    const VkDrawIndirectCommand updated{6, 1, 4 * 6, 0};
    vkCmdUpdateBuffer(scene.cmd, p.buffer, 0, sizeof(updated), &updated);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({4}), "parameters written by vkCmdUpdateBuffer");

    // vkCmdCopyBuffer writes indexed parameters; the host changes the copy
    // source after recording.
    put_indexed(p, 64, 0, 0);
    put_indexed(scene.source, 0, 0, 0);
    begin_commands(scene);
    const VkBufferCopy copy{0, 64, sizeof(VkDrawIndexedIndirectCommand)};
    vkCmdCopyBuffer(scene.cmd, scene.source.buffer, p.buffer, 1, &copy);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 64, 1, 20);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    put_indexed(scene.source, 0, 3, 6);
    submit(scene);
    IMAGE(tiles({9}), "parameters written by vkCmdCopyBuffer");

    // Two passes read the same words; a transfer in between changes them. Each
    // draw sees the value that precedes it.
    put_draw(p, 0, 1);
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
    vkCmdEndRenderPass(scene.cmd);
    barrier(scene, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0);
    const VkDrawIndirectCommand second{6, 1, 2 * 6, 0};
    vkCmdUpdateBuffer(scene.cmd, p.buffer, 0, sizeof(second), &second);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    begin_pass(scene, true);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    put_draw(p, 0, 1);
    submit(scene);
    IMAGE(tiles({1, 2}), "one buffer, two values in one submission");
    PACKETS({{6, 6, 1, 0, 0}, {12, 6, 1, 0, 0}});
    std::printf("PASS late-read\n");
}

// VK_KHR_draw_indirect_count and VK_AMD_draw_indirect_count. vk.xml declares
// both pairs aliases of the core 1.2 commands.
struct CountCommands {
    const char *spelling;
    PFN_vkCmdDrawIndirectCountKHR draw;
    PFN_vkCmdDrawIndexedIndirectCountKHR indexed;
};
static CountCommands khr_count()
{
    return {"KHR", vkCmdDrawIndirectCountKHR, vkCmdDrawIndexedIndirectCountKHR};
}
// Resolved where used, not in DRAW_FUNCTIONS: a device needs VK_AMD_draw_indirect_count
// only for the checks that call these.
static CountCommands amd_count()
{
    const CountCommands out{"AMD",
        reinterpret_cast<PFN_vkCmdDrawIndirectCountAMD>(
            vkGetDeviceProcAddr(device, "vkCmdDrawIndirectCountAMD")),
        reinterpret_cast<PFN_vkCmdDrawIndexedIndirectCountAMD>(
            vkGetDeviceProcAddr(device, "vkCmdDrawIndexedIndirectCountAMD"))};
    CHECK(out.draw && out.indexed);
    return out;
}

static void test_count(Scene &scene, const CountCommands &commands)
{
    HostBuffer &p = scene.parameters;
    for (int indexed = 0; indexed < 2; ++indexed) {
        // Six records at 128; the count is the word at 516 between decoys.
        fill_decoys(p, 11);
        const uint32_t stride = indexed ? 32 : 24;
        for (int i = 0; i < 6; ++i) {
            if (indexed) put_indexed(p, 128 + i * stride, 6, i - 6);
            else put_draw(p, 128 + i * stride, i);
        }
        const auto record = [&](uint32_t max_draws) {
            begin_commands(scene);
            begin_pass(scene);
            bind(scene);
            (indexed ? commands.indexed : commands.draw)(scene.cmd, p.buffer, 128,
                p.buffer, 516, max_draws, stride);
            vkCmdEndRenderPass(scene.cmd);
            end_commands(scene);
        };
        // The first "draws" records, one packet each, in record order.
        const auto packets = [&](uint32_t draws) {
            std::vector<SeenDraw> wanted;
            for (uint32_t i = 0; i < draws; ++i)
                wanted.push_back(indexed ?
                    SeenDraw{36, 6, 1, 2, (static_cast<int32_t>(i) - 6) * 6} :
                    SeenDraw{i * 6, 6, 1, 0, 0});
            return wanted;
        };
        record(6);
        // One recording; the count in the buffer decides.
        const uint32_t counts[] = {0, 1, 3, 6, 2};
        for (uint32_t value : counts) {
            put(p, 512, {5, value, 5});
            submit(scene);
            IMAGE((1u << value) - 1, indexed ? "indexed count" : "count");
            PACKETS(packets(value));
        }
        // A larger count is clamped to maxDrawCount; maxDrawCount 0 draws
        // nothing.
        record(4);
        put(p, 512, {1, 100, 1});
        submit(scene);
        IMAGE(0xf, "count above maxDrawCount");
        PACKETS(packets(4));
        record(0);
        submit(scene);
        IMAGE(0, "maxDrawCount 0");
    }

    // The count is written by vkCmdFillBuffer in the same command buffer, into
    // its own buffer; one record has maxDrawCount 1 and an ignored count above.
    fill_decoys(p, 11);
    for (int i = 0; i < 4; ++i) put_draw(p, i * 16, 4 + i);
    put(scene.source, 8, {4});
    begin_commands(scene);
    vkCmdFillBuffer(scene.cmd, scene.source.buffer, 8, 4, 2);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    begin_pass(scene);
    bind(scene);
    commands.draw(scene.cmd, p.buffer, 0, scene.source.buffer, 8, 4, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({4, 5}), "count written by vkCmdFillBuffer");
    PACKETS({{24, 6, 1, 0, 0}, {30, 6, 1, 0, 0}});
    std::printf("PASS count %s\n", commands.spelling);
}

// VK_EXT_multi_draw. The arrays are consumed by the call itself.
static void test_multi(Scene &scene)
{
    // Stride 20 over VkMultiDrawInfoEXT; the gaps would draw rectangle 11.
    uint32_t array[5 * 4];
    const auto reset = [&] {
        for (int i = 0; i < 20; i += 2) {
            array[i] = 66;
            array[i + 1] = 6;
        }
    };
    reset();
    const int wanted[] = {1, 4, 6};
    for (int i = 0; i < 3; ++i) {
        array[i * 5] = wanted[i] * 6;
        array[i * 5 + 1] = 6;
    }
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawMultiEXT(scene.cmd, 3, reinterpret_cast<const VkMultiDrawInfoEXT *>(array),
        1, 0, 20);
    reset();
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({1, 4, 6}), "multi draw, stride 20");
    PACKETS({{6, 6, 1, 0, 0}, {24, 6, 1, 0, 0}, {36, 6, 1, 0, 0}});

    // Tightly packed, two instances; a zero vertex count in the middle; then
    // calls that draw nothing: drawCount 0 and instanceCount 0.
    const VkMultiDrawInfoEXT packed[3] = {{9 * 6, 6}, {5 * 6, 0}, {2 * 6, 12}};
    const VkMultiDrawInfoEXT hidden[1] = {{66, 6}};
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDrawMultiEXT(scene.cmd, 3, packed, 2, 0, sizeof(packed[0]));
    vkCmdDrawMultiEXT(scene.cmd, 0, hidden, 1, 0, sizeof(hidden[0]));
    vkCmdDrawMultiEXT(scene.cmd, 1, hidden, 0, 0, sizeof(hidden[0]));
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({9, 2, 3}), "packed multi draw");
    PACKETS({{54, 6, 2, 0, 0}, {12, 12, 2, 0, 0}});

    for (VkIndexType type : {VK_INDEX_TYPE_UINT16, VK_INDEX_TYPE_UINT32}) {
        const uint32_t element = type == VK_INDEX_TYPE_UINT16 ? 2u : 4u;
        // Without pVertexOffset each element's offset applies.
        VkMultiDrawIndexedInfoEXT each[3] = {{0, 6, 2 * 6}, {12, 6, 3 * 6}, {54, 6, -8 * 6}};
        begin_commands(scene);
        begin_pass(scene);
        bind(scene, type);
        vkCmdDrawMultiIndexedEXT(scene.cmd, 3, each, 1, 0, sizeof(each[0]), nullptr);
        std::memset(each, 0, sizeof(each));
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        submit(scene);
        IMAGE(tiles({2, 5, 1}), "indexed multi draw, element offsets");
        PACKETS({{0, 6, 1, element, 12}, {12, 6, 1, element, 18}, {54, 6, 1, element, -48}});

        // With pVertexOffset it replaces them; they would draw elsewhere. The
        // stride is 24 over a 12-byte structure.
        uint32_t spread[6 * 3];
        for (int i = 0; i < 18; i += 3) {
            spread[i] = 54;
            spread[i + 1] = 6;
            spread[i + 2] = 12;
        }
        const int blocks[] = {0, 4, 6};
        for (int i = 0; i < 3; ++i) {
            spread[i * 6] = blocks[i] * 6;
            spread[i * 6 + 1] = 6;
            spread[i * 6 + 2] = 30; // ignored; in range even if it were used
        }
        int32_t shift = 2 * 6;
        begin_commands(scene);
        begin_pass(scene);
        bind(scene, type);
        vkCmdDrawMultiIndexedEXT(scene.cmd, 3,
            reinterpret_cast<const VkMultiDrawIndexedInfoEXT *>(spread), 1, 0, 24, &shift);
        shift = 0;
        std::memset(spread, 0, sizeof(spread));
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        submit(scene);
        IMAGE(tiles({2, 6, 8}), "indexed multi draw, shared offset");
        PACKETS({{0, 6, 1, element, 12}, {24, 6, 1, element, 12}, {36, 6, 1, element, 12}});
    }
    std::printf("PASS multi\n");
}

static void begin_conditional(Scene &scene, VkDeviceSize offset, bool inverted)
{
    VkConditionalRenderingBeginInfoEXT info{
        VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
    info.buffer = scene.source.buffer;
    info.offset = offset;
    info.flags = inverted ? VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0;
    vkCmdBeginConditionalRenderingEXT(scene.cmd, &info);
}

static void clear_rect(Scene &scene, const Patch &patch)
{
    VkClearAttachment attachment{};
    attachment.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    for (int c = 0; c < 4; ++c)
        attachment.clearValue.color.float32[c] = patch.color[c] / 255.0f;
    const VkClearRect rect{{{patch.rect.x, patch.rect.y},
        {static_cast<uint32_t>(patch.rect.w), static_cast<uint32_t>(patch.rect.h)}}, 0, 1};
    vkCmdClearAttachments(scene.cmd, 1, &attachment, 1, &rect);
}

// VK_EXT_conditional_rendering. Predicates live in "source".
static void test_conditional(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    put_draw(p, 0, 3);
    put_indexed(p, 32, 0, 4);
    put_draw(p, 64, 5);
    put(p, 96, {1});
    const Patch inside{{50, 34, 4, 4}, {0, 255, 0, 255}};
    const Patch outside{{57, 41, 4, 4}, {0, 0, 255, 255}};
    // Every rendering command of the profile inside one block, with a draw
    // before it and a draw and a clear after it.
    for (int inverted = 0; inverted < 2; ++inverted) {
        begin_commands(scene);
        begin_pass(scene);
        bind(scene);
        vkCmdDraw(scene.cmd, 6, 1, 0, 0);
        begin_conditional(scene, 4, inverted != 0);
        vkCmdDraw(scene.cmd, 6, 1, 1 * 6, 0);
        vkCmdDrawIndexed(scene.cmd, 6, 1, 2 * 6, 0, 0);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
        vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 32, 1, 20);
        vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 64, p.buffer, 96, 1, 16);
        const VkMultiDrawInfoEXT multi{6 * 6, 6};
        vkCmdDrawMultiEXT(scene.cmd, 1, &multi, 1, 0, sizeof(multi));
        const VkMultiDrawIndexedInfoEXT multi_indexed{0, 6, 7 * 6};
        vkCmdDrawMultiIndexedEXT(scene.cmd, 1, &multi_indexed, 1, 0, sizeof(multi_indexed),
            nullptr);
        clear_rect(scene, inside);
        vkCmdEndConditionalRenderingEXT(scene.cmd);
        vkCmdDraw(scene.cmd, 6, 1, 8 * 6, 0);
        clear_rect(scene, outside);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        // The whole 32-bit word is the predicate; its neighbors say otherwise.
        const uint32_t values[] = {0, 1, 0x100, 0x80000000u, 0};
        for (uint32_t value : values) {
            put(scene.source, 0, {value ? 0u : 1u, value, value ? 0u : 1u});
            submit(scene);
            const bool runs = (value != 0) != (inverted != 0);
            if (runs)
                check_image(scene, tiles({0, 1, 2, 3, 4, 5, 6, 7, 8}), {inside, outside},
                    "block executes", __LINE__);
            else
                check_image(scene, tiles({0, 8}), {outside}, "block discarded", __LINE__);
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
            CHECK(fixture::draws.size() == (runs ? 9u : 2u));
#endif
        }
    }

    // A block around a whole render pass discards its draws and clears of
    // attachments but not the load operation: the target is cleared. Transfers
    // are not affected either.
    put(scene.source, 0, {1, 1, 0, 0});
    put(p, 512, {0x11111111});
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdDraw(scene.cmd, VERTICES, 1, 0, 0);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE((1u << TILES) - 1, "all rectangles before the discarded pass");
    begin_commands(scene);
    begin_conditional(scene, 8, false);
    const uint32_t written = 0x22222222;
    vkCmdUpdateBuffer(scene.cmd, p.buffer, 512, 4, &written);
    begin_pass(scene);
    bind(scene);
    vkCmdDraw(scene.cmd, 6, 1, 0, 0);
    clear_rect(scene, inside);
    vkCmdEndRenderPass(scene.cmd);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(0, "load operation runs in a discarded block");
    CHECK(p.words()[128] == written);

    // Two blocks in one pass with different predicates, then an inverted one.
    put(scene.source, 0, {0, 1});
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    begin_conditional(scene, 0, false);
    vkCmdDraw(scene.cmd, 6, 1, 0, 0);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    begin_conditional(scene, 4, false);
    vkCmdDraw(scene.cmd, 6, 1, 1 * 6, 0);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    begin_conditional(scene, 0, true);
    vkCmdDraw(scene.cmd, 6, 1, 2 * 6, 0);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({1, 2}), "three blocks");

    // A transfer in the same command buffer writes the predicate.
    put(scene.source, 0, {0, 0});
    begin_commands(scene);
    vkCmdFillBuffer(scene.cmd, scene.source.buffer, 4, 4, 7);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT,
        VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT);
    begin_pass(scene);
    bind(scene);
    begin_conditional(scene, 4, false);
    vkCmdDraw(scene.cmd, 6, 1, 10 * 6, 0);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({10}), "predicate written by vkCmdFillBuffer");
    std::printf("PASS conditional\n");
}

// Indirect and counted draws with a uniform buffer: each GPU draw made from
// one recorded command gets the descriptor bound when it was recorded.
static void test_uniform(Scene &scene)
{
    HostBuffer colors = create_buffer(272, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const float red[4] = {1, 0, 0, 1}, green[4] = {0, 1, 0, 1};
    std::memcpy(colors.mapped, red, sizeof(red));
    std::memcpy(colors.mapped + 256, green, sizeof(green));
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    OK(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &set_layout));
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &set_layout;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    OK(vkCreatePipelineLayout(device, &layout_info, nullptr, &layout));
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = 2;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    OK(vkCreateDescriptorPool(device, &pool_info, nullptr, &pool));
    const VkDescriptorSetLayout layouts[2] = {set_layout, set_layout};
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = pool;
    allocate.descriptorSetCount = 2;
    allocate.pSetLayouts = layouts;
    VkDescriptorSet sets[2];
    OK(vkAllocateDescriptorSets(device, &allocate, sets));
    for (int i = 0; i < 2; ++i) {
        const VkDescriptorBufferInfo range{colors.buffer, i ? 256u : 0u, 16};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        write.pBufferInfo = &range;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
    VkShaderModule fragment = create_module("uniform.spv");
    VkPipeline pipeline = create_pipeline(scene, fragment, layout);

    HostBuffer &p = scene.parameters;
    fill_decoys(p, 11);
    put_draw(p, 0, 1);
    put_draw(p, 16, 5);
    put_indexed(p, 32, 0, 7);
    put_draw(p, 64, 2);
    put_draw(p, 80, 3);
    put(p, 96, {2});
    put_draw(p, 112, 9);
    put(scene.source, 0, {0});
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
        &sets[1], 0, nullptr);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 2, 16);
    vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 32, 1, 20);
    vkCmdBindDescriptorSets(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1,
        &sets[0], 0, nullptr);
    vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 64, p.buffer, 96, 2, 16);
    begin_conditional(scene, 0, false);
    vkCmdDrawIndirect(scene.cmd, p.buffer, 112, 1, 16);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    std::vector<Patch> expected;
    for (int tile : {1, 5, 7}) expected.push_back({tile_rect(tile), {0, 255, 0, 255}});
    for (int tile : {2, 3}) expected.push_back({tile_rect(tile), {255, 0, 0, 255}});
    check_image(scene, 0, expected, "indirect draws with uniform buffers", __LINE__);

    vkDestroyPipeline(device, pipeline, nullptr);
    vkDestroyShaderModule(device, fragment, nullptr);
    vkDestroyDescriptorPool(device, pool, nullptr);
    vkDestroyPipelineLayout(device, layout, nullptr);
    vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
    destroy_buffer(colors);
    std::printf("PASS uniform\n");
}

// ---------------------------------------------------------------------------
// Extension, feature and dispatch reporting.

struct DeviceRequest {
    uint32_t extensions = ALL_EXTENSIONS; // bit i enables extension_names[i]
};

static VkResult try_device(const DeviceRequest &request, const VkPhysicalDeviceFeatures *features,
    const void *next, VkDevice *out)
{
    std::vector<const char *> names{VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    for (int i = 0; i < EXTENSIONS; ++i)
        if (request.extensions & (1u << i)) names.push_back(extension_names[i]);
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
    info.pEnabledFeatures = features;
    return vkCreateDevice(physical, &info, nullptr, out);
}

static uint32_t advertised_extensions()
{
    uint32_t count = 0;
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> list(count);
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()));
    uint32_t mask = 0;
    for (const auto &item : list)
        for (int i = 0; i < EXTENSIONS; ++i)
            if (!std::strcmp(item.extensionName, extension_names[i])) {
                CHECK(!(mask & (1u << i)) && item.specVersion == extension_versions[i]);
                mask |= 1u << i;
            }
    // A short array reports VK_INCOMPLETE and writes only what fits.
    for (uint32_t capacity = 0; capacity < count; ++capacity) {
        std::vector<VkExtensionProperties> part(count + 1);
        std::memset(part.data(), 0x5a, part.size() * sizeof(part[0]));
        uint32_t written = capacity;
        CHECK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &written, part.data()) ==
            VK_INCOMPLETE);
        CHECK(written == capacity);
        CHECK(static_cast<unsigned char>(part[capacity].extensionName[0]) == 0x5a);
        for (uint32_t i = 0; i < written; ++i)
            CHECK(!std::strcmp(part[i].extensionName, list[i].extensionName));
    }
    return mask;
}

struct Reported {
    VkPhysicalDeviceFeatures core;
    VkBool32 conditional, inherited, multi;
    uint32_t max_multi, max_indirect;
};

static Reported query_reported()
{
    Reported out{};
    vkGetPhysicalDeviceFeatures(physical, &out.core);
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    VkPhysicalDeviceMultiDrawFeaturesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT, &conditional};
    VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &multi};
    std::memset(&features.features, 0x5a, sizeof(features.features));
    conditional.conditionalRendering = conditional.inheritedConditionalRendering = 7;
    multi.multiDraw = 7;
    vkGetPhysicalDeviceFeatures2KHR(physical, &features);
    CHECK(features.pNext == &multi && multi.pNext == &conditional);
    CHECK(!std::memcmp(&features.features, &out.core, sizeof(out.core)));
    out.conditional = conditional.conditionalRendering;
    out.inherited = conditional.inheritedConditionalRendering;
    out.multi = multi.multiDraw;
    VkPhysicalDeviceMultiDrawPropertiesEXT limits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &limits};
    limits.maxMultiDrawCount = 7;
    vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    CHECK(properties.pNext == &limits);
    out.max_multi = limits.maxMultiDrawCount;
    out.max_indirect = properties.properties.limits.maxDrawIndirectCount;
    return out;
}

// A graphics queue still admits graphics semaphore wait stages when ordered
// attachment work is unavailable. Barriers use the transfer validator on that profile.
static void check_sync_off(VkDevice created, bool graphics_queue)
{
#define PROC(name) const auto name = reinterpret_cast<PFN_##name>( \
        vkGetDeviceProcAddr(created, #name)); CHECK(name)
    PROC(vkCreateCommandPool); PROC(vkDestroyCommandPool); PROC(vkAllocateCommandBuffers);
    PROC(vkBeginCommandBuffer); PROC(vkEndCommandBuffer); PROC(vkCmdPipelineBarrier);
    PROC(vkResetCommandBuffer); PROC(vkGetDeviceQueue); PROC(vkQueueSubmit);
    PROC(vkCreateSemaphore); PROC(vkDestroySemaphore); PROC(vkQueueWaitIdle);
#undef PROC
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = family;
    VkCommandPool pool = VK_NULL_HANDLE;
    OK(vkCreateCommandPool(created, &pool_info, nullptr, &pool));
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    VkCommandBuffer buffer = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(created, &allocate, &buffer));
    const VkPipelineStageFlags indirect = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
        conditional = VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT,
        graphics = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
        all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    const VkAccessFlags read_indirect = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
        read_conditional = VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT;
    struct Case { VkPipelineStageFlags to; VkAccessFlags read; bool compute_accepts; };
    const Case cases[] = {{all, read_indirect, true}, {indirect, read_indirect, true},
        {indirect, 0, true}, {graphics, 0, false}, {all, read_conditional, false},
        {conditional, 0, false}, {transfer, read_indirect, false},
        {graphics, read_indirect, false}};
    for (const Case &one : cases) {
        OK(vkResetCommandBuffer(buffer, 0));
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(buffer, &begin));
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        memory.dstAccessMask = one.read;
        vkCmdPipelineBarrier(buffer, transfer, one.to, 0, 1, &memory, 0, nullptr, 0, nullptr);
        const bool accepted = vkEndCommandBuffer(buffer) == VK_SUCCESS;
        std::printf("sync-off barrier stage=0x%x access=0x%x %s\n", one.to, one.read,
            accepted ? "accepted" : "refused");
        CHECK(accepted == (compute_queue && one.compute_accepts));
    }
    VkQueue first = VK_NULL_HANDLE;
    vkGetDeviceQueue(created, family, 0, &first);
    for (const VkPipelineStageFlags stage : {indirect, conditional, graphics, transfer}) {
        VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        OK(vkCreateSemaphore(created, &semaphore_info, nullptr, &semaphore));
        VkSubmitInfo signal{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        signal.signalSemaphoreCount = 1;
        signal.pSignalSemaphores = &semaphore;
        OK(vkQueueSubmit(first, 1, &signal, VK_NULL_HANDLE));
        VkSubmitInfo wait{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        wait.waitSemaphoreCount = 1;
        wait.pWaitSemaphores = &semaphore;
        wait.pWaitDstStageMask = &stage;
        const bool accepted = vkQueueSubmit(first, 1, &wait, VK_NULL_HANDLE) == VK_SUCCESS;
        std::printf("sync-off wait stage=0x%x %s\n", stage, accepted ? "accepted" : "refused");
        CHECK(accepted == (stage == transfer ||
            (stage == indirect && (compute_queue || graphics_queue)) ||
            (stage == graphics && graphics_queue)));
        OK(vkQueueWaitIdle(first));
        vkDestroySemaphore(created, semaphore, nullptr);
    }
    vkDestroyCommandPool(created, pool, nullptr);
}

// A device without the capability offers nothing of this group. The feature
// structures of unsupported extensions are not chained.
static void check_not_offered(bool graphics_queue)
{
    VkPhysicalDeviceFeatures core{};
    vkGetPhysicalDeviceFeatures(physical, &core);
    CHECK(!core.multiDrawIndirect);
    // 1 is required where multiDrawIndirect is not offered.
    VkPhysicalDeviceProperties limits{};
    vkGetPhysicalDeviceProperties(physical, &limits);
    CHECK(limits.limits.maxDrawIndirectCount == 1);
    for (int i = 0; i < EXTENSIONS; ++i) {
        DeviceRequest request;
        request.extensions = 1u << i;
        VkDevice refused = VK_NULL_HANDLE;
        CHECK(try_device(request, nullptr, nullptr, &refused) == VK_ERROR_EXTENSION_NOT_PRESENT);
        CHECK(!refused);
    }
    VkPhysicalDeviceFeatures wanted{};
    wanted.multiDrawIndirect = VK_TRUE;
    DeviceRequest plain;
    plain.extensions = 0;
    VkDevice created = VK_NULL_HANDLE;
    CHECK(try_device(plain, &wanted, nullptr, &created) == VK_ERROR_FEATURE_NOT_PRESENT);
    OK(try_device(plain, nullptr, nullptr, &created));
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
        vkGetDeviceProcAddr(created, "vkDestroyDevice"));
    for (auto &pair : extension_commands)
        for (const char *name : pair) {
            CHECK(!vkGetDeviceProcAddr(created, name));
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
            // The driver's own instance lookup. A loader returns trampolines.
            CHECK(!gipa(instance, name));
#endif
        }
    for (const char *name : {"vkCmdDrawIndirect", "vkCmdDrawIndexedIndirect",
            "vkCmdDrawIndirectCount", "vkCmdDrawIndexedIndirectCount"})
        CHECK(!vkGetDeviceProcAddr(created, name));
    check_sync_off(created, graphics_queue);
    destroy(created, nullptr);
}

// Defined with the later groups.
static void with_device(const VkPhysicalDeviceFeatures *features, const void *next,
    const std::function<void(Scene &)> &body, uint32_t extensions);
static void run_pass(Scene &scene, const std::function<void()> &draws);

static void test_gating()
{
    const uint32_t mask = advertised_extensions();
    const Reported reported = query_reported();
    CHECK(mask == ALL_EXTENSIONS);
    CHECK(reported.core.multiDrawIndirect && reported.conditional && !reported.inherited &&
        reported.multi);
    CHECK(reported.max_multi == 2048 && reported.max_indirect == 65535);

    // Each extension alone: its commands resolve, the others' do not. The core
    // 1.0 commands need no extension; the 1.2 names stay absent on this 1.0
    // device.
    for (int enabled = -1; enabled < EXTENSIONS; ++enabled) {
        DeviceRequest request;
        request.extensions = enabled < 0 ? 0u : 1u << enabled;
        VkDevice created = VK_NULL_HANDLE;
        OK(try_device(request, nullptr, nullptr, &created));
        for (int i = 0; i < EXTENSIONS; ++i)
            for (const char *name : extension_commands[i]) {
                const bool found = vkGetDeviceProcAddr(created, name) != nullptr;
                if (found != (i == enabled)) {
                    std::printf("FAIL line %d: %s %s with extension %d\n", __LINE__, name,
                        found ? "resolved" : "missing", enabled);
                    std::exit(1);
                }
                CHECK(gipa(instance, name));
            }
        CHECK(vkGetDeviceProcAddr(created, "vkCmdDrawIndirect") &&
            vkGetDeviceProcAddr(created, "vkCmdDrawIndexedIndirect"));
        CHECK(!vkGetDeviceProcAddr(created, "vkCmdDrawIndirectCount") &&
            !vkGetDeviceProcAddr(created, "vkCmdDrawIndexedIndirectCount"));
        const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
            vkGetDeviceProcAddr(created, "vkDestroyDevice"));
        destroy(created, nullptr);
    }

    // Feature chains are accepted on device creation, with the features either
    // in pEnabledFeatures or in VkPhysicalDeviceFeatures2.
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    conditional.conditionalRendering = VK_TRUE;
    VkPhysicalDeviceMultiDrawFeaturesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT, &conditional};
    multi.multiDraw = VK_TRUE;
    VkPhysicalDeviceFeatures core{};
    core.multiDrawIndirect = VK_TRUE;
    VkDevice created = VK_NULL_HANDLE;
    DeviceRequest all;
    OK(try_device(all, &core, &multi, &created));
    reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(created, "vkDestroyDevice"))(
        created, nullptr);
    {
        VkPhysicalDeviceFeatures2 wrapped{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &multi};
        wrapped.features = core;
        created = VK_NULL_HANDLE;
        OK(try_device(all, nullptr, &wrapped, &created));
        reinterpret_cast<PFN_vkDestroyDevice>(vkGetDeviceProcAddr(created, "vkDestroyDevice"))(
            created, nullptr);
        wrapped.features.geometryShader = VK_TRUE;
        VkDevice refused = VK_NULL_HANDLE;
        CHECK(try_device(all, nullptr, &wrapped, &refused) == VK_ERROR_FEATURE_NOT_PRESENT);
    }
    // Features that are not offered are refused.
    conditional.inheritedConditionalRendering = VK_TRUE;
    VkDevice refused = VK_NULL_HANDLE;
    CHECK(try_device(all, nullptr, &multi, &refused) == VK_ERROR_FEATURE_NOT_PRESENT);
    VkPhysicalDeviceFeatures other = core;
    other.drawIndirectFirstInstance = VK_TRUE;
    if (reported.core.drawIndirectFirstInstance) {
        // Offered where the packet path honours firstInstance: a device enabling
        // it is created, and an indirect record with a nonzero firstInstance
        // draws its rectangle like one with firstInstance 0.
        with_device(&other, nullptr, [](Scene &scene) {
            HostBuffer &p = scene.parameters;
            fill_decoys(p, 11);
            put(p, 0, {6, 1, 4 * 6, 7});
            run_pass(scene, [&] { vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16); });
            IMAGE(tiles({4}), "indirect draw with firstInstance 7");
        }, ALL_EXTENSIONS);
        std::printf("gating: drawIndirectFirstInstance reported; firstInstance 7 drawn\n");
    } else {
        CHECK(try_device(all, &other, nullptr, &refused) == VK_ERROR_FEATURE_NOT_PRESENT);
    }
    CHECK(!refused);
    std::printf("PASS gating\n");
}

// ---------------------------------------------------------------------------
// Helpers of the groups added after the G03-07 review. Calls that break a valid
// usage rule are only how this driver answers them: they print POLICY lines and
// are not evidence of anything the specification requires.

static void refused_recording(Scene &scene, const char *label, int line,
    const std::function<void()> &record)
{
    begin_commands(scene);
    record();
    const VkResult result = vkEndCommandBuffer(scene.cmd);
    if (result == VK_SUCCESS) {
        std::printf("FAIL line %d (%s): recording succeeded\n", line, label);
        std::exit(1);
    }
}
#define REFUSED(label, ...) refused_recording(scene, (label), __LINE__, __VA_ARGS__)

// One pass that records "draws", then the readback.
static void run_pass(Scene &scene, const std::function<void()> &draws)
{
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    draws();
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
}

// Submits the command buffers in one VkSubmitInfo, in order.
static VkResult submit_list(const VkCommandBuffer *buffers, uint32_t count,
    VkSemaphore wait = VK_NULL_HANDLE, VkPipelineStageFlags wait_stage = 0)
{
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    OK(vkCreateFence(device, &info, nullptr, &fence));
    VkSubmitInfo work{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    work.commandBufferCount = count;
    work.pCommandBuffers = buffers;
    if (wait) {
        work.waitSemaphoreCount = 1;
        work.pWaitSemaphores = &wait;
        work.pWaitDstStageMask = &wait_stage;
    }
    const VkResult result = vkQueueSubmit(queue, 1, &work, fence);
    if (result == VK_SUCCESS) {
        OK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
        ++submissions;
    }
    vkDestroyFence(device, fence, nullptr);
    return result;
}

static VkCommandBuffer new_command_buffer(Scene &scene, VkCommandBufferLevel level)
{
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = scene.pool;
    allocate.level = level;
    allocate.commandBufferCount = 1;
    VkCommandBuffer out = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(device, &allocate, &out));
    return out;
}

// ---------------------------------------------------------------------------
// Review item 1: the stride rules of the draw count forms.

// One element at the very end of a committed page, followed by a page that may
// not be read: only the element itself can be addressed.
struct GuardedBytes {
    unsigned char *pages = nullptr;
    void *end(size_t bytes) const { return pages + 4096 - bytes; }
    GuardedBytes()
    {
        pages = static_cast<unsigned char *>(VirtualAlloc(nullptr, 8192,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
        CHECK(pages);
        DWORD old = 0;
        CHECK(VirtualProtect(pages + 4096, 4096, PAGE_NOACCESS, &old));
    }
    ~GuardedBytes() { VirtualFree(pages, 0, MEM_RELEASE); }
};

static void test_stride(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    GuardedBytes guarded;
    // vkCmdDrawMultiEXT and vkCmdDrawMultiIndexedEXT with one element: the
    // stride is not used, so any value is valid.
    for (const uint32_t stride : {1u, 0u, 2u, 3u, 5u, 4096u}) {
        auto *one = static_cast<VkMultiDrawInfoEXT *>(guarded.end(sizeof(VkMultiDrawInfoEXT)));
        *one = {7 * 6, 6};
        run_pass(scene, [&] { vkCmdDrawMultiEXT(scene.cmd, 1, one, 1, 0, stride); });
        IMAGE(tiles({7}), "multi draw, one element, unused stride");
        PACKETS({{42, 6, 1, 0, 0}});
        auto *indexed = static_cast<VkMultiDrawIndexedInfoEXT *>(
            guarded.end(sizeof(VkMultiDrawIndexedInfoEXT)));
        *indexed = {0, 6, 3 * 6};
        run_pass(scene, [&] {
            vkCmdDrawMultiIndexedEXT(scene.cmd, 1, indexed, 1, 0, stride, nullptr);
        });
        IMAGE(tiles({3}), "indexed multi draw, one element, unused stride");
        const int32_t shared = 9 * 6;
        run_pass(scene, [&] {
            vkCmdDrawMultiIndexedEXT(scene.cmd, 1, indexed, 1, 0, stride, &shared);
        });
        IMAGE(tiles({9}), "indexed multi draw, one element, shared offset");
    }
    // No element: nothing is read, whatever the stride; and a nonzero
    // firstInstance, which nothing on this profile can observe (a shader that
    // reads draw ids is refused at pipeline creation).
    const VkMultiDrawInfoEXT five{5 * 6, 6};
    run_pass(scene, [&] {
        vkCmdDrawMultiEXT(scene.cmd, 0, nullptr, 1, 0, 1);
        vkCmdDrawMultiIndexedEXT(scene.cmd, 0, nullptr, 1, 0, 3, nullptr);
        vkCmdDrawMultiEXT(scene.cmd, 1, &five, 1, 3, 1);
    });
    IMAGE(tiles({5}), "multi draw, drawCount 0 and firstInstance");

    // The indirect forms: with drawCount 0 or 1 the stride is not used.
    fill_decoys(p, 11);
    put_draw(p, 16, 2);
    put_indexed(p, 64, 0, 4);
    for (const uint32_t stride : {0u, 1u, 3u, 6u, 12u}) {
        run_pass(scene, [&] {
            vkCmdDrawIndirect(scene.cmd, p.buffer, 16, 1, stride);
            vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 64, 1, stride);
            vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 0, stride);
            vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 0, 0, stride);
        });
        IMAGE(tiles({2, 4}), "indirect, one record, unused stride");
    }
    // The count forms require a valid stride even for one record.
    put(p, 96, {1});
    run_pass(scene, [&] {
        vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 16, p.buffer, 96, 1, 16);
        vkCmdDrawIndexedIndirectCountKHR(scene.cmd, p.buffer, 64, p.buffer, 96, 1, 20);
    });
    IMAGE(tiles({2, 4}), "count forms, one record, smallest strides");

    const VkMultiDrawInfoEXT pair[2] = {{0, 6}, {6, 6}};
    const VkMultiDrawIndexedInfoEXT indexed_pair[2] = {{0, 6, 0}, {6, 6, 0}};
    for (const uint32_t stride : {1u, 4u, 6u, 10u})
        REFUSED("two elements, bad stride", [&] {
            begin_pass(scene);
            bind(scene);
            vkCmdDrawMultiEXT(scene.cmd, 2, pair, 1, 0, stride);
            vkCmdEndRenderPass(scene.cmd);
        });
    for (const uint32_t stride : {1u, 8u, 14u})
        REFUSED("two indexed elements, bad stride", [&] {
            begin_pass(scene);
            bind(scene);
            vkCmdDrawMultiIndexedEXT(scene.cmd, 2, indexed_pair, 1, 0, stride, nullptr);
            vkCmdEndRenderPass(scene.cmd);
        });
    for (int form = 0; form < 4; ++form)
        for (const uint32_t stride : {1u, 12u})
            REFUSED("bad indirect stride", [&] {
                begin_pass(scene);
                bind(scene);
                if (form == 0) vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 2, stride);
                if (form == 1) vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 0, 2, stride);
                if (form == 2)
                    vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 0, p.buffer, 96, 1, stride);
                if (form == 3)
                    vkCmdDrawIndexedIndirectCountKHR(scene.cmd, p.buffer, 0, p.buffer, 96, 0,
                        stride);
                vkCmdEndRenderPass(scene.cmd);
            });
    std::printf("POLICY strides the rules forbid are refused\n");
    std::printf("PASS stride\n");
}

// ---------------------------------------------------------------------------
// Review item 5: calls that can draw nothing.

static void record_zero(Scene &scene, int form, VkBuffer arguments, VkDeviceSize offset,
    VkBuffer count, VkDeviceSize count_offset)
{
    if (form == 0) vkCmdDrawIndirect(scene.cmd, arguments, offset, 0, 0);
    if (form == 1) vkCmdDrawIndexedIndirect(scene.cmd, arguments, offset, 0, 0);
    if (form == 2)
        vkCmdDrawIndirectCountKHR(scene.cmd, arguments, offset, count, count_offset, 0, 16);
    if (form == 3)
        vkCmdDrawIndexedIndirectCountKHR(scene.cmd, arguments, offset, count, count_offset, 0,
            20);
}

static void test_zero_records(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    // With no record no argument memory is accessed: an aligned offset may lie
    // at or beyond the end of the buffer. The count word keeps its own range.
    fill_decoys(p, 11);
    put(p, 96, {5});
    for (const VkDeviceSize offset : {VkDeviceSize{0}, VkDeviceSize{PARAMETER_BYTES - 4},
            VkDeviceSize{PARAMETER_BYTES}, VkDeviceSize{PARAMETER_BYTES + 4096},
            VkDeviceSize{1} << 40}) {
        run_pass(scene, [&] {
            for (int form = 0; form < 4; ++form)
                record_zero(scene, form, p.buffer, offset, p.buffer, 96);
            vkCmdDraw(scene.cmd, 6, 1, 3 * 6, 0);
        });
        IMAGE(tiles({3}), "no record, offset anywhere");
        PACKETS({{18, 6, 1, 0, 0}});
    }
    REFUSED("misaligned offset", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 2, 0, 0);
        vkCmdEndRenderPass(scene.cmd);
    });
    REFUSED("count word out of range", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 0, p.buffer, PARAMETER_BYTES, 0, 16);
        vkCmdEndRenderPass(scene.cmd);
    });
    // A call without a record still refers to its buffers: destroying one makes
    // the command buffer invalid, and this driver refuses to submit it, also
    // when another buffer has taken the old one's place.
    for (int form = 0; form < 4; ++form) {
        for (int which = 0; which < (form < 2 ? 1 : 2); ++which) {
            HostBuffer doomed = create_buffer(64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
            begin_commands(scene);
            begin_pass(scene);
            bind(scene);
            record_zero(scene, form, which ? p.buffer : doomed.buffer, 0,
                which ? doomed.buffer : p.buffer, which ? 0 : 96);
            vkCmdEndRenderPass(scene.cmd);
            end_commands(scene);
            destroy_buffer(doomed);
            HostBuffer successor = create_buffer(64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
            if (submit_list(&scene.cmd, 1) == VK_SUCCESS) {
                std::printf("FAIL line %d: form %d, buffer %d destroyed: submitted\n",
                    __LINE__, form, which);
                std::exit(1);
            }
            destroy_buffer(successor);
        }
    }
    std::printf("POLICY misaligned offsets, count words out of range and submissions after a "
        "referenced buffer was destroyed are refused\n");
    std::printf("PASS zero-records\n");
}

// ---------------------------------------------------------------------------
// The largest counts the limits allow.

static void test_maximum(Scene &scene)
{
    constexpr uint32_t records = 65535; // maxDrawIndirectCount
    HostBuffer many = create_buffer(VkDeviceSize{records} * 16,
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
    std::memset(many.mapped, 0, many.size);
    put_draw(many, 0, 0);
    put_draw(many, VkDeviceSize{32767} * 16, 5);
    put_draw(many, VkDeviceSize{records - 1} * 16, 11);
    run_pass(scene, [&] { vkCmdDrawIndirect(scene.cmd, many.buffer, 0, records, 16); });
    IMAGE(tiles({0, 5, 11}), "65535 records");
    PACKETS({{0, 6, 1, 0, 0}, {30, 6, 1, 0, 0}, {66, 6, 1, 0, 0}});
    HostBuffer &p = scene.parameters;
    put(p, 96, {records});
    run_pass(scene, [&] {
        vkCmdDrawIndirectCountKHR(scene.cmd, many.buffer, 0, p.buffer, 96, records, 16);
    });
    IMAGE(tiles({0, 5, 11}), "a count of 65535");
    run_pass(scene, [&] {
        amd_count().draw(scene.cmd, many.buffer, 0, p.buffer, 96, records, 16);
    });
    IMAGE(tiles({0, 5, 11}), "a count of 65535, AMD");
    PACKETS({{0, 6, 1, 0, 0}, {30, 6, 1, 0, 0}, {66, 6, 1, 0, 0}});
    destroy_buffer(many);
    // drawCount has to be below maxMultiDrawCount, 2048.
    std::vector<VkMultiDrawInfoEXT> infos(2047);
    std::vector<VkMultiDrawIndexedInfoEXT> indexed(2047);
    infos[0] = {1 * 6, 6};
    infos[1000] = {4 * 6, 6};
    infos[2046] = {10 * 6, 6};
    indexed[0] = {2 * 6, 6, 0};
    indexed[1000] = {6 * 6, 6, 0};
    indexed[2046] = {7 * 6, 6, 0};
    run_pass(scene, [&] {
        vkCmdDrawMultiEXT(scene.cmd, 2047, infos.data(), 1, 0, sizeof(infos[0]));
        vkCmdDrawMultiIndexedEXT(scene.cmd, 2047, indexed.data(), 1, 0, sizeof(indexed[0]),
            nullptr);
    });
    IMAGE(tiles({1, 4, 10, 2, 6, 7}), "2047 elements");
    REFUSED("drawCount above maxDrawIndirectCount", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 0, records + 1, 16);
        vkCmdEndRenderPass(scene.cmd);
    });
    std::vector<VkMultiDrawInfoEXT> too_many(2049);
    REFUSED("drawCount above maxMultiDrawCount", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdDrawMultiEXT(scene.cmd, 2049, too_many.data(), 1, 0, sizeof(too_many[0]));
        vkCmdEndRenderPass(scene.cmd);
    });
    HostBuffer plain = create_buffer(256, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    REFUSED("arguments without the usage", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, plain.buffer, 0, 1, 16);
        vkCmdEndRenderPass(scene.cmd);
    });
    REFUSED("count without the usage", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 0, plain.buffer, 0, 1, 16);
        vkCmdEndRenderPass(scene.cmd);
    });
    REFUSED("predicate without the usage", [&] {
        VkConditionalRenderingBeginInfoEXT info{
            VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
        info.buffer = plain.buffer;
        vkCmdBeginConditionalRenderingEXT(scene.cmd, &info);
    });
    REFUSED("misaligned predicate", [&] { begin_conditional(scene, 2, false); });
    destroy_buffer(plain);
    std::printf("POLICY counts, usages and alignments the rules forbid are refused\n");
    std::printf("PASS maximum\n");
}

// ---------------------------------------------------------------------------
// Review item 4: secondary command buffers.

static VkResult begin_secondary(VkCommandBuffer secondary, const void *chain)
{
    VkCommandBufferInheritanceInfo inheritance{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    inheritance.pNext = chain;
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.pInheritanceInfo = &inheritance;
    return vkBeginCommandBuffer(secondary, &begin);
}

static void test_secondary(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    const VkCommandBuffer secondary = new_command_buffer(scene,
        VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    // Declaring that no conditional rendering is inherited is valid, with or
    // without the structure.
    VkCommandBufferInheritanceConditionalRenderingInfoEXT declared{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_CONDITIONAL_RENDERING_INFO_EXT};
    declared.conditionalRenderingEnable = VK_FALSE;
    const void *const chains[] = {&declared, nullptr};
    int tile = 4;
    for (const void *chain : chains) {
        // The secondary writes the draw's parameters.
        OK(begin_secondary(secondary, chain));
        const VkDrawIndirectCommand written{6, 1, static_cast<uint32_t>(tile) * 6, 0};
        vkCmdUpdateBuffer(secondary, p.buffer, 0, sizeof(written), &written);
        OK(vkEndCommandBuffer(secondary));
        put_draw(p, 0, 0);
        put(scene.source, 0, {1});
        begin_commands(scene);
        // State bound and a block closed before vkCmdExecuteCommands.
        begin_pass(scene);
        bind(scene);
        begin_conditional(scene, 0, false);
        vkCmdDraw(scene.cmd, 6, 1, 1 * 6, 0);
        vkCmdEndConditionalRenderingEXT(scene.cmd);
        vkCmdEndRenderPass(scene.cmd);
        vkCmdExecuteCommands(scene.cmd, 1, &secondary);
        barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
        // Everything bound again afterwards.
        begin_pass(scene, true);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
        begin_conditional(scene, 0, true);
        vkCmdDraw(scene.cmd, 6, 1, 2 * 6, 0);
        vkCmdEndConditionalRenderingEXT(scene.cmd);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        submit(scene);
        IMAGE(tiles({1, tile}), "rebound after vkCmdExecuteCommands");
        PACKETS({{6, 6, 1, 0, 0}, {static_cast<uint32_t>(tile) * 6, 6, 1, 0, 0}});
        ++tile;
    }
    VkCommandBufferInheritanceConditionalRenderingInfoEXT inherits = declared;
    inherits.conditionalRenderingEnable = VK_TRUE;
    CHECK(begin_secondary(secondary, &inherits) != VK_SUCCESS);
    VkCommandBufferInheritanceConditionalRenderingInfoEXT twice = declared;
    twice.pNext = &declared;
    CHECK(begin_secondary(secondary, &twice) != VK_SUCCESS);
    VkCommandBufferInheritanceConditionalRenderingInfoEXT looped = declared;
    looped.pNext = &looped;
    CHECK(begin_secondary(secondary, &looped) != VK_SUCCESS);
    const VkBaseInStructure unknown{static_cast<VkStructureType>(1000999000), nullptr};
    CHECK(begin_secondary(secondary, &unknown) != VK_SUCCESS);
    OK(begin_secondary(secondary, &declared));
    OK(vkEndCommandBuffer(secondary));
    REFUSED("executed inside a conditional block", [&] {
        put(scene.source, 0, {1});
        begin_conditional(scene, 0, false);
        vkCmdExecuteCommands(scene.cmd, 1, &secondary);
        vkCmdEndConditionalRenderingEXT(scene.cmd);
    });
    REFUSED("draw without rebinding after vkCmdExecuteCommands", [&] {
        begin_pass(scene);
        bind(scene);
        vkCmdEndRenderPass(scene.cmd);
        vkCmdExecuteCommands(scene.cmd, 1, &secondary);
        begin_pass(scene, true);
        vkCmdDraw(scene.cmd, 6, 1, 0, 0);
        vkCmdEndRenderPass(scene.cmd);
    });
    std::printf("POLICY inherited conditional rendering, unknown, repeated and looping "
        "inheritance chains, execution inside a block and use of stale bindings are refused\n");
    std::printf("PASS secondary\n");
}

// ---------------------------------------------------------------------------
// Review item 3: stage and access declarations, valid on this device.

struct Scope {
    VkPipelineStageFlags from;
    VkAccessFlags written;
    VkPipelineStageFlags to;
    VkAccessFlags read;
};

static void test_sync(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    const VkPipelineStageFlags indirect = VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
        conditional = VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT,
        graphics = VK_PIPELINE_STAGE_ALL_GRAPHICS_BIT,
        all = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
    const VkAccessFlags read_indirect = VK_ACCESS_INDIRECT_COMMAND_READ_BIT,
        read_conditional = VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT,
        wrote = VK_ACCESS_TRANSFER_WRITE_BIT;
    const Scope valid[] = {
        {transfer, wrote, indirect, read_indirect},
        {transfer, wrote, graphics, read_indirect},
        {transfer, wrote, all, read_indirect},
        {transfer, wrote, conditional, read_conditional},
        {transfer, wrote, graphics, read_conditional | read_indirect},
        {transfer, wrote, all, read_conditional | read_indirect},
        {transfer, wrote, indirect | conditional, read_indirect | read_conditional},
        {transfer, wrote, indirect, 0},
        {transfer, wrote, conditional, 0},
        {indirect, 0, transfer, 0},
        {conditional, 0, transfer, 0},
        {graphics, 0, transfer, 0},
        {transfer | indirect, wrote, graphics | transfer,
            read_indirect | VK_ACCESS_TRANSFER_READ_BIT},
        {transfer | graphics, wrote, conditional | VK_PIPELINE_STAGE_HOST_BIT,
            read_conditional | VK_ACCESS_HOST_READ_BIT},
        {transfer, wrote, all, VK_ACCESS_MEMORY_READ_BIT | read_indirect},
    };
    unsigned scope = 0;
    for (const Scope &one : valid) {
        // The barrier stands between a transfer that writes the draw's
        // parameters and the draw.
        put_draw(p, 0, 0);
        begin_commands(scene);
        const VkDrawIndirectCommand written{6, 1, 1 * 6, 0};
        vkCmdUpdateBuffer(scene.cmd, p.buffer, 0, sizeof(written), &written);
        barrier(scene, one.from, one.written, one.to, one.read);
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        const VkResult result = submit_list(&scene.cmd, 1);
        if (result != VK_SUCCESS) {
            std::printf("FAIL line %d: scope %u: submit %d\n", __LINE__, scope, result);
            std::exit(1);
        }
        ++scope;
    }
    IMAGE(tiles({1}), "after every barrier form");

    // Semaphore waits at the draw stages.
    VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    OK(vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore));
    int tile = 2;
    for (const VkPipelineStageFlags stage : {indirect, conditional, graphics,
            indirect | conditional | transfer, graphics | conditional, all}) {
        put_draw(p, 0, tile);
        begin_commands(scene);
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        VkSubmitInfo signal{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        signal.signalSemaphoreCount = 1;
        signal.pSignalSemaphores = &semaphore;
        OK(vkQueueSubmit(queue, 1, &signal, VK_NULL_HANDLE));
        std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
        const VkResult result = submit_list(&scene.cmd, 1, semaphore, stage);
        if (result != VK_SUCCESS) {
            std::printf("FAIL line %d: wait at 0x%x: %d\n", __LINE__, stage, result);
            std::exit(1);
        }
        IMAGE(tiles({tile}), "semaphore wait at a draw stage");
        ++tile;
    }
    vkDestroySemaphore(device, semaphore, nullptr);

    // Event operations that name the draw stages.
    VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
    VkEvent event = VK_NULL_HANDLE;
    OK(vkCreateEvent(device, &event_info, nullptr, &event));
    for (const VkPipelineStageFlags stage : {conditional, graphics, indirect,
            indirect | conditional}) {
        put_draw(p, 0, tile);
        begin_commands(scene);
        vkCmdResetEvent(scene.cmd, event, stage);
        barrier(scene, all, 0, all, 0);
        vkCmdSetEvent(scene.cmd, event, stage);
        vkCmdWaitEvents(scene.cmd, 1, &event, stage, stage, 0, nullptr, 0, nullptr, 0,
            nullptr);
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        const VkResult result = submit_list(&scene.cmd, 1);
        if (result != VK_SUCCESS) {
            std::printf("FAIL line %d: events at 0x%x: %d\n", __LINE__, stage, result);
            std::exit(1);
        }
        IMAGE(tiles({tile}), "events naming a draw stage");
        ++tile;
    }
    vkDestroyEvent(device, event, nullptr);

    const Scope invalid[] = {
        {transfer, wrote, transfer, read_indirect},
        {transfer, wrote, conditional, read_indirect},
        {transfer, wrote, indirect, read_conditional},
        {transfer, wrote, transfer, read_conditional},
    };
    for (const Scope &one : invalid)
        REFUSED("access without its stage",
            [&] { barrier(scene, one.from, one.written, one.to, one.read); });
    std::printf("POLICY an indirect or conditional access with a stage that lacks it is "
        "refused\n");
    std::printf("PASS sync (%u barrier forms, 6 waits, 4 event forms)\n", scope);
}

// ---------------------------------------------------------------------------
// Review item 6: each use needs its feature. A second device, with the test's
// globals pointing at it while "body" runs.

static bool load_device_functions(VkDevice from, uint32_t extensions = ALL_EXTENSIONS);

static void with_device(const VkPhysicalDeviceFeatures *features, const void *next,
    const std::function<void(Scene &)> &body, uint32_t extensions = ALL_EXTENSIONS)
{
    const VkDevice saved = device;
    const VkQueue saved_queue = queue;
    VkDevice created = VK_NULL_HANDLE;
    DeviceRequest request;
    request.extensions = extensions;
    OK(try_device(request, features, next, &created));
    device = created;
    CHECK(load_device_functions(device, extensions));
    vkGetDeviceQueue(device, family, 0, &queue);
    {
        Scene scene;
        create_scene(scene);
        scene.parameters = create_buffer(PARAMETER_BYTES, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
            VK_BUFFER_USAGE_TRANSFER_DST_BIT);
        scene.source = create_buffer(256, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
            VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
            ((extensions & EXTENSION_CONDITIONAL) ?
                VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT : 0));
        body(scene);
        OK(vkDeviceWaitIdle(device));
        destroy_buffer(scene.parameters);
        destroy_buffer(scene.source);
        destroy_scene(scene);
    }
    vkDestroyDevice(device, nullptr);
    device = saved;
    queue = saved_queue;
    // The gating group calls this before the main device exists.
    if (device) CHECK(load_device_functions(device));
}

static void test_features()
{
    // The three extensions without any of their features.
    with_device(nullptr, nullptr, [](Scene &scene) {
        HostBuffer &p = scene.parameters;
        fill_decoys(p, 11);
        put_draw(p, 0, 1);
        put_draw(p, 16, 2);
        put(p, 96, {2});
        // Valid without multiDrawIndirect: one record, and the count forms with
        // any maxDrawCount.
        run_pass(scene, [&] {
            vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 1, 16);
            vkCmdDrawIndirectCountKHR(scene.cmd, p.buffer, 0, p.buffer, 96, 2, 16);
        });
        IMAGE(tiles({1, 2}), "without features: one record and a count draw");
        REFUSED("two records without multiDrawIndirect", [&] {
            begin_pass(scene);
            bind(scene);
            vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 2, 16);
            vkCmdEndRenderPass(scene.cmd);
        });
        REFUSED("two indexed records without multiDrawIndirect", [&] {
            begin_pass(scene);
            bind(scene);
            vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 0, 2, 20);
            vkCmdEndRenderPass(scene.cmd);
        });
        const VkMultiDrawInfoEXT one{6, 6};
        const VkMultiDrawIndexedInfoEXT one_indexed{0, 6, 0};
        REFUSED("multi draw without multiDraw", [&] {
            begin_pass(scene);
            bind(scene);
            vkCmdDrawMultiEXT(scene.cmd, 1, &one, 1, 0, 8);
            vkCmdEndRenderPass(scene.cmd);
        });
        REFUSED("indexed multi draw without multiDraw", [&] {
            begin_pass(scene);
            bind(scene);
            vkCmdDrawMultiIndexedEXT(scene.cmd, 1, &one_indexed, 1, 0, 12, nullptr);
            vkCmdEndRenderPass(scene.cmd);
        });
        REFUSED("conditional rendering without its feature",
            [&] { begin_conditional(scene, 0, false); });
        const VkPipelineStageFlags conditional =
            VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT;
        const VkPipelineStageFlags transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;
        REFUSED("conditional stage as a source",
            [&] { barrier(scene, conditional, 0, transfer, 0); });
        REFUSED("conditional stage as a destination",
            [&] { barrier(scene, transfer, 0, conditional, 0); });
        REFUSED("conditional access with all commands", [&] {
            barrier(scene, transfer, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT);
        });
        VkEventCreateInfo event_info{VK_STRUCTURE_TYPE_EVENT_CREATE_INFO};
        VkEvent event = VK_NULL_HANDLE;
        OK(vkCreateEvent(device, &event_info, nullptr, &event));
        REFUSED("conditional event stage",
            [&] { vkCmdSetEvent(scene.cmd, event, conditional); });
        vkDestroyEvent(device, event, nullptr);
        VkSemaphoreCreateInfo semaphore_info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VkSemaphore semaphore = VK_NULL_HANDLE;
        OK(vkCreateSemaphore(device, &semaphore_info, nullptr, &semaphore));
        VkSubmitInfo signal{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        signal.signalSemaphoreCount = 1;
        signal.pSignalSemaphores = &semaphore;
        OK(vkQueueSubmit(queue, 1, &signal, VK_NULL_HANDLE));
        CHECK(submit_list(nullptr, 0, semaphore, conditional) != VK_SUCCESS);
        // The indirect stage needs no feature.
        CHECK(submit_list(nullptr, 0, semaphore,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT) == VK_SUCCESS);
        vkDestroySemaphore(device, semaphore, nullptr);
    });
    // All three features through VkPhysicalDeviceFeatures2, with
    // inheritedConditionalRendering declared false.
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    conditional.conditionalRendering = VK_TRUE;
    conditional.inheritedConditionalRendering = VK_FALSE;
    VkPhysicalDeviceMultiDrawFeaturesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT, &conditional};
    multi.multiDraw = VK_TRUE;
    VkPhysicalDeviceFeatures2 wrapped{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &multi};
    wrapped.features.multiDrawIndirect = VK_TRUE;
    with_device(nullptr, &wrapped, [](Scene &scene) {
        HostBuffer &p = scene.parameters;
        fill_decoys(p, 11);
        put_draw(p, 0, 1);
        put_draw(p, 16, 2);
        put(scene.source, 0, {1});
        const VkMultiDrawInfoEXT one{3 * 6, 6};
        run_pass(scene, [&] {
            vkCmdDrawIndirect(scene.cmd, p.buffer, 0, 2, 16);
            begin_conditional(scene, 0, false);
            vkCmdDrawMultiEXT(scene.cmd, 1, &one, 1, 0, 8);
            vkCmdEndConditionalRenderingEXT(scene.cmd);
        });
        IMAGE(tiles({1, 2, 3}), "all features through VkPhysicalDeviceFeatures2");
    });
    // A feature without its extension.
    DeviceRequest none;
    none.extensions = 0;
    VkDevice refused = VK_NULL_HANDLE;
    CHECK(try_device(none, nullptr, &multi, &refused) == VK_ERROR_FEATURE_NOT_PRESENT);
    std::printf("POLICY a use without its feature, and a feature without its extension, are "
        "refused\n");
    std::printf("PASS features\n");
}

// ---------------------------------------------------------------------------
// Draw count spellings.

// Both spellings and direct draws in one command buffer keep their order. The
// attachment clear between them shows the order in the pixels too. The last
// count draw goes through the pointer vkGetInstanceProcAddr returns.
static void test_count_order(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    const CountCommands khr = khr_count(), amd = amd_count();
    const auto from_instance = reinterpret_cast<PFN_vkCmdDrawIndexedIndirectCountAMD>(
        gipa(instance, "vkCmdDrawIndexedIndirectCountAMD"));
    const auto draw_from_instance = reinterpret_cast<PFN_vkCmdDrawIndirectCountAMD>(
        gipa(instance, "vkCmdDrawIndirectCountAMD"));
    CHECK(from_instance && draw_from_instance);
    VkClearAttachment green{VK_IMAGE_ASPECT_COLOR_BIT, 0, {}};
    green.clearValue.color.float32[1] = green.clearValue.color.float32[3] = 1.0f;
    const Rect first = tile_rect(0), fourth = tile_rect(3);
    const VkClearRect rects[2] = {
        {{{first.x, first.y}, {12, 12}}, 0, 1}, {{{fourth.x, fourth.y}, {12, 12}}, 0, 1}};
    fill_decoys(p, 11);
    put_draw(p, 0, 0);
    put_draw(p, 16, 1);
    put_draw(p, 32, 3);
    put_indexed(p, 64, 3, 0);
    put_draw(p, 192, 5);
    put(p, 512, {2, 1});
    run_pass(scene, [&] {
        amd.draw(scene.cmd, p.buffer, 0, p.buffer, 512, 2, 16);
        vkCmdDraw(scene.cmd, 6, 1, 2 * 6, 0);
        khr.draw(scene.cmd, p.buffer, 32, p.buffer, 516, 1, 16);
        vkCmdClearAttachments(scene.cmd, 1, &green, 2, rects);
        // Rectangle 3 again, after the clear: it must show. Rectangle 0 stays
        // cleared.
        from_instance(scene.cmd, p.buffer, 64, p.buffer, 516, 5, 20);
        vkCmdDraw(scene.cmd, 6, 1, 4 * 6, 0);
        draw_from_instance(scene.cmd, p.buffer, 192, p.buffer, 516, 1, 16);
    });
    check_image(scene, 0x3e, {{first, {0, 255, 0, 255}}},
        "AMD, direct, KHR, clear, AMD indexed, direct, AMD", __LINE__);
    PACKETS({{0, 6, 1, 0, 0}, {6, 6, 1, 0, 0}, {12, 6, 1, 0, 0}, {18, 6, 1, 0, 0},
        {18, 6, 1, 2, 0}, {24, 6, 1, 0, 0}, {30, 6, 1, 0, 0}});

    // Transfers between two passes change the count in one submission: each draw
    // reads the value that precedes it, not the one at recording or submission.
    fill_decoys(p, 11);
    for (int i = 0; i < 4; ++i) put_draw(p, i * 16, 4 + i);
    put(scene.source, 8, {4});
    begin_commands(scene);
    vkCmdFillBuffer(scene.cmd, scene.source.buffer, 8, 4, 1);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    begin_pass(scene);
    bind(scene);
    amd.draw(scene.cmd, p.buffer, 0, scene.source.buffer, 8, 4, 16);
    vkCmdEndRenderPass(scene.cmd);
    barrier(scene, VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0);
    vkCmdFillBuffer(scene.cmd, scene.source.buffer, 8, 4, 3);
    barrier(scene, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, VK_ACCESS_INDIRECT_COMMAND_READ_BIT);
    begin_pass(scene, true);
    bind(scene);
    amd.draw(scene.cmd, p.buffer, 0, scene.source.buffer, 8, 4, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({4, 5, 6}), "AMD counts of one and then three");
    PACKETS({{24, 6, 1, 0, 0}, {24, 6, 1, 0, 0}, {30, 6, 1, 0, 0}, {36, 6, 1, 0, 0}});

    // Conditional rendering discards the AMD count draws too.
    fill_decoys(p, 11);
    put_draw(p, 0, 1);
    put_indexed(p, 32, 2, 0);
    put_draw(p, 64, 3);
    put(p, 512, {1});
    put(scene.source, 0, {0});
    begin_commands(scene);
    begin_pass(scene);
    bind(scene);
    begin_conditional(scene, 0, false);
    amd.draw(scene.cmd, p.buffer, 0, p.buffer, 512, 1, 16);
    amd.indexed(scene.cmd, p.buffer, 32, p.buffer, 512, 1, 20);
    vkCmdEndConditionalRenderingEXT(scene.cmd);
    amd.draw(scene.cmd, p.buffer, 64, p.buffer, 512, 1, 16);
    vkCmdEndRenderPass(scene.cmd);
    end_commands(scene);
    submit(scene);
    IMAGE(tiles({3}), "AMD count draws under a false predicate");
    PACKETS({{18, 6, 1, 0, 0}});
    put(scene.source, 0, {1});
    submit(scene);
    IMAGE(tiles({1, 2, 3}), "AMD count draws under a true predicate");
    PACKETS({{6, 6, 1, 0, 0}, {12, 6, 1, 2, 0}, {18, 6, 1, 0, 0}});
    std::printf("PASS count-order\n");
}

// Invalid uses of either spelling. The rules are those of the core commands the
// names alias; refusing a use that breaks one is this driver's policy.
static void test_count_invalid(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    HostBuffer plain = create_buffer(PARAMETER_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    unsigned refusals = 0;
    for (const CountCommands &commands : {khr_count(), amd_count()}) {
        for (int indexed = 0; indexed < 2; ++indexed) {
            const auto draw = indexed ? commands.indexed : commands.draw;
            const uint32_t record = indexed ? 20u : 16u;
            const uint32_t fit = (PARAMETER_BYTES - record) / record + 1;
            const VkDeviceSize last = PARAMETER_BYTES - record;
            // Control: the largest ranges that fit are accepted and draw.
            std::memset(p.mapped, 0, p.size);
            if (indexed) {
                put_indexed(p, 0, 1, 0);
                put_indexed(p, last, 2, 0);
            } else {
                put_draw(p, 0, 1);
                put_draw(p, last, 2);
            }
            put(scene.source, 0, {1});
            run_pass(scene, [&] {
                draw(scene.cmd, p.buffer, 0, scene.source.buffer, 0, fit, record);
                draw(scene.cmd, p.buffer, last, scene.source.buffer, 0, 1, record);
            });
            IMAGE(tiles({1, 2}), "largest ranges that fit");

            struct Bad {
                const char *rule;
                VkBuffer arguments;
                VkDeviceSize offset;
                VkBuffer count;
                VkDeviceSize count_offset;
                uint32_t max_draws, stride;
            };
            const VkBuffer a = p.buffer, c = scene.source.buffer;
            const VkDeviceSize c_size = scene.source.size;
            const Bad cases[] = {
                {"null buffer", VK_NULL_HANDLE, 0, c, 0, 1, record},
                {"null countBuffer", a, 0, VK_NULL_HANDLE, 0, 1, record},
                {"buffer-02709 usage", plain.buffer, 0, c, 0, 1, record},
                {"countBuffer-02715 usage", a, 0, plain.buffer, 0, 1, record},
                {"offset alignment", a, 2, c, 0, 1, record},
                {"countBufferOffset-02716 alignment", a, 0, c, 2, 1, record},
                {"countBufferOffset-04129 range", a, 0, c, c_size, 1, record},
                {"countBufferOffset-04129 far", a, 0, c, VkDeviceSize{1} << 40, 1, record},
                {"stride zero", a, 0, c, 0, 1, 0},
                {"stride short", a, 0, c, 0, 1, record - 4},
                {"stride misaligned", a, 0, c, 0, 1, record + 2},
                {"stride with maxDrawCount 0", a, 0, c, 0, 0, record - 4},
                {"one record too many", a, 0, c, 0, fit + 1, record},
                {"offset past the end", a, PARAMETER_BYTES, c, 0, 1, record},
                {"range above 32 bits", a, 0, c, 0, UINT32_MAX, UINT32_MAX - 3},
            };
            for (const Bad &bad : cases) {
                refused_recording(scene, bad.rule, __LINE__, [&] {
                    begin_pass(scene);
                    bind(scene);
                    draw(scene.cmd, bad.arguments, bad.offset, bad.count, bad.count_offset,
                        bad.max_draws, bad.stride);
                    vkCmdEndRenderPass(scene.cmd);
                });
                ++refusals;
            }
            const auto valid = [&] { draw(scene.cmd, a, 0, c, 0, 1, record); };
            REFUSED("outside a render pass", [&] {
                bind(scene);
                valid();
            });
            const VkDeviceSize zero = 0;
            REFUSED("no pipeline", [&] {
                begin_pass(scene);
                vkCmdBindVertexBuffers(scene.cmd, 0, 1, &scene.vertices.buffer, &zero);
                vkCmdBindIndexBuffer(scene.cmd, scene.index16.buffer, INDEX_PREFIX_BYTES,
                    VK_INDEX_TYPE_UINT16);
                valid();
                vkCmdEndRenderPass(scene.cmd);
            });
            REFUSED("no vertex buffer", [&] {
                begin_pass(scene);
                vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, scene.pipeline);
                vkCmdBindIndexBuffer(scene.cmd, scene.index16.buffer, INDEX_PREFIX_BYTES,
                    VK_INDEX_TYPE_UINT16);
                valid();
                vkCmdEndRenderPass(scene.cmd);
            });
            refusals += 3;
            if (indexed) {
                REFUSED("None-07312 no index buffer", [&] {
                    begin_pass(scene);
                    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                        scene.pipeline);
                    vkCmdBindVertexBuffers(scene.cmd, 0, 1, &scene.vertices.buffer, &zero);
                    valid();
                    vkCmdEndRenderPass(scene.cmd);
                });
                ++refusals;
            }
            // A buffer destroyed after recording: the submission is refused.
            for (int which = 0; which < 2; ++which) {
                HostBuffer doomed = create_buffer(64, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT);
                std::memset(doomed.mapped, 0, doomed.size);
                begin_commands(scene);
                begin_pass(scene);
                bind(scene);
                draw(scene.cmd, which ? a : doomed.buffer, 0, which ? doomed.buffer : c, 0, 1,
                    record);
                vkCmdEndRenderPass(scene.cmd);
                end_commands(scene);
                destroy_buffer(doomed);
                CHECK(submit_list(&scene.cmd, 1) != VK_SUCCESS);
                ++refusals;
            }
        }
    }
    // commonparent: each buffer of another device.
    const VkBuffer foreign = p.buffer;
    with_device(nullptr, nullptr, [&](Scene &other) {
        for (const CountCommands &commands : {khr_count(), amd_count()})
            for (int indexed = 0; indexed < 2; ++indexed)
                for (int which = 0; which < 2; ++which) {
                    refused_recording(other, "commonparent", __LINE__, [&] {
                        begin_pass(other);
                        bind(other);
                        (indexed ? commands.indexed : commands.draw)(other.cmd,
                            which ? other.parameters.buffer : foreign, 0,
                            which ? foreign : other.source.buffer, 0, 1, 20);
                        vkCmdEndRenderPass(other.cmd);
                    });
                    ++refusals;
                }
    });
    destroy_buffer(plain);
    std::printf("POLICY %u invalid draw count uses are refused\n", refusals);
    std::printf("PASS count-invalid\n");
}

// Each draw count extension by itself and without any feature: its commands
// draw, with maxDrawCount above one, and no other extension's commands resolve.
static void test_count_alone()
{
    for (const uint32_t extensions : {uint32_t{EXTENSION_AMD_COUNT},
            uint32_t{EXTENSION_KHR_COUNT}}) {
        with_device(nullptr, nullptr, [extensions](Scene &scene) {
            for (int i = 0; i < EXTENSIONS; ++i)
                for (const char *name : extension_commands[i])
                    CHECK((vkGetDeviceProcAddr(device, name) != nullptr) ==
                        ((extensions & (1u << i)) != 0));
            test_count(scene,
                extensions == EXTENSION_AMD_COUNT ? amd_count() : khr_count());
        }, extensions);
    }
    std::printf("PASS count-alone\n");
}

// ---------------------------------------------------------------------------
// Review items 2: the instance dependency of the two EXT extensions.

static void test_instance_dependency()
{
    const VkInstance bare = make_instance(false);
    uint32_t count = 1;
    VkPhysicalDevice bare_physical = VK_NULL_HANDLE;
    const auto enumerate_physical = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(
        gipa(bare, "vkEnumeratePhysicalDevices"));
    OK(enumerate_physical(bare, &count, &bare_physical));
    const auto enumerate = reinterpret_cast<PFN_vkEnumerateDeviceExtensionProperties>(
        gipa(bare, "vkEnumerateDeviceExtensionProperties"));
    const VkPhysicalDevice with_dependency = physical;
    const auto saved_enumerate = vkEnumerateDeviceExtensionProperties;
    const uint32_t full = advertised_extensions();
    physical = bare_physical;
    vkEnumerateDeviceExtensionProperties = enumerate;
    // Count only, the full array and every short array, in advertised_extensions.
    const uint32_t listed = advertised_extensions();
    vkEnumerateDeviceExtensionProperties = saved_enumerate;
    physical = with_dependency;
    std::printf("draw extensions listed: with the dependency 0x%x, without 0x%x\n", full,
        listed);
    CHECK(full == ALL_EXTENSIONS && listed == extensions_without_dependency);

    // The two draw count extensions have no instance dependency: valid here.
    const auto create = vkCreateDevice;
    const auto lookup = vkGetDeviceProcAddr;
    vkCreateDevice = reinterpret_cast<PFN_vkCreateDevice>(gipa(bare, "vkCreateDevice"));
    vkGetDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        gipa(bare, "vkGetDeviceProcAddr"));
    physical = bare_physical;
    DeviceRequest request;
    VkDevice created = VK_NULL_HANDLE;
    for (const uint32_t enabled : {uint32_t{EXTENSION_KHR_COUNT},
            uint32_t{EXTENSION_AMD_COUNT}, extensions_without_dependency}) {
        request.extensions = enabled;
        OK(try_device(request, nullptr, nullptr, &created));
        for (int i = 0; i < EXTENSIONS; ++i)
            for (const char *name : extension_commands[i])
                CHECK((vkGetDeviceProcAddr(created, name) != nullptr) ==
                    ((enabled & (1u << i)) != 0));
        CHECK(vkGetDeviceProcAddr(created, "vkCmdDrawIndirect"));
        reinterpret_cast<PFN_vkDestroyDevice>(
            vkGetDeviceProcAddr(created, "vkDestroyDevice"))(created, nullptr);
    }
    for (int i = 0; i < EXTENSIONS; ++i) {
        if (extensions_without_dependency & (1u << i)) continue;
        request.extensions = 1u << i;
        VkDevice refused = VK_NULL_HANDLE;
        CHECK(try_device(request, nullptr, nullptr, &refused) ==
            VK_ERROR_EXTENSION_NOT_PRESENT && !refused);
    }
    std::printf("POLICY enabling a dependent extension without the dependency is refused\n");
    physical = with_dependency;
    vkCreateDevice = create;
    vkGetDeviceProcAddr = lookup;
    reinterpret_cast<PFN_vkDestroyInstance>(gipa(bare, "vkDestroyInstance"))(bare, nullptr);

    // The driver's own vkGetInstanceProcAddr, with no loader in between.
    PFN_vkGetInstanceProcAddr driver = nullptr;
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    driver = gipa;
#else
    if (tested_icd) {
        auto entry = GetProcAddress(tested_icd, "vk_icdGetInstanceProcAddr");
        std::memcpy(&driver, &entry, sizeof(entry));
        CHECK(driver);
    }
#endif
    if (!driver) {
        std::printf("driver instance lookups: not run without an ICD path\n");
    } else {
        VkInstance instances[2] = {};
        for (int dependency = 0; dependency < 2; ++dependency)
            instances[dependency] = make_driver_instance(driver, dependency != 0);
        unsigned looked_up = 0;
        for (const int dependency : {1, 0, 1}) {
            for (int i = 0; i < EXTENSIONS; ++i)
                for (const char *name : extension_commands[i]) {
                    const bool wanted = dependency ||
                        (extensions_without_dependency & (1u << i));
                    if ((driver(instances[dependency], name) != nullptr) != wanted) {
                        std::printf("FAIL line %d: driver instance lookup of %s %s the "
                            "dependency is %sNULL\n", __LINE__, name,
                            dependency ? "with" : "without", wanted ? "" : "not ");
                        std::exit(1);
                    }
                    ++looked_up;
                }
            CHECK(driver(instances[dependency], "vkCmdDrawIndirect") &&
                driver(instances[dependency], "vkCmdDrawIndexedIndirect"));
        }
        for (const VkInstance each : instances)
            reinterpret_cast<PFN_vkDestroyInstance>(driver(each, "vkDestroyInstance"))(each,
                nullptr);
        std::printf("driver instance lookups: %u as expected, with and without the "
            "dependency\n", looked_up);
    }
    std::printf("PASS instance-dependency\n");
}

// ---------------------------------------------------------------------------
// Review item 7: a producer on the GPU, then the draw that reads what it wrote,
// in the same primary and in an earlier primary of the same submission.

// tests/spirv/compute.spvasm, the program the compute profile runs: it stores
// 60 at byte 12 of its storage buffer.
struct Producer {
    VkShaderModule module = VK_NULL_HANDLE;
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet sets[4] = {};
    HostBuffer target;
};

// Each of the four targets has its own 256-byte view; the program writes the
// word 12 bytes into it.
enum { TARGET_ARGUMENTS, TARGET_INDEXED, TARGET_COUNT, TARGET_PREDICATE, TARGETS };
static VkDeviceSize target_word(int target) { return VkDeviceSize{256} * (target + 1) + 12; }

static void create_producer(Producer &producer)
{
    producer.module = create_module("compute.spv");
    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo set_info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    set_info.bindingCount = 1;
    set_info.pBindings = &binding;
    OK(vkCreateDescriptorSetLayout(device, &set_info, nullptr, &producer.set_layout));
    VkPipelineLayoutCreateInfo layout_info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    layout_info.setLayoutCount = 1;
    layout_info.pSetLayouts = &producer.set_layout;
    OK(vkCreatePipelineLayout(device, &layout_info, nullptr, &producer.layout));
    VkComputePipelineCreateInfo pipeline{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    pipeline.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    pipeline.stage.module = producer.module;
    pipeline.stage.pName = "writeResult";
    pipeline.layout = producer.layout;
    pipeline.basePipelineIndex = -1;
    OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, nullptr,
        &producer.pipeline));
    producer.target = create_buffer(256 * (TARGETS + 1), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
        VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, TARGETS};
    VkDescriptorPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool_info.maxSets = TARGETS;
    pool_info.poolSizeCount = 1;
    pool_info.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(device, &pool_info, nullptr, &producer.pool));
    VkDescriptorSetLayout layouts[TARGETS];
    for (auto &layout : layouts) layout = producer.set_layout;
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = producer.pool;
    allocate.descriptorSetCount = TARGETS;
    allocate.pSetLayouts = layouts;
    OK(vkAllocateDescriptorSets(device, &allocate, producer.sets));
    for (int i = 0; i < TARGETS; ++i) {
        const VkDescriptorBufferInfo range{producer.target.buffer, VkDeviceSize{256} * (i + 1),
            256};
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet = producer.sets[i];
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        write.pBufferInfo = &range;
        vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    }
}

static void destroy_producer(Producer &producer)
{
    destroy_buffer(producer.target);
    vkDestroyDescriptorPool(device, producer.pool, nullptr);
    vkDestroyPipeline(device, producer.pipeline, nullptr);
    vkDestroyPipelineLayout(device, producer.layout, nullptr);
    vkDestroyDescriptorSetLayout(device, producer.set_layout, nullptr);
    vkDestroyShaderModule(device, producer.module, nullptr);
}

static void dispatch_into(VkCommandBuffer buffer, const Producer &producer, int target)
{
    vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, producer.pipeline);
    vkCmdBindDescriptorSets(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, producer.layout, 0, 1,
        &producer.sets[target], 0, nullptr);
    vkCmdDispatch(buffer, 1, 1, 1);
}

static uint32_t target_value(const Producer &producer, int target)
{
    uint32_t value;
    std::memcpy(&value, producer.target.mapped + target_word(target), 4);
    return value;
}

// The transfer producer of the G03-07 review: a copy in one primary, the indexed
// indirect draw that reads it in the next, one VkSubmitInfo.
static void test_order_transfer(Scene &scene)
{
    HostBuffer &p = scene.parameters;
    const VkCommandBuffer earlier = new_command_buffer(scene, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    for (int round = 0; round < 3; ++round) {
        put_indexed(p, 64, 0, 0);
        put_indexed(scene.source, 0, 0, 3 + round);
        VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
        OK(vkBeginCommandBuffer(earlier, &begin));
        const VkBufferCopy copy{0, 64, sizeof(VkDrawIndexedIndirectCommand)};
        vkCmdCopyBuffer(earlier, scene.source.buffer, p.buffer, 1, &copy);
        VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        memory.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        memory.dstAccessMask = VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
        vkCmdPipelineBarrier(earlier, VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
        OK(vkEndCommandBuffer(earlier));
        begin_commands(scene);
        begin_pass(scene);
        bind(scene);
        vkCmdDrawIndexedIndirect(scene.cmd, p.buffer, 64, 1, 20);
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        const VkCommandBuffer both[2] = {earlier, scene.cmd};
        std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
        OK(submit_list(both, 2));
        IMAGE(tiles({3 + round}), "copied in an earlier primary of the submission");
    }
    std::printf("PASS order-transfer\n");
}

static void test_order_compute(Scene &scene)
{
    Producer producer;
    create_producer(producer);
    HostBuffer &p = scene.parameters;
    HostBuffer &out = producer.target;
    const VkCommandBuffer earlier = new_command_buffer(scene, VK_COMMAND_BUFFER_LEVEL_PRIMARY);
    // Four records for the count form: rectangles 4 to 7.
    fill_decoys(p, 11);
    for (int i = 0; i < 4; ++i) put_draw(p, i * 16, 4 + i);
    struct Consumer {
        const char *name;
        int target;
        uint32_t stale;        // what the host leaves in the target word
        uint32_t lit;          // the image once the dispatch's 60 is read
        bool inverted;
        bool amd;              // the AMD spelling of the count draw
    };
    const Consumer consumers[] = {
        // The vertex or index count: 60 is rectangles 0 to 9, the stale 6 only 0.
        {"indirect arguments", TARGET_ARGUMENTS, 6, 0x3ff, false},
        {"indexed indirect arguments", TARGET_INDEXED, 6, 0x3ff, false},
        // The draw count, clamped to maxDrawCount 4; the stale 1 draws one.
        {"draw count", TARGET_COUNT, 1, 0x0f0, false},
        {"AMD draw count", TARGET_COUNT, 1, 0x0f0, false, true},
        // The predicate: stale 0 discards the block, 60 runs it.
        {"predicate", TARGET_PREDICATE, 0, 0x004 | 0x100, false},
        {"inverted predicate", TARGET_PREDICATE, 0, 0x100, true},
    };
    unsigned cases = 0;
    for (const Consumer &consumer : consumers) {
        for (int split = 0; split < 2; ++split) {
            const auto consume = [&] {
                VkConditionalRenderingBeginInfoEXT info{
                    VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
                info.buffer = out.buffer;
                info.offset = target_word(TARGET_PREDICATE);
                info.flags = consumer.inverted ?
                    VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT : 0;
                begin_pass(scene);
                bind(scene);
                if (consumer.target == TARGET_ARGUMENTS)
                    vkCmdDrawIndirect(scene.cmd, out.buffer, target_word(TARGET_ARGUMENTS), 1,
                        16);
                if (consumer.target == TARGET_INDEXED)
                    vkCmdDrawIndexedIndirect(scene.cmd, out.buffer,
                        target_word(TARGET_INDEXED), 1, 20);
                if (consumer.target == TARGET_COUNT)
                    (consumer.amd ? amd_count() : khr_count()).draw(scene.cmd, p.buffer, 0,
                        out.buffer, target_word(TARGET_COUNT), 4, 16);
                if (consumer.target == TARGET_PREDICATE) {
                    vkCmdBeginConditionalRenderingEXT(scene.cmd, &info);
                    vkCmdDraw(scene.cmd, 6, 1, 2 * 6, 0);
                    vkCmdEndConditionalRenderingEXT(scene.cmd);
                    vkCmdDraw(scene.cmd, 6, 1, 8 * 6, 0);
                }
                vkCmdEndRenderPass(scene.cmd);
            };
            const auto produce = [&](VkCommandBuffer buffer) {
                dispatch_into(buffer, producer, consumer.target);
                VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
                memory.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
                const bool predicate = consumer.target == TARGET_PREDICATE;
                memory.dstAccessMask = predicate ?
                    VK_ACCESS_CONDITIONAL_RENDERING_READ_BIT_EXT :
                    VK_ACCESS_INDIRECT_COMMAND_READ_BIT;
                vkCmdPipelineBarrier(buffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, predicate ?
                    VK_PIPELINE_STAGE_CONDITIONAL_RENDERING_BIT_EXT :
                    VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT, 0, 1, &memory, 0, nullptr, 0,
                    nullptr);
            };
            // The records are valid whatever the dispatch writes.
            std::memset(out.mapped, 0, out.size);
            put(out, target_word(TARGET_ARGUMENTS), {6, 1, 0, 0});
            put(out, target_word(TARGET_INDEXED), {6, 1, 0, 0, 0});
            put(out, target_word(TARGET_COUNT), {1});
            put(out, target_word(TARGET_PREDICATE), {0});
            if (split) {
                VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
                OK(vkBeginCommandBuffer(earlier, &begin));
                produce(earlier);
                OK(vkEndCommandBuffer(earlier));
            }
            begin_commands(scene);
            if (!split) produce(scene.cmd);
            consume();
            end_commands(scene);
            put(out, target_word(consumer.target), {consumer.stale});
            std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
            const VkCommandBuffer both[2] = {earlier, scene.cmd};
            OK(submit_list(split ? both : &scene.cmd, split ? 2 : 1));
            std::string label = std::string(consumer.name) +
                (split ? ", dispatch in an earlier primary" : ", dispatch in the same primary");
            check_image(scene, consumer.lit, {}, label.c_str(), __LINE__);
            CHECK(target_value(producer, consumer.target) == 60);
            ++cases;
        }
    }
    // Conditional dispatch: discarded under a false predicate, run under a true
    // one, and run again after the block has ended.
    const uint32_t untouched = 7;
    for (int inverted = 0; inverted < 2; ++inverted) {
        for (uint32_t predicate : {0u, 1u}) {
            std::memset(out.mapped, 0, out.size);
            for (int target : {TARGET_ARGUMENTS, TARGET_COUNT})
                put(out, target_word(target), {untouched});
            put(scene.source, 0, {predicate});
            begin_commands(scene);
            begin_conditional(scene, 0, inverted != 0);
            dispatch_into(scene.cmd, producer, TARGET_ARGUMENTS);
            vkCmdEndConditionalRenderingEXT(scene.cmd);
            dispatch_into(scene.cmd, producer, TARGET_COUNT);
            barrier(scene, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
            OK(vkEndCommandBuffer(scene.cmd));
            OK(submit_list(&scene.cmd, 1));
            const bool runs = (predicate != 0) != (inverted != 0);
            const uint32_t inside = target_value(producer, TARGET_ARGUMENTS);
            const uint32_t after = target_value(producer, TARGET_COUNT);
            if (inside != (runs ? 60u : untouched) || after != 60) {
                std::printf("FAIL line %d: conditional dispatch, predicate %u inverted %d: "
                    "inside %u, after the end %u\n", __LINE__, predicate, inverted, inside,
                    after);
                std::exit(1);
            }
            ++cases;
        }
    }
    destroy_producer(producer);
    std::printf("PASS order-compute (%u cases)\n", cases);
}

// ---------------------------------------------------------------------------

static bool command_enabled(const char *name, uint32_t extensions)
{
    for (int i = 0; i < EXTENSIONS; ++i)
        for (const char *command : extension_commands[i])
            if (!std::strcmp(name, command)) return (extensions & (1u << i)) != 0;
    return true;
}

static bool load_device_functions(VkDevice from, uint32_t extensions)
{
#define LOAD_DEVICE(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(from, #name)); \
    if (!name) { std::printf("FAIL: vkGetDeviceProcAddr(%s) is null\n", #name); return false; }
    DEVICE_FUNCTIONS(LOAD_DEVICE)
#define LOAD_DRAW(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(from, #name)); \
    if ((name != nullptr) != command_enabled(#name, extensions)) { \
        std::printf("FAIL: vkGetDeviceProcAddr(%s) is %s with extensions 0x%x\n", #name, \
            name ? "not null" : "null", extensions); return false; }
    DRAW_FUNCTIONS(LOAD_DRAW)
#undef LOAD_DRAW
    if (compute_queue) { COMPUTE_FUNCTIONS(LOAD_DEVICE) }
#undef LOAD_DEVICE
    return true;
}

#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
// ---------------------------------------------------------------------------
// Both extension families on one device: multi draws on pipelines created with
// both capture flags.

#define INTROSPECTION_FUNCTIONS(X) \
    X(vkGetPipelineExecutablePropertiesKHR) X(vkGetPipelineExecutableStatisticsKHR) \
    X(vkGetPipelineExecutableInternalRepresentationsKHR) X(vkGetPipelinePropertiesEXT) \
    X(vkGetShaderModuleIdentifierEXT) X(vkGetShaderModuleCreateInfoIdentifierEXT)
struct IntrospectionFunctions {
#define MEMBER(name) PFN_##name name = nullptr;
    INTROSPECTION_FUNCTIONS(MEMBER)
#undef MEMBER
};

static const char *const introspection_names[4] = {
    VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME,
    VK_EXT_PIPELINE_PROPERTIES_EXTENSION_NAME,
    VK_EXT_SHADER_MODULE_IDENTIFIER_EXTENSION_NAME,
    VK_EXT_PIPELINE_CREATION_CACHE_CONTROL_EXTENSION_NAME};

// Every feature structure of both families, and multiDrawIndirect.
struct JointFeatures {
    VkPhysicalDeviceMultiDrawFeaturesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT};
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR executables{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    VkPhysicalDevicePipelinePropertiesFeaturesEXT properties{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_PROPERTIES_FEATURES_EXT};
    VkPhysicalDeviceShaderModuleIdentifierFeaturesEXT identifiers{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_FEATURES_EXT};
    VkPhysicalDevicePipelineCreationCacheControlFeatures cache_control{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_CREATION_CACHE_CONTROL_FEATURES};
    VkPhysicalDeviceFeatures2 core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
    std::vector<VkBaseOutStructure *> nodes()
    {
        return {reinterpret_cast<VkBaseOutStructure *>(&multi),
            reinterpret_cast<VkBaseOutStructure *>(&conditional),
            reinterpret_cast<VkBaseOutStructure *>(&executables),
            reinterpret_cast<VkBaseOutStructure *>(&properties),
            reinterpret_cast<VkBaseOutStructure *>(&identifiers),
            reinterpret_cast<VkBaseOutStructure *>(&cache_control)};
    }
};

static void check_joint_support()
{
    uint32_t count = 0;
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> list(count);
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()));
    std::vector<const char *> wanted(extension_names, extension_names + 3);
    wanted.insert(wanted.end(), introspection_names, introspection_names + 4);
    for (const char *name : wanted) {
        int found = 0;
        for (const auto &item : list) found += !std::strcmp(item.extensionName, name);
        if (found != 1) std::printf("extension %s listed %d times\n", name, found);
        CHECK(found == 1);
    }
    // One query chain with the feature structures of both families.
    JointFeatures features;
    void *head = nullptr;
    for (VkBaseOutStructure *node : features.nodes()) {
        node->pNext = static_cast<VkBaseOutStructure *>(head);
        head = node;
    }
    features.core.pNext = head;
    vkGetPhysicalDeviceFeatures2KHR(physical, &features.core);
    CHECK(features.core.features.multiDrawIndirect && features.multi.multiDraw &&
        features.conditional.conditionalRendering &&
        !features.conditional.inheritedConditionalRendering &&
        features.executables.pipelineExecutableInfo &&
        features.properties.pipelinePropertiesIdentifier &&
        features.identifiers.shaderModuleIdentifier &&
        features.cache_control.pipelineCreationCacheControl);
    VkPhysicalDeviceShaderModuleIdentifierPropertiesEXT identifier{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_MODULE_IDENTIFIER_PROPERTIES_EXT};
    VkPhysicalDeviceMultiDrawPropertiesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_PROPERTIES_EXT, &identifier};
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &multi};
    vkGetPhysicalDeviceProperties2KHR(physical, &properties);
    const uint8_t zero[VK_UUID_SIZE]{};
    CHECK(multi.maxMultiDrawCount == 2048 &&
        std::memcmp(identifier.shaderModuleIdentifierAlgorithmUUID, zero, VK_UUID_SIZE));
}

// "reversed" turns around the extension names and the feature chain, and passes
// the core feature in VkPhysicalDeviceFeatures2 instead of pEnabledFeatures.
static VkDevice create_joint_device(bool reversed)
{
    std::vector<const char *> names{VK_KHR_MAINTENANCE1_EXTENSION_NAME};
    names.insert(names.end(), extension_names, extension_names + 3);
    names.insert(names.end(), introspection_names, introspection_names + 4);
    JointFeatures features;
    features.multi.multiDraw = features.conditional.conditionalRendering = VK_TRUE;
    features.executables.pipelineExecutableInfo = VK_TRUE;
    features.properties.pipelinePropertiesIdentifier = VK_TRUE;
    features.identifiers.shaderModuleIdentifier = VK_TRUE;
    features.cache_control.pipelineCreationCacheControl = VK_TRUE;
    std::vector<VkBaseOutStructure *> nodes = features.nodes();
    VkPhysicalDeviceFeatures core{};
    core.multiDrawIndirect = VK_TRUE;
    if (reversed) {
        std::reverse(names.begin(), names.end());
        std::reverse(nodes.begin(), nodes.end());
        features.core.features = core;
        nodes.insert(nodes.begin() + 3, reinterpret_cast<VkBaseOutStructure *>(&features.core));
    }
    for (size_t i = 0; i < nodes.size(); ++i)
        nodes[i]->pNext = i + 1 < nodes.size() ? nodes[i + 1] : nullptr;
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueFamilyIndex = family;
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = nodes.front();
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(names.size());
    info.ppEnabledExtensionNames = names.data();
    info.pEnabledFeatures = reversed ? nullptr : &core;
    VkDevice out = VK_NULL_HANDLE;
    OK(vkCreateDevice(physical, &info, nullptr, &out));
    return out;
}

// One executable as the program's own compiler run produces it.
struct Compiled {
    uint32_t gprs, local_bytes;
    std::vector<unsigned char> code;
};
struct CompiledPair { Compiled stage[2]; };

static CompiledPair compile_pair(HMODULE compiler, const std::vector<uint32_t> &vertex,
    const std::vector<uint32_t> &fragment)
{
    using compile_fn = int (*)(const osvgpu_spirv_request *, const osvgpu_spirv_request *,
        osvgpu_spirv_graphics *, char *, uint32_t);
    const auto compile_address = GetProcAddress(compiler, "osvgpu_compiler_compile_spirv_graphics");
    const auto free_address = GetProcAddress(compiler, "osvgpu_compiler_free");
    compile_fn compile;
    osvgpu_compiler_free_fn release;
    std::memcpy(&compile, &compile_address, sizeof(compile));
    std::memcpy(&release, &free_address, sizeof(release));
    CHECK(compile && release);
    const osvgpu_spirv_request vertex_request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
        OSVGPU_SPIRV_VERTEX, 89, static_cast<uint32_t>(vertex.size()), 12, vertex.data(),
        "copyPosition"};
    const osvgpu_spirv_request fragment_request{sizeof(osvgpu_spirv_request), OSVGPU_SPIRV_ABI,
        OSVGPU_SPIRV_FRAGMENT, 89, static_cast<uint32_t>(fragment.size()), 5, fragment.data(),
        "shade"};
    osvgpu_spirv_graphics pair{};
    pair.vertex.size = pair.fragment.size = sizeof(pair.vertex);
    pair.vertex.abi = pair.fragment.abi = OSVGPU_COMPILER_ABI;
    char error[256]{};
    CHECK(!compile(&vertex_request, &fragment_request, &pair, error, sizeof(error)));
    osvgpu_compiled_program *compiled[2] = {&pair.vertex, &pair.fragment};
    CompiledPair out{};
    for (int i = 0; i < 2; ++i) {
        CHECK(compiled[i]->code && compiled[i]->code_bytes && compiled[i]->gprs);
        const auto *code = static_cast<const unsigned char *>(compiled[i]->code);
        out.stage[i] = {compiled[i]->gprs, compiled[i]->local_bytes,
            std::vector<unsigned char>(code, code + compiled[i]->code_bytes)};
        release(compiled[i]);
    }
    return out;
}

// The one OpConstant 0.5 of the fragment shader becomes 0.25.
static std::vector<uint32_t> quarter_fragment(std::vector<uint32_t> words)
{
    unsigned changed = 0;
    for (size_t at = 5; at < words.size();) {
        const uint32_t length = words[at] >> 16;
        CHECK(length && at + length <= words.size());
        if ((words[at] & 0xffff) == 43 && length == 4 && words[at + 3] == 0x3f000000u) {
            words[at + 3] = 0x3e800000u;
            ++changed;
        }
        at += length;
    }
    CHECK(changed == 1);
    return words;
}

typedef std::vector<uint8_t> Uuid;

static Uuid pipeline_identifier(const IntrospectionFunctions &f, VkPipeline pipeline)
{
    VkPipelineInfoEXT info{VK_STRUCTURE_TYPE_PIPELINE_INFO_EXT};
    info.pipeline = pipeline;
    VkPipelinePropertiesIdentifierEXT out{VK_STRUCTURE_TYPE_PIPELINE_PROPERTIES_IDENTIFIER_EXT};
    std::memset(out.pipelineIdentifier, 0, VK_UUID_SIZE);
    OK(f.vkGetPipelinePropertiesEXT(device, &info,
        reinterpret_cast<VkBaseOutStructure *>(&out)));
    const Uuid id(out.pipelineIdentifier, out.pipelineIdentifier + VK_UUID_SIZE);
    CHECK(id != Uuid(VK_UUID_SIZE, 0));
    return id;
}

static Uuid module_identifier(const IntrospectionFunctions &f, VkShaderModule module,
    const std::vector<uint32_t> &words)
{
    VkShaderModuleIdentifierEXT live{VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT};
    f.vkGetShaderModuleIdentifierEXT(device, module, &live);
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4;
    info.pCode = words.data();
    VkShaderModuleIdentifierEXT described{VK_STRUCTURE_TYPE_SHADER_MODULE_IDENTIFIER_EXT};
    f.vkGetShaderModuleCreateInfoIdentifierEXT(device, &info, &described);
    CHECK(live.identifierSize && live.identifierSize <= VK_MAX_SHADER_MODULE_IDENTIFIER_SIZE_EXT &&
        live.identifierSize == described.identifierSize &&
        !std::memcmp(live.identifier, described.identifier, live.identifierSize));
    return Uuid(live.identifier, live.identifier + live.identifierSize);
}

// Everything the driver reports about a pipeline created with both capture
// flags, each value checked against "wanted". The result holds what the
// queries returned, for the comparison with submitted draws.
static CompiledPair inspect(const IntrospectionFunctions &f, VkPipeline pipeline,
    const CompiledPair &wanted)
{
    VkPipelineInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR};
    info.pipeline = pipeline;
    uint32_t count = 77;
    OK(f.vkGetPipelineExecutablePropertiesKHR(device, &info, &count, nullptr));
    CHECK(count == 2);
    VkPipelineExecutablePropertiesKHR properties[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR},
        {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR}};
    count = 1;
    CHECK(f.vkGetPipelineExecutablePropertiesKHR(device, &info, &count, properties) ==
        VK_INCOMPLETE && count == 1);
    count = 2;
    OK(f.vkGetPipelineExecutablePropertiesKHR(device, &info, &count, properties));
    CHECK(count == 2 && properties[0].stages == VK_SHADER_STAGE_VERTEX_BIT &&
        properties[1].stages == VK_SHADER_STAGE_FRAGMENT_BIT &&
        !std::strcmp(properties[0].name, "Vertex shader") &&
        !std::strcmp(properties[1].name, "Fragment shader") &&
        properties[0].subgroupSize == 32 && properties[1].subgroupSize == 32);
    CompiledPair seen{};
    for (uint32_t stage = 0; stage < 2; ++stage) {
        VkPipelineExecutableInfoKHR executable{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
        executable.pipeline = pipeline;
        executable.executableIndex = stage;
        count = 77;
        OK(f.vkGetPipelineExecutableStatisticsKHR(device, &executable, &count, nullptr));
        CHECK(count == 3);
        VkPipelineExecutableStatisticKHR statistics[3] = {
            {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR},
            {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR},
            {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR}};
        OK(f.vkGetPipelineExecutableStatisticsKHR(device, &executable, &count, statistics));
        CHECK(count == 3);
        static const char *const labels[3] = {"Register count", "Code size", "Local memory size"};
        const uint64_t values[3] = {wanted.stage[stage].gprs, wanted.stage[stage].code.size(),
            wanted.stage[stage].local_bytes};
        for (int i = 0; i < 3; ++i)
            CHECK(!std::strcmp(statistics[i].name, labels[i]) &&
                statistics[i].format == VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR &&
                statistics[i].value.u64 == values[i]);
        count = 77;
        OK(f.vkGetPipelineExecutableInternalRepresentationsKHR(device, &executable, &count,
            nullptr));
        CHECK(count == 1);
        VkPipelineExecutableInternalRepresentationKHR representation{
            VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INTERNAL_REPRESENTATION_KHR};
        OK(f.vkGetPipelineExecutableInternalRepresentationsKHR(device, &executable, &count,
            &representation));
        CHECK(count == 1 && !representation.isText &&
            representation.dataSize == wanted.stage[stage].code.size());
        std::vector<unsigned char> code(representation.dataSize);
        representation.pData = code.data();
        OK(f.vkGetPipelineExecutableInternalRepresentationsKHR(device, &executable, &count,
            &representation));
        CHECK(count == 1 && representation.dataSize == code.size() &&
            code == wanted.stage[stage].code);
        seen.stage[stage] = {static_cast<uint32_t>(statistics[0].value.u64),
            static_cast<uint32_t>(statistics[2].value.u64), code};
    }
    return seen;
}

static unsigned programs_checked;

// Submitted draw i referenced exactly the executables the queries returned for
// the pipeline wanted[i], with the sizes and register counts in its packet.
static void check_programs(const std::vector<const CompiledPair *> &wanted, int line)
{
    if (fixture::programs.size() != wanted.size()) {
        std::printf("FAIL line %d: %u programs seen, %u wanted\n", line,
            static_cast<unsigned>(fixture::programs.size()),
            static_cast<unsigned>(wanted.size()));
        std::exit(1);
    }
    for (size_t i = 0; i < wanted.size(); ++i)
        for (int stage = 0; stage < 2; ++stage) {
            const fixture::SeenProgram &seen = fixture::programs[i];
            const Compiled &want = wanted[i]->stage[stage];
            if (seen.bytes[stage] != want.code.size() || seen.gprs[stage] != want.gprs ||
                seen.code[stage] != want.code) {
                std::printf("FAIL line %d: draw %u stage %d: packet has %u bytes and %u GPRs, "
                    "inspection %u and %u; code %s\n", line, static_cast<unsigned>(i), stage,
                    seen.bytes[stage], seen.gprs[stage],
                    static_cast<unsigned>(want.code.size()), want.gprs,
                    seen.code[stage] == want.code ? "equal" : "differs");
                std::exit(1);
            }
            ++programs_checked;
        }
}
#define PROGRAMS(...) check_programs(__VA_ARGS__, __LINE__)

static void run_joint(HMODULE compiler, bool reversed)
{
    const size_t allocations_before = fixture::allocations.size();
    const VkDevice saved = device;
    const VkQueue saved_queue = queue;
    device = create_joint_device(reversed);
    CHECK(load_device_functions(device));
    vkGetDeviceQueue(device, family, 0, &queue);
    IntrospectionFunctions f;
#define LOAD(name) f.name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    CHECK(f.name);
    INTROSPECTION_FUNCTIONS(LOAD)
#undef LOAD

    Scene scene;
    create_scene(scene); // scene.pipeline: no capture flags

    const std::vector<uint32_t> vertex_words = read_words("vertex.spv");
    const std::vector<uint32_t> fragment_words = read_words("fragment.spv");
    const std::vector<uint32_t> quarter_words = quarter_fragment(fragment_words);
    const CompiledPair expected_a = compile_pair(compiler, vertex_words, fragment_words);
    const CompiledPair expected_b = compile_pair(compiler, vertex_words, quarter_words);
    // The two pipelines must be tellable apart in a submitted draw.
    CHECK(expected_a.stage[1].code != expected_b.stage[1].code);

    VkShaderModuleCreateInfo module_info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    module_info.codeSize = quarter_words.size() * 4;
    module_info.pCode = quarter_words.data();
    VkShaderModule quarter = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(device, &module_info, nullptr, &quarter));
    const Uuid vertex_id = module_identifier(f, scene.vertex, vertex_words);
    const Uuid fragment_id = module_identifier(f, scene.fragment, fragment_words);
    const Uuid quarter_id = module_identifier(f, quarter, quarter_words);
    CHECK(vertex_id != fragment_id && vertex_id != quarter_id && fragment_id != quarter_id);

    const VkPipelineCreateFlags capture = VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR |
        VK_PIPELINE_CREATE_CAPTURE_INTERNAL_REPRESENTATIONS_BIT_KHR;
    const VkPipelineCreateFlags forbidden = capture |
        VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    const auto poison = reinterpret_cast<VkPipeline>(static_cast<uintptr_t>(0x5a5a5a58));
    // Cache control on the same device, with capturing pipelines. A forbidden
    // compile with early return stops the batch after the first pipeline.
    VkPipeline a = VK_NULL_HANDLE;
    create_pipeline(scene, scene.fragment, scene.layout,
        [&](const VkGraphicsPipelineCreateInfo &base) {
            VkGraphicsPipelineCreateInfo infos[3] = {base, base, base};
            infos[0].flags = infos[2].flags = capture;
            infos[1].flags = forbidden | VK_PIPELINE_CREATE_EARLY_RETURN_ON_FAILURE_BIT;
            VkPipeline out[3] = {poison, poison, poison};
            const size_t live = fixture::allocations.size();
            CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 3, infos, nullptr, out) ==
                VK_PIPELINE_COMPILE_REQUIRED);
            CHECK(out[0] && out[0] != poison && !out[1] && !out[2]);
            CHECK(fixture::allocations.size() == live + 2); // one pipeline's two programs
            a = out[0];
        });
    // Without early return the batch goes on.
    VkPipeline b = VK_NULL_HANDLE;
    create_pipeline(scene, quarter, scene.layout,
        [&](const VkGraphicsPipelineCreateInfo &base) {
            VkGraphicsPipelineCreateInfo infos[2] = {base, base};
            infos[0].flags = forbidden;
            infos[1].flags = capture;
            VkPipeline out[2] = {poison, poison};
            const size_t live = fixture::allocations.size();
            CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 2, infos, nullptr, out) ==
                VK_PIPELINE_COMPILE_REQUIRED);
            CHECK(!out[0] && out[1] && out[1] != poison);
            CHECK(fixture::allocations.size() == live + 2);
            b = out[1];
        });
    // The pipelines and their captured code outlive the module.
    vkDestroyShaderModule(device, quarter, nullptr);

    const CompiledPair seen_a = inspect(f, a, expected_a);
    const CompiledPair seen_b = inspect(f, b, expected_b);
    const Uuid id_a = pipeline_identifier(f, a), id_b = pipeline_identifier(f, b);
    CHECK(id_a != id_b);
    // Capture flags are not part of the identifier.
    CHECK(pipeline_identifier(f, scene.pipeline) == id_a);

    const auto begin = [&](VkPipeline pipeline, VkIndexType type = VK_INDEX_TYPE_UINT16) {
        begin_commands(scene);
        begin_pass(scene);
        bind(scene, type);
        vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    };
    const auto finish = [&] {
        vkCmdEndRenderPass(scene.cmd);
        end_commands(scene);
        submit(scene);
    };

    // Stride 20 over VkMultiDrawInfoEXT. The array is read while recording;
    // what its gaps and later contents hold would draw rectangle 11.
    uint32_t array[5 * 3];
    for (int i = 0; i < 14; ++i) array[i] = i % 2 ? 6 : 66;
    const int sparse[] = {1, 4, 6};
    for (int i = 0; i < 3; ++i) {
        array[i * 5] = sparse[i] * 6;
        array[i * 5 + 1] = 6;
    }
    begin(a);
    vkCmdDrawMultiEXT(scene.cmd, 3, reinterpret_cast<const VkMultiDrawInfoEXT *>(array),
        1, 0, 20);
    for (int i = 0; i < 14; ++i) array[i] = i % 2 ? 6 : 66;
    finish();
    IMAGE(tiles({1, 4, 6}), "capture pipeline, multi draw, stride 20");
    PACKETS({{6, 6, 1, 0, 0}, {24, 6, 1, 0, 0}, {36, 6, 1, 0, 0}});
    PROGRAMS({&seen_a, &seen_a, &seen_a});

    // Two instances, a zero vertex count, drawCount 0 and instanceCount 0.
    const VkMultiDrawInfoEXT packed[3] = {{9 * 6, 6}, {5 * 6, 0}, {2 * 6, 12}};
    const VkMultiDrawInfoEXT hidden[1] = {{66, 6}};
    begin(a);
    vkCmdDrawMultiEXT(scene.cmd, 3, packed, 2, 0, sizeof(packed[0]));
    vkCmdDrawMultiEXT(scene.cmd, 0, hidden, 1, 0, sizeof(hidden[0]));
    vkCmdDrawMultiEXT(scene.cmd, 1, hidden, 0, 0, sizeof(hidden[0]));
    finish();
    IMAGE(tiles({9, 2, 3}), "capture pipeline, packed multi draw");
    PACKETS({{54, 6, 2, 0, 0}, {12, 12, 2, 0, 0}});
    PROGRAMS({&seen_a, &seen_a});

    for (VkIndexType type : {VK_INDEX_TYPE_UINT16, VK_INDEX_TYPE_UINT32}) {
        const uint32_t element = type == VK_INDEX_TYPE_UINT16 ? 2u : 4u;
        VkMultiDrawIndexedInfoEXT each[3] = {{0, 6, 2 * 6}, {12, 6, 3 * 6}, {54, 6, -8 * 6}};
        begin(a, type);
        vkCmdDrawMultiIndexedEXT(scene.cmd, 3, each, 1, 0, sizeof(each[0]), nullptr);
        std::memset(each, 0, sizeof(each));
        finish();
        IMAGE(tiles({2, 5, 1}), "capture pipeline, indexed multi draw, element offsets");
        PACKETS({{0, 6, 1, element, 12}, {12, 6, 1, element, 18}, {54, 6, 1, element, -48}});
        PROGRAMS({&seen_a, &seen_a, &seen_a});

        // pVertexOffset replaces the elements' offsets.
        const VkMultiDrawIndexedInfoEXT replaced[2] = {{0, 6, 30}, {4 * 6, 6, 30}};
        int32_t shift = 2 * 6;
        begin(a, type);
        vkCmdDrawMultiIndexedEXT(scene.cmd, 2, replaced, 1, 0, sizeof(replaced[0]), &shift);
        shift = 0;
        finish();
        IMAGE(tiles({2, 6}), "capture pipeline, indexed multi draw, shared offset");
        PACKETS({{0, 6, 1, element, 12}, {24, 6, 1, element, 12}});
        PROGRAMS({&seen_a, &seen_a});
    }

    // Rebinding between multi draws: each packet carries the pipeline bound
    // when it was recorded. No image: the fake GPU does not run b's shader.
    const VkMultiDrawInfoEXT first_two[2] = {{0, 6}, {6, 6}};
    const VkMultiDrawIndexedInfoEXT three[3] = {{12, 6, 0}, {18, 6, 0}, {24, 6, 0}};
    const VkMultiDrawInfoEXT last[1] = {{30, 6}};
    begin(a);
    vkCmdDrawMultiEXT(scene.cmd, 2, first_two, 1, 0, sizeof(first_two[0]));
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, b);
    vkCmdDrawMultiIndexedEXT(scene.cmd, 3, three, 1, 0, sizeof(three[0]), nullptr);
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, a);
    vkCmdDrawMultiEXT(scene.cmd, 1, last, 1, 0, sizeof(last[0]));
    finish();
    PACKETS({{0, 6, 1, 0, 0}, {6, 6, 1, 0, 0}, {12, 6, 1, 2, 0}, {18, 6, 1, 2, 0},
        {24, 6, 1, 2, 0}, {30, 6, 1, 0, 0}});
    PROGRAMS({&seen_a, &seen_a, &seen_b, &seen_b, &seen_b, &seen_a});

    // Submissions change nothing the queries report.
    inspect(f, a, expected_a);
    inspect(f, b, expected_b);
    CHECK(pipeline_identifier(f, a) == id_a && pipeline_identifier(f, b) == id_b);

    OK(vkDeviceWaitIdle(device));
    vkDestroyPipeline(device, a, nullptr);
    vkDestroyPipeline(device, b, nullptr);
    destroy_scene(scene);
    vkDestroyDevice(device, nullptr);
    CHECK(fixture::allocations.size() == allocations_before);
    device = saved;
    queue = saved_queue;
    CHECK(load_device_functions(device));
}

static void test_multi_introspection(const char *compiler_path)
{
    const HMODULE compiler = LoadLibraryA(compiler_path);
    CHECK(compiler);
    check_joint_support();
    for (const bool reversed : {false, true}) run_joint(compiler, reversed);
    FreeLibrary(compiler);
    std::printf("PASS multi-introspection: 2 devices, %u submitted shader programs equal to "
        "the inspected code\n", programs_checked);
}
#undef PROGRAMS
#undef INTROSPECTION_FUNCTIONS
#endif

// An instance created on the driver's own entry points, with no loader.
static VkInstance make_driver_instance(PFN_vkGetInstanceProcAddr driver, bool properties2)
{
    const char *name = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
    create.enabledExtensionCount = properties2 ? 1 : 0;
    create.ppEnabledExtensionNames = &name;
    const auto function = reinterpret_cast<PFN_vkCreateInstance>(
        driver(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(function);
    VkInstance out = VK_NULL_HANDLE;
    OK(function(&create, nullptr, &out));
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out, &backend);
#endif
    return out;
}

// An instance as the test reaches the driver: the fixture's entry points, or the
// loader, with the tested ICD loaded directly when a path was given.
static VkInstance make_instance(bool properties2)
{
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    return make_driver_instance(gipa, properties2);
#else
    const char *extensions[2] = {};
    uint32_t enabled = 0;
    if (properties2)
        extensions[enabled++] = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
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
        extensions[enabled++] = VK_LUNARG_DIRECT_DRIVER_LOADING_EXTENSION_NAME;
        create.pNext = &drivers;
    }
    create.enabledExtensionCount = enabled;
    create.ppEnabledExtensionNames = extensions;
    const auto function = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(function);
    VkInstance out = VK_NULL_HANDLE;
    OK(function(&create, nullptr, &out));
    return out;
#endif
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool require_graphics = false;
    bool expect_no_multi_draw = false;
    const char *only = nullptr;
    std::vector<const char *> paths;
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    const char *compiler_path = nullptr;
#endif
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-graphics")) require_graphics = true;
        else if (!std::strcmp(argv[i], "--expect-no-multi-draw")) expect_no_multi_draw = true;
        else if (!std::strcmp(argv[i], "--require-compute")) require_compute = true;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
        else if (!std::strncmp(argv[i], "--profile=", 10)) fixture::profile = argv[i] + 10;
        else if (!std::strncmp(argv[i], "--compiler=", 11)) compiler_path = argv[i] + 11;
#endif
        else paths.push_back(argv[i]);
    }
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    CHECK(paths.empty());
    gipa = vk_icdGetInstanceProcAddr;
    std::printf("backend: fake WDDM, profile %s\n", fixture::profile.c_str());
#else
    CHECK(paths.size() >= 1 && paths.size() <= 2);
    HMODULE loader = LoadLibraryA(paths[0]);
    CHECK(loader);
    auto symbol = GetProcAddress(loader, "vkGetInstanceProcAddr");
    CHECK(symbol);
    std::memcpy(&gipa, &symbol, sizeof(gipa));
    if (paths.size() == 2) {
        tested_icd = LoadLibraryA(paths[1]);
        CHECK(tested_icd);
        std::printf("ICD: %s (direct driver loading)\n", paths[1]);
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
    compute_queue = (queue_properties.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    std::printf("queue flags 0x%x\n", queue_properties.queueFlags);
    CHECK(!require_compute || compute_queue);
    const uint32_t mask = advertised_extensions();
    if (expect_no_multi_draw) {
        CHECK(!(mask & 2u));
        DeviceRequest plain;
        plain.extensions = 0;
        VkDevice created = VK_NULL_HANDLE;
        OK(try_device(plain, nullptr, nullptr, &created));
        CHECK(!vkGetDeviceProcAddr(created, "vkCmdDrawMultiEXT"));
        CHECK(!vkGetDeviceProcAddr(created, "vkCmdDrawMultiIndexedEXT"));
        const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
            vkGetDeviceProcAddr(created, "vkDestroyDevice"));
        CHECK(destroy);
        destroy(created, nullptr);
        vkDestroyInstance(instance, nullptr);
        std::puts("PASS multi-draw extension and both entry points absent");
        return 0;
    }
    if (!mask) {
        check_not_offered((queue_properties.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0);
        vkDestroyInstance(instance, nullptr);
        std::printf("SKIP: the device offers none of the four extensions (queue flags 0x%x); "
            "verified that it refuses them\n", queue_properties.queueFlags);
        return require_graphics ? 3 : 0;
    }
    CHECK(queue_properties.queueFlags & VK_QUEUE_GRAPHICS_BIT);

    const auto wants = [only](const char *name) { return !only || !std::strcmp(only, name); };
    unsigned groups = 0;
    if (wants("gating")) { test_gating(); ++groups; }
    if (wants("instance-dependency")) { test_instance_dependency(); ++groups; }

    VkPhysicalDeviceFeatures features{};
    features.multiDrawIndirect = VK_TRUE;
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    conditional.conditionalRendering = VK_TRUE;
    VkPhysicalDeviceMultiDrawFeaturesEXT multi{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTI_DRAW_FEATURES_EXT, &conditional};
    multi.multiDraw = VK_TRUE;
    OK(try_device(DeviceRequest(), &features, &multi, &device));
    if (!load_device_functions(device)) return 1;
    vkGetDeviceQueue(device, family, 0, &queue);
    CHECK(queue);

    Scene scene;
    create_scene(scene);
    scene.parameters = create_buffer(PARAMETER_BYTES, VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    scene.source = create_buffer(256, VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT |
        VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT);
    if (wants("indirect")) { test_indirect(scene); ++groups; }
    if (wants("indexed")) { test_indexed(scene); ++groups; }
    if (wants("late-read")) { test_late_read(scene); ++groups; }
    if (wants("count")) {
        test_count(scene, khr_count());
        test_count(scene, amd_count());
        ++groups;
    }
    if (wants("count-order")) { test_count_order(scene); ++groups; }
    if (wants("count-invalid")) { test_count_invalid(scene); ++groups; }
    if (wants("count-alone")) { test_count_alone(); ++groups; }
    if (wants("multi")) { test_multi(scene); ++groups; }
    if (wants("conditional")) { test_conditional(scene); ++groups; }
    if (wants("uniform")) {
        VkPhysicalDeviceProperties limits{};
        vkGetPhysicalDeviceProperties(physical, &limits);
        if (limits.limits.maxUniformBufferRange) { test_uniform(scene); ++groups; }
        else std::printf("SKIP uniform: no uniform buffers on this miniport\n");
    }
    if (wants("stride")) { test_stride(scene); ++groups; }
    if (wants("zero-records")) { test_zero_records(scene); ++groups; }
    if (wants("maximum")) { test_maximum(scene); ++groups; }
    if (wants("secondary")) { test_secondary(scene); ++groups; }
    if (wants("sync")) { test_sync(scene); ++groups; }
    if (wants("features")) { test_features(); ++groups; }
    if (wants("order-transfer")) { test_order_transfer(scene); ++groups; }
    if (wants("order-compute")) {
        if (compute_queue) { test_order_compute(scene); ++groups; }
        else std::printf("SKIP order-compute: no compute queue\n");
    }
#ifdef OSVGPU_DRAW_INDIRECT_FIXTURE
    if (wants("multi-introspection") && (compiler_path || only)) {
        CHECK(compiler_path);
        test_multi_introspection(compiler_path);
        ++groups;
    }
#endif
    CHECK(groups);
    OK(vkDeviceWaitIdle(device));
    destroy_buffer(scene.parameters);
    destroy_buffer(scene.source);
    destroy_scene(scene);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("PASS: %u groups, %u submissions, %u images of %ux%u compared\n", groups,
        submissions, images_checked, unsigned(WIDTH), unsigned(HEIGHT));
    return 0;
}
