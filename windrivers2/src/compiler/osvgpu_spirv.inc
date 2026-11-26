/* MIT. The direct input profile is a closed SPIR-V 1.0 grammar. Validate
 * every function, including unselected entries, before handing words to Mesa.
 * Each entry is a single straight-line block with float32/vec4 constants,
 * input loads, FAdd/FSub/FMul, and output stores. IO consists of standalone
 * vec4 variables: vertex position, generic locations 0..15, fragment color 0.
 * Fragment interpolation is smooth at pixel center, with OriginUpperLeft.
 * Resources, additional builtins, and execution modes have no runtime ABI. */
#include "compiler/spirv/spirv.h"

enum {
    SPV_MAX_WORDS = 4096, SPV_MAX_IDS = 1024, SPV_MAX_ENTRIES = 16,
    SPV_MAX_NAME = 63, SPV_POSITION = 17,
};

enum spv_kind {
    SPV_UNDEFINED, SPV_VOID, SPV_FLOAT, SPV_VEC4, SPV_FUNCTION_TYPE,
    SPV_INPUT_PTR, SPV_OUTPUT_PTR, SPV_INPUT, SPV_OUTPUT, SPV_VALUE,
    SPV_FUNCTION, SPV_LABEL,
};

struct spv_id {
    enum spv_kind kind;
    uint16_t type, owner;
    uint8_t decoration, slot;
};

struct spv_entry {
    char name[SPV_MAX_NAME + 1];
    uint32_t function;
    uint64_t interface;
    unsigned interface_start;
    bool origin_upper_left;
};

static int spv_read_entry(const uint32_t *words, unsigned length, uint32_t stage,
    unsigned bound, struct spv_entry *entry)
{
    if (length < 4 || !words[2] || words[2] >= bound)
        return OSVGPU_COMPILE_INVALID;
    if (words[1] != stage)
        return OSVGPU_COMPILE_UNSUPPORTED;
    entry->function = words[2];
    unsigned name_bytes = 0;
    for (unsigned i = 3; i < length; i++) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            unsigned ch = (words[i] >> shift) & 255;
            if (!ch) {
                if (!name_bytes || (words[i] >> shift))
                    return OSVGPU_COMPILE_INVALID;
                entry->interface_start = i + 1;
                return 0;
            }
            if (ch < 0x21 || ch > 0x7e || name_bytes == SPV_MAX_NAME)
                return OSVGPU_COMPILE_UNSUPPORTED;
            entry->name[name_bytes++] = (char)ch;
        }
    }
    return OSVGPU_COMPILE_INVALID;
}

static bool spv_id_is(const struct spv_id *ids, unsigned bound, uint32_t id,
    enum spv_kind kind)
{
    return id && id < bound && ids[id].kind == kind;
}

static bool spv_value_is(const struct spv_id *ids, unsigned bound, uint32_t id,
    uint32_t type, uint32_t owner)
{
    return spv_id_is(ids, bound, id, SPV_VALUE) && ids[id].type == type &&
        (!ids[id].owner || ids[id].owner == owner);
}

static int validate_direct_spirv(const struct osvgpu_spirv_request *in, const char *name,
    uint32_t *inputs, uint32_t *outputs)
{
    const uint32_t *code = in->code;
    const unsigned bound = code[3];
    if (code[0] != SpvMagicNumber || !bound || code[4])
        return OSVGPU_COMPILE_INVALID;
    if (code[1] != 0x00010000 || bound > SPV_MAX_IDS)
        return OSVGPU_COMPILE_UNSUPPORTED;

    const bool fragment = in->stage == OSVGPU_SPIRV_FRAGMENT;
    struct spv_id ids[SPV_MAX_IDS] = {0};
    struct spv_entry entries[SPV_MAX_ENTRIES] = {0};
    const uint32_t *entry_words[SPV_MAX_ENTRIES];
    unsigned entry_count = 0, function_count = 0;
    uint32_t types[SPV_OUTPUT_PTR + 1] = {0};
    uint32_t owner = 0;
    uint64_t io_slots = 0, used = 0, written = 0;
    bool in_block = false, returned = false, function_section = false;
    bool found = false;

    /* Exactly one Shader capability and the Logical GLSL450 memory model. */
    for (unsigned at = 5; at < in->dwords;) {
        const unsigned length = code[at] >> 16;
        if (!length || length > in->dwords - at)
            return OSVGPU_COMPILE_INVALID;
        at += length;
    }
    if (in->dwords < 10)
        return OSVGPU_COMPILE_INVALID;
    if (code[5] != ((2u << 16) | SpvOpCapability) ||
        code[6] != SpvCapabilityShader ||
        code[7] != ((3u << 16) | SpvOpMemoryModel) ||
        code[8] != SpvAddressingModelLogical || code[9] != SpvMemoryModelGLSL450)
        return OSVGPU_COMPILE_UNSUPPORTED;

    enum { ENTRY_POINTS, MODES, DECORATIONS, GLOBALS, FUNCTIONS } section = ENTRY_POINTS;
    for (unsigned at = 10; at < in->dwords;) {
        const uint32_t *w = code + at;
        const unsigned n = w[0] >> 16;
        const unsigned op = w[0] & 65535;
        at += n;

#define REQUIRE(test) do { if (!(test)) return OSVGPU_COMPILE_INVALID; } while (0)
#define IS(id, kind) spv_id_is(ids, bound, id, kind)
#define VALUE(id, type) spv_value_is(ids, bound, id, type, owner)
        if (op == SpvOpEntryPoint) {
            REQUIRE(section == ENTRY_POINTS);
            if (entry_count == SPV_MAX_ENTRIES)
                return OSVGPU_COMPILE_UNSUPPORTED;
            struct spv_entry *entry = &entries[entry_count];
            int status = spv_read_entry(w, n, in->stage, bound, entry);
            if (status) return status;
            for (unsigned i = 0; i < entry_count; i++) {
                REQUIRE(entries[i].function != entry->function);
                REQUIRE(strcmp(entries[i].name, entry->name));
            }
            found |= !strcmp(entry->name, name);
            entry_words[entry_count++] = w;
            continue;
        }
        if (op == SpvOpExecutionMode) {
            REQUIRE(n >= 3 && section <= MODES);
            if (!fragment || w[2] != SpvExecutionModeOriginUpperLeft)
                return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 3);
            unsigned i = 0;
            while (i < entry_count && entries[i].function != w[1]) i++;
            REQUIRE(i < entry_count && !entries[i].origin_upper_left);
            entries[i].origin_upper_left = true;
            section = MODES;
            continue;
        }
        if (op == SpvOpDecorate) {
            REQUIRE(n >= 3 && section <= DECORATIONS);
            if (w[2] != SpvDecorationLocation && w[2] != SpvDecorationBuiltIn)
                return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(n == 4 && w[1] && w[1] < bound && !ids[w[1]].decoration);
            if (w[2] == SpvDecorationLocation && w[3] < 16)
                ids[w[1]].decoration = w[3] + 1;
            else if (w[2] == SpvDecorationBuiltIn && w[3] == SpvBuiltInPosition)
                ids[w[1]].decoration = SPV_POSITION;
            else
                return OSVGPU_COMPILE_UNSUPPORTED;
            section = DECORATIONS;
            continue;
        }

        if (op == SpvOpFunction && !function_section) {
            REQUIRE(entry_count);
            for (unsigned id = 1; id < bound; id++)
                REQUIRE(!ids[id].decoration || IS(id, SPV_INPUT) || IS(id, SPV_OUTPUT));
            for (unsigned i = 0; i < entry_count; i++) {
                struct spv_entry *entry = &entries[i];
                const uint32_t *header = entry_words[i];
                REQUIRE(entry->origin_upper_left == fragment);
                for (unsigned j = entry->interface_start; j < (header[0] >> 16); j++) {
                    uint32_t id = header[j];
                    REQUIRE(IS(id, SPV_INPUT) || IS(id, SPV_OUTPUT));
                    uint64_t slot = UINT64_C(1) << ids[id].slot;
                    REQUIRE(!(entry->interface & slot));
                    entry->interface |= slot;
                }
            }
            function_section = true;
            section = FUNCTIONS;
        } else if (!function_section) {
            section = GLOBALS;
        }

        enum spv_kind kind;
        uint32_t result, type = 0;
        switch (op) {
        case SpvOpTypeVoid:
            REQUIRE(n == 2); kind = SPV_VOID; result = w[1]; break;
        case SpvOpTypeFloat:
            REQUIRE(n == 3);
            if (w[2] != 32) return OSVGPU_COMPILE_UNSUPPORTED;
            kind = SPV_FLOAT; result = w[1]; break;
        case SpvOpTypeVector:
            REQUIRE(n == 4);
            if (!IS(w[2], SPV_FLOAT) || w[3] != 4) return OSVGPU_COMPILE_UNSUPPORTED;
            kind = SPV_VEC4; result = w[1]; break;
        case SpvOpTypeFunction:
            if (n != 3) return OSVGPU_COMPILE_UNSUPPORTED;
            REQUIRE(IS(w[2], SPV_VOID));
            kind = SPV_FUNCTION_TYPE; result = w[1]; break;
        case SpvOpTypePointer:
            REQUIRE(n == 4);
            if ((w[2] != SpvStorageClassInput && w[2] != SpvStorageClassOutput) ||
                !IS(w[3], SPV_VEC4))
                return OSVGPU_COMPILE_UNSUPPORTED;
            kind = w[2] == SpvStorageClassInput ? SPV_INPUT_PTR : SPV_OUTPUT_PTR;
            result = w[1]; break;
        case SpvOpConstant:
            REQUIRE(n == 4 && IS(w[1], SPV_FLOAT) && !function_section);
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpConstantComposite:
            REQUIRE(n == 7 && IS(w[1], SPV_VEC4) && !function_section);
            for (unsigned i = 3; i < n; i++) REQUIRE(VALUE(w[i], types[SPV_FLOAT]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpVariable: {
            REQUIRE(n >= 4 && !function_section);
            if (n != 4 || (w[3] != SpvStorageClassInput && w[3] != SpvStorageClassOutput))
                return OSVGPU_COMPILE_UNSUPPORTED;
            kind = w[3] == SpvStorageClassInput ? SPV_INPUT : SPV_OUTPUT;
            REQUIRE(IS(w[1], kind == SPV_INPUT ? SPV_INPUT_PTR : SPV_OUTPUT_PTR));
            result = w[2];
            REQUIRE(IS(result, SPV_UNDEFINED) && ids[result].decoration);
            unsigned io = ids[result].decoration - 1;
            if ((io == SPV_POSITION - 1 && (fragment || kind == SPV_INPUT)) ||
                (fragment && kind == SPV_OUTPUT && io != 0))
                return OSVGPU_COMPILE_UNSUPPORTED;
            ids[result].slot = io + (kind == SPV_OUTPUT ? 17 : 0);
            uint64_t slot = UINT64_C(1) << ids[result].slot;
            REQUIRE(!(io_slots & slot));
            io_slots |= slot;
            break;
        }
        case SpvOpFunction:
            REQUIRE(n == 5 && !owner && IS(w[1], SPV_VOID) && IS(w[4], SPV_FUNCTION_TYPE));
            if (w[3] != SpvFunctionControlMaskNone) return OSVGPU_COMPILE_UNSUPPORTED;
            result = w[2]; kind = SPV_FUNCTION;
            owner = result;
            in_block = returned = false;
            used = written = 0;
            break;
        case SpvOpLabel:
            REQUIRE(n == 2 && owner && !in_block);
            kind = SPV_LABEL; result = w[1];
            in_block = true;
            break;
        case SpvOpLoad:
            REQUIRE(n == 4 && in_block && !returned && IS(w[1], SPV_VEC4) && IS(w[3], SPV_INPUT));
            used |= UINT64_C(1) << ids[w[3]].slot;
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpFAdd:
        case SpvOpFSub:
        case SpvOpFMul:
            REQUIRE(n == 5 && in_block && !returned);
            REQUIRE((IS(w[1], SPV_FLOAT) || IS(w[1], SPV_VEC4)) &&
                VALUE(w[3], w[1]) && VALUE(w[4], w[1]));
            kind = SPV_VALUE; result = w[2]; type = w[1]; break;
        case SpvOpStore: {
            REQUIRE(n == 3 && in_block && !returned && IS(w[1], SPV_OUTPUT));
            REQUIRE(VALUE(w[2], types[SPV_VEC4]));
            uint64_t slot = UINT64_C(1) << ids[w[1]].slot;
            used |= slot;
            written |= slot;
            continue;
        }
        case SpvOpReturn:
            REQUIRE(n == 1 && in_block && !returned);
            returned = true;
            continue;
        case SpvOpFunctionEnd: {
            REQUIRE(n == 1 && owner && returned);
            unsigned i = 0;
            while (i < entry_count && entries[i].function != owner) i++;
            REQUIRE(i < entry_count && !(used & ~entries[i].interface));
            const uint64_t declared_outputs = entries[i].interface & ~((UINT64_C(1) << 17) - 1);
            const unsigned required_slot = fragment ? 17 : 17 + SPV_POSITION - 1;
            if (!(written & (UINT64_C(1) << required_slot)) || declared_outputs != written)
                return OSVGPU_COMPILE_UNSUPPORTED;
            if (!strcmp(entries[i].name, name)) {
                *inputs = used & UINT32_C(0xffff);
                *outputs = (written >> 17) & UINT32_C(0xffff);
            }
            function_count++;
            in_block = returned = false;
            owner = 0;
            continue;
        }
        default:
            return OSVGPU_COMPILE_UNSUPPORTED;
        }

        REQUIRE(IS(result, SPV_UNDEFINED));
        if (kind <= SPV_OUTPUT_PTR) {
            REQUIRE(!function_section && !types[kind]);
            types[kind] = result;
        }
        ids[result].kind = kind;
        ids[result].type = type;
        ids[result].owner = owner;
    }
    REQUIRE(!owner && entry_count && function_count == entry_count);
#undef VALUE
#undef IS
#undef REQUIRE
    return found ? 0 : OSVGPU_COMPILE_INVALID;
}

static int compile_spirv_stage(const struct osvgpu_spirv_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes,
    uint32_t *inputs, uint32_t *outputs)
{
    if (!in || !out || in->size != sizeof(*in) || in->abi != OSVGPU_SPIRV_ABI ||
        out->size != sizeof(*out) || out->abi != OSVGPU_COMPILER_ABI || out->code ||
        !in->code || (uintptr_t)in->code % sizeof(*in->code) || in->dwords < 5 ||
        !in->entry || !in->entry_bytes || in->entry_bytes > SPV_MAX_NAME ||
        memchr(in->entry, 0, in->entry_bytes))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid SPIR-V compiler request");
    memset(out, 0, sizeof(*out));
    out->size = sizeof(*out);
    out->abi = OSVGPU_COMPILER_ABI;
    if (in->sm != 89 || in->dwords > SPV_MAX_WORDS ||
        (in->stage != OSVGPU_SPIRV_VERTEX && in->stage != OSVGPU_SPIRV_FRAGMENT))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, "Unsupported SPIR-V stage, target or size");

    char name[SPV_MAX_NAME + 1] = {0};
    memcpy(name, in->entry, in->entry_bytes);
    int status = validate_direct_spirv(in, name, inputs, outputs);
    if (status)
        return fail(error, error_bytes, status, status == OSVGPU_COMPILE_INVALID ?
            "Malformed SPIR-V or entry point missing" : "SPIR-V outside the supported graphics profile");
    const uint32_t stage = in->stage == OSVGPU_SPIRV_VERTEX ? OSVGPU_SHADER_VERTEX : OSVGPU_SHADER_PIXEL;
    const char *reason = NULL;
    status = compile_native(in->code, in->dwords, name, stage, 0, false, NULL,
        out, NULL, NULL, &reason, NULL, false);
    if (status)
        return fail(error, error_bytes, status, reason ? reason : "SPIR-V native compilation failed");
    if (out->local_bytes) {
        osvgpu_compiler_free(out);
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED, "SPIR-V native program requires local memory");
    }
    if (error && error_bytes) error[0] = 0;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv(const struct osvgpu_spirv_request *in,
    struct osvgpu_compiled_program *out, char *error, uint32_t error_bytes)
{
    uint32_t inputs, outputs;
    return compile_spirv_stage(in, out, error, error_bytes, &inputs, &outputs);
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_graphics(
    const struct osvgpu_spirv_request *vertex, const struct osvgpu_spirv_request *fragment,
    struct osvgpu_spirv_graphics *out, char *error, uint32_t error_bytes)
{
    if (!out || out->vertex.size != sizeof(out->vertex) ||
        out->fragment.size != sizeof(out->fragment) ||
        out->vertex.abi != OSVGPU_COMPILER_ABI || out->fragment.abi != OSVGPU_COMPILER_ABI ||
        out->vertex.code || out->fragment.code)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid graphics pipeline output");

    out->vertex_inputs = out->vertex_outputs = out->fragment_inputs = 0;
    if (!vertex || !fragment || vertex->stage != OSVGPU_SPIRV_VERTEX ||
        fragment->stage != OSVGPU_SPIRV_FRAGMENT)
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Expected vertex and fragment stages");

    struct osvgpu_spirv_graphics linked = {
        .vertex = { .size = sizeof(linked.vertex), .abi = OSVGPU_COMPILER_ABI },
        .fragment = { .size = sizeof(linked.fragment), .abi = OSVGPU_COMPILER_ABI },
    };
    uint32_t color;
    int status = compile_spirv_stage(vertex, &linked.vertex, error, error_bytes,
        &linked.vertex_inputs, &linked.vertex_outputs);
    if (status) return status;

    status = compile_spirv_stage(fragment, &linked.fragment, error, error_bytes,
        &linked.fragment_inputs, &color);
    if (!status && (linked.fragment_inputs & ~linked.vertex_outputs))
        status = fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Fragment input location missing from vertex outputs");
    if (status) {
        osvgpu_compiler_free(&linked.fragment);
        osvgpu_compiler_free(&linked.vertex);
        return status;
    }
    *out = linked;
    return 0;
}
