// SPDX-License-Identifier: MIT
#include "vk_present_scene.hpp"

namespace {
void frame(Context &c,uint32_t index,unsigned stage) {
    VkImage image=c.images.at(index);Scene scene(c);scene.targets(image,stage);
    if(stage==2) scene.textured();
    VkPipeline pipe=stage?scene.pipeline(stage==2):VK_NULL_HANDLE;
    auto cb=c.begin();
    if(stage==0) {
        transition(cb,image,VK_IMAGE_LAYOUT_UNDEFINED,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,VK_ACCESS_TRANSFER_WRITE_BIT);
        VkClearColorValue red{{1,0,0,1}};vkCmdClearColorImage(cb,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,&red,1,&color);
        transition(cb,image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,VK_ACCESS_TRANSFER_WRITE_BIT,VK_ACCESS_COLOR_ATTACHMENT_READ_BIT|VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
    }
    VkClearValue clear[2]{};clear[0].color.float32[2]=clear[0].color.float32[3]=1;clear[1].depthStencil.depth=1;
    VkRenderPassBeginInfo ri{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};ri.renderPass=scene.pass;ri.framebuffer=scene.fb;
    ri.renderArea={{0,0},extent};if(stage==0){ri.renderArea.offset.x=width/2;ri.renderArea.extent.width=width/2;}
    ri.clearValueCount=stage==2?2:1;ri.pClearValues=clear;
    vkCmdBeginRenderPass(cb,&ri,VK_SUBPASS_CONTENTS_INLINE);
    if(stage)vkCmdBindPipeline(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,pipe);
    if(stage==1)vkCmdDraw(cb,3,1,0,0);
    if(stage==2) {VkDeviceSize offset=0;vkCmdBindVertexBuffers(cb,0,1,&scene.vb,&offset);
        vkCmdBindDescriptorSets(cb,VK_PIPELINE_BIND_POINT_GRAPHICS,scene.layout,0,1,&scene.descriptors,0,nullptr);
        vkCmdDraw(cb,6,1,0,0);vkCmdDraw(cb,6,1,6,0);}
    vkCmdEndRenderPass(cb);c.submit(cb);c.present(index);
    require(check_present_client_pixels(c.hwnd,width,height,[=](int x,int){
        if(!stage)return x<int(width/2)?RGB(255,0,0):RGB(0,0,255);
        if(stage==1)return RGB(0,255,0);
        return x<int(width/2)?RGB(255,0,255):RGB(0,255,255);
    }),"GDI client pixels differ");
}
} // namespace
int main(int argc, char **argv) {
    setvbuf(stdout,nullptr,_IONBF,0);
    const char* steps[]={"clear","vertex_index","sampled_d16"};
    unsigned first=0, end=3;
    if(argc!=1) {
        while(first<3 && !(argc==3 && !std::strcmp(argv[1],"--step") &&
            !std::strcmp(argv[2],steps[first]))) ++first;
        if(first==3) {
            std::puts("usage: vk_tri_653.exe [--step clear|vertex_index|sampled_d16]");
            std::puts("RESULT vk653 FAIL");
            return 2;
        }
        end=first+1;
    }
    unsigned done=first;bool ok=true;
    try {
        Context c;c.open();
        for(;done<end;++done) {
            auto index=c.acquire();
            frame(c,index,done);
            std::printf("RESULT step=%s PASS frame=%u pixels=%u\n",steps[done],done-first+1,width*height);
        }
    } catch(const std::exception& e) {
        ok=false;std::printf("RESULT step=%s FAIL reason=%s\n",steps[done],e.what());++done;
        for(;done<end;++done)std::printf("RESULT step=%s SKIP reason=previous_failure\n",steps[done]);
    }
    if(argc==1) std::printf("RESULT vk653 %s\n",ok?"PASS":"FAIL");
    else std::printf("RESULT vk653_step=%s %s\n",steps[first],ok?"PASS":"FAIL");
    return ok?0:1;
}
