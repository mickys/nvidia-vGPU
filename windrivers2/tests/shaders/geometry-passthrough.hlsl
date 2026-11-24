/* MIT. Compile as gs_4_0 for the compiler ABI probe's --geometry case. */
struct Vertex
{
    float4 position : SV_Position;
};

#ifndef MAX_VERTICES
#define MAX_VERTICES 3
#endif
[maxvertexcount(MAX_VERTICES)]
void main(triangle Vertex input[3], inout TriangleStream<Vertex> stream)
{
    stream.Append(input[0]);
#ifdef REVERSE_WINDING
    stream.Append(input[2]);
    stream.Append(input[1]);
#else
    stream.Append(input[1]);
#ifdef DEGENERATE_TRIANGLE
    stream.Append(input[1]);
#else
    stream.Append(input[2]);
#endif
#endif
#ifdef RESTART_STRIP
    stream.RestartStrip();
#endif
}

/* Matched position-only pipeline for offline draw qualification. */
Vertex vs_main(float4 position : POSITION)
{
    Vertex output;
    output.position = position;
    return output;
}

float4 ps_main() : SV_Target
{
    return float4(1.0, 0.25, 0.0, 1.0);
}
