/* Exercise the production export with the WDK declarations. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <d3d12umddi.h>
#include <stdio.h>

#define CHECK(expr) do { \
    if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } \
} while (0)

static int has_device_callbacks(const D3D12DDI_ADAPTERFUNCS *funcs)
{
    return funcs->pfnCalcPrivateDeviceSize || funcs->pfnCreateDevice ||
           funcs->pfnGetCaps || funcs->pfnGetOptionalDDITables ||
           funcs->pfnFillDDITable || funcs->pfnDestroyDevice;
}

int main(void)
{
    HMODULE dll = LoadLibraryW(L".\\osvgpu-wddm-umd.dll");
    CHECK(dll);
    PFND3D12DDI_OPENADAPTER open_adapter =
        (PFND3D12DDI_OPENADAPTER)(void *)GetProcAddress(dll, "OpenAdapter12");
    CHECK(open_adapter);
    CHECK(open_adapter(NULL) == E_INVALIDARG);

    D3DDDI_ADAPTERCALLBACKS callbacks = {0};
    D3D12DDI_ADAPTERFUNCS funcs;
    D3D12DDIARG_OPENADAPTER args = {
        .hRTAdapter = { (HANDLE)1 },
        .hAdapter = { (void *)1 },
        .pAdapterCallbacks = &callbacks,
    };
    CHECK(open_adapter(&args) == E_INVALIDARG && !args.hAdapter.pDrvPrivate);
    args.pAdapterFuncs = &funcs;
    CHECK(open_adapter(&args) == S_OK && args.hAdapter.pDrvPrivate);
    CHECK(funcs.pfnCloseAdapter && funcs.pfnGetSupportedVersions);
    CHECK(!has_device_callbacks(&funcs));

    const D3D12DDI_HADAPTER first = args.hAdapter;
    const D3D12DDI_ADAPTERFUNCS published = funcs;
    args.pAdapterCallbacks = NULL;
    CHECK(open_adapter(&args) == E_INVALIDARG && !args.hAdapter.pDrvPrivate);
    CHECK(!funcs.pfnCloseAdapter && !funcs.pfnGetSupportedVersions &&
          !has_device_callbacks(&funcs));

    args.pAdapterCallbacks = &callbacks;
    args.hRTAdapter.handle = NULL;
    funcs = published;
    CHECK(open_adapter(&args) == E_INVALIDARG && !args.hAdapter.pDrvPrivate);
    CHECK(!funcs.pfnCloseAdapter && !funcs.pfnGetSupportedVersions &&
          !has_device_callbacks(&funcs));

    args.hRTAdapter.handle = (HANDLE)1;
    CHECK(open_adapter(&args) == S_OK && args.hAdapter.pDrvPrivate);
    const D3D12DDI_HADAPTER second = args.hAdapter;
    const D3D12DDI_HADAPTER invalid = {0};
    CHECK(first.pDrvPrivate != second.pDrvPrivate);
    CHECK(funcs.pfnGetSupportedVersions(first, NULL, NULL) == E_INVALIDARG);

    UINT32 entries = 123;
    UINT64 versions[] = {0x1122334455667788ull, 0x8877665544332211ull};
    CHECK(funcs.pfnGetSupportedVersions(first, &entries, NULL) == S_OK && entries == 0);
    CHECK(funcs.pfnGetSupportedVersions(first, &entries, versions) == S_OK && entries == 0);
    entries = ARRAYSIZE(versions);
    CHECK(funcs.pfnGetSupportedVersions(first, &entries, versions) == S_OK && entries == 0);
    CHECK(funcs.pfnCloseAdapter(invalid) == E_INVALIDARG);
    CHECK(funcs.pfnCloseAdapter(first) == S_OK);
    CHECK(funcs.pfnCloseAdapter(first) == E_INVALIDARG);
    CHECK(funcs.pfnGetSupportedVersions(second, &entries, NULL) == S_OK && entries == 0);

    CHECK(open_adapter(&args) == S_OK && args.hAdapter.pDrvPrivate != first.pDrvPrivate);
    entries = ARRAYSIZE(versions);
    CHECK(funcs.pfnGetSupportedVersions(first, &entries, versions) == E_INVALIDARG &&
          entries == 0);
    CHECK(funcs.pfnCloseAdapter(first) == E_INVALIDARG);
    entries = ARRAYSIZE(versions);
    CHECK(funcs.pfnGetSupportedVersions(invalid, &entries, versions) == E_INVALIDARG &&
          entries == 0);
    CHECK(versions[0] == 0x1122334455667788ull && versions[1] == 0x8877665544332211ull);
    CHECK(funcs.pfnCloseAdapter(second) == S_OK);
    CHECK(funcs.pfnCloseAdapter(args.hAdapter) == S_OK);
    CHECK(FreeLibrary(dll));
    puts("D3D12 production adapter ABI passed");
    return 0;
}
