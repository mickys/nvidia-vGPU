// SPDX-License-Identifier: MIT
// The adapter record that NVIDIA's 535-branch user-mode libraries ask the
// miniport for (card #594, include/osvgpu/nvumd_record.h).
//
// Offline (no arguments): builds the record and checks the fields against the
//   numbers measured from nvcuda64.dll 539.72, written here as literals.
// On a guest (--kernel): finds the osvgpu adapter by its own 28-byte record,
//   sends the request the library sends (the 16-byte header in a buffer of
//   0xac67 bytes, the rest filled with 0xa5), and checks that the miniport
//   answers with exactly the record the builder makes, with the GPC and TPC
//   counts the miniport read from the host (card #601; checked for range
//   here and then copied into the expected record). It then asks for the
//   28-byte record again: the two must not disturb each other.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "osvgpu/nvumd_record.h"
#include "osvgpu/umd_protocol.h"

typedef struct { UINT hAdapter; LUID luid; ULONG sources; BOOL move_regions; } kmt_adapter;
typedef struct { ULONG count; kmt_adapter *adapters; } kmt_enum;
typedef struct { UINT hAdapter; } kmt_close;
typedef struct { UINT hAdapter; UINT type; void *data; UINT bytes; } kmt_query;
typedef LONG (WINAPI *kmt_enum_fn)(kmt_enum *);
typedef LONG (WINAPI *kmt_close_fn)(const kmt_close *);
typedef LONG (WINAPI *kmt_query_fn)(const kmt_query *);

static unsigned failures;

static void check(const char *what, unsigned long got, unsigned long want)
{
    if (got != want) {
        printf("FAIL %s: got 0x%lx, want 0x%lx\n", what, got, want);
        ++failures;
    }
}

/* The numbers the library needs, as measured; not the header's names. */
static void check_fields(const uint8_t *r)
{
    static const uint32_t classes[] = {0x0080, 0x2080, 0x90f1, 0xc56f, 0xc7b5,
                                       0xc997, 0xc9c0, 0xc9b7};
    unsigned i, compute = 0;
    check("magic", osvgpu_nvumd_get32(r, 0x0), 0x4e564441);
    check("version", osvgpu_nvumd_get32(r, 0x4), 0x00010004);
    check("size", osvgpu_nvumd_get32(r, 0x8), 0xac67);
    check("reply tag", osvgpu_nvumd_get32(r, 0xc), 0x4e564b4d);
    check("status", osvgpu_nvumd_get32(r, 0x10), 1);
    check("architecture", osvgpu_nvumd_get32(r, 0xe8), 0x190);
    check("implementation", osvgpu_nvumd_get32(r, 0xec), 0x2);
    check("node flags", osvgpu_nvumd_get32(r, 0x150c), 0x60);
    check("gpu count", osvgpu_nvumd_get32(r, 0x35fc), 1);
    check("node type", osvgpu_nvumd_get32(r, 0x5551), 1);
    check("node hardware queue", osvgpu_nvumd_get32(r, 0x5559), 0);
    check("node count", osvgpu_nvumd_get32(r, 0x58b5), 1);
    /* Card #601: GPC count at 0x24d and TPC count at 0x25d, never zero. */
    check("gpc count in 1..12", osvgpu_nvumd_get32(r, 0x24d) - 1u < 12u, 1);
    check("tpc count >= gpc count",
          osvgpu_nvumd_get32(r, 0x25d) >= osvgpu_nvumd_get32(r, 0x24d), 1);
    check("tpc count <= 240", osvgpu_nvumd_get32(r, 0x25d) <= 240u, 1);
    check("class count", osvgpu_nvumd_get32(r, 0x9955), 8);
    for (i = 0; i < sizeof(classes) / sizeof(classes[0]); ++i) {
        check("class", osvgpu_nvumd_get32(r, 0x9959 + i * 4), classes[i]);
        if (osvgpu_nvumd_get32(r, 0x9959 + i * 4) == 0xc9c0)
            compute = 0xc9c0;
    }
    {
        /* Card #595: device name (UTF-16 at 0xab77) and total memory (u64 at
         * 0x9925); the miniport reports 6 GiB and has no name from the host. */
        static const char name[] = "NVIDIA RTX 6000 Ada-6Q";
        char got[64];
        uint64_t memory;
        for (i = 0; i < 63; ++i) {
            const unsigned lo = r[0xab77 + i * 2], hi = r[0xab77 + i * 2 + 1];
            got[i] = hi == 0 && lo < 0x80 ? (char)lo : '?';
            if (lo == 0 && hi == 0)
                break;
        }
        got[i] = '\0';
        memcpy(&memory, r + 0x9925, sizeof(memory));
        printf("case nvumd record device: name=\"%s\" memory=0x%llx\n", got,
               (unsigned long long)memory);
        check("device name", strcmp(got, name) == 0, 1);
        check("total memory", (unsigned long)(memory >> 20), 6ul * 1024);
        check("total memory low bits", (unsigned long)(memory & 0xfffff), 0);
    }
    printf("case nvumd record fields: arch=0x%x impl=0x%x nodes=%u type=%u hwqueue=%u "
           "flags=0x%x gpus=%u classes=%u compute=0x%x gpcs=%u tpcs=%u\n",
           (unsigned)osvgpu_nvumd_get32(r, 0xe8), (unsigned)osvgpu_nvumd_get32(r, 0xec),
           (unsigned)osvgpu_nvumd_get32(r, 0x58b5), (unsigned)osvgpu_nvumd_get32(r, 0x5551),
           (unsigned)osvgpu_nvumd_get32(r, 0x5559), (unsigned)osvgpu_nvumd_get32(r, 0x150c),
           (unsigned)osvgpu_nvumd_get32(r, 0x35fc), (unsigned)osvgpu_nvumd_get32(r, 0x9955),
           compute, (unsigned)osvgpu_nvumd_get32(r, 0x24d),
           (unsigned)osvgpu_nvumd_get32(r, 0x25d));
}

static int own_record(kmt_query_fn query, UINT adapter, osvgpu_umd_adapter_info *info)
{
    kmt_query args = {adapter, 0 /* KMTQAITYPE_UMDRIVERPRIVATE */, info, sizeof(*info)};
    memset(info, 0, sizeof(*info));
    return query(&args) >= 0 && info->magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC;
}

static int run_kernel(uint8_t *record, uint8_t *expected)
{
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    kmt_enum_fn enumerate = gdi ? (kmt_enum_fn)(void *)GetProcAddress(gdi, "D3DKMTEnumAdapters2") : NULL;
    kmt_query_fn query = gdi ? (kmt_query_fn)(void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo") : NULL;
    kmt_close_fn close = gdi ? (kmt_close_fn)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter") : NULL;
    kmt_adapter adapters[16];
    kmt_enum list = {16, adapters};
    osvgpu_umd_adapter_info own;
    unsigned i, found = 0;
    LONG status;

    if (!enumerate || !query || !close) {
        printf("FAIL gdi32 entry points\n");
        return 1;
    }
    status = enumerate(&list);
    if (status < 0) {
        printf("FAIL D3DKMTEnumAdapters2 0x%08lx\n", (unsigned long)status);
        return 1;
    }
    for (i = 0; i < list.count; ++i) {
        if (!found && own_record(query, adapters[i].hAdapter, &own)) {
            kmt_query args = {adapters[i].hAdapter, 0, record, OSVGPU_NVUMD_RECORD_BYTES};
            found = 1;
            memset(record, 0xa5, OSVGPU_NVUMD_RECORD_BYTES);
            osvgpu_nvumd_put32(record, 0x0, 0x4e564441);
            osvgpu_nvumd_put32(record, 0x4, 0x00010004);
            osvgpu_nvumd_put32(record, 0x8, 0xac67);
            osvgpu_nvumd_put32(record, 0xc, 0x4e562a2a);
            osvgpu_nvumd_put32(record, 0x10, 1);
            status = query(&args);
            printf("case nvumd record query: status=0x%08lx bytes=0x%x\n",
                   (unsigned long)status, OSVGPU_NVUMD_RECORD_BYTES);
            check("query status", (unsigned long)status, 0);
            if (status >= 0) {
                osvgpu_nvumd_geometry host = {0};
                int same;
                host.gpc_count = osvgpu_nvumd_get32(record, 0x24d);
                host.num_tpc = (uint16_t)osvgpu_nvumd_get32(record, 0x25d);
                osvgpu_nvumd_record_set_geometry(expected, &host);
                same = memcmp(record, expected, OSVGPU_NVUMD_RECORD_BYTES) == 0;
                check_fields(record);
                printf("case nvumd record equals builder: %s\n", same ? "yes" : "no");
                check("record equals builder", (unsigned long)same, 1);
            }
            printf("case osvgpu record after: %s size=%u\n",
                   own_record(query, adapters[i].hAdapter, &own) ? "present" : "missing",
                   (unsigned)own.size);
            check("osvgpu record size", own.size, sizeof(own));
        }
        close(&(kmt_close){adapters[i].hAdapter});
    }
    printf("case osvgpu adapter: %s of %lu\n", found ? "found" : "missing", list.count);
    check("osvgpu adapter found", found, 1);
    return 0;
}

int main(int argc, char **argv)
{
    uint8_t *expected = malloc(OSVGPU_NVUMD_RECORD_BYTES);
    uint8_t *record = malloc(OSVGPU_NVUMD_RECORD_BYTES);
    if (!expected || !record) {
        printf("FAIL allocation\nRESULT nvumd record FAIL\nEXIT 1\n");
        return 1;
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    memset(expected, 0xa5, OSVGPU_NVUMD_RECORD_BYTES);
    osvgpu_nvumd_record_fill(expected);
    osvgpu_nvumd_record_set_device(expected, "NVIDIA RTX 6000 Ada-6Q",
                                   6ull * 1024 * 1024 * 1024);
    if (argc > 1 && strcmp(argv[1], "--kernel") == 0) {
        run_kernel(record, expected);
    } else {
        unsigned i, nonzero = 0;
        /* The counts the c03 host gave (card #601): 11 GPCs, 64 TPCs. */
        osvgpu_nvumd_geometry host = {0};
        host.gpc_count = 11;
        host.num_tpc = 64;
        osvgpu_nvumd_record_set_geometry(expected, &host);
        check("gpc count field", osvgpu_nvumd_get32(expected, 0x24d), 11);
        check("tpc count field", osvgpu_nvumd_get32(expected, 0x25d), 64);
        check_fields(expected);
        for (i = 0; i < OSVGPU_NVUMD_RECORD_BYTES; ++i)
            nonzero += expected[i] != 0;
        /* 13 in the 5 header words, 8 in the 7 single fields, 15 in the
         * 8 classes (0x0080 has one), 22 in the device name and 2 in the
         * total memory, 1 each in the GPC and TPC counts; their zero bytes
         * do not count. */
        printf("case nvumd record builder: nonzero bytes=%u\n", nonzero);
        check("builder nonzero bytes", nonzero, 62);
    }
    printf("RESULT nvumd record %s\n", failures ? "FAIL" : "PASS");
    printf("EXIT %d\n", failures ? 1 : 0);
    return failures ? 1 : 0;
}
