// SPDX-License-Identifier: MIT
#include "../src/um/vulkan/present_tiled.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

int main()
{
    const unsigned w = 37, h = 19;
    osvgpu_mip_layout layout{};
    assert(!osvgpu_color_mip_layout_make(OSVGPU_ESCAPE_FORMAT_B8G8R8A8_UNORM, w, h, 1, &layout));
    std::vector<uint8_t> src(layout.bytes), out(w*h*4+1, 0x5a);
    for (unsigned y=0; y<h; ++y) for (unsigned x=0; x<w; ++x) {
        uint32_t off;
        assert(!osvgpu_mip_texel_offset(&layout, 0, x, y, &off));
        src[off]=x; src[off+1]=y; src[off+2]=193; src[off+3]=255;
    }
    assert(osvgpu_present_tiled_bgra(layout,src.data(),src.size(),out.data(),out.size(),w,h));
    for (unsigned y=0;y<h;++y) for (unsigned x=0;x<w;++x) {
        const auto *p=&out[4*(y*w+x)];
        assert(p[0]==x && p[1]==y && p[2]==193 && p[3]==255);
    }
    assert(out.back()==0x5a);
    assert(!osvgpu_present_tiled_bgra(layout,src.data(),src.size()-1,out.data(),out.size(),w,h));
    assert(!osvgpu_present_tiled_bgra(layout,src.data(),src.size(),out.data(),out.size()-2,w,h));
    std::puts("PASS vk653 tiled BGRA channels, GOB boundaries, clipped row and span bounds");
}
