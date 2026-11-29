// SPDX-License-Identifier: MIT
#define VK_NO_PROTOTYPES
#define WIN32_NO_STATUS
#include <dxgi1_4.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <bcrypt.h>
#include <psapi.h>
#include <setupapi.h>
#include <vulkan/vulkan.h>

#include <cstdio>
#include <string>
#include <vector>

#include "osvgpu_vulkan_wddm.hpp"

using copy_probe = NTSTATUS (WINAPI *)(VkInstance, LUID);

static bool reject(const wchar_t *stage)
{
    std::fwprintf(stderr, L"Rejected=%ls\n", stage);
    return false;
}

static bool hex(const wchar_t *text, size_t count, unsigned char *bytes)
{
    if (std::wcslen(text) != count * 2)
        return false;
    for (size_t i = 0; i < count * 2; ++i) {
        const wchar_t c = text[i];
        unsigned value;
        if (c >= L'0' && c <= L'9')
            value = c - L'0';
        else if (c >= L'a' && c <= L'f')
            value = c - L'a' + 10;
        else if (c >= L'A' && c <= L'F')
            value = c - L'A' + 10;
        else
            return false;
        if (i % 2 == 0)
            bytes[i / 2] = value << 4;
        else
            bytes[i / 2] |= value;
    }
    return true;
}

static bool parse_luid(const wchar_t *text, LUID &luid)
{
    if (std::wcslen(text) != 17 || text[8] != L':')
        return false;
    const std::wstring high(text, 8);
    unsigned char h[4], l[4];
    if (!hex(high.c_str(), 4, h) || !hex(text + 9, 4, l))
        return false;
    ULONG value = 0;
    for (unsigned i = 0; i < 4; ++i) {
        value = (value << 8) | h[i];
        luid.LowPart = (luid.LowPart << 8) | l[i];
    }
    luid.HighPart = static_cast<LONG>(value);
    return value || luid.LowPart;
}

struct locked_file {
    HANDLE handle = INVALID_HANDLE_VALUE;
    std::wstring path;

    ~locked_file()
    {
        if (handle != INVALID_HANDLE_VALUE)
            CloseHandle(handle);
    }

    bool open(const wchar_t *name)
    {
        // Restrict inputs to absolute drive paths and resolve reparse points
        // through the open handle. Deny writes and replacement while in use.
        if (std::wcslen(name) < 3 || name[1] != L':' || name[2] != L'\\')
            return false;
        handle = CreateFileW(name, GENERIC_READ, FILE_SHARE_READ, nullptr,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        wchar_t final_path[32768];
        if (handle == INVALID_HANDLE_VALUE || GetFileType(handle) != FILE_TYPE_DISK)
            return false;
        const DWORD n = GetFinalPathNameByHandleW(handle, final_path, ARRAYSIZE(final_path), 0);
        if (n < 7 || n >= ARRAYSIZE(final_path) || final_path[5] != L':')
            return false;
        path.assign(final_path, n);
        return true;
    }

    bool matches(const unsigned char (&expected)[32], const wchar_t *label) const
    {
        BCRYPT_ALG_HANDLE alg{};
        BCRYPT_HASH_HANDLE hash{};
        unsigned char digest[32]{}, buffer[16384];
        bool ok = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
                  BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0;
        while (ok) {
            DWORD size{};
            ok = ReadFile(handle, buffer, sizeof(buffer), &size, nullptr) &&
                 BCryptHashData(hash, buffer, size, 0) == 0;
            if (!size)
                break;
        }
        ok = ok && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0;
        if (hash)
            BCryptDestroyHash(hash);
        if (alg)
            BCryptCloseAlgorithmProvider(alg, 0);
        if (!ok)
            return reject(L"file hash");
        std::wprintf(L"%ls Path=%ls SHA256=", label, path.c_str());
        for (auto byte : digest)
            std::wprintf(L"%02x", static_cast<unsigned>(byte));
        std::wprintf(L"\n");
        return std::memcmp(digest, expected, sizeof(digest)) == 0;
    }
};

static bool same_file(const locked_file &a, const locked_file &b)
{
    BY_HANDLE_FILE_INFORMATION first{}, second{};
    return GetFileInformationByHandle(a.handle, &first) &&
           GetFileInformationByHandle(b.handle, &second) &&
           (first.nFileIndexHigh || first.nFileIndexLow) &&
           first.dwVolumeSerialNumber == second.dwVolumeSerialNumber &&
           first.nFileIndexHigh == second.nFileIndexHigh &&
           first.nFileIndexLow == second.nFileIndexLow;
}

#ifndef OSVGPU_COPY_PROBE_TEST
static bool adapter_service(LUID luid)
{
    DISPLAYCONFIG_ADAPTER_NAME name{};
    name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME;
    name.header.size = sizeof(name);
    name.header.adapterId = luid;
    if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS)
        return false;

    HDEVINFO devices = SetupDiCreateDeviceInfoList(nullptr, nullptr);
    if (devices == INVALID_HANDLE_VALUE)
        return false;
    SP_DEVICE_INTERFACE_DATA iface{sizeof(iface), {}, 0, 0};
    SP_DEVINFO_DATA device{sizeof(device), {}, 0, 0};
    DWORD size = 0;
    bool ok = SetupDiOpenDeviceInterfaceW(devices, name.adapterDevicePath, 0, &iface);
    if (ok) {
        ok = !SetupDiGetDeviceInterfaceDetailW(devices, &iface, nullptr, 0, &size, nullptr) &&
             GetLastError() == ERROR_INSUFFICIENT_BUFFER &&
             size >= sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    }
    if (ok) {
        std::vector<BYTE> storage(size);
        auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(storage.data());
        detail->cbSize = sizeof(*detail);
        wchar_t service[128]{};
        DWORD type = 0;
        ok = SetupDiGetDeviceInterfaceDetailW(devices, &iface, detail, size, nullptr, &device) &&
             SetupDiGetDeviceRegistryPropertyW(devices, &device, SPDRP_SERVICE, &type,
                 reinterpret_cast<BYTE *>(service), sizeof(service), &size) &&
             type == REG_SZ && size == sizeof(L"osvgpu-wddm") &&
             !std::memcmp(service, L"osvgpu-wddm", size);
    }
    SetupDiDestroyDeviceInfoList(devices);
    if (ok)
        std::wprintf(L"AdapterInterface=%ls Service=osvgpu-wddm\n", name.adapterDevicePath);
    return ok;
}

static bool miniport_path_matches(const wchar_t *raw, const locked_file &miniport)
{
    std::wstring path(raw);
    if (path.empty())
        return false;
    if (_wcsnicmp(raw, L"\\SystemRoot\\", 12) == 0) {
        wchar_t root[MAX_PATH];
        const UINT count = GetWindowsDirectoryW(root, ARRAYSIZE(root));
        if (!count || count >= ARRAYSIZE(root))
            return false;
        path.replace(0, 11, root);
    } else if (_wcsnicmp(raw, L"\\??\\", 4) == 0 || _wcsnicmp(raw, L"\\\\?\\", 4) == 0) {
        path.erase(0, 4);
    }
    locked_file resolved;
    return resolved.open(path.c_str()) && same_file(resolved, miniport);
}

static bool service_image_matches(const locked_file &miniport)
{
    wchar_t image[32768]{};
    DWORD size = sizeof(image);
    return RegGetValueW(HKEY_LOCAL_MACHINE,
        L"SYSTEM\\CurrentControlSet\\Services\\osvgpu-wddm", L"ImagePath",
        RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, image, &size) == ERROR_SUCCESS &&
        miniport_path_matches(image, miniport);
}

static bool enumerate_kernel_images(const locked_file &miniport)
{
    std::vector<LPVOID> modules(4096);
    DWORD needed = 0;
    if (!EnumDeviceDrivers(modules.data(), modules.size() * sizeof(LPVOID), &needed) ||
        !needed || needed > modules.size() * sizeof(LPVOID) || needed % sizeof(LPVOID))
        return false;
    unsigned matches = 0;
    for (size_t i = 0; i < needed / sizeof(LPVOID); ++i) {
        wchar_t base[MAX_PATH], raw[32768];
        const DWORD n = GetDeviceDriverBaseNameW(modules[i], base, ARRAYSIZE(base));
        if (!n || n >= ARRAYSIZE(base) - 1)
            return false;
        if (CompareStringOrdinal(base, -1, L"osvgpu-wddm.sys", -1, TRUE) != CSTR_EQUAL)
            continue;
        const DWORD length = GetDeviceDriverFileNameW(modules[i], raw, ARRAYSIZE(raw));
        if (!length || length >= ARRAYSIZE(raw) - 1)
            return false;
        if (!miniport_path_matches(raw, miniport))
            return false;
        ++matches;
    }
    return matches == 1;
}

static bool loaded_miniport(const locked_file &miniport)
{
    // Windows 11 24H2 requires enabled SeDebugPrivilege for image bases.
    HANDLE token{};
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token))
        return false;
    TOKEN_PRIVILEGES wanted{}, previous{};
    DWORD size = sizeof(previous);
    wanted.PrivilegeCount = 1;
    wanted.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    const bool enabled = LookupPrivilegeValueW(nullptr, SE_DEBUG_NAME, &wanted.Privileges[0].Luid) &&
        AdjustTokenPrivileges(token, FALSE, &wanted, sizeof(previous), &previous, &size) &&
        GetLastError() == ERROR_SUCCESS;
    const bool matched = enabled && enumerate_kernel_images(miniport);
    const bool restored = !enabled ||
        (AdjustTokenPrivileges(token, FALSE, &previous, 0, nullptr, nullptr) &&
         GetLastError() == ERROR_SUCCESS);
    CloseHandle(token);
    return matched && restored;
}

static bool confirm_adapter(LUID luid, const locked_file &miniport)
{
    IDXGIFactory4 *factory{};
    if (CreateDXGIFactory1(IID_IDXGIFactory4, reinterpret_cast<void **>(&factory)) != S_OK)
        return reject(L"DXGI factory");
    IDXGIAdapter1 *adapter{};
    const HRESULT found = factory->EnumAdapterByLuid(luid, IID_IDXGIAdapter1,
                                                    reinterpret_cast<void **>(&adapter));
    factory->Release();
    if (found != S_OK)
        return reject(L"exact DXGI LUID");
    DXGI_ADAPTER_DESC1 desc{};
    const bool candidate = adapter->GetDesc1(&desc) == S_OK && osvgpu_wddm_candidate(desc, luid);
    adapter->Release();
    if (!candidate || !adapter_service(luid))
        return reject(L"DXGI identity or device service");
    if (!service_image_matches(miniport) || !loaded_miniport(miniport))
        return reject(L"configured or loaded miniport image");

    D3DKMT_OPENADAPTERFROMLUID open{};
    open.AdapterLuid = luid;
    NTSTATUS status = D3DKMTOpenAdapterFromLuid(&open);
    if (status != 0 || !open.hAdapter) {
        std::fwprintf(stderr, L"OpenAdapter NTSTATUS=0x%08lx\n", static_cast<ULONG>(status));
        return false;
    }
    osvgpu_umd_adapter_info info{};
    D3DKMT_QUERYADAPTERINFO query{open.hAdapter, KMTQAITYPE_UMDRIVERPRIVATE, &info, sizeof(info)};
    status = D3DKMTQueryAdapterInfo(&query);
    D3DKMT_CLOSEADAPTER close{open.hAdapter};
    const NTSTATUS closed = D3DKMTCloseAdapter(&close);
    std::wprintf(L"AdapterQuery NTSTATUS=0x%08lx Close NTSTATUS=0x%08lx Features=0x%08lx\n",
                 static_cast<ULONG>(status), static_cast<ULONG>(closed),
                 static_cast<ULONG>(info.features));
    return status == 0 && closed == 0 && info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC &&
           info.version == OSVGPU_UMD_ADAPTER_INFO_VERSION &&
           osvgpu_umd_adapter_info_check_size(&info) &&
           info.device_id == 0x26b1 && (info.features & OSVGPU_UMD_FEATURE_VULKAN_BUFFER_COPY);
}
#else
static bool confirm_adapter(LUID luid, const locked_file &)
{
    return luid.HighPart == -37 && luid.LowPart == 0x12ab3456;
}
#endif

template <typename T, typename U>
static T owned_proc(HMODULE module, U proc)
{
    HMODULE owner{};
    if (!proc || !GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                    GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                    reinterpret_cast<LPCWSTR>(proc), &owner) || owner != module)
        return nullptr;
    return reinterpret_cast<T>(reinterpret_cast<void *>(proc));
}

static bool run_copy(HMODULE module, LUID luid)
{
    const auto probe = owned_proc<copy_probe>(module, GetProcAddress(module, "osvgpu_vulkan_probe_wddm"));
    const auto gipa = owned_proc<PFN_vkGetInstanceProcAddr>(module, GetProcAddress(module, "vk_icdGetInstanceProcAddr"));
    if (!probe || !gipa)
        return reject(L"private export or ICD GIPA");
    const auto create = owned_proc<PFN_vkCreateInstance>(module, gipa(nullptr, "vkCreateInstance"));
    if (!create)
        return reject(L"ICD create dispatch");
    VkInstanceCreateInfo args{};
    args.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    VkInstance instance{};
    const VkResult created = create(&args, nullptr, &instance);
    if (created != VK_SUCCESS || !instance) {
        std::fwprintf(stderr, L"CreateInstance VkResult=%d\n", static_cast<int>(created));
        return false;
    }
    const auto destroy = owned_proc<PFN_vkDestroyInstance>(module, gipa(instance, "vkDestroyInstance"));
    if (!destroy || gipa(instance, "osvgpu_vulkan_probe_wddm"))
        return reject(L"ICD instance dispatch");

    const NTSTATUS status = probe(instance, luid);
    destroy(instance, nullptr);
    std::wprintf(L"PrivateCopy NTSTATUS=0x%08lx VerifiedReadbackBytes=%u\n",
                 static_cast<ULONG>(status), status == 0 ? osvgpu_probe_buffer_bytes : 0);
    return status == 0;
}

int wmain(int argc, wchar_t **argv)
{
#ifdef OSVGPU_COPY_PROBE_TEST
    if (argc == 4 && std::wcscmp(argv[1], L"--test-file-identity") == 0) {
        locked_file first, second;
        if (!first.open(argv[2]) || !second.open(argv[3]) ||
            !same_file(first, first) || same_file(first, second))
            return 1;
        std::wprintf(L"Distinct file IDs rejected\n");
        return 0;
    }
#endif

#ifdef OSVGPU_COPY_PROBE_TEST
    std::wprintf(L"Execution=offline-fixture\n");
#else
    std::wprintf(L"Execution=native-wddm\n");
#endif
    LUID luid{};
    unsigned char icd_hash[32], miniport_hash[32];
    if (argc != 6 || !parse_luid(argv[1], luid) ||
        !hex(argv[3], 32, icd_hash) || !hex(argv[5], 32, miniport_hash)) {
        std::fwprintf(stderr, L"Usage: osvgpu-vulkan-copy-probe.exe HIGH:LOW <abs-icd-dll> <icd-sha256> <abs-loaded-sys> <sys-sha256>\n");
        return 2;
    }
    std::wprintf(L"LUID=%08lx:%08lx\n", static_cast<ULONG>(luid.HighPart), luid.LowPart);
    locked_file icd, miniport;
    if (!icd.open(argv[2]) || !icd.matches(icd_hash, L"ICD") ||
        !miniport.open(argv[4]) || !miniport.matches(miniport_hash, L"Miniport"))
        return reject(L"image path or SHA256"), 1;
    if (!confirm_adapter(luid, miniport))
        return reject(L"adapter preflight"), 1;

    const HMODULE module = LoadLibraryExW(icd.path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module)
        return reject(L"load pinned ICD"), 1;
    wchar_t loaded_path[32768];
    const DWORD n = GetModuleFileNameW(module, loaded_path, ARRAYSIZE(loaded_path));
    const wchar_t *reported = loaded_path;
    if (n >= 4 && std::wcsncmp(reported, L"\\\\?\\", 4) == 0)
        reported += 4;
    locked_file loaded;
    const bool result = n && n < ARRAYSIZE(loaded_path) && loaded.open(reported) &&
                        same_file(loaded, icd) && run_copy(module, luid);
    FreeLibrary(module);
    if (!result)
        return reject(L"private copy qualification"), 1;
    return 0;
}
