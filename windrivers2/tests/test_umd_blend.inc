/* SPDX-License-Identifier: MIT */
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
    state.desc.RenderTarget[0].SrcBlend=D3D10_DDI_BLEND_SRC1_COLOR;
    assert(!osvgpu_blend_packet(&d,0,&b) && !memcmp(&saved,&b,sizeof(b)));
    state.desc.RenderTarget[0].SrcBlend=D3D10_DDI_BLEND_ONE;
    state.desc.AlphaToCoverageEnable=TRUE;assert(!osvgpu_blend_packet(&d,0,&b));state.desc.AlphaToCoverageEnable=FALSE;
    uint32_t nan=0x7fc00000;memcpy(&d.blend_factor[0],&nan,4);
    assert(!osvgpu_blend_packet(&d,0,&b));
    state.desc.RenderTarget[0].BlendEnable=FALSE;
    assert(osvgpu_blend_packet(&d,0,&b) && !b.enable && b.write_mask==10 && !b.color_op);
    for(unsigned i=0;i<4;i++)assert(!b.constant[i]);
    state.desc.RenderTarget[0].RenderTargetWriteMask=16;assert(!osvgpu_blend_packet(&d,0,&b));
}
