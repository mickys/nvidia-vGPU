// SPDX-License-Identifier: MIT
cbuffer Params { float4 value; };
struct Vertex { float4 pos : SV_Position; float4 color : COLOR; };
Vertex full(uint id : SV_VertexID) {
    Vertex v;
    v.pos=float4(id==1?3:-1,id==2?3:-1,0.5,1);
    v.color=1; return v;
}
Vertex geometry(float2 pos : POSITION, float4 data : INSTANCE) {
    Vertex v; v.pos=float4(pos.x+data.x,pos.y,0.5,1);
    v.color=float4(data.yzw,1); return v;
}
float4 solid() : SV_Target { return value; }
float4 colored(Vertex v) : SV_Target { return v.color; }
Texture2D tex : register(t0);
SamplerState pointSampler : register(s0);
float4 sample2d(Vertex v) : SV_Target {
    return tex.SampleLevel(pointSampler,v.pos.xy/float2(40,25),value.w);
}
TextureCube cube : register(t1);
float4 face() : SV_Target { return cube.SampleLevel(pointSampler,value.xyz,0); }
struct Routed { float4 pos : SV_Position; uint viewport : SV_ViewportArrayIndex; };
[maxvertexcount(6)]
void route(triangle Vertex vertices[3],inout TriangleStream<Routed> stream) {
    for(uint vp=0;vp<2;vp++){
        for(uint i=0;i<3;i++){Routed o; o.pos=vertices[i].pos;o.viewport=vp;stream.Append(o);}
        stream.RestartStrip();
    }
}
