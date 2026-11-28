// SPDX-License-Identifier: MIT
// Minimal KMT stand-in for offline replays of the OSVGPU_WDDM_FIXTURE ICD.
// Render checks the packet's shape and allocation roles as the miniport's
// Render DDI does, then hands it to vulkan_fake_miniport.c, which runs this
// tree's 2D encoder (or the geometry of 2026.11.27.357, released_miniport) and
// performs the copy on the allocations' system backing. Link that C file and
// src/wire.c. Include from exactly one translation unit.
#pragma once
#define WIN32_NO_STATUS
#include <windows.h>
#include <dxgi1_2.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <cstdint>
#include <cstring>
#include "../src/um/osvgpu_vulkan_wddm.hpp"
#include "vulkan_fake_miniport.h"

namespace osvgpu_fake_kmt {

struct allocation { unsigned char *backing; UINT bytes; };
static constexpr UINT max_allocations = 16384;
static allocation allocations[max_allocations];
static unsigned char command_buffer[4096];
static D3DDDI_ALLOCATIONLIST allocation_list[4];
static unsigned long renders, rejected_renders, live_allocations;
static unsigned long faults, two_rectangle_packets;
static UINT largest_packet;
/* Behave like miniport 2026.11.27.357 instead of this tree's. */
static bool released_miniport;
/* Report the graphics queue capability. Only copies are executed. */
static bool graphics_miniport;
/* Report the compute queue capability. Only copies are executed. */
static bool compute_miniport;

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
        (graphics_miniport ? OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS : 0u);
    info->reserved = (released_miniport ? 0 : OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128) |
        (compute_miniport ? OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE : 0u);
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

static uint64_t gpu_address(UINT handle)
{ return 0x100000000ull + (uint64_t{handle} << 24); }

static NTSTATUS APIENTRY create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    if (args->NumAllocations != 1 || !args->pAllocationInfo) return STATUS_INVALID_PARAMETER;
    auto &info = args->pAllocationInfo[0];
    auto *desc = static_cast<osvgpu_umd_resource_desc *>(
        const_cast<void *>(info.pPrivateDriverData));
    if (!desc || info.PrivateDriverDataSize != sizeof(*desc) || !info.pSystemMem ||
        desc->flags != OSVGPU_UMD_RESOURCE_BUFFER || !desc->allocation_bytes ||
        (desc->allocation_bytes & 4095u) ||
        (reinterpret_cast<uintptr_t>(info.pSystemMem) & 4095u))
        return STATUS_INVALID_PARAMETER;
    for (UINT i = 1; i < max_allocations; ++i) {
        if (allocations[i].backing) continue;
        allocations[i] = {static_cast<unsigned char *>(const_cast<void *>(info.pSystemMem)),
            desc->allocation_bytes};
        info.hAllocation = i;
        desc->gpu_virtual_address = gpu_address(i);
        ++live_allocations;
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
        !destination || destination >= max_allocations || !allocations[destination].backing) {
        ++rejected_renders;
        return STATUS_INVALID_PARAMETER;
    }
    if (copy.bytes > largest_packet) largest_packet = copy.bytes;
    const osvgpu_fake_buffer from{allocations[source].backing,
        gpu_address(source), allocations[source].bytes};
    const osvgpu_fake_buffer to{allocations[destination].backing,
        gpu_address(destination), allocations[destination].bytes};
    uint32_t rectangles = 0;
    const int outcome = osvgpu_fake_copy(released_miniport, &from, &to, copy.source_offset,
        copy.destination_offset, copy.bytes, &rectangles);
    if (outcome == OSVGPU_FAKE_COPY_FAULT) {
        ++faults;
        return STATUS_DEVICE_REMOVED;
    }
    if (outcome != OSVGPU_FAKE_COPY_DONE) {
        ++rejected_renders;
        return STATUS_INVALID_PARAMETER;
    }
    if (rectangles > 1) ++two_rectangle_packets;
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
