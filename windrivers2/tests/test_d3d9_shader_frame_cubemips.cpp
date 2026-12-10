// SPDX-License-Identifier: MIT
#include "d3d9_shader_frame.hpp"

int main()
{
    int rc=shader_frame(FrameCase::cubemips,"d3d9-shader-frame-cubemips");
    return d3d9_verdict("d3d9-shader-frame-cubemips",rc==0);
}
