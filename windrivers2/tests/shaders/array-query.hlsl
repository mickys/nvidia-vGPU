// Size queries on a 2D texture array (card #171). Each returns what the query
// says, as value/255.
Texture2DArray<float4> array_tex : register(t3);
Texture2D<float4> flat_tex : register(t3);
TextureCube<float4> cube_tex : register(t3);
SamplerState tex_sampler : register(s5);

float4 ps_array_size(float4 position : SV_Position) : SV_Target
{
    uint width, height, elements, mips;
    array_tex.GetDimensions(0, width, height, elements, mips);
    return float4(width, height, elements, mips) / 255.0;
}

float4 ps_array_size_sample(float3 coord : TEXCOORD0) : SV_Target
{
    uint width, height, elements, mips;
    array_tex.GetDimensions(0, width, height, elements, mips);
    return array_tex.Sample(tex_sampler, coord) +
        float4(width, height, elements, mips) / 255.0;
}

float4 ps_flat_size(float4 position : SV_Position) : SV_Target
{
    uint width, height, mips;
    flat_tex.GetDimensions(0, width, height, mips);
    return float4(width, height, mips, 0) / 255.0;
}

float4 ps_cube_size(float4 position : SV_Position) : SV_Target
{
    uint width, height, mips;
    cube_tex.GetDimensions(0, width, height, mips);
    return float4(width, height, mips, 0) / 255.0;
}
