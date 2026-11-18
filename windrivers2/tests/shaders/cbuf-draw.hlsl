// MIT. Distinct VS b3/member-offset and PS b1 bindings for GPU readback.
struct Vertex { float4 position : SV_Position; float4 colour : COLOR0; };
cbuffer VertexConstants : register(b3) { float4 padding; float4 offsets[2]; };
cbuffer PixelConstants : register(b1) { float4 tint; };
Vertex vs_main(float4 position : POSITION, float4 colour : COLOR0)
{
    Vertex output; output.position=position+offsets[1]; output.colour=colour; return output;
}
float4 ps_main() : SV_Target0 { return tint; }
