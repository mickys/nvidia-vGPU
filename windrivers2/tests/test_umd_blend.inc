/* SPDX-License-Identifier: MIT */
/* A8, which Direct2D uses for masks, and R8, which Skia uses for its atlas
 * (card #141): to sample or to stage. Mip chains of those two uses are card
 * #248's (test_byte_mip_chains); a render target keeps one level. */
static void test_umd_one_byte(DXGI_FORMAT format)
{
    osvgpu_umd_device d={0};d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE dh={&d};
    const D3D10DDI_MIPINFO mip[2]={{16,16,1,16,16,1},{8,8,1,8,8,1}};
    D3D10DDIARG_CREATERESOURCE desc={
        .pMipInfoList=mip,.ResourceDimension=D3D10DDIRESOURCE_TEXTURE2D,
        .Usage=D3D10_DDI_USAGE_DEFAULT,.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE,
        .Format=format,.SampleDesc.Count=1,.MipLevels=1,.ArraySize=1,
    };
    const SIZE_T admitted=sizeof(osvgpu_umd_resource);
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    BYTE texels[16*16];memset(texels,0x5a,sizeof(texels));
    D3D10_DDIARG_SUBRESOURCE_UP initial={.pSysMem=texels,.SysMemPitch=16};
    desc.pInitialDataUP=&initial;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    initial.SysMemPitch=15; /* shorter than a row, taken (card #249) */
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    desc.pInitialDataUP=NULL;
    /* A render target, with or without sampling (card #170): one level of one
     * 2D texture in default usage, not shared and not mapped. */
    desc.BindFlags=D3D10_DDI_BIND_RENDER_TARGET;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    desc.BindFlags|=D3D10_DDI_BIND_SHADER_RESOURCE;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    const D3D10DDIARG_CREATERESOURCE target=desc;
    for(unsigned refused=0;refused<7;refused++){
        desc=target;
        if(refused==0)desc.MipLevels=2;
        else if(refused==1)desc.ArraySize=2;
        else if(refused==2)desc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
        else if(refused==3)desc.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
        else if(refused==4)desc.ResourceDimension=D3D10DDIRESOURCE_TEXTURE1D;
        else if(refused==5)desc.Usage=D3D10_DDI_USAGE_IMMUTABLE;
        else desc.BindFlags|=D3D10_DDI_BIND_PRESENT;
        assert(osvgpu_calc_private_resource_size(dh,&desc)==(SIZE_T)-1);
    }
    desc=target;
    desc.BindFlags=D3D10_DDI_BIND_SHADER_RESOURCE;
    desc.MipLevels=2;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    desc.MipLevels=1;
    desc.MiscFlags=D3D10_DDI_RESOURCE_MISC_SHARED;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==(SIZE_T)-1);
    desc.MiscFlags=0;
    const D3D10DDI_MIPINFO atlas={2048,2048,1,2048,2048,1};
    desc.pMipInfoList=&atlas;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    desc.pMipInfoList=mip;
    desc.Usage=D3D10_DDI_USAGE_STAGING;desc.BindFlags=0;
    desc.MapFlags=D3D10_DDI_CPU_ACCESS_READ;
    assert(osvgpu_calc_private_resource_size(dh,&desc)==admitted);
    UINT support=0;
    osvgpu_check_format_support(dh,format,&support);
    assert(support==(D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE|
        D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET|D3D10_DDI_FORMAT_SUPPORT_BLENDABLE));
}

static void test_umd_blend(void)
{
    osvgpu_umd_device d={0};d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE dh={&d};struct osvgpu_draw_blend b;
    assert(osvgpu_blend_packet(&d,0,&b) && !b.enable && b.write_mask==15);
    osvgpu_umd_blend state={0};state.magic=OSVGPU_BLEND_MAGIC;state.device=&d;
    state.desc.RenderTarget[0].BlendEnable=TRUE;state.desc.RenderTarget[0].RenderTargetWriteMask=10;
    state.desc.RenderTarget[0].BlendOp=D3D10_DDI_BLEND_OP_ADD;
    state.desc.RenderTarget[0].SrcBlend=D3D10_DDI_BLEND_ONE;state.desc.RenderTarget[0].DestBlend=D3D10_DDI_BLEND_INV_SRC_ALPHA;
    state.desc.RenderTarget[0].BlendOpAlpha=D3D10_DDI_BLEND_OP_REV_SUBTRACT;
    state.desc.RenderTarget[0].SrcBlendAlpha=D3D10_DDI_BLEND_BLEND_FACTOR;
    state.desc.RenderTarget[0].DestBlendAlpha=D3D10_DDI_BLEND_INVBLEND_FACTOR;
    FLOAT factors[4]={-1.0f,0.5f,2.0f,-0.0f};D3D10DDI_HBLENDSTATE bh={&state};
    osvgpu_set_blend_state(dh,bh,factors,UINT_MAX);
    assert(osvgpu_blend_packet(&d,0,&b));
    assert(b.enable && b.write_mask==10 && b.color_op==1 && b.color_src==2 && b.color_dst==6);
    assert(b.alpha_op==3 && b.alpha_src==14 && b.alpha_dst==15);
    assert(b.constant[0]==0 && b.constant[1]==0x3f000000 && b.constant[2]==0x3f800000 && b.constant[3]==0);
    struct osvgpu_draw_blend saved=b;
    /* The pixel shader's second colour, with at most one render target. */
    state.desc.RenderTarget[0].SrcBlend=D3D10_DDI_BLEND_SRC1_COLOR;
    state.desc.RenderTarget[0].DestBlend=D3D10_DDI_BLEND_INV_SRC1_ALPHA;
    d.render_target_count=1;
    assert(osvgpu_blend_packet(&d,0,&b) && b.color_src==16 && b.color_dst==19);
    d.render_target_count=2;b=saved;
    assert(!osvgpu_blend_packet(&d,0,&b) && !memcmp(&saved,&b,sizeof(b)));
    assert(!osvgpu_blend_packet(&d,1,&b) && !memcmp(&saved,&b,sizeof(b)));
    d.render_target_count=0;
    assert(osvgpu_blend_packet(&d,0,&b));
    state.desc.RenderTarget[0].DestBlend=D3D10_DDI_BLEND_INV_SRC_ALPHA;
    state.desc.RenderTarget[0].SrcBlend=D3D10_DDI_BLEND_ONE;
    state.desc.AlphaToCoverageEnable=TRUE;assert(!osvgpu_blend_packet(&d,0,&b));state.desc.AlphaToCoverageEnable=FALSE;
    uint32_t nan=0x7fc00000;memcpy(&d.blend_factor[0],&nan,4);
    assert(!osvgpu_blend_packet(&d,0,&b));
    state.desc.RenderTarget[0].BlendEnable=FALSE;
    assert(osvgpu_blend_packet(&d,0,&b) && !b.enable && b.write_mask==10 && !b.color_op);
    for(unsigned i=0;i<4;i++)assert(!b.constant[i]);
    state.desc.RenderTarget[0].RenderTargetWriteMask=16;assert(!osvgpu_blend_packet(&d,0,&b));
}
