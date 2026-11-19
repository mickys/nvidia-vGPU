// SPDX-License-Identifier: MIT
#ifndef OSVGPU_RGBA8_4X_SHADER_H
#define OSVGPU_RGBA8_4X_SHADER_H

/* The right edge bisects the center column of an odd-width viewport.
 * Extend the other two edges beyond the viewport. */
static const char osvgpu_rgba8_4x_shader[] =
    "float4 vs(uint i : SV_VertexID) : SV_Position {"
    "  float values[6] = {0, 3, 0, -3, -4, 0};"
    "  return float4(values[i*2], values[i*2+1], 0, 1);"
    "}"
    "float4 ps() : SV_Target { return float4(1, 0, 0, 1); }";

#endif
