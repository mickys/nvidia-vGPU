// SPDX-License-Identifier: MIT
#include "d3d9_shader_frame.hpp"

int main()
{
    int rc=shader_frame(FrameCase::mrtdepth,"d3d9-shader-frame-mrtdepth");
    return d3d9_verdict("d3d9-shader-frame-mrtdepth",rc==0);
}
