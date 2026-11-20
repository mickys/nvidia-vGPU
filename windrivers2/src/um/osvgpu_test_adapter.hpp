#pragma once
#include <dxgi.h>
#include <stdio.h>

// Explicit-adapter tests must validate the device actually created, as well as
// the adapter requested. Pixel correctness alone cannot identify a backend.
static inline bool osvgpu_test_adapter_identity(IUnknown *device, IDXGIAdapter *requested,
    bool report_legacy_module = true)
{
    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *actual = nullptr;
    DXGI_ADAPTER_DESC wanted = {}, got = {};
    HRESULT status = requested->GetDesc(&wanted);
    if (SUCCEEDED(status)) status = device->QueryInterface(__uuidof(IDXGIDevice),
        reinterpret_cast<void **>(&dxgi));
    if (SUCCEEDED(status)) status = dxgi->GetAdapter(&actual);
    if (SUCCEEDED(status)) status = actual->GetDesc(&got);
    bool matches = SUCCEEDED(status) &&
        wanted.AdapterLuid.LowPart == got.AdapterLuid.LowPart &&
        wanted.AdapterLuid.HighPart == got.AdapterLuid.HighPart &&
        wanted.VendorId == got.VendorId && wanted.DeviceId == got.DeviceId;
    printf("CreatedAdapter=\"%ls\" Vendor=0x%x Device=0x%x Luid=%08lx:%08lx MatchRequested=%u QueryHr=0x%08lx\n",
        got.Description, got.VendorId, got.DeviceId, got.AdapterLuid.HighPart,
        got.AdapterLuid.LowPart, matches, static_cast<unsigned long>(status));
    if (report_legacy_module) {
        WCHAR module_path[MAX_PATH + 1] = {};
        HMODULE umd = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
        if (umd && GetModuleFileNameW(umd, module_path, MAX_PATH))
            printf("LoadedUmdPath=%ls\n", module_path);
        else
            printf("LoadedUmdPath=<not in process module list>\n");
    }
    if (actual) actual->Release();
    if (dxgi) dxgi->Release();
    return matches;
}
