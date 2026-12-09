/* SPDX-License-Identifier: MIT */
/* Card #597: the NVDA submit blob parser. The vector reproduces every
 * non-zero field of the 0x394-byte private data that nvcuda64.dll 539.72
 * passed to D3DKMTSubmitCommand (probe dump submit53); all other bytes of
 * that dump are zero. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu/nvumd_submit.h"

#define BLOB_SIZE 0x394u
#define LIST 0x354u

static const uint32_t header[][2] = {
    {0x000, 0x4e564441}, {0x004, 0x00010004}, {0x00c, LIST}, {0x018, 1},
};
/* At 0x178 the count of other connections (7), then {1, 8 * k} pairs. */
static const uint32_t waits[] = {
    7, 1, 8, 1, 0x10, 1, 0x18, 1, 0x20, 1, 0x28, 1, 0x30, 1, 0x38,
};
/* GPFIFO entries at 0x354: 205 then 7 x 161 dwords, LEVEL = subroutine. */
static const uint32_t fifo[8][2] = {
    {0x00400000, 0x33602}, {0x00800000, 0x28602},
    {0x00c00000, 0x28602}, {0x01000000, 0x28602},
    {0x01400000, 0x28602}, {0x01800000, 0x28602},
    {0x01c00000, 0x28602}, {0x02000000, 0x28602},
};

static void put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (i * 8));
}

static void build(uint8_t *blob)
{
    memset(blob, 0, BLOB_SIZE);
    for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); ++i)
        put32(blob + header[i][0], header[i][1]);
    for (size_t i = 0; i < sizeof(waits) / sizeof(waits[0]); ++i)
        put32(blob + 0x178 + i * 4, waits[i]);
    for (size_t i = 0; i < 8; ++i) {
        put32(blob + LIST + i * 8, fifo[i][0]);
        put32(blob + LIST + 4 + i * 8, fifo[i][1]);
    }
}

static uint32_t connections;

static size_t parse(const uint8_t *blob, size_t size, uint64_t limit,
    size_t capacity)
{
    osvgpu_nvumd_submit_entry out[16];
    connections = 99;
    const size_t n = osvgpu_nvumd_submit_parse(blob, size, limit, out,
        capacity, &connections);
    assert(n != 0 || connections == 0);
    return n;
}

int main(void)
{
    const uint64_t limit = OSVGPU_GPFIFO_GPU_VA_LIMIT;
    uint8_t blob[BLOB_SIZE + 8];
    osvgpu_nvumd_submit_entry decoded[8];

    build(blob);
    assert(osvgpu_nvumd_submit_has_magic(blob, BLOB_SIZE));
    assert(osvgpu_nvumd_submit_parse(blob, BLOB_SIZE, limit, decoded, 8, &connections) == 8);
    assert(connections == 8);
    for (size_t i = 0; i < 8; ++i) {
        assert(decoded[i].address == 0x200400000ull + i * 0x400000ull);
        assert(decoded[i].bytes == (i == 0 ? 205u : 161u) * 4u);
        assert(decoded[i].high_flags == 0x200u);
    }

    /* Size and capacity. */
    assert(parse(blob, BLOB_SIZE - 1, limit, 8) == 0);  /* partial entry */
    assert(parse(blob, BLOB_SIZE - 4, limit, 8) == 0);
    assert(parse(blob, 15, limit, 8) == 0);
    assert(parse(blob, BLOB_SIZE, limit, 7) == 0);      /* over capacity */
    assert(osvgpu_nvumd_submit_parse(NULL, BLOB_SIZE, limit, decoded, 8, &connections) == 0);
    assert(osvgpu_nvumd_submit_parse(blob, BLOB_SIZE, limit, NULL, 8, &connections) == 0);
    assert(osvgpu_nvumd_submit_parse(blob, BLOB_SIZE, limit, decoded, 8, NULL) == 0);

    /* Header. */
    put32(blob, 0x4e564442);
    assert(!osvgpu_nvumd_submit_has_magic(blob, BLOB_SIZE));
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    build(blob);
    put32(blob + 4, 0x00010002);
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);

    /* List offset: past the end, at the end (zero entries), inside the
     * header, unaligned, not a whole number of entries, huge. */
    const uint32_t offsets[] = {
        0x398, BLOB_SIZE, 0, 8, 0x178, 0x355, 0x356, 0x350, 0xfffffff8u,
    };
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        build(blob);
        put32(blob + 12, offsets[i]);
        assert(parse(blob, BLOB_SIZE, limit, 16) == 0);
    }
    build(blob);
    put32(blob + 12, BLOB_SIZE - 8);  /* one entry needs a wait count of 0 */
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    put32(blob + 0x178, 0);
    assert(parse(blob, BLOB_SIZE, limit, 8) == 1 && connections == 1);

    /* The wait count must match the entries and its pairs end before the
     * list. */
    build(blob);
    put32(blob + 0x178, 6);
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    put32(blob + 0x178, 8);
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    put32(blob + 0x178, 0xffffffffu);
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    {
        /* The measured CUDA_DEVICE_MAX_CONNECTIONS=1 and =2 blobs (0x35c and
         * 0x364 bytes, list at 0x354). */
        uint8_t one[0x35c] = {0}, two[0x364] = {0};
        put32(one, 0x4e564441); put32(one + 4, 0x00010004);
        put32(one + 12, LIST); put32(one + 0x18, 1);
        put32(one + LIST, 0x00400000); put32(one + LIST + 4, 0x28602);
        assert(parse(one, sizeof(one), limit, 8) == 1 && connections == 1);
        memcpy(two, one, LIST);
        put32(two + 0x178, 1); put32(two + 0x17c, 1); put32(two + 0x180, 8);
        put32(two + LIST, 0x00400000); put32(two + LIST + 4, 0x2a602);
        put32(two + LIST + 8, 0x00800000); put32(two + LIST + 12, 0x28602);
        assert(parse(two, sizeof(two), limit, 8) == 2 && connections == 2);
        /* Wait pairs running into the list. */
        put32(two + 12, 0x17c);
        assert(parse(two, sizeof(two), limit, 64) == 0);
    }

    /* Entries. Each case corrupts entry 3. */
    const uint32_t bad[][2] = {
        {0x01000002, 0x28602},      /* address not dword aligned */
        {0x01000001, 0x28602},      /* conditional fetch */
        {0x01000000, 0x28702},      /* undefined bit 8 */
        {0x01000000, 0x00002},      /* zero length */
        {0x01000000, 0x40000202},   /* length 0x100000 > MAX_DWORDS */
        {0xfffffffc, 0x8ff},        /* two dwords crossing 1 << 40 */
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        build(blob);
        put32(blob + LIST + 24, bad[i][0]);
        put32(blob + LIST + 28, bad[i][1]);
        assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    }
    /* The limit is exclusive and checked against the end of each entry. */
    build(blob);
    assert(parse(blob, BLOB_SIZE, 0x202000000ull + 161u * 4u, 8) == 8);
    assert(parse(blob, BLOB_SIZE, 0x202000000ull + 161u * 4u - 1u, 8) == 0);
    assert(parse(blob, BLOB_SIZE, 0x200400000ull, 8) == 0);
    /* Largest length and highest address that still fit. */
    put32(blob + LIST + 24, 0xfffffffc);
    put32(blob + LIST + 28, 0x3ffffcff);  /* 0xfffff dwords, GET_HI 0xff */
    assert(parse(blob, BLOB_SIZE, limit, 8) == 0);
    put32(blob + LIST + 24, 0xffc00000);
    assert(osvgpu_nvumd_submit_parse(blob, BLOB_SIZE, limit, decoded, 8, &connections) == 8);
    assert(decoded[3].address == 0xffffc00000ull &&
        decoded[3].bytes == 0xfffffu * 4u);

    /* SYNC is kept; GET_HI forms address bits 39:32. */
    build(blob);
    put32(blob + LIST + 4, 0x80033602);
    assert(osvgpu_nvumd_submit_parse(blob, BLOB_SIZE, limit, decoded, 8, &connections) == 8);
    assert(decoded[0].bytes == 820 && decoded[0].high_flags == 0x80000200u);
    put32(blob + LIST + 4, 0x000334ff);  /* LEVEL main, GET_HI 0xff */
    assert(osvgpu_nvumd_submit_parse(blob, BLOB_SIZE, limit, decoded, 8, &connections) == 8);
    assert(decoded[0].address == 0xff00400000ull && decoded[0].high_flags == 0);

    puts("nvumd submit parser: PASS");
    return 0;
}
