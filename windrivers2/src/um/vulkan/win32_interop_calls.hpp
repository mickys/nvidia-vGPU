// SPDX-License-Identifier: MIT
#pragma once

struct osvgpu_win32_texture_calls {
    decltype(&D3DKMTQueryResourceInfoFromNtHandle) query;
    decltype(&D3DKMTOpenResourceFromNtHandle) open;
    decltype(&D3DKMTOpenNtHandleFromName) open_name;
    decltype(&D3DKMTDestroyKeyedMutex) destroy_mutex;
    decltype(&D3DKMTDestroySynchronizationObject) destroy_sync;
    NTSTATUS (*make_resident)(D3DKMT_HANDLE, D3DKMT_HANDLE);
    decltype(&D3DKMTEvict) evict;
};

struct osvgpu_win32_fence_calls {
    decltype(&D3DKMTCreateSynchronizationObject2) create;
    decltype(&D3DKMTDestroySynchronizationObject) destroy;
    decltype(&D3DKMTOpenSyncObjectFromNtHandle2) open;
    decltype(&D3DKMTSignalSynchronizationObjectFromCpu) signal;
    decltype(&D3DKMTShareObjects) share;
    decltype(&D3DKMTOpenSyncObjectNtHandleFromName) open_name;
};
