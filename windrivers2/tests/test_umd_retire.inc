/* SPDX-License-Identifier: MIT */
/* Backing pages of destroyed allocations must outlive the submitted work, on
 * the discard model: an event queued on the context is set once the GPU has
 * completed the submissions made before it. */
static UINT retire_synchronous_destroys;
static const void *retire_pages_at_context_destroy;
static UINT retire_context_destroys;
static PFND3DDDI_DESTROYCONTEXTCB retire_destroy_context;

static BOOL retire_committed(const void *pages)
{
    MEMORY_BASIC_INFORMATION region;
    assert(VirtualQuery(pages, &region, sizeof(region)) == sizeof(region));
    return region.State == MEM_COMMIT;
}

/* A synchronous destroy returns after the queued work. */
static HRESULT APIENTRY free2_discard(HANDLE device, const D3DDDICB_DEALLOCATE2 *destroy)
{
    assert(destroy->Flags.SynchronousDestroy && !destroy->Flags.AssumeNotInUse);
    D3DDDICB_DEALLOCATE plain;
    memset(&plain, 0, sizeof(plain));
    plain.hResource = destroy->hResource;
    plain.NumAllocations = destroy->NumAllocations;
    plain.HandleList = destroy->HandleList;
    ++retire_synchronous_destroys;
    discard_gpu_run(discard_submitted);
    return free_discard(device, &plain);
}

static HRESULT APIENTRY retire_context_destroy(HANDLE device,
    const D3DDDICB_DESTROYCONTEXT *destroy)
{
    if (retire_pages_at_context_destroy)
        assert(!retire_committed(retire_pages_at_context_destroy));
    ++retire_context_destroys;
    return retire_destroy_context(device, destroy);
}

/* callbacks is the table the device points at. */
static void test_retirement(D3D10DDI_HDEVICE handle, D3DDDI_DEVICECALLBACKS *callbacks,
    const D3D11DDI_DEVICEFUNCS *table, const D3D11DDIARG_CREATERESOURCE *desc,
    D3D10DDI_HRESOURCE buffer, PFND3D10DDI_DESTROYRESOURCE destroy,
    PFND3D10DDI_RESOURCEMAP map, PFND3D10DDI_RESOURCEUNMAP unmap)
{
    osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
    osvgpu_umd_resource *resource = buffer.pDrvPrivate;
    const D3D10DDI_HRTRESOURCE runtime = {(HANDLE)21};
#define RETIRE_CREATE() do { discard_reset(); \
    table->pfnCreateResource(handle, desc, buffer, runtime); \
    assert(resource->allocated && resource->pixels); } while (0)

    discard_reset(); /* Completes whatever earlier cases left queued. */
    assert(osvgpu_submit_pending_render(device) == S_OK && !device->deferred_count);

    /* Destroyed with its submission pending: the kernel is asked at once, the
     * pages stay until the work has retired. */
    RETIRE_CREATE();
    void *pages = resource->pixels;
    /* Through the driver's own submission, which is what it counts. */
    assert(osvgpu_make_resource_resident(resource) == S_OK);
    device->allocation_list[0].hAllocation = resource->allocation;
    device->pending_command_bytes = sizeof(UINT);
    device->pending_allocations = 1;
    device->render_pending = TRUE;
    assert(osvgpu_submit_pending_render(device) == S_OK && discard_renders == 1);
    retire_synchronous_destroys = 0;
    destroy(handle, buffer);
    assert(resource11_frees == 1 && discard_signals == 1 && !retire_synchronous_destroys);
    assert(device->deferred_count == 1 && retire_committed(pages));
    assert(osvgpu_submit_pending_render(device) == S_OK);
    assert(device->deferred_count == 1 && retire_committed(pages));
    discard_gpu_run(discard_submitted);
    assert(retire_committed(pages)); /* Nothing has called the driver yet. */
    assert(osvgpu_submit_pending_render(device) == S_OK);
    assert(!device->deferred_count && !device->deferred_bytes && !retire_committed(pages));
    assert(device->retired_serial == device->submitted_serial);

    /* With nothing outstanding the pages go at once, with no event. */
    RETIRE_CREATE();
    pages = resource->pixels;
    destroy(handle, buffer);
    assert(!discard_signals && !device->deferred_count && !retire_committed(pages));

    /* So does a resource made ready for a draw that was then dropped: it is
     * referenced, but nothing that names it was submitted. */
    RETIRE_CREATE();
    pages = resource->pixels;
    assert(osvgpu_make_resource_resident(resource) == S_OK);
    destroy(handle, buffer);
    assert(!discard_signals && !device->deferred_count && !retire_committed(pages));

    /* Pages leave in submission order. */
    RETIRE_CREATE();
    void *const first = resource->pixels;
    discard_draw(resource);
    destroy(handle, buffer);
    table->pfnCreateResource(handle, desc, buffer, runtime);
    void *const second = resource->pixels;
    assert(second != first);
    discard_draw(resource);
    destroy(handle, buffer);
    assert(device->deferred_count == 2);
    discard_gpu_run(discard_submitted - 1);
    assert(osvgpu_submit_pending_render(device) == S_OK);
    assert(device->deferred_count == 1 && !retire_committed(first) && retire_committed(second));
    discard_gpu_run(discard_submitted);
    assert(osvgpu_submit_pending_render(device) == S_OK);
    assert(!device->deferred_count && !retire_committed(second));

    /* Renamed backings: the current one and both spares are still being read. */
    RETIRE_CREATE();
    void *renamed[3] = {resource->pixels, NULL, NULL};
    D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
    for (UINT i = 1; i < 3; ++i) {
        discard_draw(resource);
        map(handle, buffer, 0, D3D10_DDI_MAP_WRITE_DISCARD,
            D3D10_DDI_MAP_FLAG_DONOTWAIT, &mapped);
        renamed[i] = resource->pixels;
        assert(mapped.pData == renamed[i] && renamed[i] != renamed[i - 1]);
        unmap(handle, buffer, 0);
    }
    discard_draw(resource);
    assert(discard_internal_allocs == 2 && !discard_completed);
    destroy(handle, buffer);
    assert(resource11_frees == 1 && discard_internal_frees == 2);
    assert(device->deferred_count == 3 && retire_committed(renamed[0]) &&
        retire_committed(renamed[1]) && retire_committed(renamed[2]));
    discard_gpu_run(discard_submitted);
    assert(osvgpu_submit_pending_render(device) == S_OK);
    assert(!device->deferred_count && !retire_committed(renamed[0]) &&
        !retire_committed(renamed[1]) && !retire_committed(renamed[2]));

    /* No event can be queued: the destruction is synchronous. */
    RETIRE_CREATE();
    pages = resource->pixels;
    discard_draw(resource);
    discard_signal_result = D3DDDIERR_DEVICEREMOVED;
    retire_synchronous_destroys = 0;
    destroy(handle, buffer);
    assert(retire_synchronous_destroys == 1 && resource11_frees == 1);
    assert(!device->deferred_count && !retire_committed(pages) && device->retirement_lost);

    /* Not even that: the pages are never freed. */
    RETIRE_CREATE();
    pages = resource->pixels;
    discard_draw(resource);
    discard_signal_result = D3DDDIERR_DEVICEREMOVED;
    callbacks->pfnDeallocate2Cb = NULL;
    destroy(handle, buffer);
    callbacks->pfnDeallocate2Cb = free2_discard;
    assert(resource11_frees == 1 && !device->deferred_count && retire_committed(pages));
    assert(VirtualFree(pages, 0, MEM_RELEASE));
    device->retirement_lost = FALSE;

    /* The list is bounded in entries: the next one is destroyed synchronously. */
    discard_reset();
    assert(osvgpu_submit_pending_render(device) == S_OK && !device->deferred_count);
    retire_synchronous_destroys = 0;
    for (UINT i = 0; i < OSVGPU_DEFERRED_MAX_ENTRIES; ++i) {
        resource11_allocs = resource11_frees = 0;
        table->pfnCreateResource(handle, desc, buffer, runtime);
        discard_draw(resource);
        destroy(handle, buffer);
    }
    assert(device->deferred_count == OSVGPU_DEFERRED_MAX_ENTRIES && !retire_synchronous_destroys);
    resource11_allocs = resource11_frees = 0;
    table->pfnCreateResource(handle, desc, buffer, runtime);
    pages = resource->pixels;
    discard_draw(resource);
    destroy(handle, buffer);
    assert(retire_synchronous_destroys == 1 && !retire_committed(pages));
    assert(device->deferred_count == OSVGPU_DEFERRED_MAX_ENTRIES);
    assert(osvgpu_submit_pending_render(device) == S_OK);
    assert(!device->deferred_count && !device->deferred_bytes);

    /* And in bytes. */
    RETIRE_CREATE();
    pages = resource->pixels;
    discard_draw(resource);
    device->deferred_bytes = OSVGPU_DEFERRED_MAX_BYTES;
    retire_synchronous_destroys = 0;
    destroy(handle, buffer);
    assert(retire_synchronous_destroys == 1 && !discard_signals && !retire_committed(pages));
    device->deferred_bytes = 0;
#undef RETIRE_CREATE
    puts("Retirement: destroyed pages outlive pending work, renamed backings included; "
         "order, synchronous fallback and bounds passed");
}

/* DestroyDevice with work in flight: it waits and frees before the context
 * goes; pages whose work never retires are kept. */
static void test_retirement_at_device_destroy(D3D10DDI_HADAPTER adapter,
    PFND3D10DDI_CREATEDEVICE create_device, D3D10DDIARG_CREATEDEVICE *create,
    D3DDDI_DEVICECALLBACKS *callbacks, BOOL use_10_1,
    const D3D11DDI_DEVICEFUNCS *table, const D3D11DDIARG_CREATERESOURCE *desc,
    D3D10DDI_HRESOURCE buffer)
{
    osvgpu_umd_resource *resource = buffer.pDrvPrivate;
    retire_destroy_context = callbacks->pfnDestroyContextCb;
    callbacks->pfnDestroyContextCb = retire_context_destroy;
    for (UINT retires = 0; retires < 2; ++retires) {
        discard_reset();
        assert(create_device(adapter, create) == S_OK);
        const D3D10DDI_HDEVICE handle = create->hDrvDevice;
        osvgpu_umd_device *device = osvgpu_device_from_handle(handle);
        const PFND3D10DDI_DESTROYRESOURCE destroy = use_10_1 ?
            create->p10_1DeviceFuncs->pfnDestroyResource :
            create->pDeviceFuncs->pfnDestroyResource;
        const PFND3D10DDI_DESTROYDEVICE destroy_device = use_10_1 ?
            create->p10_1DeviceFuncs->pfnDestroyDevice :
            create->pDeviceFuncs->pfnDestroyDevice;
        table->pfnCreateResource(handle, desc, buffer, (D3D10DDI_HRTRESOURCE){(HANDLE)21});
        void *const pages = resource->pixels;
        discard_draw(resource);
        destroy(handle, buffer);
        assert(device->deferred_count == 1 && retire_committed(pages));
        HANDLE gpu = NULL;
        if (retires) {
            gpu = CreateThread(NULL, 0, discard_complete_later,
                (void *)(UINT_PTR)discard_submitted, 0, NULL);
            assert(gpu);
            retire_pages_at_context_destroy = pages;
        } else {
            device->deferred_drain_ms = 150;
            retire_pages_at_context_destroy = NULL;
        }
        const UINT contexts = retire_context_destroys;
        const ULONGLONG from = GetTickCount64();
        destroy_device(handle);
        const ULONGLONG waited = GetTickCount64() - from;
        assert(retire_context_destroys == contexts + 1 && waited >= 50);
        if (retires) {
            assert(!retire_committed(pages) && waited < 5000);
            assert(WaitForSingleObject(gpu, INFINITE) == WAIT_OBJECT_0 && CloseHandle(gpu));
        } else {
            assert(retire_committed(pages) && VirtualFree(pages, 0, MEM_RELEASE));
            discard_pending_signals = 0; /* The driver closed that event. */
        }
    }
    retire_pages_at_context_destroy = NULL;
    callbacks->pfnDestroyContextCb = retire_destroy_context;
    puts("Retirement: DestroyDevice waits for work in flight and keeps pages that never retire");
}
