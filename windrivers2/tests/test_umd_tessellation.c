/* SPDX-License-Identifier: MIT */
#define OSVGPU_TEST_PRIVATE_TESSELLATION
#include "../src/um/osvgpu_umd_stub.c"
#include <assert.h>
#include <stdio.h>

struct allocation {
    const BYTE *image;
    osvgpu_umd_resource_desc desc;
    BOOL allocated, resident;
};

struct replay {
    struct allocation allocations[12];
    UINT next, evicts, frees, resolved;
    UINT fail_residency;
    BOOL alias_mapping, corrupt_domain;
    const struct osvgpu_compiled_program *vertex, *pixel;
    const BYTE *expected[2];
    size_t expected_bytes[2];
};

static uint64_t address(UINT index)
{
    return UINT64_C(0x102030000) + index * UINT64_C(0x10000);
}

static HRESULT APIENTRY allocate(HANDLE runtime, D3DDDICB_ALLOCATE *args)
{
    struct replay *f = runtime;
    assert(!args->hResource && args->NumAllocations == 1 && f->next < ARRAYSIZE(f->allocations));
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    assert(info->PrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc));
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(desc->flags == OSVGPU_UMD_RESOURCE_BUFFER && desc->allocation_bytes == 4096);
    assert(desc->user_address == (UINT64)(ULONG_PTR)info->pSystemMem && info->pSystemMem);
    assert(desc->width == desc->pitch && desc->height == 1);
    const BYTE *image = info->pSystemMem;
    for (UINT i = desc->width; i < desc->allocation_bytes; ++i) assert(!image[i]);
    f->allocations[f->next] = (struct allocation){image, *desc, TRUE, FALSE};
    info->hAllocation = 100 + f->next++;
    return S_OK;
}

static HRESULT APIENTRY resident(HANDLE runtime, D3DDDI_MAKERESIDENT *args)
{
    struct replay *f = runtime;
    assert(args->NumAllocations == 1 && args->hPagingQueue == 2);
    const UINT i = args->AllocationList[0] - 100;
    struct allocation *a = &f->allocations[i];
    assert(a->allocated && !a->resident);
    if (i == f->fail_residency) return E_OUTOFMEMORY;
    a->resident = TRUE;
    return S_OK;
}

static HRESULT APIENTRY evict(HANDLE runtime, D3DDDICB_EVICT *args)
{
    (void)runtime;
    (void)args;
    assert(!"the UMD must not evict: submitted work may still use the allocation");
    return E_FAIL;
}

static HRESULT APIENTRY deallocate(HANDLE runtime, const D3DDDICB_DEALLOCATE *args)
{
    struct replay *f = runtime;
    assert(!args->hResource && args->NumAllocations == 1);
    struct allocation *a = &f->allocations[args->HandleList[0] - 100];
    MEMORY_BASIC_INFORMATION region;
    assert(a->allocated && a->image);
    if (a->resident) { a->resident = FALSE; ++f->evicts; } /* ended by destruction */
    assert(VirtualQuery(a->image, &region, sizeof(region)) && region.State == MEM_COMMIT);
    a->allocated = FALSE;
    ++f->frees;
    return S_OK;
}

static HRESULT resolve(void *runtime, D3DKMT_HANDLE handle, uint64_t *va)
{
    struct replay *f = runtime;
    const UINT i = handle - 100;
    assert(i < f->next && f->allocations[i].allocated && f->allocations[i].resident);
    const struct allocation *a = &f->allocations[i];
    if (i == 2 || i == 3) {
        const struct osvgpu_compiled_program *p = i == 2 ? f->vertex : f->pixel;
        assert(a->desc.width == sizeof(p->sph) + p->code_bytes);
        assert(!memcmp(a->image, p->sph, sizeof(p->sph)));
        assert(!memcmp(a->image + sizeof(p->sph), p->code, p->code_bytes));
    } else if (i >= 4) {
        UINT stage = (i - 4) % 2;
        assert(a->desc.width == f->expected_bytes[stage]);
        assert(!memcmp(a->image, f->expected[stage], a->desc.width));
        if (stage == 1 && f->corrupt_domain)
            ((BYTE *)a->image)[a->desc.width - 1] ^= 1;
    }
    ++f->resolved;
    *va = address(f->alias_mapping && i >= 4 ? 2 : i);
    return S_OK;
}

static size_t read_file(const char *path, void *data, size_t capacity)
{
    FILE *file = fopen(path, "rb");
    assert(file);
    const size_t bytes = fread(data, 1, capacity, file);
    assert(bytes && fgetc(file) == EOF && !ferror(file) && !fclose(file));
    return bytes;
}

static D3D10DDI_HSHADER create_shader(D3D10DDI_HDEVICE device, const char *path, UINT stage)
{
    UINT dxbc[1024];
    const size_t bytes = read_file(path, dxbc, sizeof(dxbc));
    assert(bytes >= 32 && dxbc[0] == 0x43425844 && dxbc[6] == bytes);
    assert(dxbc[7] <= (bytes - 32) / 4);
    const UINT *code = NULL;
    D3D10DDIARG_SIGNATURE_ENTRY in = {0}, out = {0};
    D3D10DDIARG_STAGE_IO_SIGNATURES io = {.pInputSignature = &in, .pOutputSignature = &out};
    for (UINT i = 0; i < dxbc[7]; ++i) {
        UINT offset = dxbc[8 + i];
        assert(!(offset % 4) && offset <= bytes - 8);
        const UINT *chunk = dxbc + offset / 4;
        assert(chunk[1] <= bytes - offset - 8);
        if (chunk[0] == 0x52444853 || chunk[0] == 0x58454853) {
            assert(chunk[1] >= 8 && chunk[3] == chunk[1] / 4);
            code = chunk + 2;
        } else if (chunk[0] == 0x4e475349 || chunk[0] == 0x4e47534f) {
            const BOOL input = chunk[0] == 0x4e475349;
            assert(chunk[1] >= 8 && chunk[2] <= 1);
            *(input ? &io.NumInputSignatureEntries : &io.NumOutputSignatureEntries) = chunk[2];
            if (!chunk[2]) continue;
            assert(chunk[1] >= 32 && chunk[4] < chunk[1] && !chunk[5]);
            const char *name = (const char *)(chunk + 2) + chunk[4];
            const char *expected = stage == OSVGPU_SHADER_VERTEX ? "POSITION" : "SV_Target";
            assert(chunk[1] - chunk[4] > strlen(expected) && !strcmp(name, expected));
            *(input ? &in : &out) = (D3D10DDIARG_SIGNATURE_ENTRY){chunk[6], chunk[8], chunk[9] & 15};
        }
    }
    assert(code && io.NumOutputSignatureEntries == 1);
    assert(io.NumInputSignatureEntries == (stage == OSVGPU_SHADER_VERTEX));
    const SIZE_T size = osvgpu_calc_shader_size(device, code, &io);
    assert(size != (SIZE_T)-1);
    const D3D10DDI_HSHADER handle = {calloc(1, size)};
    assert(handle.pDrvPrivate);
    osvgpu_create_shader(device, code, handle, (D3D10DDI_HRTSHADER){0}, &io, stage);
    const osvgpu_umd_shader *shader = handle.pDrvPrivate;
    assert(shader->magic == OSVGPU_SHADER_HANDLE_MAGIC && shader->native_status == S_OK);
    return handle;
}

static D3D10DDI_HSHADER create_tessellation_shader(D3D10DDI_HDEVICE device,
    const UINT *dxbc, size_t bytes, BOOL hull)
{
    assert(bytes >= 32 && dxbc[0] == 0x43425844 && dxbc[6] == bytes);
    assert(dxbc[7] <= (bytes - 32) / 4);
    const UINT *code = NULL;
    for (UINT i = 0; i < dxbc[7]; ++i) {
        const UINT offset = dxbc[8 + i];
        assert(!(offset % 4) && offset <= bytes - 8);
        const UINT *chunk = dxbc + offset / 4;
        assert(chunk[1] <= bytes - offset - 8);
        if (chunk[0] == 0x58454853) {
            assert(!code && chunk[1] >= 8 && chunk[3] * 4 == chunk[1]);
            code = chunk + 2;
        }
    }
    assert(code);
    const SIZE_T size = osvgpu_11_calc_tessellation_shader_size(device, code, NULL);
    assert(size != OSVGPU_REFUSED_SIZE);
    const D3D10DDI_HSHADER handle = {calloc(1, size)};
    const D3D10DDI_HRTSHADER runtime = {0};
    assert(handle.pDrvPrivate);
    if (hull) {
        osvgpu_11_create_hull_shader(device, code, handle, runtime, NULL);
        osvgpu_bind_hs(device, handle);
    } else {
        osvgpu_11_create_domain_shader(device, code, handle, runtime, NULL);
        osvgpu_bind_ds(device, handle);
    }
    const osvgpu_umd_shader *shader = handle.pDrvPrivate;
    assert(shader->magic == OSVGPU_SHADER_HANDLE_MAGIC && shader->native_status == E_PENDING);
    return handle;
}

static void check_packet(const struct replay *f, const uint32_t *push, size_t words,
    UINT points, UINT parameters)
{
    uint32_t state[0x2500 / 4] = {0};
    UINT unbind[2] = {0};
    BOOL drew = FALSE;
    for (size_t pos = 0; pos < words;) {
        UINT h = push[pos++], method = (h & 0xfff) * 4, count = (h >> 16) & 0x1fff;
        if (h >> 29 == 4) {
            if (method == 0x2430 || method == 0x2450)
                assert(count == 16 * unbind[(method - 0x2430) / 32]++);
            continue;
        }
        assert(h >> 29 == 1 && count && pos + count <= words);
        assert(method / 4 + count <= ARRAYSIZE(state));
        memcpy(&state[method / 4], &push[pos], count * sizeof(*push));
        if (method == 0x0270) {
            assert(!drew && pos + count == words && count == 2 && !push[pos] && push[pos + 1] == points);
            assert(state[0x0320 / 4] == parameters && state[0x0dcc / 4] == points);
            assert(state[0x1418 / 4] == ((parameters & 3) == 0));
            assert(state[0x0260 / 4] == 0x20e && state[0x0264 / 4] == 1);
            assert(state[0x2100 / 4] == 0x40);
            assert(unbind[0] == OSVGPU_DRAW_CBUF_SLOTS && unbind[1] == OSVGPU_DRAW_CBUF_SLOTS);
            const UINT slots[] = {1, 5, 2, 3};
            for (UINT stage = 0; stage < ARRAYSIZE(slots); ++stage) {
                const UINT slot = slots[stage];
                const UINT base = (0x2000 + 64 * slot) / 4;
                assert(state[base] == (slot << 4) + 1);
                assert(state[base + 3] == 24 && state[base + 4] == slot - 1);
                assert(state[base + 7] == (f->allocations[stage + 2].desc.width + 255) / 256);
                assert(state[base + 5] == address(stage + 2) >> 32);
                assert(state[base + 6] == (uint32_t)address(stage + 2));
            }
            drew = TRUE;
        }
        pos += count;
    }
    assert(drew);
}

int main(int argc, char **argv)
{
    assert(argc == 1 || argc == 3);
    const UINT points = argc == 3 ? strtoul(argv[1], NULL, 0) : 3;
    const UINT parameters = argc == 3 ? strtoul(argv[2], NULL, 0) : 0x201;
    assert(points >= 1 && points <= 32);
    UINT hs[1024], ds[1024];
    BYTE images[2][4096];
    const size_t hs_bytes = read_file("hull.dxbc", hs, sizeof(hs));
    const size_t ds_bytes = read_file("domain.dxbc", ds, sizeof(ds));
    struct replay f = {.next = 2, .fail_residency = UINT_MAX};
    const char *sph[] = {"hull.sph", "domain.sph"}, *code[] = {"hull.code", "domain.code"};
    for (UINT i = 0; i < 2; ++i) {
        assert(read_file(sph[i], images[i], 128) == 128);
        f.expected_bytes[i] = 128 + read_file(code[i], images[i] + 128, 4096 - 128);
        f.expected[i] = images[i];
    }
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = allocate, .pfnMakeResidentCb = resident,
        .pfnEvictCb = evict, .pfnDeallocateCb = deallocate,
    };
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .context_created = TRUE,
        .callbacks = &callbacks, .runtime_device.handle = &f, .paging_queue_created = TRUE,
        .paging_queue = 2, .sample_mask = UINT_MAX, .render_target_count = 1,
        .topology = OSVGPU_TESS_PATCH_LIST_1 + points - 1,
        .viewport_count = 1, .viewports = {{0, 0, 32, 32, 0, 1}},
    };
    const D3D10DDI_HDEVICE h = {&device};
    osvgpu_umd_resource target = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = 100, .desc = {.width = 32, .height = 32, .pitch = 128,
            .allocation_bytes = 4096, .format = 28}};
    osvgpu_umd_resource vertex = {.device = &device, .allocated = TRUE, .resident = TRUE,
        .allocation = 101, .desc = {.width = points * 16, .height = 1, .pitch = points * 16,
            .allocation_bytes = 4096, .flags = OSVGPU_UMD_RESOURCE_BUFFER}};
    f.allocations[0] = (struct allocation){NULL, target.desc, TRUE, TRUE};
    f.allocations[1] = (struct allocation){NULL, vertex.desc, TRUE, TRUE};
    osvgpu_umd_rtv view = {.resource = &target, .format = 28};
    osvgpu_umd_layout layout = {.count = 1};
    layout.elements[0].Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
    osvgpu_umd_raster raster = {.desc = {
        .FillMode = D3D10_DDI_FILL_SOLID, .CullMode = D3D10_DDI_CULL_NONE,
        .DepthClipEnable = TRUE,
    }};
    device.raster_state = &raster;
    device.render_targets[0] = &view;
    device.input_layout = &layout;
    device.vertex_buffers[0] = &vertex;
    device.vertex_strides[0] = 16;

    const D3D10DDI_HSHADER vs = create_shader(h, "vertex.dxbc", OSVGPU_SHADER_VERTEX);
    const D3D10DDI_HSHADER ps = create_shader(h, "pixel.dxbc", OSVGPU_SHADER_PIXEL);
    const D3D10DDI_HSHADER hull = create_tessellation_shader(h, hs, hs_bytes, TRUE);
    const D3D10DDI_HSHADER domain = create_tessellation_shader(h, ds, ds_bytes, FALSE);
    osvgpu_bind_vs(h, vs);
    osvgpu_bind_ps(h, ps);
    osvgpu_umd_shader *v = vs.pDrvPrivate, *p = ps.pDrvPrivate;
    f.vertex = &v->program;
    f.pixel = &p->program;
    assert(osvgpu_tessellation_linkage(v, p));
    printf("VS POSITION0 OMAP at native 0x80 = 0x%x, PS input signatures = %u\n",
        (v->program.sph[13] >> 16) & 15, p->signatures.NumInputSignatureEntries);

    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS];
    size_t written;
#define REPLAY() osvgpu_replay_tessellation(&device, hs, hs_bytes, ds, ds_bytes, \
    resolve, &f, push, ARRAYSIZE(push), &written)
    v->program.sph[13] ^= 1u << 16;
    assert(REPLAY() == DXGI_ERROR_UNSUPPORTED && !written && f.next == 4);
    v->program.sph[13] ^= 1u << 16;
    p->program.srv_mask[0] = 1;
    assert(REPLAY() == DXGI_ERROR_UNSUPPORTED && !written && f.next == 4);
    p->program.srv_mask[0] = 0;
    p->signatures.NumInputSignatureEntries = 1;
    assert(REPLAY() == DXGI_ERROR_UNSUPPORTED && !written && f.next == 4);
    p->signatures.NumInputSignatureEntries = 0;

    const HRESULT status = REPLAY();
    printf("Replay status 0x%08lx, mappings %u, evictions %u, frees %u\n",
        (unsigned long)status, f.resolved, f.evicts, f.frees);
    assert(status == S_OK && f.resolved == 6 && f.evicts == 2 && f.frees == 2);
    check_packet(&f, push, written, points, parameters);
    FILE *packet = fopen("tessellation.push", "wb");
    assert(packet && fwrite(push, sizeof(*push), written, packet) == written && !fclose(packet));
    printf("Encoded %zu dwords with four resident shader images, %u points, state %#x\n",
        written, points, parameters);
    assert(!device.render_pending && f.allocations[2].resident && f.allocations[3].resident);
    f.alias_mapping = TRUE;
    assert(REPLAY() == E_INVALIDARG && !written && f.resolved == 12 && f.frees == 4);
    f.fail_residency = 9;
    assert(REPLAY() == E_OUTOFMEMORY && !written && f.resolved == 12 && f.frees == 6 && f.evicts == 5);
    f.alias_mapping = FALSE;
    f.corrupt_domain = TRUE;
    memset(push, 0xa5, sizeof(push));
    assert(REPLAY() == E_INVALIDARG && !written && f.resolved == 18 &&
        f.frees == 8 && f.evicts == 7);
    for (size_t i = 0; i < ARRAYSIZE(push); ++i) assert(push[i] == 0xa5a5a5a5u);
#undef REPLAY
    osvgpu_destroy_shader(h, domain);
    osvgpu_destroy_shader(h, hull);
    free(domain.pDrvPrivate);
    free(hull.pDrvPrivate);
    osvgpu_destroy_shader(h, ps);
    osvgpu_destroy_shader(h, vs);
    osvgpu_destroy_shader_compiler(&device);
    free(ps.pDrvPrivate);
    free(vs.pDrvPrivate);
    assert(!device.shader_list && f.evicts == 9 && f.frees == 10);
    for (UINT i = 2; i < f.next; ++i) {
        MEMORY_BASIC_INFORMATION region;
        assert(!f.allocations[i].allocated && !f.allocations[i].resident);
        assert(VirtualQuery(f.allocations[i].image, &region, sizeof(region)) && region.State == MEM_FREE);
    }
    puts("Rejected invalid linkage, aliasing, DS residency failure and modified shader code; retired all shader backing");
    return 0;
}
