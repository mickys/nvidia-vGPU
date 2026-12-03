/* D3D12 adapter discovery and version negotiation. */
struct adapter12 {
    struct adapter12 *next;
    UINT_PTR id;
#if defined(OSVGPU_INTERNAL_D3D12) && OSVGPU_INTERNAL_D3D12
    HANDLE runtime; /* the runtime's adapter, which pfnEscapeCb takes */
    D3D12DDI_HRTTABLE list_table;
#endif
};

static SRWLOCK adapter_lock = SRWLOCK_INIT;
static struct adapter12 *adapters;
static UINT_PTR last_adapter_id;

#ifndef OSVGPU_INTERNAL_D3D12
#define OSVGPU_INTERNAL_D3D12 0
#endif
#if OSVGPU_INTERNAL_D3D12
/* The runtime's handle of an adapter that is open, else NULL. */
static HANDLE osvgpu_d3d12_runtime_adapter(D3D12DDI_HADAPTER handle)
{
    HANDLE runtime = NULL;
    AcquireSRWLockShared(&adapter_lock);
    for (const struct adapter12 *adapter = adapters; adapter; adapter = adapter->next)
        if (adapter->id == (UINT_PTR)handle.pDrvPrivate)
            runtime = adapter->runtime;
    ReleaseSRWLockShared(&adapter_lock);
    return runtime;
}
#include "osvgpu_umd_d3d12_device.inc"
#endif

static HRESULT APIENTRY osvgpu_d3d12_close_adapter(D3D12DDI_HADAPTER handle)
{
    AcquireSRWLockExclusive(&adapter_lock);
    struct adapter12 **entry = &adapters;
    while (*entry && (*entry)->id != (UINT_PTR)handle.pDrvPrivate)
        entry = &(*entry)->next;
    struct adapter12 *adapter = *entry;
    if (adapter)
        *entry = adapter->next;
    ReleaseSRWLockExclusive(&adapter_lock);

    if (!adapter)
        return E_INVALIDARG;
    HeapFree(GetProcessHeap(), 0, adapter);
    return S_OK;
}

static HRESULT APIENTRY osvgpu_d3d12_get_supported_versions(
    D3D12DDI_HADAPTER handle, UINT32 *entries, UINT64 *versions)
{
    if (!entries)
        return E_INVALIDARG;
#if OSVGPU_INTERNAL_D3D12
    const UINT32 room = *entries;
#endif
    *entries = 0;
    (void)versions;

    AcquireSRWLockShared(&adapter_lock);
    const struct adapter12 *adapter = adapters;
    while (adapter && adapter->id != (UINT_PTR)handle.pDrvPrivate)
        adapter = adapter->next;
    const HRESULT result = adapter ? S_OK : E_INVALIDARG;
    ReleaseSRWLockShared(&adapter_lock);

#if OSVGPU_INTERNAL_D3D12
    if (result == S_OK) {
        if (versions && !room)
            return E_INVALIDARG;
        if (versions)
            versions[0] = OSVGPU_D3D12_VERSION;
        *entries = 1;
    }
#endif
    /* A WDK version token describes a device DDI. Without the switch there is
     * none, so both count and fill calls return zero. */
    return result;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter12(D3D12DDIARG_OPENADAPTER *args)
{
    static const D3D12DDI_ADAPTERFUNCS funcs = {
        .pfnCloseAdapter = osvgpu_d3d12_close_adapter,
        .pfnGetSupportedVersions = osvgpu_d3d12_get_supported_versions,
#if OSVGPU_INTERNAL_D3D12
        .pfnCalcPrivateDeviceSize = osvgpu_d3d12_calc_private_device_size,
        .pfnCreateDevice = osvgpu_d3d12_create_device,
        .pfnGetCaps = osvgpu_d3d12_get_caps,
        .pfnGetOptionalDDITables = osvgpu_d3d12_get_optional_tables,
        .pfnFillDDITable = osvgpu_d3d12_fill_table,
        .pfnDestroyDevice = osvgpu_d3d12_destroy_device,
#endif
    };

    if (!args)
        return E_INVALIDARG;
    args->hAdapter.pDrvPrivate = NULL;
    if (!args->pAdapterFuncs)
        return E_INVALIDARG;
    *args->pAdapterFuncs = (D3D12DDI_ADAPTERFUNCS){0};
    if (!args->hRTAdapter.handle || !args->pAdapterCallbacks)
        return E_INVALIDARG;

    struct adapter12 *adapter = HeapAlloc(GetProcessHeap(), 0, sizeof(*adapter));
    if (!adapter)
        return E_OUTOFMEMORY;

    AcquireSRWLockExclusive(&adapter_lock);
    /* Never recycle a token during this DLL lifetime. A closed handle
     * must stay invalid even when the heap reuses its allocation. */
    if (last_adapter_id == ~(UINT_PTR)0) {
        ReleaseSRWLockExclusive(&adapter_lock);
        HeapFree(GetProcessHeap(), 0, adapter);
        return E_OUTOFMEMORY;
    }
    const UINT_PTR id = ++last_adapter_id;
    adapter->id = id;
#if OSVGPU_INTERNAL_D3D12
    adapter->runtime = args->hRTAdapter.handle;
    adapter->list_table = (D3D12DDI_HRTTABLE){0};
#endif
    adapter->next = adapters;
    adapters = adapter;
    ReleaseSRWLockExclusive(&adapter_lock);

    args->hAdapter.pDrvPrivate = (void *)id;
    *args->pAdapterFuncs = funcs;
    return S_OK;
}
