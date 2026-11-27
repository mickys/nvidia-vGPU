/* SPDX-License-Identifier: MIT */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include "osvgpu/compiler.h"
#include "osvgpu/wddm_compute_store_profile.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "check failed at %s:%d: %s\n", __FILE__, __LINE__, #condition); \
    exit(1); \
} } while (0)

typedef int (*compute_fn)(const struct osvgpu_spirv_request *,
    struct osvgpu_spirv_compute *, char *, uint32_t);
static compute_fn compile;
static osvgpu_compiler_free_fn release;
static uint32_t words[4096];

static struct osvgpu_spirv_compute run(const struct osvgpu_spirv_request *request,
    int expected, unsigned offset, const char *test)
{
    const struct osvgpu_spirv_compute empty = {
        .program = { .size = sizeof(empty.program), .abi = OSVGPU_COMPILER_ABI },
    };
    struct osvgpu_spirv_compute out = empty;
    char error[256] = "stale";
    int status = compile(request, &out, error, sizeof(error));
    printf("%s status=%d %s\n", test, status, error);
    CHECK(status == expected);
    if (expected) {
        CHECK(error[0] && !out.program.code && !out.program.code_bytes);
        CHECK(!out.storage_min_bytes && !out.dispatch_groups[0]);
        return out;
    }
    CHECK(!error[0] && out.program.code && out.program.code_bytes % 16 == 0);
    CHECK(out.program.code_bytes && out.program.gprs && out.program.sm == 89);
    CHECK(out.program.stage == OSVGPU_SHADER_COMPUTE && out.program.cb_mask == 1);
    CHECK(!out.program.local_bytes && !out.shared_bytes && !out.call_stack_bytes_per_warp);
    CHECK(!out.control_barriers && !out.address_cb && !out.address_cb_offset);
    CHECK(!out.storage_set && !out.storage_binding);
    CHECK(out.storage_offset == offset && out.storage_min_bytes == offset + 4);
    CHECK(!out.program.sampler_mask);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(!out.program.srv_mask[i] && !out.program.buffer_mask[i]);
    for (unsigned i = 0; i < 32; ++i)
        CHECK(!out.program.sph[i]);
    for (unsigned i = 0; i < 3; ++i)
        CHECK(out.local_size[i] == 1 && out.dispatch_groups[i] == 1);
    printf("SM89 bytes=%u GPRs=%u local=%ux%ux%u groups=%ux%ux%u "
           "storage=%u:%u offset=%u min=%u cb=%u:%u\n",
        out.program.code_bytes, out.program.gprs,
        out.local_size[0], out.local_size[1], out.local_size[2],
        out.dispatch_groups[0], out.dispatch_groups[1], out.dispatch_groups[2],
        out.storage_set, out.storage_binding, out.storage_offset, out.storage_min_bytes,
        out.address_cb, out.address_cb_offset);
    return out;
}

static void check_cb0(const struct osvgpu_spirv_compute *compute)
{
    const struct osvgpu_compute_mapping code = {7, 0x2000, compute->program.code_bytes, 0};
    const struct osvgpu_compute_mapping storage = {
        9, UINT64_C(0x123456780), compute->storage_min_bytes, 1,
    };
    const uint8_t expected[8] = {0x80, 0x67, 0x45, 0x23, 0x01, 0, 0, 0};
    uint8_t cb0[8];
    CHECK(!osvgpu_prepare_spirv_compute_cb0(compute, &code, &storage, 9, cb0));
    CHECK(!memcmp(cb0, expected, sizeof(cb0)));

    struct osvgpu_compute_mapping bad_storage[] = {
        {8, storage.gpu_va, storage.bytes, 1},
        {7, storage.gpu_va, storage.bytes, 1},
        {9, storage.gpu_va, storage.bytes, 0},
        {9, storage.gpu_va, storage.bytes - 1, 1},
        {9, storage.gpu_va + 1, storage.bytes, 1},
        {9, UINT64_MAX - 3, storage.bytes, 1},
        {9, OSVGPU_GPFIFO_GPU_VA_LIMIT - 4, storage.bytes, 1},
        {9, code.gpu_va, storage.bytes, 1},
    };
    /* Match the aliased allocation identity in that case to isolate rejection. */
    for (unsigned i = 0; i < sizeof(bad_storage) / sizeof(bad_storage[0]); ++i) {
        CHECK(osvgpu_prepare_spirv_compute_cb0(compute, &code, &bad_storage[i],
            i == 1 ? 7 : 9, cb0) == OSVGPU_ERR_RANGE);
        CHECK(!memcmp(cb0, expected, sizeof(cb0)));
    }
    struct osvgpu_compute_mapping bad_code = code;
    --bad_code.bytes;
    CHECK(osvgpu_prepare_spirv_compute_cb0(compute, &bad_code, &storage, 9, cb0) ==
        OSVGPU_ERR_RANGE);
    bad_code = code;
    bad_code.gpu_va = OSVGPU_GPFIFO_GPU_VA_LIMIT - 16;
    CHECK(osvgpu_prepare_spirv_compute_cb0(compute, &bad_code, &storage, 9, cb0) ==
        OSVGPU_ERR_RANGE);
    struct osvgpu_spirv_compute bad = *compute;
    bad.address_cb_offset = 8;
    CHECK(osvgpu_prepare_spirv_compute_cb0(&bad, &code, &storage, 9, cb0) == OSVGPU_ERR_RANGE);
    bad = *compute;
    bad.dispatch_groups[0] = 2;
    CHECK(osvgpu_prepare_spirv_compute_cb0(&bad, &code, &storage, 9, cb0) == OSVGPU_ERR_RANGE);
    bad = *compute;
    bad.control_barriers = 1;
    CHECK(osvgpu_prepare_spirv_compute_cb0(&bad, &code, &storage, 9, cb0) == OSVGPU_ERR_RANGE);
    CHECK(!memcmp(cb0, expected, sizeof(cb0)));
    puts("CB0 payload and invalid mapping/execution state passed");
}

static uint32_t *instruction(unsigned count, unsigned opcode, unsigned occurrence)
{
    for (unsigned i = 5; i < count; i += words[i] >> 16)
        if ((words[i] & 0xffff) == opcode && !occurrence--)
            return &words[i];
    CHECK(0);
    return NULL;
}

static void dump(const char *name, const struct osvgpu_compiled_program *program)
{
    FILE *file = fopen(name, "wb");
    CHECK(file && fwrite(program->code, 1, program->code_bytes, file) == program->code_bytes);
    CHECK(!fclose(file));
}

static void check_wddm_store_profile(const struct osvgpu_spirv_compute *compiled)
{
    uint8_t code[sizeof(osvgpu_compute_store_fixture)];
    memcpy(code, osvgpu_compute_store_fixture, sizeof(code));
    struct osvgpu_spirv_compute fixed = *compiled;
    fixed.program.code = code;
    fixed.program.code_bytes = sizeof(code);
    fixed.program.gprs = OSVGPU_COMPUTE_STORE_GPRS;
    CHECK(osvgpu_wddm_compute_store_matches(&fixed));
    code[sizeof(code) - 1] ^= 1;
    CHECK(!osvgpu_wddm_compute_store_matches(&fixed));
    code[sizeof(code) - 1] ^= 1;
    ++fixed.program.gprs;
    CHECK(!osvgpu_wddm_compute_store_matches(&fixed));
    --fixed.program.gprs;
    ++fixed.local_size[0];
    CHECK(!osvgpu_wddm_compute_store_matches(&fixed));
}

int main(int argc, char **argv)
{
    CHECK(argc == 1 || (argc == 2 && !strcmp(argv[1], "--require-wddm-profile")));
    HMODULE dll = LoadLibraryA("osvgpu-shader-compiler.dll");
    CHECK(dll);
    FARPROC addr = GetProcAddress(dll, "osvgpu_compiler_compile_spirv_compute");
    CHECK(addr && addr == GetProcAddress(dll, MAKEINTRESOURCEA(7)));
    memcpy(&compile, &addr, sizeof(compile));
    addr = GetProcAddress(dll, "osvgpu_compiler_free");
    CHECK(addr);
    memcpy(&release, &addr, sizeof(release));
    FILE *file = fopen("compute.spv", "rb");
    CHECK(file);
    size_t bytes = fread(words, 1, sizeof(words), file);
    CHECK(!ferror(file) && feof(file) && bytes % 4 == 0);
    fclose(file);

    struct osvgpu_spirv_request in = {
        sizeof(in), OSVGPU_SPIRV_ABI, OSVGPU_SPIRV_COMPUTE, 89,
        (uint32_t)(bytes / 4), sizeof("writeResult") - 1, words, "writeResult",
    };
    struct osvgpu_spirv_compute a = run(&in, 0, 12, "known result");
    struct osvgpu_spirv_compute again = run(&in, 0, 12, "repeat");
    CHECK(a.program.code_bytes == again.program.code_bytes &&
        !memcmp(a.program.code, again.program.code, a.program.code_bytes));
    release(&again.program);
    CHECK(compile(&in, &a, NULL, 0) == OSVGPU_COMPILE_INVALID && a.program.code);
    check_cb0(&a);
    check_wddm_store_profile(&a);
    const int matches = osvgpu_wddm_compute_store_matches(&a);
    printf("WDDM fixed store profile: %s (expected %zu bytes, %u GPRs)\n",
        matches ? "match" : "mismatch", sizeof(osvgpu_compute_store_fixture),
        OSVGPU_COMPUTE_STORE_GPRS);
    const int require_match = argc == 2;
    if (require_match) CHECK(matches);
    dump("compute.code", &a.program);

    uint32_t *constant = instruction(in.dwords, 43, 2);
    CHECK(constant[3] == 7);
    constant[3] = 8;
    struct osvgpu_spirv_compute b = run(&in, 0, 12, "different value");
    CHECK(!osvgpu_wddm_compute_store_matches(&b));
    dump("compute-value.code", &b.program);
    CHECK(a.program.code_bytes != b.program.code_bytes ||
        memcmp(a.program.code, b.program.code, a.program.code_bytes));
    release(&b.program);
    constant[3] = 7;
    uint32_t *member = instruction(in.dwords, 72, 0);
    member[4] = 252;
    b = run(&in, 0, 252, "last supported offset");
    check_cb0(&b);
    CHECK(!osvgpu_wddm_compute_store_matches(&b));
    dump("compute-offset.code", &b.program);
    CHECK(a.program.code_bytes != b.program.code_bytes ||
        memcmp(a.program.code, b.program.code, a.program.code_bytes));
    release(&b.program);
    release(&a.program);
    CHECK(!a.program.code && a.program.abi == OSVGPU_COMPILER_ABI);

    member[4] = 256;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "offset out of range");
    member[4] = 13;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "misaligned offset");
    member[4] = 12;
    uint32_t *mode = instruction(in.dwords, 16, 0);
    mode[3] = 2;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "multiple invocations");
    mode[3] = 1;
    uint32_t *binding = instruction(in.dwords, 71, 2);
    binding[3] = 1;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "wrong binding");
    binding[3] = 0;
    uint32_t *access = instruction(in.dwords, 65, 0);
    uint32_t zero = access[4];
    access[4] = constant[2];
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "out of bounds member");
    access[4] = zero;
    uint32_t *entry = instruction(in.dwords, 15, 0);
    entry[1] = OSVGPU_SPIRV_FRAGMENT;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "wrong module stage");
    entry[1] = OSVGPU_SPIRV_COMPUTE;
    in.stage = OSVGPU_SPIRV_FRAGMENT;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "wrong requested stage");
    in.stage = OSVGPU_SPIRV_COMPUTE;
    --in.entry_bytes;
    run(&in, OSVGPU_COMPILE_INVALID, 0, "missing entry");
    ++in.entry_bytes;
    --in.dwords;
    run(&in, OSVGPU_COMPILE_UNSUPPORTED, 0, "truncated module");
    FreeLibrary(dll);
    return 0;
}
