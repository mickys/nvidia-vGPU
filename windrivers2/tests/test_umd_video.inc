static BYTE vp_test_source[16*16*4];
static BYTE vp_test_output[8*8*4];
static unsigned vp_test_locks;

static HRESULT APIENTRY vp_test_lock(HANDLE, D3DDDICB_LOCK *a)
{
    if (!a->Flags.LockEntire || (a->hAllocation!=1 && a->hAllocation!=2)) return E_INVALIDARG;
    a->pData=a->hAllocation==1?vp_test_source:vp_test_output;
    ++vp_test_locks;
    return S_OK;
}
static HRESULT APIENTRY vp_test_unlock(HANDLE,const D3DDDICB_UNLOCK *a)
{
    if(!vp_test_locks || a->NumAllocations!=1) return E_INVALIDARG;
    --vp_test_locks;
    return S_OK;
}
static int vp_test_blt(D3D11_1DDI_VIDEODEVICEFUNCS *t,D3D10DDI_HDEVICE h,
                       D3D11_1DDI_HVIDEOPROCESSORENUM e,D3D11_1DDI_HVIDEOPROCESSOR p)
{
    osvgpu_umd_device *d=osvgpu_device_from_handle(h);
    const D3DDDI_DEVICECALLBACKS *original=d->callbacks;
    D3DDDI_DEVICECALLBACKS cb=*original;
    cb.pfnLockCb=vp_test_lock; cb.pfnUnlockCb=vp_test_unlock;
    d->callbacks=&cb;
    osvgpu_umd_resource src={.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,.device=d,.allocated=TRUE,
        .allocation=1,.format=DXGI_FORMAT_B8G8R8A8_UNORM,.bind_flags=D3D10_DDI_BIND_RENDER_TARGET,
        .desc={.width=16,.height=16,.pitch=64,.allocation_bytes=1024}};
    osvgpu_umd_resource rgb=src;
    rgb.allocation=2; rgb.desc.width=rgb.desc.height=8; rgb.desc.pitch=32; rgb.desc.allocation_bytes=256;
    static const BYTE bars[4][4]={{0,0,255,255},{0,255,0,255},{255,0,0,255},{255,255,255,255}};
    static const int reference[4][3]={{63,102,240},{173,42,26},{32,240,118},{235,128,128}};
    for(UINT i=0;i<256;++i) memcpy(vp_test_source+4*i,bars[(i%16)/4],4);
    osvgpu_umd_resource nv={0},read={0};
    D3D10DDI_MIPINFO mip={.TexelWidth=16,.TexelHeight=16,.TexelDepth=1,.PhysicalWidth=16,.PhysicalHeight=16,.PhysicalDepth=1};
    D3D11DDIARG_CREATERESOURCE a={.pMipInfoList=&mip,.MipLevels=1,.ArraySize=1,.SampleDesc={1,0},
        .ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D,.Format=DXGI_FORMAT_NV12,.BindFlags=D3D10_DDI_BIND_RENDER_TARGET};
    D3D10DDI_HRESOURCE nh={&nv},rh={&read};
    osvgpu_create_resource_11(h,&a,nh,(D3D10DDI_HRTRESOURCE){0});
    a.BindFlags=0; a.Usage=D3D10_DDI_USAGE_STAGING; a.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
    osvgpu_create_resource_11(h,&a,rh,(D3D10DDI_HRTRESOURCE){0});
    int failure=0;
    osvgpu_umd_resource *is=NULL,*os=NULL;
    D3D11_1DDI_HVIDEOPROCESSORINPUTVIEW iv={&is};
    D3D11_1DDI_HVIDEOPROCESSOROUTPUTVIEW ov={&os};
    D3D11_1DDIARG_CREATEVIDEOPROCESSORINPUTVIEW ia={.hDrvResource={&src},.hDrvVideoProcessorEnum=e,.ArraySize=1};
    D3D11_1DDIARG_CREATEVIDEOPROCESSOROUTPUTVIEW oa={.hDrvResource=nh,.hDrvVideoProcessorEnum=e,.ArraySize=1};
    RECT full={0,0,16,16},small={0,0,8,8};
    D3D11_1DDI_VIDEO_PROCESSOR_STREAM stream={.Enable=TRUE,.hInputSurface=iv};
    D3D11_1DDI_VIDEO_PROCESSOR_COLOR_SPACE space={.YCbCr_Matrix=1,.Nominal_Range=1};
    t->pfnVideoProcessorSetOutputColorSpace(h,p,&space);
    t->pfnVideoProcessorSetStreamSourceRect(h,p,0,TRUE,&full);
    t->pfnVideoProcessorSetStreamDestRect(h,p,0,TRUE,&full);
    if (!nv.pixels || !read.pixels ||
        FAILED(t->pfnCreateVideoProcessorInputView(h,&ia,iv,(D3D11_1DDI_HRTVIDEOPROCESSORINPUTVIEW){0})) ||
        FAILED(t->pfnCreateVideoProcessorOutputView(h,&oa,ov,(D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW){0})) ||
        FAILED(t->pfnVideoProcessorBlt(h,p,ov,0,1,&stream))) { failure=__LINE__; goto cleanup; }
    osvgpu_copy_resource(h,rh,nh);
    D3D10DDI_MAPPED_SUBRESOURCE map={0};
    osvgpu_resource_map(h,rh,0,D3D10_DDI_MAP_READ,0,&map);
    if(!map.pData) {failure=__LINE__; goto cleanup;}
    for(UINT y=0;y<24;++y) for(UINT x=0;x<16;++x)
        if(abs(((BYTE *)map.pData)[y*map.RowPitch+x]-reference[x/4][y<16?0:1+x%2])>1) failure=__LINE__;
    osvgpu_resource_unmap(h,rh,0);
    t->pfnDestroyVideoProcessorOutputView(h,ov);
    oa.hDrvResource=(D3D10DDI_HRESOURCE){&rgb};
    t->pfnVideoProcessorSetStreamDestRect(h,p,0,TRUE,&small);
    if(FAILED(t->pfnCreateVideoProcessorOutputView(h,&oa,ov,(D3D11_1DDI_HRTVIDEOPROCESSOROUTPUTVIEW){0})) ||
        FAILED(t->pfnVideoProcessorBlt(h,p,ov,0,1,&stream))) failure=__LINE__;
    for(UINT i=0;i<64;++i) if(memcmp(vp_test_output+4*i,bars[(i%8)/2],4)) failure=__LINE__;
cleanup:
    t->pfnDestroyVideoProcessorOutputView(h,ov);
    t->pfnDestroyVideoProcessorInputView(h,iv);
    osvgpu_destroy_resource(h,nh);
    osvgpu_destroy_resource(h,rh);
    d->callbacks=original;
    if(failure) printf("vidproc blit failure line %d\n",failure);
    return failure || vp_test_locks;
}

/* CPU-only tests of the WDK table supplied to the runtime. */
static int test_video_table(PFND3D10DDI_RETRIEVESUBOBJECT retrieve, D3D10DDI_HDEVICE device)
{
    struct {
        D3D11_1DDI_VIDEODEVICEFUNCS table;
        UINT guard;
    } output = {.guard = 0x12345678};
    D3D11_1DDI_VIDEO_INPUT input = {0};
    const UINT id = D3D11_1DDI_VIDEO_FUNCTIONS;
    if (retrieve(device, id, sizeof(input), &input, sizeof(output.table) - 1, &output.table) != E_INVALIDARG ||
        output.table.pfnGetVideoDecoderProfileCount ||
        retrieve(device, id + 1, sizeof(input), &input, sizeof(output.table), &output.table) != E_NOINTERFACE ||
        retrieve(device, id, sizeof(input), &input, sizeof(output.table), &output.table) != S_OK ||
        output.guard != 0x12345678) return __LINE__;
    D3D11_1DDI_VIDEODEVICEFUNCS moved = {0};
    input.Relocate = TRUE;
    input.p11VideoDeviceFuncs = &moved;
    if (retrieve(device, id, sizeof(input), &input, 0, NULL) != S_OK ||
        memcmp(&moved, &output.table, sizeof(moved))) return __LINE__;
    /* Exercise the embedded table destination with a separate reserved
     * output byte on both the initial lookup and relocation. */
    BYTE reserved[3] = {0x81, 0x82, 0x83};
    for (unsigned relocate = 0; relocate <= 1; ++relocate) {
        memset(&moved, 0, sizeof(moved));
        input.Relocate = relocate;
        if (retrieve(device, id, sizeof(input), &input, 1, &reserved[1]) != S_OK ||
            memcmp(&moved, &output.table, sizeof(moved)) ||
            memcmp(reserved, (const BYTE[]){0x81, 0x82, 0x83}, sizeof(reserved)))
            return __LINE__;
    }
    if (retrieve(device, id, sizeof(input), &input, 1, NULL) != E_INVALIDARG ||
        retrieve(device, id, sizeof(input), &input, 2, reserved) != E_INVALIDARG)
        return __LINE__;
    for (size_t i = 0; i < sizeof(moved); i += sizeof(void *)) {
        void *slot;
        memcpy(&slot, (const char *)&moved + i, sizeof(slot));
        if (!slot) return __LINE__;
    }
    UINT count = ~0u;
    BOOL format = TRUE;
    GUID profile = {0};
    moved.pfnGetVideoDecoderProfileCount(device, &count);
    moved.pfnCheckVideoDecoderFormat(device, &profile, DXGI_FORMAT_NV12, &format);
    if (count || format) return __LINE__;
    D3D11_1DDI_VIDEO_PROCESSOR_CONTENT_DESC storage;
    D3D11_1DDI_HVIDEOPROCESSORENUM enumerator = {&storage};
    D3D11_1DDIARG_CREATEVIDEOPROCESSORENUM desc = {.Desc={.InputWidth=16,.InputHeight=16,.OutputWidth=16,.OutputHeight=16}};
    if (moved.pfnCalcPrivateVideoProcessorEnumSize(device,&desc)!=sizeof(storage)) return __LINE__;
    if (moved.pfnCreateVideoProcessorEnum(device, &desc, enumerator,
            (D3D11_1DDI_HRTVIDEOPROCESSORENUM){0}) != S_OK) return __LINE__;
    UINT flags = ~0u;
    moved.pfnCheckVideoProcessorFormat(device, enumerator, DXGI_FORMAT_B8G8R8A8_UNORM, &flags);
    D3D11_1DDI_VIDEO_PROCESSOR_CAPS caps;
    memset(&caps, 0xff, sizeof(caps));
    moved.pfnGetVideoProcessorCaps(device, enumerator, &caps);
    if (flags != 3 || caps.RateConversionCapsCount != 1 || caps.MaxInputStreams != 1) return __LINE__;
    moved.pfnCheckVideoProcessorFormat(device,enumerator,DXGI_FORMAT_R8G8B8A8_UNORM,&flags);
    if(flags!=1) return __LINE__;
    moved.pfnCheckVideoProcessorFormat(device,enumerator,DXGI_FORMAT_NV12,&flags);
    if(flags!=3) return __LINE__;
    D3D11_1DDI_VIDEO_PROCESSOR_RATE_CONVERSION_CAPS rate;
    memset(&rate,0xff,sizeof(rate));
    moved.pfnGetVideoProcessorRateConversionCaps(device,enumerator,0,&rate);
    if(rate.PastFrames || rate.FutureFrames || rate.CustomRateCount || rate.ConversionCaps) return __LINE__;
    vp_processor state;
    D3D11_1DDI_HVIDEOPROCESSOR proc={&state};
    D3D11_1DDIARG_CREATEVIDEOPROCESSOR create={enumerator,0};
    if(moved.pfnCalcPrivateVideoProcessorSize(device,&create)!=sizeof(state) ||
        FAILED(moved.pfnCreateVideoProcessor(device,&create,proc,(D3D11_1DDI_HRTVIDEOPROCESSOR){0}))) return __LINE__;
    if(vp_test_blt(&moved,device,enumerator,proc)) return __LINE__;
    moved.pfnDestroyVideoProcessor(device,proc);
    moved.pfnDestroyVideoProcessorEnum(device,enumerator);
    if (SUCCEEDED(moved.pfnCreateVideoDecoder(device, NULL, (D3D11_1DDI_HDECODE){0},
            (D3D11_1DDI_HRTDECODE){0}))) return __LINE__;
    return 0;
}
