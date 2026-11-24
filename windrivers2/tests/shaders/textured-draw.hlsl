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

float4 ps_lod_constant(VertexOutput v) : SV_Target0
{
    return image.SampleLevel(filtering, v.uv, 1.5);
}

float4 ps_lod_input(float3 uv_lod : TEXCOORD0) : SV_Target0
{
    return image.SampleLevel(filtering, uv_lod.xy, uv_lod.z);
}

float4 ps_lod_temp(float3 uv_lod : TEXCOORD0) : SV_Target0
{
    return image.SampleLevel(filtering, uv_lod.xy, uv_lod.z * 2.0);
}

float4 ps_lod_offset(VertexOutput v) : SV_Target0
{
    return image.SampleLevel(filtering, v.uv, 1.5, int2(1, 0));
}

float4 ps_bias(VertexOutput v) : SV_Target0
{
    return image.SampleBias(filtering, v.uv, 1.5);
}

float4 ps_grad(VertexOutput v) : SV_Target0
{
    return image.SampleGrad(filtering, v.uv, float2(0.125, 0.25), float2(0.5, 0.75));
}

float4 ps_load(int3 position : TEXCOORD0) : SV_Target0
{
    return image.Load(position);
}

Texture2DArray<float4> array_image : register(t3);
Texture2D<float> depth_image : register(t3);
SamplerComparisonState comparison : register(s5);

float4 ps_lod_array(float3 uv_layer : TEXCOORD0) : SV_Target0
{
    return array_image.SampleLevel(filtering, uv_layer, 1.5);
}

float4 ps_cmp(VertexOutput v) : SV_Target0
{
    return depth_image.SampleCmpLevelZero(comparison, v.uv, 0.5);
}

float4 ps_lod_zero(VertexOutput v) : SV_Target0
{
    return image.SampleLevel(filtering, v.uv, 0.0);
}

float4 ps_grad_input(float2 uv : TEXCOORD0, float4 gradients : TEXCOORD1) : SV_Target0
{
    return image.SampleGrad(filtering, uv, gradients.yx, gradients.wz);
}

float4 ps_grad_mixed(float2 uv : TEXCOORD0, float2 dx : TEXCOORD1) : SV_Target0
{
    return image.SampleGrad(filtering, uv, dx * 2.0, float2(0.5, 0.75));
}

float4 ps_grad_mixed_reverse(float2 uv : TEXCOORD0, float2 dy : TEXCOORD1) : SV_Target0
{
    return image.SampleGrad(filtering, uv, float2(0.125, 0.25), dy);
}

float4 ps_grad_offset(VertexOutput v) : SV_Target0
{
    return image.SampleGrad(filtering, v.uv, float2(0.125, 0.25), float2(0.5, 0.75), int2(1, 0));
}

float4 ps_grad_array(float3 uv_layer : TEXCOORD0) : SV_Target0
{
    return array_image.SampleGrad(filtering, uv_layer, float2(0.125, 0.25), float2(0.5, 0.75));
}
