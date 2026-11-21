/* SPDX-License-Identifier: MIT */
/* The real launchers call mocked KMT exports. No adapter is opened. */
#define WIN32_LEAN_AND_MEAN
#define WIN32_NO_STATUS
#include <windows.h>
#undef WIN32_NO_STATUS
#include <winternl.h>
#include <ntstatus.h>
#include <assert.h>
#include <d3dkmthk.h>

static FARPROC WINAPI mock_get_proc(HMODULE module, LPCSTR name);
static HMODULE WINAPI mock_load_library(LPCWSTR name);
static BOOL WINAPI mock_free_library(HMODULE module);
static LPVOID WINAPI mock_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect);
static BOOL WINAPI mock_free(LPVOID address, SIZE_T size, DWORD type);

#define GetProcAddress mock_get_proc
#define LoadLibraryW mock_load_library
#define FreeLibrary mock_free_library
#define VirtualAlloc mock_alloc
#define VirtualFree mock_free
#define wmain clear_main
#include "../src/um/osvgpu_graphics_clear_test.c"
#undef wmain
#define wmain copy_main
#define osvgpu_load_proc copy_load_proc
#define osvgpu_escape_fn copy_escape_fn
#define osvgpu_close_adapter_fn copy_close_adapter_fn
#include "../src/um/osvgpu_copy_escape.c"
#undef wmain

#define CHECK_LAYOUT(field, wdk_field) \
    _Static_assert(offsetof(osvgpu_kmt_escape, field) == offsetof(D3DKMT_ESCAPE, wdk_field), #field)
CHECK_LAYOUT(adapter, hAdapter);
CHECK_LAYOUT(device, hDevice);
CHECK_LAYOUT(type, Type);
CHECK_LAYOUT(flags, Flags);
CHECK_LAYOUT(private_data, pPrivateDriverData);
CHECK_LAYOUT(private_data_size, PrivateDriverDataSize);
CHECK_LAYOUT(context, hContext);
_Static_assert(sizeof(osvgpu_kmt_escape) == sizeof(D3DKMT_ESCAPE), "escape size");

enum probe { INIT, CLEAR, COPY };
enum result { SUCCESS, NO_EXPORT, KMT_FAILURE, DRIVER_FAILURE, BAD_READBACK };
static enum probe probe;
static enum result result;
static unsigned calls, closes, device_destroys, allocation_destroys, frees, unloads;
static ULONG pixels[1024];

static HMODULE WINAPI mock_load_library(LPCWSTR name)
{
    assert(!wcscmp(name, L"gdi32.dll"));
    return (HMODULE)(ULONG_PTR)1;
}

static BOOL WINAPI mock_free_library(HMODULE module)
{
    assert(module == (HMODULE)(ULONG_PTR)1);
    ++unloads;
    return TRUE;
}

static LPVOID WINAPI mock_alloc(LPVOID address, SIZE_T size, DWORD type, DWORD protect)
{
    assert(!address && size == sizeof(pixels) && type == (MEM_COMMIT | MEM_RESERVE));
    assert(protect == PAGE_READWRITE);
    return pixels;
}

static BOOL WINAPI mock_free(LPVOID address, SIZE_T size, DWORD type)
{
    assert(address == pixels && !size && type == MEM_RELEASE);
    ++frees;
    return TRUE;
}

static NTSTATUS APIENTRY mock_enum(const D3DKMT_ENUMADAPTERS2 *args)
{
    assert(args->NumAdapters == 32 && args->pAdapters);
    args->pAdapters[0].AdapterLuid.LowPart = 19;
    /* The API writes NumAdapters despite the launcher's const declaration. */
    ((D3DKMT_ENUMADAPTERS2 *)args)->NumAdapters = 1;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_open(D3DKMT_OPENADAPTERFROMLUID *args)
{
    assert(args->AdapterLuid.LowPart == 19 && !args->AdapterLuid.HighPart);
    args->hAdapter = 21;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_close(const D3DKMT_CLOSEADAPTER *args)
{
    assert(args->hAdapter == 21);
    ++closes;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_query(const D3DKMT_QUERYADAPTERINFO *args)
{
    osvgpu_umd_adapter_info *info = args->pPrivateDriverData;
    assert(probe == CLEAR && args->hAdapter == 21 && args->Type == KMTQAITYPE_UMDRIVERPRIVATE);
    assert(args->PrivateDriverDataSize == sizeof(*info));
    info->magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC;
    info->version = OSVGPU_UMD_ADAPTER_INFO_VERSION;
    info->size = sizeof(*info);
    info->device_id = 0x26b1;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_create_device(D3DKMT_CREATEDEVICE *args)
{
    assert(probe == CLEAR && args->hAdapter == 21);
    args->hDevice = 23;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_destroy_device(const D3DKMT_DESTROYDEVICE *args)
{
    assert(args->hDevice == 23);
    ++device_destroys;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_create_allocation(D3DKMT_CREATEALLOCATION *args)
{
    assert(args->hDevice == 23 && args->NumAllocations == 1 && !args->Flags.CreateResource);
    D3DDDI_ALLOCATIONINFO *allocation = args->pAllocationInfo;
    osvgpu_umd_resource_desc *resource = allocation->pPrivateDriverData;
    assert(allocation->pSystemMem == pixels && allocation->PrivateDriverDataSize == sizeof(*resource));
    assert(resource->width == 32 && resource->height == 16 && resource->pitch == 128);
    assert(resource->user_address == (ULONG_PTR)pixels);
    allocation->hAllocation = 29;
    resource->gpu_virtual_address = 0x124000;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_destroy_allocation(const D3DKMT_DESTROYALLOCATION *args)
{
    assert(args->hDevice == 23 && args->AllocationCount == 1 && *args->phAllocationList == 29);
    ++allocation_destroys;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY mock_escape(const D3DKMT_ESCAPE *args)
{
    D3DDDI_ESCAPEFLAGS expected = {0};
    if (probe != COPY)
        expected.HardwareAccess = 1;
    assert(expected.Value == (probe == COPY ? 0u : 1u));
    assert(args->Flags.Value == expected.Value && args->hAdapter == 21);
    assert(args->hDevice == (probe == CLEAR ? 23u : 0u) && !args->hContext);
    assert(args->Type == D3DKMT_ESCAPE_DRIVERPRIVATE);
    osvgpu_escape_packet *packet = args->pPrivateDriverData;
    assert(packet->magic == OSVGPU_ESCAPE_MAGIC && packet->version == OSVGPU_ESCAPE_VERSION);
    ++calls;
    if (probe == CLEAR) {
        osvgpu_escape_graphics_clear *clear = args->pPrivateDriverData;
        assert(args->PrivateDriverDataSize == sizeof(*clear) && clear->operation == OSVGPU_ESCAPE_GRAPHICS_CLEAR);
        assert(clear->status == STATUS_PENDING && clear->target_gpu_va == 0x124000);
        assert(clear->width == 32 && clear->height == 16 && clear->pitch == 128);
        assert(clear->format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
        for (unsigned i = 0; i < 4; ++i)
            assert(clear->rgba[i] == 1.0f);
        if (result == SUCCESS || result == BAD_READBACK)
            for (unsigned i = 0; i < (result == SUCCESS ? 512u : 511u); ++i)
                pixels[i] = 0xffffffff;
    } else if (probe == INIT) {
        assert(args->PrivateDriverDataSize == sizeof(*packet) && packet->operation == OSVGPU_ESCAPE_GRAPHICS_INIT);
        assert(packet->status == STATUS_PENDING);
    } else {
        osvgpu_escape_page_packet *page = args->pPrivateDriverData;
        assert(args->PrivateDriverDataSize == sizeof(*page) && page->operation == OSVGPU_ESCAPE_COPY_PAGE);
        if (result == BAD_READBACK)
            page->payload[0] ^= 1;
    }
    packet->status = result == DRIVER_FAILURE ? (ULONG)STATUS_IO_TIMEOUT : 0;
    return result == KMT_FAILURE ? STATUS_DEVICE_NOT_READY : STATUS_SUCCESS;
}

#define EXPORT(name, function) \
    if (!strcmp(name_string, name)) { \
        __typeof__(&function) proc = &function; \
        FARPROC address; \
        _Static_assert(sizeof(proc) == sizeof(address), "proc size"); \
        memcpy(&address, &proc, sizeof(address)); \
        return address; \
    }

static FARPROC WINAPI mock_get_proc(HMODULE module, LPCSTR name_string)
{
    assert(module == (HMODULE)(ULONG_PTR)1);
    if (result == NO_EXPORT && !strcmp(name_string, "D3DKMTEscape"))
        return NULL;
    EXPORT("D3DKMTEnumAdapters2", mock_enum)
    EXPORT("D3DKMTOpenAdapterFromLuid", mock_open)
    EXPORT("D3DKMTCloseAdapter", mock_close)
    EXPORT("D3DKMTQueryAdapterInfo", mock_query)
    EXPORT("D3DKMTCreateDevice", mock_create_device)
    EXPORT("D3DKMTDestroyDevice", mock_destroy_device)
    EXPORT("D3DKMTCreateAllocation", mock_create_allocation)
    EXPORT("D3DKMTDestroyAllocation", mock_destroy_allocation)
    EXPORT("D3DKMTEscape", mock_escape)
    abort();
}

static void run(enum probe operation, enum result response, int expected_exit)
{
    wchar_t *arguments[] = {L"probe", L"--graphics-init"};
    probe = operation;
    result = response;
    calls = closes = device_destroys = allocation_destroys = frees = unloads = 0;
    int exit_code = operation == CLEAR ? clear_main() :
        copy_main(operation == INIT ? 2 : 1, arguments);
    assert(exit_code == expected_exit);
    unsigned entered = response != NO_EXPORT;
    assert(calls == entered && closes == entered && unloads == 1);
    unsigned owns_allocation = entered && operation == CLEAR;
    assert(device_destroys == owns_allocation && allocation_destroys == owns_allocation);
    assert(frees == owns_allocation);
}

int main(void)
{
    run(INIT, SUCCESS, 0);
    run(INIT, NO_EXPORT, 2);
    run(INIT, KMT_FAILURE, 4);
    run(INIT, DRIVER_FAILURE, 4);
    run(CLEAR, SUCCESS, 0);
    run(CLEAR, NO_EXPORT, 1);
    run(CLEAR, KMT_FAILURE, 1);
    run(CLEAR, DRIVER_FAILURE, 1);
    run(CLEAR, BAD_READBACK, 1);
    run(COPY, SUCCESS, 0);
    run(COPY, NO_EXPORT, 2);
    run(COPY, KMT_FAILURE, 4);
    run(COPY, DRIVER_FAILURE, 5);
    run(COPY, BAD_READBACK, 5);
    return 0;
}
