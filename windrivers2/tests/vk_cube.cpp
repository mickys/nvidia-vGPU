// SPDX-License-Identifier: MIT
#ifdef OSVGPU_WDDM_FIXTURE
#include "vk_cube_fixture.hpp"
#endif
#include "vk_present_scene.hpp"
#include <cmath>

namespace {
void draw_cube(Context &context, Scene &scene, VkPipeline pipeline, unsigned index)
{
    const float angle = 0.38f + 0.27f * index;
    const float c = std::cos(angle), s = std::sin(angle);
    const float rows[16] = {
        0.43f*c, 0, 0.43f*s, 0,
        0.19f*s, -0.46f, -0.19f*c, 0,
        -0.20f*s, -0.08f, 0.20f*c, 0.5f,
        0, 0, 0, 1,
    };
    void *mapped{};
    VK(vkMapMemory(context.dev, scene.transform, 0, sizeof(rows), 0, &mapped));
    std::memcpy(mapped, rows, sizeof(rows));
    vkUnmapMemory(context.dev, scene.transform);

    auto cb = context.begin();
    VkClearValue clear[2]{};
    clear[0].color.float32[3] = 1;
    clear[1].depthStencil.depth = 1;
    VkRenderPassBeginInfo render{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    render.renderPass = scene.pass;
    render.framebuffer = scene.fb;
    render.renderArea = {{0,0}, extent};
    render.clearValueCount = 2;
    render.pClearValues = clear;
    vkCmdBeginRenderPass(cb, &render, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cb, 0, 1, &scene.vb, &offset);
    vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, scene.layout,
                            0, 1, &scene.descriptors, 0, nullptr);
    vkCmdDraw(cb, 36, 1, 0, 0);
    vkCmdEndRenderPass(cb);
    context.submit(cb);
}

#ifndef OSVGPU_WDDM_FIXTURE
uint32_t check_frame(HWND window)
{
    POINT origin{};
    require(ClientToScreen(window, &origin), "ClientToScreen");
    const HDC dc = GetDC(nullptr);
    require(dc != nullptr, "GetDC");
    unsigned textured = 0, background = 0;
    uint32_t checksum = 2166136261u;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            const COLORREF pixel = GetPixel(dc, origin.x + x, origin.y + y);
            textured += pixel == RGB(255,0,255) || pixel == RGB(0,255,255);
            background += pixel == RGB(0,0,0);
            checksum = (checksum ^ pixel) * 16777619u;
        }
    }
    ReleaseDC(nullptr, dc);
    require(textured > 24 && background > 24 &&
            textured + background == width * height, "cube texture or background missing");
    return checksum;
}
#endif
}

int main()
{
    setvbuf(stdout, nullptr, _IONBF, 0);
    try {
        Context context;
        context.open();
        Scene scene(context);
        scene.targets(context.images.front(), 2);
        scene.textured(true);
        const auto pipeline = scene.pipeline(true, true);
        std::vector<VkFramebuffer> framebuffers{scene.fb};
        for (size_t i = 1; i < context.images.size(); ++i) {
            Scene target(context);
            target.targets(context.images[i], 2);
            framebuffers.push_back(target.fb);
        }
#ifndef OSVGPU_WDDM_FIXTURE
        uint32_t previous = 0;
#endif
        for (unsigned frame = 0; frame < 4; ++frame) {
            const auto image = context.acquire();
            scene.fb = framebuffers.at(image);
            draw_cube(context, scene, pipeline, frame);
            context.present(image);
#ifdef OSVGPU_WDDM_FIXTURE
            verify_cube_frame(frame);
#else
            GdiFlush();
            const uint32_t checksum = check_frame(context.hwnd);
            require(!frame || checksum != previous, "rotation did not change presented pixels");
            previous = checksum;
            std::printf("FRAME %u image=%u checksum=%08x\n", frame, image, checksum);
#endif
        }
        std::puts("RESULT vk_cube PASS");
        return 0;
    } catch (const std::exception &error) {
        std::printf("RESULT vk_cube FAIL reason=%s\n", error.what());
        return 1;
    }
}
