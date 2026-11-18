float4 ps_main(float4 position : SV_Position) : SV_Target
{
    clip(position.x - 32.0);
    return float4(1, 0, 0, 1);
}
