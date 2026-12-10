/* CPU-side DDI negotiation and command construction. The Windows runtime and GPU are absent. */
static HRESULT APIENTRY fl11_escape(HANDLE adapter, const D3DDDICB_ESCAPE *a)
{
    (void)adapter;
    const osvgpu_escape_packet *p = a->pPrivateDriverData;
    check(a->PrivateDriverDataSize == sizeof(*p) && p->magic == OSVGPU_ESCAPE_MAGIC &&
        p->operation == OSVGPU_ESCAPE_BIND_COMPUTE_PROCESS, "compute process binding");
    return S_OK;
}

static UINT fl11_submissions;
static HRESULT APIENTRY fl11_render(HANDLE device, D3DDDICB_RENDER *r)
{
    (void)device;
    struct osvgpu_wddm_compute_general p = {0};
    check(r->CommandLength == OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES, "command size");
    memcpy(&p, commands, r->CommandLength);
    check(!osvgpu_validate_wddm_compute_general(&p, p.size) && p.grid[0] == 4 &&
        p.local[0] == 64 && p.buffer[0].bytes == 1024 && r->NumAllocations == 2 &&
        allocation_list[0].hAllocation == 11 && allocation_list[1].hAllocation == 27 &&
        allocation_list[1].WriteOperation, "command 47 targets u7's allocation");
    ++fl11_submissions;
    return S_OK;
}

static void fl11_translate_slot(void)
{
#define FL11_OP(n, op) (((UINT)(n) << 24) | (op))
    UINT code[] = {0x50050, 0,
        FL11_OP(4,D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED),0x11e000,7,4,
        FL11_OP(2,D3D10_SB_OPCODE_DCL_INPUT),0x20012, FL11_OP(2,D3D10_SB_OPCODE_DCL_TEMPS),1,
        FL11_OP(4,D3D11_SB_OPCODE_DCL_THREAD_GROUP),64,1,1,
        FL11_OP(6,D3D10_SB_OPCODE_IMUL),0xd000,0x100012,0,0x2000a,0x2000a,
        FL11_OP(8,D3D11_SB_OPCODE_STORE_STRUCTURED),0x11e012,7,0x2000a,0x4001,0,0x10000a,0,
        FL11_OP(1,D3D10_SB_OPCODE_RET)};
#undef FL11_OP
    code[1] = ARRAYSIZE(code);
    struct osvgpu_scalar_cs translated = {0};
    check(osvgpu_cs_translate(code, &translated) && translated.uav_slot == 7 &&
        translated.local_x == 64, "cs_5_0 u7 declaration and store");
    code[4] = 6;
    memset(&translated, 0, sizeof(translated));
    check(!osvgpu_cs_translate(code, &translated), "undeclared UAV store rejected");
}

static void fl11_dispatch(const D3D11DDI_DEVICEFUNCS *t, D3D10DDI_HDEVICE h)
{
    osvgpu_umd_device *d = h.pDrvPrivate;
    osvgpu_umd_resource buffers[8] = {0};
    osvgpu_umd_uav views[8] = {0};
    D3D11DDI_HUNORDEREDACCESSVIEW handles[8];
    for (UINT i = 0; i < ARRAYSIZE(views); ++i) {
        buffers[i] = (osvgpu_umd_resource){.magic = OSVGPU_UMD_RESOURCE_HANDLE_MAGIC, .device = d,
            .allocated = TRUE, .resident = TRUE, .allocation = 20 + i, .structured_stride = 4,
            .bind_flags = D3D11_DDI_BIND_UNORDERED_ACCESS,
            .desc = {.flags = OSVGPU_UMD_RESOURCE_BUFFER, .width = 1024, .allocation_bytes = 4096}};
        handles[i].pDrvPrivate = &views[i];
        D3D11DDIARG_CREATEUNORDEREDACCESSVIEW a = {.hDrvResource = {&buffers[i]},
            .ResourceDimension = D3D10DDIRESOURCE_BUFFER, .Buffer.NumElements = 256};
        check(t->pfnCalcPrivateUnorderedAccessViewSize(h, &a) == sizeof(views[i]), "structured UAV size");
        QUIET(t->pfnCreateUnorderedAccessView(h, &a, handles[i], (D3D11DDI_HRTUNORDEREDACCESSVIEW){0}));
    }
    QUIET(t->pfnCsSetUnorderedAccessViews(h, 0, 8, handles, NULL));
    /* Stand in for compiler output. Dispatch still builds and submits the actual wire packet. */
    osvgpu_umd_shader cs = {.magic = OSVGPU_SHADER_HANDLE_MAGIC, .device = d, .stage = OSVGPU_SHADER_COMPUTE,
        .compute_local_x = 64, .compute_uav_slot = 7, .program.gprs = 8,
        .program_resource = {.device = d, .resident = TRUE, .allocation = 11, .desc.width = 16}};
    QUIET(t->pfnCsSetShader(h, (D3D10DDI_HSHADER){&cs}));
    QUIET(t->pfnDispatch(h, 4, 1, 1));
    check(fl11_submissions == 1, "one compute packet submitted");
    QUIET(t->pfnCsSetShader(h, (D3D10DDI_HSHADER){0}));
    for (UINT i = 0; i < ARRAYSIZE(views); ++i) {
        check(d->cs_uavs[i] == &views[i], "independent UAV slot");
        QUIET(t->pfnDestroyUnorderedAccessView(h, handles[i]));
        check(!d->cs_uavs[i], "destroy unbinds UAV");
    }
}

static void fl11_creation_sequence(void)
{
    D3DDDI_ADAPTERCALLBACKS ac = {.pfnQueryAdapterInfoCb = query_adapter};
    D3D10_2DDI_ADAPTERFUNCS af = {0};
    D3D10DDIARG_OPENADAPTER open = {.Interface = D3D11_0_7_DDI_INTERFACE_VERSION,
        .pAdapterCallbacks = &ac, .pAdapterFuncs_2 = &af};
    D3DDDI_DEVICECALLBACKS cb = callbacks;
    cb.pfnEscapeCb = fl11_escape;
    cb.pfnRenderCb = fl11_render;
    for (UINT capable = 0; capable < 2; ++capable) {
        fixture_features3 = capable ? OSVGPU_UMD_FEATURE3_ISOLATED_GENERAL_COMPUTE : 0;
        check(OpenAdapter10_2(&open) == S_OK, "open adapter for FL11_0");
        D3D11DDI_3DPIPELINESUPPORT_CAPS pipeline = {0};
        D3D10_2DDIARG_GETCAPS caps = {.Type = D3D11DDICAPS_3DPIPELINESUPPORT,
            .pData = &pipeline, .DataSize = sizeof(pipeline)};
        const BOOL eligible = capable && OSVGPU_INTERNAL_D3D11_FL11;
        check(af.pfnGetCaps(open.hAdapter, &caps) == S_OK && !!(pipeline.Caps &
            D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0)) == eligible,
            "FL11_0 requires trial build and compute-capable miniport");
        static osvgpu_umd_device d;
        D3D11DDI_DEVICEFUNCS t = {0};
        D3D10DDIARG_CREATEDEVICE cd = {.Interface = D3D11_0_7_DDI_INTERFACE_VERSION,
            .Flags = D3D11DDI_3DPIPELINELEVEL_11_0 << D3D11DDI_CREATEDEVICE_FLAG_3DPIPELINESUPPORT_SHIFT,
            .hDrvDevice = {&d}, .pKTCallbacks = &cb, .pUMCallbacks = &core_callbacks, .p11DeviceFuncs = &t};
        /* Apps2 requests BGRA | SINGLETHREADED. The runtime selects a pipeline
         * from the API array and forwards SINGLETHREADED in the DDI flags. */
        D3D10DDIARG_CREATEDEVICE bgfx = cd;
        bgfx.Flags |= D3D11DDI_CREATEDEVICE_FLAG_SINGLETHREADED;
        HRESULT bgfx_hr = af.pfnCreateDevice(open.hAdapter, &bgfx);
        check(bgfx_hr == (eligible ? S_OK : DXGI_ERROR_UNSUPPORTED),
            "apps2 single-threaded FL11 device admission");
        if (eligible) {
            UINT format = 0;
            t.pfnCheckFormatSupport(bgfx.hDrvDevice, DXGI_FORMAT_B8G8R8A8_UNORM, &format);
            check((format & D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET) != 0,
                "apps2 BGRA render target");
            t.pfnDestroyDevice(bgfx.hDrvDevice);
        }
        HRESULT hr = af.pfnCreateDevice(open.hAdapter, &cd);
        if (eligible) {
            check(hr == S_OK && d.fl11_trial_device && d.public_compute &&
                t.pfnCreateComputeShader == osvgpu_public_create_cs, "FL11_0 device with public compute");
            fl11_translate_slot();
            fl11_dispatch(&t, cd.hDrvDevice);
            UINT hs_code[] = {0x30050, 6, 0x01001893, 0x01001894, 0x01001095, 0x0100003e};
            UINT ds_code[] = {0x40050, 5, 0x01001893, 0x01001095, 0x0100003e};
            D3D10DDI_HSHADER hs = {calloc(1, t.pfnCalcPrivateTessellationShaderSize(cd.hDrvDevice, hs_code, NULL))};
            D3D10DDI_HSHADER ds = {calloc(1, t.pfnCalcPrivateTessellationShaderSize(cd.hDrvDevice, ds_code, NULL))};
            check(hs.pDrvPrivate && ds.pDrvPrivate, "tessellation private storage");
            QUIET(t.pfnCreateHullShader(cd.hDrvDevice, hs_code, hs, (D3D10DDI_HRTSHADER){0}, NULL));
            QUIET(t.pfnCreateDomainShader(cd.hDrvDevice, ds_code, ds, (D3D10DDI_HRTSHADER){0}, NULL));
            QUIET(t.pfnHsSetShader(cd.hDrvDevice, hs));
            QUIET(t.pfnDsSetShader(cd.hDrvDevice, ds));
            t.pfnIaSetTopology(cd.hDrvDevice, (D3D10_DDI_PRIMITIVE_TOPOLOGY)35);
            REFUSED(t.pfnDraw(cd.hDrvDevice, 3, 0));
            QUIET(t.pfnDestroyShader(cd.hDrvDevice, hs));
            QUIET(t.pfnDestroyShader(cd.hDrvDevice, ds));
            free(hs.pDrvPrivate);
            free(ds.pDrvPrivate);
            errors = 0;
            t.pfnDestroyDevice(cd.hDrvDevice);
        } else check(hr == DXGI_ERROR_UNSUPPORTED && !t.pfnDestroyDevice, "unadvertised FL11_0 refused");
        check(af.pfnCloseAdapter(open.hAdapter) == S_OK && !contexts && !queues, "FL11_0 teardown");
    }
    fixture_features3 = 0;
}
