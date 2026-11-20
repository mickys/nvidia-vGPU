/* SPDX-License-Identifier: MIT */
/* Uses the loaded DDI and compiler. RenderCb invokes the same packet preparation
 * as the miniport with fixture VAs. The separate CPU pixel reference never
 * inspects a framebuffer. */
static unsigned array_renders;
static struct osvgpu_buffer_view expected_sample_view;
static uint32_t expected_array_tic[8];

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
    assert(t->srv_mask[1][0] == (1u << 3) && t->sampler_mask[1] == (1u << 5));
    assert(!memcmp(&t->views[1][3], &expected_sample_view, sizeof(expected_sample_view)));
    assert(!osvgpu_textured_draw_prepare(&array_command, sizeof(array_command),
        allocations, ARRAYSIZE(allocations), 0x1000000, &pools, push, ARRAYSIZE(push), &words, &reason));
    assert(words && !reason);
    uint32_t *tic = pools.textures[128 + 3];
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

static void test_array_sample(D3D10DDI_HDEVICE device, const D3D10DDI_DEVICEFUNCS *funcs,
    const D3D10_1DDI_DEVICEFUNCS *funcs_10_1, const struct staging_busy_runtime *core)
{
    static const D3D10DDI_MIPINFO mips[] = {
        {.TexelWidth=19, .TexelHeight=9, .TexelDepth=1},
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
    funcs->pfnCreateResource(device, &args, tex, (D3D10DDI_HRTRESOURCE){(HANDLE)31});
    args.MipLevels = ARRAYSIZE(mips);
    args.ArraySize = 3;
    uint32_t pixels[3 * ARRAYSIZE(mips)][9][19];
    D3D10_DDIARG_SUBRESOURCE_UP initial[ARRAYSIZE(pixels)];
    for (unsigned sub = 0; sub < ARRAYSIZE(pixels); ++sub) {
        for (unsigned y = 0; y < 9; ++y)
            for (unsigned x = 0; x < 19; ++x)
                pixels[sub][y][x] = 0xff000000u | sub;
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
    const D3D10_DDI_VIEWPORT viewport = {.Width=19, .Height=9, .MaxDepth=1};
    funcs->pfnSetViewports(device, 1, 0, &viewport);
    funcs->pfnIaSetTopology(device, D3D10_DDI_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    osvgpu_umd_sampler sampler_storage;
    const D3D10DDI_HSAMPLER sampler = {&sampler_storage};
    D3D10_DDI_SAMPLER_DESC sampler_args = {
        .Filter=D3D10_DDI_FILTER_MIN_MAG_MIP_POINT, .MaxLOD=FLT_MAX,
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
        assert(array_reference_pixel(&array, ranges[0], 0.5f, 0) == 0xff000000u);
        assert(array_reference_pixel(&array, ranges[1], -5.0f, 0) == 0xff000006u);
        assert(array_reference_pixel(&array, ranges[1], 0.5f, 0) == 0xff000006u);
        assert(array_reference_pixel(&array, ranges[1], 0x1.000002p-1f, 0) == 0xff00000bu);
        assert(array_reference_pixel(&array, ranges[1], 2.5f, 99) == 0xff00000du);
        assert(array_reference_pixel(&array, ranges[2], 0.5f, 0) == 0xff00000eu);
        puts("CPU reference pixels: view-relative nearest-even, layer/mip limits PASS");
        for (UINT i = 0; i < ARRAYSIZE(ranges); ++i) {
            range = ranges[i];
            memset(&srv_storage, 0, sizeof(srv_storage));
            assert(create_array_test_view(device, funcs, funcs_10_1, layers, range, srv) == sizeof(srv_storage));
            assert(core->errors == errors);
            funcs->pfnPsSetShaderResources(device, 3, 1, &srv);
            expected_sample_view = osvgpu_array_view(range.FirstArraySlice, range.ArraySize,
                range.MostDetailedMip, range.MipLevels);
            /* Independent pinned C997/NIL vectors for 19x9, 5 mips, 3 layers. */
            const uint32_t mip_fields[] = {0, 0x31, 0x44};
            const uint32_t tic[8] = {0x58d24908, i * 4096, 3u << 21, i ? 4u << 28 : 0,
                18 | (5u << 23) | (7u << 29), 8 | ((i == 1) << 16) | (1u << 31), 0, mip_fields[i]};
            memcpy(expected_array_tic, tic, sizeof(tic));
            funcs->pfnDraw(device, 3, 0);
            assert(array_renders == 2 + i && core->errors == errors);
            const UINT allocation_bytes = array.desc.allocation_bytes;
            --array.desc.allocation_bytes;
            funcs->pfnDraw(device, 3, 0);
            array.desc.allocation_bytes = allocation_bytes;
            assert(array_renders == 2 + i && core->errors == ++errors);
            if (i == 0) {
                osvgpu_umd_sampler biased_storage;
                const D3D10DDI_HSAMPLER biased = {&biased_storage};
                sampler_args.MipLODBias = 1;
                funcs->pfnCreateSampler(device, &sampler_args, biased, (D3D10DDI_HRTSAMPLER){0});
                funcs->pfnPsSetSamplers(device, 5, 1, &biased);
                funcs->pfnDraw(device, 3, 0);
                assert(array_renders == 2 && core->errors == ++errors);
                funcs->pfnPsSetSamplers(device, 5, 1, &sampler);
                funcs->pfnDestroySampler(device, biased);
            }
            funcs->pfnDestroyShaderResourceView(device, srv);
        }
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
    funcs->pfnDestroyResource(device, layers);
    funcs->pfnDestroyResource(device, tex);
    funcs->pfnDestroyResource(device, rt);
    assert(staging_mip_frees == staging_mip_count);
    printf("D3D10.%u array sample=%u encoded draws=%u PASS\n", !!funcs_10_1, capable, array_renders);
}
