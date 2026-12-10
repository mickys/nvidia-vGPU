/* SPDX-License-Identifier: MIT */
#include <stdio.h>
#include "osvgpu/nvumd_escape.h"
#include "osvgpu/nvumd_alloc.h"
#ifndef _WIN32
#include "nvumd_geometry_fixture.h"
#endif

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
    uint32_t arg; /* the first params word of a GR control */
};

static const struct escape_case cases[] = {
    {"sm-order", 0x0500002b, 0x2080121b, 0x185c, 0},
    {"fb-info", 0x0500002b, 0x20808159, 0x190, 0},
    {"uva", 0x01000113, 0, 0x45, 0},
    {"context-channel", 0x02000002, 0, 0x65, 0},
    {"process-adapter", 0x02000026, 0, 0xdc, 0},
    {"context-property", 0x01000090, 0, 0x3c, 0},
    {"unknown", 0x0100ffff, 0, 0x30, 0},
    /* Card #601: the GR controls, answered from the host's geometry. */
    {"gpc-info", 0x0500002b, 0x20800137, 0x48, 0},
    {"tpc-info", 0x0500002b, 0x20800138, 0x4c, 0},
    {"tpc-info-bad-gpc", 0x0500002b, 0x20800138, 0x4c, 12},
};

static int gr_case(const struct escape_case *test)
{
    return test->command == 0x2080121b || test->command == 0x20800137 ||
           test->command == 0x20800138;
}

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
        if (test->command == 0x20800138)
            osvgpu_nvesc_put32(packet, 0x44, test->arg);
    }
}

/* `g` is the geometry the reply must carry: the fixture's offline, the
 * one read back from the guest's own replies on a guest. */
static void expected_reply(uint8_t *packet, const struct escape_case *test,
                           uint64_t floor, uint64_t limit,
                           const osvgpu_nvumd_geometry *g)
{
    prepare(packet, test);
    switch (test->id) {
    case 0x0500002b:
        memset(packet + 0x40, 0, 4);
        if (test->command == 0x20808159) {
            packet[0x40] = 0x56;
        } else if (test->command == 0x20800137) {
            osvgpu_nvesc_put32(packet, 0x44, g->gpc_mask);
        } else if (test->command == 0x20800138) {
            if (test->arg < 12 && (g->gpc_mask >> test->arg & 1))
                osvgpu_nvesc_put32(packet, 0x48, g->tpc_mask[test->arg]);
            else
                packet[0x40] = 0x1f;
        } else {
            memset(packet + 0x44, 0, 0x1818);
            for (uint32_t i = 0; i < g->num_sm; ++i)
                memcpy(packet + 0x44 + i * 12, g->sm[i], 12);
            memcpy(packet + 0x1844, &g->num_sm, 2);
            memcpy(packet + 0x1846, &g->num_tpc, 2);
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
/* Takes the geometry a GR reply carries into *g and checks that it is a
 * plausible GPU: nonzero masks and counts, entries inside them. The
 * comparison with expected_reply() then checks every other byte. */
static int learn(const uint8_t *reply, const struct escape_case *test,
                 osvgpu_nvumd_geometry *g)
{
    if (test->command == 0x20800137) {
        g->gpc_mask = osvgpu_nvesc_get32(reply, 0x44);
        return g->gpc_mask != 0 && g->gpc_mask < 0x1000u;
    }
    if (test->command == 0x20800138) {
        if (test->arg >= 12)
            return 1;
        g->tpc_mask[test->arg] = osvgpu_nvesc_get32(reply, 0x48);
        return g->tpc_mask[test->arg] != 0;
    }
    memcpy(&g->num_sm, reply + 0x1844, 2);
    memcpy(&g->num_tpc, reply + 0x1846, 2);
    if (g->num_sm == 0 || g->num_sm > 240 || g->num_tpc == 0 ||
        g->num_sm % g->num_tpc != 0 || g->num_sm / g->num_tpc > 4)
        return 0;
    for (uint32_t i = 0; i < g->num_sm; ++i) {
        memcpy(g->sm[i], reply + 0x44 + i * 12, 12);
        if (g->sm[i][0] >= 12 || g->sm[i][2] >= g->num_sm / g->num_tpc ||
            g->sm[i][3] >= g->num_tpc)
            return 0;
    }
    return 1;
}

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
        osvgpu_nvumd_geometry host = {0};
        int plausible = 1;
        prepare(packet, test);
        /* The default build answers the UVA query with no window, the
         * GPU-MMU build with [UVA_BASE, UVA_LIMIT); either one passes and
         * the line says which. */
        request.hAdapter = adapter;
        request.hDevice = device;
        request.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
        request.pPrivateDriverData = packet;
        request.PrivateDriverDataSize = test->bytes;
        const uint32_t status = (uint32_t)D3DKMTEscape(&request);
        const uint32_t want = test->id == 0x0100ffff ? 0xc000000du : 0;
        if (gr_case(test))
            plausible = learn(packet, test, &host);
        expected_reply(expected, test, 0, 0, &host);
        expected_reply(gpummu, test, UVA_BASE, UVA_LIMIT, &host);
        int passed = plausible && status == want &&
                     !memcmp(packet, expected, test->bytes);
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
        if (test->command == 0x2080121b)
            printf("ESCAPE sm-order host: sms=%u tpcs=%u\n",
                   (unsigned)host.num_sm, (unsigned)host.num_tpc);
        else if (test->command == 0x20800137)
            printf("ESCAPE gpc-info host: mask=0x%x\n", (unsigned)host.gpc_mask);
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
    static uint8_t blob[OSVGPU_TEST_GR_BLOB_BYTES];
    osvgpu_nvumd_geometry geometry;

    osvgpu_test_gr_blob(blob);
    if (osvgpu_test_gr_parse(&geometry, blob) != 0 || geometry.num_sm != 128 ||
        geometry.num_tpc != 64 || geometry.gpc_mask != 0xf7f) {
        fprintf(stderr, "fixture geometry rejected\n");
        return 1;
    }

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const struct escape_case *test = &cases[i];
        const osvgpu_nvesc_result want = test->id == 0x0100ffff
            ? OSVGPU_NVESC_UNSUPPORTED : OSVGPU_NVESC_REPLIED;
        prepare(packet, test);
        expected_reply(expected, test, floor, limit, &geometry);
        if (osvgpu_nvesc_reply(packet, test->bytes, floor, limit, &geometry) != want ||
            memcmp(packet, expected, test->bytes)) {
            fprintf(stderr, "%s: unexpected reply\n", test->name);
            return 1;
        }

        prepare(packet, test);
        prepare(expected, test);
        for (uint32_t bytes = 0; bytes < test->bytes; ++bytes) {
            if (osvgpu_nvesc_reply(packet, bytes, floor, limit, &geometry) !=
                    OSVGPU_NVESC_MALFORMED ||
                memcmp(packet, expected, test->bytes)) {
                fprintf(stderr, "%s: accepted or changed a truncated packet\n",
                        test->name);
                return 1;
            }
        }

        /* Without host geometry a GR control is refused, untouched. */
        if (gr_case(test)) {
            prepare(packet, test);
            prepare(expected, test);
            if (osvgpu_nvesc_reply(packet, test->bytes, floor, limit, NULL) !=
                    OSVGPU_NVESC_UNSUPPORTED ||
                memcmp(packet, expected, test->bytes)) {
                fprintf(stderr, "%s: answered without geometry\n", test->name);
                return 1;
            }
        }
    }

    /* The SM order reply carries the host's table, not a made-up one. */
    prepare(packet, &cases[0]);
    if (osvgpu_nvesc_reply(packet, cases[0].bytes, floor, limit, &geometry) !=
            OSVGPU_NVESC_REPLIED || packet[0x1844] != 128 || packet[0x1846] != 64 ||
        packet[0x44 + 127 * 12 + 6] != 63 || packet[0x44 + 128 * 12 + 6] != 0)
        return 1;

    prepare(packet, &cases[0]);
    osvgpu_nvesc_put32(packet, 0x3c, UINT32_MAX);
    prepare(expected, &cases[0]);
    osvgpu_nvesc_put32(expected, 0x3c, UINT32_MAX);
    if (osvgpu_nvesc_reply(packet, cases[0].bytes, floor, limit, &geometry) !=
            OSVGPU_NVESC_MALFORMED ||
        memcmp(packet, expected, cases[0].bytes))
        return 1;

    prepare(packet, &cases[2]);
    expected_reply(expected, &cases[2], 0, 0, &geometry);
    if (osvgpu_nvesc_reply(packet, cases[2].bytes, 0, 0, &geometry) !=
            OSVGPU_NVESC_REPLIED ||
        memcmp(packet, expected, cases[2].bytes))
        return 1;

    /* Card #605: the PROVISIONAL forms. Only a well-formed 0x38-byte packet
     * of either id is one; the reply path refuses them as unknown, so a
     * build without the miniport's acceptance (the default) refuses them,
     * and leaves the buffer as received. */
    static const uint32_t provisional[2] = {0x0200001e, 0x01000021};
    for (int i = 0; i < 2; ++i) {
        uint8_t form[0x3c];
        memset(form, 0, sizeof(form));
        osvgpu_nvesc_put32(form, 0, 0x4e564441);
        osvgpu_nvesc_put32(form, 4, 0x00010002);
        osvgpu_nvesc_put32(form, 8, 0x38);
        osvgpu_nvesc_put32(form, 0x0c, 0x4e562a2a);
        osvgpu_nvesc_put32(form, 0x10, provisional[i]);
        osvgpu_nvesc_put32(form, 0x1c, i ? 1u : 0xc8u);
        osvgpu_nvesc_put32(form, 0x30, i ? 0u : 0x32u);
        osvgpu_nvesc_put32(form, 0x34, i ? 0u : 5u);
        memcpy(expected, form, sizeof(form));
        if (osvgpu_nvesc_provisional(form, 0x38) != provisional[i] ||
            osvgpu_nvesc_provisional(NULL, 0x38) != 0 ||
            osvgpu_nvesc_reply(form, 0x38, floor, limit, &geometry) !=
                OSVGPU_NVESC_UNSUPPORTED ||
            memcmp(form, expected, sizeof(form)))
            return 1;
        /* Wrong size, in the header or the call. */
        osvgpu_nvesc_put32(form, 8, 0x3c);
        if (osvgpu_nvesc_provisional(form, 0x3c) != 0 ||
            osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
        osvgpu_nvesc_put32(form, 8, 0x38);
        if (osvgpu_nvesc_provisional(form, 0x3c) != 0 ||
            osvgpu_nvesc_provisional(form, 0x30) != 0)
            return 1;
        /* Bad header: version, magic, tag. Another id. */
        osvgpu_nvesc_put32(form, 4, 0x00010004);
        if (osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
        osvgpu_nvesc_put32(form, 4, 0x00010002);
        osvgpu_nvesc_put32(form, 0x0c, 0);
        if (osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
        osvgpu_nvesc_put32(form, 0x0c, 0x4e562a2a);
        osvgpu_nvesc_put32(form, 0, 0);
        if (osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
        osvgpu_nvesc_put32(form, 0, 0x4e564441);
        osvgpu_nvesc_put32(form, 0x10, provisional[i] + 1u);
        if (osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
    }
    {
        /* Card #610: cuCtxDestroy's 0x01000140, 0x36 bytes, +0x30 = 1 (c01
         * run 1 #749). Accepted at 0x36 only; 0x01000021 not at 0x36. */
        uint8_t form[0x38];
        memset(form, 0, sizeof(form));
        osvgpu_nvesc_put32(form, 0, 0x4e564441);
        osvgpu_nvesc_put32(form, 4, 0x00010002);
        osvgpu_nvesc_put32(form, 8, 0x36);
        osvgpu_nvesc_put32(form, 0x0c, 0x4e562a2a);
        osvgpu_nvesc_put32(form, 0x10, 0x01000140);
        form[0x30] = 1;
        if (osvgpu_nvesc_provisional(form, 0x36) != 0x01000140u ||
            osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
        osvgpu_nvesc_put32(form, 8, 0x38);
        if (osvgpu_nvesc_provisional(form, 0x38) != 0)
            return 1;
        osvgpu_nvesc_put32(form, 8, 0x36);
        osvgpu_nvesc_put32(form, 0x10, 0x01000021);
        if (osvgpu_nvesc_provisional(form, 0x36) != 0)
            return 1;
        /* Short packet: a valid 0x10-byte header, no id word. */
        osvgpu_nvesc_put32(form, 8, 0x10);
        if (osvgpu_nvesc_provisional(form, 0x10) != 0 ||
            osvgpu_nvesc_provisional(form, 0x13) != 0)
            return 1;
        printf("case nvumd provisional 0x01000140 PASS\n");
    }

    uint8_t debugger[0x54] = {0};
    osvgpu_nvesc_put32(debugger, 0, OSVGPU_NVESC_MAGIC);
    osvgpu_nvesc_put32(debugger, 4, OSVGPU_NVESC_VERSION);
    osvgpu_nvesc_put32(debugger, 8, sizeof(debugger));
    osvgpu_nvesc_put32(debugger, 0x0c, OSVGPU_NVESC_TAG);
    osvgpu_nvesc_put32(debugger, 0x10, 0x0500002a);
    osvgpu_nvesc_put32(debugger, 0x40, 12);
    if (osvgpu_nvesc_refuse_debugger(debugger, sizeof(debugger)))
        return 1;
    osvgpu_nvesc_put32(debugger, 0x3c, 0x83de);
    memcpy(expected, debugger, sizeof(debugger));
    osvgpu_nvesc_put32(expected, 0x44, 0x56);
    if (osvgpu_nvesc_refuse_debugger(debugger, sizeof(debugger) - 1) ||
        !osvgpu_nvesc_refuse_debugger(debugger, sizeof(debugger)) ||
        memcmp(expected, debugger, sizeof(debugger)))
        return 1;

    const uint32_t offsets[] = {8, 0x10, 0x40};
    const uint32_t invalid[] = {0x50, 0x0500002b, 16};
    for (size_t i = 0; i < sizeof(offsets) / sizeof(offsets[0]); ++i) {
        uint8_t malformed[sizeof(debugger)];
        memcpy(malformed, debugger, sizeof(debugger));
        osvgpu_nvesc_put32(malformed, offsets[i], invalid[i]);
        osvgpu_nvesc_put32(malformed, 0x44, 0);
        memcpy(expected, malformed, sizeof(malformed));
        if (osvgpu_nvesc_refuse_debugger(malformed, sizeof(malformed)) ||
            memcmp(expected, malformed, sizeof(malformed)))
            return 1;
    }

    /* Card #607: c02 escape #204, RM_CONTROL 0x00809909 with one parameter
     * byte. Exactly this form gets RM status 0 at +0x40 (over a poison
     * value) and nothing else; the generic reply path still refuses it. */
    uint8_t cuda[0x45] = {0}, cuda_expected[0x45];
    osvgpu_nvesc_put32(cuda, 0, OSVGPU_NVESC_MAGIC);
    osvgpu_nvesc_put32(cuda, 4, OSVGPU_NVESC_VERSION);
    osvgpu_nvesc_put32(cuda, 8, sizeof(cuda));
    osvgpu_nvesc_put32(cuda, 0x0c, OSVGPU_NVESC_TAG);
    osvgpu_nvesc_put32(cuda, 0x10, 0x0500002b);
    osvgpu_nvesc_put32(cuda, 0x20, 0x400);
    osvgpu_nvesc_put32(cuda, 0x30, 0xff028010);
    osvgpu_nvesc_put32(cuda, 0x34, 0xff020010);
    osvgpu_nvesc_put32(cuda, 0x38, 0x00809909);
    osvgpu_nvesc_put32(cuda, 0x3c, 1);
    cuda[0x44] = 1;
    memcpy(cuda_expected, cuda, sizeof(cuda));
    if (osvgpu_nvesc_reply(cuda, sizeof(cuda), 0, 0, NULL) != OSVGPU_NVESC_UNSUPPORTED ||
        memcmp(cuda_expected, cuda, sizeof(cuda)))
        return 1;
    osvgpu_nvesc_put32(cuda, 0x40, 0xdeadbeefu);
    memcpy(cuda_expected, cuda, sizeof(cuda));
    osvgpu_nvesc_put32(cuda_expected, 0x40, 0);
    if (osvgpu_nvesc_answer_cuda_limit(cuda, sizeof(cuda) - 1) ||
        !osvgpu_nvesc_answer_cuda_limit(cuda, sizeof(cuda)) ||
        memcmp(cuda_expected, cuda, sizeof(cuda)))
        return 1;
    {
        const uint32_t at[] = {0, 4, 8, 0x0c, 0x10, 0x38, 0x3c};
        const uint32_t bad[] = {0, 0x00010004, 0x44, 0, 0x0500002a, 0x00809908, 2};
        for (size_t i = 0; i < sizeof(at) / sizeof(at[0]); ++i) {
            uint8_t malformed[sizeof(cuda)];
            memcpy(malformed, cuda, sizeof(cuda));
            osvgpu_nvesc_put32(malformed, 0x40, 0xdeadbeefu);
            osvgpu_nvesc_put32(malformed, at[i], bad[i]);
            memcpy(cuda_expected, malformed, sizeof(malformed));
            if (osvgpu_nvesc_answer_cuda_limit(malformed, sizeof(malformed)) ||
                memcmp(cuda_expected, malformed, sizeof(malformed)))
                return 1;
        }
    }

    /* Card #607 discovery build: which RM controls it may answer, and its
     * two logs. */
    {
        uint8_t rm[0x44 + 0x41] = {0};
        osvgpu_nvesc_put32(rm, 0, OSVGPU_NVESC_MAGIC);
        osvgpu_nvesc_put32(rm, 4, OSVGPU_NVESC_VERSION);
        osvgpu_nvesc_put32(rm, 0x0c, OSVGPU_NVESC_TAG);
        osvgpu_nvesc_put32(rm, 0x10, 0x0500002b);
        osvgpu_nvesc_put32(rm, 0x34, 0xff020010);
        osvgpu_nvesc_put32(rm, 0x38, 0x20800101);
        /* Size consistent and up to 0x40 parameter bytes: discoverable. */
        for (uint32_t size = 0; size <= 0x40; ++size) {
            osvgpu_nvesc_put32(rm, 8, 0x44 + size);
            osvgpu_nvesc_put32(rm, 0x3c, size);
            if (!osvgpu_nvesc_discoverable(rm, 0x44 + size))
                return 1;
        }
        /* Oversized: 0x41 parameter bytes. */
        osvgpu_nvesc_put32(rm, 8, 0x44 + 0x41);
        osvgpu_nvesc_put32(rm, 0x3c, 0x41);
        if (osvgpu_nvesc_discoverable(rm, 0x44 + 0x41))
            return 1;
        /* Inconsistent: the size field does not account for the packet. */
        osvgpu_nvesc_put32(rm, 8, 0x48);
        osvgpu_nvesc_put32(rm, 0x3c, 8);
        if (osvgpu_nvesc_discoverable(rm, 0x48) || osvgpu_nvesc_discoverable(rm, 0x43))
            return 1;
        osvgpu_nvesc_put32(rm, 0x3c, 4);
        if (!osvgpu_nvesc_discoverable(rm, 0x48))
            return 1;
        /* Known commands, another id, a bad header or version: not discoverable. */
        const uint32_t known[] = {0x20808159, 0x2080121b, 0x20800137, 0x20800138, 0x00809909};
        for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i) {
            osvgpu_nvesc_put32(rm, 0x38, known[i]);
            if (osvgpu_nvesc_discoverable(rm, 0x48))
                return 1;
        }
        osvgpu_nvesc_put32(rm, 0x38, 0x20800101);
        osvgpu_nvesc_put32(rm, 0x10, 0x0500002a);
        if (osvgpu_nvesc_discoverable(rm, 0x48))
            return 1;
        osvgpu_nvesc_put32(rm, 0x10, 0x0500002b);
        osvgpu_nvesc_put32(rm, 4, 0x00010004);
        if (osvgpu_nvesc_discoverable(rm, 0x48))
            return 1;
        osvgpu_nvesc_put32(rm, 4, OSVGPU_NVESC_VERSION);
        osvgpu_nvesc_put32(rm, 8, 0x4c);
        if (osvgpu_nvesc_discoverable(rm, 0x48))
            return 1;
        osvgpu_nvesc_put32(rm, 8, 0x48);

        /* The discovered log: distinct (command, object, size) in first-seen
         * order, a count each, the first 32 parameter bytes of the first
         * call, a total over every call, and no more than 32 records. */
        static osvgpu_nvesc_discovered_log found;
        for (uint32_t i = 0; i < 8; ++i)
            rm[0x44 + i] = (uint8_t)(0xa0 + i);
        osvgpu_nvesc_log_discovered(&found, rm, 0x48);
        rm[0x44] = 0xff;
        osvgpu_nvesc_log_discovered(&found, rm, 0x48);
        if (found.version != 3 || found.record_bytes != 48 || found.total != 2 ||
            found.used != 1 || found.records[0].command != 0x20800101 ||
            found.records[0].object != 0xff020010 || found.records[0].params_bytes != 4 ||
            found.records[0].count != 2 || found.records[0].first[0] != 0xa0 ||
            found.records[0].first[3] != 0xa3 || found.records[0].first[4] != 0)
            return 1;
        osvgpu_nvesc_put32(rm, 8, 0x4c);
        osvgpu_nvesc_put32(rm, 0x3c, 8);
        osvgpu_nvesc_log_discovered(&found, rm, 0x4c);
        if (found.used != 2 || found.records[1].params_bytes != 8 ||
            found.records[1].first[0] != 0xff || found.records[1].first[7] != 0xa7 ||
            found.records[1].first[8] != 0)
            return 1;
        /* Card #609 609/2: 16 parameter bytes are kept (0x00809908 sends
         * 0x10); a larger control keeps its first 32. */
        for (uint32_t i = 0; i < 0x24; ++i)
            rm[0x44 + i] = (uint8_t)(0xb0 + i);
        osvgpu_nvesc_put32(rm, 8, 0x54);
        osvgpu_nvesc_put32(rm, 0x3c, 0x10);
        osvgpu_nvesc_log_discovered(&found, rm, 0x54);
        osvgpu_nvesc_put32(rm, 8, 0x68);
        osvgpu_nvesc_put32(rm, 0x3c, 0x24);
        osvgpu_nvesc_log_discovered(&found, rm, 0x68);
        if (found.used != 4 || found.records[2].params_bytes != 0x10 ||
            found.records[2].first[0] != 0xb0 || found.records[2].first[15] != 0xbf ||
            found.records[3].params_bytes != 0x24 || found.records[3].first[31] != 0xcf)
            return 1;
        osvgpu_nvesc_put32(rm, 8, 0x4c);
        osvgpu_nvesc_put32(rm, 0x3c, 8);
        for (uint32_t i = 0; i < 40; ++i) {
            osvgpu_nvesc_put32(rm, 0x38, 0x20810000 + i);
            osvgpu_nvesc_log_discovered(&found, rm, 0x4c);
        }
        if (found.used != 32 || found.total != 45 ||
            found.records[31].command != 0x20810000 + 27 || found.records[31].count != 1)
            return 1;

        static osvgpu_nvesc_refused_log refused;
        osvgpu_nvesc_log_refused(&refused, 0x01000140, 0x40, 0xc000000du, 0);
        osvgpu_nvesc_log_refused(&refused, 0x01000140, 0x40, 0xc000000du, 0);
        osvgpu_nvesc_log_refused(&refused, 0x01000140, 0x44, 0xc000000du, 0);
        /* Card #609: status and the blind flag are part of the key. */
        osvgpu_nvesc_log_refused(&refused, 0x01000140, 0x40, 0xc0000206u, 0);
        osvgpu_nvesc_log_refused(&refused, 0x0100000f, 0x31c, 0, OSVGPU_NVESC_ANSWERED_BLIND);
        if (refused.version != 2 || refused.record_bytes != 20 || refused.total != 5 ||
            refused.used != 4 || refused.records[0].id != 0x01000140 ||
            refused.records[0].bytes != 0x40 || refused.records[0].count != 2 ||
            refused.records[0].status != 0xc000000du || refused.records[0].flags != 0 ||
            refused.records[1].bytes != 0x44 || refused.records[1].count != 1 ||
            refused.records[2].status != 0xc0000206u || refused.records[2].count != 1 ||
            refused.records[3].id != 0x0100000f || refused.records[3].status != 0 ||
            refused.records[3].flags != OSVGPU_NVESC_ANSWERED_BLIND)
            return 1;
        for (uint32_t i = 0; i < 40; ++i)
            osvgpu_nvesc_log_refused(&refused, 0x02000000 + i, 0x38, 0xc000000du, 0);
        if (refused.used != 32 || refused.total != 45 ||
            refused.records[31].id != 0x02000000 + 27)
            return 1;
        puts("case nvumd discovery bounds and logs PASS");
    }

    {
        /* Card #609: the NVOS54 pointer form (0x05000024) as escape #214 of
         * c02 run 8 sent it, and every bound of the decoder. */
        static const uint8_t esc214[0x50] = {
            0x41, 0x44, 0x56, 0x4e, 0x02, 0x00, 0x01, 0x00, 0x50, 0x00, 0x00, 0x00,
            0x2a, 0x2a, 0x56, 0x4e, 0x24, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            0x00, 0x90, 0x02, 0xff, 0x00, 0x00, 0x02, 0xff, 0x08, 0x99, 0x80, 0x00,
            0x00, 0x00, 0x00, 0x00, 0xb0, 0xdb, 0x3f, 0x90, 0x0b, 0x00, 0x00, 0x00,
            0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
        const uint64_t top = 0x7ffffffeffffull;
        uint8_t p[0x50], in[0x44 + 0x10];
        osvgpu_nvesc_rm_ptr rm;
        uint64_t ptr;

        memcpy(p, esc214, sizeof(p));
        if (!osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm) || rm.client != 0xff029000u ||
            rm.object != 0xff020000u || rm.command != 0x00809908u || rm.params_bytes != 0x10 ||
            rm.params != 0x0b903fdbb0ull)
            return 1;
        osvgpu_nvesc_rm_ptr_inline(p, &rm, in);
        if (osvgpu_nvesc_get32(in, 8) != 0x54 || osvgpu_nvesc_get32(in, 0x10) != 0x0500002bu ||
            osvgpu_nvesc_get32(in, 0x30) != 0xff029000u || osvgpu_nvesc_get32(in, 0x34) != 0xff020000u ||
            osvgpu_nvesc_get32(in, 0x38) != 0x00809908u || osvgpu_nvesc_get32(in, 0x3c) != 0x10 ||
            osvgpu_nvesc_get32(in, 0x40) != 0xffffffffu || memcmp(in, p, 8) ||
            !osvgpu_nvesc_discoverable(in, 0x54))
            return 1;
        /* Refused: another packet size, a bad header, flags, size over 0x200,
         * size 0 with a pointer, a pointer of 0 with a size, a kernel
         * address, a range past the top; accepted: size 0 with NULL, the
         * last user byte, exactly 0x200 bytes. */
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x4c, top, &rm))
            return 1;
        p[0] ^= 1;
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        p[0] ^= 1;
        osvgpu_nvesc_put32(p, 0x3c, 2);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        osvgpu_nvesc_put32(p, 0x3c, 0);
        osvgpu_nvesc_put32(p, 0x48, 0x201);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        osvgpu_nvesc_put32(p, 0x48, 0x200);
        if (!osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm) || rm.params_bytes != 0x200)
            return 1;
        osvgpu_nvesc_put32(p, 0x48, 0);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        ptr = 0;
        memcpy(p + 0x40, &ptr, 8);
        if (!osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm) || rm.params_bytes != 0)
            return 1;
        osvgpu_nvesc_put32(p, 0x48, 0x10);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        ptr = 0xffff800000001000ull;
        memcpy(p + 0x40, &ptr, 8);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        ptr = top - 0xe;
        memcpy(p + 0x40, &ptr, 8);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        ptr = top - 0xf;
        memcpy(p + 0x40, &ptr, 8);
        if (!osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        ptr = ~0ull - 7;
        memcpy(p + 0x40, &ptr, 8);
        if (osvgpu_nvesc_rm_ptr_decode(p, 0x50, top, &rm))
            return 1;
        puts("case nvumd pointer-form decode PASS");

        /* 0x0100000F answered blind: exactly #213's form, payload zeroed. */
        static uint8_t blind[0x31c];
        memset(blind, 0xa5, sizeof(blind));
        osvgpu_nvesc_put32(blind, 0, OSVGPU_NVESC_MAGIC);
        osvgpu_nvesc_put32(blind, 4, OSVGPU_NVESC_VERSION);
        osvgpu_nvesc_put32(blind, 8, 0x31c);
        osvgpu_nvesc_put32(blind, 0x0c, OSVGPU_NVESC_TAG);
        osvgpu_nvesc_put32(blind, 0x10, 0x0100000f);
        if (osvgpu_nvesc_answer_blind(blind, 0x318) || blind[0x30] != 0xa5)
            return 1;
        osvgpu_nvesc_put32(blind, 0x10, 0x01000010);
        if (osvgpu_nvesc_answer_blind(blind, 0x31c) || blind[0x30] != 0xa5)
            return 1;
        osvgpu_nvesc_put32(blind, 0x10, 0x0100000f);
        if (!osvgpu_nvesc_answer_blind(blind, 0x31c) || blind[0x14] != 0xa5 ||
            blind[0x30] != 0 || blind[0x31b] != 0)
            return 1;
        puts("case nvumd blind 0x0100000f PASS");
    }

    {
        /* Card #609 609/2: c02 run 9 call #216, the kind-0x80 descriptor.
         * The trace holds its first 0x200 bytes; these are their nonzero
         * bytes after the header, the rest up to 0x24E is 0 here. */
        static const struct { uint16_t at; uint8_t value; } call216[] = {
            {0x010, 0x80}, {0x014, 0x04}, {0x028, 0x72}, {0x031, 0x10}, {0x034, 0x10},
            {0x06a, 0x10}, {0x06e, 0x01}, {0x072, 0x02}, {0x076, 0x02}, {0x07a, 0x02},
            {0x08e, 0x01}, {0x09a, 0x01}, {0x0a0, 0xf0}, {0x0a1, 0x7f}, {0x0a2, 0xff},
            {0x0b2, 0x03}, {0x0bb, 0x10}, {0x0be, 0x10}, {0x0c3, 0x10}, {0x0e6, 0x01},
            {0x102, 0x09}, {0x107, 0x10}, {0x10c, 0x01}, {0x11a, 0x09}};
        static uint8_t d[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
        unsigned int kind = 0;
        unsigned long long size = 0;

        memset(d, 0, sizeof(d));
        osvgpu_nvesc_put32(d, 0, OSVGPU_NVUMD_SIGNATURE);
        osvgpu_nvesc_put32(d, 4, OSVGPU_NVUMD_ALLOC_VERSION);
        osvgpu_nvesc_put32(d, 8, OSVGPU_NVUMD_ALLOC_DESC_BYTES);
        osvgpu_nvesc_put32(d, 0x0c, OSVGPU_NVUMD_REQUEST_TAG);
        for (uint32_t i = 0; i < sizeof(call216) / sizeof(call216[0]); ++i)
            d[call216[i].at] = call216[i].value;
        /* The measured kinds' parser refuses it, having read the kind; the
         * kind-0x80 parser reads 0x1000 from the u32 at 0x30. */
        if (osvgpu_nvumd_alloc_parse(d, sizeof(d), &kind, &size) == 0 || kind != 0x80 ||
            osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size) || size != 0x1000)
            return 1;
        /* Refused: a bad header, another size, another kind, a size field
         * of the measured kinds set (0xC6 or 0x10E), 0 or more than 64 KiB
         * at 0x30. Accepted: exactly 64 KiB. */
        d[0x0c] ^= 1;
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size))
            return 1;
        d[0x0c] ^= 1;
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d) - 1, &size) ||
            !osvgpu_nvumd_alloc_parse_kind80(NULL, sizeof(d), &size))
            return 1;
        d[0x10] = 0x81;
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size))
            return 1;
        d[0x10] = 0x80;
        d[0xc8] = 0x20;
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size))
            return 1;
        d[0xc8] = 0;
        d[0x115] = 1;
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size))
            return 1;
        d[0x115] = 0;
        osvgpu_nvesc_put32(d, 0x30, 0);
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size))
            return 1;
        osvgpu_nvesc_put32(d, 0x30, 0x10001);
        if (!osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size))
            return 1;
        osvgpu_nvesc_put32(d, 0x30, 0x10000);
        if (osvgpu_nvumd_alloc_parse_kind80(d, sizeof(d), &size) || size != 0x10000)
            return 1;
        puts("case nvumd kind 0x80 descriptor PASS");
    }

    {
        /* 609/4: fixed per-process alias slots, top 2 GiB below 1 TiB, clear
         * of the library's range (max 0xFF_7FF0_0000) and of 2^40. */
        if (osvgpu_nvumd_fixed_alias_va(0) != 0xFF80000000ull ||
            osvgpu_nvumd_fixed_alias_va(0x1fff) != 0xFFFFFC0000ull ||
            osvgpu_nvumd_fixed_alias_va(0x2001) != 0xFF80040000ull ||
            osvgpu_nvumd_fixed_alias_va(0x1fff) + 0x40000ull > (1ull << 40) ||
            osvgpu_nvumd_fixed_alias_va(0) <= 0xFF7FF00000ull)
            return 1;
        puts("case nvumd fixed alias slots PASS");
    }

    puts("RESULT nvumd-escape builders PASS");
    return 0;
}
#endif
