/* SPDX-License-Identifier: MIT */
/* Real WDDM callbacks with WDK types, simulated MDLs and GPU publication. */
#include <ntddk.h>
#include <dispmprt.h>
#include "osvgpu/escape.h"
#include "osvgpu/umd_protocol.h"
#include "osvgpu/wire.h"
#include "osvgpu/texture.h"

__declspec(dllimport) void __stdcall ExitProcess(unsigned int);
int __cdecl printf(const char *, ...);
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); ExitProcess(1); } } while (0)

/* Keep the null message-page check in the extracted CreateAllocation. */
typedef struct {
    LIST_ENTRY allocations;
    FAST_MUTEX escape_mutex;
    DXGKRNL_INTERFACE dxgk;
    ULONG *message_page, *send_page;
    BOOLEAN rpc_poisoned;
    volatile ULONGLONG display_primary_address;
    PVOID volatile display_primary_allocation;
} osvgpu_wddm_adapter;

typedef struct osvgpu_wddm_allocation osvgpu_wddm_allocation;
static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *,
    osvgpu_wddm_allocation *);
static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *,
    osvgpu_wddm_allocation *);
static void osvgpu_wddm_release_allocation_backing(osvgpu_wddm_allocation *);

static volatile LONG osvgpu_wddm_standard_allocation_call_count;
static volatile LONG osvgpu_wddm_create_allocation_call_count;
static volatile LONG osvgpu_wddm_open_allocation_call_count;
static volatile LONG osvgpu_wddm_allocation_callback_sequence;
static volatile LONG osvgpu_wddm_present_call_count;
static volatile LONG osvgpu_wddm_source_address_count;
static unsigned setup_calls, owned_calls, external_calls, published;
static ULONG setup_status;
static ULONGLONG present_status_trace;

static void osvgpu_wddm_record_qword(PCWSTR name, ULONGLONG data)
{
    const WCHAR expected[] = L"PresentStatusTrace";
    if (!wcscmp(name, expected))
        present_status_trace = data;
}

static NTSTATUS osvgpu_wddm_mode_result(ULONG operation, NTSTATUS status)
{
    (void)operation;
    return status;
}

static void osvgpu_wddm_record_allocation_rpc(NTSTATUS status,
    ULONG *header, ULONGLONG indices, BOOLEAN poisoned)
{
    CHECK(status == STATUS_SUCCESS && header && !indices && !poisoned);
}

static NTSTATUS osvgpu_wddm_setup_twod(osvgpu_wddm_adapter *adapter)
{
    CHECK(adapter);
    ++setup_calls;
    return (NTSTATUS)setup_status;
}

static MDL mdls[16];
static unsigned mdl_count;
static UCHAR owned_storage[110 * PAGE_SIZE];
static DECLSPEC_ALIGN(PAGE_SIZE) UCHAR external_storage[110 * PAGE_SIZE];

static PMDL new_mdl(PVOID address, ULONG bytes)
{
    CHECK(mdl_count < RTL_NUMBER_OF(mdls));
    PMDL mdl = &mdls[mdl_count++];
    mdl->MappedSystemVa = address;
    mdl->ByteCount = bytes;
    return mdl;
}

static PMDL allocate_owned(ULONG bytes)
{
    CHECK(bytes <= sizeof(owned_storage));
    ++owned_calls;
    return new_mdl(owned_storage, bytes);
}

static PMDL allocate_external(PVOID address, ULONG bytes)
{
    CHECK(address == external_storage && bytes <= sizeof(external_storage));
    ++external_calls;
    return new_mdl(address, bytes);
}

static ULONGLONG pool[16][128];
static unsigned pool_count;

static PVOID allocate_pool(SIZE_T bytes)
{
    CHECK(pool_count < RTL_NUMBER_OF(pool) && bytes <= sizeof(pool[0]));
    return pool[pool_count++];
}

/* The fixture has no kernel or SEH. Guard against unexpected cleanup paths. */
#define __try if (1)
#define __except(filter) else
#undef GetExceptionCode
#define GetExceptionCode() STATUS_UNSUCCESSFUL
#define MmAllocatePagesForMdl(low, high, skip, bytes) allocate_owned(bytes)
#define MmMapLockedPagesSpecifyCache(mdl, ...) ((mdl)->MappedSystemVa)
#undef MmGetSystemAddressForMdlSafe
#define MmGetSystemAddressForMdlSafe(mdl, priority) ((mdl)->MappedSystemVa)
#define IoAllocateMdl(address, bytes, ...) allocate_external(address, bytes)
#define MmProbeAndLockPages(mdl, ...) CHECK((mdl)->MappedSystemVa == external_storage)
#define ExAllocatePool2(flags, bytes, tag) allocate_pool(bytes)
#define ExAcquireFastMutex(mutex) ((void)(mutex))
#define ExReleaseFastMutex(mutex) ((void)(mutex))
#define MmIsAddressValid(address) ((address) != NULL)
#define MmUnmapLockedPages(...) CHECK(FALSE)
#define MmFreePagesFromMdl(...) CHECK(FALSE)
#define MmUnlockPages(...) CHECK(FALSE)
#define IoFreeMdl(...) CHECK(FALSE)
#define ExFreePoolWithTag(...) CHECK(FALSE)

#include "present_callbacks.inc"

static NTSTATUS osvgpu_wddm_allocate_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    CHECK(adapter && allocation->page_count == allocation->desc.allocation_bytes / PAGE_SIZE);
    allocation->gpu_virtual_address = 0x100000ull * ++published;
    return STATUS_SUCCESS;
}

static NTSTATUS osvgpu_wddm_free_gpu_backing(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *allocation)
{
    CHECK(FALSE);
    return STATUS_UNSUCCESSFUL;
}

static void osvgpu_wddm_release_allocation_backing(osvgpu_wddm_allocation *allocation)
{
    CHECK(FALSE);
}

static osvgpu_wddm_allocation *opening;

static PVOID APIENTRY acquire_data(const DXGKARGCB_GETHANDLEDATA *args,
    DXGKARG_RELEASE_HANDLE *release)
{
    CHECK(args->Type == DXGK_HANDLE_ALLOCATION && args->hObject == published);
    *release = opening;
    return opening;
}

static VOID APIENTRY release_data(DXGKARGCB_RELEASEHANDLEDATA args)
{
    CHECK(args.ReleaseHandle && args.Type == DXGK_HANDLE_ALLOCATION);
}

static osvgpu_wddm_allocation *create_and_open(osvgpu_wddm_device *device,
    void *description, ULONG size, ULONG pitch, BOOLEAN owned)
{
    DXGK_ALLOCATIONINFO info = {.pPrivateDriverData = description,
        .PrivateDriverDataSize = size};
    DXGKARG_CREATEALLOCATION create = {.NumAllocations = 1, .pAllocationInfo = &info};
    const unsigned old_owned = owned_calls, old_external = external_calls;
    CHECK(osvgpu_wddm_create_allocation(device->adapter, &create) == STATUS_SUCCESS);
    osvgpu_wddm_allocation *allocation = info.hAllocation;
    CHECK(allocation && allocation->desc.pitch == pitch);
    CHECK(info.Size == ((pitch * allocation->desc.height + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u)));
    CHECK(info.Size == allocation->desc.allocation_bytes && !info.PitchAlignedSize);
    CHECK(allocation->owns_backing_pages == owned);
    CHECK(info.FlagsWddm2.CpuVisible);
    CHECK(info.FlagsWddm2.ExistingSysMem == !owned);
    CHECK(info.FlagsWddm2.Cached == !owned);
    CHECK(info.PreferredSegment.SegmentId0 == OSVGPU_APERTURE_SEGMENT_ID);
    CHECK(info.SupportedReadSegmentSet == 1u << (OSVGPU_APERTURE_SEGMENT_ID - 1u));
    CHECK(info.SupportedWriteSegmentSet == info.SupportedReadSegmentSet);
    CHECK(!info.EvictionSegmentSet);
    CHECK(owned_calls == old_owned + owned && external_calls == old_external + !owned);

    opening = allocation;
    DXGK_OPENALLOCATIONINFO open_info = {.hAllocation = published,
        .pPrivateDriverData = description, .PrivateDriverDataSize = size};
    DXGKARG_OPENALLOCATION open = {.NumAllocations = 1, .pOpenAllocation = &open_info};
    open.Flags.Create = TRUE;
    CHECK(osvgpu_wddm_open_allocation(device, &open) == STATUS_SUCCESS);
    CHECK(open_info.hDeviceSpecificAllocation == allocation);
    CHECK(allocation->desc.pitch == pitch);
    if (owned) {
        osvgpu_wddm_primary_desc *desc = description;
        CHECK(desc->pitch == pitch && desc->gpu_virtual_address == allocation->gpu_virtual_address);
    } else {
        osvgpu_umd_resource_desc *desc = description;
        CHECK(desc->pitch == pitch && desc->gpu_virtual_address == allocation->gpu_virtual_address);
    }
    return allocation;
}

static osvgpu_wddm_dma_private private_data;

static void present(osvgpu_wddm_context *context, osvgpu_wddm_allocation *source,
    osvgpu_wddm_allocation *destination, NTSTATUS expected)
{
    ULONG dma[OSVGPU_TWOD_RECT_DWORDS] = {0};
    DXGK_ALLOCATIONLIST allocations[DXGK_PRESENT_DESTINATION_INDEX + 1] = {0};
    allocations[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = source;
    allocations[DXGK_PRESENT_DESTINATION_INDEX].hDeviceSpecificAllocation = destination;
    D3DDDI_PATCHLOCATIONLIST patches[2] = {0};
    DXGKARG_PRESENT args = {.pDmaBuffer = dma, .DmaSize = sizeof(dma),
        .pDmaBufferPrivateData = &private_data, .DmaBufferPrivateDataSize = sizeof(private_data),
        .pAllocationList = allocations, .pPatchLocationListOut = patches,
        .PatchLocationListOutSize = RTL_NUMBER_OF(patches),
        .SrcRect = {0, 0, min(300u, source->desc.width), min(300u, source->desc.height)},
        .DstRect = {0, 0, min(300u, source->desc.width), min(300u, source->desc.height)}};
    args.Flags.Blt = 1;
    RtlZeroMemory(&private_data, sizeof(private_data));
    const unsigned old_setup = setup_calls;
    NTSTATUS status = osvgpu_wddm_present(context, &args);
    printf("Present src=%u dst=%u status=%08lx DMA=%lu\n",
        source->desc.pitch, destination->desc.pitch, (ULONG)status, private_data.dma_bytes);
    CHECK(status == expected);
    CHECK(present_status_trace == (ULONG)expected);
    if (expected == STATUS_SUCCESS) {
        CHECK(setup_calls == old_setup + 1);
        CHECK(private_data.dma_bytes == 49 * sizeof(ULONG) && args.MultipassOffset == 1);
        CHECK(args.pDmaBuffer == dma + 49 && args.pPatchLocationListOut == patches + 2);
        CHECK(dma[patches[0].PatchOffset / sizeof(ULONG) - 3] == destination->desc.pitch);
        CHECK(dma[patches[1].PatchOffset / sizeof(ULONG) - 3] == source->desc.pitch);
        CHECK(patches[0].SlotId == DXGK_PRESENT_DESTINATION_INDEX);
        CHECK(patches[1].SlotId == DXGK_PRESENT_SOURCE_INDEX);
        DXGKARG_PATCH patch = {
            .hDevice = context->device, .pDmaBuffer = dma, .DmaBufferSize = sizeof(dma),
            .pAllocationList = allocations, .AllocationListSize = RTL_NUMBER_OF(allocations),
            .pPatchLocationList = patches, .PatchLocationListSize = RTL_NUMBER_OF(patches),
            .PatchLocationListSubmissionLength = 2, .DmaBufferSubmissionEndOffset = sizeof(dma),
        };
        ULONG dst_address = patches[0].PatchOffset / sizeof(ULONG);
        ULONG src_address = patches[1].PatchOffset / sizeof(ULONG);
        dma[dst_address + 1] = dma[src_address + 1] = 0;
        CHECK(osvgpu_wddm_patch_dma_buffer(context->device->adapter, &patch) == STATUS_SUCCESS);
        CHECK(dma[dst_address + 1] == (ULONG)destination->gpu_virtual_address);
        CHECK(dma[src_address + 1] == (ULONG)source->gpu_virtual_address);
    } else {
        CHECK(setup_calls == old_setup);
        CHECK(!private_data.dma_bytes && !args.MultipassOffset);
        CHECK(args.pDmaBuffer == dma && args.pPatchLocationListOut == patches);
        CHECK(dma[0] == 0 && patches[0].PatchOffset == 0);
        args.DmaSize = 0;
        CHECK(osvgpu_wddm_present(context, &args) == expected);
        CHECK(setup_calls == old_setup);
    }
}

static void check_source_address(osvgpu_wddm_adapter *adapter,
    osvgpu_wddm_allocation *primary, osvgpu_wddm_allocation *other)
{
    const LONGLONG mode_address = 0x1000;
    DXGKARG_SETVIDPNSOURCEADDRESS args = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
        .hAllocation = primary,
        .Flags.ModeChange = 1,
    };
    const DXGK_SETVIDPNSOURCEADDRESS_FLAGS flip_flags[] = {
        {.FlipImmediate = 1},
        {.FlipOnNextVSync = 1},
        {.FlipStereo = 1},
        {.FlipStereoTemporaryMono = 1},
        {.FlipStereoPreferRight = 1},
        {.IndependentFlipExclusive = 1},
        {.MoveFlip = 1},
    };
    PDXGKDDI_SETVIDPNSOURCEADDRESS callback = osvgpu_wddm_set_vidpn_source_address;
    args.PrimaryAddress.QuadPart = mode_address;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->display_primary_address == mode_address);
    CHECK(adapter->display_primary_allocation == primary);

    args.PrimaryAddress.QuadPart = 0x2000;
    args.hAllocation = other;
    args.Flags.Value = 0;
    args.ContextCount = 1;
    CHECK(callback(adapter, &args) == STATUS_NOT_SUPPORTED);
    CHECK(adapter->display_primary_address == mode_address);
    CHECK(adapter->display_primary_allocation == primary);

    args.ContextCount = 0;
    for (unsigned i = 0; i < RTL_NUMBER_OF(flip_flags); ++i) {
        args.Flags = flip_flags[i];
        CHECK(callback(adapter, &args) == STATUS_NOT_SUPPORTED);
        CHECK(adapter->display_primary_address == mode_address);
        CHECK(adapter->display_primary_allocation == primary);
    }

    args.Flags.Value = 0;
    args.hAllocation = NULL;
    args.PrimaryAddress.QuadPart = 0;
    CHECK(callback(adapter, &args) == STATUS_SUCCESS);
    CHECK(adapter->display_primary_address == 0);
    CHECK(adapter->display_primary_allocation == NULL);
    printf("source address: mode set and clear pass, rejected flips preserve state\n");
}

static void check_system_display_offset(void)
{
    static ULONG backing[192][192];
    static ULONG expected[192][192];
    const ULONG pixels[3][4] = {{1, 2, 3, 99}, {4, 5, 6, 99}, {7, 8, 9, 99}};
    osvgpu_wddm_allocation target = {
        .magic = OSVGPU_WDDM_ALLOCATION_MAGIC,
        .backing_system_address = backing,
        .desc = {
            .width = 184, .height = 192, .pitch = sizeof(backing[0]),
            .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
            .allocation_bytes = sizeof(backing),
        },
    };
    osvgpu_wddm_adapter adapter = {.display_primary_allocation = &target};

    RtlFillMemory(backing, sizeof(backing), 0xa5);
    RtlFillMemory(expected, sizeof(expected), 0xa5);
    expected[190][182] = 1;
    expected[190][183] = 2;
    expected[191][182] = 4;
    expected[191][183] = 5;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 182, 190);
    CHECK(!memcmp(backing, expected, sizeof(backing)));

    /* Clip a small source on both edges and retain the destination padding. */
    expected[191][183] = 1;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 3, 3,
        sizeof(pixels[0]), 183, 191);
    CHECK(!memcmp(backing, expected, sizeof(backing)));

    static const UINT rejected[][5] = {
        /* Width, height, stride, destination X and Y. */
        {2, 2, 16, 184, 190},
        {2, 2, 16, 182, 192},
        {2, 2, 16, MAXULONG, 190},
        {2, 2, 16, 182, MAXULONG},
        {0, 2, 16, 0, 0},
        {2, 0, 16, 0, 0},
        {3, 2, 8, 182, 190},
        {MAXULONG / 4u + 1u, 2, MAXULONG, 0, 0},
    };
    for (UINT i = 0; i < RTL_NUMBER_OF(rejected); ++i) {
        osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, rejected[i][0],
            rejected[i][1], rejected[i][2], rejected[i][3], rejected[i][4]);
        CHECK(!memcmp(backing, expected, sizeof(backing)));
    }
    target.desc.allocation_bytes -= 4;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 182, 190);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    target.desc.allocation_bytes = sizeof(backing);
    target.desc.width = MAXULONG / 4u + 1u;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 0, 0);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    target.desc.width = 184;
    osvgpu_wddm_system_display_write(&adapter, (PVOID)(MAXULONG_PTR - 7u), 2, 2,
        sizeof(pixels[0]), 0, 0);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    target.backing_system_address = (PVOID)(MAXULONG_PTR - 7u);
    osvgpu_wddm_system_display_write(&adapter, (PVOID)pixels, 2, 2,
        sizeof(pixels[0]), 182, 190);
    CHECK(!memcmp(backing, expected, sizeof(backing)));
    printf("System-display destination offsets, clipping, padding and invalid bounds pass\n");
}

static void check_shared_primary(osvgpu_wddm_context *context, ULONG width)
{
    osvgpu_wddm_device *device = context->device;
    osvgpu_wddm_adapter *adapter = device->adapter;
    D3DKMDT_SHAREDPRIMARYSURFACEDATA primary = {width, 192, D3DDDIFMT_A8R8G8B8};
    osvgpu_wddm_primary_desc desc = {0};
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args = {
        .StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE,
        .pCreateSharedPrimarySurfaceData = &primary,
    };
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &args) == STATUS_SUCCESS);
    CHECK(args.AllocationPrivateDriverDataSize == sizeof(desc));
    CHECK(args.ResourcePrivateDriverDataSize == 0);
    args.pAllocationPrivateDriverData = &desc;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &args) == STATUS_SUCCESS);
    CHECK(desc.magic == OSVGPU_WDDM_PRIMARY_MAGIC);
    CHECK(desc.width == width && desc.height == 192);
    CHECK(desc.format == OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM);
    CHECK(desc.pitch == width * 4u && desc.allocation_bytes == (width == 184 ? 143360 : 147456));
    osvgpu_wddm_allocation *target = create_and_open(device, &desc, sizeof(desc), width * 4u, TRUE);
    CHECK(target->is_primary);
    CHECK(target->desc.allocation_bytes == desc.allocation_bytes);

    D3DKMDT_SHADOWSURFACEDATA shadow = {width, 192, D3DDDIFMT_A8R8G8B8};
    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE;
    args.pCreateShadowSurfaceData = &shadow;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(adapter, &args) == STATUS_SUCCESS);
    CHECK(shadow.Pitch == 768 && desc.pitch == 768);
    osvgpu_wddm_allocation *source = create_and_open(device, &desc, sizeof(desc), 768, TRUE);
    present(context, source, target, width == 184 ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS);

    /* The system-display callback uses independent row strides. Test clipped
     * right and bottom edges and verify the following backing byte is untouched. */
    DXGKARG_SETVIDPNSOURCEADDRESS address = {
        .PrimarySegment = OSVGPU_APERTURE_SEGMENT_ID,
        .hAllocation = target,
        .PrimaryAddress.QuadPart = 0x1000,
        .Flags.ModeChange = 1,
    };
    CHECK(osvgpu_wddm_set_vidpn_source_address(adapter, &address) == STATUS_SUCCESS);
    static ULONG pixels[192][196] = {{1, 2, 3}, {4, 5, 6}};
    ULONG *backing = target->backing_system_address;
    const ULONG end = width * 192;
    backing[end - width - 3] = backing[end - 3] = backing[end] = 0;
    osvgpu_wddm_system_display_write(adapter, pixels, width, 192, sizeof(pixels[0]),
        width - 2, 190);
    CHECK(backing[end - width - 3] == 0 && backing[end - width - 2] == 1);
    CHECK(backing[end - width - 1] == 2 && backing[end - 3] == 0);
    CHECK(backing[end - 2] == 4 && backing[end - 1] == 5 && backing[end] == 0);
    printf("Shared primary width=%lu: producer, open, Present and system-display bounds pass\n", width);
}

void mainCRTStartup(void)
{
    ULONG message[8] = {0}, send[4] = {0};
    osvgpu_wddm_adapter adapter = {.message_page = message, .send_page = send};
    InitializeListHead(&adapter.allocations);
    adapter.dxgk.DxgkCbAcquireHandleData = acquire_data;
    adapter.dxgk.DxgkCbReleaseHandleData = release_data;
    osvgpu_wddm_device device = {.magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter};
    osvgpu_wddm_context context = {.magic = OSVGPU_WDDM_CONTEXT_MAGIC, .device = &device};
    osvgpu_wddm_primary_desc desc = {0};
    D3DKMDT_SHADOWSURFACEDATA shadow = {316, 339, D3DDDIFMT_A8R8G8B8, 1264};
    D3DKMDT_STAGINGSURFACEDATA staging = {316, 339, 1264};
    D3DKMDT_SHAREDPRIMARYSURFACEDATA primary = {316, 339, D3DDDIFMT_A8R8G8B8};
    D3DKMDT_GDISURFACEDATA gdi = {.Width = 316, .Height = 339,
        .Format = D3DDDIFMT_A8R8G8B8, .Pitch = 1264};
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA args = {
        .StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE,
        .pCreateShadowSurfaceData = &shadow};
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(shadow.Pitch == 1264 && args.AllocationPrivateDriverDataSize == sizeof(desc));
    args.pAllocationPrivateDriverData = &desc;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(shadow.Pitch == 1280 && desc.pitch == 1280);
    osvgpu_wddm_allocation *aligned = create_and_open(&device, &desc, sizeof(desc), 1280, TRUE);

    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE;
    args.pCreateStagingSurfaceData = &staging;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(staging.Pitch == 1280 && desc.pitch == 1280);
    present(&context, aligned, create_and_open(&device, &desc, sizeof(desc), 1280, TRUE),
        STATUS_SUCCESS);

    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_GDISURFACE;
    args.pCreateGdiSurfaceData = &gdi;
    for (unsigned type = 0; type <= D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE_CROSSADAPTER; ++type) {
        gdi.Type = type;
        gdi.Pitch = 1264;
        if (type == D3DKMDT_GDISURFACE_TEXTURE || type == D3DKMDT_GDISURFACE_STAGING ||
            type == D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE ||
            type == D3DKMDT_GDISURFACE_TEXTURE_CPUVISIBLE) {
            CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
            CHECK(gdi.Pitch == 1280 && desc.pitch == 1280);
            present(&context, aligned, create_and_open(&device, &desc, sizeof(desc), 1280, TRUE),
                STATUS_SUCCESS);
        } else {
            CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_NOT_SUPPORTED);
            CHECK(gdi.Pitch == 1264 && !args.AllocationPrivateDriverDataSize);
        }
    }

    args.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE;
    args.pCreateSharedPrimarySurfaceData = &primary;
    CHECK(osvgpu_wddm_get_standard_allocation_driver_data(&adapter, &args) == STATUS_SUCCESS);
    CHECK(desc.pitch == 1264);
    osvgpu_wddm_allocation *tight = create_and_open(&device, &desc, sizeof(desc), 1264, TRUE);
    CHECK(tight->is_primary);
    check_source_address(&adapter, tight, aligned);
    setup_status = STATUS_DEVICE_NOT_READY;
    present(&context, aligned, tight, STATUS_INVALID_PARAMETER);
    present(&context, tight, aligned, STATUS_INVALID_PARAMETER);
    setup_status = STATUS_SUCCESS;

    osvgpu_umd_resource_desc external = {
        .magic = OSVGPU_UMD_RESOURCE_MAGIC, .version = OSVGPU_UMD_RESOURCE_VERSION,
        .size = sizeof(external), .width = 316, .height = 339,
        .format = OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM,
        .user_address = (ULONG_PTR)external_storage,
    };
    for (ULONG pitch = 1264; pitch <= 1280; pitch += 16) {
        external.pitch = pitch;
        external.allocation_bytes = (pitch * external.height + PAGE_SIZE - 1u) & ~(PAGE_SIZE - 1u);
        external.gpu_virtual_address = 0;
        osvgpu_wddm_allocation *opened = create_and_open(&device, &external, sizeof(external), pitch, FALSE);
        NTSTATUS expected = pitch == 1280 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
        present(&context, aligned, opened, expected);
        present(&context, opened, aligned, expected);
    }
    check_shared_primary(&context, 184);
    check_shared_primary(&context, 192);
    check_system_display_offset();
    ExitProcess(0);
}
