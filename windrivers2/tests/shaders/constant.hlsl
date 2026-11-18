// MIT. Resource-lowering admission regression fixture.
cbuffer Constants : register(b0) { float4 offset; };
float4 vs_main(float4 position : POSITION) : SV_Position { return position + offset; }
