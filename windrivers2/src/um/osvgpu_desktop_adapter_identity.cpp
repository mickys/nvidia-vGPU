#include <windows.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <stdio.h>
#include <string>

using Microsoft::WRL::ComPtr;

static bool report_outputs(IDXGIAdapter1 *adapter, UINT adapter_index,
                           const std::wstring &primary, unsigned &primary_matches)
{
    for (UINT index = 0; ; ++index) {
        ComPtr<IDXGIOutput> output;
        HRESULT status = adapter->EnumOutputs(index, &output);
        if (status == DXGI_ERROR_NOT_FOUND) return true;
        DXGI_OUTPUT_DESC desc = {};
        if (SUCCEEDED(status)) status = output->GetDesc(&desc);
        if (FAILED(status)) {
            wprintf(L"adapter[%u] output[%u] error=0x%08lx\n",
                    adapter_index, index, static_cast<unsigned long>(status));
            return false;
        }
        if (desc.AttachedToDesktop && primary == desc.DeviceName) ++primary_matches;
        wprintf(L"adapter[%u] output[%u] gdi=\"%ls\" attached=%d\n",
                adapter_index, index, desc.DeviceName, desc.AttachedToDesktop);
    }
}

int main()
{
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        wprintf(L"session_error=%lu\n", GetLastError());
        return 1;
    }
    wprintf(L"session=%lu\n", session);

    ComPtr<IDXGIFactory1> factory;
    HRESULT status = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(status)) {
        wprintf(L"CreateDXGIFactory1 error=0x%08lx\n", static_cast<unsigned long>(status));
        return 1;
    }

    std::wstring primary;
    unsigned primary_count = 0;
    for (DWORD index = 0; ; ++index) {
        DISPLAY_DEVICEW display = {};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(nullptr, index, &display, 0)) break;
        const bool attached = (display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0;
        const bool is_primary = (display.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
        if (attached && is_primary) {
            ++primary_count;
            primary = display.DeviceName;
        }
        wprintf(L"gdi[%lu] name=\"%ls\" flags=0x%08lx attached=%d primary=%d id=\"%ls\"\n",
                index, display.DeviceName, display.StateFlags, attached, is_primary, display.DeviceID);
    }

    bool complete = true;
    unsigned primary_matches = 0;
    for (UINT index = 0; ; ++index) {
        ComPtr<IDXGIAdapter1> adapter;
        status = factory->EnumAdapters1(index, &adapter);
        if (status == DXGI_ERROR_NOT_FOUND) break;
        DXGI_ADAPTER_DESC1 desc = {};
        if (SUCCEEDED(status)) status = adapter->GetDesc1(&desc);
        if (FAILED(status)) {
            wprintf(L"adapter[%u] error=0x%08lx\n", index, static_cast<unsigned long>(status));
            complete = false;
            break;
        }
        wprintf(L"adapter[%u] luid=%08lx:%08lx pci=%04x:%04x subsys=%08x rev=%02x "
                L"flags=0x%08x description=\"%ls\"\n",
                index, static_cast<unsigned long>(desc.AdapterLuid.HighPart),
                desc.AdapterLuid.LowPart, desc.VendorId, desc.DeviceId, desc.SubSysId,
                desc.Revision, desc.Flags, desc.Description);
        if (!report_outputs(adapter.Get(), index, primary, primary_matches))
            complete = false;
    }

    const BOOL current = factory->IsCurrent();
    complete = complete && current && !primary.empty() &&
               primary_count == 1 && primary_matches == 1;
    wprintf(L"factory_current=%d attached_gdi_primaries=%u matching_dxgi_outputs=%u evidence=%ls\n",
            current, primary_count, primary_matches, complete ? L"complete" : L"incomplete");
    return complete ? 0 : 1;
}
