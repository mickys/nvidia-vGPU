#ifndef EDGE_FACTOR
#define EDGE_FACTOR 2.0
#endif
#ifndef INSIDE_FACTOR
#define INSIDE_FACTOR 2.0
#endif

struct Point { float4 position : POSITION; };
struct Factors {
    float edge[3] : SV_TessFactor;
    float inside : SV_InsideTessFactor;
};
Factors constants(InputPatch<Point, 3> patch)
{
    Factors factors;
    factors.edge[0] = factors.edge[1] = factors.edge[2] = EDGE_FACTOR;
    factors.inside = INSIDE_FACTOR;
    return factors;
}
[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("constants")]
Point hull(InputPatch<Point, 3> patch, uint id : SV_OutputControlPointID)
{
    return patch[id];
}
[domain("tri")]
float4 domain(Factors factors, float3 uvw : SV_DomainLocation,
        const OutputPatch<Point, 3> patch) : SV_Position
{
    return patch[0].position * uvw.x + patch[1].position * uvw.y + patch[2].position * uvw.z;
}

Point vertex(Point input)
{
    return input;
}

float4 pixel() : SV_Target
{
    return float4(0.125, 0.5, 0.75, 1.0);
}
