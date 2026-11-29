/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include <string.h>
#include "osvgpu/wddm_compute_general.h"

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

static void test_wddm_launch(void)
{
    struct osvgpu_wddm_compute_prepare packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_PREPARE,
        .code_bytes = 512, .gprs = 24, .first_element = 3, .element_count = 4,
        .storage_offset = 4, .storage_min_bytes = 8,
        .format = OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT, .group_count = {2, 3, 65535},
    };
    const struct osvgpu_wddm_compute_range code = {0x100000000ull, 4096};
    const struct osvgpu_wddm_compute_range storage = {0x100001000ull, 4096};
    const struct osvgpu_wddm_compute_range control = {0x100002000ull, 4096};
    const uint32_t payload = 0x23456789u;
    struct osvgpu_wddm_compute_launch launch;
    memset(&launch, 0xff, sizeof(launch));
    const int result = osvgpu_wddm_build_compute_launch(&packet, code, storage,
        control, payload, &launch);
    check(result == OSVGPU_OK, "WDDM launch image");
    if (result != OSVGPU_OK) return;

    check(bits(launch.control.qmd, 384, 32) == 2 &&
          bits(launch.control.qmd, 416, 16) == 3 &&
          bits(launch.control.qmd, 448, 16) == 65535,
        "WDDM launch covers the requested grid on all three axes");

    const uint8_t expected_cb0[16] = {0x0c, 0x10, 0, 0, 1};
    check(memcmp(launch.control.cb0, expected_cb0, sizeof(expected_cb0)) == 0,
        "CB0 contains typed view base without the shader member offset");
    check(bits(launch.control.qmd, 1024, 49) == control.va + 256 &&
          bits(launch.control.qmd, 1536, 49) == code.va &&
          bits(launch.control.qmd, 768, 40) == control.va + offsetof(struct osvgpu_wddm_compute_control, completion) &&
          launch.control.qmd[26] == payload && launch.control.completion == 0,
        "launch image addresses and initialized completion");
    check(launch.push_dwords == 6 && launch.push[3] == control.va >> 8,
        "PCAS points to the launch image QMD");

    unsigned char before[sizeof(launch)];
    memcpy(before, &launch, sizeof(before));
    const uint32_t invalid_counts[] = {0, OSVGPU_COMPUTE_GROUP_COUNT_LIMIT + 1u};
    for (unsigned axis = 0; axis < 3; ++axis) {
        struct osvgpu_wddm_compute_prepare bad = packet;
        for (unsigned i = 0; i < sizeof(invalid_counts) / sizeof(invalid_counts[0]); ++i) {
            bad.group_count[axis] = invalid_counts[i];
            check(osvgpu_wddm_build_compute_launch(&bad, code, storage,
                      control, payload, &launch) == OSVGPU_ERR_RANGE &&
                  memcmp(before, &launch, sizeof(before)) == 0,
                "reject zero or over-limit axis without modifying launch");
        }
    }
    const struct osvgpu_wddm_compute_range bad_control[] = {
        code, storage, {control.va, 272}, {control.va + 16, control.bytes},
        {UINT64_C(1) << 40, control.bytes},
    };
    for (size_t i = 0; i < sizeof(bad_control) / sizeof(bad_control[0]); ++i)
        check(osvgpu_wddm_build_compute_launch(&packet, code, storage,
                  bad_control[i], payload, &launch) == OSVGPU_ERR_RANGE &&
              memcmp(before, &launch, sizeof(before)) == 0,
            "reject invalid control range without modifying launch");
    const struct osvgpu_wddm_compute_range short_storage = {storage.va, 27};
    check(osvgpu_wddm_build_compute_launch(&packet, code, short_storage,
              control, payload, &launch) == OSVGPU_ERR_RANGE &&
          memcmp(before, &launch, sizeof(before)) == 0,
        "reject typed window outside storage");
    check(osvgpu_wddm_build_compute_launch(&packet, code, storage,
              control, 0, &launch) == OSVGPU_ERR_RANGE &&
          memcmp(before, &launch, sizeof(before)) == 0,
        "reject payload equal to initialized completion");
}

static void test_tiled_cb0(void)
{
    const uint32_t logical[3] = {65535, 515, 19};
    const uint32_t base[3] = {65530, 513, 7};
    const uint32_t physical[3] = {5, 2, 4};
    uint8_t cb0[OSVGPU_SPIRV_COMPUTE_TILED_CB0_BYTES];
    uint8_t expected[sizeof(cb0)];
    const uint8_t counts[12] = {255, 255, 0, 0, 3, 2, 0, 0, 19, 0, 0, 0};
    const uint8_t origin[12] = {250, 255, 0, 0, 1, 2, 0, 0, 7, 0, 0, 0};
    memset(cb0, 0xa5, sizeof(cb0));
    memset(expected, 0xa5, sizeof(expected));
    memcpy(expected + 128, counts, sizeof(counts));
    memcpy(expected + 144, origin, sizeof(origin));
    check(osvgpu_encode_compute_tile_cb0(cb0, sizeof(cb0), logical, base, physical) == OSVGPU_OK &&
          memcmp(cb0, expected, sizeof(cb0)) == 0,
          "tile CB0 encodes logical counts and origins without touching bindings");
    const uint32_t oversized[3] = {6, 2, 4};
    const uint32_t empty[3] = {0, 2, 4};
    const uint32_t invalid_origin[3] = {UINT32_MAX, 0, 0};
    check(osvgpu_encode_compute_tile_cb0(cb0, sizeof(cb0), logical, base, oversized) == OSVGPU_ERR_RANGE &&
          osvgpu_encode_compute_tile_cb0(cb0, sizeof(cb0), logical, base, empty) == OSVGPU_ERR_RANGE &&
          osvgpu_encode_compute_tile_cb0(cb0, sizeof(cb0), logical, invalid_origin, physical) == OSVGPU_ERR_RANGE &&
          osvgpu_encode_compute_tile_cb0(cb0, sizeof(cb0) - 1, logical, base, physical) == OSVGPU_ERR_RANGE &&
          memcmp(cb0, expected, sizeof(cb0)) == 0,
          "invalid tile leaves CB0 unchanged");
}

static void test_subgroup_tile(void)
{
    struct osvgpu_wddm_compute_tile tile = {
        .physical = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(tile), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_TILE,
            .code_bytes = sizeof(osvgpu_compute_subgroup_basic_image), .gprs = 24,
            .storage_min_bytes = OSVGPU_COMPUTE_SUBGROUP_BASIC_BYTES,
            .first_element = 16, .element_count = OSVGPU_COMPUTE_SUBGROUP_BASIC_BYTES / 4,
            .format = OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT, .group_count = {1, 1, 1},
        },
        .logical_count = {1, 1, 1},
    };
    const struct osvgpu_wddm_compute_range code = {0x100000000ull, 4096};
    const struct osvgpu_wddm_compute_range storage = {0x100001000ull, 4096};
    const struct osvgpu_wddm_compute_range control = {0x100002000ull, 4096};
    struct osvgpu_wddm_compute_launch launch;
    check(osvgpu_wddm_build_compute_tile(&tile, code, storage, control, 1, &launch)
              == OSVGPU_OK && launch.tiled_image == 3 &&
          bits(launch.control.qmd, 592, 16) == 64 &&
          bits(launch.control.qmd, 608, 16) == 1 &&
          bits(launch.control.qmd, 624, 16) == 1 &&
          launch.control.cb0[0] == 64,
          "subgroup tile encodes 64 local threads and its descriptor base");
    --tile.physical.element_count;
    check(osvgpu_validate_wddm_compute_tile(&tile) == OSVGPU_ERR_RANGE,
          "subgroup tile rejects short atomic counter range");
    ++tile.physical.element_count;
    tile.logical_count[0] = 2;
    check(osvgpu_validate_wddm_compute_tile(&tile) == OSVGPU_ERR_RANGE,
          "subgroup tile rejects a second workgroup's overlapping stores");
    uint8_t code_copy[sizeof(osvgpu_compute_subgroup_basic_image)];
    memcpy(code_copy, osvgpu_compute_subgroup_basic_image, sizeof(code_copy));
    check(osvgpu_wddm_compute_subgroup_code_matches(code_copy, sizeof(code_copy), 24),
          "subgroup profile admits its exact native image");
    code_copy[0] ^= 1;
    check(!osvgpu_wddm_compute_subgroup_code_matches(code_copy, sizeof(code_copy), 24),
          "subgroup profile rejects a modified native image");
}

static void test_tiled_packet_budget(void)
{
    struct osvgpu_wddm_compute_tile tile = {
        .physical = {
            .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
            .size = sizeof(tile), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_TILE,
            .code_bytes = sizeof(osvgpu_compute_tiled_grid_image),
            .gprs = OSVGPU_COMPUTE_TILED_GPRS, .storage_min_bytes = 4096,
            .element_count = 1024, .format = OSVGPU_COMPUTE_DXGI_FORMAT_R32_UINT,
            .group_count = {32, 8, 1},
        },
        .logical_count = {32, 16, 2}, .base = {0, 0, 0},
    };
    check(osvgpu_validate_wddm_compute_tile(&tile) == OSVGPU_OK, "maximum tile budget accepted");
    tile.physical.group_count[2] = 2;
    check(osvgpu_validate_wddm_compute_tile(&tile) == OSVGPU_ERR_RANGE,
        "tile over budget refused even when each axis and descriptor are in range");
}

static void test_compute_allocation_ranges(void)
{
    const struct osvgpu_wddm_compute_range allocation = {0x1000, 0x1000};
    check(osvgpu_wddm_compute_range_contains(allocation,
          (struct osvgpu_wddm_compute_range){0x1ff0, 16}, 16),
          "aligned code view can end at the allocation boundary");
    check(!osvgpu_wddm_compute_range_contains(allocation,
          (struct osvgpu_wddm_compute_range){0x1ff0, 32}, 16),
          "code view cannot extend past the allocation");
    check(!osvgpu_wddm_compute_range_contains(allocation,
          (struct osvgpu_wddm_compute_range){0xff0, 32}, 16),
          "view cannot start before the allocation");
    check(!osvgpu_wddm_compute_range_contains(allocation,
          (struct osvgpu_wddm_compute_range){0x1014, 16}, 16),
          "code view must start at an aligned address");
    check(!osvgpu_wddm_compute_range_contains(allocation,
          (struct osvgpu_wddm_compute_range){0x1010, UINT64_MAX}, 16),
          "overflowing view size is rejected");
    check(!osvgpu_wddm_compute_range_contains(
          (struct osvgpu_wddm_compute_range){0x1000, UINT64_MAX},
          (struct osvgpu_wddm_compute_range){0x1010, 16}, 16),
          "overflowing allocation size is rejected");
}

static void test_general_workgroup(void)
{
    struct osvgpu_compute_qmd_input input = {
        .qmd_gpu_va = 0x1000, .program_gpu_va = 0x2000, .cb0_gpu_va = 0x3000,
        .program_bytes = 512, .cb0_bytes = 16, .gprs = 24,
        .smem_min_kb = 16, .smem_target_kb = 16, .smem_max_kb = 100,
        .shared_bytes = 16 * 1024, .barriers = 1,
    };
    const uint32_t groups[3] = {1, 65535, 1};
    const uint32_t local[3] = {8, 4, 4};
    uint32_t qmd[64];
    check(osvgpu_encode_ada_compute_qmd_workgroup(&input, groups, local, qmd) == OSVGPU_OK &&
          bits(qmd, 592, 16) == 8 && bits(qmd, 608, 16) == 4 &&
          bits(qmd, 624, 16) == 4 && bits(qmd, 544, 18) == 16 * 1024 &&
          bits(qmd, 763, 5) == 1, "QMD for a 128-thread workgroup with shared memory and a barrier");

    const uint32_t too_many_threads[3] = {16, 16, 8};
    check(osvgpu_encode_ada_compute_qmd_workgroup(&input, groups, too_many_threads, qmd) ==
          OSVGPU_ERR_RANGE, "workgroup invocation count exceeds hardware maximum");
    input.shared_bytes += 128;
    check(osvgpu_encode_ada_compute_qmd_workgroup(&input, groups, local, qmd) == OSVGPU_ERR_RANGE,
          "shared memory requirement exceeds minimum carveout");
    input.shared_bytes = 16 * 1024;
    input.barriers = 17;
    check(osvgpu_encode_ada_compute_qmd_workgroup(&input, groups, local, qmd) == OSVGPU_ERR_RANGE,
          "barrier count exceeds hardware maximum");
}

static void test_general_launch_binding(void)
{
    struct osvgpu_wddm_compute_general packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
        .code_bytes = 512, .gprs = 24, .shared_bytes = 16384, .barriers = 1,
        .grid = {1, 1, 1}, .local = {128, 1, 1}, .bindings = 1,
        .buffer = {{.offset = 64, .bytes = 512, .access = OSVGPU_SPIRV_COMPUTE_WRITE}},
    };
    struct osvgpu_wddm_compute_range storage = {0x5000, 576};
    const struct osvgpu_wddm_compute_range program = {0x2000, 512}, control = {0x3000, 512};
    struct osvgpu_wddm_compute_launch launch;
    check(osvgpu_build_wddm_compute_general(&packet, &storage, 1, program, control, 1, &launch) == OSVGPU_OK &&
        bits(launch.control.qmd, 592, 16) == 128 &&
        bits(launch.control.qmd, 544, 18) == 16384 &&
        bits(launch.control.qmd, 763, 5) == 1 &&
        launch.control.cb0[0] == 0x40 && launch.control.cb0[1] == 0x50,
        "general launch uses the checked storage base and workgroup metadata");

    uint32_t pinned[6];
    size_t pinned_dwords = 0;
    check(osvgpu_encode_ada_compute_dispatch(control.va, pinned, 6, &pinned_dwords) == OSVGPU_OK &&
        pinned_dwords == 6 && launch.push_dwords == 12 &&
        !memcmp(launch.push, pinned, 2 * sizeof(uint32_t)) &&
        !memcmp(launch.push + 8, pinned + 2, 4 * sizeof(uint32_t)) &&
        launch.push[2] == 0x200220a8u && launch.push[3] == 0 &&
        launch.push[4] == 0xfe000000u && launch.push[5] == 0x200221ecu &&
        launch.push[6] == 0 && launch.push[7] == 0xff000000u,
        "general dispatch inserts the documented window methods before the pinned PCAS sequence");
    check(bits(launch.control.qmd, 736, 24) == 0 && bits(launch.control.qmd, 1600, 24) == 0,
        "scratch-free command encodes zero local low and high QMD sizes");
    packet.shared_bytes = 129;
    check(osvgpu_build_wddm_compute_general(&packet, &storage, 1, program, control, 1, &launch) == OSVGPU_OK &&
        bits(launch.control.qmd, 544, 18) == 256, "shared bytes round up to Ada QMD alignment");
    packet.local_bytes = 16;
    check(osvgpu_build_wddm_compute_general(&packet, &storage, 1, program, control, 1, &launch) ==
        OSVGPU_ERR_RANGE, "command 47 refuses local scratch without a backing allocation");
    packet.local_bytes = 0;
    check(osvgpu_ada_compute_windows_exclude(0xfdfff000u, 4096) &&
        !osvgpu_ada_compute_windows_exclude(0xfdfff000u, 4097) &&
        !osvgpu_ada_compute_windows_exclude(0xfe000000u, 4096) &&
        !osvgpu_ada_compute_windows_exclude(0xff000000u, 4096) &&
        osvgpu_ada_compute_windows_exclude(UINT64_C(0x100000000), 4096),
        "isolated mapping admission excludes both complete 16 MiB windows");
    const struct osvgpu_wddm_compute_range overlap = {0xfe000000u, 576};
    check(osvgpu_build_wddm_compute_general(&packet, &overlap, 1, program, control, 1, &launch) ==
        OSVGPU_ERR_RANGE, "general launch rejects a storage alias in the window");

    packet.base[0] = 255;
    packet.base[1] = 256;
    packet.base[2] = 513;
    check(osvgpu_build_wddm_compute_general(&packet, &storage, 1, program, control, 1, &launch) == OSVGPU_OK &&
        launch.control.cb0[144] == 255 && launch.control.cb0[149] == 1 &&
        launch.control.cb0[152] == 1 && launch.control.cb0[153] == 2,
        "extended packet encodes all base axes at the compiler's CB0 offset");
    packet.base[0] = 65535;
    check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_ERR_RANGE,
        "extended packet rejects base plus count beyond the axis limit");
    packet.size = OSVGPU_WDDM_COMPUTE_GENERAL_BASE_BYTES;
    check(osvgpu_build_wddm_compute_general(&packet, &storage, 1, program, control, 1, &launch) == OSVGPU_OK &&
        launch.control.cb0[144] == 0 && launch.control.cb0[149] == 0 && launch.control.cb0[153] == 0,
        "legacy-length packet keeps the dispatch origin zero");
    packet.size = sizeof(packet);
    memset(packet.base, 0, sizeof(packet.base));

    storage.bytes = 575;
    check(osvgpu_build_wddm_compute_general(&packet, &storage, 1, program, control, 1, &launch) ==
        OSVGPU_ERR_RANGE, "general launch rejects a view extending one byte past its allocation");
    check(osvgpu_build_wddm_compute_general(&packet, NULL, 0, program, control, 1, &launch) ==
        OSVGPU_ERR_ARGUMENT, "general launch requires every binding's allocation");

    for (unsigned axis = 0; axis < 3; ++axis) {
        packet.grid[axis] = 65535;
        packet.local[0] = 1;
        check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_OK,
            "general launch accepts each axis limit separately");
        packet.grid[axis] = 65536;
        check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_ERR_RANGE,
            "general launch rejects a grid past an axis limit");
        packet.grid[axis] = 1;
    }
}

static void test_compute_storage_image(void)
{
    struct osvgpu_wddm_compute_general packet = {
        .magic = OSVGPU_WDDM_COMMAND_MAGIC, .version = OSVGPU_WDDM_COMMAND_VERSION,
        .size = sizeof(packet), .operation = OSVGPU_WDDM_COMMAND_COMPUTE_GENERAL,
        .code_bytes = 256, .gprs = 24, .grid = {1,1,1}, .local = {1,1,1}, .bindings = 1,
        .buffer = {{0, 4096, OSVGPU_SPIRV_COMPUTE_IMAGE | OSVGPU_SPIRV_COMPUTE_READ |
            (4u << OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT)}},
    };
    struct osvgpu_wddm_compute_launch launch;
    const struct osvgpu_wddm_compute_range image = {0x5000, 4096};
    const struct osvgpu_wddm_compute_range program = {0x2000, 256}, control = {0x3000, 512};
    check(osvgpu_build_wddm_compute_general(&packet, &image, 1, program, control, 1, &launch) == OSVGPU_OK &&
        launch.control.cb0[1] == 0, "image binding leaves the byte-addressed CB0 slot empty");
    osvgpu_wddm_compute_image_pool(&launch, UINT64_C(0x120000c00), 1);
    check(launch.push_dwords == 18 && launch.push[8] == 0x2003255du &&
        launch.push[9] == 1 && launch.push[10] == 0x20000c00u && launch.push[11] == 1 &&
        launch.push[12] == 0x200124cdu && launch.push[13] == 0 &&
        launch.push[14] == 0x200120adu && launch.push[15] == 0x30,
        "image pool precedes PCAS and invalidates the old header slot");
    packet.buffer[0].bytes -= 4;
    check(osvgpu_build_wddm_compute_general(&packet, &image, 1, program, control, 1, &launch) ==
        OSVGPU_ERR_RANGE, "image binding rejects a truncated alias");
    packet.buffer[0].bytes += 4;
    packet.buffer[0].access |= 1u << 20;
    check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_ERR_RANGE,
        "image binding rejects unknown image format");
    const uint32_t atomic_access = OSVGPU_SPIRV_COMPUTE_IMAGE | OSVGPU_SPIRV_COMPUTE_IMAGE_ATOMIC |
        OSVGPU_SPIRV_COMPUTE_READ | OSVGPU_SPIRV_COMPUTE_WRITE;
    packet.buffer[0].access = atomic_access | (33u << OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT);
    check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_OK,
        "unsigned R32 image atomic requires both allocation access bits");
    packet.buffer[0].access &= ~OSVGPU_SPIRV_COMPUTE_WRITE;
    check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_ERR_RANGE,
        "image atomic rejects a read-only allocation reference");
    packet.buffer[0].access = atomic_access | (3u << OSVGPU_COMPUTE_IMAGE_FORMAT_SHIFT);
    check(osvgpu_validate_wddm_compute_general(&packet, sizeof(packet)) == OSVGPU_ERR_RANGE,
        "image integer atomic rejects the float image format");


    const unsigned formats[] = {1, 2, 3, 4, 5, 6, 21, 22, 23, 24, 25, 30, 31, 32, 33, 35};
    for (unsigned i = 0; i < sizeof(formats) / sizeof(*formats); ++i) {
        const struct osvgpu_storage_image_format f = osvgpu_storage_image_format(formats[i]);
        const struct osvgpu_draw_allocation allocation = {
            .gpu_va = 0x5000, .width = 8, .height = 4, .pitch = (f.bytes * 8 + 63u) & ~63u, .bytes = 4096,
            .format = f.bytes == 16 ? OSVGPU_STORAGE_FORMAT_TEXEL_16 :
                f.bytes == 8 ? OSVGPU_STORAGE_FORMAT_TEXEL_8 : OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM,
            .flags = OSVGPU_UMD_RESOURCE_TILED_MIPS | (1u << OSVGPU_UMD_RESOURCE_MIP_SHIFT),
        };
        uint32_t tic[8];
        check(osvgpu_encode_storage_image_tic(&allocation, formats[i], tic) == OSVGPU_OK &&
            (tic[0] & 127) == f.size_code && ((tic[0] >> 7) & 7) == f.type_code,
            "typed storage image descriptor matches its component layout");
    }
}

int main(void)
{
    test_compute_allocation_ranges();
    test_general_workgroup();
    test_general_launch_binding();
    test_compute_storage_image();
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
    check(bits(qmd, 134, 1) == 1 && bits(qmd, 191, 1) == 1 && bits(qmd, 186, 5) == 0,
          "global caching with the constant cache invalidated for the reused CB0");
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

    test_wddm_launch();
    const uint32_t groups[3] = {3, 2, 2};
    const uint32_t base[3] = {2, 1, 1};
    const uint32_t overflow[3] = {65535, 0, 0};
    check(osvgpu_compute_tiled_dispatch_bytes(groups, base) == 92,
        "Compute dispatch bounds include the three-axis Vulkan origin");
    check(osvgpu_compute_tiled_dispatch_bytes(groups, overflow) == 0,
        "Compute dispatch rejects a base plus count beyond the axis limit");
    test_tiled_cb0();
    test_tiled_packet_budget();
    test_subgroup_tile();
    if (failures) return 1;
    puts("PASS Ada QMD and compute dispatch command encoding; no GPU execution or readback");
    return 0;
}
