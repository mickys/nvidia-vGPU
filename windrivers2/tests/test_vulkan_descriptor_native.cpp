// SPDX-License-Identifier: MIT
// Descriptor commands on the shader paths: what each call leaves in a
// descriptor is read by a draw or a dispatch and checked in memory.
//
// Graphics: a 64x48 target holds a 4x2 grid of rectangles, six vertices each.
// Draw i lights rectangle i with the color its descriptors select; every pixel
// of the target is compared. Compute: the dispatched program stores 60 at byte
// 12 of the storage range the descriptor names; every word of the buffer is
// compared, so a wrong offset shows twice.
//
//   test_vulkan_descriptor_native.exe <vulkan-1.dll> [<icd.dll>]
//       [--require-graphics] [--require-compute] [--only=<group>]
//     goes through a Khronos loader. With an ICD path the loader uses
//     VK_LUNARG_direct_driver_loading in exclusive mode. Reads vertex.spv,
//     fragment.spv, uniform.spv, uniform-vertex.spv, uniform-combine.spv and
//     compute.spv (assembled from tests/spirv/) from the current directory.
//   test_vulkan_descriptor_native_fixture.exe [--only=<group>]
//     (-DOSVGPU_DESCRIPTOR_FIXTURE) links the ICD with a fake WDDM backend and
//     the real shader compiler, whose DLLs must be beside the program. The fake
//     GPU clears, rasterizes the fetched triangles, reads the constant buffers
//     each draw packet binds, and runs the compute packet's store. It does not
//     execute shader code.
//
// Groups: push-gating, push-draw, push-merge, push-template, push-switch,
// push-immutable, push-compute.
//
// A loader run makes only valid calls, within the limits and features the driver
// reports: checked before the groups run, and again for each set layout,
// pipeline layout and sampler the runner creates. Refusals of invalid calls are
// checked in the fixture builds. push-immutable needs a sampler in a set layout, so a
// loader run skips it on a driver that reports none.
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#ifdef OSVGPU_DESCRIPTOR_FIXTURE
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
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
#define OK(call) do { \
    const VkResult check_result = (call); \
    if (check_result != VK_SUCCESS) { \
        std::printf("FAIL line %d: %s returned %d\n", __LINE__, #call, int(check_result)); \
        std::fflush(stdout); \
        std::exit(1); \
    } \
} while (0)

#ifdef OSVGPU_DESCRIPTOR_FIXTURE
extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);
extern "C" bool osvgpu_vulkan_fixture_pushed_buffer(VkCommandBuffer, uint32_t, uint32_t,
    VkDescriptorBufferInfo *, uint64_t *);

namespace fixture {
static const LUID luid{0x1234, 0};
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
struct Allocation { unsigned char *backing; UINT bytes, width, height, pitch; };
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static D3DKMT_HANDLE next_allocation = 100;
// What a lock of a compute target returns, apart from the application's pages,
// so a missing readback shows.
static std::map<D3DKMT_HANDLE, std::vector<unsigned char>> written;
// Byte offset of the color inside the fragment stage's constant buffer, as the
// bound fragment shader declares it.
static uint32_t fragment_member;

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
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY |
        OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    info->reserved = OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 |
        OSVGPU_UMD_FEATURE2_SPIRV_INDEXED | OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED |
        OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK |
        OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM |
        OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE;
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

// A zero vertex count clears the scissor rectangle; otherwise it is a triangle
// list. The color is position * (.5, .5, .5, 1) without constant buffers, else
// the sum of the colors the bound stages read.
static bool attachment_work(const osvgpu_wddm_spirv_indexed_pass &work, UINT refs,
    const float *constant)
{
    const auto &state = work.pass.draw.state;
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
    if (refs != 4 || state.vertex_count % 3 || work.index.element_bytes) return false;
    const Allocation &vertices = allocations.at(allocation_list[3].hAllocation);
    const float sx = as_float(state.scale[0]), sy = as_float(state.scale[1]);
    const float ox = as_float(state.offset[0]), oy = as_float(state.offset[1]);
    for (uint32_t triangle = 0; triangle < state.vertex_count / 3; ++triangle) {
        float position[3][4], px[3], py[3];
        for (int corner = 0; corner < 3; ++corner) {
            const uint64_t vertex = uint64_t{state.first_vertex} + triangle * 3 + corner;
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
                        unorm(constant ? constant[c] : value * (c == 3 ? 1.0f : 0.5f));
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
            !attachment_work(work, args->AllocationCount, nullptr))
            return STATUS_INVALID_PARAMETER;
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW) {
        osvgpu_wddm_spirv_uniform_draw work;
        std::memcpy(&work, command_buffer, sizeof(work));
        if (args->CommandLength != sizeof(work)) return STATUS_INVALID_PARAMETER;
        float color[4]{};
        for (int stage = 0; stage < 2; ++stage) {
            const auto &binding = work.uniform[stage];
            if (!binding.range) continue;
            const uint32_t member = stage ? fragment_member : 0;
            if (binding.range < member + 16 || binding.allocation >= args->AllocationCount)
                return STATUS_INVALID_PARAMETER;
            const Allocation &source =
                allocations.at(allocation_list[binding.allocation].hAllocation);
            if (uint64_t{binding.offset} + binding.range > source.bytes)
                return STATUS_INVALID_PARAMETER;
            float part[4];
            std::memcpy(part, source.backing + binding.offset + member, sizeof(part));
            for (int c = 0; c < 4; ++c) color[c] += part[c];
        }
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
static void fragment_color_at(uint32_t member) { fixture::fragment_member = member; }
// Push record `index` must hold exactly `expected` for the buffer binding, or
// nothing when expected is null.
static void check_snapshot(VkCommandBuffer cmd, uint32_t index, uint32_t binding,
    const VkDescriptorBufferInfo *expected, int line)
{
    VkDescriptorBufferInfo info{};
    uint64_t generation = 0;
    const bool found = osvgpu_vulkan_fixture_pushed_buffer(cmd, index, binding, &info,
        &generation);
    const bool matches = found && (expected
        ? generation && info.buffer == expected->buffer && info.offset == expected->offset &&
            info.range == expected->range
        : !generation && !info.buffer);
    if (!matches) {
        std::printf("FAIL line %d: push record %u binding %u holds offset %llu generation "
            "%llu (record found %d), expected %s %llu\n", line, index, binding,
            static_cast<unsigned long long>(info.offset),
            static_cast<unsigned long long>(generation), int(found),
            expected ? "offset" : "nothing", expected ?
                static_cast<unsigned long long>(expected->offset) : 0ull);
        std::exit(1);
    }
}
#else
static constexpr bool offline = false;
static void fragment_color_at(uint32_t) {}
// A loader run has no view of a push record; the offline build checks them.
static void check_snapshot(VkCommandBuffer, uint32_t, uint32_t,
    const VkDescriptorBufferInfo *, int) {}
#endif

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) \
    X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceProperties2KHR) \
    X(vkGetPhysicalDeviceFormatProperties) \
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
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkQueueSubmit) \
    X(vkCmdPipelineBarrier) X(vkCmdCopyImageToBuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
    X(vkCmdBindVertexBuffers) X(vkCmdDraw) \
    X(vkCreateSampler) X(vkDestroySampler) \
    X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) \
    X(vkCreateDescriptorPool) X(vkDestroyDescriptorPool) \
    X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) X(vkCmdBindDescriptorSets)
// Resolved on a device with a compute queue.
#define COMPUTE_FUNCTIONS(X) X(vkCreateComputePipelines) X(vkCmdDispatch)

#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
COMPUTE_FUNCTIONS(DECLARE)
DECLARE(vkCmdPushDescriptorSetKHR)
DECLARE(vkCmdPushDescriptorSetWithTemplateKHR)
DECLARE(vkCreateDescriptorUpdateTemplateKHR)
DECLARE(vkDestroyDescriptorUpdateTemplateKHR)
#undef DECLARE

static PFN_vkGetInstanceProcAddr gipa;
#ifndef OSVGPU_DESCRIPTOR_FIXTURE
static HMODULE tested_icd;
#endif
static VkInstance instance;
static VkPhysicalDevice physical;
static VkPhysicalDeviceProperties properties;
static VkDevice device;
static VkQueue queue;
static bool graphics_queue, compute_queue;
static unsigned submissions, images_checked, buffers_checked;

enum { WIDTH = 64, HEIGHT = 48, PIXELS = WIDTH * HEIGHT, PIXEL_BYTES = PIXELS * 4 };
enum { TILES = 8, VERTICES = TILES * 6 };
static const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;

// Colors in the uniform buffer, one per 256-byte slot. The A0 colors have no
// alpha, so that a sum of two stages keeps alpha 1. Slots past the table hold
// gray, which no check expects.
enum Color { RED, GREEN, BLUE, YELLOW, CYAN, WHITE, BLACK, RED_A0, GREEN_A0, BLUE_A0,
    COLORS, SLOTS = 16, SLOT_BYTES = 256 };
static const float color_table[COLORS][4] = {
    {1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}, {1, 1, 0, 1}, {0, 1, 1, 1},
    {1, 1, 1, 1}, {0, 0, 0, 1}, {1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}};

struct Rgb { unsigned char r, g, b; };
static const Rgb rgb_red{255, 0, 0}, rgb_green{0, 255, 0}, rgb_blue{0, 0, 255},
    rgb_yellow{255, 255, 0}, rgb_cyan{0, 255, 255}, rgb_white{255, 255, 255},
    rgb_black{0, 0, 0};

// ---------------------------------------------------------------------------
// Resources.

// Live VkDeviceMemory objects, checked against maxMemoryAllocationCount before
// each allocation. check_use is defined with the layout checks below.
static uint32_t live_allocations;
static void check_use(const std::string &limit, uint32_t used, uint32_t reported);

static void free_memory(VkDeviceMemory memory)
{
    vkFreeMemory(device, memory, nullptr);
    --live_allocations;
}

static VkDeviceMemory allocate_memory(const VkMemoryRequirements &requirements)
{
    VkPhysicalDeviceMemoryProperties memory_properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_properties);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory_properties.memoryTypeCount; ++i) {
        if (!(requirements.memoryTypeBits & (1u << i)) ||
            (memory_properties.memoryTypes[i].propertyFlags & wanted) != wanted) continue;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = requirements.size;
        info.memoryTypeIndex = i;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        check_use("maxMemoryAllocationCount", live_allocations + 1,
            properties.limits.maxMemoryAllocationCount);
        OK(vkAllocateMemory(device, &info, nullptr, &memory));
        ++live_allocations;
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
    free_memory(b.memory);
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

// With binding >= 0 the module's one "OpDecorate Binding" is set to it, so that
// two stages can read two bindings.
static VkShaderModule create_module(const char *path, int binding = -1)
{
    std::vector<uint32_t> words = read_words(path);
    if (binding >= 0) {
        unsigned patched = 0;
        for (size_t at = 5; at < words.size();) {
            const uint32_t count = words[at] >> 16, opcode = words[at] & 0xffff;
            CHECK(count && at + count <= words.size());
            if (opcode == 71 && count == 4 && words[at + 2] == 33) {
                words[at + 3] = static_cast<uint32_t>(binding);
                ++patched;
            }
            at += count;
        }
        CHECK(patched == 1);
    }
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4;
    info.pCode = words.data();
    VkShaderModule module = VK_NULL_HANDLE;
    OK(vkCreateShaderModule(device, &info, nullptr, &module));
    return module;
}

struct Scene {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory image_memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    HostBuffer readback, vertices, colors;
};

static Rgb expected_tiles[TILES];
static bool tile_lit[TILES];

static void tile_rect(int tile, int &x, int &y, int &w, int &h)
{
    x = tile % 4 * 16 + 2;
    y = tile / 4 * 24 + 2;
    w = 12;
    h = 20;
}

static void expect_clear()
{
    for (bool &lit : tile_lit) lit = false;
}

static void expect(int tile, Rgb color)
{
    tile_lit[tile] = true;
    expected_tiles[tile] = color;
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
    VkAttachmentDescription attachment{};
    attachment.format = color_format;
    attachment.samples = VK_SAMPLE_COUNT_1_BIT;
    attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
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
    VkRenderPassCreateInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    pass.attachmentCount = 1;
    pass.pAttachments = &attachment;
    pass.subpassCount = 1;
    pass.pSubpasses = &subpass;
    pass.dependencyCount = 2;
    pass.pDependencies = dependencies;
    OK(vkCreateRenderPass(device, &pass, nullptr, &scene.pass));
    VkFramebufferCreateInfo framebuffer{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer.renderPass = scene.pass;
    framebuffer.attachmentCount = 1;
    framebuffer.pAttachments = &scene.view;
    framebuffer.width = WIDTH;
    framebuffer.height = HEIGHT;
    framebuffer.layers = 1;
    OK(vkCreateFramebuffer(device, &framebuffer, nullptr, &scene.framebuffer));
    scene.readback = create_buffer(PIXEL_BYTES, VK_BUFFER_USAGE_TRANSFER_DST_BIT);
    scene.vertices = create_buffer(VERTICES * 16, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
    float *out = reinterpret_cast<float *>(scene.vertices.mapped);
    for (int tile = 0; tile < TILES; ++tile) {
        int x, y, w, h;
        tile_rect(tile, x, y, w, h);
        const float x0 = static_cast<float>(x) / (WIDTH / 2) - 1;
        const float x1 = static_cast<float>(x + w) / (WIDTH / 2) - 1;
        const float y0 = static_cast<float>(y) / (HEIGHT / 2) - 1;
        const float y1 = static_cast<float>(y + h) / (HEIGHT / 2) - 1;
        const float corners[6][2] = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y0}, {x1, y1}, {x0, y1}};
        for (auto &corner : corners) {
            *out++ = corner[0];
            *out++ = corner[1];
            *out++ = 0.5f;
            *out++ = 1.0f;
        }
    }
    scene.colors = create_buffer(SLOTS * SLOT_BYTES, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
    const float gray[4] = {0.5f, 0.5f, 0.5f, 1.0f};
    for (int slot = 0; slot < SLOTS; ++slot)
        for (int word = 0; word < SLOT_BYTES / 16; ++word)
            std::memcpy(scene.colors.mapped + slot * SLOT_BYTES + word * 16, gray, 16);
    for (int slot = 0; slot < COLORS; ++slot)
        std::memcpy(scene.colors.mapped + slot * SLOT_BYTES, color_table[slot], 16);
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    OK(vkCreateCommandPool(device, &pool, nullptr, &scene.pool));
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = scene.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    OK(vkAllocateCommandBuffers(device, &allocate, &scene.cmd));
}

static void destroy_scene(Scene &scene)
{
    destroy_buffer(scene.readback);
    destroy_buffer(scene.vertices);
    destroy_buffer(scene.colors);
    vkDestroyCommandPool(device, scene.pool, nullptr);
    vkDestroyFramebuffer(device, scene.framebuffer, nullptr);
    vkDestroyRenderPass(device, scene.pass, nullptr);
    vkDestroyImageView(device, scene.view, nullptr);
    vkDestroyImage(device, scene.image, nullptr);
    free_memory(scene.image_memory);
}

// A pipeline over one set layout and its push constant ranges.
struct Shaders {
    VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
};

// Every set layout, pipeline layout and sampler this runner creates stays within
// each limit it uses, as the driver reports it.
static uint32_t max_push_descriptors;
static std::map<VkDescriptorSetLayout, std::vector<VkDescriptorSetLayoutBinding>> set_bindings;

static void check_use(const std::string &limit, uint32_t used, uint32_t reported)
{
    static std::map<std::string, uint32_t> printed;
    if (!used) return;
    if (used > reported) {
        std::printf("FAIL limit %s: uses %u, the driver reports %u\n", limit.c_str(), used,
            reported);
        std::exit(1);
    }
    if (used > printed[limit]) {
        printed[limit] = used;
        std::printf("  limit %s: uses %u of %u\n", limit.c_str(), used, reported);
    }
}

// The descriptor limits of one pipeline layout over `bindings`
// (VUID-VkPipelineLayoutCreateInfo-descriptorType-03016 and following, and
// VUID-VkGraphicsPipelineCreateInfo-layout-01688 for the resources). The fixture
// links the ICD, whose graphics profile has no samplers; it runs the sampler
// layout anyway, so only a loader run holds the two sampler limits.
static void check_layout_limits(const std::vector<VkDescriptorSetLayoutBinding> &bindings)
{
    enum { SAMPLER, UNIFORM, UNIFORM_DYNAMIC, STORAGE, STORAGE_DYNAMIC, SAMPLED, IMAGE, INPUT,
        KINDS };
    const VkShaderStageFlagBits stages[] = {VK_SHADER_STAGE_VERTEX_BIT,
        VK_SHADER_STAGE_FRAGMENT_BIT, VK_SHADER_STAGE_COMPUTE_BIT};
    const char *stage_names[] = {"vertex", "fragment", "compute"};
    uint32_t total[KINDS]{}, stage[3][KINDS]{};
    for (const auto &binding : bindings) {
        bool kind[KINDS]{};
        switch (binding.descriptorType) {
        case VK_DESCRIPTOR_TYPE_SAMPLER: kind[SAMPLER] = true; break;
        case VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER:
            kind[SAMPLER] = kind[SAMPLED] = true; break;
        case VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:
        case VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER: kind[SAMPLED] = true; break;
        case VK_DESCRIPTOR_TYPE_STORAGE_IMAGE:
        case VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER: kind[IMAGE] = true; break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: kind[UNIFORM] = true; break;
        case VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC:
            kind[UNIFORM] = kind[UNIFORM_DYNAMIC] = true; break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: kind[STORAGE] = true; break;
        case VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC:
            kind[STORAGE] = kind[STORAGE_DYNAMIC] = true; break;
        case VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT: kind[INPUT] = true; break;
        default: CHECK(!"a descriptor type with no limit here");
        }
        for (int k = 0; k < KINDS; ++k) {
            if (!kind[k]) continue;
            total[k] += binding.descriptorCount;
            for (int i = 0; i < 3; ++i)
                if (binding.stageFlags & stages[i]) stage[i][k] += binding.descriptorCount;
        }
    }
    const VkPhysicalDeviceLimits &l = properties.limits;
    if (!offline) check_use("maxDescriptorSetSamplers", total[SAMPLER], l.maxDescriptorSetSamplers);
    check_use("maxDescriptorSetUniformBuffers", total[UNIFORM], l.maxDescriptorSetUniformBuffers);
    check_use("maxDescriptorSetUniformBuffersDynamic", total[UNIFORM_DYNAMIC],
        l.maxDescriptorSetUniformBuffersDynamic);
    check_use("maxDescriptorSetStorageBuffers", total[STORAGE], l.maxDescriptorSetStorageBuffers);
    check_use("maxDescriptorSetStorageBuffersDynamic", total[STORAGE_DYNAMIC],
        l.maxDescriptorSetStorageBuffersDynamic);
    check_use("maxDescriptorSetSampledImages", total[SAMPLED], l.maxDescriptorSetSampledImages);
    check_use("maxDescriptorSetStorageImages", total[IMAGE], l.maxDescriptorSetStorageImages);
    check_use("maxDescriptorSetInputAttachments", total[INPUT],
        l.maxDescriptorSetInputAttachments);
    for (int i = 0; i < 3; ++i) {
        const std::string in = std::string(" (") + stage_names[i] + ")";
        if (!offline)
            check_use("maxPerStageDescriptorSamplers" + in, stage[i][SAMPLER],
                l.maxPerStageDescriptorSamplers);
        check_use("maxPerStageDescriptorUniformBuffers" + in, stage[i][UNIFORM],
            l.maxPerStageDescriptorUniformBuffers);
        check_use("maxPerStageDescriptorStorageBuffers" + in, stage[i][STORAGE],
            l.maxPerStageDescriptorStorageBuffers);
        check_use("maxPerStageDescriptorSampledImages" + in, stage[i][SAMPLED],
            l.maxPerStageDescriptorSampledImages);
        check_use("maxPerStageDescriptorStorageImages" + in, stage[i][IMAGE],
            l.maxPerStageDescriptorStorageImages);
        check_use("maxPerStageDescriptorInputAttachments" + in, stage[i][INPUT],
            l.maxPerStageDescriptorInputAttachments);
        // Samplers are not resources; the fragment stage also counts the pass's
        // one color attachment. Only the stages a layout names are counted.
        uint32_t resources = stage[i][UNIFORM] + stage[i][STORAGE] + stage[i][SAMPLED] +
            stage[i][IMAGE] + stage[i][INPUT];
        if (resources && stages[i] == VK_SHADER_STAGE_FRAGMENT_BIT) ++resources;
        check_use("maxPerStageResources" + in, resources, l.maxPerStageResources);
    }
}

static VkDescriptorSetLayout create_set_layout(VkDescriptorSetLayoutCreateFlags flags,
    const std::vector<VkDescriptorSetLayoutBinding> &bindings)
{
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.flags = flags;
    info.bindingCount = static_cast<uint32_t>(bindings.size());
    info.pBindings = bindings.data();
    if (flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT) {
        uint32_t pushed = 0;
        for (const auto &binding : bindings) pushed += binding.descriptorCount;
        check_use("maxPushDescriptors", pushed, max_push_descriptors);
    }
    VkDescriptorSetLayout out = VK_NULL_HANDLE;
    OK(vkCreateDescriptorSetLayout(device, &info, nullptr, &out));
    set_bindings[out] = bindings;
    return out;
}

static VkPipelineLayout create_layout(VkDescriptorSetLayout set_layout,
    const std::vector<VkPushConstantRange> &ranges = {})
{
    VkPipelineLayoutCreateInfo info{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    info.setLayoutCount = set_layout ? 1 : 0;
    info.pSetLayouts = &set_layout;
    info.pushConstantRangeCount = static_cast<uint32_t>(ranges.size());
    info.pPushConstantRanges = ranges.data();
    check_use("maxBoundDescriptorSets", info.setLayoutCount,
        properties.limits.maxBoundDescriptorSets);
    for (const auto &range : ranges)
        check_use("maxPushConstantsSize", range.offset + range.size,
            properties.limits.maxPushConstantsSize);
    if (set_layout) {
        CHECK(set_bindings.count(set_layout));
        check_layout_limits(set_bindings[set_layout]);
    }
    VkPipelineLayout out = VK_NULL_HANDLE;
    OK(vkCreatePipelineLayout(device, &info, nullptr, &out));
    return out;
}

static VkPipeline create_graphics(const Scene &scene, VkPipelineLayout layout,
    const char *vertex_path, const char *vertex_entry, const char *fragment_path,
    const char *fragment_entry, int fragment_binding = -1, VkResult *result = nullptr)
{
    const VkShaderModule vertex = create_module(vertex_path);
    const VkShaderModule fragment = create_module(fragment_path, fragment_binding);
    VkPipelineShaderStageCreateInfo stages[2] = {
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO},
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = vertex_entry;
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = fragment_entry;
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
    info.renderPass = scene.pass;
    info.basePipelineIndex = -1;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const VkResult created = vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info,
        nullptr, &pipeline);
    if (result) {
        *result = created;
        CHECK((created == VK_SUCCESS) == (pipeline != VK_NULL_HANDLE));
    } else {
        OK(created);
        CHECK(pipeline);
    }
    vkDestroyShaderModule(device, fragment, nullptr);
    vkDestroyShaderModule(device, vertex, nullptr);
    return pipeline;
}

// The result of creating, over `layout`, the pipeline whose vertex stage reads
// binding 0 and whose fragment stage reads binding 1.
static VkResult try_graphics(const Scene &scene, VkPipelineLayout layout)
{
    VkResult result = VK_SUCCESS;
    const VkPipeline pipeline = create_graphics(scene, layout, "uniform-vertex.spv",
        "copyPosition", "uniform-combine.spv", "shade", 1, &result);
    if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
    return result;
}

// Fragment stage reads one uniform buffer at binding 0.
static Shaders uniform_shaders(const Scene &scene, VkDescriptorSetLayoutCreateFlags flags)
{
    Shaders out;
    out.set_layout = create_set_layout(flags, {{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
    out.layout = create_layout(out.set_layout);
    out.pipeline = create_graphics(scene, out.layout, "vertex.spv", "copyPosition",
        "uniform.spv", "shade");
    return out;
}

// The vertex stage reads binding 0, the fragment stage binding 1; the color is
// their sum.
static Shaders two_uniform_shaders(const Scene &scene, VkDescriptorSetLayoutCreateFlags flags)
{
    Shaders out;
    out.set_layout = create_set_layout(flags, {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}});
    out.layout = create_layout(out.set_layout);
    out.pipeline = create_graphics(scene, out.layout, "uniform-vertex.spv", "copyPosition",
        "uniform-combine.spv", "shade", 1);
    return out;
}

static Shaders compute_shaders(VkDescriptorSetLayoutCreateFlags flags)
{
    Shaders out;
    out.set_layout = create_set_layout(flags, {{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1,
        VK_SHADER_STAGE_COMPUTE_BIT, nullptr}});
    out.layout = create_layout(out.set_layout);
    const VkShaderModule module = create_module("compute.spv");
    VkComputePipelineCreateInfo info{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    info.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = module;
    info.stage.pName = "writeResult";
    info.layout = out.layout;
    info.basePipelineIndex = -1;
    OK(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &out.pipeline));
    CHECK(out.pipeline);
    vkDestroyShaderModule(device, module, nullptr);
    return out;
}

static void destroy_shaders(Shaders &shaders)
{
    vkDestroyPipeline(device, shaders.pipeline, nullptr);
    vkDestroyPipelineLayout(device, shaders.layout, nullptr);
    vkDestroyDescriptorSetLayout(device, shaders.set_layout, nullptr);
}

// One allocated set per entry of `layouts`.
struct Sets {
    VkDescriptorPool pool = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> sets;
};

static Sets allocate_sets(VkDescriptorType type, uint32_t per_set,
    const std::vector<VkDescriptorSetLayout> &layouts)
{
    Sets out;
    const uint32_t count = static_cast<uint32_t>(layouts.size());
    const VkDescriptorPoolSize size{type, per_set * count};
    VkDescriptorPoolCreateInfo pool{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pool.maxSets = count;
    pool.poolSizeCount = 1;
    pool.pPoolSizes = &size;
    OK(vkCreateDescriptorPool(device, &pool, nullptr, &out.pool));
    VkDescriptorSetAllocateInfo allocate{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    allocate.descriptorPool = out.pool;
    allocate.descriptorSetCount = count;
    allocate.pSetLayouts = layouts.data();
    out.sets.resize(count);
    OK(vkAllocateDescriptorSets(device, &allocate, out.sets.data()));
    return out;
}

static VkDescriptorBufferInfo slot(const Scene &scene, Color color)
{
    return {scene.colors.buffer, VkDeviceSize{SLOT_BYTES} * color, 16};
}

static VkWriteDescriptorSet buffer_write(VkDescriptorSet set, uint32_t binding,
    VkDescriptorType type, const VkDescriptorBufferInfo *info)
{
    VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet = set;
    write.dstBinding = binding;
    write.descriptorCount = 1;
    write.descriptorType = type;
    write.pBufferInfo = info;
    return write;
}

// ---------------------------------------------------------------------------
// Recording and submission.

static void begin_commands(Scene &scene)
{
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    OK(vkBeginCommandBuffer(scene.cmd, &begin));
}

static void begin_pass(Scene &scene)
{
    VkClearValue value{};
    value.color.float32[0] = value.color.float32[2] = value.color.float32[3] = 1.0f;
    VkRenderPassBeginInfo pass{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    pass.renderPass = scene.pass;
    pass.framebuffer = scene.framebuffer;
    pass.renderArea = {{0, 0}, {WIDTH, HEIGHT}};
    pass.clearValueCount = 1;
    pass.pClearValues = &value;
    vkCmdBeginRenderPass(scene.cmd, &pass, VK_SUBPASS_CONTENTS_INLINE);
}

static void bind_graphics(Scene &scene, const Shaders &shaders)
{
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shaders.pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(scene.cmd, 0, 1, &scene.vertices.buffer, &offset);
}

static void draw_tile(Scene &scene, int tile)
{
    vkCmdDraw(scene.cmd, 6, 1, 6 * tile, 0);
}

// Ends the render pass, appends the readback and ends the command buffer.
static void end_pass_and_commands(Scene &scene)
{
    vkCmdEndRenderPass(scene.cmd);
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

static void submit(Scene &scene)
{
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    OK(vkCreateFence(device, &info, nullptr, &fence));
    VkSubmitInfo work{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    work.commandBufferCount = 1;
    work.pCommandBuffers = &scene.cmd;
    // A stale readback cannot satisfy a check.
    std::memset(scene.readback.mapped, 0xa5, PIXEL_BYTES);
    OK(vkQueueSubmit(queue, 1, &work, fence));
    OK(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_C(10000000000)));
    vkDestroyFence(device, fence, nullptr);
    ++submissions;
}

static void check_image(Scene &scene, const char *label, int line)
{
    static unsigned char expected[PIXEL_BYTES];
    for (int i = 0; i < PIXELS; ++i) {
        expected[i * 4] = expected[i * 4 + 2] = expected[i * 4 + 3] = 255;
        expected[i * 4 + 1] = 0;
    }
    for (int tile = 0; tile < TILES; ++tile) {
        if (!tile_lit[tile]) continue;
        int x, y, w, h;
        tile_rect(tile, x, y, w, h);
        for (int row = y; row < y + h; ++row)
            for (int column = x; column < x + w; ++column) {
                unsigned char *p = expected + (row * WIDTH + column) * 4;
                p[0] = expected_tiles[tile].r;
                p[1] = expected_tiles[tile].g;
                p[2] = expected_tiles[tile].b;
                p[3] = 255;
            }
    }
    if (std::memcmp(scene.readback.mapped, expected, PIXEL_BYTES)) {
        int first = 0, wrong = 0;
        for (int i = PIXELS - 1; i >= 0; --i)
            if (std::memcmp(scene.readback.mapped + i * 4, expected + i * 4, 4)) {
                first = i;
                ++wrong;
            }
        std::printf("FAIL line %d (%s): %d pixels differ, first (%d,%d)\n", line, label,
            wrong, first % WIDTH, first / WIDTH);
        for (int tile = 0; tile < TILES; ++tile) {
            int x, y, w, h;
            tile_rect(tile, x, y, w, h);
            const int at = ((y + h / 2) * WIDTH + x + w / 2) * 4;
            std::printf("  rectangle %d: got %u %u %u %u, expected %u %u %u %u\n", tile,
                scene.readback.mapped[at], scene.readback.mapped[at + 1],
                scene.readback.mapped[at + 2], scene.readback.mapped[at + 3],
                expected[at], expected[at + 1], expected[at + 2], expected[at + 3]);
        }
        std::fflush(stdout);
        std::exit(1);
    }
    ++images_checked;
    std::printf("  image ok: %s\n", label);
}
#define IMAGE(label) check_image(scene, (label), __LINE__)

// A storage buffer of eight 256-byte ranges. A dispatch stores 60 at byte 12 of
// the range its descriptor names.
enum { RANGES = 8, TARGET_BYTES = 256 * RANGES };

static HostBuffer create_target()
{
    return create_buffer(TARGET_BYTES, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);
}

static void fill_target(HostBuffer &target)
{
    std::memset(target.mapped, 0x11, TARGET_BYTES);
}

static VkDescriptorBufferInfo range_of(const HostBuffer &target, uint32_t range)
{
    return {target.buffer, VkDeviceSize{256} * range, 256};
}

// Every word must be the fill pattern but word 3 of the ranges in `written`.
static void check_target(const HostBuffer &target, uint32_t written, const char *label, int line)
{
    for (uint32_t word = 0; word < TARGET_BYTES / 4; ++word) {
        uint32_t value;
        std::memcpy(&value, target.mapped + word * 4, 4);
        const bool stored = word % 64 == 3 && (written & (1u << (word / 64)));
        const uint32_t wanted = stored ? 60u : 0x11111111u;
        if (value != wanted) {
            std::printf("FAIL line %d (%s): word %u is 0x%08x, expected 0x%08x\n", line,
                label, word, value, wanted);
            std::fflush(stdout);
            std::exit(1);
        }
    }
    ++buffers_checked;
    std::printf("  buffer ok: %s (ranges 0x%02x hold 60)\n", label, written);
}
#define TARGET(target, written, label) check_target((target), (written), (label), __LINE__)

static void end_compute_commands(Scene &scene)
{
    VkMemoryBarrier memory{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    memory.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    memory.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(scene.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &memory, 0, nullptr, 0, nullptr);
    OK(vkEndCommandBuffer(scene.cmd));
}

static void push_buffer(VkCommandBuffer cmd, VkPipelineBindPoint point, VkPipelineLayout layout,
    uint32_t binding, VkDescriptorType type, VkDescriptorBufferInfo info)
{
    const VkWriteDescriptorSet write = buffer_write(VK_NULL_HANDLE, binding, type, &info);
    vkCmdPushDescriptorSetKHR(cmd, point, layout, 0, 1, &write);
    // The command has taken what it needs: the caller may reuse its memory.
    std::memset(&info, 0xee, sizeof(info));
}

static void push_color(Scene &scene, const Shaders &shaders, uint32_t binding, Color color)
{
    push_buffer(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shaders.layout, binding,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, slot(scene, color));
}

// ---------------------------------------------------------------------------
// VK_KHR_push_descriptor.

static void test_push_draw(Scene &scene)
{
    Shaders push = uniform_shaders(scene,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
    begin_commands(scene);
    begin_pass(scene);
    bind_graphics(scene, push);
    expect_clear();
    const struct { Color color; Rgb rgb; } sequence[] = {
        {RED, rgb_red}, {GREEN, rgb_green}, {BLUE, rgb_blue}, {YELLOW, rgb_yellow},
        {CYAN, rgb_cyan}, {WHITE, rgb_white}};
    for (int i = 0; i < 6; ++i) {
        push_color(scene, push, 0, sequence[i].color);
        draw_tile(scene, i);
        expect(i, sequence[i].rgb);
    }
    // Without a new push the pushed descriptor stays, over a pipeline rebind.
    bind_graphics(scene, push);
    draw_tile(scene, 6);
    expect(6, rgb_white);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE("seven draws, each reading the descriptor pushed before it");
    // The descriptor names memory: what the buffer holds at execution is drawn.
    std::memcpy(scene.colors.mapped + RED * SLOT_BYTES, color_table[BLACK], 16);
    submit(scene);
    expect(0, rgb_black);
    IMAGE("resubmitted after the first pushed buffer range changed");
    std::memcpy(scene.colors.mapped + RED * SLOT_BYTES, color_table[RED], 16);
    destroy_shaders(push);
    std::printf("PASS push-draw (vkCmdPushDescriptorSetKHR, graphics)\n");
}

static void test_push_merge(Scene &scene)
{
    Shaders push = two_uniform_shaders(scene,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
    begin_commands(scene);
    begin_pass(scene);
    bind_graphics(scene, push);
    expect_clear();
    push_color(scene, push, 0, GREEN);
    push_color(scene, push, 1, RED_A0);
    draw_tile(scene, 0);
    expect(0, rgb_yellow);
    push_color(scene, push, 1, BLUE_A0); // binding 0 keeps green
    draw_tile(scene, 1);
    expect(1, rgb_cyan);
    push_color(scene, push, 0, BLACK); // binding 1 keeps blue
    draw_tile(scene, 2);
    expect(2, rgb_blue);
    // One call that writes both bindings.
    const VkDescriptorBufferInfo infos[2] = {slot(scene, BLACK), slot(scene, RED_A0)};
    const VkWriteDescriptorSet writes[2] = {
        buffer_write(VK_NULL_HANDLE, 0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &infos[0]),
        buffer_write(VK_NULL_HANDLE, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &infos[1])};
    vkCmdPushDescriptorSetKHR(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, push.layout, 0, 2,
        writes);
    draw_tile(scene, 3);
    expect(3, rgb_red);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE("pushes of one binding keep the other");
    destroy_shaders(push);
    std::printf("PASS push-merge (vkCmdPushDescriptorSetKHR, incremental updates)\n");
}

// A push template payload: the two buffer descriptors of the two-stage layout,
// apart from each other and from the start.
struct TwoPayload {
    uint64_t head;
    VkDescriptorBufferInfo vertex;
    uint64_t middle[3];
    VkDescriptorBufferInfo fragment;
};

static VkDescriptorUpdateTemplate create_push_template(const Shaders &shaders,
    VkPipelineBindPoint point, const std::vector<VkDescriptorUpdateTemplateEntry> &entries)
{
    VkDescriptorUpdateTemplateCreateInfo info{
        VK_STRUCTURE_TYPE_DESCRIPTOR_UPDATE_TEMPLATE_CREATE_INFO};
    info.descriptorUpdateEntryCount = static_cast<uint32_t>(entries.size());
    info.pDescriptorUpdateEntries = entries.data();
    info.templateType = VK_DESCRIPTOR_UPDATE_TEMPLATE_TYPE_PUSH_DESCRIPTORS_KHR;
    info.pipelineBindPoint = point;
    info.pipelineLayout = shaders.layout;
    info.set = 0;
    VkDescriptorUpdateTemplate out = VK_NULL_HANDLE;
    OK(vkCreateDescriptorUpdateTemplateKHR(device, &info, nullptr, &out));
    return out;
}

static void test_push_template(Scene &scene)
{
    Shaders push = two_uniform_shaders(scene,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
    const VkDescriptorUpdateTemplate both = create_push_template(push,
        VK_PIPELINE_BIND_POINT_GRAPHICS, {
        {0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, offsetof(TwoPayload, vertex), 0},
        {1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, offsetof(TwoPayload, fragment), 0}});
    const VkDescriptorUpdateTemplate fragment_only = create_push_template(push,
        VK_PIPELINE_BIND_POINT_GRAPHICS, {
        {1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, offsetof(TwoPayload, fragment), 0}});
    const auto payload = [&](Color vertex, Color fragment) {
        TwoPayload out;
        std::memset(&out, 0xee, sizeof(out));
        out.vertex = slot(scene, vertex);
        out.fragment = slot(scene, fragment);
        return out;
    };
    begin_commands(scene);
    begin_pass(scene);
    bind_graphics(scene, push);
    expect_clear();
    const struct { Color vertex, fragment; Rgb rgb; } sequence[] = {
        {GREEN, RED_A0, rgb_yellow}, {GREEN, BLUE_A0, rgb_cyan},
        {BLACK, BLUE_A0, rgb_blue}, {BLACK, GREEN_A0, rgb_green}};
    for (int i = 0; i < 4; ++i) {
        TwoPayload data = payload(sequence[i].vertex, sequence[i].fragment);
        vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, both, push.layout, 0, &data);
        std::memset(&data, 0xee, sizeof(data));
        draw_tile(scene, i);
        expect(i, sequence[i].rgb);
    }
    // The second template writes binding 1 only and reads only its offset.
    TwoPayload data = payload(WHITE, RED_A0); // the white vertex entry is not read
    vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, fragment_only, push.layout, 0, &data);
    std::memset(&data, 0xee, sizeof(data));
    draw_tile(scene, 5);
    expect(5, rgb_red); // black from the third push stays in binding 0
    // A template push and an ordinary push share the set.
    push_color(scene, push, 0, GREEN); // binding 1 keeps the template's red
    draw_tile(scene, 6);
    expect(6, rgb_yellow);
    data = payload(WHITE, BLUE_A0);
    vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, fragment_only, push.layout, 0, &data);
    std::memset(&data, 0xee, sizeof(data));
    draw_tile(scene, 7); // binding 0 keeps the ordinary push's green
    expect(7, rgb_cyan);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE("template pushes read their offsets and keep unwritten bindings");
    // The template may be destroyed once recorded.
    vkDestroyDescriptorUpdateTemplateKHR(device, both, nullptr);
    vkDestroyDescriptorUpdateTemplateKHR(device, fragment_only, nullptr);
    submit(scene);
    IMAGE("resubmitted after the templates were destroyed");
    destroy_shaders(push);
    std::printf("PASS push-template (vkCmdPushDescriptorSetWithTemplateKHR, graphics)\n");
}

// Push and bound descriptors alternate in one command buffer.
static void test_push_switch(Scene &scene)
{
    Shaders push = uniform_shaders(scene,
        VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
    Shaders bound = uniform_shaders(scene, 0);
    Sets sets = allocate_sets(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, {bound.set_layout});
    const VkDescriptorBufferInfo info = slot(scene, GREEN);
    const VkWriteDescriptorSet write = buffer_write(sets.sets[0], 0,
        VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, &info);
    vkUpdateDescriptorSets(device, 1, &write, 0, nullptr);
    begin_commands(scene);
    begin_pass(scene);
    expect_clear();
    bind_graphics(scene, push);
    push_color(scene, push, 0, RED);
    draw_tile(scene, 0);
    expect(0, rgb_red);
    bind_graphics(scene, bound);
    vkCmdBindDescriptorSets(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound.layout, 0, 1,
        &sets.sets[0], 0, nullptr);
    draw_tile(scene, 1);
    expect(1, rgb_green);
    bind_graphics(scene, push);
    push_color(scene, push, 0, BLUE);
    draw_tile(scene, 2);
    expect(2, rgb_blue);
    bind_graphics(scene, bound);
    vkCmdBindDescriptorSets(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, bound.layout, 0, 1,
        &sets.sets[0], 0, nullptr);
    draw_tile(scene, 3);
    expect(3, rgb_green);
    end_pass_and_commands(scene);
    submit(scene);
    IMAGE("pushed and bound descriptors alternate");
    vkDestroyDescriptorPool(device, sets.pool, nullptr);
    destroy_shaders(bound);
    destroy_shaders(push);
    std::printf("PASS push-switch (vkCmdPushDescriptorSetKHR with vkCmdBindDescriptorSets)\n");
}

static void test_push_compute(Scene &scene)
{
    Shaders push = compute_shaders(VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT);
    HostBuffer target = create_target();
    fill_target(target);
    begin_commands(scene);
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, push.pipeline);
    for (uint32_t range : {1u, 3u, 6u}) {
        push_buffer(scene.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, push.layout, 0,
            VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, range_of(target, range));
        vkCmdDispatch(scene.cmd, 1, 1, 1);
    }
    end_compute_commands(scene);
    submit(scene);
    TARGET(target, (1u << 1) | (1u << 3) | (1u << 6), "three pushed storage ranges");
    const VkDescriptorUpdateTemplate update = create_push_template(push,
        VK_PIPELINE_BIND_POINT_COMPUTE,
        {{0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 16, 0}});
    struct { uint64_t head[2]; VkDescriptorBufferInfo info; } data{};
    fill_target(target);
    begin_commands(scene);
    vkCmdBindPipeline(scene.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, push.pipeline);
    for (uint32_t range : {2u, 7u}) {
        data.info = range_of(target, range);
        vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, update, push.layout, 0, &data);
        std::memset(&data, 0xee, sizeof(data));
        vkCmdDispatch(scene.cmd, 1, 1, 1);
    }
    end_compute_commands(scene);
    submit(scene);
    TARGET(target, (1u << 2) | (1u << 7), "two storage ranges pushed through a template");
    vkDestroyDescriptorUpdateTemplateKHR(device, update, nullptr);
    destroy_buffer(target);
    destroy_shaders(push);
    std::printf("PASS push-compute (vkCmdPushDescriptorSetKHR and "
        "vkCmdPushDescriptorSetWithTemplateKHR, compute)\n");
}

// A layout of two uniform buffers beside an immutable sampler. Partial pushes
// must keep what earlier compatible pushes wrote. This group binds no pipeline,
// so only the offline build can see the pushed descriptors; a loader run checks
// that the same calls record and submit.
static void test_push_immutable(Scene &scene)
{
    VkSampler samplers[2]{};
    check_use("maxSamplerAllocationCount", 2, properties.limits.maxSamplerAllocationCount);
    for (VkSampler &sampler : samplers) {
        VkSamplerCreateInfo info{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        info.maxLod = 0.25f;
        OK(vkCreateSampler(device, &info, nullptr, &sampler));
    }
    CHECK(samplers[0] != samplers[1]);
    const auto layout_with = [](const VkSampler *sampler) {
        return create_set_layout(VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT, {
            {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {2, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, sampler}});
    };
    // Two identically defined layouts, and one that names the other sampler.
    const VkDescriptorSetLayout sets[3] = {layout_with(&samplers[0]),
        layout_with(&samplers[0]), layout_with(&samplers[1])};
    VkPipelineLayout layouts[3];
    for (int i = 0; i < 3; ++i) layouts[i] = create_layout(sets[i]);
    Shaders mixed;
    mixed.layout = layouts[0];
    const VkDescriptorUpdateTemplate fragment_only = create_push_template(mixed,
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        {{1, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8, 0}});
    const VkDescriptorUpdateTemplate vertex_only = create_push_template(mixed,
        VK_PIPELINE_BIND_POINT_GRAPHICS,
        {{0, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 8, 0}});
    VkDescriptorBufferInfo at[6];
    for (int i = 0; i < 6; ++i) at[i] = slot(scene, static_cast<Color>(i));
    const auto push = [&](VkPipelineLayout layout, uint32_t binding, int value) {
        push_buffer(scene.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, binding,
            VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, at[value]);
    };
    const auto push_template = [&](VkDescriptorUpdateTemplate update, int value) {
        struct { uint64_t head; VkDescriptorBufferInfo info; } data{0, at[value]};
        vkCmdPushDescriptorSetWithTemplateKHR(scene.cmd, update, layouts[0], 0, &data);
    };
#define HOLDS(record, binding, value) \
    check_snapshot(scene.cmd, (record), (binding), (value), __LINE__)
    begin_commands(scene);
    push(layouts[0], 0, 0);
    HOLDS(0, 0, &at[0]);
    HOLDS(0, 1, nullptr);
    push(layouts[0], 1, 1); // record 1: ordinary partial push
    HOLDS(1, 0, &at[0]);
    HOLDS(1, 1, &at[1]);
    push(layouts[1], 0, 2); // record 2: through the identically defined layout
    HOLDS(2, 0, &at[2]);
    HOLDS(2, 1, &at[1]);
    push_template(fragment_only, 3); // record 3: template partial push
    HOLDS(3, 0, &at[2]);
    HOLDS(3, 1, &at[3]);
    push_template(vertex_only, 4); // record 4
    HOLDS(4, 0, &at[4]);
    HOLDS(4, 1, &at[3]);
    push(layouts[2], 1, 5); // record 5: another immutable sampler, not compatible
    HOLDS(5, 0, nullptr);
    HOLDS(5, 1, &at[5]);
#undef HOLDS
    OK(vkEndCommandBuffer(scene.cmd));
    submit(scene);
    vkDestroyDescriptorUpdateTemplateKHR(device, vertex_only, nullptr);
    vkDestroyDescriptorUpdateTemplateKHR(device, fragment_only, nullptr);
    if (!offline) {
        // These shaders sample nothing, so no draw here shows this set. A driver
        // without sampled images refuses the pipeline; one with them takes the
        // layout (test_vulkan_sampled_native shows the retention there).
        VkFormatProperties format{};
        vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, &format);
        const bool sampled =
            (format.linearTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
        const VkResult result = try_graphics(scene, layouts[0]);
        std::printf("  graphics pipeline with a sampler binding in set 0 (%s driver): "
            "VkResult %d\n", sampled ? "sampling" : "non-sampling", int(result));
        CHECK(result == (sampled ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
    }
    for (int i = 0; i < 3; ++i) {
        vkDestroyPipelineLayout(device, layouts[i], nullptr);
        vkDestroyDescriptorSetLayout(device, sets[i], nullptr);
    }
    for (VkSampler sampler : samplers) vkDestroySampler(device, sampler, nullptr);
    std::printf(offline
        ? "PASS push-immutable (partial pushes beside an immutable sampler: snapshots checked)\n"
        : "PASS push-immutable (partial pushes beside an immutable sampler: recorded and "
            "submitted; descriptors not observable here)\n");
}

// ---------------------------------------------------------------------------
// Instance, device and reporting.

static VkInstance make_instance()
{
    const char *extensions[2] = {VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME};
    uint32_t enabled = 1;
    VkApplicationInfo application{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    application.apiVersion = VK_API_VERSION_1_0;
    VkInstanceCreateInfo create{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    create.pApplicationInfo = &application;
#ifndef OSVGPU_DESCRIPTOR_FIXTURE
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
#endif
    create.enabledExtensionCount = enabled;
    create.ppEnabledExtensionNames = extensions;
    const auto function = reinterpret_cast<PFN_vkCreateInstance>(
        gipa(VK_NULL_HANDLE, "vkCreateInstance"));
    CHECK(function);
    VkInstance out = VK_NULL_HANDLE;
    OK(function(&create, nullptr, &out));
#ifdef OSVGPU_DESCRIPTOR_FIXTURE
    static const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(out, &backend);
#endif
    return out;
}

static bool device_lists(const char *name)
{
    uint32_t count = 0;
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr));
    std::vector<VkExtensionProperties> list(count);
    OK(vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, list.data()));
    for (const auto &item : list)
        if (!std::strcmp(item.extensionName, name)) return true;
    return false;
}

static VkResult try_device(const std::vector<const char *> &extensions, VkDevice *out)
{
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.queueCreateInfoCount = 1;
    info.pQueueCreateInfos = &queue_info;
    info.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
    info.ppEnabledExtensionNames = extensions.data();
    return vkCreateDevice(physical, &info, nullptr, out);
}

// What the device offers and refuses around VK_KHR_push_descriptor.
static void test_push_gating()
{
    CHECK(device_lists(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME));
    VkPhysicalDevicePushDescriptorPropertiesKHR push_limits{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 chain{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        &push_limits};
    vkGetPhysicalDeviceProperties2KHR(physical, &chain);
    std::printf("  maxPushDescriptors=%u\n", push_limits.maxPushDescriptors);
    CHECK(push_limits.maxPushDescriptors == 32);
    VkDevice plain = VK_NULL_HANDLE;
    OK(try_device({}, &plain));
    const auto destroy = reinterpret_cast<PFN_vkDestroyDevice>(
        vkGetDeviceProcAddr(plain, "vkDestroyDevice"));
    // The recorder fixture build resolves the push names on every device.
    // Creating a push set layout on this device would be invalid usage;
    // test_vulkan_recording_fixture checks that the ICD refuses it.
    if (!offline) {
        CHECK(!vkGetDeviceProcAddr(plain, "vkCmdPushDescriptorSetKHR"));
        CHECK(!vkGetDeviceProcAddr(plain, "vkCmdPushDescriptorSetWithTemplateKHR"));
    }
    destroy(plain, nullptr);
#ifdef OSVGPU_WDDM_FIXTURE
    // More descriptors than maxPushDescriptors are refused. Invalid usage, so
    // only the fixture build, which calls the ICD directly, makes the call.
    const VkDescriptorSetLayoutBinding wide{0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 33,
        VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    info.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT;
    info.bindingCount = 1;
    info.pBindings = &wide;
    VkDescriptorSetLayout layout = VK_NULL_HANDLE;
    CHECK(vkCreateDescriptorSetLayout(device, &info, nullptr, &layout) != VK_SUCCESS &&
        !layout);
#endif
    std::printf("PASS push-gating\n");
}

// What the groups use, as the driver reports it.
static void check_reported_limits()
{
    const VkPhysicalDeviceLimits &l = properties.limits;
    VkPhysicalDevicePushDescriptorPropertiesKHR push{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PUSH_DESCRIPTOR_PROPERTIES_KHR};
    VkPhysicalDeviceProperties2 chain{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, &push};
    vkGetPhysicalDeviceProperties2KHR(physical, &chain);
    // Each set layout checks its own count against this.
    max_push_descriptors = push.maxPushDescriptors;
    CHECK(l.maxBoundDescriptorSets >= 1);
    if (graphics_queue) {
        CHECK(l.maxPerStageDescriptorUniformBuffers >= 1 &&
            l.maxDescriptorSetUniformBuffers >= 2 && l.maxPerStageResources >= 2);
        CHECK(l.maxUniformBufferRange >= 16 && l.minUniformBufferOffsetAlignment &&
            SLOT_BYTES % l.minUniformBufferOffsetAlignment == 0);
        CHECK(l.maxVertexInputAttributes >= 1 && l.maxVertexInputBindings >= 1 &&
            l.maxVertexInputBindingStride >= 16);
        CHECK(l.maxVertexOutputComponents >= 8 && l.maxFragmentInputComponents >= 4);
        CHECK(l.maxFragmentOutputAttachments >= 1 && l.maxColorAttachments >= 1);
        CHECK(l.maxViewports >= 1 && l.maxViewportDimensions[0] >= WIDTH &&
            l.maxViewportDimensions[1] >= HEIGHT);
        CHECK(l.maxFramebufferWidth >= WIDTH && l.maxFramebufferHeight >= HEIGHT &&
            l.maxFramebufferLayers >= 1 &&
            (l.framebufferColorSampleCounts & VK_SAMPLE_COUNT_1_BIT));
        // The viewport is (0, 0, WIDTH, HEIGHT).
        CHECK(l.viewportBoundsRange[0] <= 0.0f &&
            l.viewportBoundsRange[1] >= static_cast<float>(WIDTH > HEIGHT ? WIDTH : HEIGHT));
        const auto format_properties = reinterpret_cast<PFN_vkGetPhysicalDeviceFormatProperties>(
            gipa(instance, "vkGetPhysicalDeviceFormatProperties"));
        const auto image_properties =
            reinterpret_cast<PFN_vkGetPhysicalDeviceImageFormatProperties>(
                gipa(instance, "vkGetPhysicalDeviceImageFormatProperties"));
        CHECK(format_properties && image_properties);
        VkFormatProperties vertex{}, color{};
        format_properties(physical, VK_FORMAT_R32G32B32A32_SFLOAT, &vertex);
        format_properties(physical, color_format, &color);
        CHECK((vertex.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) &&
            (color.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT));
        VkImageFormatProperties image{};
        OK(image_properties(physical, color_format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0, &image));
        // The target has one mip level and one array layer.
        CHECK(image.maxExtent.width >= WIDTH && image.maxExtent.height >= HEIGHT &&
            image.maxMipLevels >= 1 && image.maxArrayLayers >= 1 &&
            (image.sampleCounts & VK_SAMPLE_COUNT_1_BIT));
    }
    if (compute_queue) {
        CHECK(l.maxPerStageDescriptorStorageBuffers >= 1 &&
            l.maxDescriptorSetStorageBuffers >= 1);
        CHECK(l.maxStorageBufferRange >= 256 && l.minStorageBufferOffsetAlignment &&
            256 % l.minStorageBufferOffsetAlignment == 0);
        CHECK(l.maxComputeWorkGroupCount[0] >= 1 && l.maxComputeWorkGroupCount[1] >= 1 &&
            l.maxComputeWorkGroupCount[2] >= 1);
        // The LocalSize of compute.spv, which push-compute runs.
        const std::vector<uint32_t> words = read_words("compute.spv");
        unsigned local_sizes = 0;
        for (size_t at = 5; at < words.size();) {
            const uint32_t count = words[at] >> 16;
            CHECK(count && at + count <= words.size());
            if ((words[at] & 0xffff) == 16 && count == 6 && words[at + 2] == 17) {
                const uint32_t *size = &words[at + 3];
                for (int axis = 0; axis < 3; ++axis)
                    check_use("maxComputeWorkGroupSize[" + std::to_string(axis) + "]",
                        size[axis], l.maxComputeWorkGroupSize[axis]);
                check_use("maxComputeWorkGroupInvocations", size[0] * size[1] * size[2],
                    l.maxComputeWorkGroupInvocations);
                ++local_sizes;
            }
            at += count;
        }
        CHECK(local_sizes == 1);
    }
}

template <typename Function>
static void load(Function &out, const char *name)
{
    out = reinterpret_cast<Function>(vkGetDeviceProcAddr(device, name));
    if (!out) {
        std::printf("FAIL: vkGetDeviceProcAddr(%s) returned NULL\n", name);
        std::exit(1);
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    bool require_graphics = false, require_compute = false;
    const char *only = nullptr;
    std::vector<const char *> paths;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--require-graphics")) require_graphics = true;
        else if (!std::strcmp(argv[i], "--require-compute")) require_compute = true;
        else if (!std::strncmp(argv[i], "--only=", 7)) only = argv[i] + 7;
        else paths.push_back(argv[i]);
    }
#ifdef OSVGPU_DESCRIPTOR_FIXTURE
    CHECK(paths.empty());
    gipa = vk_icdGetInstanceProcAddr;
    std::printf("backend: fake WDDM, graphics and compute\n");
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
    instance = make_instance();
#define LOAD(name) name = reinterpret_cast<PFN_##name>(gipa(instance, #name)); CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    vkGetPhysicalDeviceProperties(physical, &properties);
    CHECK(properties.vendorID == 0x10de && properties.deviceID == 0x26b1);
    std::printf("device: %s (api %u.%u)\n", properties.deviceName,
        VK_API_VERSION_MAJOR(properties.apiVersion),
        VK_API_VERSION_MINOR(properties.apiVersion));
    uint32_t families = 1;
    VkQueueFamilyProperties family{};
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, &family);
    CHECK(families == 1);
    graphics_queue = (family.queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
    compute_queue = (family.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0;
    std::printf("queue flags 0x%x\n", family.queueFlags);
    if (!graphics_queue && !compute_queue) {
        CHECK(!device_lists(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME));
        VkDevice created = VK_NULL_HANDLE;
        CHECK(try_device({VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME}, &created) ==
            VK_ERROR_EXTENSION_NOT_PRESENT);
        vkDestroyInstance(instance, nullptr);
        std::printf("SKIP: no shader queue; VK_KHR_push_descriptor is not offered and is "
            "refused\n");
        return require_graphics || require_compute ? 3 : 0;
    }
    CHECK(!require_graphics || graphics_queue);
    CHECK(!require_compute || compute_queue);

    OK(try_device({VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
        VK_KHR_DESCRIPTOR_UPDATE_TEMPLATE_EXTENSION_NAME}, &device));
#define LOAD(name) load(name, #name);
    DEVICE_FUNCTIONS(LOAD)
    if (compute_queue) { COMPUTE_FUNCTIONS(LOAD) }
    LOAD(vkCmdPushDescriptorSetKHR)
    LOAD(vkCmdPushDescriptorSetWithTemplateKHR)
    LOAD(vkCreateDescriptorUpdateTemplateKHR)
    LOAD(vkDestroyDescriptorUpdateTemplateKHR)
#undef LOAD
    vkGetDeviceQueue(device, 0, 0, &queue);
    CHECK(queue);
    fragment_color_at(0);

    check_reported_limits();

    const auto wants = [only](const char *name) { return !only || !std::strcmp(only, name); };
    unsigned groups = 0, skipped = 0;
    Scene scene;
    create_scene(scene);
    if (wants("push-gating")) { test_push_gating(); ++groups; }
    const struct { const char *name; void (*run)(Scene &); bool compute; } table[] = {
        {"push-draw", test_push_draw, false},
        {"push-merge", test_push_merge, false},
        {"push-template", test_push_template, false},
        {"push-switch", test_push_switch, false},
        {"push-immutable", test_push_immutable, false},
        {"push-compute", test_push_compute, true},
    };
    for (const auto &group : table) {
        if (!wants(group.name)) continue;
        if (group.compute ? !compute_queue : !graphics_queue) {
            std::printf("SKIP %s: no %s queue\n", group.name,
                group.compute ? "compute" : "graphics");
            ++skipped;
            continue;
        }
        if (!offline && !std::strcmp(group.name, "push-immutable") &&
            (!properties.limits.maxPerStageDescriptorSamplers ||
                !properties.limits.maxDescriptorSetSamplers)) {
            std::printf("SKIP push-immutable: the driver reports no samplers, so a set "
                "layout with one would exceed its limits (offline build covers it)\n");
            ++skipped;
            continue;
        }
        group.run(scene);
        ++groups;
    }
    CHECK(groups);
    OK(vkDeviceWaitIdle(device));
    destroy_scene(scene);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("RESULT PASS: %u groups, %u skipped, %u submissions, %u images of %ux%u and "
        "%u buffers compared\n", groups, skipped, submissions, images_checked,
        unsigned(WIDTH), unsigned(HEIGHT), buffers_checked);
    return 0;
}
