// Typed buffer reads use a resource descriptor without a sampler binding.
Buffer<float4> values : register(t3);
struct VertexOutput { float4 position : SV_Position; };
VertexOutput vs_main(float4 position : POSITION)
{
    VertexOutput v;
    v.position = position;
    return v;
}
float4 ps_main(VertexOutput v) : SV_Target0
{
    return values.Load((uint)v.position.x & 31u);
}
