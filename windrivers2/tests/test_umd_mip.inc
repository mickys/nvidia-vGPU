/* SPDX-License-Identifier: MIT */
static void *mip_test_mapping;
static unsigned mip_test_locks,mip_test_unlocks;
static BOOL mip_test_read_write;
static HRESULT APIENTRY mip_lock_test(HANDLE h,D3DDDICB_LOCK *lock)
{
    (void)h;assert(lock->hAllocation==991 && lock->Flags.LockEntire && !lock->Flags.ReadOnly &&
        lock->Flags.WriteOnly==!mip_test_read_write);
    mip_test_locks++;lock->pData=mip_test_mapping;return S_OK;
}
static HRESULT APIENTRY mip_unlock_test(HANDLE h,const D3DDDICB_UNLOCK *unlock)
{
    (void)h;assert(unlock->NumAllocations==1 && unlock->phAllocations[0]==991);
    mip_test_unlocks++;return S_OK;
}
static HRESULT APIENTRY mip_allocate_test(HANDLE h, D3DDDICB_ALLOCATE *a)
{
    (void)h;
    assert(a->NumAllocations==1 && a->pAllocationInfo2);
    D3DDDI_ALLOCATIONINFO2 *info=a->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc=info->pPrivateDriverData;
    struct osvgpu_mip_layout layout;
    assert(desc->flags==(OSVGPU_UMD_RESOURCE_TILED_MIPS|(3u<<8)));
    assert(!osvgpu_mip_layout_from_resource(desc->format,desc->width,desc->height,desc->pitch,
        desc->allocation_bytes,desc->flags,&layout));
    assert(desc->allocation_bytes==4096 && desc->user_address==(UINT64)(ULONG_PTR)info->pSystemMem);
    for(UINT mip=0;mip<3;++mip) for(UINT y=0;y<layout.levels[mip].height;++y)
        for(UINT x=0;x<layout.levels[mip].width;++x) {
            uint32_t offset,value;
            assert(!osvgpu_mip_texel_offset(&layout,mip,x,y,&offset));
            memcpy(&value,(BYTE *)info->pSystemMem+offset,4);
            assert(value==(0xff000000u|(mip<<16)|(y<<8)|x));
        }
    info->hAllocation=991;return S_OK;
}
static void test_mip_resource_creation(void)
{
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};cb.pfnAllocateCb=mip_allocate_test;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;
    D3D10DDI_MIPINFO mip[3]={{0}};
    D3D10_DDIARG_SUBRESOURCE_UP initial[3]={{0}};
    uint32_t pixels[3][2][8];
    for(UINT i=0;i<3;++i) {
        mip[i].TexelWidth=4u>>i;mip[i].TexelHeight=i?1:2;mip[i].TexelDepth=1;
        initial[i].pSysMem=pixels[i];initial[i].SysMemPitch=32;
        for(UINT y=0;y<2;++y)for(UINT x=0;x<8;++x)pixels[i][y][x]=0xff000000u|(i<<16)|(y<<8)|x;
    }
    D3D10DDIARG_CREATERESOURCE args={0};
    args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;args.Usage=D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;args.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    args.MipLevels=3;args.ArraySize=1;args.SampleDesc.Count=1;
    args.pMipInfoList=mip;args.pInitialDataUP=initial;
    assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    osvgpu_umd_resource resource={0};D3D10DDI_HRESOURCE rh={&resource};D3D10DDI_HRTRESOURCE rt={0};
    osvgpu_create_resource(dh,&args,rh,rt);
    assert(resource.allocated && resource.allocation==991);
    D3D10DDIARG_CREATESHADERRESOURCEVIEW view={0};view.hDrvResource=rh;
    view.Format=args.Format;view.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    view.Tex2D.ArraySize=1;view.Tex2D.MostDetailedMip=1;view.Tex2D.MipLevels=2;
    assert(osvgpu_calc_srv(dh,&view)==sizeof(osvgpu_umd_srv));
    osvgpu_umd_srv srv={0};D3D10DDI_HSHADERRESOURCEVIEW sh={&srv};D3D10DDI_HRTSHADERRESOURCEVIEW sr={0};
    osvgpu_create_srv(dh,&view,sh,sr);assert(srv.first_mip==1 && srv.mip_count==2);
    osvgpu_destroy_srv(dh,sh);assert(!d.srv_list);
    view.Tex2D.MipLevels=3;assert(osvgpu_calc_srv(dh,&view)==(SIZE_T)-1);
    view.Tex2D.MostDetailedMip=UINT_MAX;assert(osvgpu_calc_srv(dh,&view)==(SIZE_T)-1);
    cb.pfnLockCb=mip_lock_test;cb.pfnUnlockCb=mip_unlock_test;
    mip_test_mapping=resource.pixels;
    BYTE snapshot[4096];memcpy(snapshot,resource.pixels,sizeof(snapshot));
    uint32_t replacement=0x12345678;
    D3D10_DDI_BOX box={1,0,0,2,1,1};
    osvgpu_update_buffer(dh,rh,1,&box,&replacement,4,0);
    assert(d.last_error==S_OK && mip_test_locks==1 && mip_test_unlocks==1);
    /* Mip1 starts at512; its second texel is at516, independent of helper. */
    memcpy(snapshot+516,&replacement,4);
    assert(!memcmp(snapshot,resource.pixels,sizeof(snapshot)));
    osvgpu_update_buffer(dh,rh,3,NULL,&replacement,4,0);
    assert(FAILED(d.last_error) && mip_test_locks==1);
    box.right=3;osvgpu_update_buffer(dh,rh,1,&box,&replacement,4,0);
    assert(FAILED(d.last_error) && mip_test_locks==1);
    mip_test_mapping=NULL;box.right=2;
    osvgpu_update_buffer(dh,rh,1,&box,&replacement,4,0);
    assert(d.last_error==E_FAIL && mip_test_locks==2 && mip_test_unlocks==2);
    args.BindFlags |= D3D10_DDI_BIND_RENDER_TARGET;
    args.MiscFlags = D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP;
    assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    args.BindFlags &= ~D3D10_DDI_BIND_RENDER_TARGET;
    args.MiscFlags = 0;

    /* Narrow the view to levels one and two. Generation must leave the
     * leading levels and allocation padding untouched. */
    resource.auto_mips = TRUE;
    srv = (osvgpu_umd_srv){.device=&d,.resource=&resource,.first_mip=1,.mip_count=2};
    mip_test_mapping = resource.pixels;
    mip_test_read_write = TRUE;
    memcpy(snapshot,resource.pixels,sizeof(snapshot));
    const uint32_t endpoints[] = {0xff000000,0xffffffff}, expected = 0xff808080;
    memcpy((BYTE *)resource.pixels+512,endpoints,sizeof(endpoints));
    memcpy(snapshot+512,endpoints,sizeof(endpoints));
    struct osvgpu_mip_layout layout;
    uint32_t last;
    assert(!osvgpu_mip_layout_from_resource(resource.desc.format,resource.desc.width,resource.desc.height,
        resource.desc.pitch,resource.desc.allocation_bytes,resource.desc.flags,&layout));
    assert(!osvgpu_mip_texel_offset(&layout,2,0,0,&last));
    memcpy(snapshot+last,&expected,4);
    osvgpu_gen_mips(dh,sh);
    assert(d.last_error==S_OK && mip_test_locks==3 && mip_test_unlocks==3);
    assert(!memcmp(snapshot,resource.pixels,sizeof(snapshot)));
    mip_test_read_write = FALSE;
    VirtualFree(resource.pixels,0,MEM_RELEASE);
    mip[1].TexelWidth=3;assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);mip[1].TexelWidth=2;
    /* Level 0 has two rows; a pitch shorter than a row is taken (card #249). */
    initial[0].SysMemPitch=15;assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));initial[0].SysMemPitch=32;
    args.BindFlags|=D3D10_DDI_BIND_RENDER_TARGET;assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
}

/* One row with pitch 0 on the levels of a block-linear mip chain (card #165). */
static void test_one_row_mip_updates(void)
{
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_color_mip_layout_make(DXGI_FORMAT_R8G8B8A8_UNORM,8,4,4,&layout));
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};cb.pfnLockCb=mip_lock_test;cb.pfnUnlockCb=mip_unlock_test;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;
    static BYTE pages[4096],expected[4096];
    assert(layout.bytes<=sizeof(pages));
    osvgpu_umd_resource r={.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,.device=&d,.allocated=TRUE,
        .allocation=991,.usage=D3D10_DDI_USAGE_DEFAULT,
        .desc={.width=8,.height=4,.pitch=layout.levels[0].row_bytes,
            .format=DXGI_FORMAT_R8G8B8A8_UNORM,.allocation_bytes=sizeof(pages),
            .flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(4u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT)}};
    D3D10DDI_HRESOURCE rh={&r};
    mip_test_mapping=pages;mip_test_locks=mip_test_unlocks=0;
    const uint32_t source[8]={0x11111111,0x22222222,0x33333333,0x44444444,
        0x55555555,0x66666666,0x77777777,0x88888888};
    const D3D10_DDI_BOX part={1,1,0,4,2,1},top_row={0,3,0,8,4,1};
    const struct { UINT mip; const D3D10_DDI_BOX *box; UINT x,y,width,pitch; } rows[]={
        {3,NULL,0,0,1,0},{2,NULL,0,0,2,0},{1,&part,1,1,3,0},{0,&top_row,0,3,8,0},{2,NULL,0,0,2,1},
    };
    for(unsigned c=0;c<ARRAYSIZE(rows);++c){
        memset(pages,0xa5,sizeof(pages));memset(expected,0xa5,sizeof(expected));
        for(UINT x=0;x<rows[c].width;++x){
            uint32_t offset;
            assert(!osvgpu_mip_texel_offset(&layout,rows[c].mip,rows[c].x+x,rows[c].y,&offset));
            memcpy(expected+offset,&source[x],4);
        }
        osvgpu_update_buffer(dh,rh,rows[c].mip,rows[c].box,source,rows[c].pitch,0);
        assert(d.last_error==S_OK && mip_test_locks==c+1 && mip_test_unlocks==c+1);
        assert(!memcmp(pages,expected,sizeof(pages)));
    }
    /* Two rows take any pitch, one shorter than a row or zero among them: row
     * y is read y times the pitch after the first (card #276). Level 1 is 4 by
     * 2 texels, 16 bytes a row. */
    const D3D10_DDI_BOX two={0,0,0,4,2,1};
    const struct { const D3D10_DDI_BOX *box; UINT pitch; } short_rows[]={
        {&two,0},{&two,15},{NULL,1},
    };
    for(unsigned c=0;c<ARRAYSIZE(short_rows);++c){
        memset(pages,0xa5,sizeof(pages));memset(expected,0xa5,sizeof(expected));
        for(UINT y=0;y<2;++y)for(UINT x=0;x<4;++x){
            uint32_t offset;
            assert(!osvgpu_mip_texel_offset(&layout,1,x,y,&offset));
            memcpy(expected+offset,(const BYTE *)source+y*short_rows[c].pitch+x*4,4);
        }
        d.last_error=E_FAIL;
        osvgpu_update_buffer(dh,rh,1,short_rows[c].box,source,short_rows[c].pitch,0);
        assert(d.last_error==S_OK && !memcmp(pages,expected,sizeof(pages)));
    }
    assert(mip_test_locks==ARRAYSIZE(rows)+ARRAYSIZE(short_rows) &&
        mip_test_unlocks==ARRAYSIZE(rows)+ARRAYSIZE(short_rows));
}
/* Creation data with one row (card #173): the runtime hands a 1D texture's
 * SysMemPitch of 0 to the driver, and the pitch of a single row is never used.
 * With two rows it is used, whatever it is (card #249). */
static void test_one_row_creation_data(void)
{
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    static float texels[16*2*4];
    D3D10DDI_MIPINFO mip={.TexelWidth=16,.TexelHeight=1,.TexelDepth=1};
    D3D10_DDIARG_SUBRESOURCE_UP initial={texels,0,0};
    D3D10DDIARG_CREATERESOURCE args={
        .pMipInfoList=&mip,.pInitialDataUP=&initial,
        .ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D,.Usage=D3D10_DDI_USAGE_DEFAULT,
        .BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,.Format=DXGI_FORMAT_R32G32B32A32_FLOAT,
        .SampleDesc={1,0},.MipLevels=1,.ArraySize=1};
    const UINT one_row[]={0,4,256};
    for(unsigned dimension=0;dimension<2;++dimension){
        args.ResourceDimension=dimension?D3D10DDIRESOURCE_TEXTURE2D:D3D10DDIRESOURCE_TEXTURE1D;
        for(unsigned c=0;c<ARRAYSIZE(one_row);++c){
            initial.SysMemPitch=one_row[c];
            assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        }
    }
    initial.pSysMem=NULL;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    initial.pSysMem=texels;
    mip.TexelHeight=2;
    const UINT two_rows[]={0,255,256};
    for(unsigned c=0;c<ARRAYSIZE(two_rows);++c){
        initial.SysMemPitch=two_rows[c];
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    }
    puts("one-row creation data: the pitch is ignored; two rows take any pitch PASS");
}

/* Every creation route that takes initial data (cards #173, #249): any pitch is
 * taken, and row y, or row of blocks y, gets the bytes that start y times the
 * pitch after the first. Each route is created three times: with the one-row
 * subresources at pitch 0 and the others at a pitch wider than the row, one byte
 * shorter than it, and 0. Missing data is still refused. */
static const void *one_row_uploaded;
static HRESULT APIENTRY one_row_allocate(HANDLE h, D3DDDICB_ALLOCATE *a)
{
    (void)h;
    assert(a->NumAllocations==1 && a->pAllocationInfo2);
    one_row_uploaded=a->pAllocationInfo2->pSystemMem;
    a->pAllocationInfo2->hAllocation=993;
    return S_OK;
}

enum one_row_route { ONE_ROW_SINGLE, ONE_ROW_LINEAR, ONE_ROW_TILED, ONE_ROW_BC,
    ONE_ROW_TILED_BC };

static void test_one_row_creation_routes(void)
{
    static const struct {
        const char *name;
        DXGI_FORMAT format;
        UINT width, height, mips, slices;
        D3D10_DDI_RESOURCE_USAGE usage;
        UINT features;
        enum one_row_route route;
        UINT bind;
    } cases[] = {
        {"A8 64x1", DXGI_FORMAT_A8_UNORM, 64,1,1,1, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_SINGLE, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"R8 64x1", DXGI_FORMAT_R8_UNORM, 64,1,1,1, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_SINGLE, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"A8 64x1 staging", DXGI_FORMAT_A8_UNORM, 64,1,1,1, D3D10_DDI_USAGE_STAGING, 0, ONE_ROW_SINGLE, 0},
        {"RGBA8 64x1", DXGI_FORMAT_R8G8B8A8_UNORM, 64,1,1,1, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_SINGLE, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"RGBA8 64x1 immutable", DXGI_FORMAT_R8G8B8A8_UNORM, 64,1,1,1, D3D10_DDI_USAGE_IMMUTABLE, 0, ONE_ROW_SINGLE, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"RGBA8 64x1 staging", DXGI_FORMAT_R8G8B8A8_UNORM, 64,1,1,1, D3D10_DDI_USAGE_STAGING, 0, ONE_ROW_SINGLE, 0},
        /* Two rows on the single-level route: its pitch is used. */
        {"A8 8x2", DXGI_FORMAT_A8_UNORM, 8,2,1,1, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_SINGLE, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"RGBA8 8x2 staging", DXGI_FORMAT_R8G8B8A8_UNORM, 8,2,1,1, D3D10_DDI_USAGE_STAGING, 0, ONE_ROW_SINGLE, 0},
        {"RGBA8 8x4, 4 mips", DXGI_FORMAT_R8G8B8A8_UNORM, 8,4,4,1, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_TILED, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"RGBA8 8x4, 4 mips, staging", DXGI_FORMAT_R8G8B8A8_UNORM, 8,4,4,1, D3D10_DDI_USAGE_STAGING, 0, ONE_ROW_LINEAR, 0},
        {"RGBA8 16x1, 2 layers", DXGI_FORMAT_R8G8B8A8_UNORM, 16,1,1,2, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_LINEAR, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"RGBA8 8x2, 3 mips, 2 layers, tiled", DXGI_FORMAT_R8G8B8A8_UNORM, 8,2,3,2, D3D10_DDI_USAGE_DEFAULT,
            OSVGPU_UMD_FEATURE_TILED_ARRAY, ONE_ROW_TILED, D3D10_DDI_BIND_SHADER_RESOURCE},
        /* No bind flags: default builds give a BC3 mip chain block-linear
         * storage, with no sample switch (the miniport reports TILED_BC3). */
        {"BC3 32x8, 4 mips, no bind, tiled", DXGI_FORMAT_BC3_UNORM, 32,8,4,1, D3D10_DDI_USAGE_DEFAULT,
            OSVGPU_UMD_FEATURE_TILED_BC3|OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE, ONE_ROW_TILED_BC, 0},
        {"BC1 sRGB 64x4", DXGI_FORMAT_BC1_UNORM_SRGB, 64,4,1,1, D3D10_DDI_USAGE_DEFAULT,
            OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE, ONE_ROW_BC, D3D10_DDI_BIND_SHADER_RESOURCE},
        {"BC1 sRGB 32x8, 4 mips", DXGI_FORMAT_BC1_UNORM_SRGB, 32,8,4,1, D3D10_DDI_USAGE_DEFAULT,
            OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE, ONE_ROW_BC, D3D10_DDI_BIND_SHADER_RESOURCE},
        /* Card #259: IMMUTABLE BC1_UNORM takes the typed route like DEFAULT.
         * The default row runs first, so a run without the change still shows
         * it admitted before it stops at the immutable row. */
        {"BC1 16x4 default", DXGI_FORMAT_BC1_UNORM, 16,4,1,1, D3D10_DDI_USAGE_DEFAULT,
            OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE|OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE, ONE_ROW_BC,
            D3D10_DDI_BIND_SHADER_RESOURCE},
        {"BC1 16x4 immutable", DXGI_FORMAT_BC1_UNORM, 16,4,1,1, D3D10_DDI_USAGE_IMMUTABLE,
            OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE|OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE, ONE_ROW_BC,
            D3D10_DDI_BIND_SHADER_RESOURCE},
        {"RGBA32F 1D 16", DXGI_FORMAT_R32G32B32A32_FLOAT, 16,1,1,1, D3D10_DDI_USAGE_DEFAULT, 0, ONE_ROW_SINGLE, D3D10_DDI_BIND_SHADER_RESOURCE},
    };
    static BYTE source[16][2048];
    unsigned checked=0;
    enum { WIDER_PITCH, SHORT_PITCH, ZERO_PITCH, PITCH_FORMS };
    for(unsigned form=0;form<PITCH_FORMS;++form)
    for(unsigned c=0;c<ARRAYSIZE(cases);++c){
        osvgpu_umd_adapter adapter={0};
        adapter.adapter_info.features=cases[c].features;
        osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
        D3DDDI_DEVICECALLBACKS cb={0};cb.pfnAllocateCb=one_row_allocate;
        d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;d.adapter=&adapter;
        const BOOL tiled_bc=cases[c].route==ONE_ROW_TILED_BC;
        const BOOL bc=cases[c].route==ONE_ROW_BC||tiled_bc;
        const UINT unit=bc?(cases[c].format==DXGI_FORMAT_BC3_UNORM?16u:8u):cases[c].format==DXGI_FORMAT_R32G32B32A32_FLOAT?16u:
            cases[c].format==DXGI_FORMAT_A8_UNORM||cases[c].format==DXGI_FORMAT_R8_UNORM?1u:4u;
        const UINT subresources=cases[c].mips*cases[c].slices;
        D3D10DDI_MIPINFO mips[4]={{0}};
        D3D10_DDIARG_SUBRESOURCE_UP initial[8]={{0}};
        UINT rows[8],row_bytes[8],pitch[8];
        assert(cases[c].mips<=4 && subresources<=8);
        for(UINT mip=0;mip<cases[c].mips;++mip){
            const UINT w=cases[c].width>>mip?cases[c].width>>mip:1;
            const UINT h=cases[c].height>>mip?cases[c].height>>mip:1;
            mips[mip].TexelWidth=w;mips[mip].TexelHeight=h;mips[mip].TexelDepth=1;
        }
        for(UINT sub=0;sub<subresources;++sub){
            const D3D10DDI_MIPINFO *m=&mips[sub%cases[c].mips];
            row_bytes[sub]=(bc?(m->TexelWidth+3u)/4u:m->TexelWidth)*unit;
            rows[sub]=bc?(m->TexelHeight+3u)/4u:m->TexelHeight;
            /* One row: pitch 0. More rows: as the form says. */
            pitch[sub]=rows[sub]==1||form==ZERO_PITCH?0:
                form==SHORT_PITCH?row_bytes[sub]-1u:row_bytes[sub]+16u;
            assert((rows[sub]-1u)*pitch[sub]+row_bytes[sub]<=sizeof(source[0]));
            for(UINT i=0;i<sizeof(source[0]);++i)source[sub][i]=(BYTE)(1u+c*17u+sub*43u+i*7u+i/251u);
            initial[sub].pSysMem=source[sub];initial[sub].SysMemPitch=pitch[sub];
        }
        D3D10DDIARG_CREATERESOURCE args={0};
        args.pMipInfoList=mips;args.pInitialDataUP=initial;
        args.ResourceDimension=cases[c].format==DXGI_FORMAT_R32G32B32A32_FLOAT?
            D3D10DDIRESOURCE_TEXTURE1D:D3D10DDIRESOURCE_TEXTURE2D;
        args.Usage=cases[c].usage;args.Format=cases[c].format;
        args.BindFlags=cases[c].bind;
        args.MapFlags=cases[c].usage==D3D10_DDI_USAGE_STAGING?D3D10_DDI_CPU_ACCESS_READ:0;
        args.MipLevels=cases[c].mips;args.ArraySize=cases[c].slices;args.SampleDesc.Count=1;
        if(osvgpu_calc_private_resource_size(dh,&args)!=sizeof(osvgpu_umd_resource)){
            fprintf(stderr,"one-row creation refused: %s\n",cases[c].name);
            assert(0);
        }
        for(UINT sub=0;sub<subresources;++sub){
            const UINT short_pitches[]={0,row_bytes[sub]-1u};
            for(unsigned k=0;k<2;++k){
                initial[sub].SysMemPitch=short_pitches[k];
                if(osvgpu_calc_private_resource_size(dh,&args)!=sizeof(osvgpu_umd_resource)){
                    fprintf(stderr,"one-row creation: %s, subresource %u (%u rows), pitch %u: refused\n",
                        cases[c].name,sub,rows[sub],short_pitches[k]);
                    assert(0);
                }
                ++checked;
            }
            initial[sub].SysMemPitch=pitch[sub];
            initial[sub].pSysMem=NULL;
            assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
            initial[sub].pSysMem=source[sub];
        }
        osvgpu_umd_resource r={0};D3D10DDI_HRESOURCE rh={&r};D3D10DDI_HRTRESOURCE rt={0};
        one_row_uploaded=NULL;
        osvgpu_create_resource(dh,&args,rh,rt);
        assert(r.allocated && r.allocation==993 && r.pixels && one_row_uploaded==r.pixels);
        const BYTE *pixels=r.pixels;
        struct osvgpu_mip_layout layout;
        const BOOL tiled=(r.desc.flags&OSVGPU_UMD_RESOURCE_TILED_MIPS)!=0;
        if(cases[c].route==ONE_ROW_TILED){
            assert(tiled && !r.linear_mip_count);
        }else if(cases[c].route==ONE_ROW_LINEAR){
            assert(!tiled && r.linear_mip_count==cases[c].mips);
            assert(osvgpu_linear_mip_layout(4,cases[c].width,cases[c].height,cases[c].mips,
                cases[c].slices,&layout));
        }else if(tiled_bc){
            assert((r.desc.flags&OSVGPU_UMD_RESOURCE_TILED_BC3) &&
                !(r.desc.flags&OSVGPU_UMD_RESOURCE_LINEAR_BC3) && !r.linear_mip_count);
            assert(!osvgpu_bc3_layout_make_storage(cases[c].width,cases[c].height,
                cases[c].mips,OSVGPU_UMD_RESOURCE_TILED_BC3,&layout));
        }else if(bc){
            assert(r.desc.flags&OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB);
            assert(!osvgpu_bc_layout_make_storage(cases[c].format,cases[c].width,cases[c].height,
                cases[c].mips,OSVGPU_UMD_RESOURCE_LINEAR_BC1_SRGB,&layout));
        }else assert(!tiled && !r.linear_mip_count);
        for(UINT sub=0;sub<subresources;++sub){
            const D3D10DDI_MIPINFO *m=&mips[sub%cases[c].mips];
            struct osvgpu_array_span span;
            if(cases[c].route==ONE_ROW_TILED){
                const UINT layers=cases[c].slices;
                if(layers>1)assert(!osvgpu_array_layout_from_resource(&r.desc,&layout));
                else assert(!osvgpu_mip_layout_from_resource(r.desc.format,r.desc.width,
                    r.desc.height,r.desc.pitch,r.desc.allocation_bytes,r.desc.flags,&layout));
                assert(!osvgpu_array_span_make(&layout,layers,r.desc.allocation_bytes,sub,&span));
            }
            for(UINT y=0;y<rows[sub];++y){
                const BYTE *from=source[sub]+(SIZE_T)y*pitch[sub];
                if(tiled_bc){
                    for(UINT x=0;x<row_bytes[sub]/unit;++x){
                        uint32_t offset;
                        assert(!osvgpu_bc_tiled_block_offset(&layout,unit,sub,x,y,&offset));
                        assert(!memcmp(pixels+offset,from+x*unit,unit));
                    }
                }else if(cases[c].route==ONE_ROW_TILED){
                    for(UINT x=0;x<m->TexelWidth;++x){
                        UINT offset;
                        assert(!osvgpu_array_texel_offset(&layout,&span,x,y,&offset));
                        assert(!memcmp(pixels+offset,from+x*4u,4));
                    }
                }else{
                    SIZE_T to=(SIZE_T)y*r.desc.pitch;
                    if(cases[c].route==ONE_ROW_LINEAR){
                        const struct osvgpu_mip_level *level=&layout.levels[sub%cases[c].mips];
                        to=(sub/cases[c].mips)*(SIZE_T)layout.bytes+level->offset+
                            (SIZE_T)y*level->row_bytes;
                    }else if(bc){
                        const struct osvgpu_mip_level *level=&layout.levels[sub];
                        to=level->offset+(SIZE_T)y*level->row_bytes;
                    }
                    assert(!memcmp(pixels+to,from,row_bytes[sub]));
                }
            }
        }
        VirtualFree(r.pixels,0,MEM_RELEASE);
    }
    printf("one-row creation routes: %u cases in %u pitch forms, %u short-pitch answers, uploaded bytes equal PASS\n",
        (unsigned)ARRAYSIZE(cases),(unsigned)PITCH_FORMS,checked);
}

/* IMMUTABLE BC1_UNORM (card #259): only the typed route takes it, and only
 * as BC1_UNORM; the other shapes of it stay refused. */
static void test_bc1_unorm_immutable_refusals(void)
{
    osvgpu_umd_adapter adapter={0};
    adapter.adapter_info.features=OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE|
        OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE;
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.adapter=&adapter;
    D3D10DDI_MIPINFO mips[2]={{0}};
    mips[0].TexelWidth=16;mips[0].TexelHeight=4;mips[0].TexelDepth=1;
    mips[1].TexelWidth=8;mips[1].TexelHeight=2;mips[1].TexelDepth=1;
    static BYTE bytes[128];
    D3D10_DDIARG_SUBRESOURCE_UP initial[2]={{0}};
    initial[0].pSysMem=bytes;initial[0].SysMemPitch=64;
    initial[1].pSysMem=bytes;initial[1].SysMemPitch=32;
    D3D10DDIARG_CREATERESOURCE args={0};
    args.pMipInfoList=mips;args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    args.Format=DXGI_FORMAT_BC1_UNORM;args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    args.Usage=D3D10_DDI_USAGE_IMMUTABLE;args.MipLevels=1;args.ArraySize=1;
    args.SampleDesc.Count=1;args.pInitialDataUP=initial;
    /* The unchanged arguments are admitted, DEFAULT and IMMUTABLE alike. */
    args.Usage=D3D10_DDI_USAGE_DEFAULT;
    assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    args.Usage=D3D10_DDI_USAGE_IMMUTABLE;
    assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    /* IMMUTABLE BC1_UNORM_SRGB stays refused. */
    args.Format=DXGI_FORMAT_BC1_UNORM_SRGB;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    args.Format=DXGI_FORMAT_BC1_UNORM;
    /* Without creation data IMMUTABLE has nothing to hold. */
    args.pInitialDataUP=NULL;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    args.pInitialDataUP=initial;
    /* IMMUTABLE maps nothing. */
    args.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    args.MapFlags=0;
    /* Only one level is covered so far. */
    args.MipLevels=2;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    args.MipLevels=1;
    /* The typed route binds the shader. */
    args.BindFlags=0;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    /* Without the sample feature the BC1_UNORM typed route stays refused. */
    adapter.adapter_info.features=OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE;
    assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
    puts("IMMUTABLE BC1_UNORM: default and immutable admitted; sRGB, no data, a map, two levels, no bind and no sample feature refused");
}

/* Card #309: what a build with the mip sample switches off (the default) does
 * with a three-level BC texture, with every storage and sample feature the
 * miniport can report advertised. The table is left out when
 * OSVGPU_INTERNAL_BC3_MIP_SAMPLE or OSVGPU_BC1_MIP_SAMPLE_BUILD is on. It does
 * not look at OSVGPU_INTERNAL_BC1_SRGB_MIP_SRV. */
static void test_bc_mip_creation_defaults(void)
{
#if !OSVGPU_INTERNAL_BC3_MIP_SAMPLE && !OSVGPU_BC1_MIP_SAMPLE_BUILD
    osvgpu_umd_adapter adapter={0};
    adapter.adapter_info.features=OSVGPU_UMD_FEATURE_BC3_SAMPLE|OSVGPU_UMD_FEATURE_TILED_BC3|
        OSVGPU_UMD_FEATURE_BC3_MIP_SAMPLE|OSVGPU_UMD_FEATURE_BC1_SRGB_STORAGE|
        OSVGPU_UMD_FEATURE_BC1_SRGB_SAMPLE|OSVGPU_UMD_FEATURE_TILED_BC1_SRGB|
        OSVGPU_UMD_FEATURE_BC3_SRGB_STORAGE;
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.adapter=&adapter;
    static const struct { DXGI_FORMAT format; const char *name; UINT block;
        /* Admitted: shader resource with data, DEFAULT; the same, IMMUTABLE;
         * no bind flags, DEFAULT; STAGING, mapped for reading, with data. */
        BOOL admitted[4]; } formats[]={
        {DXGI_FORMAT_BC1_UNORM,"BC1_UNORM",8,{FALSE,FALSE,FALSE,FALSE}},
        {DXGI_FORMAT_BC1_UNORM_SRGB,"BC1_UNORM_SRGB",8,{TRUE,FALSE,TRUE,TRUE}},
        {DXGI_FORMAT_BC3_UNORM,"BC3_UNORM",16,{FALSE,FALSE,TRUE,TRUE}},
        {DXGI_FORMAT_BC3_UNORM_SRGB,"BC3_UNORM_SRGB",16,{FALSE,FALSE,FALSE,FALSE}},
    };
    static BYTE bytes[256];
    for(UINT f=0;f<ARRAYSIZE(formats);++f){
        D3D10DDI_MIPINFO mips[3]={{0}};
        D3D10_DDIARG_SUBRESOURCE_UP initial[3]={{0}};
        for(UINT m=0;m<3;++m){
            mips[m].TexelWidth=16u>>m;mips[m].TexelHeight=8u>>m;mips[m].TexelDepth=1;
            initial[m].pSysMem=bytes;initial[m].SysMemPitch=((16u>>m)+3u)/4u*formats[f].block;
        }
        for(UINT shape=0;shape<4;++shape){
            D3D10DDIARG_CREATERESOURCE args={0};
            args.pMipInfoList=mips;args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
            args.Format=formats[f].format;args.MipLevels=3;args.ArraySize=1;
            args.SampleDesc.Count=1;args.pInitialDataUP=initial;
            args.BindFlags=shape>=2?0:D3D10_DDI_BIND_SHADER_RESOURCE;
            args.Usage=shape==1?D3D10_DDI_USAGE_IMMUTABLE:
                shape==3?D3D10_DDI_USAGE_STAGING:D3D10_DDI_USAGE_DEFAULT;
            args.MapFlags=shape==3?D3D10_DDI_CPU_ACCESS_READ:0;
            const BOOL admitted=
                osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource);
            if(admitted!=formats[f].admitted[shape]){
                fprintf(stderr,"BC mip creation: %s shape %u admitted=%d\n",formats[f].name,
                    shape,admitted);
                assert(0);
            }
        }
    }
    puts("BC mip creation with the mip switches off: of three-level textures, a shader-resource "
        "binding is admitted only for BC1_UNORM_SRGB (DEFAULT, with data)");
#endif
}

/* A 1D staging texture (card #218): created with or without creation data,
 * filled from a sampled 1D texture by a resource copy and by a boxed region copy,
 * and read through Map. 17 texels give a row longer than one pitch unit. Other
 * staging shapes of a 1D texture are still refused. */
static BYTE *staging_1d_pages[8];
static UINT staging_1d_allocations, staging_1d_locks, staging_1d_unlocks;
static HRESULT APIENTRY staging_1d_allocate(HANDLE h, D3DDDICB_ALLOCATE *a)
{
    (void)h;
    assert(a->NumAllocations==1 && a->pAllocationInfo2 && a->pAllocationInfo2->pSystemMem);
    assert(staging_1d_allocations+1<ARRAYSIZE(staging_1d_pages));
    staging_1d_pages[++staging_1d_allocations]=(BYTE*)a->pAllocationInfo2->pSystemMem;
    a->pAllocationInfo2->hAllocation=700+staging_1d_allocations;
    return S_OK;
}
static HRESULT APIENTRY staging_1d_lock(HANDLE h, D3DDDICB_LOCK *lock)
{
    (void)h;
    assert(lock->hAllocation>700 && lock->hAllocation<=700+staging_1d_allocations);
    lock->pData=staging_1d_pages[lock->hAllocation-700];
    ++staging_1d_locks;
    return S_OK;
}
static HRESULT APIENTRY staging_1d_unlock(HANDLE h, const D3DDDICB_UNLOCK *unlock)
{
    (void)h;
    staging_1d_unlocks+=unlock->NumAllocations;
    return S_OK;
}

static void test_staging_1d(void)
{
    enum { WIDTH=17, ROW=WIDTH*16 };
    osvgpu_umd_adapter adapter={0};
    adapter.adapter_info.features=OSVGPU_UMD_FEATURE_TILED_RGBA32_1D;
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};
    cb.pfnAllocateCb=staging_1d_allocate;cb.pfnLockCb=staging_1d_lock;cb.pfnUnlockCb=staging_1d_unlock;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;d.adapter=&adapter;
    staging_1d_allocations=staging_1d_locks=staging_1d_unlocks=0;
    static BYTE texels[ROW];
    for(UINT i=0;i<ROW;++i)texels[i]=(BYTE)(i*7u+i/251u+3u);
    D3D10DDI_MIPINFO mip={.TexelWidth=WIDTH,.TexelHeight=1,.TexelDepth=1};
    D3D10_DDIARG_SUBRESOURCE_UP initial={texels,0,0};
    const D3D10DDIARG_CREATERESOURCE staging={
        .pMipInfoList=&mip,.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D,
        .Usage=D3D10_DDI_USAGE_STAGING,.MapFlags=D3D10_DDI_CPU_ACCESS_READ,
        .Format=DXGI_FORMAT_R32G32B32A32_FLOAT,.SampleDesc={1,0},.MipLevels=1,.ArraySize=1};

    D3D10DDIARG_CREATERESOURCE args=staging;
    const UINT access[]={D3D10_DDI_CPU_ACCESS_READ,D3D10_DDI_CPU_ACCESS_WRITE,
        D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE};
    for(unsigned a=0;a<ARRAYSIZE(access);++a){
        args.MapFlags=access[a];
        args.pInitialDataUP=NULL;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        args.pInitialDataUP=&initial;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    }
#define REFUSED(change) do{args=staging;change;             assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);}while(0)
    DXGI_DDI_PRIMARY_DESC primary={0};
    D3D10_DDIARG_SUBRESOURCE_UP empty={NULL,0,0};
    REFUSED(args.MapFlags=0);
    REFUSED(args.MapFlags|=0x40000000u);
    REFUSED(args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE);
    REFUSED(args.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED);
    REFUSED(args.pPrimaryDesc=&primary);
    REFUSED(args.MipLevels=2);
    REFUSED(args.ArraySize=2);
    REFUSED(args.SampleDesc.Count=4);
    REFUSED(args.pInitialDataUP=&empty);
    /* Nor a sampled 1D texture without data, or one the CPU may map. */
    REFUSED((args.Usage=D3D10_DDI_USAGE_DEFAULT,args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,args.MapFlags=0));
    REFUSED((args.Usage=D3D10_DDI_USAGE_DEFAULT,args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,args.pInitialDataUP=&initial));
    mip.TexelHeight=2;REFUSED((void)0);mip.TexelHeight=1;
    mip.TexelWidth=0;REFUSED((void)0);
    mip.TexelWidth=OSVGPU_UMD_MAX_TEXTURE_DIMENSION+1u;REFUSED((void)0);mip.TexelWidth=WIDTH;
#undef REFUSED

    osvgpu_umd_resource source={0},whole={0},part={0},filled={0};
    D3D10DDI_HRESOURCE source_h={&source},whole_h={&whole},part_h={&part},filled_h={&filled};
    const D3D10DDI_HRTRESOURCE rt={0};
    args=staging;args.Usage=D3D10_DDI_USAGE_DEFAULT;args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    args.MapFlags=0;args.pInitialDataUP=&initial;
    osvgpu_create_resource(dh,&args,source_h,rt);
    args=staging;
    osvgpu_create_resource(dh,&args,whole_h,rt);
    osvgpu_create_resource(dh,&args,part_h,rt);
    args.pInitialDataUP=&initial;
    osvgpu_create_resource(dh,&args,filled_h,rt);
    assert(source.allocated && whole.allocated && part.allocated && filled.allocated);
    assert(whole.texture_1d && !whole.desc.flags && whole.desc.pitch==512 &&
        whole.desc.allocation_bytes==4096 && whole.desc.format==OSVGPU_DXGI_FORMAT_RGBA32_FLOAT);
    /* Only the sampled one may be block-linear. */
    assert(!!(source.desc.flags&OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D)==!!OSVGPU_INTERNAL_TILED_RGBA32_1D);
    static const BYTE zeros[4096];
    const BYTE *w=whole.pixels,*p=part.pixels;
    assert(!memcmp(w,zeros,sizeof(zeros)) && !memcmp(p,zeros,sizeof(zeros)));
    assert(!memcmp(filled.pixels,texels,ROW));

    osvgpu_copy_resource(dh,whole_h,source_h);
    assert(d.last_error==S_OK && !memcmp(w,texels,ROW) && !memcmp(w+ROW,zeros,sizeof(zeros)-ROW));
    /* Texels 4..11 of the source to texels 2..9. */
    const D3D10_DDI_BOX box={4,0,0,12,1,1};
    osvgpu_copy_region(dh,part_h,0,2,0,0,source_h,0,&box);
    assert(d.last_error==S_OK && !memcmp(p,zeros,32) && !memcmp(p+32,texels+64,128) &&
        !memcmp(p+160,zeros,sizeof(zeros)-160));

    D3D10DDI_MAPPED_SUBRESOURCE mapped={0};
    osvgpu_resource_map(dh,whole_h,0,D3D10_DDI_MAP_READ,0,&mapped);
    assert(d.last_error==S_OK && mapped.pData==w && mapped.RowPitch==512);
    assert(!memcmp(mapped.pData,texels,ROW));
    osvgpu_resource_unmap(dh,whole_h,0);
    assert(d.last_error==S_OK && !whole.mapped);
    osvgpu_resource_map(dh,whole_h,0,D3D10_DDI_MAP_WRITE,0,&mapped);
    assert(d.last_error==E_INVALIDARG && !mapped.pData);
    assert(staging_1d_locks && staging_1d_locks==staging_1d_unlocks);
    VirtualFree(source.pixels,0,MEM_RELEASE);VirtualFree(whole.pixels,0,MEM_RELEASE);
    VirtualFree(part.pixels,0,MEM_RELEASE);VirtualFree(filled.pixels,0,MEM_RELEASE);
    puts("1D staging texture: created with and without data, copied to and mapped, other shapes refused PASS");
}

/* A8 and R8 mip chains (card #248): a sampled one (default or immutable, shader
 * resource only) is block-linear, a staging one is linear with one byte a
 * texel. Creation data, copies sampled to staging and staging to staging, and
 * Map of every level; arrays, targets and generated mips stay refused. The
 * copies take the lock path: the fixture leaves direct_upload off. */
static void test_byte_mip_chains(void)
{
    /* Wide enough that a four-byte pitch differs from a one-byte one. */
    enum { WIDTH=300, HEIGHT=12, LEVELS=9, PADDING=3 };
    static BYTE source[LEVELS][(WIDTH+PADDING)*HEIGHT];
    const DXGI_FORMAT formats[]={DXGI_FORMAT_A8_UNORM,DXGI_FORMAT_R8_UNORM};
    for(unsigned f=0;f<2;++f){
        osvgpu_umd_adapter adapter={0};
        osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
        D3DDDI_DEVICECALLBACKS cb={0};
        cb.pfnAllocateCb=staging_1d_allocate;cb.pfnLockCb=staging_1d_lock;cb.pfnUnlockCb=staging_1d_unlock;
        d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;d.adapter=&adapter;
        staging_1d_allocations=staging_1d_locks=staging_1d_unlocks=0;
        D3D10DDI_MIPINFO mips[LEVELS]={{0}};
        D3D10_DDIARG_SUBRESOURCE_UP initial[LEVELS]={{0}};
        for(UINT mip=0;mip<LEVELS;++mip){
            mips[mip].TexelWidth=WIDTH>>mip?WIDTH>>mip:1;
            mips[mip].TexelHeight=HEIGHT>>mip?HEIGHT>>mip:1;
            mips[mip].TexelDepth=1;
            for(UINT i=0;i<sizeof(source[0]);++i)source[mip][i]=(BYTE)(f*101u+mip*47u+i*13u+i/241u+1u);
            initial[mip].pSysMem=source[mip];
            initial[mip].SysMemPitch=mips[mip].TexelWidth+PADDING;
        }
        const D3D10DDIARG_CREATERESOURCE sampled={
            .pMipInfoList=mips,.pInitialDataUP=initial,.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D,
            .Usage=D3D10_DDI_USAGE_DEFAULT,.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,
            .Format=formats[f],.SampleDesc={1,0},.MipLevels=LEVELS,.ArraySize=1};
        D3D10DDIARG_CREATERESOURCE staging=sampled;
        staging.Usage=D3D10_DDI_USAGE_STAGING;staging.BindFlags=0;
        staging.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
        D3D10DDIARG_CREATERESOURCE args=sampled;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        args.pInitialDataUP=NULL;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        args=sampled;args.Usage=D3D10_DDI_USAGE_IMMUTABLE;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        args.pInitialDataUP=NULL;
        assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);
        args=staging;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        args.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE;args.pInitialDataUP=NULL;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
#define BYTE_REFUSED(base,change) do{args=base;change;            if(osvgpu_calc_private_resource_size(dh,&args)!=(SIZE_T)-1){            fprintf(stderr,"byte chain admitted: %s\n",#change);assert(0);}}while(0)
        DXGI_DDI_PRIMARY_DESC primary={0};
        BYTE_REFUSED(sampled,args.BindFlags|=D3D10_DDI_BIND_RENDER_TARGET);
        BYTE_REFUSED(sampled,args.BindFlags=D3D10_DDI_BIND_RENDER_TARGET);
        BYTE_REFUSED(sampled,(args.BindFlags|=D3D10_DDI_BIND_RENDER_TARGET,
            args.MiscFlags=D3D10_DDI_RESOURCE_AUTO_GEN_MIP_MAP));
        BYTE_REFUSED(sampled,args.BindFlags=0);
        BYTE_REFUSED(sampled,args.Usage=D3D10_DDI_USAGE_DYNAMIC);
        BYTE_REFUSED(sampled,args.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE);
        BYTE_REFUSED(sampled,args.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED);
        BYTE_REFUSED(sampled,args.pPrimaryDesc=&primary);
        BYTE_REFUSED(sampled,args.ArraySize=2);
        BYTE_REFUSED(sampled,args.SampleDesc.Count=4);
        BYTE_REFUSED(sampled,args.MipLevels=LEVELS+1);
        BYTE_REFUSED(staging,args.ArraySize=2);
        BYTE_REFUSED(staging,args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE);
        BYTE_REFUSED(staging,args.MapFlags=0);
        /* A 1D or 3D chain, with dimensions that kind of texture could have. */
        D3D10DDI_MIPINFO rows[LEVELS],boxes[LEVELS];
        for(UINT mip=0;mip<LEVELS;++mip){
            rows[mip]=boxes[mip]=mips[mip];
            rows[mip].TexelHeight=1;
        }
        BYTE_REFUSED(sampled,(args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D,
            args.pMipInfoList=rows,args.pInitialDataUP=NULL));
        BYTE_REFUSED(staging,(args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D,
            args.pMipInfoList=rows,args.pInitialDataUP=NULL));
        BYTE_REFUSED(sampled,(args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D,
            args.pMipInfoList=boxes,args.pInitialDataUP=NULL));
        BYTE_REFUSED(staging,(args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE3D,
            args.pMipInfoList=boxes,args.pInitialDataUP=NULL));
#undef BYTE_REFUSED
        /* A staging chain that fits the 16 MiB allocation limit at one byte a
         * texel and would not at four. */
        D3D10DDI_MIPINFO large[2]={{.TexelWidth=4096,.TexelHeight=2048,.TexelDepth=1},
            {.TexelWidth=2048,.TexelHeight=1024,.TexelDepth=1}};
        args=staging;args.pInitialDataUP=NULL;args.pMipInfoList=large;args.MipLevels=2;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));

        osvgpu_umd_resource texture={0},whole={0},again={0},part={0};
        D3D10DDI_HRESOURCE texture_h={&texture},whole_h={&whole},again_h={&again},part_h={&part};
        const D3D10DDI_HRTRESOURCE rt={0};
        args=sampled;osvgpu_create_resource(dh,&args,texture_h,rt);
        args=staging;args.pInitialDataUP=NULL;osvgpu_create_resource(dh,&args,whole_h,rt);
        args.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
        osvgpu_create_resource(dh,&args,again_h,rt);
        args=staging;osvgpu_create_resource(dh,&args,part_h,rt);
        assert(texture.allocated && whole.allocated && again.allocated && part.allocated);
        assert(texture.desc.format==(UINT)formats[f] && !texture.linear_mip_count &&
            texture.desc.flags==(OSVGPU_UMD_RESOURCE_TILED_MIPS|(LEVELS<<OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
        assert(!whole.desc.flags && whole.linear_mip_count==LEVELS && !part.desc.flags);
        struct osvgpu_mip_layout tiled,linear;
        assert(!osvgpu_mip_layout_from_resource(texture.desc.format,texture.desc.width,
            texture.desc.height,texture.desc.pitch,texture.desc.allocation_bytes,texture.desc.flags,&tiled));
        assert(osvgpu_linear_mip_layout(1,WIDTH,HEIGHT,LEVELS,1,&linear));
        /* One byte a texel: level 0's 300 texels take two 256-byte pitch units. */
        assert(linear.levels[0].row_bytes==512 && whole.desc.pitch==512 &&
            linear.bytes<=whole.desc.allocation_bytes);
        for(UINT mip=0;mip<LEVELS;++mip)
            for(UINT y=0;y<mips[mip].TexelHeight;++y){
                const BYTE *expected=source[mip]+y*initial[mip].SysMemPitch;
                for(UINT x=0;x<mips[mip].TexelWidth;++x){
                    UINT offset;
                    assert(!osvgpu_mip_texel_offset(&tiled,mip,x,y,&offset));
                    assert(((const BYTE*)texture.pixels)[offset]==expected[x]);
                }
                assert(!memcmp((const BYTE*)part.pixels+linear.levels[mip].offset+
                    y*linear.levels[mip].row_bytes,expected,mips[mip].TexelWidth));
            }

        osvgpu_copy_resource(dh,whole_h,texture_h);
        assert(d.last_error==S_OK);
        /* A staging copy writes each row's texels and nothing past them. */
        memset(again.pixels,0xcc,again.desc.allocation_bytes);
        osvgpu_copy_resource(dh,again_h,whole_h);
        assert(d.last_error==S_OK);
        const osvgpu_umd_resource *copies[]={&whole,&again};
        for(unsigned c=0;c<2;++c)
            for(UINT mip=0;mip<LEVELS;++mip)
                for(UINT y=0;y<mips[mip].TexelHeight;++y)
                    assert(!memcmp((const BYTE*)copies[c]->pixels+linear.levels[mip].offset+
                        y*linear.levels[mip].row_bytes,source[mip]+y*initial[mip].SysMemPitch,
                        mips[mip].TexelWidth));
        for(UINT mip=0;mip<LEVELS;++mip)
            for(UINT y=0;y<mips[mip].TexelHeight;++y)
                for(UINT x=mips[mip].TexelWidth;x<linear.levels[mip].row_bytes;++x)
                    assert(((const BYTE*)again.pixels)[linear.levels[mip].offset+
                        y*linear.levels[mip].row_bytes+x]==0xcc);
        for(UINT mip=0;mip<LEVELS;++mip){
            D3D10DDI_MAPPED_SUBRESOURCE mapped={0};
            osvgpu_resource_map(dh,whole_h,mip,D3D10_DDI_MAP_READ,0,&mapped);
            assert(d.last_error==S_OK &&
                mapped.pData==(BYTE*)whole.pixels+linear.levels[mip].offset &&
                mapped.RowPitch==linear.levels[mip].row_bytes);
            const UINT last=mips[mip].TexelHeight-1;
            assert(!memcmp((const BYTE*)mapped.pData+last*mapped.RowPitch,
                source[mip]+last*initial[mip].SysMemPitch,mips[mip].TexelWidth));
            osvgpu_resource_unmap(dh,whole_h,mip);
        }
        /* A boxed region: level 1's texels (3..8, 2..4) to (1, 0) of level 1. */
        memset(again.pixels,0,again.desc.allocation_bytes);
        const D3D10_DDI_BOX box={3,2,0,9,5,1};
        osvgpu_copy_region(dh,again_h,1,1,0,0,texture_h,1,&box);
        assert(d.last_error==S_OK);
        for(UINT y=0;y<mips[1].TexelHeight;++y){
            const BYTE *row=(const BYTE*)again.pixels+linear.levels[1].offset+y*linear.levels[1].row_bytes;
            for(UINT x=0;x<mips[1].TexelWidth;++x)
                assert(row[x]==(y<3 && x>=1 && x<7 ? source[1][(y+2)*initial[1].SysMemPitch+x+2] : 0));
        }
        assert(staging_1d_locks && staging_1d_locks==staging_1d_unlocks);
        VirtualFree(texture.pixels,0,MEM_RELEASE);VirtualFree(whole.pixels,0,MEM_RELEASE);
        VirtualFree(again.pixels,0,MEM_RELEASE);VirtualFree(part.pixels,0,MEM_RELEASE);
    }
    puts("A8 and R8 mip chains: admitted shapes, creation data, copies and Map equal, other shapes refused PASS");
}

/* The write paths of a 1D staging texture (card #256): a mapped write-only one
 * copied into the sampled texture, a read/write one edited through Map and part of
 * it copied back, and no read Map of the write-only one. What the sampled texture
 * holds is read through a read-only staging texture, so its storage, linear or
 * block-linear, does not matter here. */
static void test_staging_1d_writes(void)
{
    enum { WIDTH=17, TEXEL=16, ROW=WIDTH*TEXEL };
    osvgpu_umd_adapter adapter={0};
    adapter.adapter_info.features=OSVGPU_UMD_FEATURE_TILED_RGBA32_1D;
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};
    cb.pfnAllocateCb=staging_1d_allocate;cb.pfnLockCb=staging_1d_lock;cb.pfnUnlockCb=staging_1d_unlock;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;d.adapter=&adapter;
    staging_1d_allocations=staging_1d_locks=staging_1d_unlocks=0;
    static BYTE first[ROW],written[ROW],expected[ROW];
    for(UINT i=0;i<ROW;++i){first[i]=(BYTE)(i*7u+i/251u+3u);written[i]=(BYTE)(i*11u+i/241u+91u);}
    D3D10DDI_MIPINFO mip={.TexelWidth=WIDTH,.TexelHeight=1,.TexelDepth=1};
    D3D10_DDIARG_SUBRESOURCE_UP initial={first,0,0};
    D3D10DDIARG_CREATERESOURCE args={
        .pMipInfoList=&mip,.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D,
        .Usage=D3D10_DDI_USAGE_DEFAULT,.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,
        .pInitialDataUP=&initial,
        .Format=DXGI_FORMAT_R32G32B32A32_FLOAT,.SampleDesc={1,0},.MipLevels=1,.ArraySize=1};
    osvgpu_umd_resource sampled={0},reader={0},writer={0},editor={0};
    D3D10DDI_HRESOURCE sampled_h={&sampled},reader_h={&reader},writer_h={&writer},editor_h={&editor};
    const D3D10DDI_HRTRESOURCE rt={0};
    osvgpu_create_resource(dh,&args,sampled_h,rt);
    args.Usage=D3D10_DDI_USAGE_STAGING;args.BindFlags=0;args.pInitialDataUP=NULL;
    args.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
    osvgpu_create_resource(dh,&args,reader_h,rt);
    args.MapFlags=D3D10_DDI_CPU_ACCESS_WRITE;
    osvgpu_create_resource(dh,&args,writer_h,rt);
    args.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
    osvgpu_create_resource(dh,&args,editor_h,rt);
    assert(sampled.allocated && reader.allocated && writer.allocated && editor.allocated);
    assert(!!(sampled.desc.flags&OSVGPU_UMD_RESOURCE_TILED_RGBA32_1D)==!!OSVGPU_INTERNAL_TILED_RGBA32_1D);

    D3D10DDI_MAPPED_SUBRESOURCE mapped={0};
    osvgpu_resource_map(dh,writer_h,0,D3D10_DDI_MAP_READ,0,&mapped);
    assert(d.last_error==E_INVALIDARG && !mapped.pData && !writer.mapped);
    osvgpu_resource_map(dh,writer_h,0,D3D10_DDI_MAP_READWRITE,0,&mapped);
    assert(d.last_error==E_INVALIDARG && !mapped.pData && !writer.mapped);
    osvgpu_resource_map(dh,writer_h,0,D3D10_DDI_MAP_WRITE,0,&mapped);
    assert(d.last_error==S_OK && mapped.pData && mapped.RowPitch==512);
    memcpy(mapped.pData,written,ROW);
    osvgpu_resource_unmap(dh,writer_h,0);
    assert(d.last_error==S_OK && !writer.mapped);
    osvgpu_copy_resource(dh,sampled_h,writer_h);
    assert(d.last_error==S_OK);
    osvgpu_copy_resource(dh,reader_h,sampled_h);
    assert(d.last_error==S_OK && !memcmp(reader.pixels,written,ROW));

    /* Texel 3 changed in place; texels 2..6 of the result go to texels 9..13. */
    osvgpu_copy_resource(dh,editor_h,sampled_h);
    assert(d.last_error==S_OK);
    osvgpu_resource_map(dh,editor_h,0,D3D10_DDI_MAP_READWRITE,0,&mapped);
    assert(d.last_error==S_OK && mapped.pData && !memcmp(mapped.pData,written,ROW));
    for(UINT i=0;i<TEXEL;++i)((BYTE*)mapped.pData)[3*TEXEL+i]^=0xff;
    osvgpu_resource_unmap(dh,editor_h,0);
    assert(d.last_error==S_OK && !editor.mapped);
    const D3D10_DDI_BOX box={2,0,0,7,1,1};
    osvgpu_copy_region(dh,sampled_h,0,9,0,0,editor_h,0,&box);
    assert(d.last_error==S_OK);
    memcpy(expected,written,ROW);
    memcpy(expected+9*TEXEL,written+2*TEXEL,5*TEXEL);
    for(UINT i=0;i<TEXEL;++i)expected[10*TEXEL+i]^=0xff;
    osvgpu_copy_resource(dh,reader_h,sampled_h);
    assert(d.last_error==S_OK && !memcmp(reader.pixels,expected,ROW));
    assert(staging_1d_locks && staging_1d_locks==staging_1d_unlocks);
    VirtualFree(sampled.pixels,0,MEM_RELEASE);VirtualFree(reader.pixels,0,MEM_RELEASE);
    VirtualFree(writer.pixels,0,MEM_RELEASE);VirtualFree(editor.pixels,0,MEM_RELEASE);
    puts("1D staging texture: mapped writes and a read/write edit reach the sampled texture PASS");
}

/* The 2D staging texture in this format (card #257), as the 1D one above: 17 by
 * 9 texels, so a row of 272 bytes lies in a pitch of 512. The creation data come
 * with a pitch of their own. The linear view that makes the copies work also
 * lets UpdateSubresource write the sampled texture, which is run too. */
static void test_staging_rgba32f_2d(void)
{
    enum { WIDTH=17, HEIGHT=9, ROW=WIDTH*16, PITCH=512, SOURCE_PITCH=ROW+4,
        BYTES=8192 };
    osvgpu_umd_adapter adapter={0};
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};
    cb.pfnAllocateCb=staging_1d_allocate;cb.pfnLockCb=staging_1d_lock;cb.pfnUnlockCb=staging_1d_unlock;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;d.adapter=&adapter;
    staging_1d_allocations=staging_1d_locks=staging_1d_unlocks=0;
    static BYTE texels[SOURCE_PITCH*HEIGHT];
    for(UINT i=0;i<sizeof(texels);++i)texels[i]=(BYTE)(i*13u+i/241u+5u);
    /* The rows in the allocation's layout, with zeros between them. */
    static BYTE laid[BYTES],expected[BYTES];
    memset(laid,0,sizeof(laid));
    for(UINT y=0;y<HEIGHT;++y)memcpy(laid+y*PITCH,texels+y*SOURCE_PITCH,ROW);
    D3D10DDI_MIPINFO mip={.TexelWidth=WIDTH,.TexelHeight=HEIGHT,.TexelDepth=1};
    D3D10_DDIARG_SUBRESOURCE_UP initial={texels,SOURCE_PITCH,0};
    const D3D10DDIARG_CREATERESOURCE staging={
        .pMipInfoList=&mip,.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D,
        .Usage=D3D10_DDI_USAGE_STAGING,.MapFlags=D3D10_DDI_CPU_ACCESS_READ,
        .Format=DXGI_FORMAT_R32G32B32A32_FLOAT,.SampleDesc={1,0},.MipLevels=1,.ArraySize=1};

    D3D10DDIARG_CREATERESOURCE args=staging;
    const UINT access[]={D3D10_DDI_CPU_ACCESS_READ,D3D10_DDI_CPU_ACCESS_WRITE,
        D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE};
    for(unsigned a=0;a<ARRAYSIZE(access);++a){
        args.MapFlags=access[a];
        args.pInitialDataUP=NULL;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
        args.pInitialDataUP=&initial;
        assert(osvgpu_calc_private_resource_size(dh,&args)==sizeof(osvgpu_umd_resource));
    }
#define REFUSED(change) do{args=staging;change; \
        assert(osvgpu_calc_private_resource_size(dh,&args)==(SIZE_T)-1);}while(0)
    DXGI_DDI_PRIMARY_DESC primary={0};
    D3D10_DDIARG_SUBRESOURCE_UP empty={NULL,SOURCE_PITCH,0};
    REFUSED(args.MapFlags=0);
    REFUSED(args.MapFlags|=0x40000000u);
    REFUSED(args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE);
    REFUSED(args.BindFlags=D3D10_DDI_BIND_RENDER_TARGET);
    REFUSED(args.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED);
    REFUSED(args.pPrimaryDesc=&primary);
    REFUSED(args.MipLevels=2);
    REFUSED(args.ArraySize=2);
    REFUSED(args.SampleDesc.Count=4);
    REFUSED(args.SampleDesc.Quality=1);
    REFUSED(args.Usage=D3D10_DDI_USAGE_DYNAMIC);
    REFUSED(args.pInitialDataUP=&empty);
    REFUSED(args.ResourceDimension=D3D10DDIRESOURCE_TEXTURECUBE);
    /* Still refused: a sampled texture without data, or one the CPU may map. */
    REFUSED((args.Usage=D3D10_DDI_USAGE_DEFAULT,args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,args.MapFlags=0));
    REFUSED((args.Usage=D3D10_DDI_USAGE_DEFAULT,args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,args.pInitialDataUP=&initial));
    mip.TexelHeight=0;REFUSED((void)0);
    mip.TexelHeight=OSVGPU_UMD_MAX_TEXTURE_DIMENSION+1u;REFUSED((void)0);mip.TexelHeight=HEIGHT;
    mip.TexelDepth=2;REFUSED((void)0);mip.TexelDepth=1;
#undef REFUSED

    osvgpu_umd_resource source={0},whole={0},part={0},filled={0},target={0};
    D3D10DDI_HRESOURCE source_h={&source},whole_h={&whole},part_h={&part},filled_h={&filled},
        target_h={&target};
    const D3D10DDI_HRTRESOURCE rt={0};
    args=staging;args.Usage=D3D10_DDI_USAGE_DEFAULT;args.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    args.MapFlags=0;args.pInitialDataUP=&initial;
    osvgpu_create_resource(dh,&args,source_h,rt);
    osvgpu_create_resource(dh,&args,target_h,rt);
    args=staging;
    osvgpu_create_resource(dh,&args,whole_h,rt);
    args.MapFlags=D3D10_DDI_CPU_ACCESS_READ|D3D10_DDI_CPU_ACCESS_WRITE;
    osvgpu_create_resource(dh,&args,part_h,rt);
    args=staging;args.pInitialDataUP=&initial;
    osvgpu_create_resource(dh,&args,filled_h,rt);
    assert(source.allocated && target.allocated && whole.allocated && part.allocated &&
        filled.allocated);
    assert(!whole.texture_1d && !whole.desc.flags && whole.desc.pitch==PITCH &&
        whole.desc.height==HEIGHT && whole.desc.allocation_bytes==BYTES &&
        whole.desc.format==OSVGPU_DXGI_FORMAT_RGBA32_FLOAT);
    assert(!source.desc.flags && source.desc.pitch==PITCH);
    static const BYTE zeros[BYTES];
    BYTE *w=whole.pixels,*p=part.pixels,*t=target.pixels;
    assert(!memcmp(w,zeros,BYTES) && !memcmp(p,zeros,BYTES));
    /* The creation data, in the sampled textures and in the staging one. */
    assert(!memcmp(source.pixels,laid,BYTES) && !memcmp(filled.pixels,laid,BYTES) &&
        !memcmp(t,laid,BYTES));

    d.last_error=E_FAIL;
    osvgpu_copy_resource(dh,whole_h,source_h);
    assert(d.last_error==S_OK && !memcmp(w,laid,BYTES));
    /* Texels (3,2)..(11,7) of the source to (2,1). */
    const D3D10_DDI_BOX box={3,2,0,11,7,1};
    d.last_error=E_FAIL;
    osvgpu_copy_region(dh,part_h,0,2,1,0,source_h,0,&box);
    memset(expected,0,sizeof(expected));
    for(UINT y=0;y<5;++y)
        memcpy(expected+(1+y)*PITCH+2*16,laid+(2+y)*PITCH+3*16,8*16);
    assert(d.last_error==S_OK && !memcmp(p,expected,BYTES));
    /* Past the source's width, and past the destination's height. */
    const D3D10_DDI_BOX wide={0,0,0,WIDTH+1,1,1};
    osvgpu_copy_region(dh,part_h,0,0,0,0,source_h,0,&wide);
    assert(d.last_error==E_INVALIDARG && !memcmp(p,expected,BYTES));
    d.last_error=S_OK;
    osvgpu_copy_region(dh,part_h,0,0,HEIGHT-4,0,source_h,0,&box);
    assert(d.last_error==E_INVALIDARG && !memcmp(p,expected,BYTES));

    D3D10DDI_MAPPED_SUBRESOURCE mapped={0};
    d.last_error=S_OK;
    osvgpu_resource_map(dh,whole_h,0,D3D10_DDI_MAP_READ,0,&mapped);
    assert(d.last_error==S_OK && mapped.pData==w && mapped.RowPitch==PITCH &&
        !memcmp(mapped.pData,laid,BYTES));
    osvgpu_resource_unmap(dh,whole_h,0);
    assert(d.last_error==S_OK && !whole.mapped);
    osvgpu_resource_map(dh,whole_h,0,D3D10_DDI_MAP_WRITE,0,&mapped);
    assert(d.last_error==E_INVALIDARG && !mapped.pData);

    /* From a staging texture back into a sampled one. */
    d.last_error=E_FAIL;
    osvgpu_copy_resource(dh,target_h,part_h);
    assert(d.last_error==S_OK && !memcmp(t,expected,BYTES));
    /* UpdateSubresource: a box, then the whole texture. */
    const D3D10_DDI_BOX updated={1,1,0,4,3,1};
    d.last_error=E_FAIL;
    osvgpu_update_buffer(dh,target_h,0,&updated,texels,64,0);
    for(UINT y=0;y<2;++y)
        memcpy(expected+(1+y)*PITCH+16,texels+y*64,3*16);
    assert(d.last_error==S_OK && !memcmp(t,expected,BYTES));
    /* A pitch one byte below the row, with two rows: the second is read from
     * byte 47 (card #276). */
    d.last_error=E_FAIL;
    osvgpu_update_buffer(dh,target_h,0,&updated,texels,47,0);
    for(UINT y=0;y<2;++y)
        memcpy(expected+(1+y)*PITCH+16,texels+y*47,3*16);
    assert(d.last_error==S_OK && !memcmp(t,expected,BYTES));
    d.last_error=E_FAIL;
    osvgpu_update_buffer(dh,target_h,0,NULL,texels,SOURCE_PITCH,0);
    for(UINT y=0;y<HEIGHT;++y)memcpy(expected+y*PITCH,laid+y*PITCH,ROW);
    assert(d.last_error==S_OK && !memcmp(t,expected,BYTES));
    /* A staging texture takes no update. */
    osvgpu_update_buffer(dh,whole_h,0,NULL,zeros,ROW,0);
    assert(d.last_error==E_INVALIDARG && !memcmp(w,laid,BYTES));
    assert(staging_1d_locks && staging_1d_locks==staging_1d_unlocks);
    VirtualFree(source.pixels,0,MEM_RELEASE);VirtualFree(whole.pixels,0,MEM_RELEASE);
    VirtualFree(part.pixels,0,MEM_RELEASE);VirtualFree(filled.pixels,0,MEM_RELEASE);
    VirtualFree(target.pixels,0,MEM_RELEASE);
    puts("2D RGBA32F staging texture: created with and without data, copied to and from, mapped and updated, other shapes refused PASS");
}

/* And one row of blocks on the levels of a block-linear BC3 chain. */
static void test_one_row_bc_mip_updates(void)
{
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_bc3_layout_make_storage(16,8,3,OSVGPU_UMD_RESOURCE_TILED_BC3,&layout));
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};cb.pfnLockCb=mip_lock_test;cb.pfnUnlockCb=mip_unlock_test;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;
    static BYTE pages[65536],expected[65536];
    assert(osvgpu_bc3_allocation_bytes(&layout)<=sizeof(pages));
    osvgpu_umd_resource r={.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC,.device=&d,.allocated=TRUE,
        .allocation=991,.usage=D3D10_DDI_USAGE_DEFAULT,
        .desc={.version=OSVGPU_UMD_RESOURCE_VERSION,.width=16,.height=8,
            .pitch=layout.levels[0].row_bytes,.format=DXGI_FORMAT_BC3_UNORM,
            .allocation_bytes=osvgpu_bc3_allocation_bytes(&layout),
            .flags=OSVGPU_UMD_RESOURCE_TILED_BC3|(3u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT)}};
    D3D10DDI_HRESOURCE rh={&r};
    mip_test_mapping=pages;mip_test_locks=mip_test_unlocks=0;
    BYTE source[128];for(unsigned i=0;i<sizeof(source);++i)source[i]=(BYTE)(i+1);
    /* Level 0 is 4x2 blocks; levels 1 (8x4) and 2 (4x2 texels) are one row. */
    const D3D10_DDI_BOX second={0,4,0,16,8,1};
    const struct { UINT mip; const D3D10_DDI_BOX *box; UINT block_y,blocks; } rows[]={
        {0,&second,1,4},{1,NULL,0,2},{2,NULL,0,1},
    };
    for(unsigned c=0;c<ARRAYSIZE(rows);++c){
        memset(pages,0xa5,sizeof(pages));memset(expected,0xa5,sizeof(expected));
        for(UINT x=0;x<rows[c].blocks;++x){
            uint32_t offset;
            assert(!osvgpu_bc_tiled_block_offset(&layout,16,rows[c].mip,x,rows[c].block_y,&offset));
            memcpy(expected+offset,source+x*16,16);
        }
        osvgpu_update_buffer(dh,rh,rows[c].mip,rows[c].box,source,0,0);
        assert(d.last_error==S_OK && mip_test_locks==c+1 && mip_test_unlocks==c+1);
        assert(!memcmp(pages,expected,sizeof(pages)));
    }
    /* Two rows of blocks take any pitch too (card #276); a row is 64 bytes. */
    const UINT short_pitches[]={0,63};
    for(unsigned c=0;c<ARRAYSIZE(short_pitches);++c){
        memset(pages,0xa5,sizeof(pages));memset(expected,0xa5,sizeof(expected));
        for(UINT y=0;y<2;++y)for(UINT x=0;x<4;++x){
            uint32_t offset;
            assert(!osvgpu_bc_tiled_block_offset(&layout,16,0,x,y,&offset));
            memcpy(expected+offset,source+y*short_pitches[c]+x*16,16);
        }
        d.last_error=E_FAIL;
        osvgpu_update_buffer(dh,rh,0,NULL,source,short_pitches[c],0);
        assert(d.last_error==S_OK && !memcmp(pages,expected,sizeof(pages)));
    }
    assert(mip_test_locks==ARRAYSIZE(rows)+ARRAYSIZE(short_pitches) &&
        mip_test_unlocks==ARRAYSIZE(rows)+ARRAYSIZE(short_pitches));
}

static void test_d3d11_min_lod(void)
{
    _Static_assert(offsetof(D3D11DDI_DEVICEFUNCS, pfnSetResourceMinLOD) ==
        144 * sizeof(void *), "WDK 11.0 SetResourceMinLOD slot");
    D3D11DDI_DEVICEFUNCS table = {0};
    osvgpu_set_resource_callbacks_11(&table);
    osvgpu_set_srv_callbacks_11(&table);
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnAllocateCb = mip_allocate_test};
    osvgpu_umd_device device = {.magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .callbacks = &callbacks};
    const D3D10DDI_HDEVICE handle = {&device};
    const D3D10DDI_MIPINFO mips[] = {
        {4, 2, 1, 4, 2, 1}, {2, 1, 1, 2, 1, 1}, {1, 1, 1, 1, 1, 1},
    };
    UINT pixels[3][2][4];
    D3D10_DDIARG_SUBRESOURCE_UP initial[3];
    for (UINT mip = 0; mip < ARRAYSIZE(mips); ++mip) {
        initial[mip] = (D3D10_DDIARG_SUBRESOURCE_UP){pixels[mip], sizeof(pixels[mip][0]), 0};
        for (UINT y = 0; y < 2; ++y)
            for (UINT x = 0; x < 4; ++x)
                pixels[mip][y][x] = 0xff000000u | (mip << 16) | (y << 8) | x;
    }
    const D3D11DDIARG_CREATERESOURCE desc = {
        .pMipInfoList = mips, .pInitialDataUP = initial,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE,
        .MiscFlags = D3D11_DDI_RESOURCE_MISC_RESOURCE_CLAMP,
        .Format = DXGI_FORMAT_B8G8R8A8_UNORM, .MipLevels = ARRAYSIZE(mips),
        .ArraySize = 1, .SampleDesc = {1, 0},
    };
    osvgpu_umd_resource resource, target = {.allocation = 992};
    const D3D10DDI_HRESOURCE texture = {&resource};
    assert(table.pfnCalcPrivateResourceSize(handle, &desc) == sizeof(resource));
    table.pfnCreateResource(handle, &desc, texture, (D3D10DDI_HRTRESOURCE){0});
    assert(resource.allocated && resource.misc_flags == desc.MiscFlags && !resource.resource_min_lod);

    D3D11DDIARG_CREATESHADERRESOURCEVIEW view = {
        .hDrvResource = texture, .Format = desc.Format,
        .ResourceDimension = desc.ResourceDimension,
        .Tex2D = {.MostDetailedMip = 1, .MipLevels = 2, .ArraySize = 1},
    };
    osvgpu_umd_srv narrow = {0}, full = {0};
    const D3D10DDI_HSHADERRESOURCEVIEW narrow_handle = {&narrow}, full_handle = {&full};
    assert(table.pfnCalcPrivateShaderResourceViewSize(handle, &view) == sizeof(narrow));
    table.pfnCreateShaderResourceView(handle, &view, narrow_handle, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    view.Tex2D.MostDetailedMip = 0;
    view.Tex2D.MipLevels = 3;
    table.pfnCreateShaderResourceView(handle, &view, full_handle, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    assert(narrow.resource == &resource && full.resource == &resource);

    osvgpu_umd_shader *shader = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*shader) + sizeof(UINT));
    assert(shader);
    shader->dwords = 1;
    shader->code[0] = 0x50; /* Model the accepted PS 5.0 compiler metadata. */
    shader->program.srv_mask[0] = 1u << 3;
    shader->program.sampler_mask = 1u << 5;
    device.shaders[0] = shader;
    D3D10_DDI_SAMPLER_DESC sampler_desc = {
        .Filter = D3D10_DDI_FILTER_MIN_MAG_MIP_LINEAR,
        .AddressU = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .AddressV = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .AddressW = D3D10_DDI_TEXTURE_ADDRESS_CLAMP,
        .MinLOD = 0.125f, .MaxLOD = 0.375f, .MipLODBias = -0.25f,
    };
    osvgpu_umd_sampler sampler = {0};
    const D3D10DDI_HSAMPLER sampler_handle = {&sampler};
    osvgpu_create_sampler(handle, &sampler_desc, sampler_handle, (D3D10DDI_HRTSAMPLER){0});
    osvgpu_set_samplers(handle, 5, 1, &sampler_handle);

    const struct osvgpu_draw_allocation allocations[] = {
        {.gpu_va = 0x100000, .bytes = resource.desc.allocation_bytes, .flags = resource.desc.flags,
         .width = resource.desc.width, .height = resource.desc.height,
         .pitch = resource.desc.pitch, .format = resource.desc.format},
        {.gpu_va = 0x200000, .bytes = 4096},
    };
    const struct {
        FLOAT clamp;
        BOOL full_view;
        UINT min, max;
        HRESULT status;
    } cases[] = {
        {0, FALSE, 32, 96, S_OK},
        {0.75f, FALSE, 32, 96, S_OK},
        {1.25f, FALSE, 64, 96, S_OK},
        {1.5f, FALSE, 128, 128, S_OK},
        {1.5f, TRUE, 384, 384, S_OK},
        {2.0f, FALSE, 256, 256, S_OK},
        {0x1.000002p+1f, FALSE, 0, 0, DXGI_ERROR_UNSUPPORTED},
        {8.0f, TRUE, 0, 0, DXGI_ERROR_UNSUPPORTED},
        {0, FALSE, 32, 96, S_OK},
    };
    for (UINT i = 0; i < ARRAYSIZE(cases); ++i) {
        const BOOL full_view = cases[i].full_view;
        osvgpu_set_resources(handle, 3, 1, full_view ? &full_handle : &narrow_handle);
        table.pfnSetResourceMinLOD(handle, texture, cases[i].clamp);
        assert(resource.resource_min_lod == cases[i].clamp && device.last_error == S_OK);
        struct osvgpu_draw_textures textures;
        osvgpu_umd_resource *refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
        UINT count = 0;
        BOOL active = FALSE;
        const HRESULT status = osvgpu_draw_textures(&device, &textures, refs, &count, &target, 0, &active);
        assert(status == cases[i].status);
        if (SUCCEEDED(status)) {
            struct osvgpu_texture_pools pools;
            assert(active && count == 1 && refs[0] == &resource);
            assert(!osvgpu_texture_pools_build(&textures, allocations, ARRAYSIZE(allocations), 1, &pools));
            assert(pools.textures[128 + 3][7] == (full_view ? 0x20u : 0x21u));
            assert(pools.samplers[16 + 5][2] == (cases[i].min | (cases[i].max << 12)));
            assert((pools.samplers[16 + 5][1] >> 12) == (0x1fffu & (UINT)-64));
        }
        assert(sampler.packet.min_lod == 32 && sampler.packet.max_lod == 96);
    }
    table.pfnSetResourceMinLOD(handle, texture, 1.5f);
    struct osvgpu_draw_textures textures;
    osvgpu_umd_resource *refs[OSVGPU_DRAW_MAX_ALLOCATIONS];
    UINT count = 0;
    BOOL active = FALSE;
    shader->program.sampler_mask |= 1u << 6;
    assert(osvgpu_draw_textures(&device, &textures, refs, &count, &target, 0, &active) == DXGI_ERROR_UNSUPPORTED);
    shader->program.sampler_mask = 1u << 5;
    shader->code[0] = 0x40;
    assert(osvgpu_draw_textures(&device, &textures, refs, &count, &target, 0, &active) == DXGI_ERROR_UNSUPPORTED);
    table.pfnSetResourceMinLOD(handle, texture, NAN);
    assert(resource.resource_min_lod == 1.5f && device.last_error == E_INVALIDARG);
    device.last_error = S_OK;
    table.pfnSetResourceMinLOD(handle, texture, -1.0f);
    assert(!resource.resource_min_lod && device.last_error == S_OK);
    resource.misc_flags = 0;
    table.pfnSetResourceMinLOD(handle, texture, 1.0f);
    assert(!resource.resource_min_lod && device.last_error == E_INVALIDARG);

    osvgpu_destroy_srv(handle, full_handle);
    osvgpu_destroy_srv(handle, narrow_handle);
    HeapFree(GetProcessHeap(), 0, shader);
    VirtualFree(resource.pixels, 0, MEM_RELEASE);
    puts("D3D11MinLOD=resource/view bounds, immutable sampler, TIC/TSC and rejection passed");
}

static HRESULT APIENTRY tiled_color_allocate_test(HANDLE h, D3DDDICB_ALLOCATE *args)
{
    (void)h;
    assert(args->NumAllocations==1);
    D3DDDI_ALLOCATIONINFO2 *info=args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc=info->pPrivateDriverData;
    assert(desc->format==DXGI_FORMAT_R8G8B8A8_UNORM);
    assert(desc->flags==(OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    assert(desc->width==17 && desc->height==9 && desc->pitch==128);
    assert(desc->allocation_bytes==4096);
    struct osvgpu_mip_layout layout;
    assert(!osvgpu_mip_layout_from_resource(desc->format,desc->width,desc->height,desc->pitch,
        desc->allocation_bytes,desc->flags,&layout));
    for(UINT y=0;y<9;y++)for(UINT x=0;x<17;x++){
        uint32_t offset,value;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        memcpy(&value,(const BYTE *)info->pSystemMem+offset,4);
        assert(value==(0xff000000u|(y<<8)|x));
    }
    info->hAllocation=992;
    return S_OK;
}

static void test_tiled_color_creation(void)
{
    osvgpu_umd_device device={0};
    device.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE h={&device};
    D3DDDI_DEVICECALLBACKS callbacks={0};
    callbacks.pfnAllocateCb=tiled_color_allocate_test;
    device.callbacks=&callbacks;
    uint32_t pixels[9][17];
    for(UINT y=0;y<9;y++)for(UINT x=0;x<17;x++)pixels[y][x]=0xff000000u|(y<<8)|x;
    D3D10DDI_MIPINFO mip={0};
    mip.TexelWidth=17;mip.TexelHeight=9;mip.TexelDepth=1;
    D3D10_DDIARG_SUBRESOURCE_UP initial={0};
    initial.pSysMem=pixels;initial.SysMemPitch=sizeof(pixels[0]);
    D3D10DDIARG_CREATERESOURCE args={0};
    args.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D;
    args.Usage=D3D10_DDI_USAGE_DEFAULT;
    args.BindFlags=D3D10_DDI_BIND_RENDER_TARGET|D3D10_DDI_BIND_SHADER_RESOURCE;
    args.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    args.MipLevels=args.ArraySize=args.SampleDesc.Count=1;
    args.pMipInfoList=&mip;args.pInitialDataUP=&initial;
    osvgpu_umd_resource resource={0};
    D3D10DDI_HRESOURCE rh={&resource};
    D3D10DDI_HRTRESOURCE rt={0};
    osvgpu_create_resource(h,&args,rh,rt);
    assert(resource.allocated && resource.allocation==992);
    VirtualFree(resource.pixels,0,MEM_RELEASE);
}

static BYTE *mip_copy_a,*mip_copy_b;
static UINT mip_copy_locks,mip_copy_unlocks,mip_copy_fail;
static HRESULT APIENTRY mip_copy_lock(HANDLE h,D3DDDICB_LOCK *lock)
{
    (void)h;assert(lock->Flags.LockEntire);++mip_copy_locks;
    if(mip_copy_locks==mip_copy_fail)return E_OUTOFMEMORY;
    assert(lock->hAllocation==1501 || lock->hAllocation==1502);
    lock->pData=lock->hAllocation==1501?mip_copy_a:mip_copy_b;return S_OK;
}
static HRESULT APIENTRY mip_copy_unlock(HANDLE h,const D3DDDICB_UNLOCK *unlock)
{
    (void)h;assert(unlock->NumAllocations==1 || unlock->NumAllocations==2);
    for(UINT i=0;i<unlock->NumAllocations;++i)
        assert(unlock->phAllocations[i]==1501 || unlock->phAllocations[i]==1502);
    ++mip_copy_unlocks;return S_OK;
}
static HRESULT APIENTRY capture_gpu_color_copy(HANDLE handle, D3DDDICB_RENDER *render)
{
    const osvgpu_umd_device *device=handle;
    const osvgpu_wddm_color_copy *copy=device->command_buffer;
    assert(render->CommandLength==sizeof(*copy) && render->NumAllocations==2);
    assert(copy->operation==OSVGPU_WDDM_COMMAND_COPY_COLOR);
    assert(copy->source_x==3 && copy->source_y==7);
    assert(copy->destination_x==1 && copy->destination_y==8);
    assert(copy->width==33 && copy->height==3);
    assert(device->allocation_list[0].hAllocation==1501 &&
        !device->allocation_list[0].WriteOperation);
    assert(device->allocation_list[1].hAllocation==1502 &&
        device->allocation_list[1].WriteOperation);
    return S_OK;
}

static void test_mip_copies(void)
{
    osvgpu_umd_device d={0};D3D10DDI_HDEVICE dh={&d};
    D3DDDI_DEVICECALLBACKS cb={0};cb.pfnLockCb=mip_copy_lock;cb.pfnUnlockCb=mip_copy_unlock;
    d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;d.callbacks=&cb;
    struct osvgpu_mip_layout layout;assert(!osvgpu_mip_layout_make(67,19,7,&layout));
    UINT bytes=(layout.bytes+4095u)&~4095u;
    mip_copy_a=calloc(1,bytes);mip_copy_b=calloc(1,bytes);assert(mip_copy_a && mip_copy_b);
    osvgpu_umd_resource a={0},b={0};a.magic=b.magic=OSVGPU_UMD_RESOURCE_HANDLE_MAGIC;
    a.device=b.device=&d;a.allocated=b.allocated=TRUE;a.allocation=1501;b.allocation=1502;
    a.desc.width=b.desc.width=67;a.desc.height=b.desc.height=19;
    a.desc.format=b.desc.format=DXGI_FORMAT_B8G8R8A8_UNORM;
    a.desc.pitch=layout.levels[0].row_bytes;b.desc.pitch=384;
    a.desc.allocation_bytes=b.desc.allocation_bytes=bytes;
    a.desc.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(7u<<8);
    a.usage=D3D10_DDI_USAGE_DEFAULT;b.usage=D3D10_DDI_USAGE_STAGING;
    D3D10DDI_HRESOURCE ah={&a},bh={&b};
    for(UINT m=0;m<7;++m)for(UINT y=0;y<layout.levels[m].height;++y)
        for(UINT x=0;x<layout.levels[m].width;++x) {
            uint32_t offset,value=0xff000000u|(m<<16)|(y<<8)|x;
            assert(!osvgpu_mip_texel_offset(&layout,m,x,y,&offset));memcpy(mip_copy_a+offset,&value,4);
        }
    for(UINT m=0;m<7;++m) {
        memset(mip_copy_b,0xa5,bytes);osvgpu_copy_region(dh,bh,0,0,0,0,ah,m,NULL);
        assert(d.last_error==S_OK);
        for(UINT y=0;y<19;++y)for(UINT x=0;x<80;++x) {
            uint32_t value;memcpy(&value,mip_copy_b+y*384+x*4,4);
            assert(value==((y<layout.levels[m].height && x<layout.levels[m].width)?
                (0xff000000u|(m<<16)|(y<<8)|x):0xa5a5a5a5u));
        }
    }
    /* Linear staging -> a selected mip, cropped source and destination. */
    uint32_t values[2]={0x12345678,0xabcdef01};memcpy(mip_copy_b+8,values,8);
    D3D10_DDI_BOX box={2,0,0,4,1,1};
    osvgpu_copy_region(dh,ah,1,1,0,0,bh,0,&box);assert(d.last_error==S_OK);
    memset(mip_copy_b,0,bytes);osvgpu_copy_region(dh,bh,0,0,0,0,ah,1,NULL);
    assert(d.last_error==S_OK && !memcmp(mip_copy_b+4,values,8));
    UINT before=mip_copy_locks;
    osvgpu_copy_region(dh,bh,0,UINT_MAX,0,0,ah,1,NULL);
    assert(FAILED(d.last_error) && mip_copy_locks==before);
    osvgpu_copy_region(dh,bh,0,0,0,0,ah,7,NULL);
    assert(FAILED(d.last_error) && mip_copy_locks==before);
    mip_copy_fail=before+2;UINT unlocks=mip_copy_unlocks;
    osvgpu_copy_region(dh,bh,0,0,0,0,ah,1,NULL);
    assert(d.last_error==E_OUTOFMEMORY && mip_copy_unlocks==unlocks+1);mip_copy_fail=0;
    before=mip_copy_locks;unlocks=mip_copy_unlocks;
    const D3D10_DDI_BOX self_box={3,2,0,5,3,1};
    osvgpu_copy_region(dh,ah,1,1,0,0,ah,0,&self_box);
    assert(d.last_error==S_OK && mip_copy_locks==before+1 && mip_copy_unlocks==unlocks+1);
    for(UINT x=0;x<4;x++) {
        uint32_t offset,value;
        assert(!osvgpu_mip_texel_offset(&layout,1,x,0,&offset));
        memcpy(&value,mip_copy_a+offset,4);
        assert(value==(x==1 || x==2 ? 0xff000202u+x : 0xff010000u+x));
    }
    osvgpu_copy_region(dh,ah,1,1,0,0,ah,1,&self_box);
    assert(d.last_error==E_INVALIDARG && mip_copy_locks==before+1);
    /* CopyResource must copy every mip, not just level zero. */
    b.desc=a.desc;b.usage=D3D10_DDI_USAGE_DEFAULT;memset(mip_copy_b,0xa5,bytes);
    osvgpu_copy_resource(dh,bh,ah);assert(d.last_error==S_OK);
    for(UINT m=0;m<7;++m)for(UINT y=0;y<layout.levels[m].height;++y)
        for(UINT x=0;x<layout.levels[m].width;++x) {
            uint32_t offset;assert(!osvgpu_mip_texel_offset(&layout,m,x,y,&offset));
            assert(!memcmp(mip_copy_a+offset,mip_copy_b+offset,4));
        }
    /* An offset copy can cross different source and destination sectors. */
    memset(mip_copy_b,0xa5,bytes);
    D3D10_DDI_BOX sector_box={3,7,0,36,10,1};
    osvgpu_copy_region(dh,bh,0,1,8,0,ah,0,&sector_box);
    assert(d.last_error==S_OK);
    for(UINT y=0;y<19;++y)for(UINT x=0;x<67;++x) {
        uint32_t offset,value;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        memcpy(&value,mip_copy_b+offset,4);
        uint32_t expected=0xa5a5a5a5u;
        if (x>=1 && x<34 && y>=8 && y<11)
            expected=0xff000000u|((y-1)<<8)|(x+2);
        assert(value==expected);
    }
    osvgpu_wddm_color_copy command={0};
    D3DDDI_ALLOCATIONLIST refs[2]={0};
    d.gpu_color_copy=d.context_created=TRUE;
    d.context=(HANDLE)1;
    d.runtime_device.handle=&d;
    d.command_buffer=&command;
    d.command_buffer_size=sizeof(command);
    d.allocation_list=refs;
    d.allocation_list_size=2;
    cb.pfnRenderCb=capture_gpu_color_copy;
    a.resident=b.resident=TRUE;
    a.desc.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    b.desc.flags=0;
    b.desc.pitch=384;
    before=mip_copy_locks;
    osvgpu_copy_region(dh,bh,0,1,8,0,ah,0,&sector_box);
    assert(d.last_error==S_OK && mip_copy_locks==before && !d.render_pending);
    assert(command.operation==OSVGPU_WDDM_COMMAND_COPY_COLOR);
    assert(b.gpu_copy_written && !a.gpu_copy_written);
    mip_copy_fail=mip_copy_locks+1;
    assert(osvgpu_wait_present_copy(&b)==E_OUTOFMEMORY && b.gpu_copy_written);
    mip_copy_fail=0;
    before=mip_copy_locks;
    unlocks=mip_copy_unlocks;
    assert(osvgpu_wait_present_copy(&b)==S_OK && !b.gpu_copy_written);
    assert(mip_copy_locks==before+1 && mip_copy_unlocks==unlocks+1);
    assert(osvgpu_wait_present_copy(&b)==S_OK && mip_copy_locks==before+1);

    /* DWM's flip primaries are both linear. The 2D engine copies between two
     * miniport-described primaries and no other linear pair, which the
     * miniport would refuse. */
    {
        const osvgpu_umd_resource saved_a=a,saved_b=b;
        a.desc.flags=b.desc.flags=0;
        a.desc.pitch=b.desc.pitch=384;
        a.usage=b.usage=D3D10_DDI_USAGE_DEFAULT;
        a.scanout_primary=b.scanout_primary=TRUE;
        d.flip_copy=TRUE;
        UINT64 copies=d.gpu_copies;
        before=mip_copy_locks;
        memset(&command,0,sizeof(command));
        osvgpu_copy_region(dh,bh,0,1,8,0,ah,0,&sector_box);
        assert(d.last_error==S_OK && mip_copy_locks==before && !d.render_pending);
        assert(command.operation==OSVGPU_WDDM_COMMAND_COPY_COLOR);
        assert(d.gpu_copies==copies+1 && b.gpu_copy_written && !a.gpu_copy_written);
        for(UINT refusal=0;refusal<5;++refusal) {
            const osvgpu_umd_resource good_a=a,good_b=b;
            if(refusal==0) d.flip_copy=FALSE;
            if(refusal==1) a.scanout_primary=FALSE;
            if(refusal==2) b.scanout_primary=FALSE;
            if(refusal==3) a.desc.pitch=b.desc.pitch=332;
            if(refusal==4) a.desc.pitch=b.desc.pitch=320; /* 64- but not 128-aligned */
            copies=d.gpu_copies;before=mip_copy_locks;
            osvgpu_copy_region(dh,bh,0,1,8,0,ah,0,&sector_box);
            assert(d.last_error==S_OK && d.gpu_copies==copies && mip_copy_locks==before+2);
            a=good_a;b=good_b;d.flip_copy=TRUE;
        }
        d.flip_copy=FALSE;
        a=saved_a;b=saved_b;
        puts("UMD flip-primary copy: 2D engine only between two aligned flip primaries");
    }

    /* A boxed copy to slice 1, mip 1 needs an offset absent from the GPU packet. */
    b.desc.width = 8;
    b.desc.height = 4;
    b.linear_array_size = 2;
    b.linear_mip_count = 2;
    struct osvgpu_mip_layout linear;
    assert(osvgpu_linear_mip_layout(4, 8, 4, 2, 2, &linear));
    assert(2 * linear.bytes <= bytes);
    b.desc.pitch = linear.levels[0].row_bytes;
    const UINT array_offset = linear.bytes + linear.levels[1].offset + 4;
    const D3D10_DDI_BOX tile_pixel = {3, 7, 0, 4, 8, 1};
    const D3D10_DDI_BOX array_pixel = {1, 0, 0, 2, 1, 1};
    UINT tile_offset;
    assert(!osvgpu_mip_texel_offset(&layout, 0, 3, 7, &tile_offset));
    memset(mip_copy_b, 0xa5, bytes);
    before = mip_copy_locks;
    osvgpu_copy_region(dh, bh, 3, 1, 0, 0, ah, 0, &tile_pixel);
    assert(d.last_error == S_OK && mip_copy_locks == before + 2);
    for (UINT i = 0; i < bytes; ++i) {
        BYTE expected = 0xa5;
        if (i >= array_offset && i < array_offset + 4)
            expected = mip_copy_a[tile_offset + i - array_offset];
        assert(mip_copy_b[i] == expected);
    }
    memset(mip_copy_a + tile_offset, 0, 4);
    osvgpu_copy_region(dh, ah, 0, 3, 7, 0, bh, 3, &array_pixel);
    assert(d.last_error == S_OK && mip_copy_locks == before + 4);
    assert(!memcmp(mip_copy_b + array_offset, mip_copy_a + tile_offset, 4));
    b.linear_array_size = b.linear_mip_count = 0;

    a.desc.flags=b.desc.flags=OSVGPU_UMD_RESOURCE_DEPTH;
    a.desc.format=b.desc.format=DXGI_FORMAT_D32_FLOAT;
    a.desc.width=b.desc.width=17;
    a.desc.height=b.desc.height=9;
    a.desc.pitch=b.desc.pitch=128;
    memset(mip_copy_a,0x34,2048);
    memset(mip_copy_b,0xa5,bytes);
    osvgpu_copy_resource(dh,bh,ah);
    assert(d.last_error==S_OK && !memcmp(mip_copy_a,mip_copy_b,2048));
    assert(mip_copy_b[2048]==0xa5);
    osvgpu_copy_region(dh,bh,0,0,0,0,ah,0,&self_box);
    assert(d.last_error==E_INVALIDARG);
    /* Eight-byte texels cross sectors at different source and destination x. */
    assert(!osvgpu_color_mip_layout_make(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT,9,9,1,&layout));
    a.desc.format=b.desc.format=DXGI_FORMAT_R16G16B16A16_FLOAT;
    a.desc.flags=b.desc.flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    a.desc.width=b.desc.width=9;a.desc.height=b.desc.height=9;
    a.desc.pitch=b.desc.pitch=layout.levels[0].row_bytes;
    memset(mip_copy_b,0xa5,bytes);
    for(UINT y=0;y<9;++y)for(UINT x=0;x<9;++x){
        uint32_t offset;
        const uint64_t value=UINT64_C(0x0123456789ab0000)|(y<<8)|x;
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        memcpy(mip_copy_a+offset,&value,sizeof(value));
    }
    const D3D10_DDI_BOX fp16_box={1,6,0,7,9,1};
    osvgpu_copy_region(dh,bh,0,2,5,0,ah,0,&fp16_box);
    assert(d.last_error==S_OK);
    for(UINT y=0;y<9;++y)for(UINT x=0;x<9;++x){
        uint32_t offset;
        uint64_t value,expected=UINT64_C(0xa5a5a5a5a5a5a5a5);
        if(x>=2 && x<8 && y>=5 && y<8)
            expected=UINT64_C(0x0123456789ab0000)|((y+1)<<8)|(x-1);
        assert(!osvgpu_mip_texel_offset(&layout,0,x,y,&offset));
        memcpy(&value,mip_copy_b+offset,sizeof(value));
        assert(value==expected);
    }
    free(mip_copy_a);free(mip_copy_b);
}

static HRESULT APIENTRY rg32_allocate_test(HANDLE h, D3DDDICB_ALLOCATE *args)
{
    (void)h;
    assert(args->NumAllocations == 1 && args->pAllocationInfo2);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(desc->format == DXGI_FORMAT_R32G32_FLOAT);
    assert(desc->flags == (OSVGPU_UMD_RESOURCE_TILED_MIPS |
        (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT)));
    assert(desc->width == 1024 && desc->height == 1024 && desc->pitch == 8192);
    assert(desc->allocation_bytes == 8388608 && !info->Flags.Primary);
    info->hAllocation = 992;
    return S_OK;
}

static void test_rg32_blur_prerequisite(void)
{
    osvgpu_umd_adapter adapter = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {.pfnAllocateCb = rg32_allocate_test};
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .adapter = &adapter,
        .callbacks = &callbacks,
    };
    D3D10DDI_HDEVICE h = {&device};
    D3D10DDI_MIPINFO mip = {.TexelWidth = 1024, .TexelHeight = 1024, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_DEFAULT,
        .Format = DXGI_FORMAT_R32G32_FLOAT, .pMipInfoList = &mip,
        .MipLevels = 1, .ArraySize = 1, .SampleDesc = {1, 0},
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET,
    };
    UINT support;
    osvgpu_check_format_support(h, args.Format, &support);
    assert(!support && osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    adapter.adapter_info.features = OSVGPU_UMD_FEATURE_RG32_FLOAT;
    osvgpu_check_format_support(h, args.Format, &support);
    assert(support == (D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE |
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET | D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
    args.ArraySize = 3;
    assert(osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    args.ArraySize = 1;
    args.MipLevels = 2;
    assert(osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    args.MipLevels = 1;
    args.MiscFlags = D3D10_DDI_RESOURCE_MISC_SHARED;
    assert(osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    args.MiscFlags = 0;
    osvgpu_umd_resource resource;
    D3D10DDI_HRESOURCE rh = {&resource};
    osvgpu_create_resource(h, &args, rh, (D3D10DDI_HRTRESOURCE){0});
    assert(resource.allocated && resource.allocation == 992);

    D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = rh, .Format = args.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D.ArraySize = 1,
    };
    D3D10DDIARG_CREATESHADERRESOURCEVIEW srv = {
        .hDrvResource = rh, .Format = args.Format, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipLevels = 1, .ArraySize = 1},
    };
    assert(osvgpu_calc_private_rtv_size(h, &rtv) == sizeof(osvgpu_umd_rtv));
    assert(osvgpu_calc_srv(h, &srv) == sizeof(osvgpu_umd_srv));
    srv.Format = DXGI_FORMAT_R32G32_UINT;
    assert(osvgpu_calc_srv(h, &srv) == (SIZE_T)-1);
    srv.Format = args.Format;
    osvgpu_umd_srv view;
    D3D10DDI_HSHADERRESOURCEVIEW view_h = {&view};
    osvgpu_create_srv(h, &srv, view_h, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    osvgpu_set_resources(h, 5, 1, &view_h);

    osvgpu_umd_shader ps = {0};
    ps.program.srv_mask[0] = 1u << 5;
    ps.array_mask[0] = 1u << 5;
    device.shaders[0] = &ps;
    struct osvgpu_draw_textures textures;
    osvgpu_umd_resource *references[OSVGPU_DRAW_MAX_ALLOCATIONS];
    osvgpu_umd_resource target = {.allocation = 993};
    UINT count = 0;
    BOOL active;
    assert(osvgpu_draw_textures(&device, &textures, references, &count, &target, 0,
        &active) == DXGI_ERROR_UNSUPPORTED && !count);
    ps.array_mask[0] = 0;
    assert(osvgpu_draw_textures(&device, &textures, references, &count, &target, 0,
        &active) == S_OK && active && count == 1 && references[0] == &resource);
    assert(textures.srv_mask[1][0] == (1u << 5) && textures.allocations[1][5] == 0);
    osvgpu_destroy_srv(h, view_h);
    VirtualFree(resource.pixels, 0, MEM_RELEASE);
    puts("RG32F negotiated stock-size allocation, typed views and t5; array shader rejected");
}

static HRESULT APIENTRY rg32_cascade_allocate_test(HANDLE h, D3DDDICB_ALLOCATE *args)
{
    (void)h;
    assert(args->NumAllocations == 1 && args->pAllocationInfo2);
    D3DDDI_ALLOCATIONINFO2 *info = args->pAllocationInfo2;
    const osvgpu_umd_resource_desc *desc = info->pPrivateDriverData;
    assert(desc->format == DXGI_FORMAT_R32G32_FLOAT && !info->Flags.Primary);
    assert(desc->width == 1024 && desc->height == 1024 && desc->pitch == 8192);
    assert(desc->user_address == (UINT64)(ULONG_PTR)info->pSystemMem);
    if (desc->flags) {
        assert(desc->version == OSVGPU_UMD_RESOURCE_TILED_ARRAY_VERSION);
        assert(desc->flags == (OSVGPU_UMD_RESOURCE_TILED_ARRAY | OSVGPU_UMD_RESOURCE_TILED_MIPS |
            (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT) | (3u << OSVGPU_UMD_RESOURCE_LAYER_SHIFT)));
        assert(desc->allocation_bytes == OSVGPU_RG32_ARRAY_MAX_BYTES);
        info->hAllocation = 1501;
    } else {
        assert(desc->version == OSVGPU_UMD_RESOURCE_VERSION && desc->allocation_bytes == 8388608);
        info->hAllocation = 1502;
    }
    return S_OK;
}

static void test_rg32_cascade_storage(void)
{
    const UINT stride = 8388608, row_bytes = 8192, upload_pitch = row_bytes + 16;
    osvgpu_umd_adapter adapter = {0};
    D3DDDI_DEVICECALLBACKS callbacks = {
        .pfnAllocateCb = rg32_cascade_allocate_test, .pfnLockCb = mip_copy_lock,
        .pfnUnlockCb = mip_copy_unlock,
    };
    osvgpu_umd_device device = {
        .magic = OSVGPU_UMD_DEVICE_HANDLE_MAGIC, .adapter = &adapter, .callbacks = &callbacks,
    };
    const D3D10DDI_HDEVICE h = {&device};
    D3D10DDI_MIPINFO mip = {.TexelWidth = 1024, .TexelHeight = 1024, .TexelDepth = 1};
    D3D10DDIARG_CREATERESOURCE args = {
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D10_DDI_USAGE_DEFAULT,
        .Format = DXGI_FORMAT_R32G32_FLOAT, .pMipInfoList = &mip,
        .MipLevels = 1, .ArraySize = 3, .SampleDesc = {1, 0},
        .BindFlags = D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET,
    };
    adapter.adapter_info.features = OSVGPU_UMD_FEATURE_RG32_FLOAT |
        OSVGPU_UMD_FEATURE_TILED_ARRAY | OSVGPU_UMD_FEATURE_ARRAY_SAMPLE;
    assert(osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    adapter.adapter_info.features |= OSVGPU_UMD_FEATURE_RG32_ARRAY_STORAGE;
    assert(osvgpu_calc_private_resource_size(h, &args) == sizeof(osvgpu_umd_resource));
    args.ArraySize = 4;
    assert(osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    args.ArraySize = 3;
    args.MipLevels = 2;
    assert(osvgpu_calc_private_resource_size(h, &args) == (SIZE_T)-1);
    args.MipLevels = 1;

    BYTE *input = malloc((size_t)upload_pitch * 1024 * 3);
    assert(input);
    D3D10_DDIARG_SUBRESOURCE_UP initial[3] = {0};
    for (UINT layer = 0; layer < 3; ++layer) {
        BYTE *slice = input + (size_t)layer * upload_pitch * 1024;
        initial[layer].pSysMem = slice;
        initial[layer].SysMemPitch = upload_pitch;
        for (UINT y = 0; y < 1024; ++y) {
            UINT *row = (UINT *)(slice + y * upload_pitch);
            for (UINT x = 0; x < 1024; ++x) {
                row[2 * x] = 0x3f000000u | (layer << 20) | (y << 10) | x;
                row[2 * x + 1] = 0x40000000u | (layer << 20) | (x << 10) | y;
            }
        }
    }
    args.pInitialDataUP = initial;
    initial[2].SysMemPitch = 4096; /* half a row, taken (card #249) */
    assert(osvgpu_calc_private_resource_size(h, &args) == sizeof(osvgpu_umd_resource));
    initial[2].SysMemPitch = upload_pitch;
    osvgpu_umd_resource resource = {0}, staging = {0};
    const D3D10DDI_HRESOURCE rh = {&resource}, sh = {&staging};
    osvgpu_create_resource(h, &args, rh, (D3D10DDI_HRTRESOURCE){0});
    assert(resource.allocated && resource.allocation == 1501);
    args.Usage = D3D10_DDI_USAGE_STAGING;
    args.BindFlags = 0;
    args.ArraySize = 1;
    args.MapFlags = D3D10_DDI_CPU_ACCESS_READ;
    args.pInitialDataUP = NULL;
    osvgpu_create_resource(h, &args, sh, (D3D10DDI_HRTRESOURCE){0});
    assert(staging.allocated && staging.allocation == 1502);
    mip_copy_a = resource.pixels;
    mip_copy_b = staging.pixels;
    const struct osvgpu_draw_allocation alloc = {
        .gpu_va = UINT64_C(0x12800800000), .bytes = OSVGPU_RG32_ARRAY_MAX_BYTES,
        .width = 1024, .height = 1024, .pitch = row_bytes,
        .format = OSVGPU_DXGI_FORMAT_RG32_FLOAT, .flags = resource.desc.flags,
    };
    D3D10DDIARG_CREATERENDERTARGETVIEW rtv = {
        .hDrvResource = rh, .Format = args.Format,
        .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Tex2D.ArraySize = 1,
    };
    D3D10DDIARG_CREATESHADERRESOURCEVIEW srv = {
        .hDrvResource = rh, .Format = args.Format, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
        .Tex2D = {.MipLevels = 1, .ArraySize = 1},
    };
    UINT tic[8];
    for (UINT layer = 0; layer < 3; ++layer) {
        osvgpu_umd_rtv color = {0};
        osvgpu_umd_srv view = {0};
        D3D10DDI_HRENDERTARGETVIEW ch = {&color};
        D3D10DDI_HSHADERRESOURCEVIEW vh = {&view};
        rtv.Tex2D.FirstArraySlice = srv.Tex2D.FirstArraySlice = layer;
        osvgpu_create_rtv(h, &rtv, ch, (D3D10DDI_HRTRENDERTARGETVIEW){0});
        osvgpu_create_srv(h, &srv, vh, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
        assert(color.resource == &resource && color.mip == 0 && color.layer == layer);
        assert(view.resource == &resource && view.first_layer == layer && view.layer_count == 1);
        struct osvgpu_buffer_view range = osvgpu_array_view(layer, 1, 0, 1);
        assert(!osvgpu_array_texture_header(&alloc, &range, tic));
        assert(tic[0] == 0x70d7ff84 && tic[1] == (UINT)(alloc.gpu_va + stride * layer) &&
            tic[4] == (1023u | (5u << 23) | (7u << 29)) &&
            tic[5] == (1023u | (1u << 31)) && tic[7] == 0);
        assert(osvgpu_copy_region_now(&device, &staging, 0, 0, 0, 0,
            &resource, layer, NULL) == S_OK);
        D3D10DDI_MAPPED_SUBRESOURCE mapped = {0};
        osvgpu_resource_map(h, sh, 0, D3D10_DDI_MAP_READ, 0, &mapped);
        assert(mapped.pData && mapped.RowPitch == row_bytes);
        for (UINT y = 0; y < 1024; ++y)
            assert(!memcmp((const BYTE *)mapped.pData + y * mapped.RowPitch,
                (const BYTE *)initial[layer].pSysMem + y * upload_pitch, row_bytes));
        osvgpu_resource_unmap(h, sh, 0);
        osvgpu_destroy_srv(h, vh);
        osvgpu_destroy_rtv(h, ch);
    }
    rtv.Tex2D.FirstArraySlice = srv.Tex2D.FirstArraySlice = 3;
    assert(osvgpu_calc_private_rtv_size(h, &rtv) == (SIZE_T)-1);
    assert(osvgpu_calc_srv(h, &srv) == (SIZE_T)-1);
    rtv.Tex2D.FirstArraySlice = 0;
    rtv.Tex2D.MipSlice = 1;
    assert(osvgpu_calc_private_rtv_size(h, &rtv) == (SIZE_T)-1);
    srv.Tex2D.FirstArraySlice = 0;
    srv.Tex2D.ArraySize = 3;
    osvgpu_umd_srv full = {0};
    D3D10DDI_HSHADERRESOURCEVIEW full_h = {&full};
    osvgpu_create_srv(h, &srv, full_h, (D3D10DDI_HRTSHADERRESOURCEVIEW){0});
    assert(full.resource == &resource && full.first_layer == 0 && full.layer_count == 3);
    struct osvgpu_buffer_view whole = osvgpu_array_view(0, 3, 0, 1);
    assert(!osvgpu_array_texture_header(&alloc, &whole, tic) &&
        tic[5] == (1023u | (2u << 16) | (1u << 31)));
    osvgpu_set_resources(h, 5, 1, &full_h);
    osvgpu_umd_shader ps = {0};
    ps.program.srv_mask[0] = ps.array_mask[0] = ps.program.sampler_mask = 1u << 5;
    device.shaders[0] = &ps;
    struct osvgpu_draw_textures textures;
    osvgpu_umd_resource *references[OSVGPU_DRAW_MAX_ALLOCATIONS];
    osvgpu_umd_resource unrelated_target = {.allocation = 1503};
    UINT count = 0;
    BOOL active;
    assert(osvgpu_draw_textures(&device, &textures, references, &count, &unrelated_target,
        0, &active) == DXGI_ERROR_UNSUPPORTED && !count);
    osvgpu_destroy_srv(h, full_h);
    const D3D10_DDI_BOX box = {7, 7, 0, 9, 8, 1};
    const UINT patch[4] = {0x3f800000, 0x3f000000, 0x3f800001, 0x3f000001};
    assert(osvgpu_update_mip_resource(&device, &resource, 1, &box, patch, sizeof(patch)) == S_OK);
    memcpy(input + (size_t)upload_pitch * 1024 + 7 * upload_pitch + 7 * 8,
        patch, sizeof(patch));
    for (UINT layer = 0; layer < 3; ++layer) {
        assert(osvgpu_copy_region_now(&device, &staging, 0, 0, 0, 0,
            &resource, layer, NULL) == S_OK);
        for (UINT y = 0; y < 1024; ++y)
            assert(!memcmp(mip_copy_b + y * row_bytes,
                (const BYTE *)initial[layer].pSysMem + y * upload_pitch, row_bytes));
    }
    assert(osvgpu_copy_region_now(&device, &staging, 0, 0, 0, 0,
        &resource, 3, NULL) == E_INVALIDARG);
    VirtualFree(staging.pixels, 0, MEM_RELEASE);
    VirtualFree(resource.pixels, 0, MEM_RELEASE);
    free(input);
    puts("RG32F cascade storage, per-layer RTVs, SRV windows and 24 MiB staging roundtrip passed");
}
