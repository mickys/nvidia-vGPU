// MIT: One live varying isolates the pixel input interpolation declaration.
#ifndef INTERPOLATION
#define INTERPOLATION linear
#endif

float4 ps_main(INTERPOLATION float4 colour : COLOR0) : SV_Target0
{
    return colour;
}
