#ifndef PARTITIONING
#define PARTITIONING "fractional_odd"
#endif
#ifndef CONTROL_POINTS
#define CONTROL_POINTS 2
#endif
struct Point { float4 position : POSITION; };
struct Factors { float edge[2] : SV_TessFactor; };
Factors constants(InputPatch<Point, CONTROL_POINTS> patch)
{
    Factors f;
    f.edge[0] = 2;
    f.edge[1] = 2.5;
    return f;
}
[domain("isoline")]
[partitioning(PARTITIONING)]
[outputtopology("line")]
[outputcontrolpoints(CONTROL_POINTS)]
[patchconstantfunc("constants")]
Point hull(InputPatch<Point, CONTROL_POINTS> patch, uint id : SV_OutputControlPointID)
{
    return patch[id];
}
[domain("isoline")]
float4 domain(Factors f, float2 uv : SV_DomainLocation,
      const OutputPatch<Point, CONTROL_POINTS> patch) : SV_Position
{
#if CONTROL_POINTS == 1
    return patch[0].position + float4(uv, 0, 0);
#else
    float4 position = lerp(patch[0].position, patch[1].position, uv.x);
    position.y += uv.y;
    return position;
#endif
}
