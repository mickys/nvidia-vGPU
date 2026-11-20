// SPDX-License-Identifier: MIT
#include "osvgpu_active_display_paths.h"
#include <setupapi.h>
#include <cfgmgr32.h>
#include <wbemidl.h>
#include <dxgi.h>
#include <wrl/client.h>
#include <tuple>

using Microsoft::WRL::ComPtr;

struct DesktopPrimary {
    std::wstring name, gdi_id;
    LUID luid = {};
    UINT ordinal = 0;
    unsigned gdi_count = 0, output_count = 0;
};

static bool report_outputs(IDXGIAdapter1 *adapter, UINT adapter_index,
                           LUID luid, DesktopPrimary &primary)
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
        if (desc.AttachedToDesktop && primary.name == desc.DeviceName) {
            ++primary.output_count;
            primary.luid = luid;
            primary.ordinal = adapter_index;
        }
        wprintf(L"adapter[%u] output[%u] gdi=\"%ls\" attached=%d\n",
                adapter_index, index, desc.DeviceName, desc.AttachedToDesktop);
    }
}

static bool read_desktop_primary(DesktopPrimary &primary)
{
    ComPtr<IDXGIFactory1> factory;
    HRESULT status = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(status)) {
        wprintf(L"CreateDXGIFactory1 error=0x%08lx\n", static_cast<unsigned long>(status));
        return false;
    }

    for (DWORD index = 0; ; ++index) {
        DISPLAY_DEVICEW display = {};
        display.cb = sizeof(display);
        if (!EnumDisplayDevicesW(nullptr, index, &display, 0)) break;
        const bool attached = (display.StateFlags & DISPLAY_DEVICE_ATTACHED_TO_DESKTOP) != 0;
        const bool is_primary = (display.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0;
        if (attached && is_primary) {
            ++primary.gdi_count;
            primary.name = display.DeviceName;
            primary.gdi_id = display.DeviceID;
        }
        wprintf(L"gdi[%lu] name=\"%ls\" flags=0x%08lx attached=%d primary=%d id=\"%ls\"\n",
                index, display.DeviceName, display.StateFlags, attached, is_primary, display.DeviceID);
    }

    bool complete = true;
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
        if (!report_outputs(adapter.Get(), index, desc.AdapterLuid, primary))
            complete = false;
    }

    const BOOL current = factory->IsCurrent();
    complete = complete && current && !primary.name.empty() &&
               primary.gdi_count == 1 && primary.output_count == 1;
    wprintf(L"factory_current=%d attached_gdi_primaries=%u matching_dxgi_outputs=%u desktop_complete=%d\n",
            current, primary.gdi_count, primary.output_count, complete);
    return complete;
}

// Open the exact CCD interface and retrieve the devnode returned for it.
static std::wstring instance_from_interface(const std::wstring &path)
{
    if (path.empty()) return {};
    HDEVINFO devices = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (devices == INVALID_HANDLE_VALUE) {
        wprintf(L"SetupDiCreateDeviceInfoList error=%lu\n", GetLastError());
        return {};
    }

    SP_DEVICE_INTERFACE_DATA interface_data = {};
    interface_data.cbSize = sizeof(interface_data);
    SP_DEVINFO_DATA device = {};
    device.cbSize = sizeof(device);
    wchar_t instance[MAX_DEVICE_ID_LEN] = {};
    bool found = SetupDiOpenDeviceInterfaceW(devices, path.c_str(), 0, &interface_data);
    if (found) {
        // The sizing call also returns the associated device information.
        found = SetupDiGetDeviceInterfaceDetailW(devices, &interface_data, nullptr, 0,
                                                 nullptr, &device) ||
                GetLastError() == ERROR_INSUFFICIENT_BUFFER;
        found = found && SetupDiGetDeviceInstanceIdW(devices, &device, instance,
                                                     ARRAYSIZE(instance), nullptr);
    }
    if (!found) wprintf(L"interface_instance_error=%lu path=\"%ls\"\n",
                        GetLastError(), path.c_str());
    SetupDiDestroyDeviceInfoList(devices);
    return found ? instance : L"";
}

struct IdentifiedPath {
    PathIdentity identity;
    std::wstring instance;

    auto fields() const
    {
        return std::tie(identity.gdi, identity.source_interface, identity.target_interface,
                        identity.monitor, instance);
    }
};

static bool same_endpoint(LUID a, UINT32 id_a, LUID b, UINT32 id_b)
{
    return same_luid(a, b) && id_a == id_b;
}

static bool read_identities(const Snapshot &snapshot, std::vector<IdentifiedPath> &rows)
{
    rows.resize(snapshot.paths.size());
    bool complete = !rows.empty();
    for (size_t i = 0; i < rows.size(); ++i) {
        auto &row = rows[i];
        if (!report_path(snapshot, i, row.identity)) complete = false;
        row.instance = instance_from_interface(row.identity.source_interface);
        wprintf(L"path[%zu] source_instance=\"%ls\"\n", i, row.instance.c_str());
        const auto &path = snapshot.paths[i];
        if (row.instance.empty() || same_luid(path.sourceInfo.adapterId, {}) ||
            same_luid(path.targetInfo.adapterId, {}) || !(path.flags & DISPLAYCONFIG_PATH_ACTIVE))
            complete = false;
    }
    return complete;
}

static bool join_primary(const Snapshot &snapshot, const std::vector<IdentifiedPath> &rows,
                         const DesktopPrimary &primary)
{
    bool ambiguous = false;
    size_t primary_path = rows.size();
    unsigned primary_targets = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        const auto &row = rows[i];
        const auto &source = snapshot.paths[i].sourceInfo;
        const auto &target = snapshot.paths[i].targetInfo;
        for (size_t j = 0; j < i; ++j) {
            const auto &other = rows[j];
            const auto &other_source = snapshot.paths[j].sourceInfo;
            const auto &other_target = snapshot.paths[j].targetInfo;
            const bool same_source = same_endpoint(source.adapterId, source.id,
                                                   other_source.adapterId, other_source.id);
            if (same_endpoint(target.adapterId, target.id, other_target.adapterId, other_target.id)) {
                wprintf(L"path[%zu] duplicate_target_with=%zu\n", i, j);
                ambiguous = true;
            }
            if ((same_source && (row.identity.gdi != other.identity.gdi ||
                                 row.instance != other.instance ||
                                 row.identity.source_interface != other.identity.source_interface)) ||
                (!same_source && !row.identity.gdi.empty() && row.identity.gdi == other.identity.gdi)) {
                wprintf(L"path[%zu] ambiguous_source_with=%zu\n", i, j);
                ambiguous = true;
            }
        }

        if (primary.name.empty() || row.identity.gdi != primary.name) continue;
        if (!same_luid(source.adapterId, primary.luid)) {
            wprintf(L"path[%zu] primary_luid_mismatch\n", i);
            ambiguous = true;
        }
        primary_path = i;
        ++primary_targets;
    }

    if (primary_targets != 1) {
        wprintf(L"primary_targets=%u primary_join=%ls\n", primary_targets,
                primary_targets ? L"ambiguous_sink" : L"missing_source");
        return false;
    }
    const auto &identity = rows[primary_path];
    if (ambiguous || identity.instance.empty() || identity.identity.source_interface.empty())
        return false;
    wprintf(L"primary_path=%zu dxgi_ordinal=%u\n", primary_path, primary.ordinal);
    return true;
}

// A stable per-machine boot marker from the documented Windows WMI provider.
static HRESULT boot_identity(std::wstring &identity)
{
    ComPtr<IWbemLocator> locator;
    HRESULT status = CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER,
                                      IID_PPV_ARGS(&locator));
    if (FAILED(status)) return status;

    BSTR name_space = SysAllocString(L"ROOT\\CIMV2");
    if (!name_space) return E_OUTOFMEMORY;
    ComPtr<IWbemServices> services;
    status = locator->ConnectServer(name_space, nullptr, nullptr, nullptr,
                                    WBEM_FLAG_CONNECT_USE_MAX_WAIT, nullptr, nullptr, &services);
    SysFreeString(name_space);
    if (FAILED(status)) return status;
    status = CoSetProxyBlanket(services.Get(), RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr,
                               RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    if (FAILED(status)) return status;

    BSTR language = SysAllocString(L"WQL");
    BSTR query = SysAllocString(L"SELECT CSName, LastBootUpTime FROM Win32_OperatingSystem");
    ComPtr<IEnumWbemClassObject> results;
    status = language && query ? services->ExecQuery(language, query,
        WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &results) : E_OUTOFMEMORY;
    SysFreeString(query);
    SysFreeString(language);
    if (FAILED(status)) return status;

    ComPtr<IWbemClassObject> system;
    ULONG count = 0;
    status = results->Next(5000, 1, system.GetAddressOf(), &count);
    if (FAILED(status)) return status;
    if (count != 1) return E_FAIL;
    for (const auto *property : {L"CSName", L"LastBootUpTime"}) {
        VARIANT value = {};
        status = system->Get(property, 0, &value, nullptr, nullptr);
        if (SUCCEEDED(status)) {
            if (value.vt == VT_BSTR && value.bstrVal && SysStringLen(value.bstrVal))
                identity.append(value.bstrVal).append(L" ");
            else
                status = E_FAIL;
        }
        VariantClear(&value);
        if (FAILED(status)) return status;
    }
    return S_OK;
}

static bool report_boot(const wchar_t *phase, std::wstring &identity)
{
    const auto status = boot_identity(identity);
    SYSTEMTIME now = {};
    GetSystemTime(&now);
    wprintf(L"%ls utc=%04u-%02u-%02uT%02u:%02u:%02u.%03uZ boot_status=0x%08lx boot=\"%ls\"\n",
            phase, now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
            now.wMilliseconds, static_cast<unsigned long>(status), identity.c_str());
    return SUCCEEDED(status);
}

static const wchar_t *collect()
{
    DWORD session = 0;
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) {
        wprintf(L"session_error=%lu\n", GetLastError());
        return L"incomplete";
    }
    wprintf(L"session=%lu\n", session);

    std::wstring boot_before, boot_after;
    const bool boot_captured = report_boot(L"begin", boot_before);
    Snapshot before, after, confirmed;
    if (!read_active_paths(before, L"capture")) return L"capture_failed";

    std::vector<IdentifiedPath> first, second;
    DesktopPrimary primary, rechecked;
    const bool first_paths = read_identities(before, first);
    const bool first_desktop = read_desktop_primary(primary);
    if (!read_active_paths(after, L"recheck")) return L"confirmation_failed";
    const bool second_paths = read_identities(after, second);
    const bool second_desktop = read_desktop_primary(rechecked);
    if (!read_active_paths(confirmed, L"confirm")) return L"confirmation_failed";
    const bool boot_confirmed = report_boot(L"end", boot_after);

    if (!same_paths(before, after) || !same_paths(after, confirmed) ||
        primary.name != rechecked.name || primary.gdi_id != rechecked.gdi_id ||
        primary.gdi_count != rechecked.gdi_count || primary.output_count != rechecked.output_count ||
        primary.ordinal != rechecked.ordinal || !same_luid(primary.luid, rechecked.luid))
        return L"topology_changed";
    for (size_t i = 0; i < first.size(); ++i)
        if (first[i].fields() != second[i].fields()) return L"identity_changed";
    if (boot_captured && boot_confirmed && boot_before != boot_after) return L"boot_changed";

    const bool joined = first_desktop && second_desktop && join_primary(before, first, primary);
    return boot_captured && boot_confirmed && first_paths && second_paths && joined
        ? L"complete" : L"incomplete";
}

int main()
{
    const HRESULT status = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(status)) {
        wprintf(L"COM_error=0x%08lx evidence=incomplete\n", static_cast<unsigned long>(status));
        return 1;
    }
    const wchar_t *evidence = collect();
    CoUninitialize();
    wprintf(L"evidence=%ls\n", evidence);
    return wcscmp(evidence, L"complete") == 0 ? 0 : 1;
}
