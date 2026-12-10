/* SPDX-License-Identifier: MIT */
/* Scalar SM4.x/5 compute subset: one structured DWORD UAV, indexed by
 * DispatchThreadID.x. Track scalar register components as SPIR-V SSA ids.
 * The dispatch check can therefore bound every store before submission. */
struct osvgpu_scalar_cs {
    UINT words[512], used, next, local_x, uav_slot;
    UINT temp[16][4], temp_count;
    BOOL sm5, declared_uav, stored, returned;
};

static BOOL osvgpu_cs_emit(struct osvgpu_scalar_cs *s, const UINT *words, UINT count)
{
    if (count > ARRAYSIZE(s->words) - s->used) return FALSE;
    memcpy(s->words + s->used, words, count * sizeof(UINT));
    s->used += count;
    return TRUE;
}

static BOOL osvgpu_cs_operand(struct osvgpu_scalar_cs *s, const UINT **cursor,
    const UINT *end, BOOL dest, UINT **reg, UINT *value)
{
    if (*cursor == end) return FALSE;
    const UINT token = *(*cursor)++;
    if (token & 0xffc00000u) return FALSE; /* absolute immediate register indices */
    const UINT type = DECODE_D3D10_SB_OPERAND_TYPE(token);
    const UINT dim = DECODE_D3D10_SB_OPERAND_INDEX_DIMENSION(token);
    const UINT select = DECODE_D3D10_SB_OPERAND_4_COMPONENT_SELECTION_MODE(token);
    UINT component = 0;
    if (dest) {
        UINT mask = (token >> 4) & 15;
        if (select || mask != 1) return FALSE;
    } else if (select == D3D10_SB_OPERAND_4_COMPONENT_SELECT_1_MODE ||
               select == D3D10_SB_OPERAND_4_COMPONENT_SWIZZLE_MODE) {
        component = (token >> 4) & 3;
    } else return FALSE;
    if (type == D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID && !dest && !dim && !component) {
        *value = 16; /* extracted global invocation x */
        return TRUE;
    }
    if (type != D3D10_SB_OPERAND_TYPE_TEMP || dim != 1 || *cursor == end) return FALSE;
    const UINT index = *(*cursor)++;
    if (index >= s->temp_count) return FALSE;
    *reg = &s->temp[index][component];
    if (!dest) *value = **reg;
    return dest || *value;
}

static BOOL osvgpu_cs_instruction(struct osvgpu_scalar_cs *s, const UINT *p, const UINT *end)
{
    const UINT token = *p++;
    if (s->returned || token & 0x80000000u) return FALSE;
    const UINT op = token & 0x7ff;
    if (op != D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS && (token & 0x00fff800u)) return FALSE;
    UINT *reg = NULL, *destination = NULL, a = 0, b = 0;
    switch (op) {
    case D3D10_SB_OPCODE_DCL_GLOBAL_FLAGS:
        return p == end;
    case D3D10_SB_OPCODE_DCL_TEMPS:
        if (end-p != 1 || *p > ARRAYSIZE(s->temp)) return FALSE;
        s->temp_count = *p;
        return TRUE;
    case D3D10_SB_OPCODE_DCL_INPUT:
        return end-p == 1 && DECODE_D3D10_SB_OPERAND_TYPE(*p) == D3D11_SB_OPERAND_TYPE_INPUT_THREAD_ID;
    case D3D11_SB_OPCODE_DCL_THREAD_GROUP:
        if (end-p != 3 || !p[0] || p[0] > (s->sm5 ? 1024u : 768u) || p[1] != 1 || p[2] != 1) return FALSE;
        s->local_x = p[0];
        return TRUE;
    case D3D11_SB_OPCODE_DCL_UNORDERED_ACCESS_VIEW_STRUCTURED:
        if (end-p != 3 || DECODE_D3D10_SB_OPERAND_TYPE(p[0]) != D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW ||
            s->declared_uav || p[1] >= (s->sm5 ? 8u : 1u) || p[2] != 4 || (token & 0x00fff800u)) return FALSE;
        s->uav_slot = p[1];
        s->declared_uav = TRUE;
        return TRUE;
    case D3D10_SB_OPCODE_IMUL:
    case D3D10_SB_OPCODE_UMUL:
        if (p == end || DECODE_D3D10_SB_OPERAND_TYPE(*p++) != D3D10_SB_OPERAND_TYPE_NULL)
            return FALSE; /* high half must be discarded */
        /* fall through */
    case D3D10_SB_OPCODE_IADD:
    case D3D10_SB_OPCODE_MOV:
        if (!osvgpu_cs_operand(s, &p, end, TRUE, &destination, &a) ||
            !osvgpu_cs_operand(s, &p, end, FALSE, &reg, &a)) return FALSE;
        if (op == D3D10_SB_OPCODE_MOV) {
            *destination = a;
            return p == end;
        }
        if (!osvgpu_cs_operand(s, &p, end, FALSE, &reg, &b) || p != end) return FALSE;
        *destination = s->next++;
        return osvgpu_cs_emit(s, (UINT[]){(5u << 16) | (op == D3D10_SB_OPCODE_IADD ? 128u : 132u),
            3, *destination, a, b}, 5);
    case D3D11_SB_OPCODE_STORE_STRUCTURED: {
        if (end-p < 6 || DECODE_D3D10_SB_OPERAND_TYPE(p[0]) != D3D11_SB_OPERAND_TYPE_UNORDERED_ACCESS_VIEW ||
            ((p[0] >> 4) & 15) != 1 || !s->declared_uav || p[1] != s->uav_slot) return FALSE;
        p += 2;
        if (!osvgpu_cs_operand(s, &p, end, FALSE, &reg, &a) || a != 16 ||
            end-p < 2 || *p++ != ((D3D10_SB_OPERAND_TYPE_IMMEDIATE32 << 12) | 1u) || *p++) return FALSE;
        if (!osvgpu_cs_operand(s, &p, end, FALSE, &reg, &b) || p != end) return FALSE;
        s->stored = TRUE;
        const UINT address = s->next++;
        return osvgpu_cs_emit(s, (UINT[]){(6u << 16) | 65, 9, address, 12, 10, a,
            (3u << 16) | 62, address, b}, 9);
    }
    case D3D10_SB_OPCODE_RET:
        s->returned = TRUE;
        return p == end;
    default: return FALSE;
    }
}

static BOOL osvgpu_cs_translate(const UINT *code, struct osvgpu_scalar_cs *s)
{
    if (!code || code[0] >> 16 != 5 || ((code[0] & 0xffff) != 0x40 &&
        (code[0] & 0xffff) != 0x41 && (code[0] & 0xffff) != 0x50) ||
        osvgpu_shader_validate_framing(code, code[1])) return FALSE;
    /* SPIR-V 1.3: uint, uvec3, one StorageBuffer runtime array at binding 0.
     * Ids 15 and 16 load GlobalInvocationId and extract its x component. */
#define CS_OP(n, op) (((n) << 16) | (op))
    const UINT prefix[] = {0x07230203,0x00010300,0,0,0,
        CS_OP(2,17),1, CS_OP(3,14),0,1, CS_OP(6,15),5,13,0x6e69616d,0,11,
        CS_OP(6,16),13,17,1,1,1,
        CS_OP(4,71),11,11,28, CS_OP(4,71),6,6,4, CS_OP(3,71),7,2,
        CS_OP(5,72),7,0,35,0, CS_OP(4,71),12,34,0, CS_OP(4,71),12,33,0,
        CS_OP(2,19),1, CS_OP(3,33),2,1, CS_OP(4,21),3,32,0,
        CS_OP(4,23),4,3,3, CS_OP(4,32),5,1,4, CS_OP(3,29),6,3,
        CS_OP(3,30),7,6, CS_OP(4,32),8,12,7, CS_OP(4,32),9,12,3,
        CS_OP(4,43),3,10,0, CS_OP(4,59),5,11,1, CS_OP(4,59),8,12,12,
        CS_OP(5,54),1,13,0,2, CS_OP(2,248),14, CS_OP(4,61),4,15,11,
        CS_OP(5,81),3,16,15,0};
    s->sm5 = (code[0] & 0xffff) == 0x50;
    osvgpu_cs_emit(s, prefix, ARRAYSIZE(prefix));
    s->next = 17;
    for (UINT i = 2; i < code[1];) {
        UINT n = (code[i] >> 24) & 127;
        if (!n || !osvgpu_cs_instruction(s, code+i, code+i+n)) return FALSE;
        i += n;
    }
    s->words[3] = s->next;
    s->words[19] = s->local_x;
    return s->local_x && s->declared_uav && s->stored && s->returned &&
        osvgpu_cs_emit(s, (UINT[]){CS_OP(1,253),CS_OP(1,56)}, 2);
#undef CS_OP
}
