// SPDX-License-Identifier: MIT
#pragma once

#include <d3dkmthk.h>
#include <cwchar>

#include "osvgpu/umd_protocol.h"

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
};

static inline bool osvgpu_wddm_candidate(const DXGI_ADAPTER_DESC1 &desc, LUID luid)
{
    return desc.AdapterLuid.LowPart == luid.LowPart &&
           desc.AdapterLuid.HighPart == luid.HighPart &&
           desc.VendorId == 0x10de && desc.DeviceId == 0x26b1 &&
           desc.SubSysId == 0x170e10de && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
           std::wcsstr(desc.Description, L"Open Source vGPU");
}

static constexpr UINT osvgpu_probe_buffer_bytes = 4096;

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

    bool pending() const
    {
        return adapter || buffers[0].backing || buffers[1].backing;
    }
};

static inline NTSTATUS osvgpu_cleanup_wddm_probe(osvgpu_wddm_probe_state &state,
    const osvgpu_wddm_calls &calls)
{
    NTSTATUS status = STATUS_SUCCESS;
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
        if (cleanup == STATUS_SUCCESS || cleanup == STATUS_INVALID_HANDLE)
            state.context = 0;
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

static inline NTSTATUS osvgpu_probe_wddm_queue(LUID luid, osvgpu_wddm_probe_state &state,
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
    if (status >= 0 && (info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
                        info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
                        info.size != sizeof(info) || info.device_id != 0x26b1))
        status = STATUS_NOT_SUPPORTED;

    if (status >= 0) {
        D3DKMT_CREATEDEVICE device{};
        device.hAdapter = state.adapter;
        status = calls.create_device(&device);
        if (status >= 0) {
            state.device = device.hDevice;
            if (!state.device)
                status = STATUS_INVALID_HANDLE;
        }
    }
    if (status >= 0) {
        D3DKMT_CREATECONTEXT context{};
        context.hDevice = state.device;
        context.ClientHint = D3DKMT_CLIENTHINT_VULKAN;
        // Node zero uses the miniport's allocation-list render path.
        status = calls.create_context(&context);
        if (status >= 0) {
            state.context = context.hContext;
            if (!state.context)
                status = STATUS_INVALID_HANDLE;
        }
    }
    for (auto &buffer : state.buffers) {
        if (status < 0)
            break;
        buffer.backing = VirtualAlloc(nullptr, osvgpu_probe_buffer_bytes,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        status = buffer.backing ? osvgpu_create_probe_buffer(state.device, buffer.backing,
            buffer.allocation, buffer.owned, calls) : STATUS_NO_MEMORY;
    }

    osvgpu_record_cleanup(status, osvgpu_cleanup_wddm_probe(state, calls));
    return status;
}
