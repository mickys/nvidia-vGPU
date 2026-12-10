/* A straight-line, resource-free DXBC executor for the CPU stream-output
 * path. Operands carry raw dwords so mov and capture preserve integer bits.
 * Reject unsupported instructions before locking or modifying destinations. */
enum osvgpu_so_opcode {
    SO_ADD = 0, SO_CUT = 9, SO_EMIT = 19, SO_EMIT_CUT = 20,
    SO_MAD = 50, SO_MOV = 54, SO_MUL = 56, SO_RET = 62,
    SO_DCL_GS_OUTPUT = 92, SO_DCL_GS_INPUT = 93, SO_DCL_MAX_VERTICES = 94,
    SO_DCL_INPUT = 95, SO_DCL_INPUT_SIV = 97,
    SO_DCL_OUTPUT = 101, SO_DCL_OUTPUT_SIV = 103, SO_DCL_TEMPS = 104,
    SO_DCL_FLAGS = 106, SO_EMIT_STREAM = 117, SO_CUT_STREAM = 118,
    SO_EMIT_CUT_STREAM = 119, SO_DCL_STREAM = 143,
};
enum osvgpu_so_operand_type {
    SO_TEMP = 0, SO_INPUT = 1, SO_OUTPUT = 2, SO_IMMEDIATE = 4,
};

typedef struct { UINT word[4]; } osvgpu_so_vector;
typedef struct { osvgpu_so_vector reg[32]; } osvgpu_so_registers;
typedef struct {
    const osvgpu_so_registers *input;
    UINT input_vertices;
    osvgpu_so_registers output, temp;
    UINT input_primitive, output_topology;
    void (*emit)(void *, const osvgpu_so_registers *);
    void (*cut)(void *);
    void *context;
} osvgpu_so_machine;

static FLOAT osvgpu_so_float(UINT word)
{
    FLOAT value;
    memcpy(&value, &word, sizeof(value));
    return value;
}

static BOOL osvgpu_so_operand(const UINT **cursor, const UINT *end,
    osvgpu_so_machine *machine, BOOL destination, osvgpu_so_vector *value,
    osvgpu_so_vector **write, UINT *mask)
{
    if (*cursor == end) return FALSE;
    UINT token = *(*cursor)++;
    UINT type = (token >> 12) & 255, dimensions = (token >> 20) & 3;
    UINT components = token & 3, selection = (token >> 2) & 3;
    UINT modifier = 0;
    if (token & 0x80000000u) {
        if (destination || *cursor == end) return FALSE;
        UINT extended = *(*cursor)++;
        if ((extended & ~0xc0u) != 1) return FALSE;
        modifier = (extended >> 6) & 3;
    }
    /* Only immediate register indices are supported. */
    if (token & 0x7fc00000u) return FALSE;
    if (!destination && type == SO_IMMEDIATE && !dimensions && !modifier &&
        (components == 1 || components == 2)) {
        UINT words = components == 1 ? 1 : 4;
        if (end - *cursor < words) return FALSE;
        for (UINT i = 0; i < 4; ++i) value->word[i] = (*cursor)[words == 1 ? 0 : i];
        *cursor += words;
        return TRUE;
    }
    if (components != 2 || !dimensions || dimensions > 2 || end - *cursor < dimensions)
        return FALSE;
    UINT vertex = dimensions == 2 ? *(*cursor)++ : 0;
    UINT reg = *(*cursor)++;
    if (reg >= 32) return FALSE;
    osvgpu_so_vector *writable = NULL;
    const osvgpu_so_vector *source;
    switch (type) {
    case SO_INPUT:
        if (destination || dimensions != (machine->input_vertices ? 2 : 1) ||
            vertex >= (machine->input_vertices ? machine->input_vertices : 1))
            return FALSE;
        source = &machine->input[vertex].reg[reg];
        break;
    case SO_TEMP:
    case SO_OUTPUT:
        if (dimensions != 1) return FALSE;
        writable = type == SO_TEMP ? &machine->temp.reg[reg] : &machine->output.reg[reg];
        source = writable;
        break;
    default: return FALSE;
    }
    if (destination) {
        *mask = (token >> 4) & 15;
        *write = writable;
        return selection == 0 && *mask != 0;
    }
    if (selection != 1 && selection != 2) return FALSE;
    for (UINT i = 0; i < 4; ++i) {
        UINT lane = (token >> (4 + (selection == 1 ? 2 * i : 0))) & 3;
        UINT bits = source->word[lane];
        if (modifier & 2) bits &= 0x7fffffffu;
        if (modifier & 1) bits ^= 0x80000000u;
        value->word[i] = bits;
    }
    return TRUE;
}

static BOOL osvgpu_so_execute(const UINT *code, osvgpu_so_machine *machine)
{
    for (UINT i = 2; i < code[1];) {
        const UINT token = code[i];
        const UINT length = (token >> 24) & 127, op = token & 2047;
        if (!length || length > code[1] - i || token >> 31) return FALSE;
        const UINT *cursor = code + i + 1, *end = code + i + length;
        i += length;
        UINT sources;
        switch (op) {
        case SO_DCL_INPUT: case SO_DCL_INPUT_SIV:
        case SO_DCL_OUTPUT: case SO_DCL_OUTPUT_SIV: case SO_DCL_FLAGS:
        case SO_DCL_MAX_VERTICES:
            continue;
        case SO_DCL_TEMPS:
            if (length != 2 || *cursor > 32) return FALSE;
            continue;
        case SO_DCL_GS_INPUT:
            machine->input_primitive = (token >> 11) & 63;
            continue;
        case SO_DCL_GS_OUTPUT:
            machine->output_topology = (token >> 11) & 127;
            continue;
        case SO_DCL_STREAM:
        case SO_EMIT_STREAM: case SO_CUT_STREAM: case SO_EMIT_CUT_STREAM:
            if (length != 3 || cursor[0] != 0x00110000 || cursor[1] != 0)
                return FALSE;
            if (op == SO_DCL_STREAM) continue;
            /* Stream zero has the same behavior as an SM4 instruction. */
            /* fall through */
        case SO_EMIT: case SO_CUT: case SO_EMIT_CUT:
            if (!machine->input_vertices) return FALSE;
            if (op != SO_CUT && op != SO_CUT_STREAM) {
                if (machine->emit) machine->emit(machine->context, &machine->output);
                memset(&machine->output, 0, sizeof(machine->output));
            }
            if (op != SO_EMIT && op != SO_EMIT_STREAM && machine->cut)
                machine->cut(machine->context);
            continue;
        case SO_RET:
            return length == 1 && i == code[1];
        case SO_MOV: sources = 1; break;
        case SO_ADD: case SO_MUL: sources = 2; break;
        case SO_MAD: sources = 3; break;
        default: return FALSE;
        }
        if (token & 0x00fff800u) return FALSE;
        osvgpu_so_vector *destination;
        UINT mask;
        if (!osvgpu_so_operand(&cursor, end, machine, TRUE, NULL, &destination, &mask))
            return FALSE;
        osvgpu_so_vector src[3];
        for (UINT j = 0; j < sources; ++j)
            if (!osvgpu_so_operand(&cursor, end, machine, FALSE, &src[j], NULL, NULL))
                return FALSE;
        if (cursor != end) return FALSE;
        for (UINT lane = 0; lane < 4; ++lane) {
            if (!(mask & (1u << lane))) continue;
            if (op == SO_MOV) {
                destination->word[lane] = src[0].word[lane];
                continue;
            }
            FLOAT a = osvgpu_so_float(src[0].word[lane]), b = osvgpu_so_float(src[1].word[lane]);
            FLOAT value = op == SO_ADD ? a + b : a * b;
            if (op == SO_MAD) value += osvgpu_so_float(src[2].word[lane]);
            memcpy(&destination->word[lane], &value, sizeof(value));
        }
    }
    return FALSE;
}
