#include "osvgpu_spirv_physical_probe.inc"

/* MIT. Closed SPIR-V 1.0 compute profile. The single entry has one block
 * with uint32 constants, IAdd/ISub/IMul and one store through member zero.
 * The fixed set 0/binding 0 BufferBlock contains one aligned uint32 at
 * byte offset 0..252. Local size and dispatch dimensions are all one. */
struct compute_spv {
    const uint32_t *next, *end;
    unsigned bound;
    bool defined[SPV_MAX_IDS], values[SPV_MAX_IDS];
};

static const uint32_t *compute_take(struct compute_spv *s, unsigned op, unsigned words)
{
    if (s->end - s->next < words || s->next[0] != ((words << 16) | op))
        return NULL;
    const uint32_t *insn = s->next;
    s->next += words;
    return insn;
}

static bool compute_define(struct compute_spv *s, uint32_t id)
{
    if (!id || id >= s->bound || s->defined[id])
        return false;
    s->defined[id] = true;
    return true;
}

static bool compute_value(const struct compute_spv *s, uint32_t id)
{
    return id < s->bound && s->values[id];
}

static int validate_compute_spirv(const struct osvgpu_spirv_request *in, const char *name,
    struct osvgpu_spirv_compute *result)
{
    const uint32_t *code = in->code;
    if (code[0] != SpvMagicNumber || !code[3] || code[4])
        return OSVGPU_COMPILE_INVALID;
    if (code[1] != 0x00010000 || code[3] > SPV_MAX_IDS)
        return OSVGPU_COMPILE_UNSUPPORTED;
    struct compute_spv s = { .next = code + 5, .end = code + in->dwords, .bound = code[3] };
    const uint32_t *p;
#define TAKE(op, words) compute_take(&s, SpvOp##op, words)
#define REQUIRE(x) do { if (!(x)) return OSVGPU_COMPILE_UNSUPPORTED; } while (0)
    REQUIRE((p = TAKE(Capability, 2)) && p[1] == SpvCapabilityShader);
    REQUIRE((p = TAKE(MemoryModel, 3)) && p[1] == SpvAddressingModelLogical &&
        p[2] == SpvMemoryModelGLSL450);
    REQUIRE(s.next != s.end);
    unsigned entry_words = s.next[0] >> 16;
    REQUIRE(entry_words >= 4 && (p = TAKE(EntryPoint, entry_words)));
    struct spv_entry entry = {0};
    int status = spv_read_entry(p, entry_words, OSVGPU_SPIRV_COMPUTE, s.bound, &entry);
    if (status) return status;
    if (strcmp(entry.name, name))
        return OSVGPU_COMPILE_INVALID;
    REQUIRE(entry.interface_start == entry_words);
    REQUIRE((p = TAKE(ExecutionMode, 6)) && p[1] == entry.function &&
        p[2] == SpvExecutionModeLocalSize && p[3] == 1 && p[4] == 1 && p[5] == 1);

    /* Annotation order is immaterial, but each required decoration is unique. */
    uint32_t block = 0, member = 0, set = 0, binding = 0, offset = 0;
    for (unsigned i = 0; i < 4; ++i) {
        if ((p = TAKE(MemberDecorate, 5))) {
            REQUIRE(!member && p[1] && p[2] == 0 && p[3] == SpvDecorationOffset &&
                p[4] <= 252 && p[4] % 4 == 0);
            member = p[1];
            offset = p[4];
        } else if ((p = TAKE(Decorate, 3))) {
            REQUIRE(!block && p[1] && p[2] == SpvDecorationBufferBlock);
            block = p[1];
        } else {
            REQUIRE((p = TAKE(Decorate, 4)) && p[1] && p[3] == 0);
            if (p[2] == SpvDecorationDescriptorSet) {
                REQUIRE(!set);
                set = p[1];
            } else {
                REQUIRE(!binding && p[2] == SpvDecorationBinding);
                binding = p[1];
            }
        }
    }
    REQUIRE(block && block == member && set && set == binding);
    REQUIRE((p = TAKE(TypeVoid, 2)) && compute_define(&s, p[1]));
    uint32_t void_type = p[1];
    REQUIRE((p = TAKE(TypeFunction, 3)) && compute_define(&s, p[1]) && p[2] == void_type);
    uint32_t fn_type = p[1];
    REQUIRE((p = TAKE(TypeInt, 4)) && compute_define(&s, p[1]) && p[2] == 32 && !p[3]);
    uint32_t uint_type = p[1];
    REQUIRE((p = TAKE(TypeStruct, 3)) && p[1] == block && compute_define(&s, block) &&
        p[2] == uint_type);
    REQUIRE((p = TAKE(TypePointer, 4)) && compute_define(&s, p[1]) &&
        p[2] == SpvStorageClassUniform && p[3] == block);
    uint32_t block_ptr = p[1];
    REQUIRE((p = TAKE(TypePointer, 4)) && compute_define(&s, p[1]) &&
        p[2] == SpvStorageClassUniform && p[3] == uint_type);
    uint32_t uint_ptr = p[1];
    REQUIRE((p = TAKE(Variable, 4)) && p[1] == block_ptr && p[2] == set &&
        compute_define(&s, set) && p[3] == SpvStorageClassUniform);

    bool zero[SPV_MAX_IDS] = {0};
    while ((p = TAKE(Constant, 4))) {
        REQUIRE(p[1] == uint_type && compute_define(&s, p[2]));
        s.values[p[2]] = true;
        zero[p[2]] = p[3] == 0;
    }
    REQUIRE((p = TAKE(Function, 5)) && p[1] == void_type && p[2] == entry.function &&
        compute_define(&s, p[2]) && !p[3] && p[4] == fn_type);
    REQUIRE((p = TAKE(Label, 2)) && compute_define(&s, p[1]));
    while ((p = TAKE(IAdd, 5)) || (p = TAKE(ISub, 5)) || (p = TAKE(IMul, 5))) {
        REQUIRE(p[1] == uint_type && compute_define(&s, p[2]) &&
            compute_value(&s, p[3]) && compute_value(&s, p[4]));
        s.values[p[2]] = true;
    }
    REQUIRE((p = TAKE(AccessChain, 5)) && p[1] == uint_ptr && compute_define(&s, p[2]) &&
        p[3] == set && p[4] < s.bound && zero[p[4]]);
    uint32_t address = p[2];
    REQUIRE((p = TAKE(Store, 3)) && p[1] == address && compute_value(&s, p[2]));
    REQUIRE(TAKE(Return, 1) && TAKE(FunctionEnd, 1) && s.next == s.end);
#undef TAKE
#undef REQUIRE
    result->storage_set = 0;
    result->storage_binding = 0;
    result->address_cb = 0;
    result->address_cb_offset = 0;
    result->storage_offset = offset;
    result->storage_min_bytes = offset + 4;
    for (unsigned i = 0; i < 3; ++i)
        result->dispatch_groups[i] = 1;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_compute(
    const struct osvgpu_spirv_request *in, struct osvgpu_spirv_compute *out,
    char *error, uint32_t error_bytes)
{
    if (!in || !out || in->size != sizeof(*in) || in->abi != OSVGPU_SPIRV_ABI ||
        out->program.size != sizeof(out->program) || out->program.abi != OSVGPU_COMPILER_ABI ||
        out->program.code || !in->code || (uintptr_t)in->code % sizeof(*in->code) ||
        in->dwords < 5 || !in->entry || !in->entry_bytes || in->entry_bytes > SPV_MAX_NAME ||
        memchr(in->entry, 0, in->entry_bytes))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid compute compiler request");
    struct osvgpu_spirv_compute result = {
        .program = { .size = sizeof(result.program), .abi = OSVGPU_COMPILER_ABI },
    };
    *out = result;
    if (in->sm != 89 || in->stage != OSVGPU_SPIRV_COMPUTE || in->dwords > SPV_MAX_WORDS)
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Unsupported compute stage, target or size");
    char name[SPV_MAX_NAME + 1] = {0};
    memcpy(name, in->entry, in->entry_bytes);
    struct spv_plain_module plain;
    int status = spv_strip_non_semantic(in, &plain, &in);
    if (!status)
        status = validate_compute_spirv(in, name, &result);
    if (status)
        return fail(error, error_bytes, status, status == OSVGPU_COMPILE_INVALID ?
            "Malformed SPIR-V or compute entry point missing" : "SPIR-V outside the bounded compute profile");

    const char *reason = NULL;
    status = compile_native(in->code, in->dwords, name, OSVGPU_SHADER_COMPUTE, 0, false, NULL,
        &result.program, NULL, NULL, NULL, &reason, &result, false, NULL, NULL, NULL, NULL);
    if (status)
        return fail(error, error_bytes, status, reason ? reason : "SPIR-V compute compilation failed");
    *out = result;
    if (error && error_bytes) error[0] = 0;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_physical_store(
    const struct osvgpu_spirv_request *in, struct osvgpu_compiled_program *out,
    char *error, uint32_t error_bytes)
{
    if (!in || !out || in->size != sizeof(*in) || in->abi != OSVGPU_SPIRV_ABI ||
        out->size != sizeof(*out) || out->abi != OSVGPU_COMPILER_ABI || out->code ||
        !in->code || (uintptr_t)in->code % sizeof(*in->code) ||
        in->dwords < 5 || !in->entry || !in->entry_bytes ||
        in->entry_bytes > SPV_MAX_NAME || memchr(in->entry, 0, in->entry_bytes))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid physical store compiler request");

    struct osvgpu_spirv_compute result = {
        .program = { .size = sizeof(result.program), .abi = OSVGPU_COMPILER_ABI },
    };
    *out = result.program;
    char name[SPV_MAX_NAME + 1] = {0};
    memcpy(name, in->entry, in->entry_bytes);
    struct spv_plain_module plain;
    if (in->sm != 89 || in->stage != OSVGPU_SPIRV_COMPUTE || in->dwords > SPV_MAX_WORDS ||
        spv_strip_non_semantic(in, &plain, &in) ||
        !osvgpu_physical_store_probe(in->code, in->dwords, name))
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "SPIR-V outside the bounded physical store profile");

    const char *reason = NULL;
    const int status = compile_native(in->code, in->dwords, name,
        OSVGPU_SHADER_COMPUTE, 0, false, NULL, &result.program, NULL, NULL, NULL,
        &reason, &result, true, NULL, NULL, NULL, NULL);
    if (status)
        return fail(error, error_bytes, status,
            reason ? reason : "Physical store compilation failed");
    *out = result.program;
    if (error && error_bytes) error[0] = 0;
    return 0;
}

OSVGPU_COMPILER_API int osvgpu_compiler_compile_spirv_compute_profile(
    const struct osvgpu_spirv_request *in, struct osvgpu_spirv_compute_profile *out,
    char *error, uint32_t error_bytes)
{
    if (!in || !out || in->size != sizeof(*in) || in->abi != OSVGPU_SPIRV_ABI ||
        out->size != sizeof(*out) ||
        (out->abi != OSVGPU_SPIRV_COMPUTE_PROFILE_ABI &&
         out->abi != OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI &&
         out->abi != OSVGPU_SPIRV_COMPUTE_GENERAL_PROFILE_ABI &&
         out->abi != OSVGPU_SPIRV_COMPUTE_IMAGE_PROFILE_ABI) ||
        out->native.program.size != sizeof(out->native.program) ||
        out->native.program.abi != OSVGPU_COMPILER_ABI || out->native.program.code ||
        !in->code || (uintptr_t)in->code % sizeof(*in->code) ||
        in->dwords < 5 || !in->entry || !in->entry_bytes ||
        in->entry_bytes > SPV_MAX_NAME || memchr(in->entry, 0, in->entry_bytes))
        return fail(error, error_bytes, OSVGPU_COMPILE_INVALID, "Invalid compute profile request");

    struct osvgpu_spirv_compute_profile result = {
        .size = sizeof(result), .abi = out->abi,
        .native.program = {.size = sizeof(result.native.program), .abi = OSVGPU_COMPILER_ABI},
    };
    *out = result;
    if (in->sm != 89 || in->stage != OSVGPU_SPIRV_COMPUTE || in->dwords > SPV_MAX_WORDS)
        return fail(error, error_bytes, OSVGPU_COMPILE_UNSUPPORTED,
            "Unsupported compute stage, target or size");
    char name[SPV_MAX_NAME + 1] = {0};
    memcpy(name, in->entry, in->entry_bytes);
    uint32_t inputs, outputs;
    struct spv_plain_module plain;
    int status = spv_strip_non_semantic(in, &plain, &in);
    if (!status)
        status = validate_direct_spirv(in, name, &inputs, &outputs, &result.constants,
            false, NULL, &result);
    if (status)
        return fail(error, error_bytes, status, "SPIR-V outside the compute resource profile");

    const char *reason = NULL;
    status = compile_native(in->code, in->dwords, name, OSVGPU_SHADER_COMPUTE, 0, false, NULL,
        &result.native.program, NULL, NULL, NULL, &reason, &result.native, false, &result.constants,
        NULL, &result, NULL);
    if (status)
        return fail(error, error_bytes, status, reason ? reason : "Compute profile compilation failed");
    *out = result;
    if (error && error_bytes) error[0] = 0;
    return 0;
}
