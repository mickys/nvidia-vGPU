/* SPDX-License-Identifier: MIT */
/* Card #603: the connection list of the 0xDC1 context blob nvcuda64.dll 539.72
 * passes to D3DKMTCreateContextVirtual. The vectors rebuild the fields of the
 * probe dumps (the ctxv-in dumps in 598/evidence/osvgpu-iter-{2,5,6}) that the
 * parser reads, plus the other non-zero words they carry. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "osvgpu/nvumd_context.h"

#define SIZE OSVGPU_NVUMD_CONTEXT_BYTES

static uint8_t blob[SIZE + 16];

static void put32(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (i * 8));
}

/* The dumped header and the other words: type 5, flags 0x601C, 0x200 at 0x1C,
 * 0xC001 at 0x20, 0x0C at 0x128, a process id at 0xD4C. */
static void build(uint32_t others)
{
    memset(blob, 0, sizeof(blob));
    put32(blob + 0x00, 0x4e564441u);
    put32(blob + 0x04, 0x00010004u);
    put32(blob + 0x08, SIZE);
    put32(blob + 0x0c, 0x4e562a2au);
    put32(blob + 0x10, 5);
    put32(blob + 0x14, 0x601c);
    put32(blob + 0x1c, 0x200);
    put32(blob + 0x20, 0xc001);
    put32(blob + 0x128, 0x0c);
    put32(blob + 0xd4c, 0x1234);
    for (uint32_t i = 0; i < others; ++i) {
        put32(blob + 0x30 + i * 8, 0x00000400u);
        put32(blob + 0x34 + i * 8, 0x0100ff00u);
    }
}

static int parse(size_t size, uint32_t *others)
{
    *others = 99;
    const int result = osvgpu_nvumd_context_parse(blob, size, others);
    assert(result == OSVGPU_NVUMD_CONTEXT_OK || *others == 0);
    return result;
}

static int cases;

static void expect(const char *name, size_t size, int result, uint32_t count)
{
    uint32_t others;
    const int got = parse(size, &others);
    printf("case nvumd context %s: result=%d others=%u\n", name, got, others);
    assert(got == result);
    assert(others == count);
    ++cases;
}

int main(void)
{
    uint32_t others;

    /* Measured: 1, 2 and the default 8 connections. */
    build(0);
    expect("one connection", SIZE, OSVGPU_NVUMD_CONTEXT_OK, 0);
    build(1);
    expect("two connections", SIZE, OSVGPU_NVUMD_CONTEXT_OK, 1);
    build(7);
    expect("eight connections", SIZE, OSVGPU_NVUMD_CONTEXT_OK, 7);

    /* Not a 0xDC1 blob: no list. */
    build(7);
    expect("0xC68 size", 0xc68, OSVGPU_NVUMD_CONTEXT_NONE, 0);
    expect("one byte short", SIZE - 1, OSVGPU_NVUMD_CONTEXT_NONE, 0);
    expect("one byte long", SIZE + 1, OSVGPU_NVUMD_CONTEXT_NONE, 0);
    expect("three bytes", 3, OSVGPU_NVUMD_CONTEXT_NONE, 0);
    put32(blob, 0x4556474fu); /* our own escape magic */
    expect("other magic", SIZE, OSVGPU_NVUMD_CONTEXT_NONE, 0);
    assert(osvgpu_nvumd_context_parse(NULL, SIZE, &others) ==
        OSVGPU_NVUMD_CONTEXT_NONE && others == 0);
    assert(osvgpu_nvumd_context_parse(blob, SIZE, NULL) ==
        OSVGPU_NVUMD_CONTEXT_BAD);

    /* A 0xDC1 blob with a wrong header word. */
    static const struct { const char *name; uint32_t offset, value; } header[] = {
        {"version", 0x04, 0x00010000u}, {"size word", 0x08, 0xdc0},
        {"reply tag", 0x0c, 0x4e564b4du}, {"type 2", 0x10, 2},
    };
    for (size_t i = 0; i < sizeof(header) / sizeof(header[0]); ++i) {
        build(1);
        put32(blob + header[i].offset, header[i].value);
        expect(header[i].name, SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    }

    /* Eight others: the eighth slot must be the terminator. */
    build(8);
    expect("eight others", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    build(31); /* the whole region filled, no terminator before 0x128 */
    expect("no terminator", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);

    /* Each half of an entry is checked. */
    build(3);
    put32(blob + 0x30 + 2 * 8, 0x00000401u);
    expect("entry low", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    build(3);
    put32(blob + 0x34 + 1 * 8, 0x0100fe00u);
    expect("entry high", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    build(3);
    put32(blob + 0x34 + 0 * 8, 0);
    expect("entry high zero", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    build(3);
    put32(blob + 0x30 + 0 * 8, 0);
    expect("entry low zero", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);

    /* After the terminator, zeros up to 0x128 only. */
    build(2);
    put32(blob + 0x30 + 3 * 8, 0x00000400u);
    put32(blob + 0x34 + 3 * 8, 0x0100ff00u);
    expect("entry after the terminator", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    build(2);
    blob[0x127] = 1;
    expect("byte before 0x128", SIZE, OSVGPU_NVUMD_CONTEXT_BAD, 0);
    build(2);
    blob[0x128] = 0x0d; /* the next field may hold anything */
    expect("field at 0x128", SIZE, OSVGPU_NVUMD_CONTEXT_OK, 2);

    printf("RESULT nvumd context PASS (%d cases)\n", cases);
    return 0;
}
