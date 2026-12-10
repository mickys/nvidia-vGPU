float4 main(uint id : SV_VertexID) : SV_Position {
    float x = float(id);
    return float4(4.0*x*(2.0-x)-1.0,2.0*x*(x-1.0)-1.0,0.0,1.0);
}
