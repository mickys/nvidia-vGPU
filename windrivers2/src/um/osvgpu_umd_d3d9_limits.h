/* SPDX-License-Identifier: MIT */
#ifndef OSVGPU_UMD_D3D9_LIMITS_H
#define OSVGPU_UMD_D3D9_LIMITS_H

/* Four consecutive L8 voxels occupy B, G, R and A of a linear BGRA8 texel.
 * An aligned physical pitch keeps every CPU slice contiguous, including NPOT volumes. */
static inline int d3d9_l8_volume_layout(unsigned w,unsigned h,unsigned d,
                                        unsigned *atlas_width,unsigned *atlas_height)
{
    if (!w || !h || !d || w>256 || h>256 || d>256) return 0;
    unsigned bytes=w*h*d;
    unsigned pitch=(bytes+OSVGPU_UMD_ROW_ALIGNMENT-1)&~(OSVGPU_UMD_ROW_ALIGNMENT-1);
    if (pitch>8192) pitch=8192;
    *atlas_width=pitch/4;
    *atlas_height=(bytes+pitch-1)/pitch;
    return 1;
}

static inline float d3d9_depth_bias_units(float normalized,int d16)
{
    return normalized*(d16 ? 65535.f : 16777215.f);
}
#endif
