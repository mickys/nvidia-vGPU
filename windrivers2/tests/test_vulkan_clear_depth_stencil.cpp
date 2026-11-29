// SPDX-License-Identifier: MIT
// Offline replay of vkCmdClearDepthStencilImage on D16_UNORM images. The ICD is
// linked with a fake WDDM backend. For every depth clear packet the fake runs
// the tree's miniport encoder (osvgpu_encode_c997_spirv_submission, src/draw.c)
// on the packet and the allocations the ICD referenced, then carries out the
// C997 clear that the resulting push buffer describes.
//
// Limits of the model: the fake stores depth texels pitch-linearly in the
// allocation's system backing and rounds the float clear value to the nearest
// UNORM16. The real GPU stores depth block-linearly and converts the value
// itself. Readback here therefore shows which texels the encoded clear covers
// and with which value, not the native storage layout. Readback is through the
// mapped memory in the clear tests and through COPY0 packets in the readback tests.
//
//   test_vulkan_clear_depth_stencil_fixture.exe [--profile=depth|no-depth|transfer|upload|readback]
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#define VK_NO_PROTOTYPES
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
// The encoder is C. These headers come first so it gets C linkage.
extern "C" {
#include <osvgpu/draw.h>
#include <osvgpu/spirv_graphics.h>
}
#include "../src/um/osvgpu_vulkan_wddm.hpp"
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
#include <limits>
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

extern "C" PFN_vkVoidFunction VKAPI_CALL vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(VkInstance,
    const osvgpu_vulkan_discovery_backend *);

namespace fixture {
static const LUID luid{0x1234, 0};
static std::string profile = "depth";
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[16];
struct Allocation {
    unsigned char *backing;
    osvgpu_umd_resource_desc desc;
    uint64_t gpu_va;
};
static std::map<D3DKMT_HANDLE, Allocation> allocations;
static D3DKMT_HANDLE next_allocation = 100;
// What the fake GPU did, in order.
struct Event {
    char kind; // 'D' depth clear, 'C' buffer copy, 'U' D16 upload
    uint64_t gpu_va;
    uint32_t bits; // the packet's float clear value
    int32_t bounds[4];
    uint32_t operation;
};
static std::vector<Event> events;
static unsigned long rejected;
static bool fail_depth_clear;
static bool msaa4;
static char fail_transfer_signal;
static std::function<void()> on_readback_signal;

static bool supports_upload() { return profile == "upload" || profile == "readback"; }
static bool supports_readback() { return profile == "readback"; }
static bool supports_depth() { return profile == "depth" || supports_upload(); }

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
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK;
        if (supports_depth())
            info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW |
                OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT;
        if (supports_upload())
            info->reserved |= OSVGPU_UMD_FEATURE2_D16_UPLOAD;
        if (supports_readback())
            info->reserved |= OSVGPU_UMD_FEATURE2_D16_READBACK;
        if (msaa4)
            info->features3 |= OSVGPU_UMD_FEATURE3_D16_MSAA4;
    }
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{ args->hDevice = 22; return STATUS_SUCCESS; }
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
        const_cast<void *>(info.pSystemMem)), *desc, desc->gpu_virtual_address};
    return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{ allocations.erase(args->phAllocationList[0]); return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

// Carries out the C997 depth clear in an encoded push buffer. Only incrementing
// methods appear in it. Returns false if the clear is not a D16 depth clear of
// the surface the packet names.
static bool run_depth_push(const std::vector<uint32_t> &push, const Allocation &target,
    int32_t bounds[4])
{
    std::map<uint32_t, std::vector<uint32_t>> state;
    unsigned triggers = 0;
    for (size_t at = 0; at < push.size();) {
        const uint32_t header = push[at++];
        if ((header >> 29) != 1) return false;
        const uint32_t count = (header >> 16) & 0x1fff, method = (header & 0xfff) << 2;
        if (at + count > push.size()) return false;
        state[method].assign(push.begin() + at, push.begin() + at + count);
        at += count;
        if (method != 0x19d0) continue;
        ++triggers;
        const auto &surface = state[0x0fe0]; // address, format, block, pitch words
        const auto &extent = state[0x1228];  // width in samples, height, layers
        const auto &rect = state[0x0d6c];    // x and y ranges
        const auto &value = state[0x0d90];
        if (state[0x19d0] != std::vector<uint32_t>{OSVGPU_CLEAR_DEPTH_ASPECT} ||
            surface.size() != 5 || extent.size() != 3 || rect.size() != 2 ||
            value.size() != 1 || state.count(0x0da0) ||
            ((uint64_t{surface[0]} << 32) | surface[1]) != target.gpu_va ||
            surface[2] != 0x13 || extent[0] * 2 != target.desc.pitch ||
            extent[1] != target.desc.height || extent[2] != 1) return false;
        bounds[0] = rect[0] & 0xffff; bounds[2] = rect[0] >> 16;
        bounds[1] = rect[1] & 0xffff; bounds[3] = rect[1] >> 16;
        if (bounds[0] >= bounds[2] || bounds[1] >= bounds[3] ||
            bounds[2] > static_cast<int32_t>(target.desc.width) ||
            bounds[3] > static_cast<int32_t>(target.desc.height)) return false;
        float depth;
        std::memcpy(&depth, value.data(), 4);
        const uint16_t texel = static_cast<uint16_t>(std::lround(double(depth) * 65535.0));
        for (int32_t y = bounds[1]; y < bounds[3]; ++y)
            for (int32_t x = bounds[0]; x < bounds[2]; ++x)
                std::memcpy(target.backing + size_t(y) * target.desc.pitch + size_t(x) * 2,
                    &texel, 2);
    }
    return triggers == 1;
}

static bool depth_clear(const D3DKMT_RENDER &args, uint32_t operation)
{
    if (args.CommandLength != sizeof(osvgpu_wddm_spirv_depth_clear_rect) ||
        args.AllocationCount != 1) return false;
    const auto found = allocations.find(allocation_list[0].hAllocation);
    if (found == allocations.end()) return false;
    const Allocation &a = found->second;
    const osvgpu_draw_allocation view{a.gpu_va, a.desc.allocation_bytes, a.desc.flags,
        a.desc.width, a.desc.height, a.desc.pitch, a.desc.format};
    std::vector<uint32_t> push(1024);
    size_t words = 0;
    if (osvgpu_encode_c997_spirv_submission(command_buffer, args.CommandLength, &view, 1,
            allocation_list[0].WriteOperation ? 1 : 0, push.data(), push.size(), &words) !=
        OSVGPU_OK) return false;
    push.resize(words);
    osvgpu_wddm_spirv_depth_clear_rect packet;
    std::memcpy(&packet, command_buffer, sizeof(packet));
    Event event{'D', a.gpu_va, packet.clear.value, {}, operation};
    if (!run_depth_push(push, a, event.bounds) ||
        std::memcmp(event.bounds, packet.bounds, sizeof(packet.bounds))) return false;
    events.push_back(event);
    return true;
}

static bool upload_d16(const D3DKMT_RENDER &args)
{
    osvgpu_wddm_d16_upload packet{};
    if (args.CommandLength != sizeof(packet) || args.AllocationCount != 2 ||
        allocation_list[0].WriteOperation || !allocation_list[1].WriteOperation)
        return false;
    std::memcpy(&packet, command_buffer, sizeof(packet));
    if (packet.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet.version != OSVGPU_WDDM_COMMAND_VERSION || packet.size != sizeof(packet))
        return false;
    const auto &src = allocations.at(allocation_list[0].hAllocation);
    const auto &dst = allocations.at(allocation_list[1].hAllocation);
    if (src.desc.flags != OSVGPU_UMD_RESOURCE_BUFFER ||
        dst.desc.flags != OSVGPU_UMD_RESOURCE_DEPTH ||
        dst.desc.format != OSVGPU_DXGI_FORMAT_D16_UNORM)
        return false;
    const osvgpu_twod_buffer source{src.gpu_va, src.desc.allocation_bytes};
    const osvgpu_twod_buffer destination{dst.gpu_va, dst.desc.allocation_bytes};
    const osvgpu_ce_d16_upload_region region{packet.buffer_offset_bytes,
        packet.buffer_row_pitch_bytes, packet.image_x, packet.image_y, packet.width, packet.height};
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS]{}, entry[2]{};
    if (osvgpu_encode_ce_d16_batch(&source, src.desc.width, &destination,
            dst.desc.width, dst.desc.height, &region, 0x20000, 0x21000, 1, push, entry) != OSVGPU_OK)
        return false;
    // Model the resulting rectangle with linear rows. Native block placement
    // and cache visibility are outside the fixture.
    for (uint32_t y = 0; y < push[21]; ++y)
        std::memcpy(dst.backing + size_t(push[10] + y) * dst.desc.pitch + push[9] * 2,
            src.backing + (push[15] - uint32_t(src.gpu_va)) + size_t(y) * push[18], push[20] * 2);
    events.push_back({'U', dst.gpu_va, 0, {}, packet.operation});
    return true;
}

static bool readback_d16(const D3DKMT_RENDER &args)
{
    osvgpu_wddm_d16_readback packet{};
    if (args.CommandLength != sizeof(packet) || args.AllocationCount != 2 ||
        allocation_list[0].WriteOperation || !allocation_list[1].WriteOperation)
        return false;
    std::memcpy(&packet, command_buffer, sizeof(packet));
    if (packet.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
        packet.version != OSVGPU_WDDM_COMMAND_VERSION || packet.size != sizeof(packet))
        return false;
    const auto &src = allocations.at(allocation_list[0].hAllocation);
    const auto &dst = allocations.at(allocation_list[1].hAllocation);
    if (src.desc.flags != OSVGPU_UMD_RESOURCE_DEPTH ||
        src.desc.format != OSVGPU_DXGI_FORMAT_D16_UNORM ||
        dst.desc.flags != OSVGPU_UMD_RESOURCE_BUFFER)
        return false;
    const osvgpu_twod_buffer source{src.gpu_va, src.desc.allocation_bytes};
    const osvgpu_twod_buffer destination{dst.gpu_va, dst.desc.allocation_bytes};
    const osvgpu_ce_d16_upload_region region{packet.buffer_offset_bytes,
        packet.buffer_row_pitch_bytes, packet.image_x, packet.image_y, packet.width, packet.height};
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS]{}, entry[2]{};
    if (osvgpu_encode_ce_d16_readback_batch(&source, &destination, dst.desc.width,
            src.desc.width, src.desc.height, &region, 0x20000, 0x21000, 1, push, entry) != OSVGPU_OK)
        return false;
    for (uint32_t y = 0; y < push[21]; ++y)
        std::memcpy(dst.backing + (push[17] - uint32_t(dst.gpu_va)) + size_t(y) * push[19],
            src.backing + size_t(push[10] + y) * src.desc.pitch + push[9] * 2, push[20] * 2);
    events.push_back({'R', src.gpu_va, 0, {}, packet.operation});
    return true;
}

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    uint32_t header[4];
    std::memcpy(header, command_buffer, sizeof(header));
    if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT) {
        if (fail_depth_clear) return STATUS_DEVICE_REMOVED;
        if (!supports_depth() || !depth_clear(*args, header[3])) {
            ++rejected;
            return STATUS_INVALID_PARAMETER;
        }
    } else if (header[3] == OSVGPU_WDDM_COMMAND_UPLOAD_D16) {
        if (!supports_upload() || !upload_d16(*args)) {
            ++rejected;
            return STATUS_INVALID_PARAMETER;
        }
    } else if (header[3] == OSVGPU_WDDM_COMMAND_READBACK_D16) {
        if (!supports_readback() || !readback_d16(*args)) {
            ++rejected;
            return STATUS_INVALID_PARAMETER;
        }
    } else if (header[3] == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK) {
        // The color clear that every test render pass begins with. Only the
        // depth attachment is under test, so its pixels are not modeled.
        osvgpu_wddm_spirv_indexed_pass work;
        std::memcpy(&work, command_buffer, sizeof(work));
        if (args->CommandLength != sizeof(work) || args->AllocationCount != 1 ||
            work.pass.draw.state.vertex_count) {
            ++rejected;
            return STATUS_INVALID_PARAMETER;
        }
    } else if (header[3] == OSVGPU_WDDM_COMMAND_COPY_BUFFER) {
        osvgpu_wddm_buffer_copy copy;
        std::memcpy(&copy, command_buffer, sizeof(copy));
        const Allocation &from = allocations.at(allocation_list[0].hAllocation);
        const Allocation &to = allocations.at(allocation_list[1].hAllocation);
        if (uint64_t{copy.source_offset} + copy.bytes > from.desc.allocation_bytes ||
            uint64_t{copy.destination_offset} + copy.bytes > to.desc.allocation_bytes)
            return STATUS_INVALID_PARAMETER;
        std::memmove(to.backing + copy.destination_offset, from.backing + copy.source_offset,
            copy.bytes);
        events.push_back({'C', to.gpu_va, 0, {}, header[3]});
    } else {
        ++rejected;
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
    if (!events.empty() && events.back().kind == 'R' && on_readback_signal)
        on_readback_signal();
    if (fail_transfer_signal && !events.empty() && events.back().kind == fail_transfer_signal)
        return STATUS_DEVICE_REMOVED;
    return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *) { return STATUS_NOT_SUPPORTED; }
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_NOT_SUPPORTED; }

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

#define INSTANCE_FUNCTIONS(X) \
    X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
    X(vkGetPhysicalDeviceFormatProperties) X(vkGetPhysicalDeviceImageFormatProperties) \
    X(vkGetPhysicalDeviceMemoryProperties) X(vkCreateDevice) X(vkGetDeviceProcAddr)

extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(
    VkCommandBuffer, const VkCopyImageToBufferInfo2 *);
extern "C" VKAPI_ATTR void VKAPI_CALL osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(
    VkCommandBuffer, const VkCopyImageToBufferInfo2KHR *);

#define DEVICE_FUNCTIONS(X) \
    X(vkDestroyDevice) X(vkGetDeviceQueue) \
    X(vkAllocateMemory) X(vkFreeMemory) X(vkMapMemory) \
    X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory) X(vkCreateImage) X(vkDestroyImage) \
    X(vkGetImageMemoryRequirements) X(vkBindImageMemory) \
    X(vkCreateImageView) X(vkDestroyImageView) \
    X(vkCreateRenderPass) X(vkDestroyRenderPass) \
    X(vkCreateFramebuffer) X(vkDestroyFramebuffer) \
    X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) \
    X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkResetCommandBuffer) \
    X(vkCreateFence) X(vkDestroyFence) X(vkGetFenceStatus) \
    X(vkQueueSubmit) X(vkCmdPipelineBarrier) X(vkCmdCopyBuffer) \
    X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) \
    X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdClearAttachments) \
    X(vkCmdExecuteCommands) X(vkCmdBeginConditionalRenderingEXT) \
    X(vkCmdEndConditionalRenderingEXT)

#define DECLARE(name) static PFN_##name name = nullptr;
INSTANCE_FUNCTIONS(DECLARE)
DEVICE_FUNCTIONS(DECLARE)
DECLARE(vkCmdClearDepthStencilImage)
#undef DECLARE

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool pool;
static unsigned long submissions, texels_compared, rejections;

static const VkImageUsageFlags ATTACHMENT = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
static const VkImageUsageFlags TRANSFER_DST = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
static const VkImageSubresourceRange WHOLE{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
static const VkImageLayout GENERAL = VK_IMAGE_LAYOUT_GENERAL;
static const VkImageLayout SRC = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
static const VkImageLayout DST = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
static const VkImageLayout UNDEFINED = VK_IMAGE_LAYOUT_UNDEFINED;
static const VkImageLayout ATTACHED = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
static const VkImageLayout READ_ONLY = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;

static VkDeviceMemory allocate_memory(VkDeviceSize size, uint32_t type_bits)
{
    VkPhysicalDeviceMemoryProperties properties{};
    vkGetPhysicalDeviceMemoryProperties(physical, &properties);
    const VkMemoryPropertyFlags wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
        VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
        if (!(type_bits & (1u << i)) ||
            (properties.memoryTypes[i].propertyFlags & wanted) != wanted) continue;
        VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        info.allocationSize = size;
        info.memoryTypeIndex = i;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        OK(vkAllocateMemory(device, &info, nullptr, &memory));
        return memory;
    }
    CHECK(!"no host-visible coherent memory type");
    return VK_NULL_HANDLE;
}

static VkImageCreateInfo depth_info(uint32_t width, uint32_t height, VkImageUsageFlags usage)
{
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D;
    info.format = VK_FORMAT_D16_UNORM;
    info.extent = {width, height, 1};
    info.mipLevels = info.arrayLayers = 1;
    info.samples = VK_SAMPLE_COUNT_1_BIT;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = usage;
    return info;
}

// A D16 image bound at a page offset into memory that holds one guard page
// before and after it. All bytes start as 0xa5.
static const VkDeviceSize GUARD = 4096;
static const unsigned char FILL = 0xa5;
struct Depth {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    unsigned char *mapped = nullptr;
    VkDeviceSize size = 0, total = 0;
    uint32_t width = 0, height = 0, pitch = 0;
};

static Depth create_depth(uint32_t width = 64, uint32_t height = 48,
    VkImageUsageFlags usage = ATTACHMENT | TRANSFER_DST)
{
    Depth d;
    d.width = width;
    d.height = height;
    d.pitch = (width * 2 + 63) & ~63u;
    const auto info = depth_info(width, height, usage);
    OK(vkCreateImage(device, &info, nullptr, &d.image));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, d.image, &requirements);
    d.size = requirements.size;
    CHECK(d.size >= VkDeviceSize{d.pitch} * ((height + 7) & ~7u));
    d.total = d.size + 2 * GUARD;
    d.memory = allocate_memory(d.total, requirements.memoryTypeBits);
    void *mapped = nullptr;
    OK(vkMapMemory(device, d.memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    d.mapped = static_cast<unsigned char *>(mapped);
    std::memset(d.mapped, FILL, d.total);
    OK(vkBindImageMemory(device, d.image, d.memory, GUARD));
    return d;
}

static void destroy(Depth &d)
{
    vkDestroyImage(device, d.image, nullptr);
    vkFreeMemory(device, d.memory, nullptr);
    d = {};
}

static uint16_t unorm16(float depth)
{ return static_cast<uint16_t>(std::lround(double(depth) * 65535.0)); }
static uint32_t float_bits(float value)
{ uint32_t bits; std::memcpy(&bits, &value, 4); return bits; }

// Compares every byte of the image's memory: each texel against "expected",
// and the pitch padding, the slack after the image and both guards against the
// initial fill.
static void check_texels(const Depth &d, const std::function<uint16_t(uint32_t, uint32_t)> &expected)
{
    std::vector<unsigned char> image(d.total, FILL);
    for (uint32_t y = 0; y < d.height; ++y)
        for (uint32_t x = 0; x < d.width; ++x) {
            const uint16_t texel = expected(x, y);
            std::memcpy(image.data() + GUARD + size_t(y) * d.pitch + size_t(x) * 2, &texel, 2);
        }
    CHECK(!std::memcmp(image.data(), d.mapped, d.total));
    texels_compared += d.width * d.height;
}
static void check_uniform(const Depth &d, uint16_t value)
{ check_texels(d, [value](uint32_t, uint32_t) { return value; }); }
static void check_untouched(const Depth &d)
{
    for (VkDeviceSize i = 0; i < d.total; ++i) CHECK(d.mapped[i] == FILL);
}

static VkCommandBuffer allocate_command(VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
{
    VkCommandBufferAllocateInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    info.commandPool = pool;
    info.level = level;
    info.commandBufferCount = 1;
    VkCommandBuffer command = VK_NULL_HANDLE;
    OK(vkAllocateCommandBuffers(device, &info, &command));
    return command;
}

static void begin(VkCommandBuffer command)
{
    VkCommandBufferBeginInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VkCommandBufferInheritanceInfo inheritance{VK_STRUCTURE_TYPE_COMMAND_BUFFER_INHERITANCE_INFO};
    info.pInheritanceInfo = &inheritance;
    // One test runs a secondary twice in one primary.
    info.flags = VK_COMMAND_BUFFER_USAGE_SIMULTANEOUS_USE_BIT;
    OK(vkBeginCommandBuffer(command, &info));
}

static VkCommandBuffer record(const std::function<void(VkCommandBuffer)> &body,
    VkCommandBufferLevel level = VK_COMMAND_BUFFER_LEVEL_PRIMARY)
{
    VkCommandBuffer command = allocate_command(level);
    begin(command);
    body(command);
    OK(vkEndCommandBuffer(command));
    return command;
}

static VkResult submit(std::initializer_list<VkCommandBuffer> commands, VkFence fence = VK_NULL_HANDLE)
{
    VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    info.commandBufferCount = static_cast<uint32_t>(commands.size());
    info.pCommandBuffers = commands.begin();
    ++submissions;
    return vkQueueSubmit(queue, 1, &info, fence);
}

static void barrier(VkCommandBuffer command, const Depth &d, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = from == DST ? VK_ACCESS_TRANSFER_WRITE_BIT :
        from == SRC ? VK_ACCESS_TRANSFER_READ_BIT : 0;
    b.dstAccessMask = to == DST ? VK_ACCESS_TRANSFER_WRITE_BIT :
        to == SRC ? VK_ACCESS_TRANSFER_READ_BIT : 0;
    b.oldLayout = from;
    b.newLayout = to;
    b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = d.image;
    b.subresourceRange = WHOLE;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

static void clear(VkCommandBuffer command, const Depth &d, float depth, VkImageLayout layout = DST,
    uint32_t stencil = 0)
{
    const VkClearDepthStencilValue value{depth, stencil};
    vkCmdClearDepthStencilImage(command, d.image, layout, &value, 1, &WHOLE);
}

// One packet for the whole image of "d" with exactly these value bits.
static void check_event(const fixture::Event &event, const Depth &d, float depth)
{
    CHECK(event.kind == 'D' && event.operation == OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT);
    CHECK(event.bits == float_bits(depth == 0.0f ? 0.0f : depth));
    CHECK(event.bounds[0] == 0 && event.bounds[1] == 0 &&
        event.bounds[2] == static_cast<int32_t>(d.width) &&
        event.bounds[3] == static_cast<int32_t>(d.height));
}

// ---------------------------------------------------------------------------
static void test_gating(bool depth)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical, &properties);
    const VkSampleCountFlags samples = depth ? VK_SAMPLE_COUNT_1_BIT |
        (fixture::msaa4 ? VK_SAMPLE_COUNT_4_BIT : 0) : 0;
    CHECK(properties.limits.framebufferDepthSampleCounts == samples);
    VkFormatProperties format{};
    vkGetPhysicalDeviceFormatProperties(physical, VK_FORMAT_D16_UNORM, &format);
    CHECK(format.optimalTilingFeatures == (depth ? VkFormatFeatureFlags{
        VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT} |
        (fixture::supports_readback() ? VK_FORMAT_FEATURE_TRANSFER_SRC_BIT : 0) : 0));
    CHECK(!format.linearTilingFeatures && !format.bufferFeatures);
    for (VkFormat other : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT,
            VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D16_UNORM_S8_UINT, VK_FORMAT_S8_UINT,
            VK_FORMAT_X8_D24_UNORM_PACK32}) {
        vkGetPhysicalDeviceFormatProperties(physical, other, &format);
        CHECK(!format.optimalTilingFeatures && !format.linearTilingFeatures);
        VkImageFormatProperties image{};
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, other, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, TRANSFER_DST, 0, &image) == VK_ERROR_FORMAT_NOT_SUPPORTED);
    }
    const struct { VkImageUsageFlags usage; bool supported; } usages[] = {
        {ATTACHMENT, true}, {TRANSFER_DST, true}, {ATTACHMENT | TRANSFER_DST, true},
        {VK_IMAGE_USAGE_TRANSFER_SRC_BIT, fixture::supports_readback()},
        {TRANSFER_DST | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, fixture::supports_readback()},
        {TRANSFER_DST | VK_IMAGE_USAGE_SAMPLED_BIT, false},
        {ATTACHMENT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT, false}};
    for (const auto &u : usages) {
        VkImageFormatProperties image{};
        const bool expected = depth && u.supported;
        CHECK(vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_D16_UNORM,
            VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, u.usage, 0, &image) ==
            (expected ? VK_SUCCESS : VK_ERROR_FORMAT_NOT_SUPPORTED));
        if (expected) {
            const VkSampleCountFlags advertised = VK_SAMPLE_COUNT_1_BIT |
                (fixture::msaa4 && u.usage == ATTACHMENT ? VK_SAMPLE_COUNT_4_BIT : 0);
            CHECK(image.maxMipLevels == 1 && image.maxArrayLayers == 1);
            CHECK(image.sampleCounts == advertised);
        }
        auto info = depth_info(16, 16, u.usage);
        VkImage handle = VK_NULL_HANDLE;
        CHECK(vkCreateImage(device, &info, nullptr, &handle) ==
            (expected ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
        if (handle) vkDestroyImage(device, handle, nullptr);
        info.samples = VK_SAMPLE_COUNT_4_BIT;
        handle = VK_NULL_HANDLE;
        const bool can_create4 = expected && fixture::msaa4 && u.usage == ATTACHMENT;
        CHECK(vkCreateImage(device, &info, nullptr, &handle) ==
            (can_create4 ? VK_SUCCESS : VK_ERROR_FEATURE_NOT_PRESENT));
        if (handle) vkDestroyImage(device, handle, nullptr);
    }
    // The pitch128 fixture offers KHR Copy Commands 2 to properties2 instances.
    // This device has not enabled that extension, and the 1.3 spelling stays absent.
    CHECK(!vkGetDeviceProcAddr(device, "vkCmdCopyImageToBuffer2"));
    CHECK(!vkGetDeviceProcAddr(device, "vkCmdCopyImageToBuffer2KHR"));
    CHECK(!vk_icdGetInstanceProcAddr(instance, "vkCmdCopyImageToBuffer2"));
    CHECK(vk_icdGetInstanceProcAddr(instance, "vkCmdCopyImageToBuffer2KHR"));
    CHECK((vkCmdClearDepthStencilImage != nullptr) == depth);
    CHECK((vk_icdGetInstanceProcAddr(instance, "vkCmdClearDepthStencilImage") != nullptr) == depth);
}

static void test_values_and_subresources()
{
    const float values[] = {0.0f, -0.0f, 1.0f, 0.5f, 0.25f, 1.0f / 65535.0f, 65534.0f / 65535.0f,
        0.75f, 1e-30f};
    const VkImageSubresourceRange forms[] = {
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1},
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS},
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1},
        {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS}};
    Depth d = create_depth();
    VkImageLayout current = UNDEFINED;
    for (VkImageLayout layout : {GENERAL, DST})
        for (float value : values)
            for (uint32_t form = 0; form <= 4; ++form) {
                std::memset(d.mapped, FILL, d.total);
                fixture::events.clear();
                OK(submit({record([&](VkCommandBuffer c) {
                    if (current != layout) barrier(c, d, current, layout);
                    // The stencil value is ignored: D16 has no stencil aspect.
                    const VkClearDepthStencilValue v{value, 0xff};
                    // Form 4 passes all forms as one array of ranges.
                    vkCmdClearDepthStencilImage(c, d.image, layout, &v, form == 4 ? 4 : 1,
                        form == 4 ? forms : &forms[form]);
                })}));
                current = layout;
                CHECK(fixture::events.size() == 1);
                check_event(fixture::events[0], d, value);
                check_uniform(d, unorm16(value));
            }
    destroy(d);
}

static void test_extents_and_usage()
{
    const VkExtent2D extents[] = {{1, 1}, {17, 9}, {31, 8}, {33, 7}, {257, 129}, {1024, 1024}};
    for (VkImageUsageFlags usage : {TRANSFER_DST, ATTACHMENT | TRANSFER_DST})
        for (const auto &extent : extents) {
            Depth d = create_depth(extent.width, extent.height, usage);
            fixture::events.clear();
            OK(submit({record([&](VkCommandBuffer c) {
                barrier(c, d, UNDEFINED, DST);
                clear(c, d, 0.3f);
            })}));
            CHECK(fixture::events.size() == 1);
            check_event(fixture::events[0], d, 0.3f);
            check_uniform(d, unorm16(0.3f));
            destroy(d);
        }
}

static void test_ordering()
{
    Depth a = create_depth(), b = create_depth(33, 21, TRANSFER_DST);
    OK(submit({record([&](VkCommandBuffer c) {
        barrier(c, a, UNDEFINED, DST);
        barrier(c, b, UNDEFINED, GENERAL);
    })}));
    // One command buffer: two images, interleaved with a buffer copy.
    VkBuffer buffers[2]{};
    VkDeviceMemory buffer_memory[2]{};
    for (int i = 0; i < 2; ++i) {
        VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        info.size = 256;
        info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        OK(vkCreateBuffer(device, &info, nullptr, &buffers[i]));
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, buffers[i], &requirements);
        buffer_memory[i] = allocate_memory(requirements.size, requirements.memoryTypeBits);
        OK(vkBindBufferMemory(device, buffers[i], buffer_memory[i], 0));
    }
    fixture::events.clear();
    OK(submit({record([&](VkCommandBuffer c) {
        clear(c, a, 0.125f);
        clear(c, b, 0.25f, GENERAL);
        const VkBufferCopy region{0, 0, 256};
        vkCmdCopyBuffer(c, buffers[0], buffers[1], 1, &region);
        clear(c, a, 0.375f);
        clear(c, b, 0.5f, GENERAL);
    })}));
    CHECK(fixture::events.size() == 5 && fixture::events[2].kind == 'C');
    check_event(fixture::events[0], a, 0.125f);
    check_event(fixture::events[1], b, 0.25f);
    check_event(fixture::events[3], a, 0.375f);
    check_event(fixture::events[4], b, 0.5f);
    CHECK(fixture::events[0].gpu_va == fixture::events[3].gpu_va &&
        fixture::events[1].gpu_va == fixture::events[4].gpu_va &&
        fixture::events[0].gpu_va != fixture::events[1].gpu_va);
    check_uniform(a, unorm16(0.375f));
    check_uniform(b, unorm16(0.5f));

    // Command buffers, batches and submissions keep their order.
    auto one = [&](float value) {
        return record([&](VkCommandBuffer c) { clear(c, a, value); });
    };
    const VkCommandBuffer first = one(0.1f), second = one(0.2f), third = one(0.3f),
        fourth = one(0.4f);
    fixture::events.clear();
    const VkCommandBuffer batch_one[] = {second, first}, batch_two[] = {fourth, third};
    VkSubmitInfo batches[2]{{VK_STRUCTURE_TYPE_SUBMIT_INFO}, {VK_STRUCTURE_TYPE_SUBMIT_INFO}};
    batches[0].commandBufferCount = batches[1].commandBufferCount = 2;
    batches[0].pCommandBuffers = batch_one;
    batches[1].pCommandBuffers = batch_two;
    ++submissions;
    OK(vkQueueSubmit(queue, 2, batches, VK_NULL_HANDLE));
    CHECK(fixture::events.size() == 4);
    const float order[] = {0.2f, 0.1f, 0.4f, 0.3f};
    for (int i = 0; i < 4; ++i) check_event(fixture::events[i], a, order[i]);
    check_uniform(a, unorm16(0.3f));
    OK(submit({first}));
    check_uniform(a, unorm16(0.1f));
    OK(submit({fourth}));
    check_uniform(a, unorm16(0.4f));

    // A secondary command buffer runs between its primary's clears, each time.
    const VkCommandBuffer secondary = record([&](VkCommandBuffer c) { clear(c, a, 0.6f); },
        VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    const VkCommandBuffer primary = record([&](VkCommandBuffer c) {
        clear(c, a, 0.5f);
        vkCmdExecuteCommands(c, 1, &secondary);
        clear(c, a, 0.7f);
        vkCmdExecuteCommands(c, 1, &secondary);
    });
    fixture::events.clear();
    OK(submit({primary}));
    CHECK(fixture::events.size() == 4);
    const float nested[] = {0.5f, 0.6f, 0.7f, 0.6f};
    for (int i = 0; i < 4; ++i) check_event(fixture::events[i], a, nested[i]);
    check_uniform(a, unorm16(0.6f));
    check_uniform(b, unorm16(0.5f));
    for (int i = 0; i < 2; ++i) {
        vkDestroyBuffer(device, buffers[i], nullptr);
        vkFreeMemory(device, buffer_memory[i], nullptr);
    }
    destroy(a);
    destroy(b);
}

// A false conditional rendering predicate does not discard this command.
static void test_conditional_rendering()
{
    CHECK(vkCmdBeginConditionalRenderingEXT && vkCmdEndConditionalRenderingEXT);
    Depth d = create_depth();
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 256;
    info.usage = VK_BUFFER_USAGE_CONDITIONAL_RENDERING_BIT_EXT;
    VkBuffer buffer = VK_NULL_HANDLE;
    OK(vkCreateBuffer(device, &info, nullptr, &buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    const VkDeviceMemory memory = allocate_memory(requirements.size, requirements.memoryTypeBits);
    void *mapped = nullptr;
    OK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    std::memset(mapped, 0, 256); // a zero predicate discards
    OK(vkBindBufferMemory(device, buffer, memory, 0));
    for (VkConditionalRenderingFlagsEXT flags : {0u,
            uint32_t{VK_CONDITIONAL_RENDERING_INVERTED_BIT_EXT}}) {
        std::memset(d.mapped, FILL, d.total);
        fixture::events.clear();
        const float value = flags ? 0.2f : 0.8f;
        const VkImageLayout from = flags ? DST : UNDEFINED;
        OK(submit({record([&](VkCommandBuffer c) {
            barrier(c, d, from, DST);
            VkConditionalRenderingBeginInfoEXT condition{
                VK_STRUCTURE_TYPE_CONDITIONAL_RENDERING_BEGIN_INFO_EXT};
            condition.buffer = buffer;
            condition.flags = flags;
            vkCmdBeginConditionalRenderingEXT(c, &condition);
            clear(c, d, value);
            vkCmdEndConditionalRenderingEXT(c);
        })}));
        CHECK(fixture::events.size() == 1);
        check_event(fixture::events[0], d, value);
        check_uniform(d, unorm16(value));
    }
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, memory, nullptr);
    destroy(d);
}

// A standalone clear followed by the D16 attachment path on the same image: a
// render pass that loads depth and clears two rectangles, one whose load
// operation clears a render area, and a standalone clear after the pass.
static void test_attachment_interplay()
{
    Depth d = create_depth();
    VkImageCreateInfo color_info = depth_info(64, 48, 0);
    color_info.format = VK_FORMAT_R8G8B8A8_UNORM;
    color_info.tiling = VK_IMAGE_TILING_LINEAR;
    color_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    VkImage color = VK_NULL_HANDLE;
    OK(vkCreateImage(device, &color_info, nullptr, &color));
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device, color, &requirements);
    const VkDeviceMemory color_memory = allocate_memory(requirements.size, requirements.memoryTypeBits);
    OK(vkBindImageMemory(device, color, color_memory, 0));
    VkImageView views[2]{};
    for (int i = 0; i < 2; ++i) {
        VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        view.image = i ? d.image : color;
        view.viewType = VK_IMAGE_VIEW_TYPE_2D;
        view.format = i ? VK_FORMAT_D16_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
        view.subresourceRange = WHOLE;
        if (!i) view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        OK(vkCreateImageView(device, &view, nullptr, &views[i]));
    }
    VkRenderPass passes[2]{};
    for (int load_clear = 0; load_clear < 2; ++load_clear) {
        VkAttachmentDescription attachments[2]{};
        attachments[0] = {0, VK_FORMAT_R8G8B8A8_UNORM, VK_SAMPLE_COUNT_1_BIT,
            VK_ATTACHMENT_LOAD_OP_CLEAR, VK_ATTACHMENT_STORE_OP_STORE,
            VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
            UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        attachments[1] = {0, VK_FORMAT_D16_UNORM, VK_SAMPLE_COUNT_1_BIT,
            load_clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
            VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
            VK_ATTACHMENT_STORE_OP_DONT_CARE, ATTACHED, ATTACHED};
        const VkAttachmentReference color_ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL},
            depth_ref{1, ATTACHED};
        VkSubpassDescription subpass{};
        subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        subpass.colorAttachmentCount = 1;
        subpass.pColorAttachments = &color_ref;
        subpass.pDepthStencilAttachment = &depth_ref;
        VkRenderPassCreateInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        info.attachmentCount = 2;
        info.pAttachments = attachments;
        info.subpassCount = 1;
        info.pSubpasses = &subpass;
        OK(vkCreateRenderPass(device, &info, nullptr, &passes[load_clear]));
    }
    VkFramebufferCreateInfo framebuffer_info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    framebuffer_info.renderPass = passes[0];
    framebuffer_info.attachmentCount = 2;
    framebuffer_info.pAttachments = views;
    framebuffer_info.width = 64;
    framebuffer_info.height = 48;
    framebuffer_info.layers = 1;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    OK(vkCreateFramebuffer(device, &framebuffer_info, nullptr, &framebuffer));
    const auto pass_begin = [&](VkCommandBuffer c, int load_clear, VkRect2D area, float value) {
        VkRenderPassBeginInfo info{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        info.renderPass = passes[load_clear];
        info.framebuffer = framebuffer;
        info.renderArea = area;
        VkClearValue values[2]{};
        values[1].depthStencil.depth = value;
        info.clearValueCount = 2;
        info.pClearValues = values;
        vkCmdBeginRenderPass(c, &info, VK_SUBPASS_CONTENTS_INLINE);
    };
    const VkRect2D rects[] = {{{3, 4}, {10, 11}}, {{40, 30}, {24, 18}}};
    const auto inside = [](const VkRect2D &r, uint32_t x, uint32_t y) {
        return x >= uint32_t(r.offset.x) && x < r.offset.x + r.extent.width &&
            y >= uint32_t(r.offset.y) && y < r.offset.y + r.extent.height;
    };

    // Standalone clear, then LOAD with two cleared rectangles.
    fixture::events.clear();
    OK(submit({record([&](VkCommandBuffer c) {
        barrier(c, d, UNDEFINED, DST);
        clear(c, d, 0.25f);
        barrier(c, d, DST, ATTACHED);
        pass_begin(c, 0, {{0, 0}, {64, 48}}, 0.0f);
        VkClearAttachment attachment{};
        attachment.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
        attachment.clearValue.depthStencil.depth = 0.75f;
        VkClearRect clears[2]{{rects[0], 0, 1}, {rects[1], 0, 1}};
        vkCmdClearAttachments(c, 1, &attachment, 2, clears);
        vkCmdEndRenderPass(c);
    })}));
    CHECK(fixture::events.size() == 3);
    check_event(fixture::events[0], d, 0.25f);
    check_texels(d, [&](uint32_t x, uint32_t y) {
        return unorm16(inside(rects[0], x, y) || inside(rects[1], x, y) ? 0.75f : 0.25f);
    });

    // A load operation after a standalone clear writes only its render area.
    const VkRect2D area{{7, 9}, {20, 13}};
    fixture::events.clear();
    OK(submit({record([&](VkCommandBuffer c) {
        barrier(c, d, ATTACHED, GENERAL);
        clear(c, d, 0.5f, GENERAL);
        barrier(c, d, GENERAL, ATTACHED);
        pass_begin(c, 1, area, 1.0f);
        vkCmdEndRenderPass(c);
    })}));
    CHECK(fixture::events.size() == 2);
    check_texels(d, [&](uint32_t x, uint32_t y) {
        return unorm16(inside(area, x, y) ? 1.0f : 0.5f);
    });

    // A standalone clear after the pass replaces every attachment write.
    fixture::events.clear();
    OK(submit({record([&](VkCommandBuffer c) {
        pass_begin(c, 1, area, 0.0f);
        vkCmdEndRenderPass(c);
        barrier(c, d, ATTACHED, DST);
        clear(c, d, 0.875f);
    })}));
    CHECK(fixture::events.size() == 2);
    check_event(fixture::events[1], d, 0.875f);
    check_uniform(d, unorm16(0.875f));

    // Inside the render pass the command is invalid.
    VkCommandBuffer inside_pass = allocate_command();
    begin(inside_pass);
    pass_begin(inside_pass, 0, {{0, 0}, {64, 48}}, 0.0f);
    clear(inside_pass, d, 0.1f, GENERAL);
    vkCmdEndRenderPass(inside_pass);
    CHECK(vkEndCommandBuffer(inside_pass) != VK_SUCCESS);
    ++rejections;

    vkDestroyFramebuffer(device, framebuffer, nullptr);
    for (VkRenderPass pass : passes) vkDestroyRenderPass(device, pass, nullptr);
    for (VkImageView view : views) vkDestroyImageView(device, view, nullptr);
    vkDestroyImage(device, color, nullptr);
    vkFreeMemory(device, color_memory, nullptr);
    destroy(d);
}

// Submission checks the layout the image has at that point of the queue.
static void test_submission_layouts()
{
    Depth d = create_depth();
    const auto rejected_submit = [&](VkCommandBuffer command) {
        VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VkFence fence = VK_NULL_HANDLE;
        OK(vkCreateFence(device, &info, nullptr, &fence));
        const size_t before = fixture::events.size();
        CHECK(submit({command}, fence) == VK_ERROR_INITIALIZATION_FAILED);
        CHECK(fixture::events.size() == before);
        CHECK(vkGetFenceStatus(device, fence) == VK_NOT_READY);
        vkDestroyFence(device, fence, nullptr);
        ++rejections;
    };
    const VkCommandBuffer in_dst = record([&](VkCommandBuffer c) { clear(c, d, 0.5f, DST); });
    const VkCommandBuffer in_general = record([&](VkCommandBuffer c) { clear(c, d, 0.25f, GENERAL); });
    rejected_submit(in_dst);      // still UNDEFINED
    rejected_submit(in_general);
    // A failing later command rejects the whole submission, and the layouts
    // that its earlier barriers planned are not kept.
    rejected_submit(record([&](VkCommandBuffer c) {
        barrier(c, d, UNDEFINED, DST);
        clear(c, d, 0.5f, DST);
        clear(c, d, 0.5f, GENERAL);
    }));
    check_untouched(d);
    rejected_submit(in_dst);
    // The layout persists across submissions.
    OK(submit({record([&](VkCommandBuffer c) { barrier(c, d, UNDEFINED, GENERAL); })}));
    rejected_submit(in_dst);
    OK(submit({in_general}));
    check_uniform(d, unorm16(0.25f));
    OK(submit({record([&](VkCommandBuffer c) { barrier(c, d, GENERAL, DST); }), in_dst}));
    check_uniform(d, unorm16(0.5f));
    rejected_submit(in_general);
    for (VkImageLayout other : {ATTACHED, READ_ONLY}) {
        const VkCommandBuffer to = record([&](VkCommandBuffer c) { barrier(c, d, DST, other); });
        OK(submit({to}));
        rejected_submit(in_dst);
        rejected_submit(in_general);
        OK(submit({record([&](VkCommandBuffer c) { barrier(c, d, other, DST); })}));
    }
    OK(submit({in_dst}));
    destroy(d);
}

static void expect_recording_error(const std::function<void(VkCommandBuffer)> &body)
{
    VkCommandBuffer command = allocate_command();
    begin(command);
    body(command);
    CHECK(vkEndCommandBuffer(command) != VK_SUCCESS);
    ++rejections;
}

static void test_recording_rejections()
{
    Depth d = create_depth();
    Depth attachment_only = create_depth(64, 48, ATTACHMENT);
    Depth transfer_only = create_depth(64, 48, TRANSFER_DST);
    const VkClearDepthStencilValue half{0.5f, 0};
    const auto with = [&](VkImage image, VkImageLayout layout, const VkClearDepthStencilValue *value,
            uint32_t count, const VkImageSubresourceRange *ranges) {
        expect_recording_error([=](VkCommandBuffer c) {
            vkCmdClearDepthStencilImage(c, image, layout, value, count, ranges);
        });
    };
    for (VkImageLayout layout : {UNDEFINED, VK_IMAGE_LAYOUT_PREINITIALIZED, ATTACHED, READ_ONLY,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL})
        with(d.image, layout, &half, 1, &WHOLE);
    const VkImageAspectFlags D = VK_IMAGE_ASPECT_DEPTH_BIT, S = VK_IMAGE_ASPECT_STENCIL_BIT,
        C = VK_IMAGE_ASPECT_COLOR_BIT;
    const VkImageSubresourceRange bad[] = {
        {0, 0, 1, 0, 1}, {S, 0, 1, 0, 1}, {D | S, 0, 1, 0, 1}, {C, 0, 1, 0, 1},
        {D | C, 0, 1, 0, 1}, {D, 1, 1, 0, 1}, {D, 1, VK_REMAINING_MIP_LEVELS, 0, 1},
        {D, 0, 0, 0, 1}, {D, 0, 2, 0, 1}, {D, 0, 1, 1, 1},
        {D, 0, 1, 1, VK_REMAINING_ARRAY_LAYERS}, {D, 0, 1, 0, 0}, {D, 0, 1, 0, 2}};
    for (const auto &range : bad) {
        with(d.image, DST, &half, 1, &range);
        const VkImageSubresourceRange second[] = {WHOLE, range};
        with(d.image, DST, &half, 2, second);
    }
    with(d.image, DST, &half, 0, &WHOLE);
    with(d.image, DST, &half, 1, nullptr);
    with(d.image, DST, nullptr, 1, &WHOLE);
    for (float depth : {-0.001f, 1.0001f, -1.0f, 2.0f, std::numeric_limits<float>::quiet_NaN(),
            std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity()}) {
        const VkClearDepthStencilValue value{depth, 0};
        with(d.image, DST, &value, 1, &WHOLE);
    }
    with(attachment_only.image, DST, &half, 1, &WHOLE);
    with(attachment_only.image, GENERAL, &half, 1, &WHOLE);
    with(VK_NULL_HANDLE, DST, &half, 1, &WHOLE);
    VkImageCreateInfo color = depth_info(32, 24, 0);
    color.format = VK_FORMAT_R8G8B8A8_UNORM;
    color.tiling = VK_IMAGE_TILING_LINEAR;
    color.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    VkImage color_image = VK_NULL_HANDLE;
    OK(vkCreateImage(device, &color, nullptr, &color_image));
    with(color_image, GENERAL, &half, 1, &WHOLE);
    vkDestroyImage(device, color_image, nullptr);

    // Barrier layouts follow the image's usage.
    for (VkImageLayout layout : {ATTACHED, READ_ONLY})
        expect_recording_error([&](VkCommandBuffer c) { barrier(c, transfer_only, UNDEFINED, layout); });
    expect_recording_error([&](VkCommandBuffer c) { barrier(c, attachment_only, UNDEFINED, DST); });
    expect_recording_error([&](VkCommandBuffer c) { barrier(c, attachment_only, DST, GENERAL); });
    expect_recording_error([&](VkCommandBuffer c) { barrier(c, transfer_only, ATTACHED, DST); });
    for (Depth *image : {&d, &transfer_only, &attachment_only})
        expect_recording_error([&](VkCommandBuffer c) {
            barrier(c, *image, UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        });

    // The upload capability opens only depth-aspect buffer-to-image copies.
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 64 * 48 * 4;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer buffer = VK_NULL_HANDLE;
    OK(vkCreateBuffer(device, &info, nullptr, &buffer));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, buffer, &requirements);
    const VkDeviceMemory buffer_memory = allocate_memory(requirements.size, requirements.memoryTypeBits);
    OK(vkBindBufferMemory(device, buffer, buffer_memory, 0));
    for (VkImageAspectFlags aspect : {C, D}) {
        const VkBufferImageCopy region{0, 0, 0, {aspect, 0, 0, 1}, {0, 0, 0}, {16, 16, 1}};
        if (aspect == C || !fixture::supports_upload())
            expect_recording_error([&](VkCommandBuffer c) {
                vkCmdCopyBufferToImage(c, buffer, d.image, DST, 1, &region);
            });
        expect_recording_error([&](VkCommandBuffer c) {
            vkCmdCopyImageToBuffer(c, d.image, GENERAL, buffer, 1, &region);
        });
    }
    vkDestroyBuffer(device, buffer, nullptr);
    vkFreeMemory(device, buffer_memory, nullptr);
    check_untouched(d);
    destroy(d);
    destroy(attachment_only);
    destroy(transfer_only);
}

static void test_d16_upload()
{
    Depth destination = create_depth(33, 21), after = create_depth();
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 48;
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VkBuffer source = VK_NULL_HANDLE, alias = VK_NULL_HANDLE;
    OK(vkCreateBuffer(device, &info, nullptr, &source));
    OK(vkCreateBuffer(device, &info, nullptr, &alias));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, source, &requirements);
    const auto memory = allocate_memory(requirements.size + GUARD, requirements.memoryTypeBits);
    void *mapped = nullptr;
    OK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    OK(vkBindBufferMemory(device, alias, destination.memory, GUARD));
    auto *bytes = static_cast<unsigned char *>(mapped);
    std::memset(bytes, 0x59, requirements.size + GUARD);
    const uint16_t texels[2][3]{{0x1234, 0x2345, 0x3456}, {0xabcd, 0xbcde, 0xcdef}};
    for (unsigned y = 0; y < 2; ++y)
        std::memcpy(bytes + GUARD + 4 + y * 14, texels[y], sizeof(texels[y]));

    VkBufferImageCopy region{4, 7, 4, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
        {30, 19, 0}, {3, 2, 1}};
    const auto upload = [&](VkCommandBuffer c, VkBuffer buffer, VkImageLayout layout) {
        vkCmdCopyBufferToImage(c, buffer, destination.image, layout, 1, &region);
    };
    auto secondary = record([&](VkCommandBuffer c) { upload(c, source, DST); },
        VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    OK(submit({record([&](VkCommandBuffer c) { barrier(c, destination, UNDEFINED, DST); })}));
    const size_t before = fixture::events.size();
    const auto main = record([&](VkCommandBuffer c) { vkCmdExecuteCommands(c, 1, &secondary); });
    CHECK(submit({main}) == VK_ERROR_INITIALIZATION_FAILED); // Unbound source.
    OK(vkBindBufferMemory(device, source, memory, GUARD));
    CHECK(fixture::allocations.rbegin()->second.desc.width == info.size);
    CHECK(submit({record([&](VkCommandBuffer c) { upload(c, source, GENERAL); })}) ==
        VK_ERROR_INITIALIZATION_FAILED);
    CHECK(submit({record([&](VkCommandBuffer c) { upload(c, alias, DST); })}) ==
        VK_ERROR_INITIALIZATION_FAILED);
    CHECK(fixture::events.size() == before);
    check_untouched(destination);

    const VkBufferImageCopy saved = region;
    for (unsigned i = 0; i < 11; ++i) {
        region = saved;
        switch (i) {
        case 0: region.bufferOffset = 2; break;
        case 1: region.bufferOffset = 32; break;
        case 2: region.bufferRowLength = 2; break;
        case 3: region.bufferRowLength = UINT32_MAX; break;
        case 4: region.bufferImageHeight = 1; break;
        case 5: region.imageSubresource.mipLevel = 1; break;
        case 6: region.imageSubresource.layerCount = 2; break;
        case 7: region.imageOffset.x = -1; break;
        case 8: region.imageOffset.y = 20; break;
        case 9: region.imageExtent.depth = 2; break;
        case 10: region.imageExtent.width = 0; break;
        }
        expect_recording_error([&](VkCommandBuffer c) { upload(c, source, DST); });
    }
    region = saved;
    expect_recording_error([&](VkCommandBuffer c) { upload(c, source, ATTACHED); });
    const VkBufferImageCopy two[] = {region, region};
    expect_recording_error([&](VkCommandBuffer c) {
        vkCmdCopyBufferToImage(c, source, destination.image, DST, 2, two);
    });
    region = {}; // Execution uses the region captured in the secondary.
    OK(submit({record([&](VkCommandBuffer c) {
        clear(c, destination, 0.125f);
        vkCmdExecuteCommands(c, 1, &secondary);
        barrier(c, destination, DST, ATTACHED);
        barrier(c, after, UNDEFINED, GENERAL);
        clear(c, after, 0.5f, GENERAL);
    })}));
    CHECK(fixture::events.size() == before + 3 &&
        fixture::events[before].kind == 'D' && fixture::events[before + 1].kind == 'U' &&
        fixture::events[before + 2].kind == 'D');
    check_texels(destination, [&](uint32_t x, uint32_t y) {
        return x >= 30 && y >= 19 ? texels[y - 19][x - 30] : unorm16(0.125f);
    });
    check_uniform(after, unorm16(0.5f));
    std::vector<unsigned char> expected(requirements.size + GUARD, 0x59);
    for (unsigned y = 0; y < 2; ++y)
        std::memcpy(expected.data() + GUARD + 4 + y * 14, texels[y], sizeof(texels[y]));
    CHECK(!std::memcmp(expected.data(), bytes, expected.size()));

    const VkBufferImageCopy tight{4, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
        {0, 0, 0}, {3, 1, 1}};
    auto general = record([&](VkCommandBuffer c) {
        vkCmdCopyBufferToImage(c, source, after.image, GENERAL, 1, &tight);
    });
    OK(submit({general}));
    check_texels(after, [&](uint32_t x, uint32_t y) {
        return x < 3 && y == 0 ? texels[0][x] : unorm16(0.5f);
    });

    vkDestroyBuffer(device, alias, nullptr);
    destroy(destination);
    CHECK(submit({main}) == VK_ERROR_INITIALIZATION_FAILED);
    vkDestroyBuffer(device, source, nullptr);
    CHECK(submit({general}) == VK_ERROR_INITIALIZATION_FAILED);
    vkFreeMemory(device, memory, nullptr);
    destroy(after);
}

static void test_d16_readback()
{
    Depth image = create_depth(33, 21, TRANSFER_DST | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = 30; // Exactly 4 + 18 + 8 bytes for the pitched readback.
    info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VkBuffer output = VK_NULL_HANDLE, alias = VK_NULL_HANDLE, upload = VK_NULL_HANDLE;
    OK(vkCreateBuffer(device, &info, nullptr, &output));
    OK(vkCreateBuffer(device, &info, nullptr, &alias));
    info.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    OK(vkCreateBuffer(device, &info, nullptr, &upload));
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device, output, &requirements);
    const auto memory = allocate_memory(4 * GUARD, requirements.memoryTypeBits);
    void *mapped = nullptr;
    OK(vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &mapped));
    auto *bytes = static_cast<unsigned char *>(mapped);
    std::memset(bytes, FILL, 4 * GUARD);
    const uint16_t texels[2][3]{{0x1234, 0x2345, 0x3456}, {0xabcd, 0xbcde, 0xcdef}};
    std::memcpy(bytes + 2 * GUARD, texels, sizeof(texels));
    OK(vkBindBufferMemory(device, upload, memory, 2 * GUARD));
    OK(vkBindBufferMemory(device, alias, image.memory, GUARD));

    const VkBufferImageCopy pitched{4, 9, 3, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {29, 19, 0}, {4, 2, 1}};
    const VkBufferImageCopy tight{0, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {30, 19, 0}, {1, 2, 1}};
    const auto read = [&](VkCommandBuffer c, VkBuffer buffer, VkImageLayout layout,
        const VkBufferImageCopy &region) {
        vkCmdCopyImageToBuffer(c, image.image, layout, buffer, 1, &region);
    };
    const auto read2 = [&](VkCommandBuffer c, bool khr, VkImageLayout layout,
        const VkBufferImageCopy &region, const void *next = nullptr) {
        const VkBufferImageCopy2 copy{VK_STRUCTURE_TYPE_BUFFER_IMAGE_COPY_2, next,
            region.bufferOffset, region.bufferRowLength, region.bufferImageHeight,
            region.imageSubresource, region.imageOffset, region.imageExtent};
        const VkCopyImageToBufferInfo2 args{VK_STRUCTURE_TYPE_COPY_IMAGE_TO_BUFFER_INFO_2,
            nullptr, image.image, layout, output, 1, &copy};
        if (khr) osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2_khr(c, &args);
        else osvgpu_vulkan_fixture_cmd_copy_image_to_buffer2(c, &args);
    };
    const auto secondary = record([&](VkCommandBuffer c) { read(c, output, SRC, pitched); },
        VK_COMMAND_BUFFER_LEVEL_SECONDARY);
    const auto transition_and_read = record([&](VkCommandBuffer c) {
        barrier(c, image, UNDEFINED, SRC);
        vkCmdExecuteCommands(c, 1, &secondary);
    });
    const size_t before = fixture::events.size();
    CHECK(submit({transition_and_read}) == VK_ERROR_INITIALIZATION_FAILED); // Unbound output.
    OK(vkBindBufferMemory(device, output, memory, GUARD));
    const auto output_handle = fixture::allocations.rbegin()->first;
    CHECK(fixture::allocations.at(output_handle).desc.width == 30);
    CHECK(submit({record([&](VkCommandBuffer c) { read(c, output, SRC, pitched); })}) ==
        VK_ERROR_INITIALIZATION_FAILED); // No projected source layout.
    CHECK(submit({record([&](VkCommandBuffer c) {
        barrier(c, image, UNDEFINED, SRC);
        read(c, alias, SRC, pitched);
    })}) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(fixture::events.size() == before);

    VkBufferImageCopy bad = pitched;
    bad.bufferRowLength++; // Last row ends past the logical size, within its page.
    expect_recording_error([&](VkCommandBuffer c) { read(c, output, SRC, bad); });
    expect_recording_error([&](VkCommandBuffer c) { read2(c, false, SRC, bad); });
    bad = pitched;
    bad.imageSubresource.aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;
    expect_recording_error([&](VkCommandBuffer c) { read(c, output, SRC, bad); });
    expect_recording_error([&](VkCommandBuffer c) { read2(c, true, SRC, bad); });
    expect_recording_error([&](VkCommandBuffer c) { read(c, upload, SRC, pitched); });
    expect_recording_error([&](VkCommandBuffer c) { read(c, output, DST, pitched); });
    VkBaseInStructure cyclic_chain{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    cyclic_chain.pNext = &cyclic_chain;
    expect_recording_error([&](VkCommandBuffer c) { read2(c, true, SRC, pitched, &cyclic_chain); });

    const VkBufferImageCopy input{0, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1}, {30, 19, 0}, {3, 2, 1}};
    OK(submit({record([&](VkCommandBuffer c) {
        barrier(c, image, UNDEFINED, DST);
        clear(c, image, 0.125f);
        vkCmdCopyBufferToImage(c, upload, image.image, DST, 1, &input);
        barrier(c, image, DST, SRC);
        vkCmdExecuteCommands(c, 1, &secondary);
        barrier(c, image, SRC, GENERAL);
        clear(c, image, 0.5f, GENERAL);
        read2(c, false, GENERAL, tight);
        read2(c, true, GENERAL, tight);
    })}));
    CHECK(fixture::events.size() == before + 6);
    const char order[] = "DURDRR";
    for (size_t n = 0; n < sizeof(order) - 1; ++n)
        CHECK(fixture::events[before + n].kind == order[n]);
    std::vector<unsigned char> expected(4 * GUARD, FILL);
    std::memcpy(expected.data() + 2 * GUARD, texels, sizeof(texels));
    for (unsigned y = 0; y < 2; ++y) {
        const uint16_t row[]{unorm16(0.125f), texels[y][0], texels[y][1], texels[y][2]};
        std::memcpy(expected.data() + GUARD + 4 + y * 18, row, sizeof(row));
    }
    const uint16_t cleared[]{unorm16(0.5f), unorm16(0.5f)};
    std::memcpy(expected.data() + GUARD, cleared, sizeof(cleared));
    CHECK(!std::memcmp(expected.data(), bytes, expected.size()));

    const auto final = record([&](VkCommandBuffer c) { read(c, output, GENERAL, tight); });
    D3DKMT_HANDLE depth_handle = 0;
    for (const auto &item : fixture::allocations)
        if (item.second.backing == image.mapped + GUARD &&
            item.second.desc.flags == OSVGPU_UMD_RESOURCE_DEPTH)
            depth_handle = item.first;
    CHECK(depth_handle);
    unsigned signals = 0;
    fixture::on_readback_signal = [&] {
        // Inject teardown before WDDM completion to exercise the ICD's pins.
        ++signals;
        vkDestroyBuffer(device, output, nullptr);
        vkDestroyImage(device, image.image, nullptr);
        vkFreeMemory(device, image.memory, nullptr);
        CHECK(fixture::allocations.count(output_handle) && fixture::allocations.count(depth_handle));
    };
    OK(submit({final}));
    fixture::on_readback_signal = {};
    CHECK(signals == 1);
    CHECK(submit({final}) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(!fixture::allocations.count(output_handle) && !fixture::allocations.count(depth_handle));
    vkDestroyBuffer(device, alias, nullptr);
    vkDestroyBuffer(device, upload, nullptr);
    vkFreeMemory(device, memory, nullptr);
}

static void test_resource_lifetime()
{
    fixture::events.clear();
    const auto in_general = [&](const Depth &d) {
        return record([&](VkCommandBuffer c) {
            barrier(c, d, UNDEFINED, GENERAL);
            clear(c, d, 0.5f, GENERAL);
        });
    };
    // No memory bound at submission.
    const auto info = depth_info(16, 16, TRANSFER_DST);
    Depth unbound;
    OK(vkCreateImage(device, &info, nullptr, &unbound.image));
    CHECK(submit({in_general(unbound)}) == VK_ERROR_INITIALIZATION_FAILED);
    vkDestroyImage(device, unbound.image, nullptr);
    // Memory freed after recording.
    Depth freed = create_depth(16, 16);
    const VkCommandBuffer after_free = in_general(freed);
    vkFreeMemory(device, freed.memory, nullptr);
    CHECK(submit({after_free}) == VK_ERROR_INITIALIZATION_FAILED);
    vkDestroyImage(device, freed.image, nullptr);
    // Image destroyed after recording; a new image does not take its place.
    Depth gone = create_depth(16, 16);
    const VkCommandBuffer after_destroy = record([&](VkCommandBuffer c) {
        clear(c, gone, 0.5f, GENERAL);
    });
    destroy(gone);
    Depth next = create_depth(16, 16);
    OK(submit({record([&](VkCommandBuffer c) { barrier(c, next, UNDEFINED, GENERAL); })}));
    CHECK(submit({after_destroy}) == VK_ERROR_INITIALIZATION_FAILED);
    CHECK(fixture::events.empty());
    check_untouched(next);
    rejections += 3;
    destroy(next);
}

// Runs last: a transport failure loses the device.
static void test_device_loss()
{
    const bool readback = fixture::supports_readback();
    Depth d = create_depth(64, 48, ATTACHMENT | TRANSFER_DST |
        (readback ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0));
    Depth successor{};
    VkBuffer source = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    const bool transfer = fixture::supports_upload();
    if (transfer) {
        successor = create_depth();
        VkBufferCreateInfo source_info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        source_info.size = 16;
        source_info.usage = readback ? VK_BUFFER_USAGE_TRANSFER_DST_BIT : VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
        OK(vkCreateBuffer(device, &source_info, nullptr, &source));
        VkMemoryRequirements requirements{};
        vkGetBufferMemoryRequirements(device, source, &requirements);
        memory = allocate_memory(requirements.size, requirements.memoryTypeBits);
        OK(vkBindBufferMemory(device, source, memory, 0));
    }
    const VkCommandBuffer command = record([&](VkCommandBuffer c) {
        barrier(c, d, UNDEFINED, DST);
        if (transfer) {
            const VkBufferImageCopy region{0, 0, 0, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1},
                {0, 0, 0}, {2, 1, 1}};
            if (readback) {
                clear(c, d, 0.25f);
                barrier(c, d, DST, SRC);
                vkCmdCopyImageToBuffer(c, d.image, SRC, source, 1, &region);
            } else {
                vkCmdCopyBufferToImage(c, source, d.image, DST, 1, &region);
            }
            barrier(c, successor, UNDEFINED, DST);
            clear(c, successor, 0.5f);
        } else {
            clear(c, d, 0.5f);
        }
    });
    VkFenceCreateInfo info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence fence = VK_NULL_HANDLE;
    OK(vkCreateFence(device, &info, nullptr, &fence));
    fixture::fail_depth_clear = !transfer;
    fixture::fail_transfer_signal = readback ? 'R' : transfer ? 'U' : 0;
    CHECK(submit({command}, fence) == VK_ERROR_DEVICE_LOST);
    CHECK(vkGetFenceStatus(device, fence) != VK_SUCCESS);
    CHECK(submit({}) == VK_ERROR_DEVICE_LOST);
    if (transfer) {
        CHECK(!fixture::events.empty() && fixture::events.back().kind == fixture::fail_transfer_signal);
        check_untouched(successor);
    } else {
        check_untouched(d);
    }
}

int main(int argc, char **argv)
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--profile=depth" || arg == "--profile=no-depth" ||
            arg == "--profile=transfer" || arg == "--profile=upload" ||
            arg == "--profile=readback")
            fixture::profile = arg.substr(10);
        else if (arg == "--d16-msaa4") {
            fixture::profile = "readback";
            fixture::msaa4 = true;
        } else { std::printf("unknown argument %s\n", argv[i]); return 2; }
    }
    if (fixture::msaa4 && !fixture::supports_readback()) return 2;
    const bool depth = fixture::supports_depth();

    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(VK_NULL_HANDLE, "vkCreateInstance"));
    VkInstanceCreateInfo instance_info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    const char *instance_extension = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
    instance_info.enabledExtensionCount = 1;
    instance_info.ppEnabledExtensionNames = &instance_extension;
    OK(create_instance(&instance_info, nullptr, &instance));
    const osvgpu_vulkan_discovery_backend backend{nullptr, fixture::adapter_at,
        fixture::probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(instance, &backend);
#define LOAD(name) name = reinterpret_cast<PFN_##name>(vk_icdGetInstanceProcAddr(instance, #name)); \
    CHECK(name);
    INSTANCE_FUNCTIONS(LOAD)
#undef LOAD
    uint32_t count = 1;
    OK(vkEnumeratePhysicalDevices(instance, &count, &physical));
    CHECK(count == 1);
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue_info.queueCount = 1;
    queue_info.pQueuePriorities = &priority;
    VkDeviceCreateInfo device_info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    device_info.queueCreateInfoCount = 1;
    device_info.pQueueCreateInfos = &queue_info;
    const char *conditional_extension = VK_EXT_CONDITIONAL_RENDERING_EXTENSION_NAME;
    VkPhysicalDeviceConditionalRenderingFeaturesEXT conditional{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CONDITIONAL_RENDERING_FEATURES_EXT};
    conditional.conditionalRendering = VK_TRUE;
    if (depth) {
        device_info.pNext = &conditional;
        device_info.enabledExtensionCount = 1;
        device_info.ppEnabledExtensionNames = &conditional_extension;
    }
    OK(vkCreateDevice(physical, &device_info, nullptr, &device));
#define LOAD(name) name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name));
    DEVICE_FUNCTIONS(LOAD)
    LOAD(vkCmdClearDepthStencilImage)
#undef LOAD
    CHECK(vkCreateImage && vkCreateCommandPool && vkQueueSubmit);
    vkGetDeviceQueue(device, 0, 0, &queue);
    VkCommandPoolCreateInfo pool_info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool_info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    OK(vkCreateCommandPool(device, &pool_info, nullptr, &pool));

    const auto group = [](const char *name, void (*test)()) {
        test();
        std::printf("PASS %s\n", name);
    };
    test_gating(depth);
    std::printf("PASS gating (profile %s)\n", fixture::profile.c_str());
    if (depth) {
        group("values-and-subresources", test_values_and_subresources);
        group("extents-and-usage", test_extents_and_usage);
        group("ordering", test_ordering);
        group("conditional-rendering", test_conditional_rendering);
        group("attachment-interplay", test_attachment_interplay);
        group("submission-layouts", test_submission_layouts);
        group("recording-rejections", test_recording_rejections);
        group("resource-lifetime", test_resource_lifetime);
        if (fixture::supports_upload()) group("buffer-to-D16-upload", test_d16_upload);
        if (fixture::supports_readback()) group("D16-to-buffer-readback", test_d16_readback);
        group("device-loss", test_device_loss);
    }
    CHECK(!fixture::rejected);
    std::printf("submissions=%lu texels_compared=%lu rejections=%lu\n", submissions,
        texels_compared, rejections);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroyDevice(device, nullptr);
    vkDestroyInstance(instance, nullptr);
    std::printf("PASS vkCmdClearDepthStencilImage fixture, profile %s\n", fixture::profile.c_str());
    return 0;
}
