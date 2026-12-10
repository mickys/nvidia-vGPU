// SPDX-License-Identifier: MIT
#include "osvgpu/draw.h"
#include "osvgpu/texture.h"
#include <stdio.h>

static int frame(uint32_t format, uint32_t raster)
{
    const uint32_t tiled = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT);
    struct osvgpu_wddm_textured_mrt_draw packet = {0};
    struct osvgpu_mip_layout layout;
    if (osvgpu_resource_mip_layout_make(format, 64, 64, 1, &layout)) return 1;
    struct osvgpu_draw_allocation a[] = {
        {0x100000,65536,tiled,64,64,256,28},
        {0x110000,65536,1,240,1,240,0}, {0x120000,65536,1,384,1,384,0},
        {0x130000,65536,1,64,1,64,0}, {0x140000,65536,1,64,1,64,0},
        {0x150000,65536,1,512,1,512,0}, {0x160000,512,0,2,2,256,28},
        {0x170000,65536,tiled,64,64,layout.levels[0].row_bytes,format},
    };
    struct osvgpu_wddm_draw *d = &packet.draw.mrt.draw;
    *d = (struct osvgpu_wddm_draw){.magic=OSVGPU_WDDM_COMMAND_MAGIC,.version=OSVGPU_WDDM_COMMAND_VERSION,
        .operation=OSVGPU_WDDM_COMMAND_TEXTURED_MRT_DRAW,.size=sizeof(packet),.vs=1,.ps=2,
        .vs_bytes=112,.ps_bytes=256,.vs_gprs=24,.ps_gprs=24,.width=64,.height=64,.pitch=256,
        .format=28,.topology=4,.count=3,.instances=2,.first_instance=1,
        .buffer_count=2,.attribute_count=2,.buffers={{3,0,8,0},{4,0,8,0}},
        .attributes={{0,0,0,16,0,0},{1,1,0,16,1,1}},.flags=OSVGPU_DRAW_SCISSOR|raster,
        .scissor={3,4,50,53},.depth_max=0x3f800000,
        .viewport_scale={0x42000000,0xc2000000,0x3f800000},.viewport_offset={0x42000000,0x42000000,0},
        .blend={.enable=1,.write_mask=15,.color_op=1,.color_src=5,.color_dst=6,
                .alpha_op=1,.alpha_src=2,.alpha_dst=1}};
    for (unsigned stage=0; stage<2; ++stage) {
        d->cb_mask[stage]=15;
        for (unsigned slot=0; slot<4; ++slot)
            d->cbufs[stage][slot]=(struct osvgpu_draw_cbuf){5,256,256};
    }
    packet.draw.mrt.target_count=2;
    packet.draw.mrt.additional_targets[0]=7;
    packet.draw.mrt.additional_blend[0]=(struct osvgpu_draw_blend){.enable=1,.write_mask=15,
        .color_op=1,.alpha_op=1,.color_src=2,.color_dst=2,.alpha_src=2,.alpha_dst=2};
    packet.textures.sampler_mask[1]=15;
    packet.textures.srv_mask[1][0]=255;
    for (unsigned slot=0; slot<8; ++slot) packet.textures.allocations[1][slot]=6;
    for (unsigned slot=0; slot<4; ++slot)
        packet.textures.samplers[1][slot]=(struct osvgpu_texture_sampler){.address_u=3,.address_v=3,.address_w=3};
    struct osvgpu_texture_pools pools;
    uint32_t push[4096], reason=0;
    size_t written=0;
    int status=osvgpu_textured_mrt_draw_prepare(&packet,sizeof(packet),a,8,0x180000,&pools,
        push,4096,&written,&reason);
    if (status || !written) fprintf(stderr,"frame format=%u flags=%u status=%d reason=%u words=%zu\n",
        format,raster,status,reason,written);
    return status || !written;
}

static int transfers(uint32_t format, unsigned lanes)
{
    struct osvgpu_mip_layout layout;
    if (osvgpu_resource_mip_layout_make(format,29,17,3,&layout)) return 1;
    struct osvgpu_draw_allocation a = {0x400000,layout.bytes,
        OSVGPU_UMD_RESOURCE_TILED_MIPS|(3u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        29,17,layout.levels[0].row_bytes,format};
    uint32_t tic[8], push[256];
    if (osvgpu_mip_texture_header(&a,1,2,tic) || tic[7] != 0x21 || !tic[0]) return 1;
    for (unsigned i=0; i<layout.count; ++i) {
        const struct osvgpu_mip_level *m=&layout.levels[i];
        osvgpu_twod_surface tiled={.gpu_va=a.gpu_va+m->offset,.tiled=1,.rgba_order=1,
            .width=m->width*lanes,.height=m->height,.pitch=m->row_bytes,.backing_bytes=m->bytes};
        osvgpu_twod_surface linear={.gpu_va=0x500000,.width=tiled.width,.height=m->height,
            .pitch=256,.backing_bytes=256*m->height};
        size_t used=0;
        if (osvgpu_encode_twod_rect(&linear,&tiled,0,0,0,0,tiled.width,tiled.height,0,
            push,256,&used) || used!=OSVGPU_TWOD_COPY_DWORDS ||
            osvgpu_encode_twod_rect(&tiled,&linear,0,0,0,0,tiled.width,tiled.height,0,
            push,256,&used) || used!=OSVGPU_TWOD_COPY_DWORDS) return 1;
        /* The Present conversion uses distinct source and destination color orders. */
        if (push[3]!=0xcf || push[21]!=(0x20046000u|(0x230u>>2)) || push[22]!=0xd5) return 1;
    }
    const uint32_t color[4]={0x3f800000,0x3f000000,0,0x3f800000};
    size_t written=0;
    return osvgpu_encode_c997_tiled_color_clear_rect(a.gpu_va,a.pitch,a.width,a.height,
        layout.bytes,format,NULL,color,push,256,&written) || !written;
}

int main(void)
{
    if (frame(87, OSVGPU_DRAW_CULL_BACK) || frame(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT,
        OSVGPU_DRAW_WIREFRAME | OSVGPU_DRAW_CULL_FRONT) ||
        frame(OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET, OSVGPU_DRAW_FRONT_CCW)) return 1;
    if (transfers(87,1) || transfers(OSVGPU_DXGI_FORMAT_RGBA16_FLOAT,2) ||
        transfers(OSVGPU_STORAGE_FORMAT_R32_FLOAT_TARGET,1)) return 1;
    puts("RESULT d3d12 typed clears mip views transfers and present conversion PASS");
    puts("RESULT d3d12 instancing MRT blends raster CBV SRV sampler encoding PASS");
    return 0;
}
