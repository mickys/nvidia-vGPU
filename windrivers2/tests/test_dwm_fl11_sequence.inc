/* CPU-only replay of card 354. Use the real UMD tables and fake allocation callbacks. */
static UINT dwm_allocations, dwm_releases;
static BOOL dwm_expect_scanout, dwm_fail_allocation;
static HRESULT APIENTRY dwm_allocate(HANDLE h, D3DDDICB_ALLOCATE *a)
{
    (void)h;
    check(a->NumAllocations == 1, "one allocation per desktop image");
    D3DDDI_ALLOCATIONINFO2 *i = a->pAllocationInfo2;
    check(!!i->Flags.Primary == dwm_expect_scanout, "expected primary allocation policy");
    if (dwm_expect_scanout) {
        const osvgpu_umd_standard_desc *desc = i->pPrivateDriverData;
        check(!i->pSystemMem && i->PrivateDriverDataSize == sizeof(*desc) &&
            desc->magic == OSVGPU_WDDM_PRIMARY_MAGIC && desc->width == 1280 && desc->height == 800 &&
            desc->format == DXGI_FORMAT_B8G8R8A8_UNORM && desc->pitch >= 5120, "VidMm primary backing");
    } else {
        const osvgpu_umd_resource_desc *desc = i->pPrivateDriverData;
        check(i->pSystemMem && i->PrivateDriverDataSize == sizeof(*desc) &&
            desc->width == 1280 && desc->height == 800 && desc->format == DXGI_FORMAT_B8G8R8A8_UNORM,
            "default copy-present backing");
    }
    if (dwm_fail_allocation) return E_OUTOFMEMORY;
    i->hAllocation = ++dwm_allocations;
    return S_OK;
}

static HRESULT APIENTRY dwm_deallocate(HANDLE h, const D3DDDICB_DEALLOCATE *a)
{
    (void)h;
    check(a->hResource != NULL, "release runtime resource");
    ++dwm_releases;
    return S_OK;
}

static int dwm_sequence(void)
{
    D3DDDI_ADAPTERCALLBACKS ac = {.pfnQueryAdapterInfoCb = query_adapter};
    D3D10_2DDI_ADAPTERFUNCS af = {0};
    D3D10DDIARG_OPENADAPTER open = {.hRTAdapter = {(HANDLE)1}, .Interface = D3D11_1_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &ac, .pAdapterFuncs_2 = &af};
    check(OpenAdapter10_2(&open) == S_OK, "OpenAdapter10_2");
    D3D11DDI_3DPIPELINESUPPORT_CAPS pipeline = {0};
    D3D10_2DDIARG_GETCAPS caps = {.Type = D3D11DDICAPS_3DPIPELINESUPPORT, .pData = &pipeline,
        .DataSize = sizeof(pipeline)};
    check(af.pfnGetCaps(open.hAdapter, &caps) == S_OK && pipeline.Caps &&
        !(pipeline.Caps & D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0)), "10.x pipeline");
    D3D11DDI_THREADING_CAPS threading = {~0u};
    caps.Type = D3D11DDICAPS_THREADING; caps.pData = &threading; caps.DataSize = sizeof(threading);
    check(af.pfnGetCaps(open.hAdapter, &caps) == S_OK && threading.Caps == 0, "runtime command lists");
    D3DDDI_DEVICECALLBACKS cb = callbacks;
    cb.pfnAllocateCb = dwm_allocate;
    cb.pfnDeallocateCb = dwm_deallocate;
    const UINT versions[] = {D3D11_0_7_DDI_INTERFACE_VERSION, D3D11_1_DDI_INTERFACE_VERSION};
    for (unsigned v = 0; v < ARRAYSIZE(versions); ++v) {
        static osvgpu_umd_device device;
        union any_table t = {0};
        DXGI1_2_DDI_BASE_FUNCTIONS dxgi = {0};
        D3D10DDIARG_CREATEDEVICE cd = {.Interface = versions[v], .hDrvDevice = {&device},
            .pKTCallbacks = &cb, .pUMCallbacks = &core_callbacks, .pDeviceFuncs = &t.ten,
            .DXGIBaseDDI.pDXGIDDIBaseFunctions3 = &dxgi};
        check(af.pfnCreateDevice(open.hAdapter, &cd) == S_OK && dxgi.pfnPresent &&
            dxgi.pfnBlt && dxgi.pfnRotateResourceIdentities, "device and DXGI flip callbacks");
        D3D10DDI_HDEVICE h = {&device};
        for (UINT stage = 0; stage < 2; ++stage) {
            const UINT slot = stage ? OSVGPU_SHADER_PIXEL : OSVGPU_SHADER_VERTEX;
            osvgpu_umd_shader shader = {.magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = &device, .stage = slot};
            PFND3D11DDI_SETSHADER_WITH_IFACES bind = stage ?
                (v ? t.eleven_one.pfnPsSetShaderWithIfaces : t.eleven.pfnPsSetShaderWithIfaces) :
                (v ? t.eleven_one.pfnVsSetShaderWithIfaces : t.eleven.pfnVsSetShaderWithIfaces);
            bind(h, (D3D10DDI_HSHADER){&shader}, 0, NULL, NULL);
            check(!errors && device.shaders[slot] == &shader, "bind ordinary shader with zero class instances");
            bind(h, (D3D10DDI_HSHADER){0}, 0, NULL, NULL);
            check(!errors && !device.shaders[slot], "unbind ordinary shader");
        }
        UINT format = 0;
        (v ? t.eleven_one.pfnCheckFormatSupport : t.eleven.pfnCheckFormatSupport)(h, DXGI_FORMAT_B8G8R8A8_UNORM, &format);
        const UINT required = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE | D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET |
            D3D10_DDI_FORMAT_SUPPORT_BLENDABLE;
        check((format & required) == required, "BGRA8 sampling, rendering and blend support");

        D3D10DDI_MIPINFO mip = { .TexelWidth=1280, .TexelHeight=800, .TexelDepth=1,
            .PhysicalWidth=1280, .PhysicalHeight=800, .PhysicalDepth=1 };
        DXGI_DDI_PRIMARY_DESC primary = {.Flags=DXGI_DDI_PRIMARY_OPTIONAL};
        D3D11DDIARG_CREATERESOURCE a = {.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D,
            .Format=DXGI_FORMAT_B8G8R8A8_UNORM, .Usage=D3D10_DDI_USAGE_DEFAULT,
            .BindFlags=D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET | D3D10_DDI_BIND_SHADER_RESOURCE,
            .MiscFlags=D3DWDDM2_0DDI_RESOURCE_MISC_DISPLAYABLE_SURFACE, .SampleDesc.Count=1,
            .MipLevels=1, .ArraySize=1, .pMipInfoList=&mip, .pPrimaryDesc=&primary };
        PFND3D11DDI_CALCPRIVATERESOURCESIZE size = v ? t.eleven_one.pfnCalcPrivateResourceSize : t.eleven.pfnCalcPrivateResourceSize;
        PFND3D11DDI_CREATERESOURCE make = v ? t.eleven_one.pfnCreateResource : t.eleven.pfnCreateResource;
        osvgpu_umd_resource images[2] = {0};
        a.pPrimaryDesc = NULL;
        check(size(h,&a) == OSVGPU_REFUSED_SIZE, "displayable without primary refused");
        make(h, &a, (D3D10DDI_HRESOURCE){&images[0]}, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
        check(errors == 1 && last_status == D3DDDIERR_DEVICEREMOVED && !images[0].magic && !images[0].allocated,
            "early refusal reports error and leaves no live handle");
        errors = 0;
        a.pPrimaryDesc = &primary;
        for (UINT mode = 0; mode < 3; ++mode) {
            device.flip_primaries = mode == 1;
            primary.Flags = mode == 2 ? 0 : DXGI_DDI_PRIMARY_OPTIONAL;
            dwm_expect_scanout = mode != 0;
            primary.DriverFlags = 0;
            for (UINT n = 0; n < ARRAYSIZE(images); ++n) {
                check(size(h,&a) == sizeof(images[n]), "recorded primary size");
                make(h,&a,(D3D10DDI_HRESOURCE){&images[n]},(D3D10DDI_HRTRESOURCE){(HANDLE)(ULONG_PTR)(n+1)});
                check(!errors && images[n].allocated && images[n].scanout_primary == dwm_expect_scanout &&
                    !!(primary.DriverFlags & DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT) == !dwm_expect_scanout,
                    "displayable back buffer created");
            }
            for (UINT n = 0; n < ARRAYSIZE(images); ++n)
                (v ? t.eleven_one.pfnDestroyResource : t.eleven.pfnDestroyResource)(h,(D3D10DDI_HRESOURCE){&images[n]});
        }
        dwm_fail_allocation = TRUE;
        make(h, &a, (D3D10DDI_HRESOURCE){&images[0]}, (D3D10DDI_HRTRESOURCE){(HANDLE)1});
        check(errors == 1 && last_status == E_OUTOFMEMORY && !images[0].magic, "allocation error reported once");
        dwm_fail_allocation = FALSE;
        errors = 0;
        (v ? t.eleven_one.pfnDestroyDevice : t.eleven.pfnDestroyDevice)(h);
    }
    check(af.pfnCloseAdapter(open.hAdapter) == S_OK && dwm_allocations == 12 && dwm_releases == 12 &&
        !contexts && !queues && !errors, "all desktop images and devices released");
    puts("PASS dwm-fl11-sequence");
    return 0;
}
