// SPDX-License-Identifier: MIT
// Minimal KMT stand-in for offline replays of the OSVGPU_WDDM_FIXTURE ICD.
// Render performs the byte-buffer copy packet on the allocations' system
// backing and applies the same shape, role, range and overlap checks as the
// miniport's Render DDI. With graphics_capable set it also reports a graphics
// miniport and accepts linear RGBA8 attachment allocations; it executes no
// draws. Include from exactly one translation unit.
#pragma once
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <osvgpu/mip_layout.h>
#include "../src/um/osvgpu_vulkan_wddm.hpp"

namespace osvgpu_fake_kmt {

struct allocation { unsigned char *backing; UINT bytes; bool depth; UINT width, height, pitch; bool optimal; UINT flags, format; };
static constexpr UINT max_allocations = 16384;
static allocation allocations[max_allocations];
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[OSVGPU_SPIRV_SAMPLED_MAX_REFS];
static unsigned long renders, rejected_renders, live_allocations;
// Packets outside the shapes that have passed on the released 357 miniport.
static unsigned long unaligned_packets;
// Report the SPIR-V submit and render pass features of a graphics miniport.
static bool graphics_capable, depth_capable, graphics_uniform_capable, depth_uniform_capable;
static unsigned long depth_allocations, depth_clears;
static int32_t depth_clear_bounds[3][4];
static unsigned tiled_creates, tiled_failed_destroys;
static bool fail_tiled_create, fail_tiled_destroy;
static unsigned long attachment_allocations;
static allocation last_attachment;
#ifdef OSVGPU_TEST_GDI_PRESENT
static NTSTATUS APIENTRY present_render(D3DKMT_RENDER *);
static NTSTATUS APIENTRY present_lock(D3DKMT_LOCK *);
static NTSTATUS APIENTRY present_unlock(const D3DKMT_UNLOCK *);
#endif

// Model a miniport that runs every byte-copy shape. Cleared with the released
// shape selection. Only an ICD that gates shapes on the capability reads it.
static bool fixed_copy = true;
// Extra second-word capability bits, for the compute queue profile.
static UINT extra_adapter_bits;
static UINT extra_adapter_bits3; // the third capability word
// The size the miniport reports and writes: the full record, or the 24-byte base
// form of a miniport built before features3. Other values model a record of an
// unknown size.
static UINT miniport_record_bytes = sizeof(osvgpu_umd_adapter_info);
// Count and ignore every packet that is not a byte copy (render passes).
static bool accept_other_packets;
// OSVGPU_WDDM_COMMAND_TIMESTAMP, with a controlled GPU clock that advances by
// timestamp_step before each report. A "lost" report leaves the buffer alone.
static uint64_t timestamp_clock = 0x100000000ull, timestamp_step = 1000;
static unsigned long timestamps;
static bool lose_timestamp_report;
static unsigned long other_packets;
// Let a lock return an allocation's backing, for reads of color attachments. No
// packet writes pixels here, so a test supplies an attachment's contents itself.
static bool readable_locks;
static unsigned long locks, unlocks;
// What the video memory manager would report for each allocation, and how often
// a priority was set. A new allocation is at the WDDM normal priority.
static UINT allocation_priority[max_allocations];
static unsigned long priority_sets;

static NTSTATUS APIENTRY open_adapter(const D3DKMT_OPENADAPTERFROMLUID *args)
{ const_cast<D3DKMT_OPENADAPTERFROMLUID *>(args)->hAdapter = 0x11; return STATUS_SUCCESS; }

static NTSTATUS APIENTRY query_adapter(const D3DKMT_QUERYADAPTERINFO *args)
{
    if (args->PrivateDriverDataSize != sizeof(osvgpu_umd_adapter_info))
        return STATUS_INVALID_PARAMETER;
    osvgpu_umd_adapter_info record{};
    auto *info = &record;
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = miniport_record_bytes;
    info->device_id = 0x26b1;
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    if (graphics_capable)
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
    if (depth_capable)
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
            OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK | OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW |
            OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT;
    if (graphics_uniform_capable) info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM;
    if (depth_uniform_capable) info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_UNIFORM_DRAW;
#ifdef OSVGPU_TEST_GDI_PRESENT
    if (graphics_capable)
        info->reserved |= OSVGPU_UMD_FEATURE2_SPIRV_INDEXED |
            OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED | OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK;
#endif
#ifdef OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128
    if (fixed_copy) info->reserved |= OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
#endif
    info->reserved |= extra_adapter_bits;
    info->features3 = extra_adapter_bits3;
    // The bytes the miniport did not write come back to the caller stale.
    std::memset(args->pPrivateDriverData, 0xa5, sizeof(record));
    std::memcpy(args->pPrivateDriverData, &record, miniport_record_bytes < sizeof(record) ?
        miniport_record_bytes : sizeof(record));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_device(D3DKMT_CREATEDEVICE *args)
{ args->hDevice = 0x22; return STATUS_SUCCESS; }

static NTSTATUS APIENTRY create_context(D3DKMT_CREATECONTEXT *args)
{
    args->hContext = 0x33;
    args->pCommandBuffer = command_buffer;
    args->CommandBufferSize = sizeof(command_buffer);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = ARRAYSIZE(allocation_list);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    if (args->NumAllocations != 1 || !args->pAllocationInfo) return STATUS_INVALID_PARAMETER;
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    if (!desc || info.PrivateDriverDataSize != sizeof(*desc) || !info.pSystemMem)
        return STATUS_INVALID_PARAMETER;
    const bool attachment = graphics_capable && !desc->flags &&
        desc->format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM && desc->width && desc->height &&
        desc->pitch >= uint64_t{desc->width} * 4 &&
        uint64_t{desc->pitch} * desc->height <= desc->allocation_bytes;
    const bool depth = depth_capable && desc->flags == OSVGPU_UMD_RESOURCE_DEPTH &&
        desc->format == OSVGPU_DXGI_FORMAT_D16_UNORM &&
        osvgpu_depth_layout_matches(desc->format, desc->width, desc->height,
            desc->pitch, desc->allocation_bytes);
    const bool tiled = depth_capable && desc->flags ==
        (OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT));
    osvgpu_mip_layout layout{};
    const bool optimal = (extra_adapter_bits & OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY) &&
        osvgpu_optimal_color_texel_bytes(desc->format) &&
        !osvgpu_mip_layout_from_resource(desc->format, desc->width, desc->height,
            desc->pitch, desc->allocation_bytes, desc->flags, &layout) && layout.count == 1;
    if ((!attachment && !depth && !tiled && !optimal && desc->flags != OSVGPU_UMD_RESOURCE_BUFFER) || !desc->allocation_bytes ||
        (desc->allocation_bytes & 4095u) ||
        (reinterpret_cast<uintptr_t>(info.pSystemMem) & 4095u))
        return STATUS_INVALID_PARAMETER;
    for (UINT i = 1; i < max_allocations; ++i) {
        if (allocations[i].backing) continue;
        allocations[i] = {static_cast<unsigned char *>(const_cast<void *>(info.pSystemMem)),
            desc->allocation_bytes, depth, desc->width, desc->height, desc->pitch, optimal,
            desc->flags, desc->format};
        info.hAllocation = i;
        desc->gpu_virtual_address = 0x100000000ull + (uint64_t{i} << 24);
        allocation_priority[i] = 0x78000000u;
        ++live_allocations;
        if (attachment) {
            ++attachment_allocations;
            last_attachment = allocations[i];
        }
        if (depth) ++depth_allocations;
        if (tiled) {
            ++tiled_creates;
            if (fail_tiled_create) {
                fail_tiled_create = false;
                return STATUS_NO_MEMORY; // KMT returned a handle despite failure.
            }
        }
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MEMORY;
}

static NTSTATUS (*destroy_shared_resource)(D3DKMT_HANDLE);

static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    if (args->hResource && destroy_shared_resource)
        return destroy_shared_resource(args->hResource);
    if (args->AllocationCount != 1) return STATUS_INVALID_PARAMETER;
    const D3DKMT_HANDLE handle = args->phAllocationList[0];
    if (!handle || handle >= max_allocations || !allocations[handle].backing)
        return STATUS_INVALID_HANDLE;
    if (fail_tiled_destroy) {
        fail_tiled_destroy = false;
        ++tiled_failed_destroys;
        return STATUS_UNSUCCESSFUL;
    }
    allocations[handle] = {};
    --live_allocations;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY destroy_context(const D3DKMT_DESTROYCONTEXT *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY destroy_device(const D3DKMT_DESTROYDEVICE *) { return STATUS_SUCCESS; }
static NTSTATUS APIENTRY close_adapter(const D3DKMT_CLOSEADAPTER *) { return STATUS_SUCCESS; }

static NTSTATUS APIENTRY render(D3DKMT_RENDER *args)
{
    osvgpu_wddm_buffer_copy copy{};
    ++renders;
    if (args->CommandLength == sizeof(osvgpu_wddm_timestamp)) {
        osvgpu_wddm_timestamp packet{};
        std::memcpy(&packet, command_buffer, sizeof(packet));
        if (packet.operation == OSVGPU_WDDM_COMMAND_TIMESTAMP) {
            const auto slot = allocation_list[0].hAllocation;
            if (packet.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
                packet.version != OSVGPU_WDDM_COMMAND_VERSION ||
                packet.size != sizeof(packet) || !packet.marker || packet.reserved ||
                args->AllocationCount != 1 || !allocation_list[0].WriteOperation ||
                !slot || slot >= max_allocations || !allocations[slot].backing ||
                allocations[slot].bytes < OSVGPU_TIMESTAMP_REPORT_BYTES) {
                ++rejected_renders;
                return STATUS_INVALID_PARAMETER;
            }
            timestamp_clock += timestamp_step;
            if (!lose_timestamp_report) {
                const osvgpu_timestamp_report report{packet.marker, 0, timestamp_clock};
                std::memcpy(allocations[slot].backing, &report, sizeof(report));
            }
            ++timestamps;
            args->pNewCommandBuffer = command_buffer;
            args->NewCommandBufferSize = sizeof(command_buffer);
            args->pNewAllocationList = allocation_list;
            args->NewAllocationListSize = ARRAYSIZE(allocation_list);
            return STATUS_SUCCESS;
        }
    }
    if (depth_capable && args->CommandLength == sizeof(osvgpu_wddm_spirv_depth_clear_rect)) {
        osvgpu_wddm_spirv_depth_clear_rect packet{};
        std::memcpy(&packet, command_buffer, sizeof(packet));
        const auto &clear = packet.clear;
        const auto slot = allocation_list[0].hAllocation;
        if (clear.magic != OSVGPU_WDDM_COMMAND_MAGIC ||
            clear.operation != OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT ||
            clear.size != sizeof(packet) || args->AllocationCount != 1 ||
            !allocation_list[0].WriteOperation || !slot || slot >= max_allocations ||
            !allocations[slot].depth || clear.value != 0x3f800000u) {
            ++rejected_renders;
            return STATUS_INVALID_PARAMETER;
        }
        if (depth_clears < ARRAYSIZE(depth_clear_bounds))
            std::memcpy(depth_clear_bounds[depth_clears], packet.bounds, sizeof(packet.bounds));
        ++depth_clears;
        if (accept_other_packets) ++other_packets;
        args->pNewCommandBuffer = command_buffer;
        args->pNewAllocationList = allocation_list;
        return STATUS_SUCCESS;
    }
    if (graphics_capable && (args->CommandLength == sizeof(osvgpu_wddm_spirv_legacy_pass) ||
            (depth_capable && args->CommandLength == sizeof(osvgpu_wddm_spirv_indexed_pass)))) {
        const bool bounded = args->CommandLength == sizeof(osvgpu_wddm_spirv_indexed_pass);
        osvgpu_wddm_spirv_legacy_pass work{};
        std::memcpy(&work, command_buffer, sizeof(work));
        const auto slot = allocation_list[0].hAllocation;
        if (work.draw.operation != (bounded ? OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK :
                    OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS) ||
            args->AllocationCount != 1 || !allocation_list[0].WriteOperation ||
            !slot || slot >= max_allocations || !allocations[slot].backing ||
            allocations[slot].depth || work.draw.state.vertex_count) {
            ++rejected_renders;
            return STATUS_INVALID_PARAMETER;
        }
        const auto &target = allocations[slot];
        const auto rect = work.draw.state.scissor;
        const UINT left = bounded ? rect[0] : 0, top = bounded ? rect[1] : 0;
        const UINT right = bounded ? rect[2] : target.width, bottom = bounded ? rect[3] : target.height;
        if (left >= right || top >= bottom || right > target.width || bottom > target.height) {
            ++rejected_renders;
            return STATUS_INVALID_PARAMETER;
        }
        unsigned char rgba[4];
        for (unsigned channel = 0; channel < 4; ++channel) {
            float value;
            std::memcpy(&value, work.rgba + channel, sizeof(value));
            rgba[channel] = value <= 0 ? 0 : value >= 1 ? 255 :
                static_cast<unsigned char>(value * 255 + 0.5f);
        }
        for (UINT y = top; y < bottom; ++y)
            for (UINT x = left; x < right; ++x)
                std::memcpy(target.backing + y * target.pitch + x * 4, rgba, sizeof(rgba));
        if (accept_other_packets) ++other_packets;
        args->pNewCommandBuffer = command_buffer;
        args->pNewAllocationList = allocation_list;
        return STATUS_SUCCESS;
    }
    if (accept_other_packets && args->CommandLength != sizeof(copy)) {
        ++other_packets;
        args->pNewCommandBuffer = command_buffer;
        args->NewCommandBufferSize = sizeof(command_buffer);
        args->pNewAllocationList = allocation_list;
        args->NewAllocationListSize = ARRAYSIZE(allocation_list);
        return STATUS_SUCCESS;
    }
    if (args->CommandLength != sizeof(copy) || args->AllocationCount != 2) {
        ++rejected_renders;
        return STATUS_INVALID_PARAMETER;
    }
    std::memcpy(&copy, command_buffer, sizeof(copy));
    const D3DKMT_HANDLE source = allocation_list[0].hAllocation;
    const D3DKMT_HANDLE destination = allocation_list[1].hAllocation;
    if (copy.magic != OSVGPU_WDDM_COMMAND_MAGIC || copy.size != sizeof(copy) ||
        (copy.operation != OSVGPU_WDDM_COMMAND_COPY_BUFFER &&
         copy.operation != OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR) ||
        allocation_list[0].WriteOperation || !allocation_list[1].WriteOperation ||
        !source || source >= max_allocations || !allocations[source].backing ||
        !destination || destination >= max_allocations || !allocations[destination].backing ||
        ((copy.operation == OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR) !=
            (allocations[source].optimal || allocations[destination].optimal)) ||
        // 65472 is the largest packet this ICD sends.
        !copy.bytes || copy.bytes > 65472 ||
        copy.source_offset > allocations[source].bytes ||
        copy.bytes > allocations[source].bytes - copy.source_offset ||
        copy.destination_offset > allocations[destination].bytes ||
        copy.bytes > allocations[destination].bytes - copy.destination_offset) {
        ++rejected_renders;
        return STATUS_INVALID_PARAMETER;
    }
    const unsigned char *from = allocations[source].backing + copy.source_offset;
    unsigned char *to = allocations[destination].backing + copy.destination_offset;
    if (from < to + copy.bytes && to < from + copy.bytes) {
        ++rejected_renders;
        return STATUS_INVALID_PARAMETER;
    }
    std::memcpy(to, from, copy.bytes);
    for (const UINT offset : {copy.source_offset, copy.destination_offset}) {
        const UINT x = offset % 64;
        if ((offset - x) % 128 || ((x + copy.bytes + 63) / 64 * 64) % 128) {
            ++unaligned_packets;
            break;
        }
    }
    args->pNewCommandBuffer = command_buffer;
    args->NewCommandBufferSize = sizeof(command_buffer);
    args->pNewAllocationList = allocation_list;
    args->NewAllocationListSize = ARRAYSIZE(allocation_list);
    return STATUS_SUCCESS;
}

[[maybe_unused]] static NTSTATUS APIENTRY set_priority(const D3DKMT_SETALLOCATIONPRIORITY *args)
{
    if (args->hDevice != 0x22 || args->hResource || args->AllocationCount != 1 ||
        !args->phAllocationList || !args->pPriorities) return STATUS_INVALID_PARAMETER;
    const D3DKMT_HANDLE handle = args->phAllocationList[0];
    if (!handle || handle >= max_allocations || !allocations[handle].backing)
        return STATUS_INVALID_HANDLE;
    allocation_priority[handle] = args->pPriorities[0];
    ++priority_sets;
    return STATUS_SUCCESS;
}
[[maybe_unused]] static NTSTATUS APIENTRY get_priority(const D3DKMT_GETALLOCATIONPRIORITY *args)
{
    if (args->hDevice != 0x22 || args->hResource || args->AllocationCount != 1 ||
        !args->phAllocationList || !args->pPriorities) return STATUS_INVALID_PARAMETER;
    const D3DKMT_HANDLE handle = args->phAllocationList[0];
    if (!handle || handle >= max_allocations || !allocations[handle].backing)
        return STATUS_INVALID_HANDLE;
    args->pPriorities[0] = allocation_priority[handle];
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{ return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
[[maybe_unused]] static NTSTATUS APIENTRY lock(D3DKMT_LOCK *args)
{
    if (!readable_locks) return STATUS_NOT_SUPPORTED;
    const D3DKMT_HANDLE handle = args->hAllocation;
    if (!handle || handle >= max_allocations || !allocations[handle].backing)
        return STATUS_INVALID_HANDLE;
    args->pData = allocations[handle].backing;
    ++locks;
    return STATUS_SUCCESS;
}
[[maybe_unused]] static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *)
{
    if (!readable_locks) return STATUS_NOT_SUPPORTED;
    ++unlocks;
    return STATUS_SUCCESS;
}

static bool adapter_at(void *, uint32_t index, LUID *luid, bool *candidate, bool *failed)
{
    *failed = false;
    if (index) return false;
    *luid = {0x1234, 0};
    *candidate = true;
    return true;
}
static NTSTATUS probe(void *, LUID) { return STATUS_SUCCESS; }

} // namespace osvgpu_fake_kmt

extern const osvgpu_wddm_calls fixture_wddm_calls{
    osvgpu_fake_kmt::open_adapter, osvgpu_fake_kmt::query_adapter,
    osvgpu_fake_kmt::create_device, osvgpu_fake_kmt::create_context,
    osvgpu_fake_kmt::create_allocation, osvgpu_fake_kmt::destroy_allocation,
    osvgpu_fake_kmt::destroy_context, osvgpu_fake_kmt::destroy_device,
    osvgpu_fake_kmt::close_adapter,
#ifdef OSVGPU_TEST_GDI_PRESENT
    osvgpu_fake_kmt::present_render, osvgpu_fake_kmt::signal,
    osvgpu_fake_kmt::present_lock, osvgpu_fake_kmt::present_unlock
#else
    osvgpu_fake_kmt::render, osvgpu_fake_kmt::signal,
    osvgpu_fake_kmt::lock, osvgpu_fake_kmt::unlock
#endif
};
bool fixture_wddm_candidate(LUID) { return true; }
bool fixture_wddm_pin_module() { return true; }
