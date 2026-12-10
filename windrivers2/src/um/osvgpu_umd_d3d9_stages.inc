/* Compile the eight RGB/alpha cascades into a small SM2 pixel program.
 * v0 is diffuse, r0 is the completed stage, r1 is the preceding CURRENT
 * and r2 holds this stage's texture sample. */
typedef struct fixed_channel {
    UINT op, a, b;
} fixed_channel;

typedef struct fixed_stage {
    fixed_channel color, alpha;
    UINT coord;
    int bound; /* 2 selects the single-level L8 volume view. */
} fixed_stage;

static UINT fixed_operand(UINT arg)
{
    switch (arg) {
    case D3DTA_DIFFUSE: return 0x90e40000;
    case D3DTA_CURRENT: return 0x80e40001;
    case D3DTA_TEXTURE: return 0x80e40002;
    default: return 0;
    }
}

static UINT fixed_op(fixed_channel channel, UINT dest, UINT *out, int *samples)
{
    if (channel.op == D3DTOP_DISABLE) {
        channel.op = D3DTOP_SELECTARG1;
        channel.a = D3DTA_CURRENT;
    }
    const int select = channel.op == D3DTOP_SELECTARG1 || channel.op == D3DTOP_SELECTARG2;
    if (!select && channel.op != D3DTOP_MODULATE && channel.op != D3DTOP_ADD) return 0;
    const UINT first = channel.op == D3DTOP_SELECTARG2 ? channel.b : channel.a;
    const UINT a = fixed_operand(first), b = fixed_operand(channel.b);
    if (!a || (!select && !b)) return 0;
    *samples |= first == D3DTA_TEXTURE || (!select && channel.b == D3DTA_TEXTURE);
    out[0] = select ? 0x02000001 : channel.op == D3DTOP_ADD ? 0x03000002 : 0x03000005;
    out[1] = dest | D3DSPDM_SATURATE;
    out[2] = a;
    if (!select) out[3] = b;
    return select ? 3 : 4;
}

enum { FIXED_STAGES=8, FIXED_SHADER_WORDS=11+21*FIXED_STAGES };
static UINT fixed_stage_code(const fixed_stage stages[FIXED_STAGES], UINT code[FIXED_SHADER_WORDS])
{
    UINT ops[FIXED_STAGES][8], lengths[FIXED_STAGES], mask=0, coords=0, count=0;
    for (; count < FIXED_STAGES && stages[count].color.op != D3DTOP_DISABLE; ++count) {
        const fixed_stage *stage = &stages[count];
        int samples = 0;
        UINT rgb = fixed_op(stage->color, 0x80070000, ops[count], &samples);
        if (!rgb) return 0;
        UINT alpha = fixed_op(stage->alpha, 0x80080000, ops[count]+rgb, &samples);
        if (!alpha) return 0;
        if (samples && !stage->bound) break;
        if (samples) {
            if (stage->coord >= FIXED_STAGES) return 0;
            mask |= 1u << count;
            coords |= 1u << stage->coord;
        }
        lengths[count] = rgb + alpha;
    }
    UINT n = 0;
    code[n++] = 0xffff0200;
    code[n++] = 0x0200001f; code[n++] = 0x80000000; code[n++] = 0x900f0000;
    for (UINT i=0; i<FIXED_STAGES; ++i) {
        if (coords & (1u<<i)) {
            code[n++] = 0x0200001f; code[n++] = 0x80000000; code[n++] = 0xb00f0000+i;
        }
        if (mask & (1u<<i)) {
            code[n++] = 0x0200001f; code[n++] = stages[i].bound==2 ? 0xa0000000 : 0x90000000; code[n++] = 0xa00f0800+i;
        }
    }
    code[n++] = 0x02000001; code[n++] = 0x800f0000; code[n++] = 0x90e40000;
    for (UINT i=0; i<count; ++i) {
        if (mask & (1u<<i)) {
            code[n++] = 0x03000042; code[n++] = 0x800f0002;
            code[n++] = 0xb0e40000+stages[i].coord; code[n++] = 0xa0e40800+i;
        }
        code[n++] = 0x02000001; code[n++] = 0x800f0001; code[n++] = 0x80e40000;
        memcpy(code+n, ops[i], lengths[i]*sizeof(*code));
        n += lengths[i];
    }
    code[n++] = 0x02000001; code[n++] = 0x800f0800; code[n++] = 0x80e40000;
    code[n++] = 0xffff;
    return n;
}
