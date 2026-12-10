#ifndef CONVERT660_SHADER_H
#define CONVERT660_SHADER_H
/* Shared fragment expressions for D3D11 and the host shader execution test.
 * TEX returns gamma-encoded RGB using a linearly filtered, clamped sample. */
#define CONVERT660_SHADER \
"float luma(float3 c) { return dot(c,float3(.2126,.7152,.0722)); }\n" \
"float ycode(float2 p) { return (16.0 + 219.0*luma(TEX(p)))/255.0; }\n" \
"float2 uvcode(float2 p) {\n" \
"  float3 c=(TEX(p)+TEX(p-float2(dx,0.0)))*0.5;\n" \
"  return (float2(128.0,128.0)+112.0*(c.br-luma(c))/float2(.9278,.7874))/255.0;\n" \
"}\n"
#endif
