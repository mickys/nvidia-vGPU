/* Exercise the shipped UMD's D3D10 DDI and real compiler with runtime callback doubles. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12umddi.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/spirv_graphics.h"
#include "osvgpu/umd_protocol.h"
#undef OSVGPU_INTERNAL_SPIRV_SUBMIT
#define OSVGPU_INTERNAL_SPIRV_SUBMIT 1
#include "../src/um/osvgpu_umd_stub.c"

enum scenario { unpaired, no_opt_in, invalid_module, fail_allocate, fail_resident, fail_render, success };
enum { TARGET = 1, VERTICES, STAGING, VS, FS, UPLOAD };
static const float triangle[3][4] = {{-1,-1,0.5,1}, {1,-1,0.5,1}, {1,1,0.5,1}};
static const BYTE marker[4] = {17, 42, 71, 255};
struct allocation {
    struct osvgpu_umd_resource_desc desc;
    void *data;
    BOOL resident, live;
};
struct fixture {
    HANDLE runtime;
    D3D10DDI_HADAPTER adapter;
    PFND3D10DDI_CLOSEADAPTER close_adapter;
    struct allocation allocations[UPLOAD + 1];
    struct osvgpu_wddm_spirv_draw packet;
    D3DDDI_ALLOCATIONLIST refs[4];
    D3DDDI_PATCHLOCATIONLIST patches[1];
    UINT allocates, renders, locks, unlocks;
    UINT64 fence;
    BOOL queued, retired;
    HRESULT reported;
    D3D10DDI_DEVICEFUNCS ddi;
    D3D10DDI_HDEVICE device;
    D3D10DDI_HRESOURCE target, vertices, staging;
    D3D10DDI_HRENDERTARGETVIEW view;
};
static struct fixture *active;
static enum scenario scenario;

static HRESULT APIENTRY query_adapter(HANDLE adapter, const D3DDDICB_QUERYADAPTERINFO *args)
{
    assert(adapter == (HANDLE)3 && args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info));
    osvgpu_umd_adapter_info *info = args->pPrivateDriverData;
    *info = (osvgpu_umd_adapter_info){
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC, .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(*info), .device_id = 0x26b1,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR |
            (scenario != unpaired ? OSVGPU_UMD_FEATURE_SPIRV_SUBMIT : 0),
        .features3 = OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY,
    };
    return S_OK;
}

static HRESULT APIENTRY create_context(HANDLE runtime, D3DDDICB_CREATECONTEXT *args)
{
    assert(runtime == active->runtime);
    args->hContext = active->runtime;
    args->pCommandBuffer = &active->packet;
    args->CommandBufferSize = sizeof(active->packet);
    args->pAllocationList = active->refs;
    args->AllocationListSize = ARRAYSIZE(active->refs);
    args->pPatchLocationList = active->patches;
    args->PatchLocationListSize = ARRAYSIZE(active->patches);
    return S_OK;
}

static HRESULT APIENTRY destroy_context(HANDLE runtime, const D3DDDICB_DESTROYCONTEXT *args)
{
    assert(runtime == active->runtime && args->hContext == active->runtime);
    return S_OK;
}

static HRESULT APIENTRY create_queue(HANDLE runtime, D3DDDICB_CREATEPAGINGQUEUE *args)
{
    assert(runtime == active->runtime);
    args->hPagingQueue = 8;
    args->hSyncObject = 9;
    args->FenceValueCPUVirtualAddress = &active->fence;
    return S_OK;
}

static HRESULT APIENTRY destroy_queue(HANDLE runtime, const D3DDDI_DESTROYPAGINGQUEUE *args)
{
    assert(runtime == active->runtime && args->hPagingQueue == 8);
    for (UINT i = TARGET; i <= FS; ++i) assert(!active->allocations[i].live);
    return S_OK;
}

static HRESULT APIENTRY allocate(HANDLE runtime, D3DDDICB_ALLOCATE *args)
{
    assert(runtime == active->runtime && args->NumAllocations == 1);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const UINT index = ++active->allocates;
    assert(index <= UPLOAD && info->PrivateDriverDataSize == sizeof(active->allocations[0].desc));
    assert((ULONG_PTR)args->hResource == (index <= STAGING ? index : 0));
    struct allocation *allocation = &active->allocations[index];
    memcpy(&allocation->desc, info->pPrivateDriverData, sizeof(allocation->desc));
    allocation->data = (void *)info->pSystemMem;
    assert(allocation->data && allocation->desc.user_address == (UINT64)(ULONG_PTR)allocation->data);
    if (index == VERTICES)
        assert(!memcmp(allocation->data, triangle, sizeof(triangle)));
    if (index == FS && scenario == fail_allocate) return E_OUTOFMEMORY;
    allocation->live = TRUE;
    info->hAllocation = index;
    return S_OK;
}

static HRESULT APIENTRY deallocate(HANDLE runtime, const D3DDDICB_DEALLOCATE *args)
{
    assert(runtime == active->runtime);
    const UINT index = args->hResource ? (UINT)(ULONG_PTR)args->hResource : *args->HandleList;
    assert(index >= TARGET && index <= UPLOAD);
    assert(active->allocations[index].live);
    active->allocations[index].resident = FALSE; /* ended by destruction */
    assert((index <= STAGING && args->hResource) ||
           (index > STAGING && !args->hResource && args->NumAllocations == 1));
    active->allocations[index].live = FALSE;
    return S_OK;
}

static HRESULT APIENTRY resident(HANDLE runtime, D3DDDI_MAKERESIDENT *args)
{
    assert(runtime == active->runtime && args->hPagingQueue == 8 && args->NumAllocations == 1);
    const UINT index = *args->AllocationList;
    assert(index >= TARGET && index <= UPLOAD && active->allocations[index].live && !active->allocations[index].resident);
    active->allocations[index].resident = TRUE;
    args->PagingFenceValue = index;
    return E_PENDING;
}

static HRESULT APIENTRY wait_paging(HANDLE runtime, const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
    assert(runtime == active->runtime && args->ObjectCount == 1 && *args->ObjectHandleArray == 9);
    const UINT64 index = *args->FenceValueArray;
    assert(index >= TARGET && index <= UPLOAD && active->allocations[index].resident);
    return scenario == fail_resident && index == FS ? E_FAIL : S_OK;
}

static HRESULT APIENTRY evict(HANDLE runtime, D3DDDICB_EVICT *args)
{
    (void)runtime;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

static HRESULT APIENTRY render(HANDLE runtime, D3DDDICB_RENDER *args)
{
    assert(runtime == active->runtime && args->hContext == active->runtime && !args->NumPatchLocations);
    ++active->renders;
    if (args->CommandLength == sizeof(osvgpu_wddm_color_copy)) {
        const osvgpu_wddm_color_copy *copy = (const void *)&active->packet;
        assert(active->renders == 2 && args->NumAllocations == 2 && !args->CommandOffset &&
            copy->operation == OSVGPU_WDDM_COMMAND_COPY_COLOR && !copy->source_x && !copy->source_y &&
            !copy->destination_x && !copy->destination_y && copy->width == 4 && copy->height == 1 &&
            active->refs[0].hAllocation == UPLOAD && active->refs[1].hAllocation == TARGET &&
            !active->refs[0].WriteOperation && active->refs[1].WriteOperation);
        return S_OK;
    }
    assert(args->CommandLength == sizeof(active->packet) && args->NumAllocations == 4 && !args->CommandOffset);
    assert(active->renders == 1);
    assert(active->refs[0].hAllocation == TARGET && active->refs[1].hAllocation == VS &&
           active->refs[2].hAllocation == FS && active->refs[3].hAllocation == VERTICES);
    struct osvgpu_draw_allocation views[4];
    for (UINT i = 0; i < ARRAYSIZE(views); ++i) {
        const struct allocation *allocation = &active->allocations[active->refs[i].hAllocation];
        assert(allocation->resident && allocation->live && active->refs[i].WriteOperation == (i == 0));
        const struct osvgpu_umd_resource_desc *desc = &allocation->desc;
        views[i] = (struct osvgpu_draw_allocation){
            ((UINT64)i + 1) * 0x100000, desc->allocation_bytes, desc->flags,
            desc->width, desc->height, desc->pitch, desc->format,
        };
    }
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS + OSVGPU_NV9097_CLEAR_DWORDS];
    size_t written = 0;
    assert(osvgpu_encode_c997_spirv_submission(&active->packet, sizeof(active->packet), views, 4, 1,
        push, ARRAYSIZE(push), &written) == OSVGPU_OK && written > OSVGPU_NV9097_CLEAR_DWORDS);
    for (UINT i = VS; i <= FS; ++i) {
        struct allocation *allocation = &active->allocations[i];
        const BYTE *image = allocation->data;
        BYTE nonzero = 0;
        for (UINT j = 128; j < allocation->desc.width; ++j) nonzero |= image[j];
        assert(nonzero);
        for (UINT j = allocation->desc.width; j < allocation->desc.allocation_bytes; ++j)
            assert(!image[j]);
    }
    if (scenario == fail_render) return E_FAIL;
    active->queued = TRUE;
    return S_OK;
}

static HRESULT APIENTRY signal_upload(HANDLE runtime,
    const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECT2 *signal)
{
    assert(runtime == active->runtime && signal->hContext == active->runtime &&
        signal->Flags.EnqueueCpuEvent && signal->CpuEventHandle && !signal->ObjectCount);
    assert(SetEvent(signal->CpuEventHandle));
    return S_OK;
}

static HRESULT APIENTRY lock(HANDLE runtime, D3DDDICB_LOCK *args)
{
    assert(runtime == active->runtime && !args->Flags.DonotWait && args->Flags.LockEntire);
    assert(scenario == success && active->queued);
    ++active->locks;
    if (active->locks == 1) {
        assert(args->hAllocation == TARGET && args->Flags.ReadOnly);
        assert(active->allocations[VS].resident && active->allocations[FS].resident && active->allocations[VERTICES].resident);
        memcpy(active->allocations[TARGET].data, marker, sizeof(marker));
        active->retired = TRUE;
    } else {
        assert(active->retired && args->hAllocation == STAGING);
        assert(args->Flags.ReadOnly || args->Flags.WriteOnly);
    }
    args->pData = active->allocations[args->hAllocation].data;
    return S_OK;
}

static HRESULT APIENTRY unlock(HANDLE runtime, const D3DDDICB_UNLOCK *args)
{
    assert(runtime == active->runtime && active->retired);
    assert(args->NumAllocations == 1);
    assert(args->phAllocations[0] == TARGET || args->phAllocations[0] == STAGING ||
           args->phAllocations[0] == UPLOAD);
    ++active->unlocks;
    return S_OK;
}

static void APIENTRY set_error(D3D10DDI_HRTCORELAYER runtime, HRESULT error)
{
    assert(runtime.handle == active->runtime);
    active->reported = error;
}

static HRESULT APIENTRY escape(HANDLE runtime, const D3DDDICB_ESCAPE *args)
{
    (void)runtime; (void)args;
    assert(0 && "SPIR-V submission must not use EscapeCb");
    return E_FAIL;
}

static void WINAPI invoke(void *object)
{
    struct fixture *previous = active;
    active = object;
    active->ddi.pfnDraw(active->device, 3, 0);
    active = previous;
}

struct draw_pair {
    struct fixture *other, *intended;
};

static void WINAPI invoke_pair(void *object)
{
    const struct draw_pair *pair = object;
    invoke(pair->other);
    invoke(pair->intended);
}

static void *private_memory(SIZE_T size)
{
    assert(size && size != (SIZE_T)-1);
    void *memory = calloc(1, size);
    assert(memory);
    return memory;
}

static D3D10DDI_HRESOURCE resource(const D3D10DDIARG_CREATERESOURCE *desc, UINT index)
{
    const D3D10DDI_HRESOURCE resource = {private_memory(active->ddi.pfnCalcPrivateResourceSize(active->device, desc))};
    active->ddi.pfnCreateResource(active->device, desc, resource, (D3D10DDI_HRTRESOURCE){(HANDLE)(ULONG_PTR)index});
    assert(!active->reported && active->allocations[index].live);
    return resource;
}

typedef UINT64 (WINAPI *receipt_fn)(void);
typedef HRESULT (WINAPI *qualify_fn)(UINT64, const struct osvgpu_spirv_request *,
    const struct osvgpu_spirv_request *, void (WINAPI *)(void *), void *, UINT64 *);

static void setup_fixture(struct fixture *fixture, PFND3D10DDI_OPENADAPTER open_adapter)
{
    active = fixture;
    static const D3DDDI_ADAPTERCALLBACKS adapter_callbacks = {.pfnQueryAdapterInfoCb = query_adapter};
    static const D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate, .pfnDeallocateCb = deallocate, .pfnRenderCb = render,
        .pfnLockCb = lock, .pfnUnlockCb = unlock, .pfnEscapeCb = escape,
        .pfnSignalSynchronizationObject2Cb = signal_upload,
        .pfnMakeResidentCb = resident, .pfnEvictCb = evict,
        .pfnWaitForSynchronizationObjectFromCpuCb = wait_paging,
        .pfnCreateContextCb = create_context, .pfnDestroyContextCb = destroy_context,
        .pfnCreatePagingQueueCb = create_queue, .pfnDestroyPagingQueueCb = destroy_queue,
    };
    static const D3D10DDI_CORELAYER_DEVICECALLBACKS core = {.pfnSetErrorCb = set_error};
    D3D10DDI_ADAPTERFUNCS adapter_ddi;
    D3D10DDIARG_OPENADAPTER open = {
        .hRTAdapter = {(HANDLE)3}, .Interface = D3D10_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &adapter_callbacks, .pAdapterFuncs = &adapter_ddi,
    };
    assert(open_adapter(&open) == S_OK);
    active->device.pDrvPrivate = private_memory(adapter_ddi.pfnCalcPrivateDeviceSize(open.hAdapter, NULL));
    fixture->adapter = open.hAdapter;
    fixture->close_adapter = adapter_ddi.pfnCloseAdapter;
    D3D10DDIARG_CREATEDEVICE create = {
        .Interface = open.Interface, .hDrvDevice = active->device, .pDeviceFuncs = &active->ddi,
        .hRTDevice = {fixture->runtime}, .hRTCoreLayer = {fixture->runtime},
        .pKTCallbacks = &callbacks, .pUMCallbacks = &core,
    };
    assert(SetEnvironmentVariableW(L"OSVGPU_SPIRV_DRAW_QUALIFY", scenario == no_opt_in ? L"01" : L"1"));
    assert(adapter_ddi.pfnCreateDevice(open.hAdapter, &create) == S_OK);
    assert(SetEnvironmentVariableW(L"OSVGPU_SPIRV_DRAW_QUALIFY", NULL));

    D3D10DDI_MIPINFO mip = {.TexelWidth = 32, .TexelHeight = 24, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE desc = {
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .pMipInfoList = &mip,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_RENDER_TARGET,
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM, .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
    };
    const D3D10DDI_HRESOURCE target = resource(&desc, TARGET);
    const D3D10DDIARG_CREATERENDERTARGETVIEW view_desc = {
        .hDrvResource = target, .Format = desc.Format, .ResourceDimension = desc.ResourceDimension,
        .Tex2D = {.ArraySize = 1},
    };
    const D3D10DDI_HRENDERTARGETVIEW view = {
        private_memory(active->ddi.pfnCalcPrivateRenderTargetViewSize(active->device, &view_desc)),
    };
    active->ddi.pfnCreateRenderTargetView(active->device, &view_desc, view, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    const D3D10_DDIARG_SUBRESOURCE_UP upload = {.pSysMem = (void *)triangle};
    mip.TexelWidth = sizeof(triangle);
    mip.TexelHeight = 1;
    desc.ResourceDimension = D3D10DDIRESOURCE_BUFFER;
    desc.Usage = D3D10_DDI_USAGE_IMMUTABLE;
    desc.BindFlags = D3D10_DDI_BIND_VERTEX_BUFFER;
    desc.Format = DXGI_FORMAT_UNKNOWN;
    desc.pInitialDataUP = &upload;
    const D3D10DDI_HRESOURCE vertices = resource(&desc, VERTICES);

    mip.TexelWidth = 32;
    mip.TexelHeight = 24;
    desc.ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D;
    desc.Usage = D3D10_DDI_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.pInitialDataUP = NULL;
    const D3D10DDI_HRESOURCE staging = resource(&desc, STAGING);

    const UINT stride = 16, offset = 0;
    active->ddi.pfnIaSetVertexBuffers(active->device, 0, 1, &vertices, &stride, &offset);
    active->ddi.pfnIaSetTopology(active->device, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    active->ddi.pfnSetRenderTargets(active->device, &view, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0});
    fixture->target = target;
    fixture->vertices = vertices;
    fixture->staging = staging;
    fixture->view = view;
}

static void destroy_fixture(void)
{
    active->ddi.pfnDestroyRenderTargetView(active->device, active->view);
    active->ddi.pfnDestroyResource(active->device, active->staging);
    active->ddi.pfnDestroyResource(active->device, active->vertices);
    active->ddi.pfnDestroyResource(active->device, active->target);
    active->ddi.pfnDestroyDevice(active->device);
    assert(active->close_adapter(active->adapter) == S_OK);
    free(active->view.pDrvPrivate);
    free(active->staging.pDrvPrivate);
    free(active->vertices.pDrvPrivate);
    free(active->target.pDrvPrivate);
    free(active->device.pDrvPrivate);
}

static DWORD WINAPI destroy_on_worker(void *argument)
{
    active = argument;
    destroy_fixture();
    return 0;
}

static void run_receipt_lifetime(PFND3D10DDI_OPENADAPTER open_adapter, receipt_fn receipt,
    qualify_fn qualify, const struct osvgpu_spirv_request *vertex,
    const struct osvgpu_spirv_request *fragment)
{
    struct fixture first = {.runtime = (HANDLE)7}, second = {.runtime = (HANDLE)8};
    struct fixture fresh = {.runtime = (HANDLE)9};
    setup_fixture(&first, open_adapter);
    setup_fixture(&second, open_adapter);
    destroy_fixture();
    HANDLE worker = CreateThread(NULL, 0, destroy_on_worker, &first, 0, NULL);
    assert(worker && WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0);
    assert(CloseHandle(worker));

    setup_fixture(&fresh, open_adapter);
    const UINT64 id = receipt();
    assert(id && !receipt());
    UINT64 drawn_device = 0;
    assert(qualify(id, vertex, fragment, invoke, &fresh, &drawn_device) == S_OK);
    assert(drawn_device == id && fresh.renders == 1);
    destroy_fixture();
    puts("PASS: fresh device claims and submits after two unclaimed devices are destroyed");

    first = (struct fixture){.runtime = (HANDLE)7};
    second = (struct fixture){.runtime = (HANDLE)8};
    setup_fixture(&first, open_adapter);
    setup_fixture(&second, open_adapter);
    destroy_fixture();
    assert(!receipt() && !receipt());
    active = &first;
    destroy_fixture();
    puts("PASS: a surviving same-thread candidate stays ambiguous after peer teardown");
}

static void run_case(PFND3D10DDI_OPENADAPTER open_adapter, receipt_fn receipt, qualify_fn qualify,
    struct osvgpu_spirv_request vertex, const struct osvgpu_spirv_request *fragment)
{
    struct fixture intended = {.runtime = (HANDLE)1};
    setup_fixture(&intended, open_adapter);
    const UINT64 expected_device = receipt();
    assert((expected_device != 0) == (scenario > no_opt_in));
    assert(!receipt());
    struct fixture other = {.runtime = (HANDLE)5};
    struct draw_pair pair = {&other, &intended};
    UINT64 drawn_device = UINT64_MAX;
    if (scenario == success) {
        setup_fixture(&other, open_adapter);
        const UINT64 other_device = receipt();
        assert(other_device && other_device != expected_device);
        assert(qualify(expected_device, &vertex, fragment, invoke, &other, &drawn_device) ==
            DXGI_ERROR_UNSUPPORTED);
        assert(!drawn_device && !other.renders && other.allocates == STAGING);
        active = &intended;
        struct draw_pair twice = {&intended, &intended};
        struct osvgpu_spirv_request invalid = vertex;
        invalid.dwords = 1;
        assert(qualify(expected_device, &invalid, fragment, invoke_pair, &twice, &drawn_device) ==
            DXGI_ERROR_INVALID_CALL);
        assert(!drawn_device && !intended.renders && intended.allocates == STAGING);
        puts("PASS: the intended device can consume a request only once");
    }
    if (scenario == invalid_module) vertex.dwords = 1;
    static const HRESULT expected[] = {
        E_INVALIDARG, E_INVALIDARG, E_INVALIDARG,
        E_OUTOFMEMORY, E_FAIL, E_FAIL, S_OK,
    };
    const HRESULT status = scenario == success ?
        qualify(expected_device, &vertex, fragment, invoke_pair, &pair, &drawn_device) :
        qualify(expected_device, &vertex, fragment, invoke, &intended, &drawn_device);
    assert(drawn_device == (status == S_OK ? expected_device : 0));
    if (status != expected[scenario])
        fprintf(stderr, "Scenario %u returned 0x%08lx, expected 0x%08lx\n",
            scenario, (unsigned long)status, (unsigned long)expected[scenario]);
    assert(status == expected[scenario]);
    active->ddi.pfnFlush(active->device);
    assert(!active->reported && active->renders == (UINT)(scenario >= fail_render));
    assert(active->allocates == (scenario < fail_allocate ? STAGING : FS));
    assert(active->allocations[VS].live == (scenario >= fail_render));
    assert(active->allocations[FS].live == (scenario >= fail_render));
    if (scenario == success) {
        /* Both resources were handed to the GPU. The target update queues a
         * ring copy instead of taking LockCb. */
        static const BYTE changed[16] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2, 3, 4, 5, 6};
        const D3D10_DDI_BOX part = {0, 0, 0, 4, 1, 1};
        active->ddi.pfnResourceUpdateSubresourceUP(active->device, active->target, 0,
            &part, changed, sizeof(changed), 0);
        assert(!active->reported && active->renders == 2 && !active->locks);
        assert(((osvgpu_umd_resource *)active->target.pDrvPrivate)->gpu_referenced &&
               ((osvgpu_umd_resource *)active->vertices.pDrvPrivate)->gpu_referenced);
        puts("PASS: SPIR-V draw re-marks its target and vertex buffer");
        active->ddi.pfnSetRenderTargets(active->device, NULL, 0, 1, (D3D10DDI_HDEPTHSTENCILVIEW){0});
        active->ddi.pfnResourceCopy(active->device, active->staging, active->target);
        D3D10DDI_MAPPED_SUBRESOURCE map = {0};
        active->ddi.pfnStagingResourceMap(active->device, active->staging, 0, D3D10_DDI_MAP_READ, 0, &map);
        assert(!active->reported && map.pData && map.RowPitch >= 32 * 4);
        assert(!memcmp(map.pData, marker, sizeof(marker)));
        active->ddi.pfnStagingResourceUnmap(active->device, active->staging, 0);
        fprintf(stderr, "SPIR-V ownership locks=%u unlocks=%u\n", active->locks, active->unlocks);
        assert(active->locks == 2 && active->unlocks == 2);
    }
    for (UINT i = VS; i <= FS; ++i)
        if (scenario >= fail_render) assert(active->allocations[i].resident);
    if (scenario == success) {
        assert(!other.renders && other.allocates == STAGING);
        puts("PASS: other opted-in device on the same thread cannot consume or submit SPIR-V");
        active = &other;
        destroy_fixture();
        active = &intended;
    }
    destroy_fixture();
    if (scenario == success) {
        struct fixture discarded = {.runtime = (HANDLE)6};
        setup_fixture(&discarded, open_adapter);
        destroy_fixture();
        assert(!receipt());
        puts("PASS: DestroyDevice invalidates an unclaimed creation receipt");
        run_receipt_lifetime(open_adapter, receipt, qualify, &vertex, fragment);
    }
    if (scenario == fail_allocate) {
        MEMORY_BASIC_INFORMATION region;
        // Reclaim the uncertain backing after the callback double has active->retired.
        assert(VirtualQuery(active->allocations[FS].data, &region, sizeof(region)) && region.State == MEM_COMMIT);
        assert(VirtualFree(active->allocations[FS].data, 0, MEM_RELEASE));
    }
    printf("PASS: production SPIR-V callback scenario %u\n", scenario);
}

static UINT read_module(const char *path, uint32_t words[4096])
{
    FILE *file = fopen(path, "rb");
    assert(file);
    const size_t bytes = fread(words, 1, 4096 * sizeof(words[0]), file);
    assert(bytes >= 20 && !(bytes % 4) && fgetc(file) == EOF && !ferror(file) && !fclose(file));
    return (UINT)(bytes / 4);
}

int main(int argc, char **argv)
{
    assert(argc == 2 || argc == 4);
    HMODULE module = LoadLibraryA(argv[1]);
    assert(module);
    const qualify_fn qualify = (qualify_fn)(ULONG_PTR)GetProcAddress(module, "OsvgpuQualifySpirvDraw");
    const receipt_fn receipt = (receipt_fn)(ULONG_PTR)GetProcAddress(module, "OsvgpuSpirvDeviceReceipt");
    if (argc == 2) {
        assert(!qualify && !receipt);
        puts("PASS: default UMD omits SPIR-V qualification export");
    } else {
        assert(qualify && receipt);
        const PFND3D10DDI_OPENADAPTER open = (PFND3D10DDI_OPENADAPTER)(ULONG_PTR)
            GetProcAddress(module, "OpenAdapter10");
        assert(open);
        uint32_t vs[4096], fs[4096];
        const struct osvgpu_spirv_request vertex = {sizeof(vertex), OSVGPU_SPIRV_ABI,
            OSVGPU_SPIRV_VERTEX, 89, read_module(argv[2], vs), 12, vs, "copyPosition"};
        const struct osvgpu_spirv_request fragment = {sizeof(fragment), OSVGPU_SPIRV_ABI,
            OSVGPU_SPIRV_FRAGMENT, 89, read_module(argv[3], fs), 5, fs, "shade"};
        for (scenario = unpaired; scenario <= success; ++scenario)
            run_case(open, receipt, qualify, vertex, &fragment);
    }
    assert(FreeLibrary(module));
    return 0;
}
