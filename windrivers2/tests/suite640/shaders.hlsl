// SPDX-License-Identifier: MIT
struct Input { float3 pos:POSITION; float4 color:COLOR; };
struct V { float4 pos:SV_POSITION; float4 color:COLOR; float2 uv:TEXCOORD; };
V vertex(Input i) {
    V v;
    v.pos=float4(i.pos,1);
    v.color=i.color;
    v.uv=float2(i.pos.x,-i.pos.y)*0.5+0.5;
    return v;
}
cbuffer Constants : register(b0) { float4 param; }
V transformed(Input i) { V v=vertex(i); v.pos.xy=v.pos.xy*param.xy+param.zw; return v; }
V instances(Input i,uint n:SV_InstanceID) {
    V v=vertex(i); v.pos.x=v.pos.x*0.4f+(n?0.5f:-0.5f); return v;
}
// Coverage tests compare every byte exactly, so use UNORM endpoints.
float4 maskColor(V v):SV_Target { return float4(1,0,1,1); }
float4 solid(V v):SV_Target { return float4(1,0.25,0.5,0.5); }
float4 colors(V v):SV_Target { return v.color; }
float4 uniformColor(V v):SV_Target { return param; }
struct Pair { float4 a:SV_Target0; float4 b:SV_Target1; };
Pair pairColor(V v) { Pair p; p.a=float4(1,0,0,1); p.b=float4(0,1,1,1); return p; }
SamplerState samp : register(s0);
Texture2D<float4> tex : register(t0);
float4 point2x2(V v):SV_Target { return tex.SampleLevel(samp,v.uv,0); }
float4 sampled(V v):SV_Target { return tex.SampleLevel(samp,v.uv*3.0-0.75,0); }
float4 mip(V v):SV_Target { return tex.SampleLevel(samp,v.uv,1); }
Texture2DArray<float4> layers : register(t0);
float4 layer(V v):SV_Target { return layers.SampleLevel(samp,float3(v.uv,v.uv.x>=0.5),0); }
TextureCube<float4> cubeTex : register(t0);
float4 face(V v):SV_Target {
    uint i=min(5u,(uint)(v.uv.x*6));
    float3 d=i==0?float3(1,0,0):i==1?float3(-1,0,0):i==2?float3(0,1,0):
        i==3?float3(0,-1,0):i==4?float3(0,0,1):float3(0,0,-1);
    return cubeTex.SampleLevel(samp,d,0);
}
Texture2D<uint4> integers : register(t0);
float4 loaded(V v):SV_Target { return integers.Load(int3(uint2(v.pos.xy)%2,0))/255.0; }
[maxvertexcount(3)]
void passthrough(triangle V input[3],inout TriangleStream<V> stream) {
    [unroll] for(int i=0;i<3;i++) stream.Append(input[i]);
}
