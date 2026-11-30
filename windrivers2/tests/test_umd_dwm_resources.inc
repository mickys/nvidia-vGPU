/* SPDX-License-Identifier: MIT */
/* Card #6: what DWM, the shell and ordinary applications asked this driver to
 * create at logon and in ordinary use, with both display adapters and with the
 * vGPU alone (notes/dwm-resources-20261130.md). Every one was accepted; the
 * rows here keep it so. For each class: its smallest, widest, tallest and
 * largest size, one that is not a power of two, and the sizes that broke
 * earlier builds. */
struct osvgpu_seen_resource {
    UINT dimension, format, width, height, mips, usage, bind, map, misc,
        primary, initial; /* primary: its flags, or ~0u for none */
};
static const struct osvgpu_seen_resource osvgpu_seen_resources[] = {
    {1, 0, 16, 1, 1, 0, 0x1, 0, 0x0, ~0u, 1},
    {1, 0, 186, 1, 1, 0, 0x1, 0, 0x0, ~0u, 1},
    {1, 0, 12, 1, 1, 0, 0x2, 0, 0x0, ~0u, 1},
    {1, 0, 360, 1, 1, 0, 0x2, 0, 0x0, ~0u, 1},
    {1, 0, 16, 1, 1, 0, 0x4, 0, 0x0, ~0u, 0},
    {1, 0, 48, 1, 1, 0, 0x4, 0, 0x0, ~0u, 0},
    {1, 0, 4000, 1, 1, 0, 0x4, 0, 0x0, ~0u, 0},
    {1, 0, 16, 1, 1, 0, 0x4, 0, 0x0, ~0u, 1},
    {1, 0, 240, 1, 1, 0, 0x4, 0, 0x0, ~0u, 1},
    {1, 0, 272, 1, 1, 0, 0x4, 0, 0x0, ~0u, 1},
    {1, 0, 524288, 1, 1, 0, 0x8, 0, 0x0, ~0u, 0},
    {1, 0, 272, 1, 1, 1, 0x4, 0, 0x0, ~0u, 1},
    {1, 0, 31920, 1, 1, 2, 0x1, 1, 0x0, ~0u, 0},
    {1, 0, 1048576, 1, 1, 2, 0x1, 1, 0x0, ~0u, 0},
    {1, 0, 144, 1, 1, 2, 0x1, 1, 0x0, ~0u, 1},
    {1, 0, 16000, 1, 1, 2, 0x2, 1, 0x0, ~0u, 0},
    {1, 0, 32, 1, 1, 2, 0x4, 1, 0x0, ~0u, 0},
    {1, 0, 48, 1, 1, 2, 0x4, 1, 0x0, ~0u, 0},
    {1, 0, 2080, 1, 1, 2, 0x4, 1, 0x0, ~0u, 0},
    {3, 28, 50, 15, 1, 0, 0x8, 0, 0x0, ~0u, 1},
    {3, 28, 87, 31, 1, 0, 0x8, 0, 0x0, ~0u, 1},
    {3, 28, 64, 64, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 28, 192, 64, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 28, 64, 320, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 28, 704, 64, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 28, 704, 160, 1, 0, 0xa8, 0, 0x2, ~0u, 0},
    {3, 28, 800, 544, 1, 0, 0xa8, 0, 0x2, ~0u, 0},
    {3, 87, 16, 16, 1, 0, 0x8, 0, 0x0, ~0u, 0},
    {3, 87, 21, 22, 1, 0, 0x8, 0, 0x0, ~0u, 0},
    {3, 87, 2080, 800, 1, 0, 0x8, 0, 0x0, ~0u, 0},
    {3, 87, 620, 300, 1, 0, 0x8, 0, 0x0, ~0u, 1},
    {3, 87, 2275, 1279, 1, 0, 0x8, 0, 0x0, ~0u, 1},
    {3, 87, 1024, 1, 11, 0, 0x8, 0, 0x0, ~0u, 1},
    {3, 87, 9, 19, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 87, 13, 1280, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 87, 2048, 16, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 87, 1298, 770, 1, 0, 0x28, 0, 0x0, ~0u, 0},
    {3, 87, 32, 32, 1, 0, 0x28, 0, 0x2, ~0u, 0},
    {3, 87, 694, 12, 1, 0, 0x28, 0, 0x2, ~0u, 0},
    {3, 87, 1664, 1216, 1, 0, 0x28, 0, 0x2, ~0u, 0},
    {3, 87, 768, 480, 1, 0, 0x28, 0, 0x2, ~0u, 1},
    {3, 87, 144, 20, 1, 0, 0xa8, 0, 0x0, ~0u, 0},
    {3, 87, 800, 600, 1, 0, 0xa8, 0, 0x0, ~0u, 0},
    {3, 87, 32, 32, 1, 0, 0xa8, 0, 0x2, ~0u, 0},
    {3, 87, 160, 32, 1, 0, 0xa8, 0, 0x2, ~0u, 0},
    {3, 87, 2304, 1280, 1, 0, 0xa8, 0, 0x2, ~0u, 0},
    {3, 87, 800, 600, 1, 0, 0xa8, 0, 0x20000, 0, 0},
    {3, 87, 800, 600, 1, 0, 0xa8, 0, 0x20000, 1, 0},
    {3, 87, 432, 255, 1, 0, 0xa8, 0, 0x20002, ~0u, 0},
    {3, 87, 800, 341, 1, 0, 0xa8, 0, 0x20002, ~0u, 0},
    {3, 87, 772, 555, 1, 0, 0xa8, 0, 0x20002, ~0u, 0},
    {3, 87, 1, 1, 1, 1, 0x8, 0, 0x0, ~0u, 1},
    {3, 87, 8, 4, 1, 3, 0x0, 2, 0x0, ~0u, 0},
    {3, 87, 6, 6, 1, 3, 0x0, 2, 0x0, ~0u, 0},
    {3, 87, 2048, 8, 1, 3, 0x0, 2, 0x0, ~0u, 0},
    {3, 87, 1312, 800, 1, 3, 0x0, 2, 0x0, ~0u, 0},
    {3, 87, 4, 4, 1, 3, 0x0, 3, 0x0, ~0u, 0},
    {3, 87, 6, 5, 1, 3, 0x0, 3, 0x0, ~0u, 0},
    {3, 87, 1642, 1202, 1, 3, 0x0, 3, 0x0, ~0u, 0},
};

static void test_umd_seen_resources(void)
{
    osvgpu_umd_device d={0};d.magic=OSVGPU_UMD_DEVICE_HANDLE_MAGIC;
    D3D10DDI_HDEVICE dh={&d};
    static BYTE texel[4];
    for(size_t i=0;i<ARRAYSIZE(osvgpu_seen_resources);i++){
        const struct osvgpu_seen_resource *seen=&osvgpu_seen_resources[i];
        D3D10DDI_MIPINFO mips[16];
        D3D10_DDIARG_SUBRESOURCE_UP initial[16];
        UINT width=seen->width,height=seen->height;
        assert(seen->mips && seen->mips<=ARRAYSIZE(mips));
        for(UINT level=0;level<seen->mips;level++){
            mips[level]=(D3D10DDI_MIPINFO){width,height,1,width,height,1};
            initial[level]=(D3D10_DDIARG_SUBRESOURCE_UP){
                .pSysMem=texel,
                .SysMemPitch=seen->dimension==D3D10DDIRESOURCE_BUFFER?width:width*4u,
            };
            if(width>1)width>>=1;
            if(height>1)height>>=1;
        }
        DXGI_DDI_PRIMARY_DESC primary={0};
        primary.Flags=seen->primary;
        D3D10DDIARG_CREATERESOURCE desc={
            .pMipInfoList=mips,.ResourceDimension=(D3D10DDIRESOURCE_TYPE)seen->dimension,
            .Usage=seen->usage,.BindFlags=seen->bind,.MapFlags=seen->map,
            .MiscFlags=seen->misc,.Format=(DXGI_FORMAT)seen->format,.SampleDesc.Count=1,
            .MipLevels=seen->mips,.ArraySize=1,
        };
        if(seen->initial)desc.pInitialDataUP=initial;
        if(seen->primary!=~0u)desc.pPrimaryDesc=&primary;
        const SIZE_T size=osvgpu_calc_private_resource_size(dh,&desc);
        if(size!=sizeof(osvgpu_umd_resource))
            fprintf(stderr,"seen resource row %u refused: format %u %ux%u\n",
                (unsigned)i,seen->format,seen->width,seen->height);
        assert(size==sizeof(osvgpu_umd_resource));
    }
}
