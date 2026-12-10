// SPDX-License-Identifier: MIT
#include "osvgpu/draw.h"
#include "osvgpu/texture.h"
#include <stdio.h>
static int indexed_frame(void)
{
    struct osvgpu_wddm_indexed_draw p={.index_format=57,.index_allocation=4,.base_vertex=1};
    struct osvgpu_draw_allocation a[7] = {
        {0x100000,65536,OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT),64,64,256,28},
        {0x110000,65536,1,240,1,240,0},{0x120000,65536,1,384,1,384,0},
        {0x130000,65536,1,80,1,80,0},{0x140000,65536,1,12,1,12,0},
        {0x150000,65536,1,256,1,256,0},{0x160000,512,0,2,2,256,28}};
    p.draw=(struct osvgpu_wddm_draw){.magic=OSVGPU_WDDM_COMMAND_MAGIC,.version=OSVGPU_WDDM_COMMAND_VERSION,
        .operation=OSVGPU_WDDM_COMMAND_INDEXED_DRAW,.size=sizeof(p),.vs=1,.ps=2,.vs_bytes=112,.ps_bytes=256,
        .vs_gprs=24,.ps_gprs=24,.width=64,.height=64,.pitch=256,.format=28,.topology=4,.first=3,.count=3,.instances=1,
        .cb_mask={1},.cbufs={{{5,0,256}}},.buffer_count=1,.attribute_count=3,.buffers={{3,0,20,0}},
        .attributes={{0,0,0,16,0,0},{1,0,8,16,0,0},{2,0,16,28,0,0}},
        .blend={.enable=1,.write_mask=15,.color_op=1,.color_src=5,.color_dst=6,
                .alpha_op=1,.alpha_src=2,.alpha_dst=6},.flags=OSVGPU_DRAW_SCISSOR,
        .scissor={0,0,64,64},.depth_max=0x3f800000,
        .viewport_scale={0x42000000,0xc2000000,0x3f800000},.viewport_offset={0x42000000,0x42000000,0}};
    p.textures.sampler_mask[1]=p.textures.srv_mask[1][0]=1;
    p.textures.allocations[1][0]=6;
    p.textures.samplers[1][0]=(struct osvgpu_texture_sampler){.min_linear=1,.mag_linear=1,.mip_filter=2,.address_u=3,.address_v=3,.address_w=3};
    struct osvgpu_texture_pools pools;
    uint32_t push[OSVGPU_C997_DRAW_MAX_DWORDS],reason=0;
    size_t written=0;
    size_t total=0;
    for (unsigned draw=0; draw<12; ++draw) {
        p.draw.scissor[0]=4+draw;
        int status=osvgpu_indexed_draw_prepare(&p,sizeof(p),a,7,0x180000,&pools,
            push,OSVGPU_C997_DRAW_MAX_DWORDS,&written,&reason);
        if (status || !written) {
            fprintf(stderr,"indexed draw %u status=%d reason=%u\n", draw,status,reason);
            return 1;
        }
        total+=written;
    }
    return total<=4096;
}

static int copy_surface(osvgpu_twod_surface *src, osvgpu_twod_surface *dst)
{
    uint32_t push[256];
    size_t written=0;
    return osvgpu_encode_twod_rect(src,dst,0,0,0,0,src->width,src->height,0,
        push,256,&written) || written!=OSVGPU_TWOD_COPY_DWORDS;
}

int main(void)
{
    osvgpu_twod_surface upload={.gpu_va=0x200000,.width=2,.height=2,.pitch=256,
        .backing_bytes=512,.rgba_order=1};
    osvgpu_twod_surface font=upload;
    font.gpu_va=0x160000;
    osvgpu_twod_surface target={.gpu_va=0x100000,.width=64,.height=64,.pitch=256,
        .backing_bytes=65536,.rgba_order=1,.tiled=1};
    osvgpu_twod_surface readback=target;
    readback.gpu_va=0x210000;
    readback.tiled=0;
    osvgpu_twod_surface present=readback;
    present.gpu_va=0x220000;
    present.rgba_order=0;
    if (copy_surface(&upload,&font) || indexed_frame() ||
        copy_surface(&target,&readback) || copy_surface(&target,&present)) return 1;
    puts("RESULT ImGui font upload, indexed frame, readback and present encoding PASS");
    return 0;
}
