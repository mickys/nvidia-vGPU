/* The D3D11 device table CreateDevice builds for an 11.0 interface with
 * OSVGPU_INTERNAL_D3D11_DDI=1, and which of its slots are empty (card #284).
 * Built with the switch on. CPU only: the Windows runtime calls none of it. */
#include "../src/um/osvgpu_umd_stub.c"
#include <stdio.h>
#include <stdlib.h>

#if !OSVGPU_INTERNAL_D3D11_DDI
#error "build this test with OSVGPU_INTERNAL_D3D11_DDI=1"
#endif

static unsigned checks;
static void check(BOOL value, const char *why)
{
    ++checks;
    if (!value) {
        fprintf(stderr, "FAIL %s\n", why);
        exit(3);
    }
}

static const struct { const char *name; size_t offset; int empty; } slots[] = {
#define OSVGPU_11_SLOT(name, empty) {#name, offsetof(D3D11DDI_DEVICEFUNCS, name), empty},
#include "test_umd_d3d11_table_slots.inc"
#undef OSVGPU_11_SLOT
};
_Static_assert(ARRAYSIZE(slots) * sizeof(void *) == sizeof(D3D11DDI_DEVICEFUNCS),
    "every slot of the table is listed");

static void *slot_of(const void *table, size_t offset)
{
    void *value;
    memcpy(&value, (const unsigned char *)table + offset, sizeof(value));
    return value;
}

static unsigned contexts, queues;
static unsigned char commands[65536];
static D3DDDI_ALLOCATIONLIST allocation_list[64];
static D3DDDI_PATCHLOCATIONLIST patch_list[1];
static UINT64 fence;

static HRESULT APIENTRY query_adapter(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *args)
{
    (void)handle;
    check(args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info), "adapter info size");
    *(osvgpu_umd_adapter_info *)args->pPrivateDriverData = (osvgpu_umd_adapter_info){
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC, .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(osvgpu_umd_adapter_info), .device_id = 0x26b1,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR,
    };
    return S_OK;
}
static HRESULT APIENTRY create_context(HANDLE handle, D3DDDICB_CREATECONTEXT *args)
{
    (void)handle;
    ++contexts;
    args->hContext = (HANDLE)3;
    args->pCommandBuffer = commands;
    args->CommandBufferSize = sizeof(commands);
    args->pAllocationList = allocation_list;
    args->AllocationListSize = ARRAYSIZE(allocation_list);
    args->pPatchLocationList = patch_list;
    args->PatchLocationListSize = ARRAYSIZE(patch_list);
    return S_OK;
}
static HRESULT APIENTRY destroy_context(HANDLE handle, const D3DDDICB_DESTROYCONTEXT *args)
{
    (void)handle;
    (void)args;
    --contexts;
    return S_OK;
}
static HRESULT APIENTRY create_queue(HANDLE handle, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    (void)handle;
    ++queues;
    args->hPagingQueue = 4;
    args->hSyncObject = 5;
    args->FenceValueCPUVirtualAddress = &fence;
    return S_OK;
}
static HRESULT APIENTRY destroy_queue(HANDLE handle, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    (void)handle;
    (void)args;
    --queues;
    return S_OK;
}
/* Creating and destroying a device calls none of these. */
static HRESULT APIENTRY unused_allocate(HANDLE h, D3DDDICB_ALLOCATE *a) { (void)h; (void)a; check(FALSE, "allocate"); return E_FAIL; }
static HRESULT APIENTRY unused_deallocate(HANDLE h, const D3DDDICB_DEALLOCATE *a) { (void)h; (void)a; check(FALSE, "deallocate"); return E_FAIL; }
static HRESULT APIENTRY unused_render(HANDLE h, D3DDDICB_RENDER *a) { (void)h; (void)a; check(FALSE, "render"); return E_FAIL; }
static HRESULT APIENTRY unused_lock(HANDLE h, D3DDDICB_LOCK *a) { (void)h; (void)a; check(FALSE, "lock"); return E_FAIL; }
static HRESULT APIENTRY unused_unlock(HANDLE h, const D3DDDICB_UNLOCK *a) { (void)h; (void)a; check(FALSE, "unlock"); return E_FAIL; }
static HRESULT APIENTRY unused_escape(HANDLE h, const D3DDDICB_ESCAPE *a) { (void)h; (void)a; check(FALSE, "escape"); return E_FAIL; }
static HRESULT APIENTRY unused_resident(HANDLE h, D3DDDI_MAKERESIDENT *a) { (void)h; (void)a; check(FALSE, "make resident"); return E_FAIL; }
static HRESULT APIENTRY unused_evict(HANDLE h, D3DDDICB_EVICT *a) { (void)h; (void)a; check(FALSE, "evict"); return E_FAIL; }
static HRESULT APIENTRY unused_wait(HANDLE h, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *a) { (void)h; (void)a; check(FALSE, "wait"); return E_FAIL; }
static void APIENTRY set_error(D3D10DDI_HRTCORELAYER core, HRESULT status) { (void)core; (void)status; }

static const D3DDDI_DEVICECALLBACKS callbacks = {
    .pfnAllocateCb = unused_allocate, .pfnDeallocateCb = unused_deallocate,
    .pfnRenderCb = unused_render, .pfnLockCb = unused_lock, .pfnUnlockCb = unused_unlock,
    .pfnEscapeCb = unused_escape, .pfnMakeResidentCb = unused_resident,
    .pfnEvictCb = unused_evict, .pfnWaitForSynchronizationObjectFromCpuCb = unused_wait,
    .pfnCreateContextCb = create_context, .pfnDestroyContextCb = destroy_context,
    .pfnCreatePagingQueueCb = create_queue, .pfnDestroyPagingQueueCb = destroy_queue,
};
static const D3D10DDI_CORELAYER_DEVICECALLBACKS core_callbacks = {.pfnSetErrorCb = set_error};

/* The slots an ordinary device leaves empty, and what the two qualification
 * states add. */
static void audit(void)
{
    osvgpu_umd_device device = {0};
    D3D11DDI_DEVICEFUNCS table, qualified;
    unsigned empty = 0;
    memset(&table, 0xa5, sizeof(table));
    osvgpu_init_11_table(&table, &device);
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i) {
        const BOOL is_empty = slot_of(&table, slots[i].offset) == NULL;
        check(slots[i].offset == i * sizeof(void *), "the list follows the table's order");
        if (is_empty != slots[i].empty) {
            fprintf(stderr, "slot %s is %s\n", slots[i].name, is_empty ? "empty" : "filled");
            check(FALSE, "the empty slots are the listed ones");
        }
        empty += is_empty;
    }
    device.qualify_rgba8_4x = TRUE;
    device.qualify_compute_prepare = TRUE;
    osvgpu_init_11_table(&qualified, &device);
    unsigned added = 0;
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i)
        added += slot_of(&table, slots[i].offset) != slot_of(&qualified, slots[i].offset);
    check(added == 4 && qualified.pfnResourceResolveSubresource && qualified.pfnCsSetShader &&
        qualified.pfnCsSetUnorderedAccessViews && qualified.pfnDispatch,
        "qualification adds resolve and the three private compute slots");
    printf("D3D11 table: %u slots, %u empty for an ordinary device\n",
        (unsigned)ARRAYSIZE(slots), empty);
}

#define GUARD 512
union any_table {
    D3D10DDI_DEVICEFUNCS ten;
    D3D10_1DDI_DEVICEFUNCS ten_one;
    D3D11DDI_DEVICEFUNCS eleven;
    unsigned char bytes[sizeof(D3D11DDI_DEVICEFUNCS) + GUARD];
};

static BOOL untouched_from(const union any_table *table, size_t from)
{
    for (size_t i = from; i < sizeof(table->bytes); ++i)
        if (table->bytes[i] != 0xa5) return FALSE;
    return TRUE;
}

static HRESULT create(D3D10DDI_ADAPTERFUNCS *adapter, D3D10DDI_HADAPTER handle, UINT interface_version,
    osvgpu_umd_device *device, union any_table *table)
{
    memset(table->bytes, 0xa5, sizeof(table->bytes));
    memset(device, 0, sizeof(*device));
    D3D10DDIARG_CREATEDEVICE args = {
        .hRTDevice = {(HANDLE)2}, .Interface = interface_version,
        .hDrvDevice = {device}, .pKTCallbacks = &callbacks,
        .pDeviceFuncs = &table->ten, .pUMCallbacks = &core_callbacks,
    };
    return adapter->pfnCreateDevice(handle, &args);
}

int main(void)
{
    audit();

    const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_adapter};
    D3D10DDI_ADAPTERFUNCS adapter;
    D3D10DDIARG_OPENADAPTER open = {
        .hRTAdapter = {(HANDLE)1}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter,
    };
    check(OpenAdapter10(&open) == S_OK, "open adapter");
    static osvgpu_umd_device device, plain;
    static union any_table table, moved;

    const UINT eleven[] = {D3D11_0_DDI_INTERFACE_VERSION, D3D11_0_7_DDI_INTERFACE_VERSION};
    for (unsigned i = 0; i < ARRAYSIZE(eleven); ++i) {
        check(adapter.pfnCalcPrivateDeviceSize(open.hAdapter, NULL) <= sizeof(device), "device size");
        check(create(&adapter, open.hAdapter, eleven[i], &device, &table) == S_OK,
            "an 11.0 interface creates a device");
        check(contexts == 1 && queues == 1, "one context and paging queue");
        check(untouched_from(&table, sizeof(D3D11DDI_DEVICEFUNCS)),
            "nothing is written past the D3D11 table");
        D3D11DDI_DEVICEFUNCS expected;
        osvgpu_init_11_table(&expected, &device);
        check(!memcmp(&table.eleven, &expected, sizeof(expected)),
            "the runtime's table is the D3D11 table");
        /* Slots a 10.0 layout would have put elsewhere. */
        check(table.eleven.pfnRelocateDeviceFuncs == osvgpu_relocate_11 &&
            table.eleven.pfnCreateResource != NULL &&
            (void *)table.eleven.pfnCreateResource != (void *)osvgpu_create_resource &&
            table.eleven.pfnDestroyDevice == osvgpu_destroy_device,
            "the 11 callbacks sit at the 11 offsets");
        for (unsigned s = 0; s < ARRAYSIZE(slots); ++s)
            check((slot_of(&table.eleven, slots[s].offset) == NULL) == slots[s].empty,
                "the created table has the audited empty slots");
        D3D10DDI_HDEVICE handle = {&device};
        memcpy(&moved, &table, sizeof(moved));
        table.eleven.pfnRelocateDeviceFuncs(handle, &moved.eleven);
        check((void *)device.device_functions == (void *)&moved.eleven,
            "relocation records the moved table");
        moved.eleven.pfnDestroyDevice(handle);
        check(!contexts && !queues && !device.magic, "destroyed through the moved table");
    }

    /* The 10.x interfaces still get their own tables and no more. */
    check(create(&adapter, open.hAdapter, D3D10_0_DDI_INTERFACE_VERSION, &plain, &table) == S_OK,
        "10.0 device");
    check(untouched_from(&table, sizeof(D3D10DDI_DEVICEFUNCS)) &&
        table.ten.pfnRelocateDeviceFuncs == osvgpu_relocate_device_funcs, "a 10.0 table");
    table.ten.pfnDestroyDevice((D3D10DDI_HDEVICE){&plain});
#if OSVGPU_EXPERIMENTAL_D3D10_1
    check(create(&adapter, open.hAdapter, D3D10_1_DDI_INTERFACE_VERSION, &plain, &table) == S_OK,
        "10.1 device");
    check(untouched_from(&table, sizeof(D3D10_1DDI_DEVICEFUNCS)) &&
        table.ten_one.pfnRelocateDeviceFuncs == osvgpu_relocate_10_1, "a 10.1 table");
    /* Empty in the 11 table and in the 10.1 table Windows is given today. */
    check(!table.ten_one.pfnDrawAuto && !table.ten_one.pfnResourceResolveSubresource &&
        !table.ten_one.pfnCalcPrivateGeometryShaderWithStreamOutput &&
        !table.ten_one.pfnCreateGeometryShaderWithStreamOutput &&
        !table.ten_one.pfnSetTextFilterSize, "five of the empty slots are empty at 10.1 too");
    table.ten_one.pfnDestroyDevice((D3D10DDI_HDEVICE){&plain});
#endif

    /* An interface newer than 11.0 stays refused and writes nothing, and so
     * does the Windows Vista build of 11.0. */
    const UINT refused[] = {D3D11_1_DDI_INTERFACE_VERSION, D3D11_0_vista_DDI_INTERFACE_VERSION};
    for (unsigned i = 0; i < ARRAYSIZE(refused); ++i)
        check(create(&adapter, open.hAdapter, refused[i], &plain, &table) ==
            DXGI_ERROR_UNSUPPORTED && untouched_from(&table, 0) && !plain.magic,
            i ? "11.0 for Vista is refused" : "11.1 is refused");
    check(!contexts && !queues, "nothing is left");
    check(adapter.pfnCloseAdapter(open.hAdapter) == S_OK, "close adapter");

    /* No runtime is offered 11.0: GetSupportedVersions lists none (card #282). */
    D3D10_2DDI_ADAPTERFUNCS adapter_2;
    open.Interface = D3D10_1_7_DDI_INTERFACE_VERSION;
    open.pAdapterFuncs_2 = &adapter_2;
    check(OpenAdapter10_2(&open) == S_OK, "open adapter 10.2");
    UINT32 count = 0;
    UINT64 versions[16];
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &count, NULL) == S_OK &&
        count && count <= ARRAYSIZE(versions), "version count");
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &count, versions) == S_OK, "versions");
    for (UINT32 i = 0; i < count; ++i)
        check((versions[i] >> 48) == 10, "only 10.x versions are offered");
    check(adapter_2.pfnCloseAdapter(open.hAdapter) == S_OK, "close adapter 10.2");

    printf("PASS D3D11 device table: %u checks\n", checks);
    return 0;
}
