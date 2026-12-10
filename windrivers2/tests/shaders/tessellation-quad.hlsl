#ifndef PARTITIONING
#define PARTITIONING "fractional_even"
#endif
#ifndef CONTROL_POINTS
#define CONTROL_POINTS 4
#endif
struct Point { float4 position : POSITION; };
struct Factors { float edge[4] : SV_TessFactor; float inside[2] : SV_InsideTessFactor; };
Factors constants(InputPatch<Point, CONTROL_POINTS> patch)
{
    Factors f;
    f.edge[0] = f.edge[1] = f.edge[2] = f.edge[3] = 2.5;
    f.inside[0] = f.inside[1] = 2.5;
    return f;
}
[domain("quad")]
[partitioning(PARTITIONING)]
[outputtopology("triangle_cw")]
[outputcontrolpoints(CONTROL_POINTS)]
[patchconstantfunc("constants")]
Point hull(InputPatch<Point, CONTROL_POINTS> patch, uint id : SV_OutputControlPointID)
{
    return patch[id];
}
[domain("quad")]
float4 domain(Factors f, float2 uv : SV_DomainLocation,
      const OutputPatch<Point, CONTROL_POINTS> patch) : SV_Position
{
    return lerp(lerp(patch[0].position, patch[1].position, uv.x),
                lerp(patch[2].position, patch[3].position, uv.x), uv.y);
}
