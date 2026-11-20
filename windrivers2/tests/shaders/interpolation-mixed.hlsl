// SPDX-License-Identifier: MIT
// Match VS output registers to PS input registers for WineD3D.
void vs_main(float4 clip : POSITION, float4 color0 : COLOR0, float4 color1 : COLOR1,
#ifdef REVERSE
             out float4 c1 : COLOR1, out float4 c0 : COLOR0,
#else
             out float4 c0 : COLOR0, out float4 c1 : COLOR1,
#endif
             out float4 position : SV_Position)
{
    position = clip;
    c0 = color0;
    c1 = color1;
}

#ifdef SWAP_MODES
#define COLOR0_MODE noperspective
#define COLOR1_MODE linear
#else
#define COLOR0_MODE linear
#define COLOR1_MODE noperspective
#endif

void ps_main(
#ifdef REVERSE
    COLOR1_MODE float4 c1 : COLOR1, COLOR0_MODE float4 c0 : COLOR0,
#else
    COLOR0_MODE float4 c0 : COLOR0, COLOR1_MODE float4 c1 : COLOR1,
#endif
    out float4 t0 : SV_Target0, out float4 t1 : SV_Target1)
{
#ifdef SWAP_OUTPUTS
    t0 = c1;
    t1 = c0;
#else
    t0 = c0;
    t1 = c1;
#endif
}
