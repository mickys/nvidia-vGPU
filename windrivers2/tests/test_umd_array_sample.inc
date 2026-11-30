/* SPDX-License-Identifier: MIT */
/* Uses the loaded DDI and compiler. RenderCb invokes the same packet preparation
 * as the miniport with fixture VAs. The separate CPU pixel reference never
 * inspects a framebuffer. */
#include "array_sample_pattern.h"

static unsigned array_renders;
static const osvgpu_umd_shader *paired_vs, *paired_ps;
static struct osvgpu_buffer_view expected_sample_view;
static uint32_t expected_array_tic[8];
static D3DKMT_HANDLE expected_sample_allocation;
static unsigned paired_draw;
/* A draw whose pixel shader only asks the array view for its size (card #171):
 * the packet then carries the view and no sampler. */
static BOOLEAN array_query_draw;
static const char array_query_hlsl[] =
    "Texture2DArray<float4> tex : register(t3);\n"
    "float4 ps(float4 p : SV_Position) : SV_Target {\n"
    "  uint width, height, layers, mips;\n"
    "  tex.GetDimensions(uint(p.x) & 1, width, height, layers, mips);\n"
    "  return float4(width, height, layers, mips) / 255.0;\n"
    "}\n";

static HRESULT APIENTRY render_array_sample(HANDLE handle, D3DDDICB_RENDER *args)
{
    struct osvgpu_draw_allocation allocations[4];
    struct osvgpu_texture_pools pools;
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS], reason;
    size_t words;
    assert(handle == (HANDLE)2 && args->hContext == (HANDLE)3);
    assert(args->CommandLength == sizeof(array_command) && args->NumAllocations == 4);
    for (unsigned i = 0; i < ARRAYSIZE(allocations); ++i) {
        const UINT id = array_refs[i].hAllocation;
        struct staging_mip_allocation *allocation = staging_mip_allocation(id);
        const osvgpu_umd_resource_desc *d = &allocation->desc;
        assert(allocation->resident && array_refs[i].WriteOperation == (i == array_command.draw.target));
        allocations[i] = (struct osvgpu_draw_allocation){id * UINT64_C(0x10000),
            d->allocation_bytes, d->flags, d->width, d->height, d->pitch, d->format};
    }
    const struct osvgpu_draw_textures *t = &array_command.textures;
    if (array_query_draw) {
        assert(t->srv_mask[1][0] == (1u << 3) && !t->sampler_mask[1]);
        assert(!memcmp(&t->views[1][3], &expected_sample_view, sizeof(expected_sample_view)));
        assert(!osvgpu_textured_draw_prepare(&array_command, sizeof(array_command),
            allocations, ARRAYSIZE(allocations), 0x1000000, &pools, push, ARRAYSIZE(push),
            &words, &reason));
        assert(words && !reason);
        const uint32_t *header = pools.textures[128 + 3];
        assert(header[1] == expected_array_tic[1] + allocations[t->allocations[1][3]].gpu_va);
        for (UINT i = 0; i < ARRAYSIZE(expected_array_tic); ++i)
            if (i != 1) assert(header[i] == expected_array_tic[i]);
        /* Array views stay a pixel stage matter. */
        struct osvgpu_wddm_textured_draw moved = array_command;
        moved.textures.srv_mask[0][0] = moved.textures.srv_mask[1][0];
        moved.textures.srv_mask[1][0] = 0;
        moved.textures.views[0][3] = moved.textures.views[1][3];
        moved.textures.views[1][3] = (struct osvgpu_buffer_view){0};
        moved.textures.allocations[0][3] = moved.textures.allocations[1][3];
        moved.textures.allocations[1][3] = 0;
        assert(osvgpu_textured_draw_validate(&moved, sizeof(moved),
            allocations, ARRAYSIZE(allocations), &reason) && reason == 11);
        ++array_renders;
        return S_OK;
    }
    assert(t->srv_mask[1][0] == (1u << 3) && t->sampler_mask[1] == (1u << 5));
    assert(!memcmp(&t->views[1][3], &expected_sample_view, sizeof(expected_sample_view)));
    assert(!osvgpu_textured_draw_prepare(&array_command, sizeof(array_command),
        allocations, ARRAYSIZE(allocations), 0x1000000, &pools, push, ARRAYSIZE(push), &words, &reason));
    assert(words && !reason);
    uint32_t *tic = pools.textures[128 + 3];
    if (paired_ps) {
        const uint32_t binds[] = {
            0x20030557, 0, 0x1002000, 31, 0x2003055d, 0, 0x1000000, 255,
            0x2001048d, 0, 0x200104cc, 0, 0x200104cd, 0,
        };
        unsigned matching_binds = 0;
        for (size_t word = 0; word + ARRAYSIZE(binds) <= words; ++word)
            matching_binds += !memcmp(push + word, binds, sizeof(binds));
        assert(matching_binds == 1);
        const UINT slot = t->allocations[1][3];
        assert(slot < ARRAYSIZE(allocations));
        assert(array_refs[slot].hAllocation == expected_sample_allocation);
        assert(!memcmp(t->views[0], (struct osvgpu_buffer_view[128]){0}, sizeof(t->views[0])));
        assert(!memcmp(pools.textures[128 + 2], (uint32_t[8]){0}, sizeof(pools.textures[0])));
        assert(!memcmp(pools.textures[128 + 4], (uint32_t[8]){0}, sizeof(pools.textures[0])));
        printf("SequencePacket %u allocation=%u view=%08x:%08x:%08x pushwords=%zu\n",
            paired_draw, expected_sample_allocation, t->views[1][3].format,
            t->views[1][3].first, t->views[1][3].count, words);
    }
    if (expected_sample_view.format == OSVGPU_TEXTURE_ARRAY_VIEW) {
        assert(tic[1] == expected_array_tic[1] + allocations[t->allocations[1][3]].gpu_va);
        for (UINT i = 0; i < ARRAYSIZE(expected_array_tic); ++i)
            if (i != 1) assert(tic[i] == expected_array_tic[i]);

        struct osvgpu_wddm_textured_draw malformed = array_command;
        malformed.textures.views[1][3].count = UINT_MAX;
        assert(osvgpu_textured_draw_validate(&malformed, sizeof(malformed),
            allocations, ARRAYSIZE(allocations), &reason) && reason == 11);
        --allocations[t->allocations[1][3]].bytes;
        assert(osvgpu_textured_draw_validate(&array_command, sizeof(array_command),
            allocations, ARRAYSIZE(allocations), &reason) && reason == 11);
    } else {
        assert((tic[2] >> 21) == 2);
        if (paired_ps) {
            uint32_t flat_tic[8] = {0x58d24908, 0, 2u << 21, 8,
                18 | (7u << 23) | (7u << 29), 8 | (1u << 31), 0, 0};
            flat_tic[1] = allocations[t->allocations[1][3]].gpu_va;
            assert(!memcmp(tic, flat_tic, sizeof(flat_tic)));
        }
    }
    if (paired_ps) {
        const osvgpu_umd_shader *shaders[] = {paired_vs, paired_ps};
        const UINT indices[] = {array_command.draw.vs, array_command.draw.ps};
        for (unsigned i = 0; i < ARRAYSIZE(shaders); ++i) {
            const osvgpu_umd_shader *shader = shaders[i];
            struct staging_mip_allocation *allocation =
                staging_mip_allocation(array_refs[indices[i]].hAllocation);
            assert(array_refs[indices[i]].hAllocation == shader->program_resource.allocation);
            assert(shader->program.sm == 89 && shader->program.code_bytes);
            assert(!memcmp(allocation->data, shader->program.sph, sizeof(shader->program.sph)));
            assert(!memcmp((const BYTE *)allocation->data + 128, shader->program.code,
                shader->program.code_bytes));
        }
        printf("PairedTIC %08x %08x %08x %08x %08x %08x %08x %08x\n",
            tic[0], tic[1], tic[2], tic[3], tic[4], tic[5], tic[6], tic[7]);
        const uint32_t *tsc = pools.samplers[16 + 5];
        const uint32_t expected_tsc[8] = {0x00002092, 0x00000091, 0x00fff000};
        assert(!memcmp(tsc, expected_tsc, sizeof(expected_tsc)));
        assert(array_command.draw.width == ARRAY_SAMPLE_WIDTH &&
            array_command.draw.height == ARRAY_SAMPLE_HEIGHT && array_command.draw.count == 3);
        printf("PairedTSC %08x %08x %08x %08x %08x %08x %08x %08x\n",
            tsc[0], tsc[1], tsc[2], tsc[3], tsc[4], tsc[5], tsc[6], tsc[7]);
    }
    ++array_renders;
    return S_OK;
}

static SIZE_T create_array_test_view(D3D10DDI_HDEVICE device, const D3D10DDI_DEVICEFUNCS *funcs,
    const D3D10_1DDI_DEVICEFUNCS *funcs_10_1, D3D10DDI_HRESOURCE resource,
    D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW range, D3D10DDI_HSHADERRESOURCEVIEW view)
{
    const D3D10DDI_HRTSHADERRESOURCEVIEW runtime = {0};
    if (funcs_10_1) {
        const D3D10_1DDIARG_CREATESHADERRESOURCEVIEW a = {
            .hDrvResource = resource, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
            .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = range};
        SIZE_T size = funcs_10_1->pfnCalcPrivateShaderResourceViewSize(device, &a);
        funcs_10_1->pfnCreateShaderResourceView(device, &a, view, runtime);
        return size;
    }
    const D3D10DDIARG_CREATESHADERRESOURCEVIEW a = {
        .hDrvResource = resource, .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D = range};
    SIZE_T size = funcs->pfnCalcPrivateShaderResourceViewSize(device, &a);
    funcs->pfnCreateShaderResourceView(device, &a, view, runtime);
    return size;
}

static uint32_t array_reference_pixel(const osvgpu_umd_resource *resource,
    D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW view, float z, UINT relative_mip)
{
    float rounded = nearbyintf(z); /* D3D nearest-even under default rounding. */
    UINT layer = rounded <= 0 ? 0 :
        rounded >= view.ArraySize ? view.ArraySize - 1 : (UINT)rounded;
    UINT mip = relative_mip < view.MipLevels ? relative_mip : view.MipLevels - 1;
    struct osvgpu_mip_layout layout;
    struct osvgpu_array_span span;
    UINT offset, pixel;
    assert(!osvgpu_array_layout_from_resource(&resource->desc, &layout));
    assert(!osvgpu_array_span_make(&layout, osvgpu_umd_layer_count(resource->desc.flags),
        resource->desc.allocation_bytes,
        (view.FirstArraySlice + layer) * layout.count + view.MostDetailedMip + mip, &span));
    assert(!osvgpu_array_texel_offset(&layout, &span,
        layout.levels[span.mip].width / 2, layout.levels[span.mip].height / 2, &offset));
    memcpy(&pixel, (const BYTE *)resource->pixels + offset, sizeof(pixel));
    return pixel;
}

static void test_paired_array_pixels(D3D10DDI_HDEVICE device, const D3D10DDI_DEVICEFUNCS *funcs,
    const D3D10_1DDI_DEVICEFUNCS *funcs_10_1, const struct staging_busy_runtime *core,
    D3D10DDI_HRESOURCE layers, D3D10DDI_HRESOURCE flat, unsigned errors)
{
    const char *dump = getenv("OSVGPU_ARRAY_SAMPLE_DUMP");
    char vs_path[64], ps_path[64], flat_path[64];
    if (dump) {
        assert((size_t)snprintf(vs_path, sizeof(vs_path), "ddi-%s-vs.dxbc", dump) < sizeof(vs_path));
        assert((size_t)snprintf(ps_path, sizeof(ps_path), "ddi-%s-ps.dxbc", dump) < sizeof(ps_path));
        assert((size_t)snprintf(flat_path, sizeof(flat_path), "ddi-%s-flat-ps.dxbc", dump) < sizeof(flat_path));
    }
    D3D10DDIARG_SIGNATURE_ENTRY position = {D3D10_SB_NAME_POSITION, 0, 15};
    D3D10DDI_HSHADER vs = create_compiled_test_shader_with_input(funcs, device, TRUE,
        array_sample_hlsl, "vs", NULL, dump ? vs_path : NULL);
    D3D10DDI_HSHADER ps = create_compiled_test_shader_with_input(funcs, device, FALSE,
        array_sample_hlsl, "ps", &position, dump ? ps_path : NULL);
    paired_vs = vs.pDrvPrivate;
    paired_ps = ps.pDrvPrivate;
    printf("PairedCompile VS=0x%08lx PS=0x%08lx\n",
        (unsigned long)paired_vs->native_status, (unsigned long)paired_ps->native_status);
    assert(core->errors == errors && paired_vs->native_status == S_OK && paired_ps->native_status == S_OK);
    assert(paired_ps->array_mask[0] == (1u << 3));
    if (dump) {
        char path[64];
        assert((size_t)snprintf(path, sizeof(path), "ddi-%s-ps.sm89", dump) < sizeof(path));
        FILE *file = fopen(path, "wb");
        assert(file && fwrite(paired_ps->program.code, 1, paired_ps->program.code_bytes, file) ==
            paired_ps->program.code_bytes && !fclose(file));
    }
    funcs->pfnVsSetShader(device, vs);
    funcs->pfnPsSetShader(device, ps);

    const D3D10DDI_HSHADER flat_ps = create_compiled_test_shader_with_input(funcs, device,
        FALSE, flat_sample_hlsl, "ps", &position, dump ? flat_path : NULL);
    assert(((osvgpu_umd_shader *)flat_ps.pDrvPrivate)->native_status == S_OK);
    osvgpu_umd_srv storage[3] = {0};
    const D3D10DDI_HSHADERRESOURCEVIEW views[] = {{&storage[0]}, {&storage[1]}, {&storage[2]}};
    const D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW ranges[] = {
        {.MostDetailedMip=ARRAY_SAMPLE_FIRST_MIP, .FirstArraySlice=ARRAY_SAMPLE_FIRST_LAYER,
            .MipLevels=ARRAY_SAMPLE_MIP_COUNT, .ArraySize=ARRAY_SAMPLE_LAYER_COUNT},
        {.MostDetailedMip=ARRAY_SAMPLE_B_MIP, .FirstArraySlice=ARRAY_SAMPLE_B_LAYER,
            .MipLevels=1, .ArraySize=1},
        {.MipLevels=1, .ArraySize=1},
    };
    for (UINT i = 0; i < ARRAYSIZE(views); ++i)
        assert(create_array_test_view(device, funcs, funcs_10_1, i == 2 ? flat : layers,
            ranges[i], views[i]) == sizeof(storage[0]));
    const D3DKMT_HANDLE array_id = ((osvgpu_umd_resource *)layers.pDrvPrivate)->allocation;
    const D3DKMT_HANDLE flat_id = ((osvgpu_umd_resource *)flat.pDrvPrivate)->allocation;
    /* Independent C997/NIL fixtures for the windows on one 19x9 five-level array. */
    const uint32_t tics[][8] = {
        {0x58d24908, 4096, 3u << 21, 4u << 28,
            18 | (5u << 23) | (7u << 29), 8 | (1u << 16) | (1u << 31), 0, 0x21},
        {0x58d24908, 12288, 3u << 21, 4u << 28,
            18 | (5u << 23) | (7u << 29), 8 | (1u << 31), 0, 0x44},
    };
    const D3D10DDI_HSHADERRESOURCEVIEW null_view = {0};
    const osvgpu_umd_device *d = device.pDrvPrivate;
    const D3D10DDI_HSHADER query_ps = create_compiled_test_shader_with_input(funcs, device,
        FALSE, array_query_hlsl, "ps", &position, NULL);
    const osvgpu_umd_shader *query = query_ps.pDrvPrivate;
    assert(query->native_status == S_OK && query->array_mask[0] == (1u << 3) &&
        !query->program.sampler_mask);
    funcs->pfnPsSetShader(device, query_ps);
    funcs->pfnPsSetShaderResources(device, 3, 1, &views[0]);
    expected_sample_view = osvgpu_array_view(ranges[0].FirstArraySlice, ranges[0].ArraySize,
        ranges[0].MostDetailedMip, ranges[0].MipLevels);
    memcpy(expected_array_tic, tics[0], sizeof(expected_array_tic));
    array_query_draw = TRUE;
    const unsigned queried = array_renders;
    funcs->pfnDraw(device, 3, 0);
    assert(array_renders == queried + 1 && core->errors == errors && !d->render_pending);
    array_query_draw = FALSE;
    funcs->pfnPsSetShader(device, ps);
    funcs->pfnDestroyShader(device, query_ps);
    free(query_ps.pDrvPrivate);
    puts("Array size query without a sampler: validated draw PASS");
    for (paired_draw = 0; array_sample_sequence[paired_draw]; ++paired_draw) {
        const char step = array_sample_sequence[paired_draw];
        const unsigned before = array_renders;
        if (step == ' ') {
            funcs->pfnPsSetShaderResources(device, 3, 1, &null_view);
            assert(!d->shader_resources[1][3] && array_renders == before);
            funcs->pfnDestroyShaderResourceView(device, views[0]);
            assert(staging_mip_allocation(array_id)->resident && !storage[0].resource);
            puts("SequenceUnbind A destroyed; shared allocation still resident");
            continue;
        }
        const UINT i = step == 'A' ? 0 : step == 'B' ? 1 : 2;
        const D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW range = ranges[i];
        expected_sample_allocation = i == 2 ? flat_id : array_id;
        expected_sample_view = (struct osvgpu_buffer_view){0};
        if (i < 2) {
            expected_sample_view = osvgpu_array_view(range.FirstArraySlice, range.ArraySize,
                range.MostDetailedMip, range.MipLevels);
            memcpy(expected_array_tic, tics[i], sizeof(expected_array_tic));
            assert(d->shaders[0] == ps.pDrvPrivate);
        } else {
            funcs->pfnPsSetShaderResources(device, 3, 1, &null_view);
            funcs->pfnDestroyShaderResourceView(device, views[1]);
            assert(staging_mip_allocation(array_id)->resident);
            const unsigned frees = staging_mip_frees;
            funcs->pfnDestroyResource(device, layers);
            assert(staging_mip_frees == frees + 1 && !staging_mip_allocations[array_id - 1].data);
            puts("SequenceLifetime array evicted and freed after final array submission");
            funcs->pfnPsSetShader(device, flat_ps);
            paired_ps = flat_ps.pDrvPrivate;
        }
        funcs->pfnPsSetShaderResources(device, 3, 1, &views[i]);
        funcs->pfnDraw(device, 3, 0);
        assert(array_renders == before + 1 && core->errors == errors && !d->render_pending);
        for (unsigned y = 0; y < ARRAY_SAMPLE_HEIGHT; ++y) {
            for (unsigned x = 0; x < ARRAY_SAMPLE_WIDTH; ++x) {
                uint32_t model;
                if (i < 2) {
                    float layer = (x + 0.5f - 4.5f) / 4;
                    unsigned mip = y < 2 ? 0 : y < 6 ? 1 : 2;
                    model = array_reference_pixel(layers.pDrvPrivate, range, layer, mip);
                } else {
                    const osvgpu_umd_resource *r = flat.pDrvPrivate;
                    memcpy(&model, (const BYTE *)r->pixels + (r->desc.height / 2) * r->desc.pitch +
                        (r->desc.width / 2) * sizeof(model), sizeof(model));
                    assert(model == ARRAY_SAMPLE_FLAT_COLOR);
                }
                if (dump) printf("SequenceModel %u %u %u %08x\n", paired_draw, x, y, model);
            }
        }
    }
    const unsigned draws = array_renders;
    funcs->pfnFlush(device);
    assert(array_renders == draws && core->errors == errors);
    puts("SequenceFlush no pending draw");
    funcs->pfnPsSetShaderResources(device, 3, 1, &null_view);
    funcs->pfnDestroyShaderResourceView(device, views[2]);
    funcs->pfnDestroyShader(device, flat_ps);
    free(flat_ps.pDrvPrivate);
    funcs->pfnDestroyShader(device, ps);
    funcs->pfnDestroyShader(device, vs);
    free(ps.pDrvPrivate);
    free(vs.pDrvPrivate);
    paired_ps = paired_vs = NULL;
    puts("Paired array Sample shader upload, validated draw and CPU view model PASS");
}

static void test_array_sample(D3D10DDI_HDEVICE device, const D3D10DDI_DEVICEFUNCS *funcs,
    const D3D10_1DDI_DEVICEFUNCS *funcs_10_1, const struct staging_busy_runtime *core)
{
    static const D3D10DDI_MIPINFO mips[] = {
        {.TexelWidth=ARRAY_SAMPLE_WIDTH, .TexelHeight=ARRAY_SAMPLE_HEIGHT, .TexelDepth=1},
        {.TexelWidth=9, .TexelHeight=4, .TexelDepth=1},
        {.TexelWidth=4, .TexelHeight=2, .TexelDepth=1},
        {.TexelWidth=2, .TexelHeight=1, .TexelDepth=1},
        {.TexelWidth=1, .TexelHeight=1, .TexelDepth=1},
    };
    D3D10DDIARG_CREATERESOURCE args = {
        .pMipInfoList=mips, .ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D,
        .Usage=D3D10_DDI_USAGE_DEFAULT, .Format=DXGI_FORMAT_R8G8B8A8_UNORM,
        .MipLevels=1, .ArraySize=1, .SampleDesc={1,0},
    };
    osvgpu_umd_resource target, flat, array;
    const D3D10DDI_HRESOURCE rt = {&target}, tex = {&flat}, layers = {&array};
    args.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
    funcs->pfnCreateResource(device, &args, rt, (D3D10DDI_HRTRESOURCE){(HANDLE)30});
    args.BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE;
    uint32_t flat_pixels[ARRAY_SAMPLE_HEIGHT][ARRAY_SAMPLE_WIDTH];
    for (unsigned y = 0; y < ARRAY_SAMPLE_HEIGHT; ++y)
        for (unsigned x = 0; x < ARRAY_SAMPLE_WIDTH; ++x)
            flat_pixels[y][x] = ARRAY_SAMPLE_FLAT_COLOR;
    const D3D10_DDIARG_SUBRESOURCE_UP flat_initial = {flat_pixels, sizeof(flat_pixels[0]), 0};
    args.pInitialDataUP = &flat_initial;
    funcs->pfnCreateResource(device, &args, tex, (D3D10DDI_HRTRESOURCE){(HANDLE)31});
    args.MipLevels = ARRAYSIZE(mips);
    args.ArraySize = ARRAY_SAMPLE_LAYERS;
    uint32_t pixels[ARRAY_SAMPLE_LAYERS * ARRAYSIZE(mips)][ARRAY_SAMPLE_HEIGHT][ARRAY_SAMPLE_WIDTH];
    D3D10_DDIARG_SUBRESOURCE_UP initial[ARRAYSIZE(pixels)];
    for (unsigned sub = 0; sub < ARRAYSIZE(pixels); ++sub) {
        for (unsigned y = 0; y < ARRAY_SAMPLE_HEIGHT; ++y)
            for (unsigned x = 0; x < ARRAY_SAMPLE_WIDTH; ++x)
                pixels[sub][y][x] = array_sample_color(sub / ARRAYSIZE(mips), sub % ARRAYSIZE(mips));
        initial[sub] = (D3D10_DDIARG_SUBRESOURCE_UP){pixels[sub], sizeof(pixels[sub][0]), 0};
    }
    args.pInitialDataUP = initial;
    funcs->pfnCreateResource(device, &args, layers, (D3D10DDI_HRTRESOURCE){(HANDLE)32});
    assert(!core->errors && target.allocated && flat.allocated && array.allocated);

    osvgpu_umd_rtv rtv_storage;
    D3D10DDI_HRENDERTARGETVIEW rtv = {&rtv_storage};
    const D3D10DDIARG_CREATERENDERTARGETVIEW rt_args = {
        .hDrvResource=rt, .Format=args.Format, .ResourceDimension=args.ResourceDimension,
        .Tex2D.ArraySize=1,
    };
    funcs->pfnCreateRenderTargetView(device, &rt_args, rtv, (D3D10DDI_HRTRENDERTARGETVIEW){0});
    funcs->pfnSetRenderTargets(device, &rtv, 1, 0, (D3D10DDI_HDEPTHSTENCILVIEW){0});
    const D3D10_DDI_VIEWPORT viewport = {
        .Width=ARRAY_SAMPLE_WIDTH, .Height=ARRAY_SAMPLE_HEIGHT, .MaxDepth=1};
    funcs->pfnSetViewports(device, 1, 0, &viewport);
    funcs->pfnIaSetTopology(device, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    osvgpu_umd_sampler sampler_storage;
    const D3D10DDI_HSAMPLER sampler = {&sampler_storage};
    D3D10_DDI_SAMPLER_DESC sampler_args = {
        .Filter=D3D10_DDI_FILTER_MIN_MAG_MIP_POINT, .MaxLOD=FLT_MAX,
        .MaxAnisotropy=1, .ComparisonFunc=D3D10_DDI_COMPARISON_NEVER,
        .AddressU=D3D10_DDI_TEXTURE_ADDRESS_CLAMP, .AddressV=D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .AddressW=D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
    };
    funcs->pfnCreateSampler(device, &sampler_args, sampler, (D3D10DDI_HRTSAMPLER){0});
    funcs->pfnPsSetSamplers(device, 5, 1, &sampler);
    const D3D10DDI_HSHADER vs = create_compiled_test_shader(funcs, device, TRUE, osvgpu_rgba8_4x_shader, "vs");
    const D3D10DDI_HSHADER ps = create_compiled_test_shader(funcs, device, FALSE,
        "Texture2D t:register(t3); SamplerState s:register(s5);"
        "float4 main():SV_Target {return t.Sample(s,float2(0.5,0.5));}", "main");
    assert(!core->errors);
    funcs->pfnVsSetShader(device, vs);
    funcs->pfnPsSetShader(device, ps);
    osvgpu_umd_srv srv_storage = {0};
    const D3D10DDI_HSHADERRESOURCEVIEW srv = {&srv_storage};
    D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW range = {.MipLevels=1, .ArraySize=1};
    assert(create_array_test_view(device, funcs, funcs_10_1, tex, range, srv) == sizeof(srv_storage));
    funcs->pfnPsSetShaderResources(device, 3, 1, &srv);
    funcs->pfnDraw(device, 3, 0);
    assert(array_renders == 1 && !core->errors);
    funcs->pfnDestroyShaderResourceView(device, srv);
    memset(&srv_storage, 0, sizeof(srv_storage));
    funcs->pfnDestroyShader(device, ps);
    free(ps.pDrvPrivate);

    const D3D10DDI_HSHADER aps = create_compiled_test_shader(funcs, device, FALSE,
        "Texture2DArray t:register(t3); SamplerState s:register(s5);"
        "float4 main():SV_Target {return t.Sample(s,float3(0.5,0.5,0.5));}", "main");
    osvgpu_umd_device *d = device.pDrvPrivate;
    const BOOL capable = osvgpu_array_sample_capable(d) && d->compile_array;
    assert(core->errors == !capable);
    unsigned errors = core->errors;
    D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW bad = range;
    bad.FirstArraySlice = UINT_MAX;
    assert(create_array_test_view(device, funcs, funcs_10_1, layers, bad, srv) == (SIZE_T)-1);
    assert(core->errors == ++errors && core->core_error == E_INVALIDARG && !srv_storage.resource);
    if (capable) {
        const osvgpu_umd_shader *native = aps.pDrvPrivate;
        assert(native->array_mask[0] == (1u << 3) && native->native_status == S_OK);
        funcs->pfnPsSetShader(device, aps);
        const D3D10DDIARG_TEX2D_SHADERRESOURCEVIEW ranges[] = {
            {.MipLevels=1, .ArraySize=1},
            {.MostDetailedMip=1, .FirstArraySlice=1, .MipLevels=3, .ArraySize=2},
            {.MostDetailedMip=4, .FirstArraySlice=2, .MipLevels=1, .ArraySize=1},
        };
        assert(array_reference_pixel(&array, ranges[0], 0.5f, 0) == array_sample_color(0, 0));
        assert(array_reference_pixel(&array, ranges[1], -5.0f, 0) == array_sample_color(1, 1));
        assert(array_reference_pixel(&array, ranges[1], 0.5f, 0) == array_sample_color(1, 1));
        assert(array_reference_pixel(&array, ranges[1], 0x1.000002p-1f, 0) == array_sample_color(2, 1));
        assert(array_reference_pixel(&array, ranges[1], 2.5f, 99) == array_sample_color(2, 3));
        assert(array_reference_pixel(&array, ranges[2], 0.5f, 0) == array_sample_color(2, 4));
        puts("CPU reference pixels: view-relative nearest-even, layer/mip limits PASS");
        for (UINT i = 0; i < ARRAYSIZE(ranges); ++i) {
            range = ranges[i];
            memset(&srv_storage, 0, sizeof(srv_storage));
            assert(create_array_test_view(device, funcs, funcs_10_1, layers, range, srv) == sizeof(srv_storage));
            assert(core->errors == errors);
            funcs->pfnPsSetShaderResources(device, 3, 1, &srv);
            expected_sample_view = osvgpu_array_view(range.FirstArraySlice, range.ArraySize,
                range.MostDetailedMip, range.MipLevels);
            /* Independent pinned C997/NIL vectors for 19x9 and 5 mips. */
            const uint32_t mip_fields[] = {0, 0x31, 0x44};
            const uint32_t tic[8] = {0x58d24908, i * 4096, 3u << 21, i ? 4u << 28 : 0,
                18 | (5u << 23) | (7u << 29), 8 | ((i == 1) << 16) | (1u << 31), 0, mip_fields[i]};
            memcpy(expected_array_tic, tic, sizeof(tic));
            funcs->pfnDraw(device, 3, 0);
            assert(array_renders == 2 + i && core->errors == errors);
            const UINT allocation_bytes = array.desc.allocation_bytes;
            --array.desc.allocation_bytes;
            UINT refused = d->refused_draws;
            funcs->pfnDraw(device, 3, 0);
            array.desc.allocation_bytes = allocation_bytes;
            /* A refused draw is dropped and counted, not a device error. */
            assert(array_renders == 2 + i && core->errors == errors &&
                d->refused_draws == refused + 1);
            if (i == 0) {
                osvgpu_umd_sampler biased_storage;
                const D3D10DDI_HSAMPLER biased = {&biased_storage};
                sampler_args.MipLODBias = 1;
                funcs->pfnCreateSampler(device, &sampler_args, biased, (D3D10DDI_HRTSAMPLER){0});
                funcs->pfnPsSetSamplers(device, 5, 1, &biased);
                refused = d->refused_draws;
                funcs->pfnDraw(device, 3, 0);
                assert(array_renders == 2 && core->errors == errors &&
                    d->refused_draws == refused + 1);
                funcs->pfnPsSetSamplers(device, 5, 1, &sampler);
                funcs->pfnDestroySampler(device, biased);
            }
            funcs->pfnDestroyShaderResourceView(device, srv);
        }
        test_paired_array_pixels(device, funcs, funcs_10_1, core, layers, tex, errors);
        funcs->pfnDestroyShader(device, aps);
    } else {
        assert(create_array_test_view(device, funcs, funcs_10_1, layers, range, srv) == sizeof(srv_storage));
        assert(core->errors == ++errors && core->core_error == DXGI_ERROR_UNSUPPORTED &&
            !srv_storage.resource && array_renders == 1);
    }
    free(aps.pDrvPrivate);
    funcs->pfnDestroyShader(device, vs);
    free(vs.pDrvPrivate);
    funcs->pfnDestroySampler(device, sampler);
    funcs->pfnDestroyRenderTargetView(device, rtv);
    if (!capable) funcs->pfnDestroyResource(device, layers);
    funcs->pfnDestroyResource(device, tex);
    funcs->pfnDestroyResource(device, rt);
    assert(staging_mip_frees == staging_mip_count);
    printf("D3D10.%u array sample=%u encoded draws=%u PASS\n", !!funcs_10_1, capable, array_renders);
}
