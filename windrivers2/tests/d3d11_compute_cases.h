/* Shared inputs for the API readback probe and the linked UMD ABI replay. */
enum compute_kind {
    COMPUTE_RAW, COMPUTE_STRUCTURED, COMPUTE_TYPED, COMPUTE_INDIRECT,
    COMPUTE_TEXTURE, COMPUTE_SHARED, COMPUTE_BARRIER, COMPUTE_ATOMIC,
    COMPUTE_APPEND, COMPUTE_CONSUME,
};
struct compute_case {
    const char *name, *profile, *source;
    enum compute_kind kind;
    unsigned expected[4];
};
#define COMPUTE_LANES "[numthreads(1,1,1)] void main(uint3 id:SV_DispatchThreadID) "
#define COMPUTE_RAW_CODE "RWByteAddressBuffer dst:register(u0); " COMPUTE_LANES \
    "{dst.Store(4*id.x,11+3*id.x);}"
#define COMPUTE_STRUCT_CODE "RWStructuredBuffer<uint> dst:register(u0); " COMPUTE_LANES \
    "{dst[id.x]=11+3*id.x;}"
#define COMPUTE_TYPED_CODE "RWBuffer<uint> dst:register(u0); " COMPUTE_LANES "{dst[id.x]=11+3*id.x;}"
#define COMPUTE_SEQUENCE {11,14,17,20}
static const struct compute_case compute_cases[] = {
    {"raw-40", "cs_4_0", COMPUTE_RAW_CODE, COMPUTE_RAW, COMPUTE_SEQUENCE},
    {"structured-40", "cs_4_0", COMPUTE_STRUCT_CODE, COMPUTE_STRUCTURED, COMPUTE_SEQUENCE},
    {"raw-41", "cs_4_1", COMPUTE_RAW_CODE, COMPUTE_RAW, COMPUTE_SEQUENCE},
    {"structured-41", "cs_4_1", COMPUTE_STRUCT_CODE, COMPUTE_STRUCTURED, COMPUTE_SEQUENCE},
    {"raw-50", "cs_5_0", COMPUTE_RAW_CODE, COMPUTE_RAW, COMPUTE_SEQUENCE},
    {"structured-50", "cs_5_0", COMPUTE_STRUCT_CODE, COMPUTE_STRUCTURED, COMPUTE_SEQUENCE},
    {"dispatch-buffer", "cs_5_0", COMPUTE_TYPED_CODE, COMPUTE_TYPED, COMPUTE_SEQUENCE},
    {"dispatch-indirect", "cs_5_0", COMPUTE_TYPED_CODE, COMPUTE_INDIRECT, COMPUTE_SEQUENCE},
    {"texture2d-uav", "cs_5_0",
        "RWTexture2D<uint> dst:register(u0); " COMPUTE_LANES
        "{dst[uint2(id.x%2,id.x/2)]=11+3*id.x;}", COMPUTE_TEXTURE, COMPUTE_SEQUENCE},
    {"groupshared", "cs_5_0",
        "RWBuffer<uint> dst:register(u0); groupshared uint s[4]; "
        "[numthreads(4,1,1)] void main(uint i:SV_GroupIndex) {"
        "s[i]=11+3*i; dst[i]=s[i];}", COMPUTE_SHARED, COMPUTE_SEQUENCE},
    {"group-barrier", "cs_5_0",
        "RWBuffer<uint> dst:register(u0); groupshared uint s[4]; "
        "[numthreads(4,1,1)] void main(uint i:SV_GroupIndex) {"
        "s[i]=11+3*i; GroupMemoryBarrierWithGroupSync(); dst[i]=s[3-i];}",
        COMPUTE_BARRIER, {20,17,14,11}},
    {"interlocked", "cs_5_0",
        "RWBuffer<uint> dst:register(u0); " COMPUTE_LANES
        "{InterlockedAdd(dst[0],id.x+1);}", COMPUTE_ATOMIC, {10,0,0,0}},
    {"append", "cs_5_0",
        "AppendStructuredBuffer<uint> dst:register(u0); " COMPUTE_LANES
        "{dst.Append(11+3*id.x);}", COMPUTE_APPEND, COMPUTE_SEQUENCE},
    {"consume", "cs_5_0",
        "ConsumeStructuredBuffer<uint> src:register(u0); RWBuffer<uint> dst:register(u1); "
        COMPUTE_LANES "{dst[id.x]=src.Consume();}", COMPUTE_CONSUME, COMPUTE_SEQUENCE},
};
#undef COMPUTE_LANES
#undef COMPUTE_RAW_CODE
#undef COMPUTE_STRUCT_CODE
#undef COMPUTE_TYPED_CODE
#undef COMPUTE_SEQUENCE
