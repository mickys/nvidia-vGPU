/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu/nvumd_alloc.h"
#include "osvgpu/nvumd_context.h"
#include "osvgpu/umd_protocol.h"

static int failed(const char *operation, NTSTATUS status)
{
    printf("%s=0x%08lx\n", operation, (unsigned long)status);
    return status < 0;
}

static int probe(D3DKMT_HANDLE device)
{
    unsigned char blob[OSVGPU_NVUMD_CONTEXT_BYTES] = {0};
    const UINT header[] = {OSVGPU_NVUMD_SIGNATURE, 0x10004, sizeof(blob),
        OSVGPU_NVUMD_REQUEST_TAG, 5, 0x601c, 0, 0x200, 0xc001};
    memcpy(blob, header, sizeof(header));
    blob[0x128] = 12;
    DWORD pid = GetCurrentProcessId();
    memcpy(blob + 0xd4c, &pid, sizeof(pid));
    blob[0xd58] = 1;
    memset(blob + 0xda9, 0xff, 16);
    D3DKMT_CREATECONTEXTVIRTUAL ctx = {0};
    ctx.hDevice = device;
    ctx.EngineAffinity = 1;
    ctx.ClientHint = (D3DKMT_CLIENTHINT)5;
    ctx.pPrivateDriverData = blob;
    ctx.PrivateDriverDataSize = sizeof(blob);
    if (failed("context", D3DKMTCreateContextVirtual(&ctx))) return 1;

    int result = 1;
    D3DKMT_CREATEPAGINGQUEUE queue = {0};
    queue.hDevice = device;
    if (failed("queue", D3DKMTCreatePagingQueue(&queue))) goto teardown;
    unsigned char desc[OSVGPU_NVUMD_ALLOC_DESC_BYTES] = {0};
    const UINT alloc_header[] = {OSVGPU_NVUMD_SIGNATURE, OSVGPU_NVUMD_ALLOC_VERSION,
        sizeof(desc), OSVGPU_NVUMD_REQUEST_TAG, OSVGPU_NVUMD_ALLOC_KIND_DEVICE};
    const UINT64 bytes = 0x200000;
    memcpy(desc, alloc_header, sizeof(alloc_header));
    memcpy(desc + OSVGPU_NVUMD_ALLOC_SIZE_OFFSET, &bytes, sizeof(bytes));
    D3DDDI_ALLOCATIONINFO2 info = {0};
    info.pPrivateDriverData = desc;
    info.PrivateDriverDataSize = sizeof(desc);
    D3DKMT_CREATEALLOCATION alloc = {0};
    alloc.hDevice = device;
    alloc.NumAllocations = 1;
    alloc.pAllocationInfo2 = &info;
    alloc.Flags.CreateResource = 1;
    alloc.Flags.AllowNotZeroed = 1;
    if (failed("allocation", D3DKMTCreateAllocation2(&alloc))) goto teardown;
    D3DDDI_MAKERESIDENT resident = {0};
    resident.hPagingQueue = queue.hPagingQueue;
    resident.NumAllocations = 1;
    resident.AllocationList = &info.hAllocation;
    resident.Flags.CantTrimFurther = 1;
    if (failed("resident", D3DKMTMakeResident(&resident)) || resident.NumAllocations != 1)
        goto teardown;
    D3DDDI_MAPGPUVIRTUALADDRESS map = {0};
    map.hPagingQueue = queue.hPagingQueue;
    map.BaseAddress = 0x500c00000ULL;
    map.hAllocation = info.hAllocation;
    map.SizeInPages = 512;
    map.Protection.Value = 1;
    if (failed("map", D3DKMTMapGpuVirtualAddress(&map)) || map.VirtualAddress != map.BaseAddress)
        goto teardown;
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event) goto teardown;
    UINT64 fence = max(resident.PagingFenceValue, map.PagingFenceValue);
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {0};
    wait.hDevice = device;
    wait.ObjectCount = 1;
    wait.ObjectHandleArray = &queue.hSyncObject;
    wait.FenceValueArray = &fence;
    wait.hAsyncEvent = event;
    if (!failed("wait", D3DKMTWaitForSynchronizationObjectFromCpu(&wait)) &&
        WaitForSingleObject(event, 10000) == WAIT_OBJECT_0) {
        puts("paging fence reached");
        result = 0;
    }
    CloseHandle(event);
teardown:;
    D3DKMT_DESTROYCONTEXT destroy = {0};
    destroy.hContext = ctx.hContext;
    if (failed("teardown", D3DKMTDestroyContext(&destroy))) result = 1;
    if (queue.hPagingQueue) {
        D3DDDI_DESTROYPAGINGQUEUE drop = {0};
        drop.hPagingQueue = queue.hPagingQueue;
        if (failed("destroy queue", D3DKMTDestroyPagingQueue(&drop))) result = 1;
    }
    return result;
}

static int run_mapping(void)
{
    D3DKMT_ENUMADAPTERS adapters = {0};
    if (failed("enumerate", D3DKMTEnumAdapters(&adapters))) return 1;
    int result = 1, found = 0;
    for (UINT i = 0; i < adapters.NumAdapters; ++i) {
        D3DKMT_HANDLE adapter = adapters.Adapters[i].hAdapter;
        osvgpu_umd_adapter_info info = {0};
        D3DKMT_QUERYADAPTERINFO query = {0};
        query.hAdapter = adapter;
        query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        query.pPrivateDriverData = &info;
        query.PrivateDriverDataSize = sizeof(info);
        if (!found && D3DKMTQueryAdapterInfo(&query) == 0 &&
            info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC) {
            found = 1;
            D3DKMT_CREATEDEVICE device = {0};
            device.hAdapter = adapter;
            if (!failed("device", D3DKMTCreateDevice(&device))) {
                result = probe(device.hDevice);
                D3DKMT_DESTROYDEVICE drop = {0};
                drop.hDevice = device.hDevice;
                if (failed("destroy device", D3DKMTDestroyDevice(&drop))) result = 1;
            }
        }
        D3DKMT_CLOSEADAPTER close = {0};
        close.hAdapter = adapter;
        if (failed("close adapter", D3DKMTCloseAdapter(&close))) result = 1;
    }
    return result;
}

int main(void)
{
    const int result = run_mapping();
    printf("RESULT cuda mapping %s\nEXIT %d\n", result ? "FAIL" : "PASS", result);
    return result;
}
