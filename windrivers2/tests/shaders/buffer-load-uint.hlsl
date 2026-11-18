Buffer<uint4> values : register(t3);
float4 ps_main(float4 position : SV_Position) : SV_Target0
{
    uint4 v = values.Load((uint)position.x & 31u);
    return float4(v.x / 255.0, v.y, v.z, v.w);
}
