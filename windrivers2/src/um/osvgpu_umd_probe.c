#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "osvgpu/umd_protocol.h"

typedef struct { PVOID handle; } osvgpu_d3d_runtime_handle;
typedef struct { PVOID pDrvPrivate; } osvgpu_d3d_driver_handle;
typedef struct { ULONG hAdapter; } osvgpu_close_adapter_args;
typedef struct {
    ULONG adapter;
    LUID adapter_luid;
    ULONG number_of_sources;
    BOOL precise_present_regions_preferred;
} osvgpu_adapter_info;
typedef struct {
    ULONG number_of_adapters;
    osvgpu_adapter_info *adapters;
} osvgpu_enum_adapters2;
typedef struct {
    LUID adapter_luid;
    ULONG adapter;
} osvgpu_open_adapter_luid;
typedef struct {
    ULONG adapter;
    ULONG type;
    PVOID private_data;
    ULONG private_data_size;
} osvgpu_query_adapter_info_args;
typedef struct {
    ULONG version;
    WCHAR file_name[260];
} osvgpu_umd_filename_info;
typedef struct { ULONG value; } osvgpu_adapter_type;
typedef struct {
    WCHAR adapter[260];
    WCHAR bios[260];
    WCHAR dac[260];
    WCHAR chip[260];
} osvgpu_adapter_registry_info;
typedef struct {
    PVOID private_data;
    ULONG private_data_size;
} osvgpu_d3d_query_adapter_info;
typedef struct {
    osvgpu_d3d_runtime_handle hRTAdapter;
    osvgpu_d3d_driver_handle hAdapter;
    UINT interface_version;
    UINT runtime_version;
    const VOID *adapter_callbacks;
    union {
        PVOID adapter_funcs;
        PVOID adapter_funcs2;
    };
} osvgpu_d3d_open_adapter;
typedef SIZE_T (APIENTRY *osvgpu_calc_size_fn)(
    osvgpu_d3d_driver_handle, const VOID *);
typedef HRESULT (APIENTRY *osvgpu_create_device_fn)(
    osvgpu_d3d_driver_handle, VOID *);
typedef HRESULT (APIENTRY *osvgpu_close_adapter_fn)(
    osvgpu_d3d_driver_handle);
typedef HRESULT (APIENTRY *osvgpu_get_versions_fn)(
    osvgpu_d3d_driver_handle, UINT32 *, UINT64 *);
typedef HRESULT (APIENTRY *osvgpu_get_caps_fn)(
    osvgpu_d3d_driver_handle, const VOID *);
typedef struct {
    osvgpu_calc_size_fn calc_private_device_size;
    osvgpu_create_device_fn create_device;
    osvgpu_close_adapter_fn close_adapter;
    osvgpu_get_versions_fn get_supported_versions;
    osvgpu_get_caps_fn get_caps;
} osvgpu_d3d_adapter_funcs2;

typedef LONG (WINAPI *osvgpu_enum_adapters2_fn)(
    const osvgpu_enum_adapters2 *args);
typedef LONG (WINAPI *osvgpu_open_adapter_luid_fn)(
    osvgpu_open_adapter_luid *args);
typedef LONG (WINAPI *osvgpu_close_adapter_kmt_fn)(
    const osvgpu_close_adapter_args *args);
typedef LONG (WINAPI *osvgpu_query_adapter_info_fn)(
    const osvgpu_query_adapter_info_args *args);
typedef HRESULT (APIENTRY *osvgpu_query_adapter_info_cb_fn)(
    HANDLE adapter, const osvgpu_d3d_query_adapter_info *args);
typedef HRESULT (APIENTRY *osvgpu_open_adapter10_2_fn)(
    osvgpu_d3d_open_adapter *args);
typedef struct {
    osvgpu_query_adapter_info_cb_fn query_adapter_info;
    PVOID get_multisample_methods;
} osvgpu_d3d_adapter_callbacks;

static osvgpu_query_adapter_info_fn g_query_adapter_info;
static osvgpu_umd_adapter_info g_last_info;

static BOOL load_proc(HMODULE module, const char *name, void *target,
                      SIZE_T target_size)
{
    FARPROC address = GetProcAddress(module, name);
    if (address == NULL || target_size != sizeof(address)) {
        fwprintf(stderr, L"missing export %S (address=%p size=%zu/%zu)\n",
                 name, address, target_size, sizeof(address));
        return FALSE;
    }
    memcpy(target, &address, target_size);
    return TRUE;
}

static HRESULT APIENTRY query_adapter_info_cb(
    HANDLE adapter_handle, const osvgpu_d3d_query_adapter_info *query)
{
    osvgpu_query_adapter_info_args args = {0};
    LONG status;

    if (query == NULL || query->private_data == NULL ||
        (query->private_data_size != OSVGPU_UMD_ADAPTER_INFO_BASE_BYTES &&
         query->private_data_size != sizeof(osvgpu_umd_adapter_info)))
        return E_INVALIDARG;
    args.adapter = (ULONG)(ULONG_PTR)adapter_handle;
    args.type = 0; /* DXGKQAITYPE_UMDRIVERPRIVATE */
    args.private_data = query->private_data;
    args.private_data_size = query->private_data_size;
    status = g_query_adapter_info(&args);
    fwprintf(stderr, L"  private QAI: status=0x%08lX bytes=%lu magic=0x%08lX version=%lu size=%lu devid=0x%08lX features=0x%08lX\n",
             (ULONG)status, query->private_data_size,
             ((osvgpu_umd_adapter_info *)query->private_data)->magic,
             ((osvgpu_umd_adapter_info *)query->private_data)->version,
             ((osvgpu_umd_adapter_info *)query->private_data)->size,
             ((osvgpu_umd_adapter_info *)query->private_data)->device_id,
             ((osvgpu_umd_adapter_info *)query->private_data)->features);
    if (status >= 0) {
        /* A copy in the full form, kept only if its reply size fits the request
         * and passes the size check the other readers use. That check clears
         * features3 for the 24-byte form: the miniport did not write the
         * caller's buffer past the size its reply reports. The request is 24
         * or 28 bytes, checked above. */
        osvgpu_umd_adapter_info reply;
        memset(&reply, 0, sizeof(reply));
        memcpy(&reply, query->private_data, query->private_data_size);
        if (reply.size <= query->private_data_size &&
            osvgpu_umd_adapter_info_check_size(&reply))
            g_last_info = reply;
        else
            memset(&g_last_info, 0, sizeof(g_last_info));
    }
    return status >= 0 ? S_OK : (HRESULT)status;
}

int wmain(int argc, wchar_t **argv)
{
    osvgpu_adapter_info adapters[32] = {0};
    osvgpu_enum_adapters2 enum_args = {_countof(adapters), adapters};
    osvgpu_d3d_adapter_callbacks callbacks = {query_adapter_info_cb, NULL};
    HMODULE gdi32 = NULL, umd = NULL;
    osvgpu_enum_adapters2_fn enum_adapters = NULL;
    osvgpu_open_adapter_luid_fn open_adapter_luid = NULL;
    osvgpu_close_adapter_kmt_fn close_adapter_kmt = NULL;
    osvgpu_open_adapter10_2_fn open_adapter10_2 = NULL;
    ULONG i;
    int result = 1;

    if (argc != 2) {
        fwprintf(stderr, L"usage: osvgpu-umd-probe.exe <path-to-umd-dll>\n");
        return 2;
    }
    gdi32 = LoadLibraryW(L"gdi32.dll");
    umd = LoadLibraryW(argv[1]);
    if (gdi32 == NULL || umd == NULL ||
        !load_proc(gdi32, "D3DKMTEnumAdapters2", &enum_adapters,
                   sizeof(enum_adapters)) ||
        !load_proc(gdi32, "D3DKMTOpenAdapterFromLuid", &open_adapter_luid,
                   sizeof(open_adapter_luid)) ||
        !load_proc(gdi32, "D3DKMTCloseAdapter", &close_adapter_kmt,
                   sizeof(close_adapter_kmt)) ||
        !load_proc(gdi32, "D3DKMTQueryAdapterInfo", &g_query_adapter_info,
                   sizeof(g_query_adapter_info)) ||
        !load_proc(umd, "OpenAdapter10_2", &open_adapter10_2,
                   sizeof(open_adapter10_2))) {
        fwprintf(stderr, L"Unable to load D3DKMT or OSVGPU UMD exports.\n");
        result = 3;
        goto cleanup;
    }

    if (enum_adapters(&enum_args) < 0 ||
        enum_args.number_of_adapters > _countof(adapters)) {
        fwprintf(stderr, L"D3DKMT adapter enumeration failed.\n");
        result = 3;
        goto cleanup;
    }
    for (i = 0; i < enum_args.number_of_adapters; ++i) {
        osvgpu_open_adapter_luid open_args = {0};
        osvgpu_close_adapter_args close_args = {0};
        osvgpu_d3d_adapter_funcs2 funcs = {0};
        osvgpu_d3d_open_adapter args = {0};
        UINT32 version_count = 8;
        UINT64 supported_versions[8] = {0};
        LONG open_status;
        HRESULT hr;
        osvgpu_umd_filename_info driver_name = {2, {0}};
        osvgpu_adapter_type adapter_type = {0};
        osvgpu_adapter_registry_info adapter_registry = {0};
        osvgpu_query_adapter_info_args name_query = {0};

        open_args.adapter_luid = adapters[i].adapter_luid;
        open_status = open_adapter_luid(&open_args);
        if (open_status < 0) {
            fwprintf(stderr, L"adapter %lu LUID %08lX:%08lX open failed 0x%08lX\n",
                     i, adapters[i].adapter_luid.HighPart,
                     adapters[i].adapter_luid.LowPart, (ULONG)open_status);
            continue;
        }
        name_query.adapter = open_args.adapter;
        name_query.type = 1; /* KMTQAITYPE_UMDRIVERNAME */
        name_query.private_data = &driver_name;
        name_query.private_data_size = sizeof(driver_name);
        if (g_query_adapter_info(&name_query) >= 0)
            fwprintf(stderr, L"  DX11 UMD: %ls\n", driver_name.file_name);
        name_query.type = 8; /* KMTQAITYPE_ADAPTERREGISTRYINFO */
        name_query.private_data = &adapter_registry;
        name_query.private_data_size = sizeof(adapter_registry);
        {
            LONG reg_status = g_query_adapter_info(&name_query);
            fwprintf(stderr, L"  registry info query=0x%08lX adapter=%ls chip=%ls\n",
                     (ULONG)reg_status, adapter_registry.adapter,
                     adapter_registry.chip);
        }
        name_query.type = 15; /* KMTQAITYPE_ADAPTERTYPE */
        name_query.private_data = &adapter_type;
        name_query.private_data_size = sizeof(adapter_type);
        {
            LONG type_status = g_query_adapter_info(&name_query);
            fwprintf(stderr, L"  adapter type query=0x%08lX flags=0x%08lX\n",
                     (ULONG)type_status, adapter_type.value);
        }
        args.hRTAdapter.handle = (PVOID)(ULONG_PTR)open_args.adapter;
        args.interface_version = (10u << 16) | 2u;
        args.runtime_version = 1;
        args.adapter_callbacks = &callbacks;
        args.adapter_funcs2 = &funcs;
        hr = open_adapter10_2(&args);
        fwprintf(stderr, L"adapter %lu LUID %08lX:%08lX UMD open => 0x%08lX, KMT=%lu\n",
                 i, adapters[i].adapter_luid.HighPart,
                 adapters[i].adapter_luid.LowPart, (ULONG)hr, open_args.adapter);
        if (SUCCEEDED(hr)) {
            if (args.hAdapter.pDrvPrivate == NULL ||
                funcs.get_supported_versions == NULL ||
                funcs.close_adapter == NULL ||
                g_last_info.magic != OSVGPU_UMD_ADAPTER_INFO_MAGIC ||
                g_last_info.version != OSVGPU_UMD_ADAPTER_INFO_VERSION ||
                g_last_info.device_id != 0x26b1u ||
                (g_last_info.features & OSVGPU_UMD_FEATURE_COPY_PAGE) == 0) {
                fwprintf(stderr, L"OpenAdapter10_2 returned an incomplete adapter table.\n");
                close_args.hAdapter = open_args.adapter;
                (void)close_adapter_kmt(&close_args);
                result = 4;
                goto cleanup;
            }
            hr = funcs.get_supported_versions(args.hAdapter, &version_count,
                                              supported_versions);
            if (FAILED(hr) || version_count != 0) {
                fwprintf(stderr, L"UMD advertised an unsupported D3D device version.\n");
                (void)funcs.close_adapter(args.hAdapter);
                close_args.hAdapter = open_args.adapter;
                (void)close_adapter_kmt(&close_args);
                result = 4;
                goto cleanup;
            }
            wprintf(L"UMD/KMD handshake succeeded: device=0x%04lX features=0x%08lX; no D3D device version advertised yet.\n",
                    g_last_info.device_id, g_last_info.features);
            (void)funcs.close_adapter(args.hAdapter);
            close_args.hAdapter = open_args.adapter;
            (void)close_adapter_kmt(&close_args);
            result = 0;
            goto cleanup;
        }
        close_args.hAdapter = open_args.adapter;
        (void)close_adapter_kmt(&close_args);
    }
    fwprintf(stderr, L"No adapter completed the UMD/KMD private handshake.\n");
    result = 5;

cleanup:
    if (umd != NULL)
        FreeLibrary(umd);
    if (gdi32 != NULL)
        FreeLibrary(gdi32);
    return result;
}
