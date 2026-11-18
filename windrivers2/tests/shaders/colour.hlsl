// MIT: minimal interpolated-colour draw fixture for the guest driver.
struct Vertex {
    float4 position : SV_Position;
    float4 colour : COLOR0;
};
Vertex vs_main(float4 position : POSITION, float4 colour : COLOR0)
{
    Vertex output;
    output.position = position;
    output.colour = colour;
    return output;
}
float4 ps_main(Vertex input) : SV_Target0
{
    return input.colour;
}
