#define COBJMACROS
/* The D3D11 device table CreateDevice builds for an 11.0 interface with
 * OSVGPU_INTERNAL_D3D11_DDI=1, which of its slots hold stubs (cards #284 and
 * #277) and what each stub does.
 * Built with the switch on. CPU only: the Windows runtime calls none of it. */
#include "../src/um/osvgpu_umd_stub.c"
#include <stdio.h>
#include <stdlib.h>
#include <d3dcompiler.h>
#include "d3d11_compute_cases.h"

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
static UINT fixture_features3;
static unsigned char commands[65536];
static D3DDDI_ALLOCATIONLIST allocation_list[64];
static D3DDDI_PATCHLOCATIONLIST patch_list[1];
static UINT64 fence;

static HRESULT APIENTRY query_adapter(HANDLE handle, const D3DDDICB_QUERYADAPTERINFO *args)
{
    (void)handle;
    check(args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info) ||
          args->PrivateDriverDataSize == sizeof(osvgpu_umd_adapter_info_extended), "adapter info size");
    *(osvgpu_umd_adapter_info *)args->pPrivateDriverData = (osvgpu_umd_adapter_info){
        .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC, .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
        .size = sizeof(osvgpu_umd_adapter_info), .device_id = 0x26b1,
        .features = OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR, .features3 = fixture_features3,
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

static UINT indirect_locks, indirect_unlocks, indirect_submits;

static HRESULT APIENTRY indirect_lock(HANDLE h, D3DDDICB_LOCK *a)
{
    static UINT arguments[] = {99, 2, 1, 1};
    (void)h;
    check(a->hAllocation == 7 && a->Flags.ReadOnly, "indirect reads authoritative allocation");
    ++indirect_locks;
    a->pData = arguments;
    return S_OK;
}

static HRESULT APIENTRY indirect_unlock(HANDLE h, const D3DDDICB_UNLOCK *a)
{
    (void)h;
    check(a->NumAllocations == 1 && a->phAllocations[0] == 7, "release argument buffer");
    ++indirect_unlocks;
    return S_OK;
}

static HRESULT APIENTRY indirect_render(HANDLE h, D3DDDICB_RENDER *a)
{
    (void)h;
    struct osvgpu_wddm_compute_general packet = {0};
    check(a->CommandLength == OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES &&
        a->NumAllocations == 2, "indirect command size and references");
    memcpy(&packet, commands, a->CommandLength);
    check(packet.grid[0] == 2 && packet.grid[1] == 1 && packet.grid[2] == 1 &&
        packet.local[0] == 8 && packet.operation == OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL &&
        allocation_list[1].WriteOperation, "indirect grid, kernel and output binding");
    ++indirect_submits;
    return S_OK;
}

static void indirect_packet(void)
{
    D3DDDI_DEVICECALLBACKS cb = callbacks;
    cb.pfnLockCb = indirect_lock;
    cb.pfnUnlockCb = indirect_unlock;
    cb.pfnRenderCb = indirect_render;
    osvgpu_umd_device d = {.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .callbacks=&cb,
        .core_callbacks=&core_callbacks, .public_compute=TRUE, .context_created=TRUE,
        .context=(HANDLE)3, .command_buffer=commands, .command_buffer_size=sizeof(commands),
        .allocation_list=allocation_list, .allocation_list_size=ARRAYSIZE(allocation_list)};
    osvgpu_umd_shader cs = {.device=&d, .compute_local_x=8};
    cs.program.gprs = 8;
    cs.program_resource.device = &d;
    cs.program_resource.resident = TRUE;
    cs.program_resource.desc.width = 16;
    cs.program_resource.allocation = 5;
    osvgpu_umd_resource out = {.device=&d, .resident=TRUE, .allocation=6, .structured_stride=4};
    out.desc.width = 64;
    osvgpu_umd_uav uav = {.resource=&out, .element_count=16};
    d.shaders[OSVGPU_SHADER_COMPUTE] = &cs;
    d.cs_uavs[0] = &uav;
    osvgpu_umd_resource args = {.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device=&d,
        .allocated=TRUE, .allocation=7, .misc_flags=D3D11_DDI_RESOURCE_MISC_DRAWINDIRECT_ARGS};
    args.desc.flags = OSVGPU_UMD_RESOURCE_BUFFER;
    args.desc.width = 16;
    D3D11DDI_DEVICEFUNCS table;
    osvgpu_init_11_0_table(&table, &d);
    D3D10DDI_HDEVICE h = {&d};
    D3D10DDI_HRESOURCE r = {&args};
    table.pfnDispatchIndirect(h, r, 4);
    check(indirect_locks == 1 && indirect_unlocks == 1 && indirect_submits == 1,
        "one indirect dispatch at nonzero offset");
    table.pfnDispatchIndirect(h, r, 8);
    check(last_status == D3DDDIERR_DEVICEREMOVED && indirect_locks == 1,
        "short argument tail refused before locking");
    d.predicate_skip = TRUE;
    table.pfnDispatchIndirect(h, r, 4);
    table.pfnDispatch(h, 2, 1, 1);
    check(indirect_locks == 1 && indirect_submits == 1, "predication suppresses both dispatches");
    errors = 0;
}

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
    osvgpu_init_11_0_table(&table, &device);
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i) {
        const void *value = slot_of(&table, slots[i].offset);
        const void *stub = slot_of(&stubs, slots[i].offset);
        check(slots[i].offset == i * sizeof(void *), "the list follows the table's order");
        if (value == NULL || (value == stub) != slots[i].stub) {
            fprintf(stderr, "slot %s: %s, %s\n", slots[i].name, value ? "filled" : "empty",
                stub ? "has a stub" : "has no stub");
            check(FALSE, "no slot is empty and the stubs sit in the listed ones");
        }
        stubbed += slots[i].stub;
    }
    device.qualify_rgba8_4x = TRUE;
    device.qualify_compute_prepare = TRUE;
    osvgpu_init_11_0_table(&qualified, &device);
    unsigned added = 0;
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i)
        added += slot_of(&table, slots[i].offset) != slot_of(&qualified, slots[i].offset);
    check(added == 5 &&
        qualified.pfnResourceResolveSubresource != stubs.pfnResourceResolveSubresource &&
        qualified.pfnCsSetShader != stubs.pfnCsSetShader &&
        qualified.pfnCsSetUnorderedAccessViews != stubs.pfnCsSetUnorderedAccessViews &&
        qualified.pfnDispatch != stubs.pfnDispatch &&
        qualified.pfnDispatchIndirect != stubs.pfnDispatchIndirect,
        "qualification puts resolve and private compute callbacks over their stubs");
    device.qualify_compute_prepare = FALSE;
    device.public_compute = TRUE;
    osvgpu_init_11_0_table(&qualified, &device);
    check(qualified.pfnDispatchIndirect == osvgpu_dispatch_indirect_11_0 &&
        qualified.pfnDispatch == osvgpu_dispatch_11_0, "public compute indirect and direct dispatch");
    /* CheckCounter has a shared callback that reports no hardware counters.
     * Include it in both semantic inventories, as in the original 115/35. */
    unsigned compute_stubs = 1;
    for (unsigned i = 0; i < ARRAYSIZE(slots); ++i)
        compute_stubs += slot_of(&qualified, slots[i].offset) == slot_of(&stubs, slots[i].offset);
    check(stubbed + 1 == 22 && compute_stubs == 15, "semantic inventory of 150 hardware slots");
    printf("D3D11 11.0 implemented/stub: unqualified 128/22, public compute and resolve 135/15\n");
}

/* A call that reports nothing, and one that reports the device removed once. */
#define QUIET(call) do { const unsigned before = errors; call; \
    check(errors == before, "quiet: " #call); } while (0)
#define REFUSED(call) do { const unsigned before = errors; last_status = S_OK; call; \
    check(errors == before + 1 && last_status == D3DDDIERR_DEVICEREMOVED, \
        "refused: " #call); } while (0)

static const UINT *compute_tokens(ID3DBlob *blob)
{
    if (!blob) return NULL;
    const UINT *words = ID3D10Blob_GetBufferPointer(blob);
    const SIZE_T bytes = ID3D10Blob_GetBufferSize(blob);
    if (bytes < 8 * sizeof(UINT) || words[0] != 0x43425844 ||
        words[7] > bytes / sizeof(UINT) - 8)
        return NULL;
    for (UINT i = 0; i < words[7]; ++i) {
        const UINT offset = words[8 + i];
        if ((offset & 3) || offset > bytes - 4 * sizeof(UINT)) continue;
        const UINT *chunk = words + offset / sizeof(UINT);
        if ((chunk[0] == 0x52444853 || chunk[0] == 0x58454853) &&
            chunk[1] >= 2 * sizeof(UINT) && chunk[1] <= bytes - offset - 2 * sizeof(UINT) &&
            (chunk[2] >> 16) == 5 && chunk[3] <= chunk[1] / sizeof(UINT))
            return chunk + 2;
    }
    return NULL;
}

static void test_compute_matrix(const D3D11DDI_DEVICEFUNCS *table, D3D10DDI_HDEVICE handle)
{
    for (UINT i = 0; i < ARRAYSIZE(compute_cases); ++i) {
        const struct compute_case *test = &compute_cases[i];
        ID3DBlob *blob = NULL;
        const HRESULT compiled = D3DCompile(test->source, strlen(test->source), test->name,
            NULL, NULL, "main", test->profile, D3DCOMPILE_SKIP_OPTIMIZATION, 0, &blob, NULL);
        /* Public refusal only reads the stage in the size query. When the
         * host compiler lacks a kernel construct, exercise that ABI with
         * the corresponding shader version token and label the result. */
        const UINT header[] = {0x00050000u | ((test->profile[3] - '0') << 4) |
            (test->profile[5] - '0'), 2};
        const UINT *tokens = SUCCEEDED(compiled) ? compute_tokens(blob) : header;
        check(tokens != NULL, "compiled compute shader has a SHEX or SHDR chunk");
        SIZE_T size = table->pfnCalcPrivateShaderSize(handle, tokens, NULL);
        check(size == sizeof(void *), "compute stub private size");
        UINT_PTR private_data = ~(UINT_PTR)0;
        REFUSED(table->pfnCreateComputeShader(handle, tokens,
            (D3D10DDI_HSHADER){&private_data}, (D3D10DDI_HRTSHADER){0}));
        check(private_data == ~(UINT_PTR)0, "compute refusal does not publish driver state");
        printf("COMPUTE_DDI %s %s REFUSED\n", test->name,
            SUCCEEDED(compiled) ? "DXBC" : "VERSION_ONLY");
        if (blob) ID3D10Blob_Release(blob);
    }
}

/* Minimal framed SM5 streams exercise DDI ownership without compiling. */
static void tessellation_shader_lifecycle(const D3D11DDI_DEVICEFUNCS *t, D3D10DDI_HDEVICE h)
{
    osvgpu_umd_device *device = h.pDrvPrivate;
    osvgpu_umd_shader *previous = device->shader_list;
    D3D11DDI_DEVICEFUNCS compute_table;
    device->qualify_compute_prepare = TRUE;
    osvgpu_init_11_0_table(&compute_table, device);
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

    UINT hs_tokens[] = {0x30050, 6, 0x01001893, 0x01001894, 0x01001095, 0x0100003e};
    UINT ds_tokens[] = {0x40050, 5, 0x01001093, 0x01001095, 0x0100003e};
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
        !strcmp(device->refusal_reason, "tessellation control-point declarations must match the patch and stage linkage"),
        "patch draw with a mismatched domain input count is refused");
    QUIET(t->pfnDestroyShader(h, ds));
    QUIET(t->pfnDestroyShader(h, hs));
    for (UINT points = 1; points <= 32; ++points) {
        ds_tokens[2] = hs_tokens[2] = 0x01000093 | (points << 11);
        hs_tokens[3] = 0x01000094 | (points << 11);
        device->topology = OSVGPU_TESS_PATCH_LIST_1 + points - 1;
        QUIET(t->pfnCreateHullShader(h, hs_tokens, hs, no_runtime, NULL));
        QUIET(t->pfnCreateDomainShader(h, ds_tokens, ds, no_runtime, NULL));
        QUIET(t->pfnHsSetShader(h, hs));
        QUIET(t->pfnDsSetShader(h, ds));
        check(osvgpu_prepare_draw(device, points - 1, 0, FALSE, 0, 1, 0, NULL, NULL) == S_OK,
            "incomplete patch is discarded without submission");
        check(FAILED(osvgpu_prepare_draw(device, points, 0, FALSE, 0, 1, 0, NULL, NULL)) &&
            device->refusal_reason &&
            !strcmp(device->refusal_reason, "tessellation submission unavailable"),
            "each matched patch size reaches the submission boundary");
        QUIET(t->pfnDestroyShader(h, hs));
        QUIET(t->pfnDestroyShader(h, ds));
    }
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

/* Exercise non-null compute bindings through the published table. */
static void compute_bindings(const D3D11DDI_DEVICEFUNCS *t, D3D10DDI_HDEVICE h)
{
    osvgpu_umd_device *device = h.pDrvPrivate;
    osvgpu_umd_resource buffer = {.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,
        .allocated = TRUE, .device = device, .bind_flags = D3D10_DDI_BIND_CONSTANT_BUFFER,
        .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 16}};
    osvgpu_umd_srv view = {.resource = &buffer, .next = device->srv_list};
    osvgpu_umd_sampler sampler = {.device = device};
    device->srv_list = &view;
    D3D10DDI_HRESOURCE b = {&buffer};
    D3D10DDI_HSHADERRESOURCEVIEW v = {&view};
    D3D10DDI_HSAMPLER s = {&sampler};
    QUIET(t->pfnCsSetConstantBuffers(h, 1, 1, &b));
    QUIET(t->pfnCsSetShaderResources(h, 1, 1, &v));
    QUIET(t->pfnCsSetSamplers(h, 1, 1, &s));
    check(device->constant_buffers[OSVGPU_SHADER_COMPUTE][1] == &buffer &&
        device->shader_resources[OSVGPU_SHADER_COMPUTE][1] == &view &&
        device->samplers[OSVGPU_SHADER_COMPUTE][1] == &sampler, "CS bindings retained");
    b.pDrvPrivate = v.pDrvPrivate = s.pDrvPrivate = NULL;
    QUIET(t->pfnCsSetConstantBuffers(h, 1, 1, &b));
    QUIET(t->pfnCsSetShaderResources(h, 1, 1, &v));
    QUIET(t->pfnCsSetSamplers(h, 1, 1, &s));
    check(!device->constant_buffers[OSVGPU_SHADER_COMPUTE][1] &&
        !device->shader_resources[OSVGPU_SHADER_COMPUTE][1] &&
        !device->samplers[OSVGPU_SHADER_COMPUTE][1], "CS bindings cleared");
    device->srv_list = view.next;
}

/* Every stubbed slot, called through the runtime's table: unbinding forms and
 * releases are quiet, anything that needs the missing feature is refused, size
 * queries name some storage. */
static void stubs_behave(const D3D11DDI_DEVICEFUNCS *t, D3D10DDI_HDEVICE h)
{
    static osvgpu_umd_resource object;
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
    osvgpu_umd_device *owner = h.pDrvPrivate;
    osvgpu_umd_shader valid = {.magic=OSVGPU_SHADER_HANDLE_MAGIC, .device=owner,
        .stage=OSVGPU_SHADER_VERTEX};
    QUIET(t->pfnVsSetShaderWithIfaces(h, (D3D10DDI_HSHADER){&valid}, 0, NULL, NULL));
    check(owner->shaders[OSVGPU_SHADER_VERTEX] == &valid, "static interface shader bound");
    REFUSED(t->pfnVsSetShaderWithIfaces(h, none, 1, counts, NULL));
    check(owner->shaders[OSVGPU_SHADER_VERTEX] == &valid, "linkage refusal retains binding");
    t->pfnSetTextFilterSize(h, 2, 6);
    check(owner->text_filter_width == 2 && owner->text_filter_height == 6, "text kernel dimensions");
    IFACES(Ps);
    IFACES(Vs);
    IFACES(Gs);
    IFACES(Hs);
    IFACES(Ds);
    IFACES(Cs);
#undef IFACES

    check(t->pfnCalcPrivateGeometryShaderWithStreamOutput(h, NULL, NULL) == OSVGPU_REFUSED_SIZE &&
        t->pfnCalcDeferredContextHandleSize(h, D3D11DDI_HT_COMMANDLIST, &object) >=
            sizeof(void *) &&
        t->pfnCalcPrivateDeferredContextSize(h, NULL) >= sizeof(void *) &&
        t->pfnCalcPrivateCommandListSize(h, NULL) >= sizeof(void *),
        "each size query names some storage");
    REFUSED(t->pfnCreateGeometryShaderWithStreamOutput(h, NULL, shader, runtime_shader, NULL));
    REFUSED(t->pfnCreateComputeShader(h, code, shader, runtime_shader));

    QUIET(t->pfnDrawAuto(h));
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
            E_OUTOFMEMORY &&
        t->pfnRecycleCreateDeferredContext(h, NULL) == E_OUTOFMEMORY,
        "the recycled creates fail");
}

static unsigned viewport_submissions;

static HRESULT APIENTRY capture_viewport_draw(HANDLE handle, D3DDDICB_RENDER *render)
{
    (void)handle;
    struct osvgpu_wddm_viewport_draw packet;
    check(render->CommandLength == sizeof(packet) && render->NumAllocations == 3,
        "viewport-array draw size and allocation count");
    memcpy(&packet, commands, sizeof(packet));
    check(packet.textured.draw.count == 9 &&
        packet.viewports[0].scissor[1] == 0 && packet.viewports[0].scissor[3] == 16 &&
        packet.viewports[1].scissor[1] == 16 && packet.viewports[1].scissor[3] == 32 &&
        packet.viewports[2].scissor[1] == 32 && packet.viewports[2].scissor[3] == 48 &&
        packet.viewports[3].scissor[3] == 0, "three viewport rows and a disabled fourth");
    const struct osvgpu_draw_allocation views[] = {
        {0x100000, 16384, 0, 64, 48, 256, DXGI_FORMAT_R8G8B8A8_UNORM},
        {0x110000, 4096, 1, 240, 1, 240, 0},
        {0x120000, 4096, 1, 384, 1, 384, 0},
    };
    struct osvgpu_texture_pools pools;
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS], reason;
    size_t words;
    check(!osvgpu_textured_draw_prepare(&packet.textured, sizeof(packet), views,
        ARRAYSIZE(views), 0x300000, &pools, push, ARRAYSIZE(push), &words, &reason) &&
        words > 0, "encode UMD viewport-array draw for C997");
    ++viewport_submissions;
    return S_OK;
}

static void viewport_array_draw(const D3D11DDI_DEVICEFUNCS *table, osvgpu_umd_device *device)
{
    osvgpu_umd_device copy = *device;
    const D3D10DDI_HDEVICE handle = {&copy};
    D3DDDI_DEVICECALLBACKS draw_callbacks = callbacks;
    draw_callbacks.pfnRenderCb = capture_viewport_draw;
    copy.callbacks = &draw_callbacks;
    osvgpu_umd_resource target = {
        .device = &copy, .allocation = 1, .allocated = TRUE, .resident = TRUE,
        .desc = {.width = 64, .height = 48, .pitch = 256, .format = DXGI_FORMAT_R8G8B8A8_UNORM},
    };
    osvgpu_umd_rtv rtv = {.resource = &target, .format = DXGI_FORMAT_R8G8B8A8_UNORM};
    D3D10DDIARG_SIGNATURE_ENTRY viewport = {
        .SystemValue = D3D10_SB_NAME_VIEWPORT_ARRAY_INDEX, .Register = 2, .Mask = 1,
    };
    osvgpu_umd_shader vs = {
        .native_status = S_OK, .program = {.code_bytes = 112, .gprs = 8},
        .program_resource = {.device = &copy, .allocation = 2, .allocated = TRUE, .resident = TRUE},
        .signatures = {.pOutputSignature = &viewport, .NumOutputSignatureEntries = 1},
    };
    osvgpu_umd_shader ps = {
        .native_status = S_OK, .program = {.code_bytes = 128, .gprs = 8},
        .program_resource = {.device = &copy, .allocation = 3, .allocated = TRUE, .resident = TRUE},
    };
    copy.shaders[OSVGPU_SHADER_VERTEX] = &vs;
    copy.shaders[OSVGPU_SHADER_PIXEL] = &ps;
    copy.render_targets[0] = &rtv;
    copy.render_target_count = 1;
    copy.topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    const D3D10_DDI_VIEWPORT viewports[] = {
        {0, 0, 64, 16, 0, 1}, {0, 16, 64, 16, 0, 1}, {0, 32, 64, 16, 0, 1},
    };
    table->pfnSetViewports(handle, ARRAYSIZE(viewports), 0, viewports);
    const unsigned before = viewport_submissions;
    table->pfnDraw(handle, 9, 0);
    check(viewport_submissions == before + 1, "D3D11 submitted the viewport-array draw");
    copy.d3d11_viewport_draws = FALSE;
    table->pfnDraw(handle, 9, 0);
    check(viewport_submissions == before + 1 && copy.last_error == DXGI_ERROR_UNSUPPORTED,
        "viewport-array draw is refused with the path disabled");
}

#define GUARD 512
union any_table {
    D3D10DDI_DEVICEFUNCS ten;
    D3D10_1DDI_DEVICEFUNCS ten_one;
    D3D11DDI_DEVICEFUNCS eleven;
    D3D11_1DDI_DEVICEFUNCS eleven_one;
    unsigned char bytes[sizeof(D3D11DDI_DEVICEFUNCS) + GUARD];
};

static BOOL untouched_from(const union any_table *table, size_t from)
{
    for (size_t i = from; i < sizeof(table->bytes); ++i)
        if (table->bytes[i] != 0xa5) return FALSE;
    return TRUE;
}

#include "test_umd_video.inc"

static PFND3D10DDI_RETRIEVESUBOBJECT retrieve_subobject;
static HRESULT create(D3D10DDI_ADAPTERFUNCS *adapter, D3D10DDI_HADAPTER handle, UINT interface_version,
    osvgpu_umd_device *device, union any_table *table)
{
    memset(table->bytes, 0xa5, sizeof(table->bytes));
    memset(device, 0, sizeof(*device));
    D3D10DDIARG_CREATEDEVICE args = {
        .hRTDevice = {(HANDLE)2}, .Interface = interface_version,
        .hDrvDevice = {device}, .pKTCallbacks = &callbacks,
        .pDeviceFuncs = &table->ten, .pUMCallbacks = &core_callbacks,
        .ppfnRetrieveSubObject = &retrieve_subobject,
    };
    return adapter->pfnCreateDevice(handle, &args);
}

#if OSVGPU_INTERNAL_D3D11_COMPUTE
#include "test_umd_d3d11_compute.inc"
#endif

#include "test_dwm_fl11_sequence.inc"
#include "test_fl11_creation.inc"

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--dwm-fl11-sequence")) return dwm_sequence();
    fl11_creation_sequence();
    audit();
    indirect_packet();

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
        osvgpu_init_11_0_table(&expected, &device);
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
        if (!i) test_compute_matrix(&table.eleven, handle);
        viewport_array_draw(&table.eleven, &device);
        tessellation_shader_lifecycle(&table.eleven, handle);
        compute_bindings(&table.eleven, handle);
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
    check(!table.ten_one.pfnResourceResolveSubresource && table.ten_one.pfnSetTextFilterSize &&
        table.ten_one.pfnDrawAuto && table.ten_one.pfnCalcPrivateGeometryShaderWithStreamOutput &&
        table.ten_one.pfnCreateGeometryShaderWithStreamOutput, "10.1 optional slots");
    table.ten_one.pfnDestroyDevice((D3D10DDI_HDEVICE){&plain});
#endif

    check(create(&adapter, open.hAdapter, D3D11_1_DDI_INTERFACE_VERSION, &plain, &table) == S_OK,
        "11.1 device");
    check(untouched_from(&table, sizeof(table.eleven_one)), "11.1 table bounds");
    for (size_t i = 0; i < sizeof(table.eleven_one); i += sizeof(void *))
        check(slot_of(&table.eleven_one, i) != NULL, "11.1 populated callback");
    D3D10DDI_HDEVICE h11 = {&plain};
    check(retrieve_subobject && test_video_table(retrieve_subobject, h11) == 0, "11.1 video subobject");
    check(OsvgpuTakeVideoRetrievalForms() == (OSVGPU_VIDEO_TABLE_OUTPUT | OSVGPU_VIDEO_TABLE_INPUT |
        OSVGPU_VIDEO_TABLE_INPUT_RESERVED | OSVGPU_VIDEO_TABLE_REJECTED) &&
        !OsvgpuTakeVideoRetrievalForms(), "video retrieval forms are recorded and consumed");
    table.eleven_one.pfnVsSetConstantBuffers(h11, 0, 0, NULL, NULL, NULL);
    check(table.eleven_one.pfnFlush(h11, D3D11_1DDI_FLUSH_UNLESS_NO_COMMANDS), "11.1 flush");
    table.eleven_one.pfnRelocateDeviceFuncs(h11, &moved.eleven_one);
    check((void *)plain.device_functions == &moved.eleven_one, "11.1 relocated table");
    table.eleven_one.pfnDestroyDevice(h11);
    check(create(&adapter, open.hAdapter, D3D11_0_vista_DDI_INTERFACE_VERSION, &plain, &table) ==
        DXGI_ERROR_UNSUPPORTED && untouched_from(&table, 0) && !plain.magic, "11.0 Vista refused");
    check(!contexts && !queues, "nothing is left");
#if OSVGPU_INTERNAL_D3D11_COMPUTE
    test_production_compute(&adapter, open.hAdapter);
#endif
    check(adapter.pfnCloseAdapter(open.hAdapter) == S_OK, "close adapter");

    /* With the switch, 11.0 is offered first, the Windows 7 build before the
     * other, and the 10.x versions follow (card #316). A build without the
     * switch offers none: test_umd_draw checks that. */
    D3D10_2DDI_ADAPTERFUNCS adapter_2;
    open.Interface = D3D10_1_7_DDI_INTERFACE_VERSION;
    fixture_features3 = OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE;
    open.pAdapterFuncs_2 = &adapter_2;
    check(OpenAdapter10_2(&open) == S_OK, "open adapter 10.2");
    UINT32 count = 0;
    UINT64 versions[16];
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &count, NULL) == S_OK &&
        count && count <= ARRAYSIZE(versions), "version count");
    check(adapter_2.pfnGetSupportedVersions(open.hAdapter, &count, versions) == S_OK, "versions");
    check(count == (OSVGPU_EXPERIMENTAL_D3D10_1 ? 7u : 5u) &&
        versions[0] == D3D11_1_DDI_SUPPORTED && versions[1] == D3D11_0_7_DDI_SUPPORTED && versions[2] == D3D11_0_DDI_SUPPORTED,
        "11.1 is offered first");
    for (UINT32 i = 3; i < count; ++i)
        check((versions[i] >> 48) == 10, "then only 10.x versions");
#if OSVGPU_EXPERIMENTAL_D3D10_1
    check(versions[3] == D3D10_1_7_DDI_SUPPORTED && versions[4] == D3D10_1_DDI_SUPPORTED &&
        versions[5] == D3D10_0_7_DDI_SUPPORTED && versions[6] == D3D10_0_DDI_SUPPORTED,
        "the 10.x versions keep their order");
#else
    check(versions[3] == D3D10_0_7_DDI_SUPPORTED && versions[4] == D3D10_0_DDI_SUPPORTED,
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
        osvgpu_init_11_0_table(&functions, &sized);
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
    {
        D3D11DDI_SHADER_CAPS shader_caps = {.Caps = ~0u};
        D3D10_2DDIARG_GETCAPS caps = {.Type = D3D11DDICAPS_SHADER,
            .pData = &shader_caps, .DataSize = sizeof(shader_caps)};
        const UINT expected = (fixture_features3 & OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE) ?
            D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X : 0;
        check(adapter_2.pfnGetCaps(open.hAdapter, &caps) == S_OK && shader_caps.Caps == expected,
            "optional FL10.x compute follows the adapter capability");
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
            pipeline.Caps == ((OSVGPU_EXPERIMENTAL_D3D10_1 ? ten | ten_one : ten) |
                (OSVGPU_INTERNAL_D3D11_FL11 ? D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0) : 0)),
            "the pipeline mask matches this build");
    }
    check(adapter_2.pfnCloseAdapter(open.hAdapter) == S_OK, "close adapter 10.2");

    printf("PASS D3D11 device table: %u checks\n", checks);
    return 0;
}
