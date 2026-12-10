// SPDX-License-Identifier: MIT
#pragma once

#include <d3dkmthk.h>
#include <cwchar>
#include <cstring>

#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/wddm_compute_tiled_profile.h"
#include "osvgpu/wddm_compute_general_protocol.h"

#ifndef OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE
#define OSVGPU_INTERNAL_VULKAN_COMPUTE_STORAGE 0
#endif
#include "osvgpu/shader.h"

struct osvgpu_vulkan_discovery_backend {
    void *context;
    bool (*adapter_at)(void *, uint32_t, LUID *, bool *, bool *);
    NTSTATUS (*probe)(void *, LUID);
    // Optional stable identity source. The LUID remains a separate runtime
    // identifier and must never be used to synthesize either UUID.
    bool (*identity)(void *, LUID, unsigned char device_uuid[16],
        unsigned char driver_uuid[16]);
};

struct osvgpu_wddm_calls {
    decltype(&D3DKMTOpenAdapterFromLuid) open_adapter;
    decltype(&D3DKMTQueryAdapterInfo) query_adapter;
    decltype(&D3DKMTCreateDevice) create_device;
    decltype(&D3DKMTCreateContext) create_context;
    decltype(&D3DKMTCreateAllocation) create_allocation;
    decltype(&D3DKMTDestroyAllocation2) destroy_allocation;
    decltype(&D3DKMTDestroyContext) destroy_context;
    decltype(&D3DKMTDestroyDevice) destroy_device;
    decltype(&D3DKMTCloseAdapter) close_adapter;
    decltype(&D3DKMTRender) render;
    decltype(&D3DKMTSignalSynchronizationObjectFromGpu2) signal;
    decltype(&D3DKMTLock) lock;
    decltype(&D3DKMTUnlock) unlock;
    decltype(&D3DKMTEscape) escape = nullptr;
};

/* WDDM 2.x residency. DxgKrnl rejects D3DKMTRender with STATUS_UNSUCCESSFUL,
 * before the miniport's Render callback, when the allocation list names an
 * allocation that holds no residency reference. The Direct3D driver takes
 * that reference through the runtime's MakeResident callback; a client that
 * calls the KMT entry points itself has to do the same. These wrappers keep
 * one paging queue per KMT device and give every allocation its reference
 * as part of creation, so callers of the table see the pre-2.0 contract. */
struct osvgpu_kmt_paging_slot {
    D3DKMT_HANDLE device, queue, sync;
};
static inline SRWLOCK osvgpu_kmt_paging_lock = SRWLOCK_INIT;
static inline osvgpu_kmt_paging_slot osvgpu_kmt_paging_slots[16]{};

static inline NTSTATUS osvgpu_kmt_paging_queue(D3DKMT_HANDLE device,
    D3DKMT_HANDLE &queue, D3DKMT_HANDLE &sync)
{
    NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
    osvgpu_kmt_paging_slot *free_slot = nullptr;
    AcquireSRWLockExclusive(&osvgpu_kmt_paging_lock);
    for (auto &slot : osvgpu_kmt_paging_slots) {
        if (slot.device == device) {
            queue = slot.queue;
            sync = slot.sync;
            ReleaseSRWLockExclusive(&osvgpu_kmt_paging_lock);
            return STATUS_SUCCESS;
        }
        if (!slot.device && !free_slot)
            free_slot = &slot;
    }
    if (free_slot) {
        D3DKMT_CREATEPAGINGQUEUE create{};
        create.hDevice = device;
        create.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        status = D3DKMTCreatePagingQueue(&create);
        if (status >= 0 && (!create.hPagingQueue || !create.hSyncObject)) {
            if (create.hPagingQueue) {
                D3DDDI_DESTROYPAGINGQUEUE destroy{create.hPagingQueue};
                (void)!D3DKMTDestroyPagingQueue(&destroy);
            }
            status = STATUS_INVALID_HANDLE;
        }
        if (status >= 0) {
            *free_slot = {device, create.hPagingQueue, create.hSyncObject};
            queue = create.hPagingQueue;
            sync = create.hSyncObject;
            status = STATUS_SUCCESS;
        }
    }
    ReleaseSRWLockExclusive(&osvgpu_kmt_paging_lock);
    return status;
}

static inline NTSTATUS osvgpu_kmt_make_resident(D3DKMT_HANDLE device,
    D3DKMT_HANDLE allocation)
{
    D3DKMT_HANDLE queue = 0, sync = 0;
    NTSTATUS status = osvgpu_kmt_paging_queue(device, queue, sync);
    if (status < 0)
        return status;
    D3DDDI_MAKERESIDENT resident{};
    resident.hPagingQueue = queue;
    resident.NumAllocations = 1;
    resident.AllocationList = &allocation;
    status = D3DKMTMakeResident(&resident);
    if (status < 0)
        return status;
    if (resident.NumAllocations != 1)
        return STATUS_NO_MEMORY;
    if (status != STATUS_PENDING && !resident.PagingFenceValue)
        return STATUS_SUCCESS;
    /* The reference exists from here on. Wait for the paging work before the
     * allocation can appear in a submitted allocation list. */
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait{};
    wait.hDevice = device;
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &sync;
    wait.FenceValueArray = &resident.PagingFenceValue;
    status = D3DKMTWaitForSynchronizationObjectFromCpu(&wait);
    if (status < 0) {
        D3DKMT_EVICT evict{};
        evict.hDevice = device;
        evict.NumAllocations = 1;
        evict.AllocationList = &allocation;
        (void)!D3DKMTEvict(&evict);
        return status;
    }
    return STATUS_SUCCESS;
}

static inline NTSTATUS APIENTRY osvgpu_kmt_create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    NTSTATUS status = D3DKMTCreateAllocation(args);
    if (status < 0 || !args || !args->pAllocationInfo)
        return status;
    for (UINT i = 0; i < args->NumAllocations && status >= 0; ++i)
        if (args->pAllocationInfo[i].hAllocation)
            status = osvgpu_kmt_make_resident(args->hDevice, args->pAllocationInfo[i].hAllocation);
    if (status >= 0)
        return status;
    /* Nothing may reference an allocation without residency. Hand back a
     * handle only if the kernel refuses to destroy it, so the owner retries. */
    for (UINT i = 0; i < args->NumAllocations; ++i) {
        D3DKMT_HANDLE handle = args->pAllocationInfo[i].hAllocation;
        if (!handle)
            continue;
        D3DKMT_DESTROYALLOCATION2 destroy{};
        destroy.hDevice = args->hDevice;
        destroy.phAllocationList = &handle;
        destroy.AllocationCount = 1;
        destroy.Flags.SynchronousDestroy = 1;
        const NTSTATUS destroyed = D3DKMTDestroyAllocation2(&destroy);
        if (destroyed == STATUS_SUCCESS || destroyed == static_cast<NTSTATUS>(STATUS_INVALID_HANDLE))
            args->pAllocationInfo[i].hAllocation = 0;
    }
    return status;
}

static inline NTSTATUS APIENTRY osvgpu_kmt_destroy_allocation(CONST D3DKMT_DESTROYALLOCATION2 *args)
{
    /* Drop the creation-time residency reference first, as the Direct3D
     * driver does. A repeated call after a failed destroy finds no reference
     * and the eviction status carries no information for the caller. */
    if (args && args->phAllocationList && args->AllocationCount) {
        D3DKMT_EVICT evict{};
        evict.hDevice = args->hDevice;
        evict.NumAllocations = args->AllocationCount;
        evict.AllocationList = args->phAllocationList;
        (void)!D3DKMTEvict(&evict);
    }
    return D3DKMTDestroyAllocation2(args);
}

static inline NTSTATUS APIENTRY osvgpu_kmt_destroy_device(CONST D3DKMT_DESTROYDEVICE *args)
{
    if (args) {
        D3DKMT_HANDLE queue = 0;
        AcquireSRWLockExclusive(&osvgpu_kmt_paging_lock);
        for (auto &slot : osvgpu_kmt_paging_slots)
            if (slot.device == args->hDevice) {
                queue = slot.queue;
                slot = {};
            }
        ReleaseSRWLockExclusive(&osvgpu_kmt_paging_lock);
        if (queue) {
            D3DDDI_DESTROYPAGINGQUEUE destroy{queue};
            (void)!D3DKMTDestroyPagingQueue(&destroy);
        }
    }
    return D3DKMTDestroyDevice(args);
}

static inline bool osvgpu_wddm_candidate(const DXGI_ADAPTER_DESC1 &desc, LUID luid)
{
    return desc.AdapterLuid.LowPart == luid.LowPart &&
           desc.AdapterLuid.HighPart == luid.HighPart &&
           desc.VendorId == 0x10de && desc.DeviceId == 0x26b1 &&
           desc.SubSysId == 0x170e10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
           std::wcsstr(desc.Description, L"Open Source vGPU");
}

static constexpr UINT osvgpu_probe_buffer_bytes = OSVGPU_VULKAN_COPY_PAGE_BYTES;
static constexpr UINT osvgpu_wddm_max_buffer_bytes = 16u * 1024u * 1024u;

static inline NTSTATUS osvgpu_create_probe_buffer(D3DKMT_HANDLE device, void *backing,
    D3DKMT_HANDLE &handle, bool &owned, const osvgpu_wddm_calls &calls)
{
    osvgpu_umd_resource_desc desc{};
    desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    desc.size = sizeof(desc);
    desc.width = osvgpu_probe_buffer_bytes;
    desc.height = 1;
    desc.pitch = osvgpu_probe_buffer_bytes;
    desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    desc.allocation_bytes = osvgpu_probe_buffer_bytes;
    desc.user_address = reinterpret_cast<ULONG_PTR>(backing);

    D3DDDI_ALLOCATIONINFO info{};
    info.pSystemMem = backing;
    info.pPrivateDriverData = &desc;
    info.PrivateDriverDataSize = sizeof(desc);

    D3DKMT_CREATEALLOCATION create{};
    create.hDevice = device;
    create.NumAllocations = 1;
    create.pAllocationInfo = &info;
    const NTSTATUS status = calls.create_allocation(&create);
    if (status < 0)
        return status;
    owned = true;
    handle = info.hAllocation;
    return handle ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}

/* The logical dimensions used by Render can differ from the pinned byte extent. */
static inline NTSTATUS osvgpu_create_wddm_linear_allocation(D3DKMT_HANDLE device,
    void *backing, osvgpu_umd_resource_desc desc, D3DKMT_HANDLE &handle, bool &owned,
    const osvgpu_wddm_calls &calls, uint64_t *gpu_virtual_address = nullptr)
{
    handle = 0;
    owned = false;
    if (gpu_virtual_address) *gpu_virtual_address = 0;
    if (!device || !backing || !desc.width || !desc.height || !desc.pitch ||
        (desc.allocation_bytes & 4095u) ||
        (reinterpret_cast<ULONG_PTR>(backing) & 4095u) ||
        // Only a miniport with the matching feature bits admits the large sizes:
        // buffers (large backing) and linear RGBA8 colour targets (large render).
        desc.allocation_bytes > (desc.flags == OSVGPU_UMD_RESOURCE_BUFFER ?
            OSVGPU_FULL_CUBE_MAX_BYTES :
            !desc.flags && desc.format == OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ?
            OSVGPU_LARGE_IMAGE_MAX_BYTES : osvgpu_wddm_max_buffer_bytes) ||
        static_cast<uint64_t>(desc.pitch) * desc.height > desc.allocation_bytes)
        return STATUS_INVALID_PARAMETER;
    desc.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    if (!desc.version) desc.version = OSVGPU_UMD_RESOURCE_VERSION;
    desc.size = sizeof(desc);
    desc.user_address = reinterpret_cast<ULONG_PTR>(backing);

    D3DDDI_ALLOCATIONINFO info{};
    info.pSystemMem = backing;
    info.pPrivateDriverData = &desc;
    info.PrivateDriverDataSize = sizeof(desc);

    D3DKMT_CREATEALLOCATION create{};
    create.hDevice = device;
    create.NumAllocations = 1;
    create.pAllocationInfo = &info;
    const NTSTATUS status = calls.create_allocation(&create);
    if (info.hAllocation) {
        handle = info.hAllocation;
        owned = true;
    }
    if (status < 0)
        return status;
    if (!owned) return STATUS_INVALID_HANDLE;
    if (gpu_virtual_address) *gpu_virtual_address = desc.gpu_virtual_address;
    return STATUS_SUCCESS;
}

static inline NTSTATUS osvgpu_create_wddm_buffer(D3DKMT_HANDLE device, void *backing,
    UINT bytes, D3DKMT_HANDLE &handle, bool &owned, const osvgpu_wddm_calls &calls,
    uint64_t *gpu_virtual_address = nullptr, UINT logical_bytes = 0)
{
    if (logical_bytes > bytes) return STATUS_INVALID_PARAMETER;
    osvgpu_umd_resource_desc desc{};
    desc.width = logical_bytes ? logical_bytes : bytes;
    desc.height = 1;
    desc.pitch = bytes;
    desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    desc.allocation_bytes = bytes;
    return osvgpu_create_wddm_linear_allocation(device, backing, desc, handle, owned,
        calls, gpu_virtual_address);
}

// With bit 7, each descriptor row covers one plane of a linear array.
static inline NTSTATUS osvgpu_create_wddm_array_buffer(D3DKMT_HANDLE device,
    void *backing, UINT bytes, UINT plane_pitch, UINT layers,
    D3DKMT_HANDLE &handle, bool &owned, const osvgpu_wddm_calls &calls)
{
    osvgpu_umd_resource_desc desc{};
    desc.width = plane_pitch;
    desc.height = layers;
    desc.pitch = plane_pitch;
    desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    desc.allocation_bytes = bytes;
    return osvgpu_create_wddm_linear_allocation(device, backing, desc, handle, owned, calls);
}

/* Use the same pitch for the descriptor, Vulkan memory requirements and row copies. */
struct osvgpu_wddm_rgba8_layout {
    UINT pitch, bytes;
};

static inline osvgpu_wddm_rgba8_layout osvgpu_wddm_rgba8_attachment_layout(
    UINT width, UINT height, UINT byte_limit = osvgpu_wddm_max_buffer_bytes)
{
    if (!width || !height) return {};
    const uint64_t pitch = (uint64_t{width} * 4 + OSVGPU_UMD_ROW_ALIGNMENT - 1) &
        ~uint64_t{OSVGPU_UMD_ROW_ALIGNMENT - 1};
    if (pitch > byte_limit / height) return {};
    const uint64_t bytes = (pitch * height + 4095u) & ~uint64_t{4095};
    return {static_cast<UINT>(pitch), static_cast<UINT>(bytes)};
}

static inline NTSTATUS osvgpu_create_wddm_rgba8_attachment(D3DKMT_HANDLE device,
    void *backing, UINT backing_bytes, UINT width, UINT height, D3DKMT_HANDLE &handle,
    bool &owned, const osvgpu_wddm_calls &calls)
{
    // backing_bytes bounds the size; the caller sizes it for what the adapter admits.
    const auto layout = osvgpu_wddm_rgba8_attachment_layout(width, height,
        OSVGPU_LARGE_IMAGE_MAX_BYTES);
    osvgpu_umd_resource_desc desc{};
    desc.width = width;
    desc.height = height;
    desc.pitch = layout.pitch;
    desc.format = OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM;
    desc.allocation_bytes = layout.bytes <= backing_bytes ? layout.bytes : 0;
    return osvgpu_create_wddm_linear_allocation(device, backing, desc, handle, owned, calls);
}

/* Backing must already contain the SPH and native code. The production KMT
 * callbacks take residency during creation. On failure the caller still owns
 * any returned handle and must retain its backing until destruction completes. */
static inline NTSTATUS osvgpu_create_wddm_shader_image(D3DKMT_HANDLE device,
    void *backing, UINT backing_bytes, UINT code_bytes, D3DKMT_HANDLE &handle,
    bool &owned, const osvgpu_wddm_calls &calls)
{
    const uint64_t image_bytes = uint64_t{OSVGPU_SHADER_HEADER_BYTES} + code_bytes;
    osvgpu_umd_resource_desc desc{};
    if (osvgpu_shader_code_is_framed(code_bytes) && image_bytes <= osvgpu_wddm_max_buffer_bytes) {
        const auto bytes = static_cast<UINT>((image_bytes + 4095u) & ~uint64_t{4095});
        desc.width = desc.pitch = static_cast<UINT>(image_bytes);
        desc.allocation_bytes = bytes <= backing_bytes ? bytes : 0;
    }
    desc.height = 1;
    desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    return osvgpu_create_wddm_linear_allocation(device, backing, desc, handle, owned, calls);
}

static inline NTSTATUS osvgpu_destroy_wddm_buffer(D3DKMT_HANDLE device,
    D3DKMT_HANDLE allocation, const osvgpu_wddm_calls &calls)
{
    if (!device || !allocation)
        return STATUS_INVALID_PARAMETER;
    D3DKMT_DESTROYALLOCATION2 destroy{};
    destroy.hDevice = device;
    destroy.phAllocationList = &allocation;
    destroy.AllocationCount = 1;
    destroy.Flags.SynchronousDestroy = 1;
    return calls.destroy_allocation(&destroy);
}

static inline void osvgpu_record_cleanup(NTSTATUS &status, NTSTATUS cleanup)
{
    if (status >= 0 && cleanup < 0)
        status = cleanup;
}

struct osvgpu_wddm_probe_state {
    struct buffer {
        void *backing;
        D3DKMT_HANDLE allocation;
        bool owned;
    } buffers[2];
    D3DKMT_HANDLE adapter;
    D3DKMT_HANDLE device;
    D3DKMT_HANDLE context;
    void *command_buffer;
    UINT command_buffer_bytes;
    D3DDDI_ALLOCATIONLIST *allocation_list;
    UINT allocation_list_size;
    bool destination_locked;
    bool spirv_submit, spirv_render_pass, spirv_extended, spirv_indexed;
    bool optimal_mip_chains;
    bool large_image_backing, spirv_spatial_textures, full_cube_backing;
    bool large_render_target;
    bool optimal_color_copy, optimal_color_blit, optimal_color_formats, optimal_color_sampled;
    uint32_t optimal_color_target_bits;
    bool vertex_index_draw, sampled_d16;
    bool copy_pitch128, spirv_attachment_work, spirv_graphics_uniform, spirv_depth_draw;
    bool spirv_depth_uniform_draw, spirv_depth_bias;
    bool spirv_compute_store, spirv_compute_grid, spirv_compute_static_store, spirv_compute_tiles;
    bool spirv_compute_subgroup;
    bool isolated_general_compute, general_dispatch_base, process_bound;
    bool spirv_compute_storage_image, spirv_compute_image_atomics;
    bool d16_upload, d16_readback, d16_msaa4, d24s8;
    bool rgba8_msaa4;
    bool occlusion;
    bool timestamp; // OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP
    // Held while one packet is built, submitted and waited for. A device
    // command such as calibration may submit while another thread executes a
    // queue submission on the same context.
    SRWLOCK packet_lock;
    D3DKMT_HANDLE occlusion_allocation;
    const void *occlusion_report;
    uint64_t occlusion_samples;
    bool spirv_raster_state, spirv_output_state, spirv_instancing, spirv_depth_instancing;
    bool spirv_sampled, expanded_sampled, float_sampled, integer_sampled, packed_float_sampled;

    bool pending() const
    {
        return adapter || device || context || buffers[0].backing || buffers[1].backing;
    }
};

static inline NTSTATUS osvgpu_cleanup_wddm_probe(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls)
{
    NTSTATUS status = STATUS_SUCCESS;
    if (state.destination_locked) {
        const D3DKMT_UNLOCK unlock{state.device, 1, &state.buffers[1].allocation};
        status = calls.unlock(&unlock);
        if (status != STATUS_SUCCESS)
            return status;
        state.destination_locked = false;
    }
    for (UINT i = 2; i > 0; --i) {
        auto &buffer = state.buffers[i - 1];
        if (buffer.owned) {
            NTSTATUS cleanup = STATUS_INVALID_HANDLE;
            if (buffer.allocation) {
                D3DKMT_DESTROYALLOCATION2 destroy{};
                destroy.hDevice = state.device;
                destroy.phAllocationList = &buffer.allocation;
                destroy.AllocationCount = 1;
                // KMT must finish reclaiming the allocation before we release its backing.
                destroy.Flags.SynchronousDestroy = 1;
                cleanup = calls.destroy_allocation(&destroy);
            }
            osvgpu_record_cleanup(status, cleanup);
            if (cleanup == STATUS_INVALID_HANDLE) {
                // Release is unconfirmed. Leave the page committed for the process lifetime
                // and remove the terminal token and its backing from the retry state.
                buffer = {};
                continue;
            }
            if (cleanup != STATUS_SUCCESS)
                continue;
            buffer.allocation = 0;
            buffer.owned = false;
        }
        if (buffer.backing) {
            if (VirtualFree(buffer.backing, 0, MEM_RELEASE))
                buffer.backing = nullptr;
            else
                osvgpu_record_cleanup(status, STATUS_UNSUCCESSFUL);
        }
    }
    if (state.context) {
        const D3DKMT_DESTROYCONTEXT destroy{state.context};
        const NTSTATUS cleanup = calls.destroy_context(&destroy);
        osvgpu_record_cleanup(status, cleanup);
        if (cleanup == STATUS_SUCCESS || cleanup == STATUS_INVALID_HANDLE) {
            state.context = 0;
            state.command_buffer = nullptr;
            state.command_buffer_bytes = 0;
            state.allocation_list = nullptr;
            state.allocation_list_size = 0;
        }
    }
    // Preserve the parent handles needed to retry live children.
    if (state.device && !state.context && !state.buffers[0].owned && !state.buffers[1].owned) {
        const D3DKMT_DESTROYDEVICE destroy{state.device};
        const NTSTATUS cleanup = calls.destroy_device(&destroy);
        osvgpu_record_cleanup(status, cleanup);
        if (cleanup == STATUS_SUCCESS || cleanup == STATUS_INVALID_HANDLE)
            state.device = 0;
    }
    if (state.adapter && !state.device) {
        const D3DKMT_CLOSEADAPTER close{state.adapter};
        const NTSTATUS cleanup = calls.close_adapter(&close);
        osvgpu_record_cleanup(status, cleanup);
        if (cleanup == STATUS_SUCCESS || cleanup == STATUS_INVALID_HANDLE)
            state.adapter = 0;
    }
    if (status == STATUS_SUCCESS && state.pending())
        return STATUS_UNSUCCESSFUL;
    return status;
}

static inline unsigned char osvgpu_probe_pattern(UINT index)
{
    return static_cast<unsigned char>(index ^ (index >> 4) ^ (index >> 8));
}

/* Submit one bounded transfer and retain Render's replacement views before
 * signaling. This helper never interprets the CPU-visible destination. */
static inline NTSTATUS osvgpu_submit_wddm_copy(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, UINT source_offset,
    UINT destination_offset, UINT bytes)
{
    if (!bytes || source_offset > osvgpu_probe_buffer_bytes ||
        destination_offset > osvgpu_probe_buffer_bytes ||
        bytes > osvgpu_probe_buffer_bytes - source_offset ||
        bytes > osvgpu_probe_buffer_bytes - destination_offset)
        return STATUS_INVALID_PARAMETER;
    const osvgpu_wddm_buffer_copy copy{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(copy),
        OSVGPU_WDDM_COMMAND_COPY_BUFFER, source_offset, destination_offset, bytes
    };
    if (!state.context || !state.command_buffer || state.command_buffer_bytes < sizeof(copy) ||
        !state.allocation_list || state.allocation_list_size < 2)
        return STATUS_NOT_SUPPORTED;
    if (state.buffers[0].allocation == state.buffers[1].allocation)
        return STATUS_INVALID_HANDLE;

    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event)
        return STATUS_UNSUCCESSFUL;
    std::memcpy(state.command_buffer, &copy, sizeof(copy));
    for (UINT i = 0; i < 2; ++i) {
        auto &ref = state.allocation_list[i];
        ref = {};
        ref.hAllocation = state.buffers[i].allocation;
        ref.WriteOperation = i == 1;
    }
    D3DKMT_RENDER render{};
    render.hContext = state.context;
    render.CommandLength = sizeof(copy);
    render.AllocationCount = 2;
    render.NewCommandBufferSize = sizeof(copy);
    render.NewAllocationListSize = 2;
    NTSTATUS status = calls.render(&render);
    if (status == STATUS_SUCCESS) {
        /* These are in/out fields. The old views belong to the submitted
         * work even if signaling or readback subsequently fails. */
        state.command_buffer = render.pNewCommandBuffer;
        state.command_buffer_bytes = render.NewCommandBufferSize;
        state.allocation_list = render.pNewAllocationList;
        state.allocation_list_size = render.NewAllocationListSize;
    }
    if (status == STATUS_SUCCESS) {
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal{};
        signal.BroadcastContextCount = 1;
        signal.BroadcastContextArray = &state.context;
        signal.Flags.EnqueueCpuEvent = 1;
        signal.CpuEventHandle = event;
        status = calls.signal(&signal);
    }
    if (status == STATUS_SUCCESS) {
        const DWORD wait = WaitForSingleObject(event, 2000);
        if (wait != WAIT_OBJECT_0)
            status = wait == WAIT_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_UNSUCCESSFUL;
    }
    CloseHandle(event);
    return status;
}

/* Every replacement view must fit the largest packet allowed on this
 * context. A small submit can be followed by any other negotiated operation. */
static inline UINT osvgpu_wddm_legacy_command_capacity(const osvgpu_wddm_probe_state &state)
{
    constexpr UINT instance_bytes = sizeof(osvgpu_wddm_spirv_instance_draw);
    constexpr UINT output_bytes = sizeof(osvgpu_wddm_spirv_output_draw);
    constexpr UINT max_draw_bytes = instance_bytes > output_bytes ? instance_bytes : output_bytes;
    constexpr UINT depth_instance_bytes = sizeof(osvgpu_wddm_spirv_depth_instance_draw);
    constexpr UINT widest_bytes = depth_instance_bytes > max_draw_bytes ?
        depth_instance_bytes : max_draw_bytes;
    constexpr UINT sampled_bytes = sizeof(osvgpu_wddm_spirv_sampled_draw);
    static_assert(sampled_bytes >= widest_bytes, "sampled command capacity");
    if (state.occlusion) return (state.spirv_sampled ? sampled_bytes :
        state.spirv_depth_instancing ? widest_bytes : max_draw_bytes) +
        OSVGPU_OCCLUSION_HEADER_BYTES;
    if (state.spirv_sampled) return sampled_bytes;
    if (state.spirv_depth_instancing) return widest_bytes;
    if (state.spirv_instancing) return max_draw_bytes;
    if (state.spirv_output_state) return output_bytes;
    if (state.spirv_raster_state) return sizeof(osvgpu_wddm_spirv_raster_draw);
    if (state.spirv_graphics_uniform) return sizeof(osvgpu_wddm_spirv_uniform_draw);
    static_assert(sizeof(osvgpu_wddm_spirv_depth_bias_draw) >=
        sizeof(osvgpu_wddm_spirv_indexed_pass), "depth bias command capacity");
    if (state.spirv_depth_bias) return sizeof(osvgpu_wddm_spirv_depth_bias_draw);
    if (state.spirv_indexed || state.spirv_attachment_work) return sizeof(osvgpu_wddm_spirv_indexed_pass);
    if (state.spirv_extended) return sizeof(osvgpu_wddm_spirv_render_pass);
    if (state.spirv_render_pass) return sizeof(osvgpu_wddm_spirv_legacy_pass);
    if (state.spirv_submit) return sizeof(osvgpu_wddm_spirv_draw);
    if (state.spirv_compute_tiles) return sizeof(osvgpu_wddm_compute_tile);
    if (state.spirv_compute_store) return sizeof(osvgpu_wddm_compute_prepare);
    return sizeof(osvgpu_wddm_buffer_copy);
}

static inline UINT osvgpu_wddm_legacy_reference_capacity(const osvgpu_wddm_probe_state &state)
{
    static_assert(OSVGPU_SPIRV_SAMPLED_MAX_REFS >= OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS &&
        OSVGPU_SPIRV_SAMPLED_MAX_REFS >= OSVGPU_SPIRV_INSTANCE_MAX_REFS &&
        OSVGPU_SPIRV_SAMPLED_MAX_REFS >= OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS,
        "sampled reference capacity");
    if (state.spirv_sampled) return OSVGPU_SPIRV_SAMPLED_MAX_REFS + state.occlusion;
    if (state.spirv_depth_instancing) return OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS + state.occlusion;
    if (state.occlusion) return OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS + 1;
    if (state.spirv_depth_uniform_draw) return OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS;
    if (state.spirv_instancing) return OSVGPU_SPIRV_INSTANCE_MAX_REFS;
    if (state.spirv_graphics_uniform) return OSVGPU_SPIRV_UNIFORM_MAX_REFS;
    if (state.spirv_depth_draw) return 6;
    if (state.spirv_indexed) return 5;
    return state.spirv_render_pass || state.spirv_submit ? 4 : 2;
}

#ifdef OSVGPU_TRIAL_IDLE_FAULTS
#include "vulkan/idle_faults_trial.inc"
#endif

static inline bool osvgpu_wddm_can_submit_general_compute(const osvgpu_wddm_probe_state &state)
{
    return state.isolated_general_compute ||
        state.spirv_compute_storage_image || state.spirv_compute_image_atomics;
}

static inline UINT osvgpu_wddm_command_capacity(const osvgpu_wddm_probe_state &state)
{
    const UINT legacy = osvgpu_wddm_legacy_command_capacity(state);
    const UINT general = state.general_dispatch_base ? sizeof(osvgpu_wddm_compute_general) :
        OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES;
    return osvgpu_wddm_can_submit_general_compute(state) && general > legacy ? general : legacy;
}

static inline UINT osvgpu_wddm_reference_capacity(const osvgpu_wddm_probe_state &state)
{
    const UINT legacy = osvgpu_wddm_legacy_reference_capacity(state);
    const UINT general = OSVGPU_SPIRV_COMPUTE_STORAGE_SLOTS + 1;
    return osvgpu_wddm_can_submit_general_compute(state) && general > legacy ? general : legacy;
}

/* The caller retains resident allocations and the context through retirement.
 * If submission or completion fails, do not assume the packet was discarded. */
static inline NTSTATUS osvgpu_submit_wddm_packet_mask(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, const void *packet, UINT bytes,
    const D3DKMT_HANDLE *allocations, UINT count, uint64_t write_mask)
{
    struct packet_guard {
        SRWLOCK *lock;
        explicit packet_guard(SRWLOCK &value) : lock(&value) { AcquireSRWLockExclusive(lock); }
        ~packet_guard() { ReleaseSRWLockExclusive(lock); }
    } guard(state.packet_lock);
    uint32_t header[4]{};
    if (state.occlusion_allocation && bytes >= sizeof(header))
        std::memcpy(header, packet, sizeof(header));
    const bool report = header[0] == OSVGPU_WDDM_COMMAND_MAGIC &&
        header[3] != OSVGPU_WDDM_COMMAND_TIMESTAMP &&
        header[3] != OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR &&
        header[3] != OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT &&
        header[3] != OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL;
    const UINT packet_bytes = bytes + (report ? sizeof(header) : 0);
    const UINT refs = count + report;
    if (!state.context || !state.command_buffer || state.command_buffer_bytes < packet_bytes ||
        !state.allocation_list || state.allocation_list_size < refs)
        return STATUS_NOT_SUPPORTED;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event)
        return STATUS_UNSUCCESSFUL;
    auto *destination = static_cast<unsigned char *>(state.command_buffer);
    if (report) {
        header[2] = packet_bytes;
        header[3] = OSVGPU_WDDM_COMMAND_OCCLUSION_DRAW;
        std::memcpy(destination, header, sizeof(header));
        destination += sizeof(header);
        auto &ref = state.allocation_list[count];
        ref = {};
        ref.hAllocation = state.occlusion_allocation;
        ref.WriteOperation = 1;
    }
    std::memcpy(destination, packet, bytes);
    for (UINT i = 0; i < count; ++i) {
        auto &ref = state.allocation_list[i];
        ref = {};
        ref.hAllocation = allocations[i];
        ref.WriteOperation = (write_mask >> i) & 1u;
    }

    D3DKMT_RENDER render{};
    render.hContext = state.context;
    render.CommandLength = packet_bytes;
    render.AllocationCount = refs;
    const UINT command_capacity = osvgpu_wddm_command_capacity(state);
    const UINT reference_capacity = osvgpu_wddm_reference_capacity(state);
    render.NewCommandBufferSize = packet_bytes > command_capacity ? packet_bytes : command_capacity;
    render.NewAllocationListSize = refs > reference_capacity ? refs : reference_capacity;
    const UINT requested_bytes = render.NewCommandBufferSize;
    const UINT requested_count = render.NewAllocationListSize;
#ifdef OSVGPU_TRIAL_IDLE_FAULTS
    const osvgpu_idle_trial_packet trial;
    NTSTATUS status = trial.render(calls, render);
#else
    NTSTATUS status = calls.render(&render);
#endif
    if (status == STATUS_SUCCESS) {
        state.command_buffer = render.pNewCommandBuffer;
        state.command_buffer_bytes = render.NewCommandBufferSize;
        state.allocation_list = render.pNewAllocationList;
        state.allocation_list_size = render.NewAllocationListSize;
        if (!state.command_buffer || state.command_buffer_bytes < requested_bytes ||
            !state.allocation_list || state.allocation_list_size < requested_count)
            status = STATUS_INVALID_HANDLE;
    }
    if (status == STATUS_SUCCESS) {
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal{};
        signal.BroadcastContextCount = 1;
        signal.BroadcastContextArray = &state.context;
        signal.Flags.EnqueueCpuEvent = 1;
        signal.CpuEventHandle = event;
#ifdef OSVGPU_TRIAL_IDLE_FAULTS
        status = trial.signal(calls, signal, event);
#else
        status = calls.signal(&signal);
#endif
    }
    if (status == STATUS_SUCCESS) {
#ifdef OSVGPU_TRIAL_IDLE_FAULTS
        const DWORD wait = trial.wait(event);
#else
        const DWORD wait = WaitForSingleObject(event, 2000);
#endif
        if (wait != WAIT_OBJECT_0)
            status = wait == WAIT_TIMEOUT ? STATUS_IO_TIMEOUT : STATUS_UNSUCCESSFUL;
    }
    CloseHandle(event);
    if (status == STATUS_SUCCESS && report) {
        uint64_t samples = 0;
        MemoryBarrier();
        std::memcpy(&samples, state.occlusion_report, sizeof(samples));
        state.occlusion_samples += samples;
    }
    return status;
}

static inline NTSTATUS osvgpu_submit_wddm_packet(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, const void *packet, UINT bytes,
    const D3DKMT_HANDLE *allocations, UINT count, UINT write_index)
{
    return osvgpu_submit_wddm_packet_mask(state, calls, packet, bytes, allocations,
        count, uint64_t{1} << write_index);
}

/* Private resolve-source producer. The caller owns the context, the 4x
 * allocation and its backing. On an indeterminate result keep the backing
 * alive until the context is destroyed or retirement is otherwise confirmed. */
static inline NTSTATUS osvgpu_submit_wddm_rgba8_4x_clear(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, D3DKMT_HANDLE target, UINT width, UINT height,
    const uint32_t rgba[4])
{
    if (!state.spirv_render_pass || !state.spirv_attachment_work)
        return STATUS_NOT_SUPPORTED;
    osvgpu_wddm_spirv_indexed_pass packet;
    if (!target || osvgpu_init_wddm_rgba8_4x_clear(&packet, width, height, rgba))
        return STATUS_INVALID_PARAMETER;
    return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet), &target, 1, 0);
}

// Writes the GPU time to `report`, a mapped buffer of at least
// OSVGPU_TIMESTAMP_REPORT_BYTES, and returns it after the packet completed.
// `marker` (nonzero, different from the report's previous content) shows that
// this packet wrote the report that is read.
static inline NTSTATUS osvgpu_submit_wddm_timestamp(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, D3DKMT_HANDLE report, void *report_bytes,
    uint32_t marker, uint64_t *nanoseconds)
{
    if (!state.timestamp) return STATUS_NOT_SUPPORTED;
    if (!report || !report_bytes || !marker || !nanoseconds)
        return STATUS_INVALID_PARAMETER;
    const osvgpu_wddm_timestamp packet{OSVGPU_WDDM_COMMAND_MAGIC,
        OSVGPU_WDDM_COMMAND_VERSION, sizeof(osvgpu_wddm_timestamp),
        OSVGPU_WDDM_COMMAND_TIMESTAMP, marker, 0};
    auto *memory = static_cast<volatile osvgpu_timestamp_report *>(report_bytes);
    memory->marker = ~marker;
    MemoryBarrier();
    const NTSTATUS status = osvgpu_submit_wddm_packet(state, calls, &packet,
        sizeof(packet), &report, 1, 0);
    if (status != STATUS_SUCCESS) return status;
    MemoryBarrier();
    if (memory->marker != marker) return STATUS_UNSUCCESSFUL;
    *nanoseconds = memory->nanoseconds;
    return STATUS_SUCCESS;
}

static inline NTSTATUS osvgpu_submit_wddm_d16_transfer(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, osvgpu_wddm_d16_upload packet,
    D3DKMT_HANDLE source, D3DKMT_HANDLE destination, bool readback, bool resolve = false,
    bool packed = false)
{
    if (!(packed ? state.d24s8 : resolve ? state.d16_msaa4 :
            readback ? state.d16_readback : state.d16_upload))
        return STATUS_NOT_SUPPORTED;
    if (!source || !destination || source == destination) return STATUS_INVALID_HANDLE;
    packet.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet.size = sizeof(packet);
    packet.operation = readback ? OSVGPU_WDDM_COMMAND_READBACK_D16 : OSVGPU_WDDM_COMMAND_UPLOAD_D16;
    const D3DKMT_HANDLE handles[] = {source, destination};
    return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet), handles, 2, 1);
}

#include "vulkan/d16_resolve_wddm.hpp"

static inline NTSTATUS osvgpu_submit_wddm_depth_clear(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, D3DKMT_HANDLE depth, uint32_t value,
    const int32_t *bounds = nullptr)
{
    if (!state.spirv_depth_draw) return STATUS_NOT_SUPPORTED;
    if (bounds) {
        const osvgpu_wddm_spirv_depth_clear_rect packet{
            {OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(packet),
                OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT, value},
            {bounds[0], bounds[1], bounds[2], bounds[3]},
        };
        return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet), &depth, 1, 0);
    }
    const osvgpu_wddm_spirv_depth_clear packet{OSVGPU_WDDM_COMMAND_MAGIC,
        OSVGPU_WDDM_COMMAND_VERSION, sizeof(packet), OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR, value};
    return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet), &depth, 1, 0);
}

static inline NTSTATUS osvgpu_submit_wddm_depth_stencil_clear(
    osvgpu_wddm_probe_state &state, const osvgpu_wddm_calls &calls,
    D3DKMT_HANDLE depth, uint32_t value, uint32_t stencil, uint32_t aspects,
    const int32_t bounds[4])
{
    if (!state.d24s8) return STATUS_NOT_SUPPORTED;
    const osvgpu_wddm_spirv_depth_stencil_clear_rect packet{
        {{OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION, sizeof(packet),
            OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_CLEAR_RECT, value},
            {bounds[0], bounds[1], bounds[2], bounds[3]}}, stencil, aspects};
    return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet), &depth, 1, 0);
}

static inline NTSTATUS osvgpu_submit_wddm_depth_draw(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, osvgpu_wddm_spirv_depth_draw packet,
    D3DKMT_HANDLE tiled, D3DKMT_HANDLE vs, D3DKMT_HANDLE fs, D3DKMT_HANDLE vertex,
    D3DKMT_HANDLE depth, D3DKMT_HANDLE linear,
    const osvgpu_spirv_uniform_binding *uniform = nullptr,
    const D3DKMT_HANDLE *uniform_allocations = nullptr,
    osvgpu_spirv_depth_bias bias = {})
{
    if (!state.spirv_depth_draw) return STATUS_NOT_SUPPORTED;
    // Without an offset the draw keeps the packet it had before depth bias.
    const bool biased = osvgpu_spirv_depth_bias_present(&bias);
    if (biased && !state.spirv_depth_bias) return STATUS_NOT_SUPPORTED;
    packet.draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.draw.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet.draw.size = sizeof(packet);
    packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_DRAW;
    D3DKMT_HANDLE handles[OSVGPU_SPIRV_DEPTH_UNIFORM_MAX_REFS] = {tiled, vs, fs, vertex, depth};
    const uint64_t writes = 1u | (packet.depth_write << 4);
    if (!linear) {
        if (!state.d16_msaa4 || uniform || biased) return STATUS_NOT_SUPPORTED;
        return osvgpu_submit_wddm_packet_mask(state, calls, &packet, sizeof(packet),
            handles, 5, writes);
    }
    if (uniform || biased) {
        if (uniform && !state.spirv_depth_uniform_draw) return STATUS_NOT_SUPPORTED;
        packet.draw.size = sizeof(osvgpu_wddm_spirv_depth_uniform_draw);
        packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_UNIFORM_DRAW;
        if (biased) {
            packet.draw.size = sizeof(osvgpu_wddm_spirv_depth_bias_draw);
            packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_BIAS_DRAW;
        }
        osvgpu_wddm_spirv_depth_bias_draw draw{{packet, {}}, bias};
        constexpr UINT first_uniform_ref = 5;
        UINT count = first_uniform_ref;
        for (unsigned stage = 0; uniform && stage < 2; ++stage) {
            if (!uniform[stage].range) continue;
            draw.draw.uniform[stage] = uniform[stage];
            UINT ref = first_uniform_ref;
            while (ref < count && handles[ref] != uniform_allocations[stage]) ++ref;
            if (ref == count) handles[count++] = uniform_allocations[stage];
            draw.draw.uniform[stage].allocation = ref;
        }
        handles[count] = linear;
        // The unbiased packet is the prefix of the biased one.
        return osvgpu_submit_wddm_packet_mask(state, calls, &draw,
            biased ? sizeof(draw) : sizeof(draw.draw), handles,
            count + 1, writes | (1ull << count));
    }
    handles[5] = linear;
    return osvgpu_submit_wddm_packet_mask(state, calls, &packet, sizeof(packet), handles, 6,
        writes | (1u << 5));
}

static inline NTSTATUS osvgpu_submit_wddm_depth_instance_draw(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, osvgpu_wddm_spirv_depth_instance_draw packet,
    D3DKMT_HANDLE tiled, D3DKMT_HANDLE vs, D3DKMT_HANDLE fs, D3DKMT_HANDLE vertex,
    D3DKMT_HANDLE depth, D3DKMT_HANDLE linear, D3DKMT_HANDLE index,
    const osvgpu_spirv_uniform_binding *uniform,
    const D3DKMT_HANDLE *uniform_allocations, D3DKMT_HANDLE draw_ids)
{
    if (!state.spirv_depth_instancing ||
        (uniform && !state.spirv_depth_uniform_draw) ||
        (osvgpu_spirv_depth_bias_present(&packet.draw.bias) && !state.spirv_depth_bias))
        return STATUS_NOT_SUPPORTED;
    if (!!index != !!packet.index.element_bytes || (index && index == vertex) ||
        (!!draw_ids != !!packet.draw_ids))
        return STATUS_INVALID_PARAMETER;
    auto &draw = packet.draw.draw.depth.draw;
    draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    draw.version = OSVGPU_WDDM_COMMAND_VERSION;
    draw.size = sizeof(packet);
    draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_INSTANCE_DRAW;
    D3DKMT_HANDLE handles[OSVGPU_SPIRV_DEPTH_INSTANCE_MAX_REFS] = {tiled, vs, fs, vertex, depth};
    constexpr UINT depth_ref = 4;
    UINT count = depth_ref + 1;
    if (index) handles[count++] = index;
    for (unsigned stage = 0; uniform && stage < 2; ++stage) {
        if (!uniform[stage].range) continue;
        auto &binding = packet.draw.draw.uniform[stage];
        binding = uniform[stage];
        UINT ref = 3;
        while (ref < count && (ref == depth_ref || handles[ref] != uniform_allocations[stage])) ++ref;
        if (ref == count) handles[count++] = uniform_allocations[stage];
        binding.allocation = ref;
    }
    if (draw_ids) handles[count++] = draw_ids;
    handles[count] = linear;
    const uint64_t writes = 1ull | (uint64_t(packet.draw.draw.depth.depth_write) << depth_ref) |
        (1ull << count);
    return osvgpu_submit_wddm_packet_mask(state, calls, &packet, sizeof(packet),
        handles, count + 1, writes);
}

static inline NTSTATUS osvgpu_submit_wddm_depth_stencil_draw(
    osvgpu_wddm_probe_state &state, const osvgpu_wddm_calls &calls,
    osvgpu_wddm_spirv_depth_stencil_draw packet, D3DKMT_HANDLE color,
    D3DKMT_HANDLE vs, D3DKMT_HANDLE fs, D3DKMT_HANDLE vertex,
    D3DKMT_HANDLE depth, D3DKMT_HANDLE linear)
{
    if (!state.d24s8) return STATUS_NOT_SUPPORTED;
    packet.depth.draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.depth.draw.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet.depth.draw.size = sizeof(packet);
    packet.depth.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_DEPTH_STENCIL_DRAW;
    const D3DKMT_HANDLE handles[] = {color, vs, fs, vertex, depth, linear};
    const bool depth_write = packet.depth.depth_write || (packet.stencil_enable &&
        (packet.front.write_mask || packet.back.write_mask));
    const uint64_t writes = 1u | (static_cast<uint64_t>(depth_write) << 4) |
        (linear ? 1u << 5 : 0);
    return osvgpu_submit_wddm_packet_mask(state, calls, &packet, sizeof(packet),
        handles, linear ? 6 : 5, writes);
}

/* A miniport without OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128 describes each
 * side of a copy from the address rounded down to 64 to its end rounded up to
 * 64. Some of those surfaces fault the 2D engine and stop Windows (Xid 69,
 * bugcheck 0x116). This accepts exactly the packets for which that miniport
 * builds the same surfaces as a fixed one: both bases and both pitches are
 * multiples of 128. Allocations are page aligned, so offsets decide it. */
static inline bool osvgpu_copy_safe_without_pitch128(UINT source_offset,
    UINT destination_offset, UINT bytes)
{
    if (!bytes || bytes > OSVGPU_VULKAN_COPY_CHUNK_BYTES) return false;
    const UINT offsets[] = {source_offset, destination_offset};
    for (const UINT offset : offsets) {
        if (offset & 64u) return false;
        if (((offset & 63u) + bytes + 63u) & 64u) return false;
    }
    return true;
}

/* General buffer path: handles and byte extents come from real VkBuffer
 * bindings. Unlike the discovery probe, this does not assume two 4096-byte
 * slots and permits identical allocation handles when the KMD validates the
 * accessed byte ranges as disjoint. */
static inline NTSTATUS osvgpu_submit_wddm_buffer_copy(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, D3DKMT_HANDLE source, UINT source_bytes,
    D3DKMT_HANDLE destination, UINT destination_bytes, UINT source_offset,
    UINT destination_offset, UINT bytes, bool optimal_color = false)
{
    if (optimal_color && (!state.optimal_color_copy || !state.copy_pitch128))
        return STATUS_NOT_SUPPORTED;
    if (!source || !destination || !bytes || source_offset > source_bytes ||
        destination_offset > destination_bytes || bytes > source_bytes - source_offset ||
        bytes > destination_bytes - destination_offset)
        return STATUS_INVALID_PARAMETER;
    /* Nothing reaches the GPU for a packet an unfixed miniport cannot carry:
     * the submission fails and the ICD reports a lost device. */
    if (!state.copy_pitch128 &&
        !osvgpu_copy_safe_without_pitch128(source_offset, destination_offset, bytes))
        return STATUS_NOT_SUPPORTED;
    const osvgpu_wddm_buffer_copy copy{
        OSVGPU_WDDM_COMMAND_MAGIC, OSVGPU_WDDM_COMMAND_VERSION,
        sizeof(osvgpu_wddm_buffer_copy), optimal_color ? OSVGPU_WDDM_COMMAND_COPY_OPTIMAL_COLOR :
            OSVGPU_WDDM_COMMAND_COPY_BUFFER,
        source_offset, destination_offset, bytes
    };
    const D3DKMT_HANDLE allocations[] = {source, destination};
    return osvgpu_submit_wddm_packet(state, calls, &copy, sizeof(copy),
        allocations, 2, 1);
}

/* The miniport consumes the same allocation order as the D3D runtime caller.
 * Program metadata and draw state must correspond to the resident uploads. */
static inline NTSTATUS osvgpu_submit_wddm_spirv_draw(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, osvgpu_wddm_spirv_draw packet,
    D3DKMT_HANDLE color, D3DKMT_HANDLE vertex_program,
    D3DKMT_HANDLE fragment_program, D3DKMT_HANDLE vertex_buffer)
{
    if (!state.spirv_submit)
        return STATUS_NOT_SUPPORTED;
    if (!color || !vertex_program || !fragment_program ||
        (!!packet.vertex_inputs != !!vertex_buffer))
        return STATUS_INVALID_PARAMETER;
    packet.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet.size = sizeof(packet);
    packet.operation = OSVGPU_WDDM_COMMAND_SPIRV_DRAW;
    const D3DKMT_HANDLE allocations[] = {color, vertex_program, fragment_program, vertex_buffer};
    return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet),
        allocations, vertex_buffer ? 4 : 3, 0);
}

// A draw's textures and samplers as read at submission.
struct osvgpu_submission_textures {
    uint32_t texture_count, sampler_count;
    osvgpu_spirv_texture_binding textures[OSVGPU_SPIRV_SAMPLED_TEXTURES];
    D3DKMT_HANDLE allocations[OSVGPU_SPIRV_SAMPLED_TEXTURES];
    osvgpu_spirv_sampler_binding samplers[OSVGPU_SPIRV_SAMPLED_SAMPLERS];
};

static inline NTSTATUS osvgpu_submit_wddm_spirv_render_pass(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls, osvgpu_wddm_spirv_render_pass packet,
    D3DKMT_HANDLE color, D3DKMT_HANDLE vertex_program,
    D3DKMT_HANDLE fragment_program, D3DKMT_HANDLE vertex_buffer,
    D3DKMT_HANDLE index_buffer = 0, osvgpu_spirv_index_binding index = {},
    bool attachment_work = false,
    const osvgpu_spirv_uniform_binding *uniform = nullptr,
    const D3DKMT_HANDLE *uniform_allocations = nullptr,
    const osvgpu_spirv_raster_state *raster = nullptr,
    const osvgpu_spirv_output_state *output = nullptr,
    osvgpu_wddm_spirv_instance_draw instance = {}, D3DKMT_HANDLE draw_ids = 0,
    const osvgpu_submission_textures *textures = nullptr,
    D3DKMT_HANDLE depth = 0, uint32_t depth_control = 0)
{
    if (depth && (!state.sampled_d16 || !textures || !output || !raster ||
            instance.vertex_bytes || index_buffer || packet.instances != 1))
        return STATUS_NOT_SUPPORTED;
    if (textures && (!state.spirv_sampled || !attachment_work ||
            !packet.draw.state.vertex_count || !textures->texture_count ||
            textures->texture_count > OSVGPU_SPIRV_SAMPLED_TEXTURES ||
            textures->sampler_count > OSVGPU_SPIRV_SAMPLED_SAMPLERS))
        return STATUS_NOT_SUPPORTED;
    if (output && (!state.spirv_output_state || !raster)) return STATUS_NOT_SUPPORTED;
    if (!state.spirv_render_pass || (index_buffer && !state.spirv_indexed)) return STATUS_NOT_SUPPORTED;
    if (raster && (!state.spirv_raster_state || !attachment_work || !packet.draw.state.vertex_count))
        return STATUS_NOT_SUPPORTED;
    if (!color || (packet.draw.state.vertex_count &&
            (!vertex_program || !fragment_program || !vertex_buffer)))
        return STATUS_INVALID_PARAMETER;
    packet.draw.magic = OSVGPU_WDDM_COMMAND_MAGIC;
    packet.draw.version = OSVGPU_WDDM_COMMAND_VERSION;
    packet.draw.size = sizeof(packet);
    packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_RENDER_PASS;
    const D3DKMT_HANDLE allocations[] = {color, vertex_program, fragment_program, vertex_buffer};
    // A single scheduler reference can serve both read roles.
    const UINT indexed_refs = vertex_buffer == index_buffer ? 4 : 5;
    if (instance.vertex_bytes) {
        // The instance packet has no texture slots.
        if (raster || output || textures) return STATUS_NOT_SUPPORTED;
        if (!state.spirv_instancing || !attachment_work || !packet.draw.state.vertex_count ||
            (uniform && !state.spirv_graphics_uniform) || (!!draw_ids != !!instance.draw_ids))
            return STATUS_NOT_SUPPORTED;
        packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_INSTANCE_DRAW;
        packet.draw.size = sizeof(instance);
        instance.resources.work = {packet, index_buffer ? index : osvgpu_spirv_index_binding{}};
        instance.resources.draw_refs = index_buffer ? indexed_refs : 4;
        D3DKMT_HANDLE handles[OSVGPU_SPIRV_INSTANCE_MAX_REFS] = {
            color, vertex_program, fragment_program, vertex_buffer, index_buffer,
        };
        UINT count = instance.resources.draw_refs;
        for (unsigned stage = 0; uniform && stage < 2; ++stage) {
            if (!uniform[stage].range) continue;
            instance.resources.uniform[stage] = uniform[stage];
            UINT ref = 3;
            while (ref < count && handles[ref] != uniform_allocations[stage]) ++ref;
            if (ref == count) handles[count++] = uniform_allocations[stage];
            instance.resources.uniform[stage].allocation = ref;
        }
        if (draw_ids) handles[count++] = draw_ids;
        return osvgpu_submit_wddm_packet(state, calls, &instance, sizeof(instance), handles, count, 0);
    }
    if (uniform || raster || textures) {
        if (!state.spirv_graphics_uniform || !attachment_work || !packet.draw.state.vertex_count)
            return STATUS_NOT_SUPPORTED;
        osvgpu_wddm_spirv_uniform_draw draw{};
        packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_UNIFORM_DRAW;
        packet.draw.size = sizeof(draw);
        draw.work = {packet, index_buffer ? index : osvgpu_spirv_index_binding{}};
        draw.draw_refs = depth ? 5 : index_buffer ? indexed_refs : 4;
        D3DKMT_HANDLE handles[OSVGPU_SPIRV_SAMPLED_MAX_REFS] = {
            color, vertex_program, fragment_program, vertex_buffer, depth ? depth : index_buffer,
        };
        UINT count = draw.draw_refs;
        for (unsigned stage = 0; uniform && stage < 2; ++stage) {
            if (!uniform[stage].range) continue;
            draw.uniform[stage] = uniform[stage];
            UINT ref = draw.draw_refs;
            while (ref < count && handles[ref] != uniform_allocations[stage]) ++ref;
            if (ref == count) handles[count++] = uniform_allocations[stage];
            draw.uniform[stage].allocation = ref;
        }
        if (textures) {
            osvgpu_wddm_spirv_sampled_draw sampled{};
            sampled.draw.draw.draw = draw;
            if (raster) {
                sampled.draw.draw.raster = *raster;
                sampled.sampled.state |= OSVGPU_SPIRV_SAMPLED_RASTER;
            }
            if (output) {
                sampled.draw.output = *output;
                sampled.sampled.state |= OSVGPU_SPIRV_SAMPLED_OUTPUT;
            }
            auto &header = sampled.draw.draw.draw.work.pass.draw;
            header.operation = OSVGPU_WDDM_COMMAND_SPIRV_SAMPLED_DRAW;
            header.size = sizeof(sampled);
            // Texture references follow the constant buffers. One image read
            // through two slots is one reference.
            const UINT first = count;
            sampled.sampled.texture_count = textures->texture_count;
            sampled.sampled.sampler_count = textures->sampler_count;
            for (uint32_t i = 0; i < textures->texture_count; ++i) {
                auto &binding = sampled.sampled.textures[i];
                binding = textures->textures[i];
                UINT ref = first;
                while (ref < count && handles[ref] != textures->allocations[i]) ++ref;
                if (ref == count) handles[count++] = textures->allocations[i];
                binding.allocation = ref;
            }
            for (uint32_t i = 0; i < textures->sampler_count; ++i)
                sampled.sampled.samplers[i] = textures->samplers[i];
            if (depth) {
                sampled.sampled.state |= OSVGPU_SPIRV_SAMPLED_D16;
                sampled.sampled.reserved = depth_control;
            }
            return osvgpu_submit_wddm_packet_mask(state, calls, &sampled, sizeof(sampled),
                handles, count, 1u | ((depth_control & OSVGPU_DRAW_DEPTH_WRITE) ? (1u << 4) : 0u));
        }
        if (output) {
            osvgpu_wddm_spirv_output_draw widest{{draw, *raster}, *output};
            widest.draw.draw.work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW;
            widest.draw.draw.work.pass.draw.size = sizeof(widest);
            return osvgpu_submit_wddm_packet(state, calls, &widest, sizeof(widest), handles,
                count, 0);
        }
        if (raster) {
            osvgpu_wddm_spirv_raster_draw wide{draw, *raster};
            wide.draw.work.pass.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_RASTER_DRAW;
            wide.draw.work.pass.draw.size = sizeof(wide);
            return osvgpu_submit_wddm_packet(state, calls, &wide, sizeof(wide), handles, count, 0);
        }
        return osvgpu_submit_wddm_packet(state, calls, &draw, sizeof(draw), handles, count, 0);
    }
    if (attachment_work) {
        if (!state.spirv_attachment_work) return STATUS_NOT_SUPPORTED;
        packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK;
        packet.draw.size = sizeof(osvgpu_wddm_spirv_indexed_pass);
        const osvgpu_wddm_spirv_indexed_pass work{packet, index_buffer ? index : osvgpu_spirv_index_binding{}};
        const D3DKMT_HANDLE handles[] = {color, vertex_program, fragment_program, vertex_buffer, index_buffer};
        return osvgpu_submit_wddm_packet(state, calls, &work, sizeof(work),
            handles, index_buffer ? indexed_refs : packet.draw.state.vertex_count ? 4 : 1, 0);
    }
    if (!state.spirv_extended) {
        if (index_buffer || packet.draw.state.first_vertex ||
            (packet.draw.state.vertex_count &&
                (packet.draw.state.vertex_count != 3 || packet.instances != 1)))
            return STATUS_NOT_SUPPORTED;
        osvgpu_wddm_spirv_legacy_pass legacy{};
        legacy.draw = packet.draw;
        legacy.draw.size = sizeof(legacy);
        std::memcpy(legacy.rgba, packet.rgba, sizeof(legacy.rgba));
        return osvgpu_submit_wddm_packet(state, calls, &legacy, sizeof(legacy),
            allocations, legacy.draw.state.vertex_count ? 4 : 1, 0);
    }
    packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_EXTENDED_PASS;
    if (index_buffer && packet.draw.state.vertex_count) {
        packet.draw.operation = OSVGPU_WDDM_COMMAND_SPIRV_INDEXED_PASS;
        const D3DKMT_HANDLE indexed_allocations[] = {
            color, vertex_program, fragment_program, vertex_buffer, index_buffer};
        packet.draw.size = sizeof(osvgpu_wddm_spirv_indexed_pass);
        const osvgpu_wddm_spirv_indexed_pass indexed{packet, index};
        return osvgpu_submit_wddm_packet(state, calls, &indexed, sizeof(indexed),
            indexed_allocations, indexed_refs, 0);
    }
    return osvgpu_submit_wddm_packet(state, calls, &packet, sizeof(packet),
        allocations, packet.draw.state.vertex_count ? 4 : 1, 0);
}

static inline NTSTATUS osvgpu_submit_probe_copy(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls)
{
    NTSTATUS status = osvgpu_submit_wddm_copy(state, calls, 0, 0,
        osvgpu_probe_buffer_bytes);
    if (status != STATUS_SUCCESS) return status;

    // The event proves queue ordering. The lock supplies the CPU-visible mapping.
    auto &destination = state.buffers[1];
    D3DKMT_LOCK lock{};
    lock.hDevice = state.device;
    lock.hAllocation = destination.allocation;
    lock.Flags.ReadOnly = 1;
    lock.Flags.LockEntire = 1;
    status = calls.lock(&lock);
    if (status != STATUS_SUCCESS)
        return status;
    state.destination_locked = true;
    if (lock.hAllocation)
        destination.allocation = lock.hAllocation;
    if (!lock.pData || !lock.hAllocation)
        return STATUS_INVALID_HANDLE;

    const auto *bytes = static_cast<const unsigned char *>(lock.pData);
    for (UINT i = 0; i < osvgpu_probe_buffer_bytes; ++i)
        if (bytes[i] != osvgpu_probe_pattern(i))
            return STATUS_DATA_ERROR;
    return STATUS_SUCCESS;
}

// Open the real KMT queue required by a transfer backend. The caller owns
// cleanup of every handle retained in state, including on failure.
static inline NTSTATUS osvgpu_open_wddm_transfer_queue(LUID luid,
    osvgpu_wddm_probe_state &state, D3DKMT_CREATECONTEXT &context,
    const osvgpu_wddm_calls &calls)
{
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = luid;
    NTSTATUS status = calls.open_adapter(&adapter);
    if (status < 0)
        return status;
    if (!adapter.hAdapter)
        return STATUS_INVALID_HANDLE;
    state.adapter = adapter.hAdapter;

    osvgpu_umd_adapter_info info{};
    D3DKMT_QUERYADAPTERINFO query{};
    query.hAdapter = state.adapter;
    query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    query.pPrivateDriverData = &info;
    query.PrivateDriverDataSize = sizeof(info);
    status = calls.query_adapter(&query);
    if (status < 0)
        return status;
    if (info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
        info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
        !osvgpu_umd_adapter_info_check_size(&info) || info.device_id != 0x26b1 ||
        !(info.features & OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY))
        return STATUS_NOT_SUPPORTED;

    D3DKMT_CREATEDEVICE device{};
    device.hAdapter = state.adapter;
    status = calls.create_device(&device);
    if (status < 0)
        return status;
    state.device = device.hDevice;
    if (!state.device)
        return STATUS_INVALID_HANDLE;

    if (calls.escape && (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE)) {
        osvgpu_escape_packet bind{OSVGPU_ESCAPE_MAGIC, OSVGPU_ESCAPE_VERSION,
            OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS, 0, {}};
        D3DKMT_ESCAPE request{};
        request.hAdapter = state.adapter;
        request.hDevice = state.device;
        request.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        request.pPrivateDriverData = &bind;
        request.PrivateDriverDataSize = sizeof(bind);
        // A previous miniport or unbound device retains its pinned compute path.
        const NTSTATUS binding = calls.escape(&request);
        state.process_bound = binding == STATUS_SUCCESS;
        state.isolated_general_compute = state.process_bound &&
            (info.features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE) != 0;
        state.general_dispatch_base = state.isolated_general_compute &&
            (info.features3 & OSVGPU_UMD_FEATURE3_GENERAL_DISPATCH_BASE) != 0;
        state.spirv_compute_storage_image = binding == STATUS_SUCCESS &&
            (info.features3 & OSVGPU_UMD_FEATURE3_COMPUTE_STORAGE_IMAGE) != 0;
        state.spirv_compute_image_atomics = binding == STATUS_SUCCESS &&
            (info.features3 & OSVGPU_UMD_FEATURE3_COMPUTE_IMAGE_ATOMICS) != 0;
    }

    context = {};
    context.hDevice = state.device;
    context.ClientHint = D3DKMT_CLIENTHINT_VULKAN;
    // Node zero uses the miniport allocation-list render path.
    status = calls.create_context(&context);
    if (status < 0)
        return status;
    state.context = context.hContext;
    if (!state.context)
        return STATUS_INVALID_HANDLE;
    state.command_buffer = context.pCommandBuffer;
    state.command_buffer_bytes = context.CommandBufferSize;
    state.allocation_list = context.pAllocationList;
    state.allocation_list_size = context.AllocationListSize;
    state.spirv_submit = (info.features & OSVGPU_UMD_FEATURE_SPIRV_SUBMIT) != 0;
    state.spirv_render_pass = (info.features & OSVGPU_UMD_FEATURE_SPIRV_RENDER_PASS) != 0;
    state.spirv_spatial_textures = (info.features3 & OSVGPU_UMD_FEATURE3_SPIRV_SPATIAL_TEXTURES) != 0;
    state.full_cube_backing = (info.features3 & OSVGPU_UMD_FEATURE3_FULL_CUBE_BACKING) != 0;
    state.optimal_mip_chains = (info.features3 & OSVGPU_UMD_FEATURE3_SPIRV_MIP_CHAINS) != 0;
    state.large_image_backing = (info.features3 & OSVGPU_UMD_FEATURE3_LARGE_IMAGE_BACKING) != 0;
    state.large_render_target = state.large_image_backing &&
        (info.features3 & OSVGPU_UMD_FEATURE3_LARGE_RENDER_TARGET) != 0;
    state.optimal_color_copy = (info.reserved & OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_COPY) != 0;
    state.expanded_sampled = (info.features3 & OSVGPU_UMD_FEATURE3_EXPANDED_SAMPLED) != 0;
    state.float_sampled = (info.features3 & OSVGPU_UMD_FEATURE3_FLOAT_SAMPLED) != 0;
    state.integer_sampled = (info.features3 & OSVGPU_UMD_FEATURE3_INTEGER_SAMPLED) != 0;
    state.packed_float_sampled = (info.features3 & OSVGPU_UMD_FEATURE3_PACKED_FLOAT_SAMPLED) != 0;
    state.optimal_color_sampled = (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_OPTIMAL_SAMPLED) != 0;
    state.sampled_d16 = (info.reserved & OSVGPU_UMD_FEATURE2_SAMPLED_D16) != 0;
    state.vertex_index_draw = (info.features3 & OSVGPU_UMD_FEATURE3_VERTEX_INDEX_DRAW) != 0;
    state.optimal_color_target_bits = info.features3 &
        (OSVGPU_UMD_FEATURE3_OPTIMAL_RGBA8_TARGET | OSVGPU_UMD_FEATURE3_OPTIMAL_16BIT_TARGET |
         OSVGPU_UMD_FEATURE3_OPTIMAL_32BIT_TARGET | OSVGPU_UMD_FEATURE3_OPTIMAL_PACKED_TARGET);
    state.optimal_color_formats = (info.reserved & OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_FORMATS) != 0;
    state.optimal_color_blit = state.optimal_color_copy &&
        (info.reserved & OSVGPU_UMD_FEATURE2_OPTIMAL_COLOR_BLIT);
    state.copy_pitch128 = (info.reserved & OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128) != 0;
    state.spirv_extended = state.spirv_render_pass &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_EXTENDED);
    state.spirv_indexed = state.spirv_extended &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_INDEXED);
    state.spirv_attachment_work = state.spirv_indexed &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_ATTACHMENT_WORK);
    state.spirv_depth_draw = state.spirv_attachment_work &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_DRAW) &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_CLEAR_RECT);
    state.spirv_graphics_uniform = state.spirv_attachment_work &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_GRAPHICS_UNIFORM);
    state.spirv_depth_uniform_draw = state.spirv_depth_draw && state.spirv_graphics_uniform &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_UNIFORM_DRAW);
    state.spirv_depth_bias = state.spirv_depth_draw &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_BIAS);
    state.occlusion = state.spirv_render_pass &&
        (info.reserved & OSVGPU_UMD_FEATURE2_VULKAN_OCCLUSION);
    state.timestamp = state.spirv_render_pass &&
        (info.features3 & OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP);
    state.d16_upload = state.spirv_depth_draw &&
        (info.reserved & OSVGPU_UMD_FEATURE2_D16_UPLOAD);
    state.d16_readback = state.spirv_depth_draw &&
        (info.reserved & OSVGPU_UMD_FEATURE2_D16_READBACK);
    state.spirv_instancing = state.spirv_submit && state.spirv_attachment_work &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_INSTANCING);
    state.spirv_depth_instancing = state.spirv_instancing && state.spirv_depth_draw &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_DEPTH_INSTANCING);
    state.d24s8 = state.spirv_depth_draw &&
        (info.features3 & OSVGPU_UMD_FEATURE3_D24S8);
    state.d16_msaa4 = state.d16_readback &&
        (info.features3 & OSVGPU_UMD_FEATURE3_D16_MSAA4);
    state.rgba8_msaa4 = state.d16_msaa4 && state.spirv_attachment_work &&
        (info.features3 & OSVGPU_UMD_FEATURE3_RGBA8_MSAA4);
    state.spirv_compute_store = (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STORE) != 0;
    state.spirv_raster_state = state.spirv_graphics_uniform &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_RASTER_STATE);
    state.spirv_output_state = state.spirv_raster_state &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_OUTPUT_STATE);
    state.spirv_compute_tiles = state.spirv_compute_store &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_TILES) != 0;
    state.spirv_compute_subgroup = OSVGPU_INTERNAL_SUBGROUP_BASIC && state.spirv_compute_tiles &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_SUBGROUP);
    state.spirv_compute_grid = state.spirv_compute_store && !state.spirv_compute_tiles &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_GRID) != 0;
    state.spirv_compute_static_store = state.spirv_compute_store &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_COMPUTE_STATIC_STORE) != 0;
    state.spirv_sampled = state.spirv_output_state &&
        (info.reserved & OSVGPU_UMD_FEATURE2_SPIRV_SAMPLED);
    if (!state.command_buffer || state.command_buffer_bytes < osvgpu_wddm_command_capacity(state) ||
        !state.allocation_list || state.allocation_list_size < osvgpu_wddm_reference_capacity(state))
        return STATUS_NOT_SUPPORTED;
    return STATUS_SUCCESS;
}

static inline NTSTATUS osvgpu_probe_wddm_queue(LUID luid, osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls)
{
    D3DKMT_CREATECONTEXT context{};
    NTSTATUS status = osvgpu_open_wddm_transfer_queue(luid, state, context, calls);
    for (UINT i = 0; i < 2; ++i) {
        auto &buffer = state.buffers[i];
        if (status < 0)
            break;
        buffer.backing = VirtualAlloc(nullptr, osvgpu_probe_buffer_bytes,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (buffer.backing) {
            auto *bytes = static_cast<unsigned char *>(buffer.backing);
            for (UINT j = 0; j < osvgpu_probe_buffer_bytes; ++j)
                bytes[j] = i == 0 ? osvgpu_probe_pattern(j) : ~osvgpu_probe_pattern(j);
        }
        status = buffer.backing ? osvgpu_create_probe_buffer(state.device, buffer.backing,
            buffer.allocation, buffer.owned, calls) : STATUS_NO_MEMORY;
    }

    if (status == STATUS_SUCCESS)
        status = osvgpu_submit_probe_copy(state, calls);
    const NTSTATUS cleanup = osvgpu_cleanup_wddm_probe(state, calls);
    if (status == STATUS_SUCCESS)
        status = cleanup;
    return status;
}
