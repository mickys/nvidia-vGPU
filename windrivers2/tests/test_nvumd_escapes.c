/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "osvgpu/nvumd_escape.h"

#ifdef _WIN32
#include <windows.h>
#include <d3dkmthk.h>
#include "osvgpu/umd_protocol.h"
#endif

/* The UVA heap window the GPU-MMU build reports (card #595): the top half of
 * the 40-bit space the GPUVA layer maps. The default build reports none. */
#define UVA_BASE (UINT64_C(1) << 39)
#define UVA_LIMIT (UINT64_C(1) << 40)

struct escape_case {
    const char *name;
    uint32_t id;
    uint32_t command;
    uint32_t bytes;
};

static const struct escape_case cases[] = {
    {"sm-order", 0x0500002b, 0x2080121b, 0x185c},
    {"fb-info", 0x0500002b, 0x20808159, 0x190},
    {"uva", 0x01000113, 0, 0x45},
    {"context-channel", 0x02000002, 0, 0x65},
    {"process-adapter", 0x02000026, 0, 0xdc},
    {"context-property", 0x01000090, 0, 0x3c},
    {"unknown", 0x0100ffff, 0, 0x30},
};

static void prepare(uint8_t *packet, const struct escape_case *test)
{
    memset(packet, 0xa5, test->bytes);
    memset(packet, 0, 0x30);
    osvgpu_nvesc_put32(packet, 0, 0x4e564441);
    osvgpu_nvesc_put32(packet, 4, 0x00010002);
    osvgpu_nvesc_put32(packet, 8, test->bytes);
    osvgpu_nvesc_put32(packet, 0x0c, 0x4e562a2a);
    osvgpu_nvesc_put32(packet, 0x10, test->id);
    if (test->command) {
        osvgpu_nvesc_put32(packet, 0x30, 0);
        osvgpu_nvesc_put32(packet, 0x34, 0xff030000);
        osvgpu_nvesc_put32(packet, 0x38, test->command);
        osvgpu_nvesc_put32(packet, 0x3c, test->bytes - 0x44);
    }
}

static void expected_reply(uint8_t *packet, const struct escape_case *test,
                           uint64_t floor, uint64_t limit)
{
    prepare(packet, test);
    switch (test->id) {
    case 0x0500002b:
        memset(packet + 0x40, 0, 4);
        if (test->command == 0x20808159) {
            packet[0x40] = 0x56;
        } else {
            memset(packet + 0x44, 0, 0x1818);
            packet[0x54] = 1;
            packet[0x1844] = 2;
            packet[0x1846] = 1;
        }
        break;
    case 0x01000113:
        memset(packet + 0x30, 0, 0x15);
        packet[0x30] = floor < limit;
        memcpy(packet + 0x35, &floor, 8);
        memcpy(packet + 0x3d, &limit, 8);
        break;
    case 0x02000002:
        memset(packet + 0x40, 0, 4);
        memset(packet + 0x4c, 0, 8);
        break;
    case 0x02000026:
        memset(packet + 0x38, 0, 0xa4);
        break;
    case 0x01000090:
        packet[0x2c] = 1;
        break;
    }
}

#ifdef _WIN32
static int run_cases(D3DKMT_HANDLE adapter, D3DKMT_HANDLE device)
{
    uint8_t packet[0x185c];
    uint8_t expected[sizeof(packet)];
    int failed = 0;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct escape_case *test = &cases[i];
        D3DKMT_ESCAPE request = {0};
        uint8_t gpummu[sizeof(packet)];
        const char *range = "";
        prepare(packet, test);
        /* The default build answers the UVA query with no window, the
         * GPU-MMU build with [UVA_BASE, UVA_LIMIT); either one passes and
         * the line says which. */
        expected_reply(expected, test, 0, 0);
        expected_reply(gpummu, test, UVA_BASE, UVA_LIMIT);
        request.hAdapter = adapter;
        request.hDevice = device;
        request.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        request.pPrivateDriverData = packet;
        request.PrivateDriverDataSize = test->bytes;
        const uint32_t status = (uint32_t)D3DKMTEscape(&request);
        const uint32_t want = test->id == 0x0100ffff ? 0xc000000du : 0;
        int passed = status == want && !memcmp(packet, expected, test->bytes);
        if (test->id == 0x01000113) {
            if (passed) {
                range = " range=invalid";
            } else if (status == want && !memcmp(packet, gpummu, test->bytes)) {
                passed = 1;
                range = " range=gpummu";
            } else {
                range = " range=unexpected";
            }
        }
        printf("ESCAPE %s %s status=0x%08x%s\n", test->name,
               passed ? "PASS" : "FAIL", (unsigned)status, range);
        failed |= !passed;
    }
    return failed;
}

/* The scheduler requires `EXIT <code>` as the last stdout line. */
static int finish(int code)
{
    printf("EXIT %d\n", code);
    fflush(stdout);
    return code;
}

int main(void)
{
    D3DKMT_ENUMADAPTERS adapters = {0};

    if (D3DKMTEnumAdapters(&adapters) != 0) {
        puts("RESULT nvumd-escapes enum failed");
        return finish(1);
    }
    int result = 1;
    int found = 0;
    for (UINT i = 0; i < adapters.NumAdapters; ++i) {
        const D3DKMT_HANDLE adapter = adapters.Adapters[i].hAdapter;
        osvgpu_umd_adapter_info info = {0};
        D3DKMT_QUERYADAPTERINFO query = {0};
        query.hAdapter = adapter;
        query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
        query.pPrivateDriverData = &info;
        query.PrivateDriverDataSize = sizeof(info);
        if (!found && D3DKMTQueryAdapterInfo(&query) == 0 &&
            info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC) {
            D3DKMT_CREATEDEVICE create = {0};
            found = 1;
            create.hAdapter = adapter;
            if (D3DKMTCreateDevice(&create) == 0) {
                D3DKMT_DESTROYDEVICE destroy = {0};
                result = run_cases(adapter, create.hDevice);
                destroy.hDevice = create.hDevice;
                if (D3DKMTDestroyDevice(&destroy) != 0)
                    result = 1;
            }
        }
        D3DKMT_CLOSEADAPTER close = {0};
        close.hAdapter = adapter;
        if (D3DKMTCloseAdapter(&close) != 0) {
            puts("RESULT nvumd-escapes close failed");
            return finish(1);
        }
    }
    puts(result ? "RESULT nvumd-escapes FAIL" : "RESULT nvumd-escapes PASS");
    return finish(result);
}
#else
int main(void)
{
    uint8_t storage[0x185d];
    uint8_t *packet = storage + 1; /* Packet data need not be aligned. */
    uint8_t expected[0x185c];
    const uint64_t floor = UVA_BASE;
    const uint64_t limit = UVA_LIMIT;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct escape_case *test = &cases[i];
        const osvgpu_nvesc_result want = test->id == 0x0100ffff
            ? OSVGPU_NVESC_UNSUPPORTED : OSVGPU_NVESC_REPLIED;
        prepare(packet, test);
        expected_reply(expected, test, floor, limit);
        if (osvgpu_nvesc_reply(packet, test->bytes, floor, limit) != want ||
            memcmp(packet, expected, test->bytes)) {
            fprintf(stderr, "%s: unexpected reply\n", test->name);
            return 1;
        }

        prepare(packet, test);
        prepare(expected, test);
        for (uint32_t bytes = 0; bytes < test->bytes; ++bytes) {
            if (osvgpu_nvesc_reply(packet, bytes, floor, limit) !=
                    OSVGPU_NVESC_MALFORMED ||
                memcmp(packet, expected, test->bytes)) {
                fprintf(stderr, "%s: accepted or changed a truncated packet\n",
                        test->name);
                return 1;
            }
        }
    }

    prepare(packet, &cases[0]);
    osvgpu_nvesc_put32(packet, 0x3c, UINT32_MAX);
    prepare(expected, &cases[0]);
    osvgpu_nvesc_put32(expected, 0x3c, UINT32_MAX);
    if (osvgpu_nvesc_reply(packet, cases[0].bytes, floor, limit) !=
            OSVGPU_NVESC_MALFORMED ||
        memcmp(packet, expected, cases[0].bytes))
        return 1;

    prepare(packet, &cases[2]);
    expected_reply(expected, &cases[2], 0, 0);
    if (osvgpu_nvesc_reply(packet, cases[2].bytes, 0, 0) !=
            OSVGPU_NVESC_REPLIED ||
        memcmp(packet, expected, cases[2].bytes))
        return 1;

    puts("RESULT nvumd-escape builders PASS");
    return 0;
}
#endif
