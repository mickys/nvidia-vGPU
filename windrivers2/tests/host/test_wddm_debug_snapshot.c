/* SPDX-License-Identifier: MIT */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "../../src/kmd/wddm.c"
#pragma GCC diagnostic pop

#include "ctest.h"

static void test_wddm_debug_snapshot(void)
{
    const osvgpu_wddm_submit_packet accepted = {
        .fence_id = 0, .dma_bytes = 196, .diagnostic_kind = 2,
    };
    const osvgpu_wddm_submit_packet published = {
        .fence_id = 42, .dma_bytes = 440, .diagnostic_kind = 1,
    };
    static osvgpu_wddm_adapter adapter;
    adapter.graphics_last_accepted_packet = osvgpu_wddm_packet_breadcrumb(&accepted);
    adapter.graphics_last_published_packet = osvgpu_wddm_packet_breadcrumb(&published);
    adapter.graphics_submit_active = 1;
    adapter.graphics_pending_fence_id = 42;
    adapter.graphics_last_reported_fence_id = 41;
    adapter.graphics_queue_count = 2;

    /* Expected sizes belong to the dump ABI. Keep them independent of the
     * production struct so the test detects a shift in the layout. */
    const struct {
        ULONG capacity, version, size;
    } cases[] = {
        {71, 0, 0}, {72, 1, 72}, {87, 1, 72},
        {88, 2, 88}, {111, 2, 88}, {112, 3, 112},
    };
    for (size_t i = 0; i < RTL_NUMBER_OF(cases); ++i) {
        union {
            osvgpu_wddm_debug_snapshot alignment;
            unsigned char bytes[113];
        } output;
        const DXGKARG_COLLECTDBGINFO args = {
            .Reason = 3, .BufferSize = cases[i].capacity, .pBuffer = output.bytes,
        };
        memset(output.bytes, 0xff, sizeof(output.bytes));
        CHECK(osvgpu_wddm_collect_debug_info(&adapter, &args) == STATUS_SUCCESS);
        for (size_t j = cases[i].size; j < cases[i].capacity; ++j)
            CHECKF(output.bytes[j] == 0, "capacity %zu, byte %zu", args.BufferSize, j);
        for (size_t j = cases[i].capacity; j < sizeof(output.bytes); ++j)
            CHECKF(output.bytes[j] == 0xff, "overwrote byte %zu for capacity %zu", j,
                   args.BufferSize);
        if (!cases[i].version)
            continue;

        /* Serialized little-endian bytes as read by the legacy decoder.
         * Fence 0 here is an observed Present, unlike the zero completion
         * record. Compare the bytes without using the driver's field offsets. */
        const unsigned char expected[112] = {
            'O', 'S', 'V', 'G', 'P', 'U', 'D', 'B',
            [8] = cases[i].version, [12] = cases[i].size,
            [16] = 3, [28] = 1, [32] = 42, [48] = 41, [72] = 2,
            [92] = 196, [94] = 2,
            [96] = 42, [100] = 440 & 0xff, [101] = 440 >> 8, [102] = 1,
        };
        for (size_t j = 0; j < cases[i].size; ++j)
            CHECKF(output.bytes[j] == expected[j], "v%u byte %zu: got %#x, expected %#x",
                   cases[i].version, j, output.bytes[j], expected[j]);
    }
}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {{ "test_wddm_debug_snapshot", test_wddm_debug_snapshot, 0 }};
    return ctest_main("test_wddm_debug_snapshot", cases, RTL_NUMBER_OF(cases), argc, argv);
}
