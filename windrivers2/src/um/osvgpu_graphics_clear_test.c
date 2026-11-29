#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <stdio.h>
#include <string.h>
#include <d3dkmthk.h>

#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"

typedef NTSTATUS (APIENTRY *osvgpu_enum_adapters_fn)(
    CONST D3DKMT_ENUMADAPTERS2 *);
typedef NTSTATUS (APIENTRY *osvgpu_open_adapter_fn)(
    D3DKMT_OPENADAPTERFROMLUID *);
typedef NTSTATUS (APIENTRY *osvgpu_close_adapter_fn)(
    CONST D3DKMT_CLOSEADAPTER *);
typedef NTSTATUS (APIENTRY *osvgpu_query_adapter_info_fn)(
    CONST D3DKMT_QUERYADAPTERINFO *);
typedef NTSTATUS (APIENTRY *osvgpu_create_device_fn)(D3DKMT_CREATEDEVICE *);
typedef NTSTATUS (APIENTRY *osvgpu_destroy_device_fn)(
    CONST D3DKMT_DESTROYDEVICE *);
typedef NTSTATUS (APIENTRY *osvgpu_create_allocation_fn)(
    D3DKMT_CREATEALLOCATION *);
typedef NTSTATUS (APIENTRY *osvgpu_destroy_allocation_fn)(
    CONST D3DKMT_DESTROYALLOCATION *);
typedef NTSTATUS (APIENTRY *osvgpu_escape_fn)(CONST D3DKMT_ESCAPE *);

static BOOL osvgpu_load_proc(HMODULE module, const char *name,
                             void *target, SIZE_T target_size)
{
    FARPROC address = GetProcAddress(module, name);
    if (address == NULL || target_size != sizeof(address))
        return FALSE;
    memcpy(target, &address, target_size);
    return TRUE;
}

static BOOL osvgpu_is_target(D3DKMT_HANDLE adapter,
                             osvgpu_query_adapter_info_fn query)
{
    D3DKMT_QUERYADAPTERINFO args = {0};
    osvgpu_umd_adapter_info info = {0};
    args.hAdapter = adapter;
    args.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    args.pPrivateDriverData = &info;
    args.PrivateDriverDataSize = sizeof(info);
    return query(&args) >= 0 &&
           info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC &&
           info.version == OSVGPU_UMD_ADAPTER_INFO_VERSION &&
           osvgpu_umd_adapter_info_check_size(&info) && info.device_id == 0x26b1u;
}

int wmain(void)
{
    D3DKMT_ADAPTERINFO adapters[32] = {0};
    D3DKMT_ENUMADAPTERS2 enumerate = {_countof(adapters), adapters};
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    osvgpu_enum_adapters_fn enum_adapters = NULL;
    osvgpu_open_adapter_fn open_adapter = NULL;
    osvgpu_close_adapter_fn close_adapter = NULL;
    osvgpu_query_adapter_info_fn query_adapter_info = NULL;
    osvgpu_create_device_fn create_device = NULL;
    osvgpu_destroy_device_fn destroy_device = NULL;
    osvgpu_create_allocation_fn create_allocation = NULL;
    osvgpu_destroy_allocation_fn destroy_allocation = NULL;
    osvgpu_escape_fn escape = NULL;
    D3DKMT_HANDLE selected_adapter = 0;
    D3DKMT_HANDLE device_handle = 0;
    D3DKMT_HANDLE allocation_handle = 0;
    D3DKMT_HANDLE allocation_list[1] = {0};
    D3DKMT_OPENADAPTERFROMLUID open_args = {0};
    D3DKMT_CREATEDEVICE create_device_args = {0};
    D3DKMT_CREATEALLOCATION create_allocation_args = {0};
    D3DDDI_ALLOCATIONINFO allocation_info = {0};
    D3DKMT_ESCAPE escape_args = {0};
    D3DKMT_DESTROYALLOCATION destroy_allocation_args = {0};
    D3DKMT_DESTROYDEVICE destroy_device_args = {0};
    D3DKMT_CLOSEADAPTER close_args = {0};
    osvgpu_umd_resource_desc resource = {0};
    osvgpu_escape_graphics_clear clear = {0};
    ULONG *pixels = NULL;
    ULONG i;
    NTSTATUS status = STATUS_UNSUCCESSFUL;
    BOOL allocated = FALSE;
    BOOL device_created = FALSE;
    BOOL adapter_open = FALSE;

    if (gdi == NULL ||
        !osvgpu_load_proc(gdi, "D3DKMTEnumAdapters2", &enum_adapters,
                          sizeof(enum_adapters)) ||
        !osvgpu_load_proc(gdi, "D3DKMTOpenAdapterFromLuid", &open_adapter,
                          sizeof(open_adapter)) ||
        !osvgpu_load_proc(gdi, "D3DKMTCloseAdapter", &close_adapter,
                          sizeof(close_adapter)) ||
        !osvgpu_load_proc(gdi, "D3DKMTQueryAdapterInfo", &query_adapter_info,
                          sizeof(query_adapter_info)) ||
        !osvgpu_load_proc(gdi, "D3DKMTCreateDevice", &create_device,
                          sizeof(create_device)) ||
        !osvgpu_load_proc(gdi, "D3DKMTDestroyDevice", &destroy_device,
                          sizeof(destroy_device)) ||
        !osvgpu_load_proc(gdi, "D3DKMTCreateAllocation", &create_allocation,
                          sizeof(create_allocation)) ||
        !osvgpu_load_proc(gdi, "D3DKMTDestroyAllocation", &destroy_allocation,
                          sizeof(destroy_allocation)) ||
        !osvgpu_load_proc(gdi, "D3DKMTEscape", &escape, sizeof(escape))) {
        fwprintf(stderr, L"Could not load the required D3DKMT entrypoints.\n");
        goto done;
    }
    status = enum_adapters(&enumerate);
    if (status < 0 || enumerate.NumAdapters > _countof(adapters)) {
        fwprintf(stderr, L"Adapter enumeration failed: 0x%08lX\n",
                 (ULONG)status);
        goto done;
    }
    for (i = 0; i < enumerate.NumAdapters; ++i) {
        open_args.AdapterLuid = adapters[i].AdapterLuid;
        status = open_adapter(&open_args);
        if (status < 0)
            continue;
        if (osvgpu_is_target(open_args.hAdapter, query_adapter_info)) {
            selected_adapter = open_args.hAdapter;
            adapter_open = TRUE;
            break;
        }
        close_args.hAdapter = open_args.hAdapter;
        (void)close_adapter(&close_args);
    }
    if (!adapter_open) {
        fwprintf(stderr, L"The OSVGPU adapter was not found.\n");
        goto done;
    }

    create_device_args.hAdapter = selected_adapter;
    status = create_device(&create_device_args);
    if (status < 0) {
        fwprintf(stderr, L"D3DKMTCreateDevice failed: 0x%08lX\n",
                 (ULONG)status);
        goto done;
    }
    device_handle = create_device_args.hDevice;
    device_created = TRUE;

    pixels = (ULONG *)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE,
                                   PAGE_READWRITE);
    if (pixels == NULL) {
        status = STATUS_INSUFFICIENT_RESOURCES;
        goto done;
    }
    for (i = 0; i < 1024; ++i)
        pixels[i] = 0x5a5a5a5au;
    resource.magic = OSVGPU_UMD_RESOURCE_MAGIC;
    resource.version = OSVGPU_UMD_RESOURCE_VERSION;
    resource.size = sizeof(resource);
    resource.width = 32;
    resource.height = 16;
    resource.pitch = 128;
    resource.format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    resource.allocation_bytes = 4096;
    resource.user_address = (uint64_t)(ULONG_PTR)pixels;

    allocation_info.pSystemMem = pixels;
    allocation_info.pPrivateDriverData = &resource;
    allocation_info.PrivateDriverDataSize = sizeof(resource);
    create_allocation_args.hDevice = device_handle;
    /* Exercise a device-owned allocation first; it avoids resource-state
     * requirements while validating the per-allocation KMD contract. */
    create_allocation_args.NumAllocations = 1;
    create_allocation_args.pAllocationInfo = &allocation_info;
    create_allocation_args.Flags.CreateResource = 0;
    status = create_allocation(&create_allocation_args);
    if (status < 0) {
        fwprintf(stderr,
                 L"D3DKMTCreateAllocation failed: 0x%08lX "
                 L"resource=0x%08lX allocation=0x%08lX gpuva=0x%I64X\n",
                 (ULONG)status, create_allocation_args.hResource,
                 allocation_info.hAllocation,
                 resource.gpu_virtual_address);
        goto done;
    }
    allocation_handle = allocation_info.hAllocation;
    allocation_list[0] = allocation_handle;
    allocated = TRUE;
    if (resource.gpu_virtual_address == 0) {
        fwprintf(stderr, L"KMD did not return the mapped GPU VA.\n");
        status = STATUS_DEVICE_PROTOCOL_ERROR;
        goto done;
    }

    clear.magic = OSVGPU_ESCAPE_MAGIC;
    clear.version = OSVGPU_ESCAPE_VERSION;
    clear.operation = OSVGPU_ESCAPE_GRAPHICS_CLEAR;
    clear.status = STATUS_PENDING;
    clear.target_gpu_va = resource.gpu_virtual_address;
    clear.width = resource.width;
    clear.height = resource.height;
    clear.pitch = resource.pitch;
    clear.format = resource.format;
    clear.rgba[0] = 1.0f;
    clear.rgba[1] = 1.0f;
    clear.rgba[2] = 1.0f;
    clear.rgba[3] = 1.0f;
    /* This is a private command-path probe, not a WDDM render submission.
     * Keep it out of D3DKMTRender until the advertised memory model matches
     * the KMD's NVIDIA-managed GPU virtual addresses. */
    escape_args.hAdapter = selected_adapter;
    escape_args.hDevice = device_handle;
    escape_args.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    /* Request Level Two for the synchronous raw hardware access. */
    escape_args.Flags.HardwareAccess = 1;
    escape_args.pPrivateDriverData = &clear;
    escape_args.PrivateDriverDataSize = sizeof(clear);
    status = escape(&escape_args);
    if (status < 0 || clear.status != STATUS_SUCCESS) {
        fwprintf(stderr, L"GPU clear failed: escape=0x%08lX kmd=0x%08lX\n",
                 (ULONG)status, clear.status);
        if (status >= 0)
            status = STATUS_UNSUCCESSFUL;
        goto done;
    }
    for (i = 0; i < 512; ++i) {
        if (pixels[i] != 0xffffffffu) {
            fwprintf(stderr,
                L"GPU clear readback mismatch at pixel %lu: 0x%08lX\n",
                i, pixels[i]);
            status = STATUS_DATA_ERROR;
            goto done;
        }
    }
    wprintf(L"GPU graphics clear completed: VA=0x%I64X, 32x16 BGRA8, "
            L"512 pixels read back as 0xffffffff.\n",
            resource.gpu_virtual_address);
    status = STATUS_SUCCESS;

done:
    if (allocated) {
        destroy_allocation_args.hDevice = device_handle;
        destroy_allocation_args.hResource = create_allocation_args.hResource;
        destroy_allocation_args.phAllocationList = allocation_list;
        destroy_allocation_args.AllocationCount = 1;
        (void)destroy_allocation(&destroy_allocation_args);
    }
    if (pixels != NULL)
        VirtualFree(pixels, 0, MEM_RELEASE);
    if (device_created) {
        destroy_device_args.hDevice = device_handle;
        (void)destroy_device(&destroy_device_args);
    }
    if (adapter_open) {
        close_args.hAdapter = selected_adapter;
        (void)close_adapter(&close_args);
    }
    if (gdi != NULL)
        FreeLibrary(gdi);
    return status < 0 ? 1 : 0;
}
