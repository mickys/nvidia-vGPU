// Authored failure-path fixture: CB-only interface has no t0/s0 mapping yet.
Texture2D<float4> image : register(t0);
SamplerState filtering : register(s0);
float4 ps_main(float2 uv : TEXCOORD0) : SV_Target0 { return image.Sample(filtering, uv); }
