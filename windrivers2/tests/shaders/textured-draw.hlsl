// Nonzero independent slots detect accidental t0/s0 aliasing in native lowering.
Texture2D<float4> image : register(t3);
SamplerState filtering : register(s5);
struct VertexOutput { float4 position : SV_Position; float2 uv : TEXCOORD0; };
VertexOutput vs_main(float4 position : POSITION, float2 uv : TEXCOORD0)
{
    VertexOutput v;
    v.position = position;
    v.uv = uv;
    return v;
}
float4 ps_main(VertexOutput v) : SV_Target0 { return image.Sample(filtering, v.uv); }
