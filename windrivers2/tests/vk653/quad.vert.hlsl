// SPDX-License-Identifier: MIT
struct VertexOutput {
    float4 position : SV_Position;
    [[vk::location(0)]] float2 uv : TEXCOORD0;
};

VertexOutput main([[vk::location(0)]] float4 vertex : POSITION) {
    VertexOutput output;
    float4 clip = vertex * float4(1, -1, 1, 1);
    output.position = clip;
    output.uv = float2(clip.z, 0.5);
    return output;
}
