// SPDX-License-Identifier: MIT
#pragma once
#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#define OSVGPU_TEST_GDI_PRESENT
extern "C" {
#include "osvgpu/spirv_graphics.h"
}
#include "vulkan_image_fake_kmt.hpp"
#include <vulkan/vulkan.h>
#include "osvgpu/texture.h"
#include <stdexcept>

extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance, const char *);
extern "C" void WINAPI osvgpu_vulkan_set_discovery_backend(
    VkInstance, const osvgpu_vulkan_discovery_backend *);

#define CUBE_ENTRY(name) static PFN_##name name;
#include "vk653/cube_dispatch.inc"
#undef CUBE_ENTRY

namespace osvgpu_fake_kmt {
static unsigned cube_draws, cube_reads;
static uint32_t last_transform;
static bool transform_changed;

static void reset_render_buffers(D3DKMT_RENDER *args)
{
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = ARRAYSIZE(allocation_list);
}

static NTSTATUS APIENTRY present_render(D3DKMT_RENDER *args)
{
    uint32_t operation = 0;
    if (args->CommandLength >= 16) std::memcpy(&operation, command_buffer + 12, 4);
    if (operation == OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK && args->AllocationCount == 1) {
        // The modeled draw supplies the attachment contents for present.
        reset_render_buffers(args);
        return STATUS_SUCCESS;
    }
    if (operation != OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW)
        return render(args);

    osvgpu_wddm_spirv_sampled_draw packet{};
    if (args->CommandLength != sizeof(packet) || args->AllocationCount != 7)
        return STATUS_INVALID_PARAMETER;
    std::memcpy(&packet, command_buffer, sizeof(packet));
    osvgpu_draw_allocation refs[7]{};
    uint64_t writes = 0;
    for (unsigned i = 0; i < ARRAYSIZE(refs); ++i) {
        const auto handle = allocation_list[i].hAllocation;
        if (!handle || handle >= max_allocations || !allocations[handle].backing)
            return STATUS_INVALID_HANDLE;
        const auto &allocation = allocations[handle];
        refs[i] = {0x100000000ull + (uint64_t{handle} << 24), allocation.bytes,
            allocation.flags, allocation.width, allocation.height, allocation.pitch, allocation.format};
        writes |= uint64_t{allocation_list[i].WriteOperation} << i;
    }
    auto &draw = packet.draw.draw.draw;
    if (draw.work.pass.draw.state.vertex_count != 36 || draw.uniform[0].allocation != 5 ||
        draw.uniform[0].range < 48 || packet.sampled.textures[0].allocation != 6 ||
        !(packet.sampled.state & OSVGPU_SPIRV_SAMPLED_D16))
        return STATUS_INVALID_PARAMETER;
    uint32_t push[4096]{};
    size_t words{};
    osvgpu_texture_pools pools{};
    if (osvgpu_encode_c997_spirv_sampled_submission(&packet, sizeof(packet), refs, ARRAYSIZE(refs),
            writes, 0x200000000ull, &pools, push, ARRAYSIZE(push), &words) || !words)
        return STATUS_INVALID_PARAMETER;

    const auto &constants = allocations[allocation_list[5].hAllocation];
    uint32_t transform{};
    std::memcpy(&transform, constants.backing + draw.uniform[0].offset, sizeof(transform));
    transform_changed = !cube_draws || transform != last_transform;
    last_transform = transform;
    const auto &target = allocations[allocation_list[0].hAllocation];
    std::memset(target.backing, cube_draws + 1, target.bytes);
    ++cube_draws;
    reset_render_buffers(args);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY present_lock(D3DKMT_LOCK *args)
{
    const auto status = lock(args);
    if (status == STATUS_SUCCESS && allocations[args->hAllocation].optimal) ++cube_reads;
    return status;
}

static NTSTATUS APIENTRY present_unlock(const D3DKMT_UNLOCK *args) { return unlock(args); }
}

static unsigned cube_publications;
bool osvgpu_fixture_present_wait(HMONITOR) { return true; }
void osvgpu_fixture_present_publish() { ++cube_publications; }
void osvgpu_fixture_layered_checkpoint(unsigned, HWND) {}

static VkResult vkCreateInstance(const VkInstanceCreateInfo *info,
                                 const VkAllocationCallbacks *allocator, VkInstance *out)
{
    const auto create = reinterpret_cast<PFN_vkCreateInstance>(
        vk_icdGetInstanceProcAddr(nullptr, "vkCreateInstance"));
    const auto status = create(info, allocator, out);
    if (status != VK_SUCCESS) return status;
    using namespace osvgpu_fake_kmt;
    graphics_capable = depth_capable = graphics_uniform_capable = true;
    readable_locks = true;
    extra_adapter_bits = OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE |
        OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE | OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED |
        OSVGPU_UMD_FEATURE2_SAMPLED_D16 | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY | OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS;
    extra_adapter_bits3 = OSVGPU_UMD_FEATURE3_OPTIMAL_RGBA8_TARGET;
    static const osvgpu_vulkan_discovery_backend backend{nullptr, adapter_at, probe, nullptr};
    osvgpu_vulkan_set_discovery_backend(*out, &backend);
#define CUBE_ENTRY(name) \
    name = reinterpret_cast<PFN_##name>(vk_icdGetInstanceProcAddr(*out, #name)); \
    if (!name) throw std::runtime_error("fixture missing " #name);
#include "vk653/cube_dispatch.inc"
#undef CUBE_ENTRY
    return status;
}

static void verify_cube_frame(unsigned frame)
{
    using namespace osvgpu_fake_kmt;
    if (cube_draws != frame + 1 || cube_reads != frame + 1 || cube_publications != frame + 1 ||
        !transform_changed)
        throw std::runtime_error("fixture draw, transform, readback or publication did not advance");
    std::printf("FRAME %u ICD encoded draw and published readback\n", frame);
}
