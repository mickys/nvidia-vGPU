/* Card #340: the shapes of G01's guest probe (16x16, default usage) on the
 * user-mode driver. Release 2026.11.30.6000 (built from 46ba44cd) refused even
 * the single-level R8 texture with E_OUTOFMEMORY: that tree had no R8 storage,
 * so osvgpu_color_texel_bytes gave 0 and osvgpu_resource_admission refused the
 * format. #141 (71c6eb5a) added R8 next to A8. This pins, for the probe's
 * shapes:
 * - A8 and R8, one level, sampled, with and without creation data, and their
 *   staging copies: admitted and created with one-byte linear rows; the
 *   creation data lands at y times the pitch.
 * - The probe's array, render-target chain and GENERATE_MIPS shapes: still
 *   refused (follow-up of #340). A D3D10/11 driver has no other way to refuse a
 *   creation than a size of -1, which the runtime reports as E_OUTOFMEMORY.
 * - R8_UINT/SNORM/SINT, the R8G8 and the R16 formats: no storage, refused, and
 *   this driver's own CheckFormatSupport answer is 0. The bits an application
 *   reads for them are filled in by the runtime from the feature level.
 * - RGBA8, same shape: created as before (control).
 * Change the refused rows when a follow-up adds those shapes. */
static const D3DDDI_ALLOCATIONINFO2 *card340_allocation;
static osvgpu_umd_resource_desc card340_desc;
static HRESULT APIENTRY card340_allocate(HANDLE handle, D3DDDICB_ALLOCATE *args)
{
    (void)handle;
    assert(args->NumAllocations == 1 && args->pAllocationInfo2);
    card340_allocation = args->pAllocationInfo2;
    assert(card340_allocation->PrivateDriverDataSize == sizeof(card340_desc));
    memcpy(&card340_desc, card340_allocation->pPrivateDriverData, sizeof(card340_desc));
    args->pAllocationInfo2->hAllocation = 3400;
    return S_OK;
}

static void test_card340_probe_shapes(void)
{
    enum { SIZE = 16, LEVELS = 5 };
    osvgpu_umd_adapter adapter = {0};
    /* What the miniport reports in default builds (wddm.c, adapter info). */
    adapter.adapter_info.features = OSVGPU_UMD_FEATURE_TILED_BC3 |
        OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE | OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE |
        OSVGPU_UMD_FEATURE_COPY_PAGE | OSVGPU_UMD_FEATURE_GRAPHICS_CLEAR |
        OSVGPU_UMD_FEATURE_TILED_ARRAY | OSVGPU_UMD_FEATURE_ARRAY_SAMPLE |
        OSVGPU_UMD_FEATURE_PITCH_2D_ANISO_16 | OSVGPU_UMD_FEATURE_TEXTURE_2D_ANISO |
        OSVGPU_UMD_FEATURE_RG32_FLOAT;
    osvgpu_umd_device d = {0};
    D3D10DDI_HDEVICE dh = {&d};
    D3DDDI_DEVICECALLBACKS cb = {0};
    cb.pfnAllocateCb = card340_allocate;
    d.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    d.callbacks = &cb;
    d.adapter = &adapter;
    D3D10DDI_MIPINFO mips[LEVELS] = {{0}};
    for (UINT mip = 0; mip < LEVELS; ++mip) {
        mips[mip].TexelWidth = mips[mip].PhysicalWidth = SIZE >> mip;
        mips[mip].TexelHeight = mips[mip].PhysicalHeight = SIZE >> mip;
        mips[mip].TexelDepth = mips[mip].PhysicalDepth = 1;
    }
    static BYTE source[SIZE * 4 * (SIZE + 3)];
    for (UINT i = 0; i < sizeof(source); ++i) source[i] = (BYTE)(i * 13u + i / 251u + 17u);
    const D3D10DDIARG_CREATERESOURCE single = {
        .pMipInfoList = mips, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Usage = D3D10_DDI_USAGE_DEFAULT, .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE,
        .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1};
    unsigned created = 0, refused = 0;

    const DXGI_FORMAT byte_formats[] = {DXGI_FORMAT_A8_UNORM, DXGI_FORMAT_R8_UNORM,
        DXGI_FORMAT_R8G8B8A8_UNORM};
    for (UINT f = 0; f < ARRAYSIZE(byte_formats); ++f) {
        const UINT texel = byte_formats[f] == DXGI_FORMAT_R8G8B8A8_UNORM ? 4u : 1u;
        /* Probe case e: no creation data. Then with data at a wider pitch,
         * and the staging texture the probe reads back through. */
        for (UINT variant = 0; variant < 3; ++variant) {
            D3D10DDIARG_CREATERESOURCE args = single;
            D3D10_DDIARG_SUBRESOURCE_UP initial = {source, SIZE * texel + 3u, 0};
            args.Format = byte_formats[f];
            if (variant == 1) args.pInitialDataUP = &initial;
            if (variant == 2) {
                args.Usage = D3D10_DDI_USAGE_STAGING;
                args.BindFlags = 0;
                args.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
            }
            if (osvgpu_calc_private_resource_size(dh, &args) != sizeof(osvgpu_umd_resource)) {
                fprintf(stderr, "card340: format %u variant %u 16x16 refused\n",
                    (unsigned)byte_formats[f], variant);
                assert(0);
            }
            osvgpu_umd_resource r = {0};
            D3D10DDI_HRESOURCE rh = {&r};
            D3D10DDI_HRTRESOURCE rt = {0};
            card340_allocation = NULL;
            osvgpu_create_resource(dh, &args, rh, rt);
            assert(r.allocated && r.allocation == 3400 && card340_allocation && r.pixels);
            assert(card340_desc.magic == OSVGPU_UMD_RESOURCE_MAGIC);
            assert(card340_desc.width == SIZE && card340_desc.height == SIZE);
            assert(card340_desc.flags == 0 && !r.linear_mip_count);
            assert(osvgpu_color_texel_bytes(card340_desc.format) == texel);
            assert(card340_desc.pitch >= SIZE * texel && card340_desc.pitch % OSVGPU_UMD_ROW_ALIGNMENT == 0);
            assert(card340_desc.allocation_bytes >= card340_desc.pitch * SIZE &&
                card340_desc.allocation_bytes % 4096u == 0);
            if (variant == 1)
                for (UINT y = 0; y < SIZE; ++y)
                    assert(!memcmp((const BYTE *)r.pixels + (SIZE_T)y * card340_desc.pitch,
                        source + (SIZE_T)y * initial.SysMemPitch, SIZE * texel));
            assert(VirtualFree(r.pixels, 0, MEM_RELEASE));
            ++created;
        }
    }

    /* Probe cases a to d for A8 and R8: refused, not yet offered. */
    for (UINT f = 0; f < 2; ++f) {
        for (UINT shape = 0; shape < 4; ++shape) {
            D3D10DDIARG_CREATERESOURCE args = single;
            args.Format = byte_formats[f];
            args.MipLevels = shape == 0 ? 1u : LEVELS;
            args.ArraySize = shape < 2 ? 4u : 1u;
            if (shape >= 2) args.BindFlags |= D3D10_DDI_BIND_RENDER_TARGET;
            if (shape == 3) args.MiscFlags = D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP;
            if (osvgpu_calc_private_resource_size(dh, &args) != (SIZE_T)-1) {
                fprintf(stderr, "card340: format %u shape %c admitted; update this test\n",
                    (unsigned)byte_formats[f], 'a' + shape);
                assert(0);
            }
            ++refused;
        }
    }

    /* One- and two-channel formats with no storage: refused, and the driver's
     * own answer is 0 (the runtime adds the feature level's bits). */
    const DXGI_FORMAT no_storage[] = {DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8_SNORM,
        DXGI_FORMAT_R8_SINT, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UINT,
        DXGI_FORMAT_R8G8_SNORM, DXGI_FORMAT_R8G8_SINT,
        DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R16_SNORM,
        DXGI_FORMAT_R16_SINT};
    for (UINT f = 0; f < ARRAYSIZE(no_storage); ++f) {
        D3D10DDIARG_CREATERESOURCE args = single;
        args.Format = no_storage[f];
        assert(!osvgpu_color_texel_bytes(no_storage[f]));
        if (osvgpu_calc_private_resource_size(dh, &args) != (SIZE_T)-1) {
            fprintf(stderr, "card340: format %u admitted; update this test\n",
                (unsigned)no_storage[f]);
            assert(0);
        }
        UINT support = 0xffffffffu;
        osvgpu_check_format_support(dh, no_storage[f], &support);
        assert(support == 0 && d.last_error == S_OK);
        ++refused;
    }
    const DXGI_FORMAT scalar_formats[] = {DXGI_FORMAT_R16_FLOAT, DXGI_FORMAT_R32_FLOAT};
    for (UINT f = 0; f < ARRAYSIZE(scalar_formats); ++f) {
        D3D10DDIARG_CREATERESOURCE a = single;
        a.Format = scalar_formats[f];
        assert(osvgpu_calc_private_resource_size(dh, &a) == OSVGPU_REFUSED_SIZE);
        a.BindFlags = D3D10_DDI_BIND_RENDER_TARGET;
        assert(osvgpu_calc_private_resource_size(dh, &a) == sizeof(osvgpu_umd_resource));
        a.BindFlags = 0;
        a.Usage = D3D10_DDI_USAGE_STAGING;
        a.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
        assert(osvgpu_calc_private_resource_size(dh, &a) == sizeof(osvgpu_umd_resource));
    }
    /* A8 and R8: the driver says sample, render target and blend. */
    for (UINT f = 0; f < 2; ++f) {
        UINT support = 0;
        osvgpu_check_format_support(dh, byte_formats[f], &support);
        assert(support == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
            D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
    }
    printf("card340 probe shapes: %u created (A8, R8, RGBA8 16x16), %u refused as recorded PASS\n",
        created, refused);
}
