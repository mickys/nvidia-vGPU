// SPDX-License-Identifier: MIT
#include "d3d9_shader_frame.hpp"

int main()
{
    int rc=shader_frame(FrameCase::mrtquery,"d3d9-shader-frame-mrtquery");
    return d3d9_verdict("d3d9-shader-frame-mrtquery",rc==0);
}
