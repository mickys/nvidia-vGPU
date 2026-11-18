// Procedural quad exercises the draw ordinal and a bounded indexed temporary.
float4 vs_main(uint id : SV_InstanceID) : SV_Position
{
    float values[8] = {-1,-1,-1,1,1,-1,1,1};
    return float4(values[id*2], values[id*2+1], 0, 1);
}
