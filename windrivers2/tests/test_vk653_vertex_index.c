// SPDX-License-Identifier: MIT
#include "osvgpu/spirv_graphics.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    struct osvgpu_wddm_spirv_output_draw packet={
        .draw.draw.work.pass.draw={.magic=OSVGPU_WDDM_COMMAND_MAGIC,.version=OSVGPU_WDDM_COMMAND_VERSION,
            .size=sizeof(packet),.operation=OSVGPU_WDDM_COMMAND_SPIRV_OUTPUT_DRAW,
            .vertex_bytes=64,.fragment_bytes=288,.vertex_gprs=8,.fragment_gprs=8,
            .state={.scale={0x41800000,0x41400000,0x3f800000},.offset={0x41800000,0x41400000,0},
                .scissor={0,0,32,24},.vertex_count=3,.stride=16}},
        .draw.draw.work.pass.instances=1,.draw.draw.draw_refs=3,
        .draw.draw.uniform[0]={3,OSVGPU_SPIRV_DRAW_CBUF,0,OSVGPU_SPIRV_UNIFORM_ALIGNMENT},
        .draw.raster={.topology=OSVGPU_SPIRV_TOPOLOGY_TRIANGLE_LIST,.depth_max=0x3f800000},
        .output.blend.write_mask=15
    };
    struct osvgpu_draw_allocation refs[]={
        {0x100000,4096,OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT),32,24,128,OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM},
        {0x110000,4096,OSVGPU_UMD_RESOURCE_BUFFER,192,1,192,0},
        {0x120000,4096,OSVGPU_UMD_RESOURCE_BUFFER,416,1,416,0},
        {0x130000,4096,OSVGPU_UMD_RESOURCE_BUFFER,256,1,256,0}
    };
    uint32_t push[OSVGPU_C997_BACKED_DRAW_MAX_DWORDS];size_t words;
    assert(!osvgpu_encode_c997_spirv_submission(&packet,sizeof(packet),refs,4,1,push,
        OSVGPU_C997_BACKED_DRAW_MAX_DWORDS,&words) && words);
    // The fourth reference must be the dedicated ID constants, never a VB.
    packet.draw.draw.uniform[0].slot=0;
    assert(osvgpu_encode_c997_spirv_submission(&packet,sizeof(packet),refs,4,1,push,
        OSVGPU_C997_BACKED_DRAW_MAX_DWORDS,&words) && !words);
    packet.draw.draw.uniform[0].slot=OSVGPU_SPIRV_DRAW_CBUF;
    assert(osvgpu_encode_c997_spirv_submission(&packet,sizeof(packet),refs,3,1,push,
        OSVGPU_C997_BACKED_DRAW_MAX_DWORDS,&words) && !words);
    puts("PASS vk653 zero vertex buffers, tiled target, ID constant slot and allocation count");
}
