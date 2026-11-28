/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "osvgpu/compiler.h"
#include "osvgpu/shader.h"

#define CHECK(test) do { if (!(test)) { \
    fprintf(stderr, "compute profile check failed at %d: %s\n", __LINE__, #test); \
    exit(1); \
} } while (0)

typedef int (*compile_profile_fn)(const struct osvgpu_spirv_request *,
    struct osvgpu_spirv_compute_profile *, char *, uint32_t);
static compile_profile_fn compile;
static osvgpu_compiler_free_fn release;
static uint32_t words[4096];
static uint32_t profile_abi = OSVGPU_SPIRV_COMPUTE_PROFILE_ABI;

static struct osvgpu_spirv_compute_profile run(const struct osvgpu_spirv_request *request, int expected)
{
    struct osvgpu_spirv_compute_profile out = {
        .size = sizeof(out), .abi = profile_abi,
        .native.program = {.size = sizeof(out.native.program), .abi = OSVGPU_COMPILER_ABI},
    };
    char error[256] = "stale";
    const int status = compile(request, &out, error, sizeof(error));
    if (status) fprintf(stderr, "Compiler status %d: %s\n", status, error);
    CHECK(expected ? status != 0 : status == 0);
    if (expected) {
        CHECK(error[0] && !out.native.program.code && !out.native.program.code_bytes);
        CHECK(!out.access_count && !out.storage_count);
    } else {
        CHECK(!error[0] && out.native.program.code && out.abi == profile_abi);
    }
    return out;
}

static uint32_t *find_instruction(const struct osvgpu_spirv_request *request, unsigned opcode,
    unsigned occurrence)
{
    for (unsigned i = 5; i < request->dwords; i += words[i] >> 16)
        if ((words[i] & 65535) == opcode && !occurrence--)
            return words + i;
    CHECK(0);
    return NULL;
}

static void reject_operand(const struct osvgpu_spirv_request *request, unsigned op,
    unsigned occurrence, unsigned operand, uint32_t replacement)
{
    uint32_t *word = find_instruction(request, op, occurrence) + operand;
    uint32_t saved = *word;
    printf("Reject opcode %u occurrence %u operand %u = %u\n", op, occurrence, operand, replacement);
    *word = replacement;
    run(request, 1);
    *word = saved;
}

static void check_program(const struct osvgpu_spirv_compute_profile *out, int dynamic)
{
    const struct osvgpu_spirv_compute *native = &out->native;
    const struct osvgpu_compiled_program *program = &native->program;
    CHECK(program->sm == 89 && program->stage == OSVGPU_SHADER_COMPUTE);
    CHECK(program->code_bytes && !(program->code_bytes % 16));
    CHECK(program->gprs && program->gprs <= 255 && program->cb_mask == 7);
    CHECK(!program->local_bytes && !native->shared_bytes && !native->call_stack_bytes_per_warp);
    CHECK(!native->control_barriers);
    CHECK(native->local_size[0] == 8 && native->local_size[1] == 2 && native->local_size[2] == 1);
    CHECK(out->flags == (dynamic ? OSVGPU_SPIRV_COMPUTE_DYNAMIC_ADDRESS : 0));
    CHECK(out->reads_num_workgroups == 1);
    CHECK(out->storage_count == 2 && out->access_count == 6);
    CHECK(out->storage[0].set == 2 && out->storage[0].binding == 7);
    CHECK(out->storage[1].set == 3 && out->storage[1].binding == 7);
    const struct osvgpu_spirv_storage_access expected[] = {
        {0, OSVGPU_SPIRV_COMPUTE_READ, dynamic ? 16 : 32, 8, dynamic ? 16 : 0},
        {0, OSVGPU_SPIRV_COMPUTE_READ, 48, 8, 0},
        {1, OSVGPU_SPIRV_COMPUTE_WRITE, 0, 8, 0},
        {0, OSVGPU_SPIRV_COMPUTE_WRITE, dynamic ? 16 : 32, 8, dynamic ? 16 : 0},
        {1, OSVGPU_SPIRV_COMPUTE_WRITE, 16, 8, 0},
        {1, OSVGPU_SPIRV_COMPUTE_WRITE, 24, 4, 0},
    };
    CHECK(!memcmp(out->accesses, expected, sizeof(expected)));
    const struct osvgpu_spirv_cbuf *ubo = &out->constants.slot[1];
    const struct osvgpu_spirv_cbuf *push = &out->constants.slot[2];
    CHECK(!out->constants.slot[0].bytes);
    CHECK(!ubo->push_constant && ubo->set == 1 && ubo->binding == 10 &&
        ubo->offset == 32 && ubo->bytes == 8);
    CHECK(push->push_constant && push->offset == 12 && push->bytes == 4);

    const uint32_t *code = program->code;
    printf("Compute SM89 bytes=%u gprs=%u dynamic=%d\n", program->code_bytes, program->gprs, dynamic);
    uint64_t loads = 0, stores = 0, indexed_loads = 0, indexed_stores = 0;
    uint64_t constants[3] = {0};
    unsigned sysvals = 0, exits = 0;
    for (unsigned i = 0; i < program->code_bytes / 4; i += 4) {
        const unsigned opcode = code[i] & 0xfff;
        if (opcode == 0x981 || opcode == 0x986) { /* LDG or STG */
            const unsigned offset = code[i + 1] >> 8;
            const unsigned type = (code[i + 2] >> 9) & 7;
            CHECK(offset % 4 == 0 && offset / 4 < 63 && type == 4);
            const uint64_t word = UINT64_C(1) << (offset / 4);
            const int indexed = code[i] >> 24 != 255;
            uint64_t *mask = opcode == 0x981 ? (indexed ? &indexed_loads : &loads) :
                (indexed ? &indexed_stores : &stores);
            CHECK(!(*mask & word));
            *mask |= word;
        } else if (opcode == 0x919 || opcode == 0x9c3) { /* S2R or S2UR */
            const unsigned reg = (code[i + 2] >> 8) & 255;
            CHECK(reg >= 0x21 && reg <= 0x26);
            sysvals |= 1u << (reg - 0x21);
        } else if (opcode == 0xab9 || opcode == 0xb82 || opcode == 0xa02) {
            /* Bound LDC, or MOV with its constant operand folded in. */
            const unsigned slot = (code[i + 1] >> 22) & 31;
            const unsigned offset = (code[i + 1] >> 6) & 65535;
            CHECK(slot < 3 && offset % 4 == 0 && offset / 4 < 64);
            constants[slot] |= UINT64_C(1) << (offset / 4);
        } else if (opcode == 0x94d) {
            CHECK(i + 4 == program->code_bytes / 4);
            ++exits;
        }
    }
    const uint64_t indexed_pair = UINT64_C(3) << 4;
    const uint64_t static_pair = UINT64_C(3) << 8;
    CHECK(loads == ((UINT64_C(3) << 12) | (dynamic ? 0 : static_pair)));
    CHECK(stores == (UINT64_C(0x73) | (dynamic ? 0 : static_pair)));
    CHECK(indexed_loads == (dynamic ? indexed_pair : 0));
    CHECK(indexed_stores == (dynamic ? indexed_pair : 0));
    uint64_t root_words = (UINT64_C(1) << (OSVGPU_SPIRV_COMPUTE_GROUP_COUNT_OFFSET / 4 + 2)) | 15;
    if (out->abi == OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI) {
        /* GlobalInvocationId.x and WorkgroupId.y are consumed independently.
         * LocalInvocationId.y continues to use its hardware system register. */
        root_words |= UINT64_C(3) << (OSVGPU_SPIRV_COMPUTE_GROUP_BASE_OFFSET / 4);
    }
    CHECK(constants[0] == root_words);
    CHECK(constants[1] == (UINT64_C(3) << 8) && constants[2] == (UINT64_C(1) << 3));
    CHECK(sysvals == (dynamic ? 0x33 : 0x20) && exits == 1);
    printf("Decoded storage and CBUF offsets, system registers, and terminal EXIT\n");
}

int main(int argc, char **argv)
{
    CHECK(argc == 3 || argc == 4);
    HMODULE dll = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(dll);
    compile = (compile_profile_fn)(void *)GetProcAddress(dll, "osvgpu_compiler_compile_spirv_compute_profile");
    release = (osvgpu_compiler_free_fn)(void *)GetProcAddress(dll, "osvgpu_compiler_free");
    CHECK(compile && release);
    FILE *file = fopen(argv[1], "rb");
    CHECK(file);
    size_t count = fread(words, sizeof(*words), sizeof(words) / sizeof(*words), file);
    CHECK(feof(file) && count > 5);
    fclose(file);
    struct osvgpu_spirv_request request = {
        .size = sizeof(request), .abi = OSVGPU_SPIRV_ABI, .code = words, .dwords = count,
        .entry = "main", .entry_bytes = 4, .stage = OSVGPU_SPIRV_COMPUTE, .sm = 89,
    };
    struct osvgpu_spirv_compute_profile out = run(&request, 0);
    check_program(&out, !strcmp(argv[2], "dynamic"));
    release(&out.native.program);

    if (!strcmp(argv[2], "dynamic")) {
        profile_abi = OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI;
        out = run(&request, 0);
        check_program(&out, 1);
        release(&out.native.program);
    }

    reject_operand(&request, 16, 0, 3, 0); /* LocalSize x */
    reject_operand(&request, 16, 0, 3, 1024); /* too many invocations */
    reject_operand(&request, 65, 0, 4, find_instruction(&request, 43, 0)[1]); /* type ID as index */
    reject_operand(&request, 65, 1, 3, UINT32_MAX); /* access chain base */
    reject_operand(&request, 65, 1, 4, find_instruction(&request, 43, 2)[2]); /* member 2 on source */
    reject_operand(&request, 65, 2, 5, find_instruction(&request, 61, 1)[2]); /* vector index */
    reject_operand(&request, 62, 0, 2, find_instruction(&request, 61, 1)[2]); /* vector store type */
    reject_operand(&request, 71, 4, 3, 2); /* ArrayStride */
    reject_operand(&request, 43, 2, 3, UINT32_MAX); /* constant index multiplication overflow */
    reject_operand(&request, 71, 9, 3, 2); /* duplicate storage set and binding */
    reject_operand(&request, 72, 0, 4, UINT32_MAX); /* member offset */
    reject_operand(&request, 72, 5, 4, 256); /* push range exceeds compiler limit */
    reject_operand(&request, 71, 0, 3, 999); /* unsupported BuiltIn */
    reject_operand(&request, 65, 0, 0, 65); /* zero word count */
    reject_operand(&request, 253, 0, 0, (1u << 16) | 252); /* OpKill in compute */
    if (argc == 4) {
        file = fopen(argv[3], "rb");
        CHECK(file);
        count = fread(words, sizeof(*words), sizeof(words) / sizeof(*words), file);
        CHECK(feof(file) && count > 5);
        fclose(file);
        request.dwords = count;
        request.entry = "writeResult";
        request.entry_bytes = 11;
        CHECK(profile_abi == OSVGPU_SPIRV_COMPUTE_TILED_PROFILE_ABI);
        run(&request, 1);
        puts("Validated shared-memory specimen refused by tiled compiler profile");
    }
    puts("Compute resource profile passed");
    return 0;
}
