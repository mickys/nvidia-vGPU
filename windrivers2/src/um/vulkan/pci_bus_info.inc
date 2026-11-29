// SPDX-License-Identifier: MIT
// Included by osvgpu_vulkan_icd.cpp for the Windows ICD.
[[maybe_unused]] static bool physical_pci_address(LUID luid, D3DKMT_ADAPTERADDRESS &address, uint32_t &domain)
{
    const auto &calls = transfer_calls();
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = luid;
    if (calls.open_adapter(&adapter) != STATUS_SUCCESS || !adapter.hAdapter)
        return false;
    D3DKMT_QUERYADAPTERINFO query{adapter.hAdapter, KMTQAITYPE_ADAPTERADDRESS, &address, sizeof(address)};
    const NTSTATUS address_status = calls.query_adapter(&query);
    wchar_t key[MAX_DEVICE_ID_LEN * 2]{};
    UINT length = std::size(key);
    D3DKMT_QUERY_PHYSICAL_ADAPTER_PNP_KEY pnp{};
    pnp.PnPKeyType = D3DKMT_PNP_KEY_HARDWARE;
    pnp.pDest = key;
    pnp.pCchDest = &length;
    query.Type = KMTQAITYPE_PHYSICALADAPTERPNPKEY;
    query.pPrivateDriverData = &pnp;
    query.PrivateDriverDataSize = sizeof(pnp);
    const NTSTATUS pnp_status = calls.query_adapter(&query);
    const D3DKMT_CLOSEADAPTER close{adapter.hAdapter};
    const NTSTATUS close_status = calls.close_adapter(&close);
    if (address_status != STATUS_SUCCESS || pnp_status != STATUS_SUCCESS ||
        close_status != STATUS_SUCCESS || !length || length > std::size(key) || key[length - 1])
        return false;

    // A hardware key can include the registry prefix and Device Parameters.
    wchar_t *id = key;
    if (auto *enumerator = std::wcsstr(key, L"\\Enum\\")) id = enumerator + 6;
    if (_wcsnicmp(id, L"PCI\\", 4)) return false;
    auto *device = std::wcschr(id + 4, L'\\');
    if (!device) return false;
    if (auto *subkey = std::wcschr(device + 1, L'\\')) *subkey = 0;

    HMODULE config = LoadLibraryExW(L"cfgmgr32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!config) return false;
    const auto locate = reinterpret_cast<decltype(&CM_Locate_DevNodeW)>(
        reinterpret_cast<void *>(GetProcAddress(config, "CM_Locate_DevNodeW")));
    const auto get = reinterpret_cast<decltype(&CM_Get_DevNode_PropertyW)>(
        reinterpret_cast<void *>(GetProcAddress(config, "CM_Get_DevNode_PropertyW")));
    constexpr DEVPROPKEY location_key = {
        {0xa45c254e, 0xdf1c, 0x4efd, {0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0}}, 15
    }; // DEVPKEY_Device_LocationInfo
    DEVINST node{};
    DEVPROPTYPE type{};
    wchar_t location[256]{};
    ULONG size = sizeof(location);
    const bool found = locate && get && locate(&node, id, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS &&
        get(node, &location_key, &type, reinterpret_cast<PBYTE>(location), &size, 0) == CR_SUCCESS &&
        type == DEVPROP_TYPE_STRING;
    FreeLibrary(config);
    if (!found) return false;

    // These are the documented Windows single- and multi-segment layouts.
    unsigned segment = 0, bus = 0, device_number = 0, function = 0;
    wchar_t extra;
    if (std::swscanf(location, L"PCI segment %u bus %u, device %u, function %u %lc",
            &segment, &bus, &device_number, &function, &extra) != 4) {
        segment = 0;
        if (std::swscanf(location, L"PCI bus %u, device %u, function %u %lc",
                &bus, &device_number, &function, &extra) != 3)
            return false;
    }
    if (segment > 0xffff || bus > 255 || device_number > 31 || function > 7 ||
        bus != address.BusNumber || device_number != address.DeviceNumber ||
        function != address.FunctionNumber)
        return false;
    domain = segment;
    return true;
}
