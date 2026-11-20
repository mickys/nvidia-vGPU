Texture2DArray<float4> array_tex : register(t3);
Texture2DArray<float> depth_tex : register(t3);
Texture2D<float4> flat_tex : register(t3);
SamplerState tex_sampler : register(s5);
SamplerComparisonState cmp_sampler : register(s5);

float4 ps_sample(float3 coord : TEXCOORD0) : SV_Target
{
    return array_tex.Sample(tex_sampler, coord);
}

float4 ps_2d(float3 coord : TEXCOORD0) : SV_Target
{
    return flat_tex.Sample(tex_sampler, coord.xy);
}

float4 ps_even_tie(float2 coord : TEXCOORD0) : SV_Target
{
    return array_tex.Sample(tex_sampler, float3(coord, 2.5));
}

float4 ps_offset(float3 coord : TEXCOORD0) : SV_Target
{
    return array_tex.Sample(tex_sampler, coord, int2(1, -1));
}

float4 ps_level(float3 coord : TEXCOORD0) : SV_Target
{
    return array_tex.SampleLevel(tex_sampler, coord, 1.0);
}

float4 ps_load(float3 coord : TEXCOORD0) : SV_Target
{
    return array_tex.Load(int4(coord, 1));
}

float4 ps_compare(float3 coord : TEXCOORD0) : SV_Target
{
    return depth_tex.SampleCmpLevelZero(cmp_sampler, coord, 0.5);
}

float4 ps_bias(float3 coord : TEXCOORD0) : SV_Target
{
    return array_tex.SampleBias(tex_sampler, coord, 1.0);
}

float4 ps_grad(float3 coord : TEXCOORD0) : SV_Target
{
    return array_tex.SampleGrad(tex_sampler, coord, ddx(coord.xy), ddy(coord.xy));
}
