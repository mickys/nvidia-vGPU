/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include "osvgpu/compute_qmd.h"

static unsigned failures;

static void check(int ok, const char *name)
{
    if (!ok) {
        fprintf(stderr, "FAIL %s\n", name);
        ++failures;
    }
}

static uint64_t bits(const uint32_t words[64], unsigned start, unsigned width)
{
    uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i)
        value |= (uint64_t)((words[(start + i) / 32] >>
            ((start + i) % 32)) & 1u) << i;
    return value;
}

static void reject_smem_field(const struct osvgpu_compute_qmd_input *base,
    unsigned field, uint16_t value, const char *name)
{
    struct osvgpu_compute_qmd_input bad = *base;
    if (field == 0) {
        bad.smem_min_kb = value;
        bad.smem_target_kb = 100;
        bad.smem_max_kb = 100;
    } else if (field == 1) {
        bad.smem_min_kb = 0;
        bad.smem_target_kb = value;
        bad.smem_max_kb = 100;
    } else {
        bad.smem_min_kb = 0;
        bad.smem_target_kb = 0;
        bad.smem_max_kb = value;
    }
    uint32_t output[64], expected[64];
    memset(output, 0x6d, sizeof(output));
    memcpy(expected, output, sizeof(expected));
    check(osvgpu_encode_ada_compute_qmd(&bad, output) == OSVGPU_ERR_RANGE &&
          memcmp(output, expected, sizeof(expected)) == 0, name);
}

int main(void)
{
    struct osvgpu_compute_qmd_input input = {
        .qmd_gpu_va = UINT64_C(0x100100000),
        .program_gpu_va = UINT64_C(0x100102000),
        .cb0_gpu_va = UINT64_C(0x100103000),
        .program_bytes = 512,
        .cb0_bytes = 16,
        .gprs = 24,
        .smem_min_kb = 0,
        .smem_target_kb = 0,
        .smem_max_kb = 0,
    };
    uint32_t qmd[64];
    memset(qmd, 0xa5, sizeof(qmd));
    check(osvgpu_encode_ada_compute_qmd(&input, qmd) == OSVGPU_OK,
          "valid Ada one-group QMD");
    check(bits(qmd, 580, 4) == 3 && bits(qmd, 384, 32) == 1 &&
          bits(qmd, 416, 16) == 1 && bits(qmd, 448, 16) == 1,
          "QMD version and 1x1x1 grid");
    check(bits(qmd, 592, 16) == 1 && bits(qmd, 608, 16) == 1 &&
          bits(qmd, 624, 16) == 1 && bits(qmd, 648, 9) == 24,
          "one-thread block and register count");
    check(bits(qmd, 1024, 49) == input.cb0_gpu_va &&
          bits(qmd, 1075, 13) == 1 && bits(qmd, 640, 1) == 1,
          "CB0 address and shifted size");
    check(bits(qmd, 1536, 49) == input.program_gpu_va,
          "program address");

    check(qmd[24] == 0 && qmd[25] == 0 && qmd[26] == 0 && qmd[27] == 0,
          "disabled completion leaves release words zero");
    input.completion_payload = 0x12345678u;
    check(osvgpu_encode_ada_compute_qmd(&input, qmd) == OSVGPU_OK &&
          qmd[24] == 0 && qmd[25] == 0 && qmd[26] == 0 && qmd[27] == 0,
          "disabled completion ignores payload");
    struct osvgpu_compute_qmd_input release = input;
    release.completion_gpu_va = UINT64_C(0xab12345678);
    release.completion_payload = 0xdeadbeefu;
    check(osvgpu_encode_ada_compute_qmd(&release, qmd) == OSVGPU_OK &&
          qmd[24] == 0x12345678u && qmd[25] == 0x408800abu &&
          qmd[26] == 0xdeadbeefu && qmd[27] == 0 &&
          bits(qmd, 768, 40) == release.completion_gpu_va &&
          bits(qmd, 819, 1) == 1 && bits(qmd, 823, 1) == 1 &&
          bits(qmd, 830, 2) == 1 && bits(qmd, 832, 64) == 0xdeadbeefu,
          "completion release exact words and field decode");
    static const uint64_t invalid_completion[] = {
        UINT64_C(0xab12345679), UINT64_C(0x10000000000),
        UINT64_C(0x100100000), UINT64_C(0x1001000fc),
        UINT64_C(0x100102000), UINT64_C(0x1001021fc),
        UINT64_C(0x100103000), UINT64_C(0x10010300c),
    };
    for (unsigned i = 0; i < sizeof(invalid_completion) / sizeof(invalid_completion[0]); ++i) {
        uint32_t before[64];
        memset(qmd, 0x6d, sizeof(qmd));
        memcpy(before, qmd, sizeof(qmd));
        release.completion_gpu_va = invalid_completion[i];
        check(osvgpu_encode_ada_compute_qmd(&release, qmd) == OSVGPU_ERR_RANGE &&
              memcmp(qmd, before, sizeof(qmd)) == 0,
              "invalid completion rejected without output mutation");
    }
    release.completion_gpu_va = UINT64_C(0xfffffffffc);
    check(osvgpu_encode_ada_compute_qmd(&release, qmd) == OSVGPU_OK &&
          bits(qmd, 768, 40) == release.completion_gpu_va,
          "last representable aligned completion word");
    release.completion_gpu_va = input.qmd_gpu_va + 256;
    check(osvgpu_encode_ada_compute_qmd(&release, qmd) == OSVGPU_OK,
          "adjacent completion is accepted after rejected attempts");

    static const uint16_t supported_smem[] = {0, 8, 16, 32, 64, 100};
    for (unsigned i = 0; i < sizeof(supported_smem) / sizeof(supported_smem[0]); ++i) {
        struct osvgpu_compute_qmd_input boundary = input;
        boundary.smem_min_kb = boundary.smem_target_kb =
            boundary.smem_max_kb = supported_smem[i];
        check(osvgpu_encode_ada_compute_qmd(&boundary, qmd) == OSVGPU_OK,
              "supported Ada SMEM carveout boundary");
    }
    static const uint16_t unsupported_smem[] = {4, 104, 248};
    for (unsigned field = 0; field < 3; ++field) {
        for (unsigned i = 0; i < sizeof(unsupported_smem) / sizeof(unsupported_smem[0]); ++i)
            reject_smem_field(&input, field, unsupported_smem[i],
                "unsupported min/target/max SMEM rejected without output mutation");
    }

    uint32_t push[6] = {0};
    size_t written = 0;
    check(osvgpu_encode_ada_compute_dispatch(input.qmd_gpu_va, push,
          6, &written) == OSVGPU_OK && written == 6,
          "valid Ada QMD dispatch command");
    check(push[0] == 0x20012000u && push[1] == OSVGPU_ADA_COMPUTE_A &&
          push[2] == 0x200120adu &&
          push[3] == (uint32_t)(input.qmd_gpu_va >> 8) &&
          push[4] == 0x200120b0u && push[5] == 3u,
          "compute subchannel bind, SEND_PCAS and schedule");

    uint32_t unchanged_qmd[64];
    memset(unchanged_qmd, 0x5a, sizeof(unchanged_qmd));
    uint32_t expected_qmd[64];
    memcpy(expected_qmd, unchanged_qmd, sizeof(expected_qmd));
    struct osvgpu_compute_qmd_input bad = input;
    bad.qmd_gpu_va = bad.program_gpu_va;
    check(osvgpu_encode_ada_compute_qmd(&bad, unchanged_qmd) == OSVGPU_ERR_RANGE &&
          memcmp(unchanged_qmd, expected_qmd, sizeof(expected_qmd)) == 0,
          "QMD/program alias rejected without output mutation");
    bad = input;
    bad.cb0_gpu_va = bad.program_gpu_va + 256;
    check(osvgpu_encode_ada_compute_qmd(&bad, unchanged_qmd) == OSVGPU_ERR_RANGE &&
          memcmp(unchanged_qmd, expected_qmd, sizeof(expected_qmd)) == 0,
          "CB0/code alias rejected without output mutation");
    check(osvgpu_encode_ada_compute_qmd(&input, unchanged_qmd) == OSVGPU_OK,
          "successful retry after QMD rejection");

    uint32_t short_push[6];
    memset(short_push, 0x3c, sizeof(short_push));
    uint32_t expected_push[6];
    memcpy(expected_push, short_push, sizeof(expected_push));
    written = 99;
    check(osvgpu_encode_ada_compute_dispatch(input.qmd_gpu_va, short_push,
          5, &written) == OSVGPU_ERR_RANGE && written == 99 &&
          memcmp(short_push, expected_push, sizeof(expected_push)) == 0,
          "short command buffer rejected without output mutation");
    check(osvgpu_encode_ada_compute_dispatch(input.qmd_gpu_va + 16, push,
          6, &written) == OSVGPU_ERR_RANGE,
          "unaligned QMD dispatch address rejected");

    if (failures) return 1;
    puts("PASS Ada QMD and compute dispatch command encoding; no GPU execution or readback");
    return 0;
}
