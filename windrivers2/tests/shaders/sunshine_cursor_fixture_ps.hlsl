Texture2D cursor : register(t0);
SamplerState cursor_sampler : register(s0);

float4 main_ps(float2 uv : TEXCOORD0) : SV_Target
{
    return cursor.Sample(cursor_sampler, uv);
}
