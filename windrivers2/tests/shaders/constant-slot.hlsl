// MIT. Preserve D3D CB register and member/array byte offsets in lowering.
cbuffer Constants : register(b3) { float4 padding; float4 offsets[2]; };
float4 vs_main(float4 position : POSITION) : SV_Position { return position + offsets[1]; }
