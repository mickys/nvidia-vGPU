/* The D3D11 device table CreateDevice builds for an 11.0 interface with
 * OSVGPU_INTERNAL_D3D11_DDI=1, which of its slots hold stubs (cards #284 and
 * #277) and what each stub does.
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

static const struct { const char *name; size_t offset; int stub; } slots[] = {
#define OSVGPU_11_SLOT(name, stub) {#name, offsetof(D3D11DDI_DEVICEFUNCS, name), stub},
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
static unsigned errors;
static HRESULT last_status;
static void APIENTRY set_error(D3D10DDI_HRTCORELAYER core, HRESULT status)
{
    (void)core;
    ++errors;
    last_status = status;
}

static const D3DDDI_DEVICECALLBACKS callbacks = {
    .pfnAllocateCb = unused_allocate, .pfnDeallocateCb = unused_deallocate,
    .pfnRenderCb = unused_render, .pfnLockCb = unused_lock, .pfnUnlockCb = unused_unlock,
    .pfnEscapeCb = unused_escape, .pfnMakeResidentCb = unused_resident,
    .pfnEvictCb = unused_evict, .pfnWaitForSynchronizationObjectFromCpuCb = unused_wait,
    .pfnCreateContextCb = create_context, .pfnDestroyContextCb = destroy_context,
    .pfnCreatePagingQueueCb = create_queue, .pfnDestroyPagingQueueCb = destroy_queue,
};
static const D3D10DDI_CORELAYER_DEVICECALLBACKS core_callbacks = {.pfnSetErrorCb = set_error};

/* No slot is empty; the slots an ordinary device has nothing for hold their
 * stubs, and what the two qualification states add replaces four of those. */
static void audit(void)
{
    osvgpu_umd_device device = {0};
    D3D11DDI_DEVICEFUNCS table, qualified, stubs;
    unsigned stubbed = 0;
    /* Into an empty table every stub goes, and nothing else. */
    memset(&stubs, 0, sizeof(stubs));
    osvgpu_fill_11_stubs(&stubs);
    memset(&table, 0xa5, sizeof(table));
    osvgpu_init_11_table(&table, &device);
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i) {
        const void *value = slot_of(&table, slots[i].offset);
        const void *stub = slot_of(&stubs, slots[i].offset);
        check(slots[i].offset == i * sizeof(void *), "the list follows the table's order");
        if (value == NULL || (stub != NULL) != slots[i].stub ||
            (slots[i].stub && value != stub)) {
            fprintf(stderr, "slot %s: %s, %s\n", slots[i].name, value ? "filled" : "empty",
                stub ? "has a stub" : "has no stub");
            check(FALSE, "no slot is empty and the stubs sit in the listed ones");
        }
        stubbed += slots[i].stub;
    }
    device.qualify_rgba8_4x = TRUE;
    device.qualify_compute_prepare = TRUE;
    osvgpu_init_11_table(&qualified, &device);
    unsigned added = 0;
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i)
        added += slot_of(&table, slots[i].offset) != slot_of(&qualified, slots[i].offset);
    check(added == 4 &&
        qualified.pfnResourceResolveSubresource != stubs.pfnResourceResolveSubresource &&
        qualified.pfnCsSetShader != stubs.pfnCsSetShader &&
        qualified.pfnCsSetUnorderedAccessViews != stubs.pfnCsSetUnorderedAccessViews &&
        qualified.pfnDispatch != stubs.pfnDispatch,
        "qualification puts resolve and the three private compute callbacks over their stubs");
    printf("D3D11 table: %u slots, %u of them stubs for an ordinary device\n",
        (unsigned)ARRAYSIZE(slots), stubbed);
}

/* A call that reports nothing, and one that reports the device removed once. */
#define QUIET(call) do { const unsigned before = errors; call; \
    check(errors == before, "quiet: " #call); } while (0)
#define REFUSED(call) do { const unsigned before = errors; last_status = S_OK; call; \
    check(errors == before + 1 && last_status == D3DDDIERR_DEVICEREMOVED, \
        "refused: " #call); } while (0)

/* Minimal framed SM5 streams exercise DDI ownership without compiling. */
static void tessellation_shader_lifecycle(const D3D11DDI_DEVICEFUNCS *t, D3D10DDI_HDEVICE h)
{
    osvgpu_umd_device *device = h.pDrvPrivate;
    osvgpu_umd_shader *previous = device->shader_list;
    D3D11DDI_DEVICEFUNCS compute_table;
    device->qualify_compute_prepare = TRUE;
    osvgpu_init_11_table(&compute_table, device);
    osvgpu_umd_compute_program compute = {.magic = OSVGPU_COMPUTE_PROGRAM_MAGIC, .device = device};
    QUIET(compute_table.pfnCsSetShader(h, (D3D10DDI_HSHADER){&compute}));
    check(device->cs_program == &compute, "compute binding active before tessellation");

    device->sample_mask = 1;
    device->topology = (D3D10_DDI_PRIMITIVE_TOPOLOGY)35;
    check(FAILED(osvgpu_prepare_draw(device, 3, 0, FALSE, 0, 1, 0, NULL, NULL)) &&
        device->refusal_reason &&
        !strcmp(device->refusal_reason, "patch draw requires both hull and domain shaders"),
        "patch draw without hull or domain is refused");
    const D3D10DDI_HSHADER none = {0};
    for (UINT stage = 3; stage <= 4; ++stage) {
        UINT code[] = {(stage << 16) | 0x50, 3, 0x0100003e};
        D3D10DDIARG_SIGNATURE_ENTRY entries[] = {
            {.Register = 1, .Mask = 7},
            {.Register = 2, .Mask = 3},
            {.Register = 3, .Mask = 1},
        };
        D3D11DDIARG_TESSELLATION_IO_SIGNATURES io = {
            .pInputSignature = &entries[0], .NumInputSignatureEntries = 1,
            .pOutputSignature = &entries[1], .NumOutputSignatureEntries = 1,
            .pPatchConstantSignature = &entries[2], .NumPatchConstantSignatureEntries = 1,
        };
        const SIZE_T size = t->pfnCalcPrivateTessellationShaderSize(h, code, &io);
        check(size == sizeof(osvgpu_umd_shader) + sizeof(code) + sizeof(entries),
            "tessellation size covers tokens and all three signatures");
        unsigned char *storage = malloc(size + 1);
        check(storage != NULL, "runtime shader allocation");
        memset(storage, 0xa5, size + 1);
        D3D10DDI_HSHADER handle = {storage};
        D3D10DDI_HRTSHADER runtime = {&io};
        if (stage == 3) {
            REFUSED(t->pfnCreateDomainShader(h, code, handle, runtime, &io));
            QUIET(t->pfnCreateHullShader(h, code, handle, runtime, &io));
        } else {
            REFUSED(t->pfnCreateHullShader(h, code, handle, runtime, &io));
            QUIET(t->pfnCreateDomainShader(h, code, handle, runtime, &io));
        }
        osvgpu_umd_shader *shader = handle.pDrvPrivate;
        memset(code, 0, sizeof(code));
        memset(entries, 0, sizeof(entries));
        check(device->shader_list == shader && shader->next == previous &&
            shader->dwords == 3 && shader->native_status == E_PENDING &&
            !memcmp(&shader->runtime_shader, &runtime, sizeof(runtime)) &&
            shader->code[0] == ((stage << 16) | 0x50) && shader->code[2] == 0x0100003e,
            "tessellation shader linked with owned tokens");
        const D3D11DDIARG_TESSELLATION_IO_SIGNATURES *owned = &shader->tessellation_signatures;
        check(owned->NumInputSignatureEntries == 1 &&
            owned->NumOutputSignatureEntries == 1 && owned->NumPatchConstantSignatureEntries == 1 &&
            owned->pInputSignature[0].Register == 1 && owned->pInputSignature[0].Mask == 7 &&
            owned->pOutputSignature[0].Register == 2 && owned->pOutputSignature[0].Mask == 3 &&
            owned->pPatchConstantSignature[0].Register == 3 &&
            owned->pPatchConstantSignature[0].Mask == 1, "all signature entries are owned");
        check(storage[size] == 0xa5, "creation stops at the runtime allocation boundary");
        if (stage == 3) {
            QUIET(t->pfnHsSetShader(h, handle));
            REFUSED(t->pfnDsSetShader(h, handle));
            check(FAILED(osvgpu_prepare_draw(device, 3, 0, FALSE, 0, 1, 0, NULL, NULL)) &&
                device->refusal_reason &&
                !strcmp(device->refusal_reason, "patch draw requires both hull and domain shaders"),
                "patch draw with hull alone is refused");
        } else {
            QUIET(t->pfnDsSetShader(h, handle));
            REFUSED(t->pfnHsSetShader(h, handle));
        }
        check(shader->stage > OSVGPU_SHADER_COMPUTE &&
            shader->stage < ARRAYSIZE(device->shaders) &&
            device->shaders[shader->stage] == shader && device->cs_program == &compute,
            "tessellation and compute bindings occupy distinct stages");
        const UINT slot = shader->stage;
        osvgpu_umd_resource resource = {
            .magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = device, .allocated = TRUE,
            .bind_flags = D3D10_DDI_BIND_CONSTANT_BUFFER,
            .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 16},
        };
        osvgpu_umd_srv srv = {.resource = &resource, .next = device->srv_list};
        osvgpu_umd_sampler sampler = {.device = device};
        device->srv_list = &srv;
        const D3D10DDI_HRESOURCE cb = {&resource}, no_cb = {0};
        const D3D10DDI_HSAMPLER smp = {&sampler};
        const D3D10DDI_HSHADERRESOURCEVIEW view = {&srv};
        if (stage == 3) {
            QUIET(t->pfnHsSetConstantBuffers(h, 1, 1, &cb));
            QUIET(t->pfnHsSetSamplers(h, 2, 1, &smp));
            QUIET(t->pfnHsSetShaderResources(h, 3, 1, &view));
        } else {
            QUIET(t->pfnDsSetConstantBuffers(h, 1, 1, &cb));
            QUIET(t->pfnDsSetSamplers(h, 2, 1, &smp));
            QUIET(t->pfnDsSetShaderResources(h, 3, 1, &view));
        }
        check(device->constant_buffers[slot][1] == &resource &&
            device->samplers[slot][2] == &sampler && device->shader_resources[slot][3] == &srv,
            "each tessellation stage retains its resource bindings");
        QUIET(t->pfnDestroySampler(h, smp));
        QUIET(t->pfnDestroyShaderResourceView(h, view));
        if (stage == 3) {
            QUIET(t->pfnHsSetConstantBuffers(h, 1, 1, &no_cb));
        } else {
            QUIET(t->pfnDsSetConstantBuffers(h, 1, 1, &no_cb));
        }
        check(!device->constant_buffers[slot][1] && !device->samplers[slot][2] &&
            !device->shader_resources[slot][3], "tessellation resource bindings clear");
        if (stage == 3) {
            QUIET(t->pfnHsSetShader(h, none));
            check(!device->shaders[slot] && device->cs_program == &compute,
                "hull unbind preserves compute");
            QUIET(t->pfnHsSetShader(h, handle));
        } else {
            QUIET(t->pfnDsSetShader(h, none));
            check(!device->shaders[slot], "domain unbind clears its slot");
            QUIET(t->pfnDsSetShader(h, handle));
        }
        QUIET(t->pfnDestroyShader(h, handle));
        check(!device->shaders[slot] && device->cs_program == &compute,
            "destroy clears only the tessellation shader binding");
        for (SIZE_T i = 0; i < size; ++i)
            check(storage[i] == 0, "destroy clears private shader storage");
        check(device->shader_list == previous && storage[size] == 0xa5,
            "destroy unlinks and stays within the allocation");
        free(storage);
    }

    UINT hs_tokens[] = {0x30050, 5, 0x01001893, 0x01001894, 0x0100003e};
    UINT ds_tokens[] = {0x40050, 4, 0x01001093, 0x0100003e};
    D3D10DDI_HSHADER hs = {malloc(t->pfnCalcPrivateTessellationShaderSize(h, hs_tokens, NULL))};
    D3D10DDI_HSHADER ds = {malloc(t->pfnCalcPrivateTessellationShaderSize(h, ds_tokens, NULL))};
    check(hs.pDrvPrivate && ds.pDrvPrivate, "allocate patch validation shaders");
    const D3D10DDI_HRTSHADER no_runtime = {0};
    QUIET(t->pfnCreateHullShader(h, hs_tokens, hs, no_runtime, NULL));
    QUIET(t->pfnCreateDomainShader(h, ds_tokens, ds, no_runtime, NULL));
    QUIET(t->pfnHsSetShader(h, hs));
    QUIET(t->pfnDsSetShader(h, ds));
    check(FAILED(osvgpu_prepare_draw(device, 3, 0, FALSE, 0, 1, 0, NULL, NULL)) &&
        device->refusal_reason &&
        !strcmp(device->refusal_reason, "tessellation control-point declarations must match three"),
        "patch draw with a mismatched domain input count is refused");
    QUIET(t->pfnDestroyShader(h, ds));
    ds_tokens[2] = 0x01001893;
    QUIET(t->pfnCreateDomainShader(h, ds_tokens, ds, no_runtime, NULL));
    QUIET(t->pfnDsSetShader(h, ds));
    check(FAILED(osvgpu_prepare_draw(device, 3, 0, FALSE, 0, 1, 0, NULL, NULL)) &&
        device->refusal_reason &&
        !strcmp(device->refusal_reason, "tessellation submission unavailable"),
        "matched three-point patch reaches the submission boundary");
    QUIET(t->pfnDestroyShader(h, hs));
    QUIET(t->pfnDestroyShader(h, ds));
    free(hs.pDrvPrivate);
    free(ds.pDrvPrivate);

    device->topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_UNDEFINED;
    QUIET(compute_table.pfnCsSetShader(h, none));
    device->qualify_compute_prepare = FALSE;

    const UINT bad_tokens[] = {0x30050, 3, 0x0200003e};
    const UINT hull[] = {0x30050, 3, 0x0100003e};
    const UINT vertex[] = {0x10050, 3, 0x0100003e};
    D3D11DDIARG_TESSELLATION_IO_SIGNATURES missing_patch = {
        .NumPatchConstantSignatureEntries = 1,
    };
    check(t->pfnCalcPrivateTessellationShaderSize(h, bad_tokens, NULL) == OSVGPU_REFUSED_SIZE &&
        t->pfnCalcPrivateTessellationShaderSize(h, vertex, NULL) == OSVGPU_REFUSED_SIZE &&
        t->pfnCalcPrivateTessellationShaderSize(h, hull, &missing_patch) == OSVGPU_REFUSED_SIZE,
        "size refuses truncated instructions, other stages and missing signature arrays");
    osvgpu_umd_shader unused = {0};
    D3D10DDI_HSHADER invalid = {&unused};
    D3D10DDI_HRTSHADER runtime = {0};
    REFUSED(t->pfnCreateHullShader(h, hull, invalid, runtime, &missing_patch));
    check(device->shader_list == previous && !unused.magic,
        "failed creation publishes no shader");
}

/* Every stubbed slot, called through the runtime's table: unbinding forms and
 * releases are quiet, anything that needs the missing feature is refused, size
 * queries name some storage. */
static void stubs_behave(const D3D11DDI_DEVICEFUNCS *t, D3D10DDI_HDEVICE h)
{
    static int object;
    const D3D10DDI_HSHADER none = {NULL}, shader = {&object};
    /* The second of two is the one that names something. */
    const D3D10DDI_HSHADERRESOURCEVIEW no_views[2] = {{NULL}, {NULL}};
    const D3D10DDI_HSHADERRESOURCEVIEW views[2] = {{NULL}, {&object}};
    const D3D10DDI_HSAMPLER no_samplers[2] = {{NULL}, {NULL}};
    const D3D10DDI_HSAMPLER samplers[2] = {{NULL}, {&object}};
    const D3D10DDI_HRESOURCE no_buffers[2] = {{NULL}, {NULL}};
    const D3D10DDI_HRESOURCE buffers[2] = {{NULL}, {&object}};
    const D3D11DDI_HUNORDEREDACCESSVIEW no_uavs[2] = {{NULL}, {NULL}};
    const D3D11DDI_HUNORDEREDACCESSVIEW uavs[2] = {{NULL}, {&object}};
    const D3D10DDI_HRESOURCE resource = {&object};
    const D3D11DDI_HCOMMANDLIST list = {&object};
    const D3D11DDI_HRTCOMMANDLIST runtime_list = {&object};
    const D3D10DDI_HRTSHADER runtime_shader = {&object};
    const UINT counts[2] = {0, 0}, code[2] = {0, 2};

#define SET_STAGE(stage) \
    QUIET(t->pfn##stage##SetShaderResources(h, 0, 2, no_views)); \
    QUIET(t->pfn##stage##SetShaderResources(h, 0, 0, NULL)); \
    REFUSED(t->pfn##stage##SetShaderResources(h, 0, 2, views)); \
    QUIET(t->pfn##stage##SetShader(h, none)); \
    REFUSED(t->pfn##stage##SetShader(h, shader)); \
    QUIET(t->pfn##stage##SetSamplers(h, 0, 2, no_samplers)); \
    REFUSED(t->pfn##stage##SetSamplers(h, 0, 2, samplers)); \
    QUIET(t->pfn##stage##SetConstantBuffers(h, 0, 2, no_buffers)); \
    REFUSED(t->pfn##stage##SetConstantBuffers(h, 0, 2, buffers))
    SET_STAGE(Cs);
#undef SET_STAGE
    QUIET(t->pfnCsSetUnorderedAccessViews(h, 0, 2, no_uavs, counts));
    REFUSED(t->pfnCsSetUnorderedAccessViews(h, 0, 2, uavs, counts));
#define IFACES(stage) \
    QUIET(t->pfn##stage##SetShaderWithIfaces(h, none, 0, NULL, NULL)); \
    REFUSED(t->pfn##stage##SetShaderWithIfaces(h, shader, 0, NULL, NULL)); \
    REFUSED(t->pfn##stage##SetShaderWithIfaces(h, none, 1, counts, NULL))
    IFACES(Ps);
    IFACES(Vs);
    IFACES(Gs);
    IFACES(Hs);
    IFACES(Ds);
    IFACES(Cs);
#undef IFACES

    check(t->pfnCalcPrivateGeometryShaderWithStreamOutput(h, NULL, NULL) >= sizeof(void *) &&
        t->pfnCalcDeferredContextHandleSize(h, D3D11DDI_HT_COMMANDLIST, &object) >=
            sizeof(void *) &&
        t->pfnCalcPrivateDeferredContextSize(h, NULL) >= sizeof(void *) &&
        t->pfnCalcPrivateCommandListSize(h, NULL) >= sizeof(void *),
        "each size query names some storage");
    REFUSED(t->pfnCreateGeometryShaderWithStreamOutput(h, NULL, shader, runtime_shader, NULL));
    REFUSED(t->pfnCreateComputeShader(h, code, shader, runtime_shader));

    REFUSED(t->pfnDrawAuto(h));
    REFUSED(t->pfnResourceResolveSubresource(h, resource, 0, resource, 0,
        DXGI_FORMAT_R8G8B8A8_UNORM));
    REFUSED(t->pfnDispatch(h, 1, 1, 1));
    REFUSED(t->pfnDispatchIndirect(h, resource, 0));
    REFUSED(t->pfnCopyStructureCount(h, resource, 0, uavs[1]));
    QUIET(t->pfnSetTextFilterSize(h, 0, 0));

    UINT handle_sizes = 7;
    QUIET(t->pfnCheckDeferredContextHandleSizes(h, &handle_sizes, NULL));
    check(!handle_sizes, "no deferred context handles are listed");
    REFUSED(t->pfnCreateDeferredContext(h, NULL));
    REFUSED(t->pfnCreateCommandList(h, NULL, list, runtime_list));
    REFUSED(t->pfnCommandListExecute(h, list));
    QUIET(t->pfnAbandonCommandList(h));
    QUIET(t->pfnDestroyCommandList(h, list));
    QUIET(t->pfnRecycleCommandList(h, list));
    QUIET(t->pfnRecycleDestroyCommandList(h, list));
    check(t->pfnRecycleCreateCommandList(h, NULL, list, runtime_list) ==
            D3DDDIERR_DEVICEREMOVED &&
        t->pfnRecycleCreateDeferredContext(h, NULL) == D3DDDIERR_DEVICEREMOVED,
        "the recycled creates fail");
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
            check(slot_of(&table.eleven, slots[s].offset) != NULL,
                "the created table has no empty slot");
        D3D10DDI_HDEVICE handle = {&device};
        tessellation_shader_lifecycle(&table.eleven, handle);
        stubs_behave(&table.eleven, handle);
        check(errors && device.last_error == D3DDDIERR_DEVICEREMOVED,
            "a refusal is the device's last error");
        errors = 0;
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
    /* Stubs in the 11 table; empty in the 10.1 table Windows is given today. */
    check(!table.ten_one.pfnDrawAuto && !table.ten_one.pfnResourceResolveSubresource &&
        !table.ten_one.pfnCalcPrivateGeometryShaderWithStreamOutput &&
        !table.ten_one.pfnCreateGeometryShaderWithStreamOutput &&
        !table.ten_one.pfnSetTextFilterSize, "five of the stubbed slots are empty at 10.1");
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

    /* With the switch, 11.0 is offered first, the Windows 7 build before the
     * other, and the 10.x versions follow (card #316). A build without the
     * switch offers none: test_umd_draw checks that. */
    D3D10_2DDI_ADAPTERFUNCS adapter_2;
    open.Interface = D3D10_1_7_DDI_INTERFACE_VERSION;
    open.pAdapterFuncs_2 = &adapter_2;
    check(OpenAdapter10_2(&open) == S_OK, "open adapter 10.2");
    UINT32 count = 0;
    UINT64 versions[16];
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &count, NULL) == S_OK &&
        count && count <= ARRAYSIZE(versions), "version count");
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &count, versions) == S_OK, "versions");
    check(count == (OSVGPU_EXPERIMENTAL_D3D10_1 ? 6u : 4u) &&
        versions[0] == D3D11_0_7_DDI_SUPPORTED && versions[1] == D3D11_0_DDI_SUPPORTED,
        "11.0 is offered first");
    for (UINT32 i = 2; i < count; ++i)
        check((versions[i] >> 48) == 10, "then only 10.x versions");
#if OSVGPU_EXPERIMENTAL_D3D10_1
    check(versions[2] == D3D10_1_7_DDI_SUPPORTED && versions[3] == D3D10_1_DDI_SUPPORTED &&
        versions[4] == D3D10_0_7_DDI_SUPPORTED && versions[5] == D3D10_0_DDI_SUPPORTED,
        "the 10.x versions keep their order");
#else
    check(versions[2] == D3D10_0_7_DDI_SUPPORTED && versions[3] == D3D10_0_DDI_SUPPORTED,
        "the 10.x versions keep their order");
#endif
    /* A caller with room for the 10.x versions alone is told it is too small. */
    UINT32 small = count - 2u;
    UINT64 untouched[16] = {0};
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &small, untouched) ==
        HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && small == count && !untouched[0],
        "too little room is refused and nothing is written");
    /* The 11.0 table's shader size query: compute names some storage, and every
     * other program gets the 10.x answer, here a refusal of a vertex program
     * that is only its two header words. */
    {
        osvgpu_umd_device sized = {0};
        D3D11DDI_DEVICEFUNCS functions;
        osvgpu_init_11_table(&functions, &sized);
        const UINT compute[2] = {0x00050040u, 2}, compute_5[2] = {0x00050050u, 2};
        const UINT vertex[2] = {0x00010040u, 2};
        const D3D10DDI_HDEVICE nobody = {NULL};
        check(functions.pfnCalcPrivateShaderSize(nobody, compute, NULL) == sizeof(void *) &&
            functions.pfnCalcPrivateShaderSize(nobody, compute_5, NULL) == sizeof(void *),
            "a compute shader's size query names some storage");
        check(functions.pfnCalcPrivateShaderSize(nobody, vertex, NULL) ==
                osvgpu_calc_shader_size(nobody, vertex, NULL) &&
            functions.pfnCalcPrivateShaderSize(nobody, vertex, NULL) == OSVGPU_REFUSED_SIZE,
            "another program gets the 10.x answer");
    }
    /* The pipeline answer beside an offered 11.0 DDI names every level the
     * driver has, one bit each (card #337). */
    {
        D3D11DDI_3DPIPELINESUPPORT_CAPS pipeline = {0};
        D3D10_2DDIARG_GETCAPS caps = {.Type = D3D11DDICAPS_3DPIPELINESUPPORT,
            .pData = &pipeline, .DataSize = sizeof(pipeline)};
        const UINT ten = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0);
        const UINT ten_one = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1);
        check(adapter_2.pfnGetCaps(open.hAdapter, &caps) == S_OK &&
            pipeline.Caps == (OSVGPU_EXPERIMENTAL_D3D10_1 ? ten | ten_one : ten),
            "the pipeline answer has a bit for each level, and none above 10.x");
    }
    check(adapter_2.pfnCloseAdapter(open.hAdapter) == S_OK, "close adapter 10.2");

    printf("PASS D3D11 device table: %u checks\n", checks);
    return 0;
}
