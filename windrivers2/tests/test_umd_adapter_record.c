// SPDX-License-Identifier: MIT
// Direct3D adapter open against the two forms of the adapter record, through
// the exported entry points OpenAdapter (D3D9), OpenAdapter10 and
// OpenAdapter10_2 (D3D10/11).
//
// Offline (no arguments): loads osvgpu-wddm-umd.dll next to the test. The
//   runtime's query callback stands in for a miniport that answers with the
//   full 28-byte record, with the 24-byte base form of a miniport built before
//   features3 (the bytes it did not write come back stale), or with a record of
//   an unknown size, which every entry point must refuse.
// On a guest: --kernel <umd.dll> loads any build of the UMD, and its query goes
//   to the installed miniport through D3DKMTQueryAdapterInfo, with exactly the
//   size that UMD asks for, as the Direct3D runtime does. --expect-refused
//   inverts the expected result (a negative control).
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <d3d9.h>
#include <d3d10umddi.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
#include "osvgpu/umd_protocol.h"

typedef struct { UINT hAdapter; } kmt_close;
typedef struct { LUID luid; UINT hAdapter; } kmt_open;
typedef struct { UINT hAdapter; UINT type; void *data; UINT bytes; } kmt_query;
typedef LONG (WINAPI *kmt_open_fn)(kmt_open *);
typedef LONG (WINAPI *kmt_close_fn)(const kmt_close *);
typedef LONG (WINAPI *kmt_query_fn)(const kmt_query *);

static const HANDLE runtime_handle = (HANDLE)(UINT_PTR)42;
static int kernel;                  /* query the installed miniport */
static kmt_query_fn query_kernel;
static UINT kernel_adapter;
static UINT miniport_bytes;         /* offline: the size the miniport answers */
static unsigned queries;
static UINT asked_bytes, reported_size;
static LONG query_status;
static unsigned failures;

static HRESULT APIENTRY query_info(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *query)
{
    if (handle != runtime_handle || query->pPrivateDriverData == NULL ||
        query->PrivateDriverDataSize < 24u || query->PrivateDriverDataSize > 64u)
        return E_INVALIDARG;
    ++queries;
    asked_bytes = query->PrivateDriverDataSize;
    reported_size = 0;
    if (kernel) {
        kmt_query args = {kernel_adapter, 0 /* KMTQAITYPE_UMDRIVERPRIVATE */,
            query->pPrivateDriverData, query->PrivateDriverDataSize};
        query_status = query_kernel(&args);
        if (query_status < 0)
            return (HRESULT)query_status;
    } else {
        osvgpu_umd_adapter_info record = {
            .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC,
            .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
            .size = miniport_bytes,
            .device_id = 0x26b1,
            .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR | OSVGPU_UMD_FEATURE_COPY_PAGE,
        };
        if (query->PrivateDriverDataSize != sizeof(record))
            return E_INVALIDARG;
        memset(query->pPrivateDriverData, 0xa5, sizeof(record));
        memcpy(query->pPrivateDriverData, &record,
               miniport_bytes < sizeof(record) ? miniport_bytes : sizeof(record));
        query_status = 0;
    }
    memcpy(&reported_size, (const char *)query->pPrivateDriverData + 8, sizeof(reported_size));
    return S_OK;
}

static void report(const char *entry, HRESULT opened, int expect_open, HRESULT refusal,
                   HRESULT closed)
{
    const int ok = expect_open ? opened == S_OK && closed == S_OK :
        opened == refusal || (kernel && FAILED(opened));
    if (!ok)
        ++failures;
    printf("%s %s: asked=%u query-status=0x%08lx record-size=%u open=0x%08lx close=0x%08lx "
           "expected=%s\n", ok ? "PASS" : "FAIL", entry, asked_bytes,
           (unsigned long)query_status, reported_size, (unsigned long)opened,
           (unsigned long)closed, expect_open ? "open" : "refused");
}

static void open_d3d9(HMODULE dll, int expect_open)
{
    PFND3DDDI_OPENADAPTER open =
        (PFND3DDDI_OPENADAPTER)(void *)GetProcAddress(dll, "OpenAdapter");
    D3DDDI_ADAPTERCALLBACKS callbacks = {.pfnQueryAdapterInfoCb = query_info};
    D3DDDI_ADAPTERFUNCS funcs = {0};
    D3DDDIARG_OPENADAPTER args = {
        .hAdapter = runtime_handle, .Interface = 9,
        .pAdapterCallbacks = &callbacks, .pAdapterFuncs = &funcs,
    };
    HRESULT opened, closed = E_FAIL;
    asked_bytes = reported_size = 0;
    if (!open) {
        ++failures;
        puts("FAIL OpenAdapter is not exported");
        return;
    }
    opened = open(&args);
    if (SUCCEEDED(opened) && funcs.pfnCloseAdapter)
        closed = funcs.pfnCloseAdapter(args.hAdapter);
    report("OpenAdapter (D3D9)", opened, expect_open, D3DERR_NOTAVAILABLE, closed);
}

static void open_d3d10(HMODULE dll, const char *name, int expect_open)
{
    PFND3D10DDI_OPENADAPTER open = (PFND3D10DDI_OPENADAPTER)(void *)GetProcAddress(dll, name);
    D3DDDI_ADAPTERCALLBACKS callbacks = {.pfnQueryAdapterInfoCb = query_info};
    union { D3D10DDI_ADAPTERFUNCS v1; D3D10_2DDI_ADAPTERFUNCS v2; } funcs;
    D3D10DDIARG_OPENADAPTER args;
    HRESULT opened, closed = E_FAIL;
    const int two = !strcmp(name, "OpenAdapter10_2");
    memset(&funcs, 0, sizeof(funcs));
    memset(&args, 0, sizeof(args));
    args.hRTAdapter.handle = runtime_handle;
    args.Interface = (10u << 16) | 2u;
    args.Version = 1;
    args.pAdapterCallbacks = &callbacks;
    if (two)
        args.pAdapterFuncs_2 = &funcs.v2;
    else
        args.pAdapterFuncs = &funcs.v1;
    asked_bytes = reported_size = 0;
    if (!open) {
        ++failures;
        printf("FAIL %s is not exported\n", name);
        return;
    }
    opened = open(&args);
    if (SUCCEEDED(opened)) {
        PFND3D10DDI_CLOSEADAPTER close =
            two ? funcs.v2.pfnCloseAdapter : funcs.v1.pfnCloseAdapter;
        if (close)
            closed = close(args.hAdapter);
    }
    report(name, opened, expect_open, DXGI_ERROR_UNSUPPORTED, closed);
}

static void open_all(HMODULE dll, int expect_open)
{
    open_d3d9(dll, expect_open);
    open_d3d10(dll, "OpenAdapter10", expect_open);
    open_d3d10(dll, "OpenAdapter10_2", expect_open);
}

static int open_kernel_adapter(void)
{
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    kmt_open_fn open;
    IDXGIFactory1 *factory = NULL;
    IDXGIAdapter1 *adapter = NULL;
    UINT i, found = 0;
    LUID luid = {0, 0};
    if (!gdi)
        return 0;
    open = (kmt_open_fn)(void *)GetProcAddress(gdi, "D3DKMTOpenAdapterFromLuid");
    query_kernel = (kmt_query_fn)(void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo");
    if (!open || !query_kernel ||
        FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&factory)))
        return 0;
    for (i = 0; IDXGIFactory1_EnumAdapters1(factory, i, &adapter) == S_OK; ++i) {
        DXGI_ADAPTER_DESC1 desc;
        if (IDXGIAdapter1_GetDesc1(adapter, &desc) == S_OK && desc.VendorId == 0x10de &&
            desc.DeviceId == 0x26b1) {
            luid = desc.AdapterLuid;
            ++found;
        }
        IDXGIAdapter1_Release(adapter);
    }
    IDXGIFactory1_Release(factory);
    if (found != 1)
        return 0;
    {
        kmt_open args = {luid, 0};
        if (open(&args) < 0)
            return 0;
        kernel_adapter = args.hAdapter;
    }
    return 1;
}

int wmain(int argc, wchar_t **argv)
{
    HMODULE dll;
    int expect_open = 1;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc >= 3 && !wcscmp(argv[1], L"--kernel")) {
        kernel = 1;
        if (argc == 4 && !wcscmp(argv[3], L"--expect-refused"))
            expect_open = 0;
        else if (argc != 3)
            return 2;
    } else if (argc != 1) {
        fputs("usage: [--kernel <umd.dll> [--expect-refused]]\n", stderr);
        return 2;
    }
    /* A UMD given by path may need DLLs that ship beside it, as in a driver
     * package. */
    dll = kernel ? LoadLibraryExW(argv[2], NULL, LOAD_WITH_ALTERED_SEARCH_PATH) :
        LoadLibraryW(L"osvgpu-wddm-umd.dll");
    if (!dll) {
        printf("RESULT fail: LoadLibrary error %lu\n", GetLastError());
        return 1;
    }
    if (kernel) {
        if (!open_kernel_adapter()) {
            puts("RESULT fail: no single 10de:26b1 adapter");
            return 1;
        }
        puts("mode=installed miniport");
        open_all(dll, expect_open);
    } else {
        static const struct { UINT bytes; int expect_open; } miniports[] = {
            {28u, 1}, {24u, 1}, {20u, 0}, {26u, 0}, {32u, 0}, {28u, 1},
        };
        size_t i;
        puts("mode=offline (stand-in miniport)");
        for (i = 0; i < sizeof(miniports) / sizeof(miniports[0]); ++i) {
            miniport_bytes = miniports[i].bytes;
            printf("miniport record=%u\n", miniport_bytes);
            open_all(dll, miniports[i].expect_open);
        }
    }
    printf("RESULT %s: queries=%u failures=%u\n", failures ? "fail" : "pass", queries,
           failures);
    FreeLibrary(dll);
    return failures ? 1 : 0;
}
