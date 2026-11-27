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
#include "../src/um/osvgpu_vulkan_wddm.hpp"

namespace osvgpu_fake_kmt {

struct allocation { unsigned char *backing; UINT bytes; };
static constexpr UINT max_allocations = 16384;
static allocation allocations[max_allocations];
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[4];
static unsigned long renders, rejected_renders, live_allocations;
// Packets outside the shapes that have passed on the released 357 miniport.
static unsigned long unaligned_packets;
// Report the SPIR-V submit and render pass features of a graphics miniport.
static bool graphics_capable;
static unsigned long attachment_allocations;
// Model a miniport that runs every byte-copy shape. Cleared with the released
// shape selection. Only an ICD that gates shapes on the capability reads it.
static bool fixed_copy = true;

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
    info->features = OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY;
    if (graphics_capable)
        info->features |= OSVGPU_UMD_FEATURE_SPIRV_SUBMIT | OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS;
#ifdef OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128
    if (fixed_copy) info->reserved |= OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128;
#endif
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
    args->AllocationListSize = 4;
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
    if ((!attachment && desc->flags != OSVGPU_UMD_RESOURCE_BUFFER) || !desc->allocation_bytes ||
        (desc->allocation_bytes & 4095u) ||
        (reinterpret_cast<uintptr_t>(info.pSystemMem) & 4095u))
        return STATUS_INVALID_PARAMETER;
    for (UINT i = 1; i < max_allocations; ++i) {
        if (allocations[i].backing) continue;
        allocations[i] = {static_cast<unsigned char *>(const_cast<void *>(info.pSystemMem)),
            desc->allocation_bytes};
        info.hAllocation = i;
        desc->gpu_virtual_address = 0x100000000ull + (uint64_t{i} << 24);
        ++live_allocations;
        if (attachment) ++attachment_allocations;
        return STATUS_SUCCESS;
    }
    return STATUS_NO_MEMORY;
}

static NTSTATUS APIENTRY destroy_allocation(const D3DKMT_DESTROYALLOCATION2 *args)
{
    if (args->AllocationCount != 1) return STATUS_INVALID_PARAMETER;
    const D3DKMT_HANDLE handle = args->phAllocationList[0];
    if (!handle || handle >= max_allocations || !allocations[handle].backing)
        return STATUS_INVALID_HANDLE;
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
    if (args->CommandLength != sizeof(copy) || args->AllocationCount != 2) {
        ++rejected_renders;
        return STATUS_INVALID_PARAMETER;
    }
    std::memcpy(&copy, command_buffer, sizeof(copy));
    const D3DKMT_HANDLE source = allocation_list[0].hAllocation;
    const D3DKMT_HANDLE destination = allocation_list[1].hAllocation;
    if (copy.magic != OSVGPU_WDDM_COMMAND_MAGIC || copy.size != sizeof(copy) ||
        copy.operation != OSVGPU_WDDM_COMMAND_COPY_BUFFER ||
        allocation_list[0].WriteOperation || !allocation_list[1].WriteOperation ||
        !source || source >= max_allocations || !allocations[source].backing ||
        !destination || destination >= max_allocations || !allocations[destination].backing ||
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
    args->NewAllocationListSize = 4;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY signal(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{ return SetEvent(args->CpuEventHandle) ? STATUS_SUCCESS : STATUS_INVALID_HANDLE; }
static NTSTATUS APIENTRY lock(D3DKMT_LOCK *) { return STATUS_NOT_SUPPORTED; }
static NTSTATUS APIENTRY unlock(const D3DKMT_UNLOCK *) { return STATUS_NOT_SUPPORTED; }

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
    osvgpu_fake_kmt::close_adapter, osvgpu_fake_kmt::render, osvgpu_fake_kmt::signal,
    osvgpu_fake_kmt::lock, osvgpu_fake_kmt::unlock
};
bool fixture_wddm_candidate(LUID) { return true; }
bool fixture_wddm_pin_module() { return true; }
