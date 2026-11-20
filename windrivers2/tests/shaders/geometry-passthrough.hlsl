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
    stream.Append(input[1]);
    stream.Append(input[2]);
#ifdef RESTART_STRIP
    stream.RestartStrip();
#endif
}
