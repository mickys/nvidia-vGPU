// SPDX-License-Identifier: MIT
#include "osvgpu/spirv_graphics.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

// The framebuffer half cleared by LOAD_OP_CLEAR in frame zero of vk_tri_653.
int main(void)
{
    struct osvgpu_wddm_spirv_indexed_pass command = {
        .pass.draw = {.magic=OSVGPU_WDDM_COMMAND_MAGIC, .version=OSVGPU_WDDM_COMMAND_VERSION,
            .size=sizeof(command), .operation=OSVGPU_WDDM_COMMAND_SPIRV_ATTACHMENT_WORK,
            .state.scissor={16,0,32,24}},
        .pass.rgba={0,0,0x3f800000,0x3f800000}
    };
    struct osvgpu_mip_layout layout;
    const uint32_t format=OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM;
    assert(!osvgpu_color_mip_layout_make(format,32,24,1,&layout));
    struct osvgpu_draw_allocation target = {
        .gpu_va=0x100000, .bytes=(layout.bytes+4095u)&~4095u,
        .flags=OSVGPU_UMD_RESOURCE_TILED_MIPS|(1u<<OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        .width=32, .height=24, .pitch=layout.levels[0].row_bytes, .format=format
    };
    uint32_t actual[512], expected[512];
    size_t n=0, m=0;
    assert(!osvgpu_encode_c997_spirv_submission(&command,sizeof(command),&target,1,1,actual,512,&n));
    assert(!osvgpu_encode_c997_tiled_color_clear_rect(target.gpu_va,target.pitch,
        target.width,target.height,(uint32_t)target.bytes,format,
        command.pass.draw.state.scissor,command.pass.rgba,expected,512,&m));
    assert(n && n==m && !memcmp(actual,expected,n*sizeof(*actual)));
    assert(osvgpu_encode_c997_spirv_submission(&command,sizeof(command),&target,1,0,actual,512,&n));
    assert(!n);
    puts("PASS vk653 BGRA render-pass rectangle and writable-target validation");
}
