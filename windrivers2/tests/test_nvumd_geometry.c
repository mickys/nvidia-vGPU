/* SPDX-License-Identifier: MIT */
/* The GR geometry parser (card #601, include/osvgpu/nvumd_geometry.h): it
 * takes a blob of the shape the VGX 535.309.01 host returns and refuses one
 * whose windows disagree, with the number of the check that failed. */
#include <stdio.h>

#include "nvumd_geometry_fixture.h"

static unsigned failures;

static void expect(const char *name, int got, int want)
{
    if (got != want) {
        printf("FAIL %s: check %d, want %d\n", name, got, want);
        ++failures;
    }
}

static uint8_t blob[OSVGPU_TEST_GR_BLOB_BYTES];

static int parse_with(uint32_t offset, uint32_t value, int width)
{
    osvgpu_nvumd_geometry g;
    int check;
    osvgpu_test_gr_blob(blob);
    if (width == 2)
        osvgpu_test_put16(blob, offset, (uint16_t)value);
    else
        osvgpu_test_put32(blob, offset, value);
    check = osvgpu_test_gr_parse(&g, blob);
    if (check != 0 && (g.num_sm != 0 || g.gpc_mask != 0))
        return -1; /* a refused blob must leave no geometry behind */
    return check;
}

int main(void)
{
    const uint32_t order = OSVGPU_GR_STATIC_SM_ORDER_OFFSET;
    const uint32_t counts = order + OSVGPU_GR_MAX_SM * 12u;
    const uint32_t masks = OSVGPU_GR_STATIC_FS_MASKS_OFFSET;
    osvgpu_nvumd_geometry g;

    osvgpu_test_gr_blob(blob);
    expect("fixture", osvgpu_test_gr_parse(&g, blob), 0);
    printf("case geometry fixture: gpcs=%u mask=0x%x sms=%u tpcs=%u tpc_mask[0]=0x%x\n",
           g.gpc_count, g.gpc_mask, g.num_sm, g.num_tpc, g.tpc_mask[0]);
    expect("fixture counts", g.gpc_count == 11 && g.num_sm == 128 &&
           g.num_tpc == 64 && g.tpc_mask[7] == 0 && g.tpc_mask[9] == 0x3e, 1);

    expect("short window", osvgpu_nvumd_geometry_parse(&g, blob, 0x4f,
           blob + order, OSVGPU_GR_STATIC_SM_ORDER_BYTES, blob + masks,
           OSVGPU_GR_STATIC_FS_MASKS_BYTES), 2);
    expect("null window", osvgpu_nvumd_geometry_parse(&g, NULL, 0x50,
           blob + order, OSVGPU_GR_STATIC_SM_ORDER_BYTES, blob + masks,
           OSVGPU_GR_STATIC_FS_MASKS_BYTES), 2);
    expect("info index", parse_with(3 * 8, 4, 4), 3);
    expect("no SMs", parse_with(counts, 0, 2), 4);
    expect("too many SMs", parse_with(counts, 241, 2), 4);
    expect("no TPCs", parse_with(counts + 2, 0, 2), 4);
    expect("SMs not a TPC multiple", parse_with(counts + 2, 63, 2), 4);
    expect("five SMs per TPC", parse_with(counts + 2, 16, 2), 4);
    expect("info SM count", parse_with(8 * 8 + 4, 127, 4), 5);
    expect("info TPC count", parse_with(9 * 8 + 4, 0, 4), 5);
    expect("info GPC count", parse_with(7 * 8 + 4, 0, 4), 6);
    expect("empty GPC mask", parse_with(masks, 0, 4), 6);
    expect("GPC mask past 12", parse_with(masks, 0x1f7f, 4), 6);
    expect("TPCs on a disabled GPC", parse_with(masks + 4 + 7 * 4, 1, 4), 7);
    expect("enabled GPC without TPCs", parse_with(masks + 4, 0, 4), 7);
    expect("TPC mask sum", parse_with(masks + 4, 0x3f, 4), 7);
    expect("logical TPC count sum", parse_with(masks + 4 + 48, 6, 4), 7);
    expect("SM on GPC 11", parse_with(order + 0, 11, 2), 8);
    expect("local SM 2", parse_with(order + 4, 2, 2), 8);
    expect("global TPC 64", parse_with(order + 6, 64, 2), 8);
    expect("three SMs on one TPC", parse_with(order + 2 * 12 + 6, 0, 2), 8);

    printf("RESULT nvumd geometry %s\n", failures ? "FAIL" : "PASS");
    return failures ? 1 : 0;
}
