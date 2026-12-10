/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include "osvgpu/umd_protocol.h"

static int query_budget(D3DKMT_HANDLE adapter, D3DKMT_MEMORY_SEGMENT_GROUP group,
                        const char *name)
{
    D3DKMT_QUERYVIDEOMEMORYINFO info = {0};
    info.hProcess = GetCurrentProcess();
    info.hAdapter = adapter;
    info.MemorySegmentGroup = group;
    NTSTATUS status = D3DKMTQueryVideoMemoryInfo(&info);
    printf("RESULT vidmem_budget_636 group=%s status=0x%08lx budget=%llu usage=%llu "
           "reservation=%llu available_for_reservation=%llu\n",
           name, (unsigned long)status, info.Budget, info.CurrentUsage,
           info.CurrentReservation, info.AvailableForReservation);
    fflush(stdout);
    return status == 0 && info.Budget > 0;
}

int main(void)
{
    D3DKMT_ENUMADAPTERS adapters = {0};
    NTSTATUS status = D3DKMTEnumAdapters(&adapters);
    int found = 0, ok = status == 0;
    if (!ok)
        printf("enumeration status=0x%08lx\n", (unsigned long)status);
    for (UINT i = 0; status == 0 && i < adapters.NumAdapters; ++i) {
        D3DKMT_ADAPTERINFO adapter = adapters.Adapters[i];
        osvgpu_umd_adapter_info record = {0};
        D3DKMT_QUERYADAPTERINFO id = {.hAdapter = adapter.hAdapter,
            .Type = KMTQAITYPE_UMDRIVERPRIVATE, .pPrivateDriverData = &record,
            .PrivateDriverDataSize = sizeof(record)};
        if (!found && D3DKMTQueryAdapterInfo(&id) == 0 &&
            record.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC) {
            found = 1;
            printf("osvgpu luid=%08lx:%08lx physical_adapter=0\n",
                   (unsigned long)adapter.AdapterLuid.HighPart, adapter.AdapterLuid.LowPart);
            int local = query_budget(adapter.hAdapter, D3DKMT_MEMORY_SEGMENT_GROUP_LOCAL, "local");
            int nonlocal = query_budget(adapter.hAdapter, D3DKMT_MEMORY_SEGMENT_GROUP_NON_LOCAL, "nonlocal");
            ok = ok && local && nonlocal;
        }
        D3DKMT_CLOSEADAPTER close = {.hAdapter = adapter.hAdapter};
        if (D3DKMTCloseAdapter(&close) != 0)
            ok = 0;
    }
    if (!found)
        puts("osvgpu adapter unavailable");
    puts(ok && found ? "RESULT vidmem_budget_636 PASS" : "RESULT vidmem_budget_636 FAIL");
    printf("EXIT %d\n", !(ok && found));
    return !(ok && found);
}
