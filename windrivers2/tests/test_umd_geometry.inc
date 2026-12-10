/* CPU-only matched VS/GS/PS draw with real compiler DLL and mocked WDDM. */
enum { GEOMETRY_TARGET = 100, GEOMETRY_VERTEX = 101, GEOMETRY_PROGRAM = 102 };
struct geometry_fixture {
    osvgpu_umd_device *device;
    osvgpu_umd_resource_desc desc[5];
    UINT allocated, resident, evicted, deallocated, rendered;
    BOOL reject_render, reject_residency, pending_residency, omit_fence, reject_wait;
    UINT waited, geometry_accepted, pending_requests;
    BOOL paging_destroyed, context_destroyed;
    const BYTE *images[3];
    BOOL in_flight[3], destroy_requested[3];
    uint32_t baseline[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t baseline_words;
};

static HRESULT APIENTRY geometry_allocate(HANDLE handle, D3DDDICB_ALLOCATE *allocate)
{
    struct geometry_fixture *f = handle;
    assert(!allocate->hResource && allocate->NumAllocations == 1 && f->allocated < 3);
    D3DDDI_ALLOCATIONINFO2 *info = allocate->pAllocationInfo2;
    const struct osvgpu_qualify_program_upload *upload = info->pPrivateDriverData;
    const UINT stages[] = {OSVGPU_SHADER_VERTEX, OSVGPU_SHADER_PIXEL, OSVGPU_SHADER_GEOMETRY};
    assert(!info->pSystemMem && upload->magic == OSVGPU_QUALIFY_PROGRAM_MAGIC);
    assert(upload->stage == stages[f->allocated] && upload->gprs && upload->gprs <= 255);
    assert(upload->image_bytes > OSVGPU_SHADER_HEADER_BYTES &&
        upload->image_bytes <= sizeof(upload->image) && !(upload->image_bytes % 16));
    assert(info->PrivateDriverDataSize ==
        offsetof(struct osvgpu_qualify_program_upload, image) + upload->image_bytes);
    BYTE *copy = VirtualAlloc(NULL, sizeof(upload->image), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    DWORD previous;
    assert(copy && copy != upload->image);
    memcpy(copy, upload->image, upload->image_bytes);
    assert(VirtualProtect(copy, sizeof(upload->image), PAGE_READONLY, &previous));
    f->images[f->allocated] = copy;
    const UINT index = 2 + f->allocated++;
    f->desc[index] = (osvgpu_umd_resource_desc){
        .flags = OSVGPU_UMD_RESOURCE_BUFFER, .height = 1,
        .width = upload->image_bytes, .pitch = upload->image_bytes,
        .allocation_bytes = sizeof(upload->image),
    };
    info->hAllocation = GEOMETRY_TARGET + index;
    return S_OK;
}

static HRESULT APIENTRY geometry_resident(HANDLE handle, D3DDDI_MAKERESIDENT *resident)
{
    struct geometry_fixture *f = handle;
    assert(resident->hPagingQueue == 2);
    if (f->reject_residency) {
        assert(resident->NumAllocations == 1 && resident->AllocationList[0] == GEOMETRY_PROGRAM + 2);
        return E_OUTOFMEMORY;
    }
    if (f->pending_residency) {
        assert(resident->NumAllocations == 1 && resident->AllocationList[0] == GEOMETRY_PROGRAM + 2);
        ++f->pending_requests;
        resident->PagingFenceValue = f->omit_fence ? 0 : 7;
        return E_PENDING;
    }
    assert(resident->NumAllocations == 1 &&
        resident->AllocationList[0] == GEOMETRY_PROGRAM + f->resident);
    ++f->resident;
    return S_OK;
}

static HRESULT APIENTRY geometry_wait(HANDLE handle,
    const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *wait)
{
    struct geometry_fixture *f = handle;
    assert(wait->ObjectCount == 1 && wait->ObjectHandleArray[0] == 1 &&
        wait->FenceValueArray[0] == 7 && f->rendered <= 1);
    ++f->waited;
    return f->reject_wait ? E_FAIL : S_OK;
}

static HRESULT APIENTRY geometry_evict(HANDLE handle, D3DDDICB_EVICT *evict)
{
    (void)handle;
    (void)evict;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

static HRESULT APIENTRY geometry_free(HANDLE handle, const D3DDDICB_DEALLOCATE *free_cb)
{
    struct geometry_fixture *f = handle;
    assert(!free_cb->hResource && free_cb->NumAllocations == 1 &&
        free_cb->HandleList[0] == GEOMETRY_PROGRAM + 2 - f->deallocated);
    ++f->evicted; /* residency ended by destruction */
    const UINT index = 2 - f->deallocated;
    assert(f->images[index] && !f->destroy_requested[index]);
    f->destroy_requested[index] = TRUE;
    ++f->deallocated;
    return S_OK;
}

/* The mock holds allocation-list references until simulated completion.
 * DeallocateCb records handle retirement while those references are live. */
static HRESULT APIENTRY geometry_destroy_paging(HANDLE handle, const D3DDDI_DESTROYPAGINGQUEUE *destroy)
{
    struct geometry_fixture *f = handle;
    assert(destroy->hPagingQueue == 2 && f->deallocated == 3);
    f->paging_destroyed = TRUE;
    return S_OK;
}

static HRESULT APIENTRY geometry_destroy_context(HANDLE handle, const D3DDDICB_DESTROYCONTEXT *destroy)
{
    struct geometry_fixture *f = handle;
    assert(destroy->hContext == (HANDLE)1 && f->paging_destroyed);
    f->context_destroyed = TRUE;
    return S_OK;
}

static void geometry_complete(struct geometry_fixture *f)
{
    assert(f->context_destroyed && f->geometry_accepted == 1);
    for (UINT i = 0; i < 3; ++i) {
        MEMORY_BASIC_INFORMATION memory;
        assert(f->in_flight[i] && f->destroy_requested[i]);
        assert(VirtualQuery(f->images[i], &memory, sizeof(memory)) &&
            memory.State == MEM_COMMIT && memory.Protect == PAGE_READONLY);
        f->in_flight[i] = FALSE;
        assert(VirtualFree((void *)f->images[i], 0, MEM_RELEASE));
        f->images[i] = NULL;
    }
}

static void geometry_dump(const char *path, const void *data, size_t bytes)
{
    FILE *out = fopen(path, "wb");
    assert(out && fwrite(data, 1, bytes, out) == bytes && fclose(out) == 0);
}

static HRESULT APIENTRY geometry_render(HANDLE handle, D3DDDICB_RENDER *render)
{
    struct geometry_fixture *f = handle;
    osvgpu_umd_device *device = f->device;
    const struct osvgpu_wddm_geometry_draw *packet = device->command_buffer;
    const struct osvgpu_wddm_draw *draw = &packet->draw;
    const BOOL gs = draw->operation == OSVGPU_WDDM_COMMAND_GEOMETRY_DRAW;
    assert(gs == (device->shaders[OSVGPU_SHADER_GEOMETRY] != NULL));
    assert(render->NumAllocations == (gs ? 5u : 4u) && !render->NumPatchLocations);
    struct osvgpu_draw_allocation views[5];
    uint64_t write_mask = 0;
    for (UINT i = 0; i < render->NumAllocations; ++i) {
        D3DKMT_HANDLE allocation = device->allocation_list[i].hAllocation;
        assert(allocation >= GEOMETRY_TARGET && allocation < GEOMETRY_TARGET + 5);
        const UINT index = allocation - GEOMETRY_TARGET;
        if (index >= 2)
            assert(f->images[index - 2] && !f->destroy_requested[index - 2]);
        const osvgpu_umd_resource_desc *desc = &f->desc[index];
        views[i] = (struct osvgpu_draw_allocation){
            UINT64_C(0x130010000) + index * 4096, desc->allocation_bytes, desc->flags,
            desc->width, desc->height, desc->pitch, desc->format,
        };
        assert(device->allocation_list[i].WriteOperation == (i == draw->target));
        if (device->allocation_list[i].WriteOperation) write_mask |= UINT64_C(1) << i;
    }
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t words = 0;
    if (gs) {
        assert(render->CommandLength == sizeof(*packet) && packet->gs == 4);
        assert(device->allocation_list[packet->gs].hAllocation == GEOMETRY_PROGRAM + 2);
        const struct osvgpu_compiled_program *program = &device->shaders[2]->program;
        assert(packet->gs_bytes == program->code_bytes && packet->gs_gprs == program->gprs);
        assert(!osvgpu_encode_c997_geometry_draw(packet, sizeof(*packet), views,
            render->NumAllocations, write_mask, push, ARRAYSIZE(push), &words));
        assert(words > f->baseline_words);
        geometry_dump("geometry.push", push, words * sizeof(*push));
        assert(osvgpu_encode_c997_geometry_draw(packet, sizeof(*packet), views,
            render->NumAllocations, write_mask | (UINT64_C(1) << packet->gs),
            push, ARRAYSIZE(push), &words) == OSVGPU_DRAW_INVALID && !words);
        assert(osvgpu_encode_c997_geometry_draw(packet, sizeof(*packet), views,
            render->NumAllocations, 0, push, ARRAYSIZE(push), &words) == OSVGPU_DRAW_INVALID && !words);
        struct osvgpu_draw_allocation saved = views[packet->gs];
        views[packet->gs].gpu_va = views[draw->vs].gpu_va;
        assert(osvgpu_encode_c997_geometry_draw(packet, sizeof(*packet), views,
            render->NumAllocations, write_mask, push, ARRAYSIZE(push), &words) ==
            OSVGPU_DRAW_INVALID && !words);
        views[packet->gs] = saved;
        struct osvgpu_wddm_geometry_draw invalid = *packet;
        invalid.gs = draw->vs;
        assert(osvgpu_encode_c997_geometry_draw(&invalid, sizeof(invalid), views,
            render->NumAllocations, write_mask, push, ARRAYSIZE(push), &words) && !words);
        invalid = *packet;
        invalid.gs_bytes += 16;
        assert(osvgpu_encode_c997_geometry_draw(&invalid, sizeof(invalid), views,
            render->NumAllocations, write_mask, push, ARRAYSIZE(push), &words) && !words);
        invalid = *packet;
        invalid.draw.topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
        assert(osvgpu_encode_c997_geometry_draw(&invalid, sizeof(invalid), views,
            render->NumAllocations, write_mask, push, ARRAYSIZE(push), &words) == OSVGPU_DRAW_UNSUPPORTED && !words);
    } else {
        assert(render->CommandLength == sizeof(*draw));
        assert(!osvgpu_draw_validate(draw, views, render->NumAllocations, NULL));
        assert(!osvgpu_encode_c997_draw(draw, views, render->NumAllocations,
            push, ARRAYSIZE(push), &words));
        if (f->rendered) {
            assert(words == f->baseline_words && !memcmp(f->baseline, push, words * sizeof(*push)));
            geometry_dump("restored.push", push, words * sizeof(*push));
        } else {
            f->baseline_words = words;
            memcpy(f->baseline, push, words * sizeof(*push));
            geometry_dump("baseline.push", push, words * sizeof(*push));
        }
    }
    if (gs && !f->reject_render) {
        ++f->geometry_accepted;
        for (UINT i = 0; i < 3; ++i) f->in_flight[i] = TRUE;
    }
    ++f->rendered;
    return f->reject_render ? E_FAIL : S_OK;
}

static D3D10DDI_HSHADER geometry_create(D3D10DDI_HDEVICE device, const char *path, UINT stage, BOOL supported)
{
    UINT data[1024];
    FILE *file = fopen(path, "rb");
    assert(file);
    const size_t words = fread(data, sizeof(*data), ARRAYSIZE(data), file);
    assert(!ferror(file) && feof(file) && fclose(file) == 0);
    assert(words >= 8 && data[0] == 0x43425844 && data[6] == words * 4 && data[7] <= words - 8);
    const UINT *code = NULL;
    for (UINT i = 0; i < data[7]; ++i) {
        assert(!(data[8 + i] % 4) && data[8 + i] / 4 < words - 3);
        const UINT *chunk = data + data[8 + i] / 4;
        assert(chunk[1] / 4 <= (size_t)(data + words - (chunk + 2)));
        if (chunk[0] == 0x52444853) { /* SHDR */
            code = chunk + 2;
            assert(chunk[1] >= 8 && code[1] == chunk[1] / 4);
            break;
        }
    }
    assert(code);
    D3D10DDIARG_SIGNATURE_ENTRY ordinary = {.Register = 0, .Mask = 15};
    D3D10DDIARG_SIGNATURE_ENTRY position = {
        .SystemValue = D3D10_SB_NAME_POSITION, .Register = 0, .Mask = 15,
    };
    const D3D10DDIARG_STAGE_IO_SIGNATURES io = {
        .pInputSignature = stage == OSVGPU_SHADER_GEOMETRY ? &position : &ordinary,
        .NumInputSignatureEntries = stage != OSVGPU_SHADER_PIXEL,
        .pOutputSignature = stage == OSVGPU_SHADER_PIXEL ? &ordinary : &position,
        .NumOutputSignatureEntries = 1,
    };
    const SIZE_T bytes = osvgpu_calc_shader_size(device, code, &io);
    assert(bytes != (SIZE_T)-1);
    const D3D10DDI_HSHADER handle = {calloc(1, bytes)};
    assert(handle.pDrvPrivate);
    const D3D10DDI_HRTSHADER runtime = {0};
    if (stage == OSVGPU_SHADER_VERTEX)
        osvgpu_create_vs(device, code, handle, runtime, &io);
    else if (stage == OSVGPU_SHADER_PIXEL)
        osvgpu_create_ps(device, code, handle, runtime, &io);
    else if (supported && !OSVGPU_INTERNAL_STREAM_OUTPUT) {
        const D3D10DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entry = {0, 0, 15};
        const D3D10DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT so = {
            code, &entry, 1, 16};
        assert(osvgpu_calc_gs_so_10(device, &so, &io) == bytes);
        D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY entry11 = {0, 0, 0, 15};
        const UINT stride = 16;
        const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT so11 = {
            code, &entry11, 1, &stride, 1, 0};
        assert(osvgpu_calc_gs_so_11(device, &so11, &io) == bytes);
        osvgpu_create_gs_so_11(device, &so11, handle, runtime, &io);
        entry11.RegisterMask = 0; /* The shader owns its declaration. */
    } else
        osvgpu_create_gs(device, code, handle, runtime, &io);
    const osvgpu_umd_shader *shader = handle.pDrvPrivate;
    if (!supported) {
        assert(!shader->magic && !shader->program_resource.allocated);
        return handle;
    }
    assert(shader->magic == OSVGPU_SHADER_HANDLE_MAGIC && shader->native_status == S_OK);
    if (stage == OSVGPU_SHADER_GEOMETRY && !OSVGPU_INTERNAL_STREAM_OUTPUT)
        assert(shader->so_count == 1 && shader->so_stride[0] == 16 &&
            shader->so_entries[0].RegisterIndex == 0 && shader->so_entries[0].RegisterMask == 15);
    const struct osvgpu_compiled_program *program = &shader->program;
    const osvgpu_umd_resource *resource = &shader->program_resource;
    assert(resource->allocated && resource->resident);
    const struct geometry_fixture *f = shader->device->runtime_device.handle;
    assert(shader->driver_owned_program && !resource->pixels && !resource->desc.user_address);
    const BYTE *image = f->images[resource->allocation - GEOMETRY_PROGRAM];
    assert(!memcmp(image, program->sph, sizeof(program->sph)) &&
        !memcmp(image + sizeof(program->sph), program->code, program->code_bytes));
    assert(resource->desc.width == sizeof(program->sph) + program->code_bytes);
    for (UINT i = resource->desc.width; i < resource->desc.allocation_bytes; ++i) assert(!image[i]);
    if (stage == OSVGPU_SHADER_GEOMETRY) {
        geometry_dump("geometry.image", image, resource->desc.width);
        printf("GS allocation=%u bytes=%u gprs=%u\n",
            resource->allocation, program->code_bytes, program->gprs);
    }
    return handle;
}

static void test_geometry_draw(const char *vs, const char *gs, const char *ps,
    const char *unsupported)
{
    struct osvgpu_wddm_geometry_draw command = {0};
    D3DDDI_ALLOCATIONLIST allocations[5];
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = geometry_allocate, .pfnMakeResidentCb = geometry_resident,
        .pfnWaitForSynchronizationObjectFromCpuCb = geometry_wait,
        .pfnDestroyPagingQueueCb = geometry_destroy_paging, .pfnDestroyContextCb = geometry_destroy_context,
        .pfnEvictCb = geometry_evict, .pfnDeallocateCb = geometry_free, .pfnRenderCb = geometry_render,
    };
    struct geometry_fixture f = {.desc = {
        {.width = 32, .height = 32, .pitch = 128, .allocation_bytes = 4096, .format = 28},
        {.width = 48, .height = 1, .pitch = 48, .allocation_bytes = 4096, .flags = OSVGPU_UMD_RESOURCE_BUFFER},
    }};
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .context_created = TRUE, .context = (HANDLE)1,
        .callbacks = &callbacks, .runtime_device.handle = &f, .paging_queue_created = TRUE, .paging_queue = 2, .paging_sync_object = 1,
        .command_buffer = &command, .command_buffer_size = sizeof(command),
        .allocation_list = allocations, .allocation_list_size = ARRAYSIZE(allocations),
        .sample_mask = UINT_MAX, .topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
        .render_target_count = 1, .viewport_count = 1, .viewports = {{0, 0, 32, 32, 0, 1}},
    };
    f.device = &device;
    const D3D10DDI_HDEVICE h = {&device};
    if (unsupported) {
        const D3D10DDI_HSHADER rejected = geometry_create(h, unsupported, OSVGPU_SHADER_GEOMETRY, FALSE);
        assert(device.last_error == D3DDDIERR_DEVICEREMOVED && !device.shader_list &&
            !f.allocated && !f.resident && !f.deallocated && !f.rendered);
        free(rejected.pDrvPrivate);
        device.last_error = S_OK;
    }
    device.qualify_geometry_draw = TRUE;
    const D3D10DDI_HSHADER v = geometry_create(h, vs, OSVGPU_SHADER_VERTEX, TRUE);
    const D3D10DDI_HSHADER p = geometry_create(h, ps, OSVGPU_SHADER_PIXEL, TRUE);
    f.pending_residency = f.omit_fence = TRUE;
    D3D10DDI_HSHADER failed = geometry_create(h, gs, OSVGPU_SHADER_GEOMETRY, FALSE);
    assert(device.last_error == D3DDDIERR_DEVICEREMOVED && !f.waited &&
        f.pending_requests == 1 && f.evicted == 1 && f.deallocated == 1);
    free(failed.pDrvPrivate);
    assert(VirtualFree((void *)f.images[2], 0, MEM_RELEASE));
    f.images[2] = NULL;
    f.destroy_requested[2] = FALSE;
    f.allocated = 2;
    f.evicted = f.deallocated = f.pending_requests = 0;
    f.omit_fence = FALSE;
    const D3D10DDI_HSHADER g = geometry_create(h, gs, OSVGPU_SHADER_GEOMETRY, TRUE);
    assert(f.waited == 1 && !f.rendered);
    f.pending_residency = FALSE;
    osvgpu_umd_resource target = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = GEOMETRY_TARGET, .desc = f.desc[0]};
    osvgpu_umd_rtv view = {.resource = &target, .format = 28};
    device.render_targets[0] = &view;
    const FLOAT vertices[][4] = {{-0.5f, -0.5f, 0.5f, 1}, {0, 0.5f, 0.5f, 1}, {0.5f, -0.5f, 0.5f, 1}};
    osvgpu_umd_resource vertex = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = GEOMETRY_VERTEX, .desc = f.desc[1]};
    vertex.pixels = (void *)vertices;
    osvgpu_umd_layout layout = {.count = 1};
    layout.elements[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    device.input_layout = &layout;
    device.vertex_buffers[0] = &vertex;
    device.vertex_strides[0] = sizeof(vertices[0]);

    osvgpu_bind_vs(h, v);
    osvgpu_bind_ps(h, p);
    assert(osvgpu_build_draw(&device, 3, 0) == S_OK && f.rendered == 1);
    osvgpu_bind_gs(h, g);
    device.qualify_geometry_draw = FALSE;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED && f.rendered == 1);
    device.qualify_geometry_draw = TRUE;
    device.topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    device.topology = D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    assert(osvgpu_build_draw_internal(&device, 3, 0, TRUE, 0, 1, 0) == DXGI_ERROR_UNSUPPORTED);
    assert(osvgpu_build_draw_internal(&device, 3, 0, FALSE, 0, 2, 0) == DXGI_ERROR_UNSUPPORTED);
    assert(osvgpu_build_draw(&device, 6, 0) == DXGI_ERROR_UNSUPPORTED);
    assert(osvgpu_build_draw(&device, 3, 1) == DXGI_ERROR_UNSUPPORTED);
    device.vertex_strides[0] = 12;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    device.vertex_strides[0] = sizeof(vertices[0]);
    osvgpu_umd_shader *shader = g.pDrvPrivate;
    shader->program.cb_mask = 1;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    shader->program.cb_mask = 0;
    shader->program.sph[3] ^= 1u << 24;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    shader->program.sph[3] ^= 1u << 24;
    osvgpu_umd_shader *vertex_shader = v.pDrvPrivate;
    osvgpu_umd_shader *pixel_shader = p.pDrvPrivate;
    osvgpu_umd_shader *linked[] = {vertex_shader, shader, pixel_shader};
    for (UINT i = 0; i < ARRAYSIZE(linked); ++i) {
        linked[i]->driver_owned_program = FALSE;
        assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
        linked[i]->driver_owned_program = TRUE;
    }
    vertex_shader->signatures.pOutputSignature[0].Mask = 7;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    vertex_shader->signatures.pOutputSignature[0].Mask = 15;
    device.stream_outputs[0] = &vertex;
    assert(osvgpu_build_draw(&device, 3, 0) == DXGI_ERROR_UNSUPPORTED);
    device.stream_outputs[0] = NULL;
    assert(f.rendered == 1);

    f.reject_residency = TRUE;
    /* Inject a fresh residency request after the fixture drops its prior ref. */
    shader->program_resource.resident = FALSE;
    shader->program_resource.residency_reference = FALSE;
    assert(osvgpu_build_draw(&device, 3, 0) == E_OUTOFMEMORY && f.rendered == 1 &&
        !device.render_pending && !shader->program_resource.resident);
    f.reject_residency = FALSE;
    f.pending_residency = f.reject_wait = TRUE;
    assert(osvgpu_build_draw(&device, 3, 0) == E_FAIL && f.rendered == 1 &&
        f.waited == 2 && !shader->program_resource.resident);
    f.pending_residency = f.reject_wait = FALSE;
    osvgpu_draw(h, 3, 0);
    assert(f.waited == 3 && f.pending_requests == 2 && shader->program_resource.resident);
    assert(device.last_error == S_OK && f.rendered == 2 && !device.render_pending);
    f.reject_render = TRUE;
    assert(osvgpu_build_draw(&device, 3, 0) == E_FAIL && f.rendered == 3 && !device.render_pending &&
        !device.pending_command_bytes && !device.pending_allocations);
    f.reject_render = FALSE;
    osvgpu_bind_gs(h, (D3D10DDI_HSHADER){0});
    assert(osvgpu_build_draw(&device, 3, 0) == S_OK && f.rendered == 4 && !f.evicted);
    osvgpu_bind_gs(h, g);
    osvgpu_destroy_shader(h, g);
    assert(!device.shaders[2] && f.evicted == 1 && f.deallocated == 1);
    assert(f.images[2] && f.in_flight[2] && f.destroy_requested[2]);
    free(g.pDrvPrivate);
    assert(osvgpu_build_draw(&device, 3, 0) == S_OK && f.rendered == 5);
    osvgpu_destroy_device(h);
    assert(!device.magic && !device.shader_list);
    free(p.pDrvPrivate);
    free(v.pDrvPrivate);
    assert(f.allocated == 3 && f.resident == 2 && f.evicted == 3 && f.deallocated == 3 &&
        f.geometry_accepted == 1);
    geometry_complete(&f);
    assert(!f.images[0] && !f.images[1] && !f.images[2]);
    puts("Linked VS/GS/PS driver-copy allocation, paging wait, failed Render, unbind and retirement passed");
}
