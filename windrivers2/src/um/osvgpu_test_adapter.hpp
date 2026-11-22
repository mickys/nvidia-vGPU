#pragma once
#include <dxgi.h>
#include <stdio.h>
#include "osvgpu_test_phase_log.hpp"

// Explicit-adapter tests must validate the device actually created, as well as
// the adapter requested. Pixel correctness alone cannot identify a backend.
static inline bool osvgpu_test_adapter_identity(IUnknown *device, IDXGIAdapter *requested,
    bool report_legacy_module = true, osvgpu_test_phase_log *phases = nullptr)
{
    bool logged = true;
    auto phase = [&](const char *name, const char *edge, HRESULT result = S_OK) {
        if (phases && !phases->record(0, name, edge, result)) logged = false;
    };
    IDXGIDevice *dxgi = nullptr;
    IDXGIAdapter *actual = nullptr;
    DXGI_ADAPTER_DESC wanted = {}, got = {};
    phase("identity_requested_desc", "begin");
    HRESULT status = requested->GetDesc(&wanted);
    phase("identity_requested_desc", "end", status);
    if (SUCCEEDED(status)) {
        phase("identity_query_device", "begin");
        status = device->QueryInterface(__uuidof(IDXGIDevice), reinterpret_cast<void **>(&dxgi));
        phase("identity_query_device", "end", status);
    }
    if (SUCCEEDED(status)) {
        phase("identity_get_adapter", "begin");
        status = dxgi->GetAdapter(&actual);
        phase("identity_get_adapter", "end", status);
    }
    if (SUCCEEDED(status)) {
        phase("identity_actual_desc", "begin");
        status = actual->GetDesc(&got);
        phase("identity_actual_desc", "end", status);
    }
    bool matches = SUCCEEDED(status) &&
        wanted.AdapterLuid.LowPart == got.AdapterLuid.LowPart &&
        wanted.AdapterLuid.HighPart == got.AdapterLuid.HighPart &&
        wanted.VendorId == got.VendorId && wanted.DeviceId == got.DeviceId;
    phase("identity_result_report", "begin");
    printf("CreatedAdapter=\"%ls\" Vendor=0x%x Device=0x%x Luid=%08lx:%08lx MatchRequested=%u QueryHr=0x%08lx\n",
        got.Description, got.VendorId, got.DeviceId, got.AdapterLuid.HighPart,
        got.AdapterLuid.LowPart, matches, static_cast<unsigned long>(status));
    phase("identity_result_report", "end");
    if (report_legacy_module) {
        WCHAR module_path[MAX_PATH + 1] = {};
        phase("identity_module_handle", "begin");
        HMODULE umd = GetModuleHandleW(L"osvgpu-wddm-umd.dll");
        phase("identity_module_handle", "end", umd ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
        DWORD path_length = 0;
        if (umd) {
            phase("identity_module_path", "begin");
            path_length = GetModuleFileNameW(umd, module_path, MAX_PATH);
            phase("identity_module_path", "end", path_length ? S_OK : HRESULT_FROM_WIN32(GetLastError()));
        }
        phase("identity_module_report", "begin");
        if (umd && path_length)
            printf("LoadedUmdPath=%ls\n", module_path);
        else
            printf("LoadedUmdPath=<not in process module list>\n");
        phase("identity_module_report", "end");
    }
    if (actual) {
        phase("identity_adapter_release", "begin");
        actual->Release();
        phase("identity_adapter_release", "end");
    }
    if (dxgi) {
        phase("identity_device_release", "begin");
        dxgi->Release();
        phase("identity_device_release", "end");
    }
    return matches && logged;
}
