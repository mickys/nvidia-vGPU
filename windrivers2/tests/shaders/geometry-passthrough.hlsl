/* MIT. Compile as gs_4_0 for the compiler ABI probe's --expect-unsupported case. */
struct Vertex
{
    float4 position : SV_Position;
};

[maxvertexcount(3)]
void main(triangle Vertex input[3], inout TriangleStream<Vertex> stream)
{
    stream.Append(input[0]);
    stream.Append(input[1]);
    stream.Append(input[2]);
}
