// SPDX-License-Identifier: MIT
#ifndef OSVGPU_ARRAY_SAMPLE_PATTERN_H
#define OSVGPU_ARRAY_SAMPLE_PATTERN_H

#include <stdint.h>

enum {
    ARRAY_SAMPLE_WIDTH = 19, ARRAY_SAMPLE_HEIGHT = 9,
    ARRAY_SAMPLE_LAYERS = 4, ARRAY_SAMPLE_MIPS = 5,
    ARRAY_SAMPLE_FIRST_LAYER = 1, ARRAY_SAMPLE_LAYER_COUNT = 2,
    ARRAY_SAMPLE_FIRST_MIP = 1, ARRAY_SAMPLE_MIP_COUNT = 2,
    ARRAY_SAMPLE_B_LAYER = 3, ARRAY_SAMPLE_B_MIP = 4
};

static const char array_sample_hlsl[] =
    "Texture2DArray<float4> tex : register(t3);\n"
    "SamplerState point_clamp : register(s5);\n"
    "float4 vs(uint i : SV_VertexID) : SV_Position {\n"
    "  return float4(i == 1 ? 3 : -1, i == 2 ? -3 : 1, 0, 1);\n"
    "}\n"
    "float4 ps(float4 p : SV_Position) : SV_Target {\n"
    "  return tex.Sample(point_clamp, float3(0.5, p.y * p.y / 16, (p.x - 4.5) / 4));\n"
    "}\n";

static const char flat_sample_hlsl[] =
    "Texture2D<float4> tex : register(t3);\n"
    "SamplerState point_clamp : register(s5);\n"
    "float4 ps(float4 p : SV_Position) : SV_Target {\n"
    "  return tex.Sample(point_clamp, float2(0.5, p.y * p.y / 16));\n"
    "}\n";

#define ARRAY_SAMPLE_FLAT_COLOR UINT32_C(0xffca913b)
static const char array_sample_sequence[] = "ABA BF";

static inline uint32_t array_sample_color(unsigned layer, unsigned mip)
{
    return UINT32_C(0xff000000) | (17 + 53 * layer)
        | ((23 + 43 * mip) << 8) | ((3 + 11 * layer + 7 * mip) << 16);
}

/* At x=6 the layer is 0.5 (ties to 0). At x=10 it is 1.5
 * (ties to 2, clamped to 1). Extreme columns exercise both bounds.
 * Relative mip 0 wins in rows 0/1, 1 wins in rows 2..5, and the
 * derivatives in rows 6/7 request 2 (clamped to 1). */
static inline unsigned array_sample_expected_layer(unsigned x)
{
    return x <= 6 ? 0 : 1;
}

static inline unsigned array_sample_expected_mip(unsigned y)
{
    return y < 2 ? 0 : 1;
}

#endif
