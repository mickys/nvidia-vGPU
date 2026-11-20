// SPDX-License-Identifier: MIT
// Keep COLOR0 at VS output o0 and PS input v0 for WineD3D linkage.
void vs_main(float4 clip : POSITION, float4 color : COLOR0,
             out float4 varyingColor : COLOR0, out float4 position : SV_Position)
{
    position = clip;
    varyingColor = color;
}

#ifndef INTERPOLATION
#define INTERPOLATION linear
#endif

float4 ps_main(INTERPOLATION float4 color : COLOR0) : SV_Target0
{
    return color;
}
