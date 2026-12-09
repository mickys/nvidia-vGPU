/* SPDX-License-Identifier: MIT */
/* The host transport for NVIDIA's CUDA allocations (cards #602, #607), with the
 * real wire encoders of a GPU-MMU build. The library's default push buffer is
 * 32 MiB (8192 pages); after its 10th submit it asks 58 MiB (14848 pages).
 * Each page list goes to the host in one indirect ALLOC_MEMORY message that
 * names one PFN table page per 512 pages; the address range and its map
 * follow. The limit is 64 MiB (16384 pages); over it is refused.
 *
 * Built with OSVGPU_INTERNAL_GPUMMU=1 it must pass. Two revert controls must
 * fail: GPUMMU=0 (the 6144-page transport before #602) and
 * OSVGPU_NVUMD_ALLOC_MAX_PAGES=8192 (the 32 MiB limit before #607). */
#include "osvgpu/wire.h"
#include <stdio.h>
#include <stdlib.h>

static int failures;

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); ++failures; } } while (0)

static uint32_t u32_at(const uint8_t *m, unsigned off)
{
    return (uint32_t)m[off] | (uint32_t)m[off + 1] << 8 | (uint32_t)m[off + 2] << 16 |
           (uint32_t)m[off + 3] << 24;
}

static uint64_t u64_at(const uint8_t *m, unsigned off)
{
    return (uint64_t)u32_at(m, off) | (uint64_t)u32_at(m, off + 4) << 32;
}

static osvgpu_alloc_memory memory(uint32_t pages)
{
    osvgpu_alloc_memory mem = {0};
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = 0xc1d30001u;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = (uint64_t)pages * OSVGPU_PAGE_BYTES;
    mem.page_count = pages;
    mem.page_pfn = 0x1000u;
    return mem;
}

/* One message for the pages, with this many table pages; the range and the map
 * of the same span. Prints one line per case. */
static void accepted(uint32_t pages, uint32_t tables)
{
    uint8_t msg[OSVGPU_PAGE_BYTES];
    uint64_t roots[OSVGPU_NVUMD_ALLOC_MAX_PAGES / OSVGPU_PFN_TABLE_ENTRIES + 1];
    osvgpu_alloc_memory mem = memory(pages);
    const uint32_t expected = (pages + OSVGPU_PFN_TABLE_ENTRIES - 1u) / OSVGPU_PFN_TABLE_ENTRIES;
    int ok = 1, status;
    CHECK(expected == tables);
    for (uint32_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i)
        roots[i] = 0x200000u + i;
    status = osvgpu_encode_alloc_memory_indirect(msg, sizeof msg, &mem, roots, tables, 77);
    ok &= status == OSVGPU_OK;
    if (status == OSVGPU_OK) {
        osvgpu_header header;
        ok &= osvgpu_header_read(msg, sizeof msg, &header) == OSVGPU_OK &&
              header.length == OSVGPU_ALLOC_MEMORY_MESSAGE;
        ok &= u32_at(msg, 0x50) == (tables << 16 | 1u);
        ok &= u32_at(msg, 0x48) == pages && u64_at(msg, 0x40) == mem.length;
        for (uint32_t i = 0; i < tables; ++i)
            ok &= u64_at(msg, 0x58 + i * 8) == roots[i];
    }
    /* A table count that does not cover the pages is refused. */
    ok &= osvgpu_encode_alloc_memory_indirect(msg, sizeof msg, &mem, roots, tables - 1u, 77) ==
          OSVGPU_ERR_FORMAT;

    osvgpu_alloc_virtmem virt = {0};
    virt.h_client = mem.h_client;
    virt.h_device = mem.h_device;
    virt.h_vaspace = OSVGPU_VAS_H_OBJECT;
    virt.h_memory = 0xc1d90021u;
    virt.flags = OSVGPU_VIRT_FLAGS;
    virt.attr = OSVGPU_VIRT_ATTR;
    virt.size = mem.length;
    ok &= osvgpu_encode_alloc_virtmem_range(msg, sizeof msg, &virt, 78) == OSVGPU_OK;

    osvgpu_map_dma map = {0};
    map.h_client = mem.h_client;
    map.h_device = mem.h_device;
    map.h_dma = virt.h_memory;
    map.h_memory = mem.h_memory;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = 0x100000000ull;
    map.length = mem.length;
    ok &= osvgpu_encode_map_dma_range(msg, sizeof msg, &map, 79) == OSVGPU_OK &&
          u64_at(msg, 0x38) == mem.length;

    printf("case pages=%u messages=1 tables=%u %s\n", pages, tables, ok ? "PASS" : "FAIL");
    if (!ok)
        ++failures;
}

int main(void)
{
    uint8_t msg[OSVGPU_PAGE_BYTES];
    uint64_t roots[OSVGPU_NVUMD_ALLOC_MAX_PAGES / OSVGPU_PFN_TABLE_ENTRIES + 1];
    for (uint32_t i = 0; i < sizeof(roots) / sizeof(roots[0]); ++i)
        roots[i] = 0x200000u + i;

    printf("transport max pages=%u nvumd max pages=%u\n", (unsigned)OSVGPU_TRANSPORT_MAX_PAGES,
           (unsigned)OSVGPU_NVUMD_ALLOC_MAX_PAGES);
    CHECK(OSVGPU_NVUMD_ALLOC_MAX_PAGES == 16384u);
    CHECK(OSVGPU_TRANSPORT_MAX_PAGES >= OSVGPU_NVUMD_ALLOC_MAX_PAGES);
    CHECK(OSVGPU_RESOURCE_PFN_TABLES * OSVGPU_PFN_TABLE_ENTRIES >= OSVGPU_NVUMD_ALLOC_MAX_PAGES);
    /* Our own resources keep their limits. */
    CHECK(OSVGPU_RESOURCE_MAX_PAGES == 4096u && OSVGPU_RG32_ARRAY_MAX_PAGES == 6144u);

    accepted(4097, 9);
    accepted(6144, 12);
    accepted(6145, 13);
    accepted(8192, 16);
    accepted(14848, 29); /* card #607: the library's 0x3a00000 request */
    accepted(16384, 32);

    /* 16385 pages: refused by the encoder, and so are a range and a map of
     * 64 MiB + 4 KiB. */
    osvgpu_alloc_memory mem = memory(16385);
    int refused = osvgpu_encode_alloc_memory_indirect(msg, sizeof msg, &mem, roots, 33, 77) ==
                  OSVGPU_ERR_RANGE;
    osvgpu_alloc_virtmem virt = {0};
    virt.h_client = mem.h_client;
    virt.h_device = mem.h_device;
    virt.h_vaspace = OSVGPU_VAS_H_OBJECT;
    virt.h_memory = 0xc1d90021u;
    virt.flags = OSVGPU_VIRT_FLAGS;
    virt.attr = OSVGPU_VIRT_ATTR;
    virt.size = mem.length;
    refused &= osvgpu_encode_alloc_virtmem_range(msg, sizeof msg, &virt, 78) == OSVGPU_ERR_RANGE;
    osvgpu_map_dma map = {0};
    map.h_client = mem.h_client;
    map.h_device = mem.h_device;
    map.h_dma = virt.h_memory;
    map.h_memory = mem.h_memory;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = 0x100000000ull;
    map.length = mem.length;
    refused &= osvgpu_encode_map_dma_range(msg, sizeof msg, &map, 79) == OSVGPU_ERR_RANGE;
    printf("case pages=16385 refused %s\n", refused ? "PASS" : "FAIL");
    if (!refused)
        ++failures;

    printf("RESULT nvumd transport %s\n", failures ? "FAIL" : "PASS");
    printf("EXIT %d\n", failures ? 1 : 0);
    return failures ? 1 : 0;
}
