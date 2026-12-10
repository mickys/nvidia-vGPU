#include "osvgpu/escape.h"
#include "osvgpu/wire.h"

#include <stdio.h>
#include <string.h>

static int g_failed;

static void expect_int(const char *name, int got, int want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s got %d want %d\n", name, got, want);
    g_failed++;
}

static void expect_u32(const char *name, uint32_t got, uint32_t want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s got 0x%x want 0x%x\n", name, got, want);
    g_failed++;
}

static void expect_u64(const char *name, uint64_t got, uint64_t want)
{
    if (got == want)
        return;
    fprintf(stderr, "FAIL %s got 0x%llx want 0x%llx\n", name,
            (unsigned long long)got, (unsigned long long)want);
    g_failed++;
}

static void test_admit(void)
{
    expect_int("admit w11-04", osvgpu_admit_pci(0x10de, 0x26b1, 0x1000000), OSVGPU_OK);
    expect_int("admit vendor", osvgpu_admit_pci(0x1234, 0x26b1, 0x1000000), OSVGPU_ERR_FORMAT);
    expect_int("admit device", osvgpu_admit_pci(0x10de, 0x1111, 0x1000000), OSVGPU_ERR_FORMAT);
    expect_int("admit bar", osvgpu_admit_pci(0x10de, 0x26b1, 0x1000), OSVGPU_ERR_RANGE);
}

static void test_ring_vector(void)
{
    uint32_t hi = 0;
    uint32_t lo = 0;
    uint64_t pfn = 0;
    int in_page = 1;

    /* Host note: message PFN 0x7801c2 decoded as 0x00000007:0x801c200b. */
    expect_int("encode", osvgpu_ring_desc_encode(0x7801c2ull, 0, &hi, &lo), OSVGPU_OK);
    expect_u32("hi", hi, 0x7);
    expect_u32("lo", lo, 0x801c200b);
    expect_int("decode", osvgpu_ring_desc_decode(hi, lo, &pfn, &in_page), OSVGPU_OK);
    expect_u64("pfn", pfn, 0x7801c2ull);
    expect_int("in page", in_page, 0);

    expect_int("encode in page", osvgpu_ring_desc_encode(0x77dfe8ull, 1, &hi, &lo), OSVGPU_OK);
    expect_int("decode in page", osvgpu_ring_desc_decode(hi, lo, &pfn, &in_page), OSVGPU_OK);
    expect_u64("pfn in page", pfn, 0x77dfe8ull);
    expect_int("flag", in_page, 1);

    /* Live w11-04 rings. Bit 0x800 stays set so the consumer enters. */
    expect_int("encode live send", osvgpu_ring_desc_encode(0x27fc4bull, 1, &hi, &lo), OSVGPU_OK);
    expect_u32("live send hi", hi, 2u);
    expect_u32("live send lo", lo, 0x7fc4b80bu);
    expect_int("decode live send", osvgpu_ring_desc_decode(hi, lo, &pfn, &in_page), OSVGPU_OK);
    expect_u64("live send pfn", pfn, 0x27fc4bull);
    expect_int("live send in page", in_page, 1);
    expect_int("encode live recv", osvgpu_ring_desc_encode(0x27fc4aull, 1, &hi, &lo), OSVGPU_OK);
    expect_u32("live recv hi", hi, 2u);
    expect_u32("live recv lo", lo, 0x7fc4a80bu);
    expect_int("decode live recv", osvgpu_ring_desc_decode(hi, lo, &pfn, &in_page), OSVGPU_OK);
    expect_u64("live recv pfn", pfn, 0x27fc4aull);
    expect_int("live recv in page", in_page, 1);
    expect_int("reject size bits", osvgpu_ring_desc_decode(hi, lo | 0x30u, &pfn, &in_page),
               OSVGPU_ERR_FORMAT);
    expect_int("reject invalid", osvgpu_ring_desc_decode(hi, lo & ~0x8u, &pfn, &in_page),
               OSVGPU_ERR_FORMAT);
    expect_u32("advance", osvgpu_ring_advance_put(4088), 0);
    expect_u32("advance 0", osvgpu_ring_advance_put(0), 8);
}

static void test_guest_info(void)
{
    uint8_t msg[OSVGPU_GUEST_INFO_MESSAGE];
    osvgpu_header header;
    osvgpu_guest_info info = {
        .vgx_major = OSVGPU_VGX_MAJOR_535,
        .vgx_minor = OSVGPU_VGX_MINOR_535,
        .changelist = 0,
        .driver_version = "osvgpu 0.1.0",
        .guest_version = "windrivers2",
        .guest_title = "osvgpu",
    };

    expect_int("encode info", osvgpu_encode_guest_info(msg, sizeof msg, &info, 1), OSVGPU_OK);
    expect_int("read", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("version", header.version, 0x03000000u);
    expect_u32("sig", header.signature, 0x43505256u);
    expect_u32("length", header.length, OSVGPU_GUEST_INFO_MESSAGE);
    expect_u32("fn", header.function, OSVGPU_FN_SET_GUEST_SYSTEM_INFO);
    expect_u32("pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("seq", header.sequence, 1);
    expect_u32("major", *(uint32_t *)(msg + 32), 0x23);
    expect_u32("minor", *(uint32_t *)(msg + 36), 0x05);
    expect_u32("blen", *(uint32_t *)(msg + 40), 256);
    expect_int("title", strcmp((char *)msg + 32 + 24 + 512, "osvgpu"), 0);

    info.driver_version = NULL;
    expect_int("null string", osvgpu_encode_guest_info(msg, sizeof msg, &info, 1),
               OSVGPU_ERR_ARGUMENT);
    msg[4] ^= 0xff;
    expect_int("bad sig", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_ERR_FORMAT);
}

static void test_alloc_root(void)
{
    uint8_t msg[OSVGPU_ALLOC_ROOT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_root root = {
        .h_client = 0xc1d00001u,
        .process_id = 4,
        .process_name = "osvgpu",
    };

    expect_int("encode root", osvgpu_encode_alloc_root(msg, sizeof msg, &root, 2), OSVGPU_OK);
    expect_int("read root", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("root length", header.length, 0x8cu);
    expect_u32("root fn", header.function, OSVGPU_FN_ALLOC_ROOT);
    expect_u32("root pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("root seq", header.sequence, 2);
    expect_u32("hClient", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("pid", *(uint32_t *)(msg + 36), 4);
    expect_int("name", strcmp((char *)msg + 40, "osvgpu"), 0);
    expect_u32("name tail", msg[40 + 6], 0);
    expect_u32("payload end", msg[OSVGPU_ALLOC_ROOT_MESSAGE - 1], 0);

    root.process_name = NULL;
    expect_int("null name", osvgpu_encode_alloc_root(msg, sizeof msg, &root, 2),
               OSVGPU_ERR_ARGUMENT);
    root.process_name = "osvgpu";
    expect_int("short buf", osvgpu_encode_alloc_root(msg, OSVGPU_ALLOC_ROOT_MESSAGE - 1, &root, 2),
               OSVGPU_ERR_RANGE);
}

static void test_unloading_guest_driver(void)
{
    uint8_t msg[OSVGPU_UNLOADING_MESSAGE + 8];
    osvgpu_header header;
    size_t i;

    expect_u32("unloading length", OSVGPU_UNLOADING_MESSAGE, 40);
    memset(msg, 0xa5, sizeof msg);
    expect_int("encode unloading",
               osvgpu_encode_unloading_guest_driver(msg, OSVGPU_UNLOADING_MESSAGE, 0x1234),
               OSVGPU_OK);
    expect_int("read unloading", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("unloading version", header.version, OSVGPU_RPC_VERSION_V03_00);
    expect_u32("unloading signature", header.signature, OSVGPU_RPC_SIGNATURE);
    expect_u32("unloading header length", header.length, 40);
    expect_u32("unloading fn", header.function, 47);
    expect_u32("unloading pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("unloading seq", header.sequence, 0x1234);
    /* bInPMTransition, bGc6Entering, padding and newLevel: all zero. */
    for (i = OSVGPU_RPC_HEADER_BYTES; i < OSVGPU_UNLOADING_MESSAGE; ++i)
        expect_u32("unloading payload", msg[i], 0);
    for (i = OSVGPU_UNLOADING_MESSAGE; i < sizeof msg; ++i)
        expect_u32("unloading tail untouched", msg[i], 0xa5);

    memset(msg, 0xa5, sizeof msg);
    expect_int("unloading null", osvgpu_encode_unloading_guest_driver(NULL, sizeof msg, 1),
               OSVGPU_ERR_ARGUMENT);
    expect_int("unloading short",
               osvgpu_encode_unloading_guest_driver(msg, OSVGPU_UNLOADING_MESSAGE - 1, 1),
               OSVGPU_ERR_RANGE);
    expect_u32("unloading short untouched", msg[0], 0xa5);
}

static void test_free_client(void)
{
    uint8_t msg[OSVGPU_FREE_MESSAGE + 8];
    osvgpu_header header;
    static const uint32_t parents[2] = {0, 0xc1d00001u};
    size_t i, form;

    /* Card #393: a root client is freed as itself, with parent 0 or itself. */
    for (form = 0; form < 2; ++form) {
        memset(msg, 0xa5, sizeof msg);
        expect_int("encode free client",
                   osvgpu_encode_free_client(msg, OSVGPU_FREE_MESSAGE, 0xc1d00001u,
                                             parents[form], 0x1007), OSVGPU_OK);
        expect_int("read free client", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
        expect_u32("free client length", header.length, OSVGPU_RPC_HEADER_BYTES + 0x10u);
        expect_u32("free client fn", header.function, OSVGPU_FN_FREE);
        expect_u32("free client pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
        expect_u32("free client seq", header.sequence, 0x1007);
        expect_u32("free hRoot", *(uint32_t *)(msg + 32), 0xc1d00001u);
        expect_u32("free hObjectParent", *(uint32_t *)(msg + 36), parents[form]);
        expect_u32("free hObjectOld", *(uint32_t *)(msg + 40), 0xc1d00001u);
        expect_u32("free status", *(uint32_t *)(msg + 44), 0);
        for (i = OSVGPU_FREE_MESSAGE; i < sizeof msg; ++i)
            expect_u32("free client tail untouched", msg[i], 0xa5);
    }
    memset(msg, 0xa5, sizeof msg);
    expect_int("free client null", osvgpu_encode_free_client(NULL, sizeof msg, 1, 0, 1),
               OSVGPU_ERR_ARGUMENT);
    expect_int("free client zero", osvgpu_encode_free_client(msg, sizeof msg, 0, 0, 1),
               OSVGPU_ERR_ARGUMENT);
    expect_int("free client other parent",
               osvgpu_encode_free_client(msg, sizeof msg, 0xc1d00001u, 0xc1d10001u, 1),
               OSVGPU_ERR_ARGUMENT);
    expect_int("free client short",
               osvgpu_encode_free_client(msg, OSVGPU_FREE_MESSAGE - 1, 0xc1d00001u, 0, 1),
               OSVGPU_ERR_RANGE);
    expect_u32("free client rejected untouched", msg[0], 0xa5);
}

static void test_share_device(void)
{
    uint8_t msg[OSVGPU_SHARE_DEVICE_MESSAGE];
    osvgpu_header header;
    osvgpu_share_device dev = {
        .h_client = 0xc1d00001u,
        .h_device = 0xc1d10001u,
        .h_class = OSVGPU_NV01_DEVICE_0,
        .share_client = 0,
        .h_target_client = 0,
        .h_target_device = 0,
        .flags = 0,
        .va_space_size = 0,
        .va_mode = 0,
    };
    size_t i;

    expect_int("encode share", osvgpu_encode_share_device(msg, sizeof msg, &dev, 4), OSVGPU_OK);
    expect_int("read share", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("share length", header.length, 0x60u);
    expect_u32("share fn", header.function, OSVGPU_FN_ALLOC_SHARE_DEVICE);
    expect_u32("share pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("share private", header.rpc_result_private, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("share seq", header.sequence, 4);
    expect_u32("share client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("share device", *(uint32_t *)(msg + 36), 0xc1d10001u);
    expect_u32("share class", *(uint32_t *)(msg + 40), 0x80u);
    expect_u32("unread 0c", *(uint32_t *)(msg + 32 + 0x0c), 0);
    expect_u32("unread 10", *(uint32_t *)(msg + 32 + 0x10), 0);
    expect_u32("unread 14", *(uint32_t *)(msg + 32 + 0x14), 0);
    expect_u32("share slot", *(uint32_t *)(msg + 32 + 0x18), 0);
    expect_u32("target client", *(uint32_t *)(msg + 32 + 0x1c), 0);
    expect_u32("target device", *(uint32_t *)(msg + 32 + 0x20), 0);
    expect_u32("flags", *(uint32_t *)(msg + 32 + 0x24), 0);
    expect_u32("va lo", *(uint32_t *)(msg + 32 + 0x28), 0);
    expect_u32("va hi", *(uint32_t *)(msg + 32 + 0x2c), 0);
    expect_u32("va mode", *(uint32_t *)(msg + 32 + 0x30), 0);
    for (i = 0x34; i < OSVGPU_SHARE_DEVICE_PAYLOAD; i++)
        expect_u32("tail", msg[32 + i], 0);

    dev.va_space_size = 0x100000000ull;
    dev.flags = 8;
    dev.va_mode = 2;
    dev.share_client = 0x11u;
    dev.h_target_client = 0x22u;
    dev.h_target_device = 0x33u;
    expect_int("encode fields", osvgpu_encode_share_device(msg, sizeof msg, &dev, 4), OSVGPU_OK);
    expect_u32("share set", *(uint32_t *)(msg + 32 + 0x18), 0x11u);
    expect_u32("target c set", *(uint32_t *)(msg + 32 + 0x1c), 0x22u);
    expect_u32("target d set", *(uint32_t *)(msg + 32 + 0x20), 0x33u);
    expect_u32("flags set", *(uint32_t *)(msg + 32 + 0x24), 8);
    expect_u32("va lo set", *(uint32_t *)(msg + 32 + 0x28), 0);
    expect_u32("va hi set", *(uint32_t *)(msg + 32 + 0x2c), 1);
    expect_u32("mode set", *(uint32_t *)(msg + 32 + 0x30), 2);

    dev.h_device = dev.h_client;
    expect_int("same handle", osvgpu_encode_share_device(msg, sizeof msg, &dev, 4),
               OSVGPU_ERR_ARGUMENT);
    dev.h_device = 0xc1d10001u;
    dev.h_class = 0;
    expect_int("bad class", osvgpu_encode_share_device(msg, sizeof msg, &dev, 4),
               OSVGPU_ERR_FORMAT);
    dev.h_class = OSVGPU_NV01_DEVICE_0;
    expect_int("short share",
               osvgpu_encode_share_device(msg, OSVGPU_SHARE_DEVICE_MESSAGE - 1, &dev, 4),
               OSVGPU_ERR_RANGE);
    expect_int("null share", osvgpu_encode_share_device(msg, sizeof msg, NULL, 4),
               OSVGPU_ERR_ARGUMENT);
}

static void test_subdevice(void)
{
    uint8_t msg[OSVGPU_SUBDEVICE_MESSAGE];
    osvgpu_header header;
    osvgpu_subdevice sub = {
        .subdevice_id = 0,
        .h_client = 0xc1d00001u,
        .h_device = 0xc1d10001u,
        .h_subdevice = 0xc1d20001u,
        .h_class = OSVGPU_NV20_SUBDEVICE_0,
    };
    size_t i;

    expect_int("encode sub", osvgpu_encode_subdevice(msg, sizeof msg, &sub, 5), OSVGPU_OK);
    expect_int("read sub", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("sub length", header.length, 0x48u);
    expect_u32("sub fn", header.function, OSVGPU_FN_ALLOC_SUBDEVICE);
    expect_u32("sub pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("sub seq", header.sequence, 5);
    expect_u32("sub id", *(uint32_t *)(msg + 32), 0);
    expect_u32("unread 4", *(uint32_t *)(msg + 36), 0);
    expect_u32("sub client", *(uint32_t *)(msg + 32 + 0x08), 0xc1d00001u);
    expect_u32("sub device", *(uint32_t *)(msg + 32 + 0x0c), 0xc1d10001u);
    expect_u32("sub handle", *(uint32_t *)(msg + 32 + 0x10), 0xc1d20001u);
    expect_u32("sub class", *(uint32_t *)(msg + 32 + 0x14), 0x2080u);
    for (i = 0x18; i < OSVGPU_SUBDEVICE_PAYLOAD; i++)
        expect_u32("sub tail", msg[32 + i], 0);

    sub.subdevice_id = 8;
    expect_int("id range", osvgpu_encode_subdevice(msg, sizeof msg, &sub, 5),
               OSVGPU_ERR_RANGE);
    sub.subdevice_id = 0;
    sub.h_class = 0x80;
    expect_int("sub class", osvgpu_encode_subdevice(msg, sizeof msg, &sub, 5),
               OSVGPU_ERR_FORMAT);
    sub.h_class = OSVGPU_NV20_SUBDEVICE_0;
    sub.h_subdevice = sub.h_device;
    expect_int("sub collide", osvgpu_encode_subdevice(msg, sizeof msg, &sub, 5),
               OSVGPU_ERR_ARGUMENT);
    sub.h_subdevice = 0xc1d20001u;
    expect_int("short sub",
               osvgpu_encode_subdevice(msg, OSVGPU_SUBDEVICE_MESSAGE - 1, &sub, 5),
               OSVGPU_ERR_RANGE);
}

static void test_static_info(void)
{
    uint8_t msg[OSVGPU_STATIC_INFO_MESSAGE];
    osvgpu_header header;
    size_t i;

    expect_int("encode static", osvgpu_encode_static_info(msg, sizeof msg, 6), OSVGPU_OK);
    expect_int("read static", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("static length", header.length, 0xf80u);
    expect_u32("static fn", header.function, OSVGPU_FN_GET_STATIC_INFO);
    expect_u32("static pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("static private", header.rpc_result_private, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("static seq", header.sequence, 6);
    for (i = 0; i < OSVGPU_STATIC_INFO_PAYLOAD; i++)
        expect_u32("static payload", msg[32 + i], 0);
    expect_int("short static",
               osvgpu_encode_static_info(msg, OSVGPU_STATIC_INFO_MESSAGE - 1, 6),
               OSVGPU_ERR_RANGE);
    expect_int("null static", osvgpu_encode_static_info(NULL, sizeof msg, 6),
               OSVGPU_ERR_ARGUMENT);
}

static void test_fb_profile_query(void)
{
    static const uint8_t expected[0x38] = {
        0x00, 0x00, 0x00, 0x03, 0x56, 0x52, 0x50, 0x43,
        0x38, 0x00, 0x00, 0x00, 0x50, 0x00, 0x00, 0x00,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0x78, 0x56, 0x34, 0x12, 0x00, 0x00, 0x00, 0x00,
        0x58, 0x14, 0x00, 0x00, 0x10, 0x00, 0x00, 0x00,
    };
    uint8_t msg[sizeof expected + 1];
    size_t i;

    memset(msg, 0xa5, sizeof msg);
    expect_int("short fb profile", osvgpu_encode_fb_profile_query(
                   msg, sizeof expected - 1, 0x12345678u), OSVGPU_ERR_RANGE);
    for (i = 0; i < sizeof msg; i++)
        expect_u32("short fb profile unchanged", msg[i], 0xa5u);
    expect_int("null fb profile", osvgpu_encode_fb_profile_query(
                   NULL, sizeof msg, 0x12345678u), OSVGPU_ERR_ARGUMENT);
    expect_int("encode fb profile", osvgpu_encode_fb_profile_query(
                   msg, sizeof msg, 0x12345678u), OSVGPU_OK);
    expect_int("fb profile message bytes", memcmp(msg, expected, sizeof expected), 0);
    expect_u32("fb profile tail unchanged", msg[sizeof expected], 0xa5u);
}

static uint32_t static_window_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static void test_static_window(void)
{
    uint8_t msg[OSVGPU_STATIC_WINDOW_MESSAGE(OSVGPU_STATIC_WINDOW_MAX_BYTES) + 1];
    uint8_t profile[OSVGPU_FB_PROFILE_MESSAGE];
    osvgpu_header header;
    size_t i;

    /* The profile query is the window at 0x1458, 0x10 bytes. */
    expect_int("profile query", osvgpu_encode_fb_profile_query(
                   profile, sizeof profile, 7), OSVGPU_OK);
    memset(msg, 0xa5, sizeof msg);
    expect_int("profile window", osvgpu_encode_static_window(
                   msg, sizeof msg, OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO, OSVGPU_FB_PROFILE_OFFSET,
                   OSVGPU_FB_PROFILE_BYTES, 7), OSVGPU_OK);
    expect_int("profile window bytes", memcmp(msg, profile, sizeof profile), 0);
    expect_u32("profile window tail", msg[sizeof profile], 0xa5u);

    memset(msg, 0xa5, sizeof msg);
    expect_int("max window", osvgpu_encode_static_window(
                   msg, sizeof msg - 1, OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO, 0x3c00u, OSVGPU_STATIC_WINDOW_MAX_BYTES,
                   0x80601004u), OSVGPU_OK);
    expect_int("max window header", osvgpu_header_read(msg, sizeof msg, &header),
               OSVGPU_OK);
    expect_u32("max window fn", header.function,
               OSVGPU_FN_GET_CONSOLIDATED_GR_STATIC_INFO);
    expect_u32("max window length", header.length,
               OSVGPU_STATIC_WINDOW_MESSAGE(OSVGPU_STATIC_WINDOW_MAX_BYTES));
    expect_u32("max window sequence", header.sequence, 0x80601004u);
    expect_u32("max window offset", static_window_u32(msg + OSVGPU_RPC_HEADER_BYTES), 0x3c00u);
    expect_u32("max window size", static_window_u32(msg + OSVGPU_RPC_HEADER_BYTES + 4),
               OSVGPU_STATIC_WINDOW_MAX_BYTES);
    for (i = OSVGPU_RPC_HEADER_BYTES + 8; i < sizeof msg - 1; i++)
        if (msg[i] != 0)
            break;
    expect_u32("max window data zeroed", (uint32_t)i, (uint32_t)(sizeof msg - 1));
    expect_u32("max window tail", msg[sizeof msg - 1], 0xa5u);

    memset(msg, 0xa5, sizeof msg);
    expect_int("short window", osvgpu_encode_static_window(
                   msg, OSVGPU_STATIC_WINDOW_MESSAGE(0x100) - 1, OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO, 0, 0x100, 1),
               OSVGPU_ERR_RANGE);
    expect_u32("short window unchanged", msg[0], 0xa5u);
    expect_int("empty window", osvgpu_encode_static_window(
                   msg, sizeof msg, OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO, 0, 0, 1), OSVGPU_ERR_ARGUMENT);
    expect_int("other function window", osvgpu_encode_static_window(
                   msg, sizeof msg, OSVGPU_FN_GET_STATIC_INFO, 0, 0x10, 1),
               OSVGPU_ERR_ARGUMENT);
    expect_int("oversized window", osvgpu_encode_static_window(
                   msg, sizeof msg, OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO, 0, OSVGPU_STATIC_WINDOW_MAX_BYTES + 1, 1),
               OSVGPU_ERR_ARGUMENT);
    expect_int("null window", osvgpu_encode_static_window(
                   NULL, sizeof msg, OSVGPU_FN_GET_CONSOLIDATED_STATIC_INFO, 0, 0x10, 1), OSVGPU_ERR_ARGUMENT);
}

static void fill_memory(osvgpu_alloc_memory *mem)
{
    mem->h_client = 0xc1d00001u;
    mem->h_device = 0xc1d10001u;
    mem->h_memory = 0xc1d30001u;
    mem->h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem->flags = 0;
    mem->pte_adjust = 0;
    mem->format = 0;
    mem->length = OSVGPU_PAGE_BYTES;
    mem->page_count = 1;
    mem->page_pfn = 0x1000u;
}

static void test_alloc_memory_indirect(void)
{
    uint8_t msg[OSVGPU_PAGE_BYTES];
    osvgpu_alloc_memory mem;
    uint64_t roots[OSVGPU_RESOURCE_PFN_TABLES] = {0x12345,0x56789,3,4,5,6,7,8};
    uint64_t tables[2][512];
    fill_memory(&mem);
    mem.page_count = 600; mem.length = 600ull * OSVGPU_PAGE_BYTES;
    expect_int("indirect600", osvgpu_encode_alloc_memory_indirect(msg,sizeof msg,&mem,roots,2,55),OSVGPU_OK);
    osvgpu_header header;
    expect_int("indirect header",osvgpu_header_read(msg,sizeof msg,&header),OSVGPU_OK);
    expect_u32("indirect length",header.length,OSVGPU_ALLOC_MEMORY_MESSAGE);
    expect_u32("indirect descriptor",*(uint32_t *)(msg+0x50),0x20001);
    expect_u32("indirect backing count",*(uint32_t *)(msg+0x48),600);
    expect_u64("indirect backing bytes",*(uint64_t *)(msg+0x40),mem.length);
    expect_u64("indirect root0",*(uint64_t *)(msg+0x58),roots[0]);
    expect_u64("indirect root1",*(uint64_t *)(msg+0x60),roots[1]);
    for(unsigned i=0;i<600;i++) tables[i/512][i%512]=0x100000ull+i;
    // Mirror the observed host walk across the 511/512 table boundary.
    for(unsigned i=0;i<600;i++) {
        unsigned root=(i>>9)&511;
        expect_u64("indirect walked PFN",tables[root][i&511],0x100000ull+i);
    }
    expect_int("missing root",osvgpu_encode_alloc_memory_indirect(msg,sizeof msg,&mem,roots,1,55),OSVGPU_ERR_FORMAT);
    expect_int("short indirect",osvgpu_encode_alloc_memory_indirect(msg,0x60,&mem,roots,2,55),OSVGPU_ERR_RANGE);
    roots[1]=0xffffffffu;
    expect_int("invalid root sentinel",osvgpu_encode_alloc_memory_indirect(msg,sizeof msg,&mem,roots,2,55),OSVGPU_ERR_ARGUMENT);
    roots[1]=2;mem.page_count=4096;mem.length=4096ull*4096;
    expect_int("indirect16MiB",osvgpu_encode_alloc_memory_indirect(msg,sizeof msg,&mem,roots,8,55),OSVGPU_OK);
    expect_u32("eight roots",*(uint32_t *)(msg+0x50),0x80001);
    // Registration is insufficient: the same span must reserve VA and map.
    osvgpu_alloc_virtmem virt={0};
    virt.h_client=mem.h_client;virt.h_device=mem.h_device;
    virt.h_vaspace=OSVGPU_VAS_H_OBJECT;virt.h_memory=0xc1d90021;
    virt.flags=OSVGPU_VIRT_FLAGS;virt.attr=OSVGPU_VIRT_ATTR;
    for (unsigned i = 0; i < OSVGPU_RESOURCE_PFN_TABLES; ++i)
        roots[i] = 1 + i;
    mem.page_count = OSVGPU_RG32_ARRAY_MAX_PAGES;
    mem.length = OSVGPU_RG32_ARRAY_MAX_BYTES;
    expect_int("indirect 24MiB", osvgpu_encode_alloc_memory_indirect(msg, sizeof msg,
        &mem, roots, OSVGPU_RESOURCE_PFN_TABLES, 55), OSVGPU_OK);
    expect_u32("twelve roots", *(uint32_t *)(msg + 0x50), 0xc0001);
    const unsigned counts[]={600,4096,OSVGPU_RG32_ARRAY_MAX_PAGES};
    for(unsigned c=0;c<sizeof(counts)/sizeof(counts[0]);c++) {
        virt.size=(uint64_t)counts[c]*OSVGPU_PAGE_BYTES;
        expect_int("large VA reserve",osvgpu_encode_alloc_virtmem_range(msg,sizeof msg,&virt,56),OSVGPU_OK);
        expect_u64("large VA span",*(uint64_t *)(msg+0x50),virt.size);
        osvgpu_map_dma map={0};map.h_client=mem.h_client;map.h_device=mem.h_device;
        map.h_dma=virt.h_memory;map.h_memory=mem.h_memory;
        map.length=OSVGPU_PAGE_BYTES;map.flags=OSVGPU_MAP_DMA_FLAGS;
        map.dma_offset=0x100000000ull;map.length=virt.size;
        expect_int("resource range map",osvgpu_encode_map_dma_range(msg,sizeof msg,&map,57),OSVGPU_OK);
        expect_u64("range map bytes",*(uint64_t *)(msg+0x38),virt.size);
        expect_u64("range map address",*(uint64_t *)(msg+0x48),map.dma_offset);
        expect_int("page API rejects range",osvgpu_encode_map_dma_page(msg,sizeof msg,&map,57),OSVGPU_ERR_RANGE);
        map.length=OSVGPU_PAGE_BYTES;
        for(unsigned page=0;page<counts[c];page++) {
            map.offset=(uint64_t)page*OSVGPU_PAGE_BYTES;
            map.dma_offset=0x100000000ull+map.offset;
            expect_int("large page map",osvgpu_encode_map_dma_page(msg,sizeof msg,&map,57+page),OSVGPU_OK);
        }
    }
    osvgpu_map_dma bad={0};bad.h_client=mem.h_client;bad.h_device=mem.h_device;
    bad.h_dma=virt.h_memory;bad.h_memory=mem.h_memory;bad.flags=OSVGPU_MAP_DMA_FLAGS;
    bad.dma_offset=0x100000000ull;bad.length=0;
    expect_int("empty map range",osvgpu_encode_map_dma_range(msg,sizeof msg,&bad,57),OSVGPU_ERR_RANGE);
    bad.length=4097;
    expect_int("unaligned map range",osvgpu_encode_map_dma_range(msg,sizeof msg,&bad,57),OSVGPU_ERR_RANGE);
    bad.length=4096;bad.offset=OSVGPU_RG32_ARRAY_MAX_BYTES;
    expect_int("resource map overflow",osvgpu_encode_map_dma_range(msg,sizeof msg,&bad,57),OSVGPU_ERR_RANGE);
    bad.offset=0;bad.dma_offset=UINT64_MAX-4095;
    expect_int("VA map overflow",osvgpu_encode_map_dma_range(msg,sizeof msg,&bad,57),OSVGPU_ERR_RANGE);
    virt.size=OSVGPU_RG32_ARRAY_MAX_BYTES+OSVGPU_PAGE_BYTES;
    expect_int("oversize VA",osvgpu_encode_alloc_virtmem_range(msg,sizeof msg,&virt,56),OSVGPU_ERR_RANGE);

    mem.page_count++;
    expect_int("indirect limit",osvgpu_encode_alloc_memory_indirect(msg,sizeof msg,&mem,roots,8,55),OSVGPU_ERR_RANGE);
}

static void test_alloc_memory_depth_kinds(void)
{
    uint8_t msg[OSVGPU_PAGE_BYTES];
    const uint64_t pfns[] = {0x12345, 0x56789};
    const uint32_t kinds[] = {OSVGPU_PTE_KIND_Z16, OSVGPU_PTE_KIND_S8Z24,
        OSVGPU_PTE_KIND_ZF32_X24S8, OSVGPU_PTE_KIND_Z24S8, OSVGPU_PTE_KIND_GENERIC_MEMORY};
    osvgpu_alloc_memory mem;

    for (unsigned i = 0; i < sizeof kinds / sizeof kinds[0]; ++i) {
        fill_memory(&mem);
        mem.format = kinds[i];
        expect_int("depth inline PFN", osvgpu_encode_alloc_memory_pages(
            msg, sizeof msg, &mem, pfns, 1, 55), OSVGPU_OK);
        expect_u32("depth inline kind", *(uint32_t *)(msg + 0x38), kinds[i]);

        mem.page_count = 600;
        mem.length = 600ull * OSVGPU_PAGE_BYTES;
        expect_int("depth indirect PFNs", osvgpu_encode_alloc_memory_indirect(
            msg, sizeof msg, &mem, pfns, 2, 55), OSVGPU_OK);
        expect_u32("depth indirect kind", *(uint32_t *)(msg + 0x38), kinds[i]);
    }
    mem.format = 0x0bu;
    expect_int("compressed depth kind rejected", osvgpu_encode_alloc_memory_indirect(
        msg, sizeof msg, &mem, pfns, 2, 55), OSVGPU_ERR_FORMAT);
}

static void test_alloc_memory(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    fill_memory(&mem);
    expect_int("encode memory",
               osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7), OSVGPU_OK);
    expect_int("read memory", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("memory length", header.length, 0x58u);
    expect_u32("memory fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("memory pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("memory private", header.rpc_result_private, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("memory seq", header.sequence, 7);
    expect_u32("memory client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("memory device", *(uint32_t *)(msg + 32 + 0x04), 0xc1d10001u);
    expect_u32("memory handle", *(uint32_t *)(msg + 32 + 0x08), 0xc1d30001u);
    expect_u32("memory class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("memory flags", *(uint32_t *)(msg + 32 + 0x10), 0);
    expect_u32("memory adjust", *(uint32_t *)(msg + 32 + 0x14), 0);
    expect_u32("memory format", *(uint32_t *)(msg + 32 + 0x18), 0);
    expect_u32("pad before length", *(uint32_t *)(msg + 32 + 0x1c), 0);
    expect_u32("memory bytes lo", *(uint32_t *)(msg + 32 + 0x20), 0x1000u);
    expect_u32("memory bytes hi", *(uint32_t *)(msg + 32 + 0x24), 0);
    expect_u32("memory pages", *(uint32_t *)(msg + 32 + 0x28), 1u);
    expect_u32("memory pad", *(uint32_t *)(msg + 32 + 0x2c), 0);
    expect_u32("pte desc", *(uint32_t *)(msg + 32 + 0x30), 0x00010000u);
    expect_u32("pte pad", *(uint32_t *)(msg + 32 + 0x34), 0);
    expect_u32("page lo", *(uint32_t *)(msg + 0x58), 0x1000u);
    expect_u32("page hi", *(uint32_t *)(msg + 0x5c), 0);
    fill_memory(&mem);
    mem.h_memory = 0xc1d30002u;
    expect_int("encode userd",
               osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 10), OSVGPU_OK);
    expect_int("read userd", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("userd seq", header.sequence, 10);
    expect_u32("userd fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("userd handle", *(uint32_t *)(msg + 32 + 0x08), 0xc1d30002u);
    fill_memory(&mem);
    mem.h_memory = 0xc1d30003u;
    expect_int("encode gpfifo",
               osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 11), OSVGPU_OK);
    expect_u32("gpfifo seq", ((uint32_t *)msg)[6], 11u);
    expect_u32("gpfifo handle", *(uint32_t *)(msg + 32 + 0x08), 0xc1d30003u);
    fill_memory(&mem);
    mem.h_memory = OSVGPU_CE_USERD_H_MEMORY;
    expect_int("encode ce userd",
               osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 39), OSVGPU_OK);
    expect_u32("ce userd seq", ((uint32_t *)msg)[6], 39u);
    expect_u32("ce userd fn", ((uint32_t *)msg)[3], OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce userd handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_USERD_H_MEMORY);
    expect_u32("ce userd class", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_NV01_MEMORY_SYSTEM);
    fill_memory(&mem);
    mem.h_memory = OSVGPU_CE_GPFIFO_H_MEMORY;
    expect_int("encode ce gpfifo",
               osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 40), OSVGPU_OK);
    expect_u32("ce gpfifo seq", ((uint32_t *)msg)[6], 40u);
    expect_u32("ce gpfifo handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_GPFIFO_H_MEMORY);

    expect_int("short memory",
               osvgpu_encode_alloc_memory(msg, OSVGPU_ALLOC_MEMORY_MESSAGE, &mem, 7),
               OSVGPU_ERR_RANGE);
    expect_int("null memory", osvgpu_encode_alloc_memory(NULL, sizeof msg, &mem, 7),
               OSVGPU_ERR_ARGUMENT);
    mem.page_pfn = 0;
    expect_int("zero page", osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7),
               OSVGPU_ERR_ARGUMENT);
    fill_memory(&mem);
    mem.page_count = 0;
    expect_int("zero pages", osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7),
               OSVGPU_ERR_RANGE);
    fill_memory(&mem);
    mem.length = 0x2000u;
    expect_int("long length", osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7),
               OSVGPU_ERR_RANGE);
    fill_memory(&mem);
    mem.h_class = 0x81u;
    expect_int("list class", osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7),
               OSVGPU_ERR_FORMAT);
    fill_memory(&mem);
    mem.h_memory = mem.h_client;
    expect_int("memory collide", osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7),
               OSVGPU_ERR_ARGUMENT);
    fill_memory(&mem);
    mem.flags = 0x200000u;
    expect_int("memory flags", osvgpu_encode_alloc_memory(msg, sizeof msg, &mem, 7),
               OSVGPU_ERR_FORMAT);
}

static void fill_ctx(osvgpu_alloc_ctx_dma *ctx)
{
    ctx->h_client = 0xc1d00001u;
    ctx->h_ctx = 0xc1d40001u;
    ctx->h_class = OSVGPU_NV01_CONTEXT_DMA;
    ctx->flags = OSVGPU_CTX_DMA_FLAGS;
    ctx->h_memory = 0xc1d30001u;
    ctx->offset = 0;
    ctx->limit = OSVGPU_CTX_DMA_LIMIT;
}

static void test_alloc_ctx_dma(void)
{
    uint8_t msg[OSVGPU_CTX_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_ctx_dma ctx;

    fill_ctx(&ctx);
    expect_int("encode ctx", osvgpu_encode_alloc_ctx_dma(msg, sizeof msg, &ctx, 8),
               OSVGPU_OK);
    expect_int("read ctx", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ctx length", header.length, 0x58u);
    expect_u32("ctx fn", header.function, OSVGPU_FN_ALLOC_CTX_DMA);
    expect_u32("ctx pending", header.rpc_result, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("ctx private", header.rpc_result_private, OSVGPU_RPC_RESULT_PENDING);
    expect_u32("ctx seq", header.sequence, 8);
    expect_u32("ctx unused", *(uint32_t *)(msg + 32), 0);
    expect_u32("ctx client", *(uint32_t *)(msg + 32 + 0x04), 0xc1d00001u);
    expect_u32("ctx handle", *(uint32_t *)(msg + 32 + 0x08), 0xc1d40001u);
    expect_u32("ctx class", *(uint32_t *)(msg + 32 + 0x0c), 2u);
    expect_u32("ctx flags", *(uint32_t *)(msg + 32 + 0x10), OSVGPU_CTX_DMA_FLAGS);
    expect_u32("ctx gap", *(uint32_t *)(msg + 32 + 0x14), 0);
    expect_u32("ctx memory", *(uint32_t *)(msg + 32 + 0x18), 0xc1d30001u);
    expect_u32("ctx gap2", *(uint32_t *)(msg + 32 + 0x1c), 0);
    expect_u32("ctx off lo", *(uint32_t *)(msg + 32 + 0x20), 0);
    expect_u32("ctx off hi", *(uint32_t *)(msg + 32 + 0x24), 0);
    expect_u32("ctx lim lo", *(uint32_t *)(msg + 32 + 0x28), 0xfffu);
    expect_u32("ctx lim hi", *(uint32_t *)(msg + 32 + 0x2c), 0);
    expect_u32("ctx tail", *(uint32_t *)(msg + 32 + 0x30), 0);

    expect_int("short ctx",
               osvgpu_encode_alloc_ctx_dma(msg, OSVGPU_CTX_DMA_MESSAGE - 1, &ctx, 8),
               OSVGPU_ERR_RANGE);
    ctx.h_ctx = 0x00ff0000u;
    expect_int("reserved ctx", osvgpu_encode_alloc_ctx_dma(msg, sizeof msg, &ctx, 8),
               OSVGPU_ERR_ARGUMENT);
    fill_ctx(&ctx);
    ctx.h_class = 0x3eu;
    expect_int("ctx class", osvgpu_encode_alloc_ctx_dma(msg, sizeof msg, &ctx, 8),
               OSVGPU_ERR_FORMAT);
    fill_ctx(&ctx);
    ctx.limit = 0x1000u;
    expect_int("ctx limit", osvgpu_encode_alloc_ctx_dma(msg, sizeof msg, &ctx, 8),
               OSVGPU_ERR_RANGE);
    fill_ctx(&ctx);
    ctx.h_memory = 0;
    expect_int("ctx memory", osvgpu_encode_alloc_ctx_dma(msg, sizeof msg, &ctx, 8),
               OSVGPU_ERR_ARGUMENT);
    fill_ctx(&ctx);
    ctx.flags = 0;
    expect_int("ctx flags zero", osvgpu_encode_alloc_ctx_dma(msg, sizeof msg, &ctx, 8),
               OSVGPU_ERR_FORMAT);
}

static void test_program(void)
{
    osvgpu_store step[8];
    size_t count = 0;
    uint32_t put_after = 99;
    uint32_t hi, lo;

    expect_int("desc", osvgpu_ring_desc_encode(0x1000, 0, &hi, &lo), OSVGPU_OK);
    expect_int("setup", osvgpu_build_ring_setup(step, 8, &count, hi, lo, hi, lo), OSVGPU_OK);
    expect_u32("setup count", (uint32_t)count, 4);
    expect_u32("send hi off", step[0].offset, 0x8f004);
    expect_u32("send hi", step[0].value, hi);
    expect_u32("send lo off", step[1].offset, 0x8f000);
    expect_u32("recv lo off", step[3].offset, 0x8f010);

    expect_int("kick", osvgpu_build_send_kick(step, 8, &count, 1, 0, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("kick count", (uint32_t)count, 4);
    expect_int("entry where", step[0].where, OSVGPU_STORE_RING);
    expect_u32("entry lo", step[0].value, lo);
    expect_u32("put at ring+8", step[2].offset, 8);
    expect_u32("put value", step[2].value, 8);
    expect_u32("doorbell", step[3].offset, 0x8f050);
    expect_u32("doorbell value", step[3].value, 0);
    expect_u32("put after", put_after, 8);

    expect_int("kick reg", osvgpu_build_send_kick(step, 8, &count, 0, 8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_int("put where", step[2].where, OSVGPU_STORE_BAR0);
    expect_u32("put reg", step[2].offset, 0x8f008);
    expect_u32("put reg value", step[2].value, 16);

    expect_int("next", osvgpu_build_retained_next(step, 8, &count, 8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("next count", (uint32_t)count, 5);
    expect_u32("desc at 0", step[0].offset, 0);
    expect_u32("desc lo", step[0].value, lo);
    expect_u32("desc hi", step[1].value, hi);
    expect_u32("page put", step[2].offset, 8);
    expect_u32("page put value", step[2].value, 16);
    expect_u32("mmio put", step[3].offset, 0x8f008);
    expect_u32("mmio put value", step[3].value, 16);
    expect_u32("next bell", step[4].offset, 0x8f050);
    expect_u32("next after", put_after, 16);
    expect_int("caught up", osvgpu_build_retained_next(step, 8, &count, 0x78, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("caught put", step[2].value, 0x80);
    expect_u32("caught after", put_after, 0x80);
    expect_int("info put", osvgpu_build_retained_next(step, 8, &count, 0x80, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("tsg put", step[2].value, 0x88);
    expect_u32("tsg after", put_after, 0x88);
    expect_int("root put", osvgpu_build_retained_next(step, 8, &count, 0x88, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("root page", step[2].value, 0x90);
    expect_u32("root after", put_after, 0x90);
    expect_int("share put", osvgpu_build_retained_next(step, 8, &count, 0x90, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("share page", step[2].value, 0x98);
    expect_u32("share after", put_after, 0x98);
    expect_int("vas put", osvgpu_build_retained_next(step, 8, &count, 0x98, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("vas page", step[2].value, 0xa0);
    expect_u32("vas after", put_after, 0xa0);
    expect_int("tsg3 put", osvgpu_build_retained_next(step, 8, &count, 0xa0, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("tsg3 page", step[2].value, 0xa8);
    expect_u32("tsg3 after", put_after, 0xa8);
    expect_int("tsg4 put", osvgpu_build_retained_next(step, 8, &count, 0xa8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("tsg4 page", step[2].value, 0xb0);
    expect_u32("tsg4 after", put_after, 0xb0);
    expect_int("ctx put", osvgpu_build_retained_next(step, 8, &count, 0xb0, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("ctx page", step[2].value, 0xb8);
    expect_u32("ctx after", put_after, 0xb8);
    expect_int("mem put", osvgpu_build_retained_next(step, 8, &count, 0xb8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("mem page", step[2].value, 0xc0);
    expect_u32("mem after", put_after, 0xc0);
    expect_int("dma put", osvgpu_build_retained_next(step, 8, &count, 0xc0, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("dma page", step[2].value, 0xc8);
    expect_u32("dma after", put_after, 0xc8);
    expect_int("userd put", osvgpu_build_retained_next(step, 8, &count, 0xc8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("userd page", step[2].value, 0xd0);
    expect_u32("userd after", put_after, 0xd0);
    expect_int("gpfifo put", osvgpu_build_retained_next(step, 8, &count, 0xd0, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("gpfifo page", step[2].value, 0xd8);
    expect_u32("gpfifo after", put_after, 0xd8);
    expect_int("virt put", osvgpu_build_retained_next(step, 8, &count, 0xd8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("virt page", step[2].value, 0xe0);
    expect_u32("virt after", put_after, 0xe0);
    expect_int("map put", osvgpu_build_retained_next(step, 8, &count, 0xe0, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("map page", step[2].value, 0xe8);
    expect_u32("map after", put_after, 0xe8);
    expect_int("push put", osvgpu_build_retained_next(step, 8, &count, 0xe8, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("push page", step[2].value, 0xf0);
    expect_u32("push after", put_after, 0xf0);
    expect_int("push virt put",
               osvgpu_build_retained_next(step, 8, &count, 0xf0, hi, lo, &put_after), OSVGPU_OK);
    expect_u32("push virt page", step[2].value, 0xf8);
    expect_u32("push virt after", put_after, 0xf8);
    expect_int("push map put",
               osvgpu_build_retained_next(step, 8, &count, 0xf8, hi, lo, &put_after), OSVGPU_OK);
    expect_u32("push map page", step[2].value, 0x100);
    expect_u32("push map after", put_after, 0x100);
    expect_int("channel put",
               osvgpu_build_retained_next(step, 8, &count, 0x100, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("channel page", step[2].value, 0x108);
    expect_u32("channel after", put_after, 0x108);
    expect_int("schedule put",
               osvgpu_build_retained_next(step, 8, &count, 0x108, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("schedule page", step[2].value, 0x110);
    expect_u32("schedule after", put_after, 0x110);
    expect_int("token put",
               osvgpu_build_retained_next(step, 8, &count, 0x110, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("token page", step[2].value, 0x118);
    expect_u32("token after", put_after, 0x118);
    expect_u32("caught desc", step[0].value, lo);
    expect_int("no get store", step[0].offset == 12 || step[1].offset == 12 ||
               step[2].offset == 12 || step[3].offset == 12 || step[4].offset == 12, 0);
    expect_int("retained last slot", osvgpu_build_retained_next(step, 8, &count,
               OSVGPU_RING_BYTES - OSVGPU_RING_ENTRY_BYTES, hi, lo, &put_after),
               OSVGPU_OK);
    expect_u32("retained wraps", put_after, 0);
    expect_u32("retained page counter wraps", step[2].value, 0);
    expect_u32("retained bar counter wraps", step[3].value, 0);
    expect_u32("retained descriptor stays low", step[0].offset, 0);
    expect_u32("retained descriptor stays high", step[1].offset, 4);
    expect_int("retained after wrap", osvgpu_build_retained_next(step, 8,
               &count, put_after, hi, lo, &put_after), OSVGPU_OK);
    expect_u32("retained advances from zero", put_after, OSVGPU_RING_ENTRY_BYTES);
    expect_int("reject past page", osvgpu_build_retained_next(step, 8,
               &count, OSVGPU_RING_BYTES, hi, lo, &put_after), OSVGPU_ERR_RANGE);
    expect_int("reject counter overflow", osvgpu_build_retained_next(step, 8,
               &count, UINT32_MAX - OSVGPU_RING_ENTRY_BYTES + 1, hi, lo,
               &put_after), OSVGPU_ERR_RANGE);
    expect_int("reject unaligned put", osvgpu_build_retained_next(step, 8, &count, 1, hi, lo, &put_after),
               OSVGPU_ERR_RANGE);
}

static void test_alloc_vas(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_vas vas;

    memset(&vas, 0, sizeof vas);
    vas.h_client = 0xc1d00001u;
    vas.h_parent = 0xc1d10001u;
    vas.h_object = OSVGPU_VAS_H_OBJECT;
    vas.h_class = OSVGPU_FERMI_VASPACE_A;
    expect_int("encode vas", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 12), OSVGPU_OK);
    expect_int("read vas", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("vas length", header.length, 0x70u);
    expect_u32("vas fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("vas seq", header.sequence, 12u);
    expect_u32("vas client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("vas parent", *(uint32_t *)(msg + 32 + 4), 0xc1d10001u);
    expect_u32("vas object", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("vas class", *(uint32_t *)(msg + 32 + 0x0c), 0x90f1u);
    expect_u32("vas param_len", *(uint32_t *)(msg + 32 + 0x10), 0x20u);
    expect_u32("vas index", *(uint32_t *)(msg + 32 + 0x18), 0);
    expect_u32("vas flags", *(uint32_t *)(msg + 32 + 0x1c), 0);
    expect_u32("vas size lo", *(uint32_t *)(msg + 32 + 0x20), 0);
    expect_u32("vas big page", *(uint32_t *)(msg + 32 + 0x28), 0);
    expect_u32("vas base lo", *(uint32_t *)(msg + 32 + 0x30), 0);
    vas.flags = 8;
    expect_int("vas external", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 12),
               OSVGPU_ERR_RANGE);
    vas.flags = 0;
    vas.index = 1;
    expect_int("vas bar1", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 12),
               OSVGPU_ERR_RANGE);
    vas.index = 0;
    vas.h_class = 0xa06cu;
    expect_int("vas class", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 12),
               OSVGPU_ERR_FORMAT);
    vas.h_class = OSVGPU_FERMI_VASPACE_A;
    vas.h_object = 0xff0001u;
    expect_int("vas reserved", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 12),
               OSVGPU_ERR_ARGUMENT);
    vas.h_object = OSVGPU_VAS_H_OBJECT;
    /* The mapping layer's spaces start at 64 KiB; no other base is taken. */
    vas.va_base = OSVGPU_VAS_BASE_64K;
    expect_int("vas base 64K", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 13),
               OSVGPU_OK);
    expect_u32("vas base 64K lo", *(uint32_t *)(msg + 32 + 0x30), 0x10000u);
    expect_u32("vas base 64K hi", *(uint32_t *)(msg + 32 + 0x34), 0);
    expect_u32("vas base 64K big page", *(uint32_t *)(msg + 32 + 0x28), 0);
    vas.va_base = 0x100000u;
    expect_int("vas other base", osvgpu_encode_alloc_vas(msg, sizeof msg, &vas, 13),
               OSVGPU_ERR_RANGE);

    const uint32_t space = OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 3u;
    const uint32_t object = OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 4u;
    memset(msg, 0xa5, sizeof msg);
    expect_int("encode memory virtual", osvgpu_encode_alloc_memory_virtual(msg,
        sizeof msg, 0xc1d00001u, 0xc1d10001u, object, space, 14), OSVGPU_OK);
    expect_int("read memory virtual", osvgpu_header_read(msg, sizeof msg, &header),
               OSVGPU_OK);
    expect_u32("memory virtual length", header.length, OSVGPU_ALLOC_OBJECT_MESSAGE);
    expect_u32("memory virtual fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("memory virtual seq", header.sequence, 14u);
    expect_u32("memory virtual client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("memory virtual parent", *(uint32_t *)(msg + 32 + 4), 0xc1d10001u);
    expect_u32("memory virtual object", *(uint32_t *)(msg + 32 + 8), object);
    expect_u32("memory virtual class", *(uint32_t *)(msg + 32 + 0x0c), 0x70u);
    expect_u32("memory virtual param_len", *(uint32_t *)(msg + 32 + 0x10), 0x18u);
    for (uint32_t at = 0x18; at < 0x28; at += 4)
        expect_u32("memory virtual offset and limit", *(uint32_t *)(msg + 32 + at), 0);
    expect_u32("memory virtual space", *(uint32_t *)(msg + 32 + 0x28), space);
    expect_u32("memory virtual tail", *(uint32_t *)(msg + 32 + 0x2c), 0);
    expect_int("memory virtual shared space", osvgpu_encode_alloc_memory_virtual(
        msg, sizeof msg, 0xc1d00001u, 0xc1d10001u, object, OSVGPU_VAS_H_OBJECT, 14),
        OSVGPU_ERR_ARGUMENT);
    expect_int("memory virtual foreign object", osvgpu_encode_alloc_memory_virtual(
        msg, sizeof msg, 0xc1d00001u, 0xc1d10001u, 0xc1d90005u, space, 14),
        OSVGPU_ERR_ARGUMENT);
    expect_int("memory virtual same handles", osvgpu_encode_alloc_memory_virtual(
        msg, sizeof msg, 0xc1d00001u, 0xc1d10001u, space, space, 14),
        OSVGPU_ERR_ARGUMENT);
    expect_int("memory virtual no client", osvgpu_encode_alloc_memory_virtual(
        msg, sizeof msg, 0, 0xc1d10001u, object, space, 14), OSVGPU_ERR_ARGUMENT);
    expect_int("memory virtual short", osvgpu_encode_alloc_memory_virtual(
        msg, sizeof msg - 1, 0xc1d00001u, 0xc1d10001u, object, space, 14),
        OSVGPU_ERR_RANGE);
}

static void test_alloc_virtmem(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode virt", osvgpu_encode_alloc_virtmem(msg, sizeof msg, &mem, 13), OSVGPU_OK);
    expect_int("read virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("virt length", header.length, 0x80u);
    expect_u32("virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("virt seq", header.sequence, 13u);
    expect_u32("virt client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("virt device", *(uint32_t *)(msg + 32 + 4), 0xc1d10001u);
    expect_u32("virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("virt memory", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_VIRT_H_MEMORY);
    expect_u32("virt type", *(uint32_t *)(msg + 32 + 0x10), 0);
    expect_u32("virt flags", *(uint32_t *)(msg + 32 + 0x14), 0x00088000u);
    expect_u32("virt attr", *(uint32_t *)(msg + 32 + 0x18), 0x00800000u);
    expect_u32("virt size lo", *(uint32_t *)(msg + 32 + 0x30), 0x1000u);
    expect_u32("virt size hi", *(uint32_t *)(msg + 32 + 0x34), 0);
    expect_u32("virt offset lo", *(uint32_t *)(msg + 32 + 0x40), 0);
    mem.h_memory = OSVGPU_CE_VIRT_H_MEMORY;
    expect_int("encode ce virt", osvgpu_encode_alloc_virtmem(msg, sizeof msg, &mem, 41),
               OSVGPU_OK);
    expect_u32("ce virt seq", ((uint32_t *)msg)[6], 41u);
    expect_u32("ce virt fn", ((uint32_t *)msg)[3], OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce virt memory", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_VIRT_H_MEMORY;
    mem.flags = 0x80000u;
    expect_int("virt flags", osvgpu_encode_alloc_virtmem(msg, sizeof msg, &mem, 13),
               OSVGPU_ERR_RANGE);
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.h_vaspace = 0xc1d60002u;
    expect_int("virt vaspace", osvgpu_encode_alloc_virtmem(msg, sizeof msg, &mem, 13),
               OSVGPU_ERR_FORMAT);
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = 0xff0001u;
    expect_int("virt reserved", osvgpu_encode_alloc_virtmem(msg, sizeof msg, &mem, 13),
               OSVGPU_ERR_ARGUMENT);
}

static void test_map_dma(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_SYSTEM_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_MAP_DMA_GPU_OFFSET;
    expect_int("encode map", osvgpu_encode_map_dma(msg, sizeof msg, &map, 14), OSVGPU_OK);
    expect_int("read map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("map length", header.length, 0x58u);
    expect_u32("map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("map seq", header.sequence, 14u);
    expect_u32("map client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("map device", *(uint32_t *)(msg + 32 + 4), 0xc1d10001u);
    expect_u32("map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_VIRT_H_MEMORY);
    expect_u32("map memory", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_SYSTEM_H_MEMORY);
    expect_u32("map offset lo", *(uint32_t *)(msg + 32 + 0x10), 0);
    expect_u32("map bytes lo", *(uint32_t *)(msg + 32 + 0x18), 0x1000u);
    expect_u32("map flags", *(uint32_t *)(msg + 32 + 0x20), 0x8110u);
    expect_u32("map gpu lo", *(uint32_t *)(msg + 32 + 0x28), 0);
    expect_u32("map gpu hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.h_memory = OSVGPU_GPFIFO_H_MEMORY;
    expect_int("encode map gpfifo", osvgpu_encode_map_dma(msg, sizeof msg, &map, 29), OSVGPU_OK);
    expect_u32("map gpfifo", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_GPFIFO_H_MEMORY);
    expect_u32("map gpfifo seq", *(uint32_t *)(msg + 24), 29u);
    map.h_dma = OSVGPU_PUSH_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_PUSH_H_MEMORY;
    map.dma_offset = OSVGPU_PUSH_GPU_OFFSET;
    expect_int("encode map push", osvgpu_encode_map_dma(msg, sizeof msg, &map, 32), OSVGPU_OK);
    expect_u32("map push dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_PUSH_VIRT_H_MEMORY);
    expect_u32("map push mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_PUSH_H_MEMORY);
    expect_u32("map push gpu lo", *(uint32_t *)(msg + 32 + 0x28), 0x40000u);
    expect_u32("map push gpu hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.h_dma = OSVGPU_CE_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_GPFIFO_H_MEMORY;
    map.dma_offset = OSVGPU_CE_GPFIFO_GPU_OFFSET;
    expect_int("encode map ce", osvgpu_encode_map_dma(msg, sizeof msg, &map, 42), OSVGPU_OK);
    expect_u32("map ce dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_VIRT_H_MEMORY);
    expect_u32("map ce mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_GPFIFO_H_MEMORY);
    expect_u32("map ce gpu lo", *(uint32_t *)(msg + 32 + 0x28), 0x80000u);
    expect_u32("map ce gpu hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    expect_u32("map ce seq", *(uint32_t *)(msg + 24), 42u);
    map.dma_offset = OSVGPU_MAP_DMA_GPU_OFFSET;
    expect_int("map ce at graphics", osvgpu_encode_map_dma(msg, sizeof msg, &map, 42),
               OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_PUSH_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_PUSH_H_MEMORY;
    map.dma_offset = OSVGPU_PUSH_GPU_OFFSET;
    map.h_dma = OSVGPU_VIRT_H_MEMORY;
    expect_int("map push cross", osvgpu_encode_map_dma(msg, sizeof msg, &map, 32),
               OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_PUSH_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_GPFIFO_H_MEMORY;
    map.dma_offset = OSVGPU_MAP_DMA_GPU_OFFSET;
    expect_int("map gpfifo cross", osvgpu_encode_map_dma(msg, sizeof msg, &map, 32),
               OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_USERD_H_MEMORY;
    expect_int("map userd rejected", osvgpu_encode_map_dma(msg, sizeof msg, &map, 29),
               OSVGPU_ERR_FORMAT);
    map.h_memory = OSVGPU_GPFIFO_H_MEMORY;
    map.flags = 0x8010u;
    expect_int("map flags", osvgpu_encode_map_dma(msg, sizeof msg, &map, 14),
               OSVGPU_ERR_RANGE);
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.h_dma = OSVGPU_VAS_H_OBJECT;
    expect_int("map vas dma", osvgpu_encode_map_dma(msg, sizeof msg, &map, 14),
               OSVGPU_ERR_FORMAT);
}

static void test_alloc_tsg(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_tsg tsg;

    memset(&tsg, 0, sizeof tsg);
    tsg.h_client = 0xc1d00001u;
    tsg.h_parent = 0xc1d10001u;
    tsg.h_object = OSVGPU_TSG_H_OBJECT;
    tsg.h_class = OSVGPU_KEPLER_CHANNEL_GROUP_A;
    tsg.h_object_error = 0;
    tsg.h_vaspace = OSVGPU_VAS_H_OBJECT;
    expect_int("encode tsg", osvgpu_encode_alloc_tsg(msg, sizeof msg, &tsg, 15), OSVGPU_OK);
    expect_int("read tsg", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("tsg length", header.length, 0x70u);
    expect_u32("tsg fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("tsg seq", header.sequence, 15u);
    expect_u32("tsg client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("tsg parent", *(uint32_t *)(msg + 32 + 4), 0xc1d10001u);
    expect_u32("tsg object", *(uint32_t *)(msg + 32 + 8), OSVGPU_TSG_H_OBJECT);
    expect_u32("tsg class", *(uint32_t *)(msg + 32 + 0x0c), 0xa06cu);
    expect_u32("tsg param_len", *(uint32_t *)(msg + 32 + 0x10), 0xcu);
    expect_u32("tsg error", *(uint32_t *)(msg + 32 + 0x18), 0);
    expect_u32("tsg vas", *(uint32_t *)(msg + 32 + 0x1c), OSVGPU_VAS_H_OBJECT);
    expect_u32("tsg engine", *(uint32_t *)(msg + 32 + 0x20), OSVGPU_ENGINE_TYPE_GRAPHICS);
    tsg.h_object_error = OSVGPU_VAS_H_OBJECT;
    expect_int("tsg error slot", osvgpu_encode_alloc_tsg(msg, sizeof msg, &tsg, 15),
               OSVGPU_ERR_RANGE);
    tsg.h_object_error = 0;
    tsg.h_vaspace = 1;
    expect_int("tsg vas one", osvgpu_encode_alloc_tsg(msg, sizeof msg, &tsg, 15),
               OSVGPU_ERR_FORMAT);
    tsg.h_vaspace = OSVGPU_VAS_H_OBJECT;
    tsg.h_class = OSVGPU_FERMI_VASPACE_A;
    expect_int("tsg class", osvgpu_encode_alloc_tsg(msg, sizeof msg, &tsg, 15),
               OSVGPU_ERR_FORMAT);
}

static void test_alloc_ctxshare(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_ctxshare share;

    memset(&share, 0, sizeof share);
    share.h_client = 0xc1d00001u;
    share.h_parent = OSVGPU_TSG_H_OBJECT;
    share.h_object = OSVGPU_CTXSHARE_H_OBJECT;
    share.h_class = OSVGPU_FERMI_CONTEXT_SHARE_A;
    share.h_vaspace = OSVGPU_VAS_H_OBJECT;
    share.flags = 0;
    share.subctx_id = 0;
    expect_int("encode ctx", osvgpu_encode_alloc_ctxshare(msg, sizeof msg, &share, 23),
               OSVGPU_OK);
    expect_int("read ctx", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ctx length", header.length, 0x70u);
    expect_u32("ctx fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("ctx seq", header.sequence, 23u);
    expect_u32("ctx client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("ctx parent", *(uint32_t *)(msg + 32 + 4), OSVGPU_TSG_H_OBJECT);
    expect_u32("ctx object", *(uint32_t *)(msg + 32 + 8), OSVGPU_CTXSHARE_H_OBJECT);
    expect_u32("ctx class", *(uint32_t *)(msg + 32 + 0x0c), 0x9067u);
    expect_u32("ctx param_len", *(uint32_t *)(msg + 32 + 0x10), 0xcu);
    expect_u32("ctx vas", *(uint32_t *)(msg + 32 + 0x18), OSVGPU_VAS_H_OBJECT);
    expect_u32("ctx flags", *(uint32_t *)(msg + 32 + 0x1c), 0);
    expect_u32("ctx subctx", *(uint32_t *)(msg + 32 + 0x20), 0);
    share.flags = 1;
    expect_int("ctx flags", osvgpu_encode_alloc_ctxshare(msg, sizeof msg, &share, 23),
               OSVGPU_ERR_RANGE);
    share.flags = 0;
    share.h_parent = 0xc1d10001u;
    expect_int("ctx parent device", osvgpu_encode_alloc_ctxshare(msg, sizeof msg, &share, 23),
               OSVGPU_ERR_FORMAT);
}

static void test_alloc_channel(void)
{
    uint8_t msg[OSVGPU_CHANNEL_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_channel channel;

    memset(&channel, 0, sizeof channel);
    channel.h_client = 0xc1d00001u;
    channel.h_parent = OSVGPU_TSG_H_OBJECT;
    channel.h_object = OSVGPU_CHANNEL_H_OBJECT;
    channel.h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A;
    channel.h_object_error = OSVGPU_NOTIFIER_H_CTX;
    channel.gp_fifo_offset = OSVGPU_MAP_DMA_GPU_OFFSET;
    channel.gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES;
    channel.flags = OSVGPU_CHANNEL_FLAGS;
    channel.h_context_share = OSVGPU_CTXSHARE_H_OBJECT;
    channel.h_userd = OSVGPU_USERD_H_MEMORY;
    channel.engine_type = OSVGPU_ENGINE_TYPE_GRAPHICS;
    expect_int("encode channel", osvgpu_encode_alloc_channel(msg, sizeof msg, &channel, 33),
               OSVGPU_OK);
    expect_int("read channel", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("channel length", header.length, 0x118u);
    expect_u32("channel fn", header.function, OSVGPU_FN_ALLOC_CHANNEL_DMA);
    expect_u32("channel seq", header.sequence, 33u);
    expect_u32("channel parent", *(uint32_t *)(msg + 32 + 4), OSVGPU_TSG_H_OBJECT);
    expect_u32("channel object", *(uint32_t *)(msg + 32 + 8), OSVGPU_CHANNEL_H_OBJECT);
    expect_u32("channel class", *(uint32_t *)(msg + 32 + 0x0c), 0xc56fu);
    expect_u32("channel error", *(uint32_t *)(msg + 32 + 0x18), OSVGPU_NOTIFIER_H_CTX);
    expect_u32("channel gp lo", *(uint32_t *)(msg + 32 + 0x20), 0);
    expect_u32("channel gp hi", *(uint32_t *)(msg + 32 + 0x24), 1u);
    expect_u32("channel entries", *(uint32_t *)(msg + 32 + 0x28), 0x200u);
    expect_u32("channel flags", *(uint32_t *)(msg + 32 + 0x2c), 0x40u);
    expect_u32("channel share", *(uint32_t *)(msg + 32 + 0x30), OSVGPU_CTXSHARE_H_OBJECT);
    expect_u32("channel vas", *(uint32_t *)(msg + 32 + 0x34), 0);
    expect_u32("channel userd", *(uint32_t *)(msg + 32 + 0x38), OSVGPU_USERD_H_MEMORY);
    expect_u32("channel engine", *(uint32_t *)(msg + 32 + 0x48), 1u);
    expect_u32("channel ecc", *(uint32_t *)(msg + 32 + 0x4c), 0);
    channel.gp_fifo_entries = 3;
    expect_int("channel entries", osvgpu_encode_alloc_channel(msg, sizeof msg, &channel, 33),
               OSVGPU_ERR_RANGE);
}

static void test_schedule(void)
{
    uint8_t msg[OSVGPU_SCHEDULE_MESSAGE];
    uint8_t expected[sizeof msg];
    osvgpu_header header;
    osvgpu_schedule sched;

    memset(&sched, 0, sizeof sched);
    sched.h_client = 0xc1d00001u;
    sched.h_object = OSVGPU_CHANNEL_H_OBJECT;
    sched.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
    sched.b_enable = 1;
    memset(msg, 0xff, sizeof msg);
    expect_int("encode schedule", osvgpu_encode_schedule(msg, sizeof msg, &sched, 34),
               OSVGPU_OK);
    expect_int("read schedule", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("schedule length", header.length, 0x30u);
    expect_u32("schedule fn", header.function, OSVGPU_FN_CTRL_GPFIFO_SCHEDULE);
    expect_u32("schedule seq", header.sequence, 34u);
    expect_u32("schedule client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("schedule object", *(uint32_t *)(msg + 32 + 4), OSVGPU_CHANNEL_H_OBJECT);
    expect_u32("schedule cmd", *(uint32_t *)(msg + 32 + 8), OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE);
    expect_u32("schedule enable", msg[32 + 0x0c], 1u);
    expect_u32("schedule skip", msg[32 + 0x0d], 0);
    expect_u32("schedule padding 0", msg[32 + 0x0e], 0);
    expect_u32("schedule padding 1", msg[32 + 0x0f], 0);
    memcpy(expected, msg, sizeof msg);
    expected[32 + 0x0c] = 0;
    memset(msg, 0xff, sizeof msg);
    sched.b_enable = 0;
    expect_int("schedule off",
               osvgpu_encode_schedule(msg, sizeof msg, &sched, 34), OSVGPU_OK);
    expect_int("schedule off packet", memcmp(msg, expected, sizeof msg), 0);
    sched.b_enable = 0x100u;
    expect_int("schedule invalid state",
               osvgpu_encode_schedule(msg, sizeof msg, &sched, 34), OSVGPU_ERR_FORMAT);
    expect_int("schedule rejected packet unchanged", memcmp(msg, expected, sizeof msg), 0);
    sched.b_enable = 1;
    sched.cmd = 0xa06c0101u;
    expect_int("schedule tsg cmd", osvgpu_encode_schedule(msg, sizeof msg, &sched, 34),
               OSVGPU_ERR_FORMAT);
    sched.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
    sched.h_object = OSVGPU_TSG_H_OBJECT;
    expect_int("schedule tsg object", osvgpu_encode_schedule(msg, sizeof msg, &sched, 34),
               OSVGPU_ERR_FORMAT);
    sched.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
    expect_int("schedule ce object", osvgpu_encode_schedule(msg, sizeof msg, &sched, 34),
               OSVGPU_ERR_FORMAT);
}

static void test_ce_schedule(void)
{
    uint8_t msg[OSVGPU_SCHEDULE_MESSAGE];
    uint8_t expected[sizeof msg];
    osvgpu_header header;
    osvgpu_schedule sched;

    memset(&sched, 0, sizeof sched);
    sched.h_client = 0xc1d00001u;
    sched.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
    sched.cmd = OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE;
    sched.b_enable = 1;
    memset(msg, 0xff, sizeof msg);
    expect_int("encode ce schedule",
               osvgpu_encode_ce_schedule(msg, sizeof msg, &sched, 44), OSVGPU_OK);
    expect_int("read ce schedule", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce schedule length", header.length, 0x30u);
    expect_u32("ce schedule fn", header.function, OSVGPU_FN_CTRL_GPFIFO_SCHEDULE);
    expect_u32("ce schedule seq", header.sequence, 44u);
    expect_u32("ce schedule client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("ce schedule object", *(uint32_t *)(msg + 32 + 4), OSVGPU_CE_CHANNEL_H_OBJECT);
    expect_u32("ce schedule cmd", *(uint32_t *)(msg + 32 + 8), OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE);
    expect_u32("ce schedule enable", msg[32 + 0x0c], 1u);
    expect_u32("ce schedule skip", msg[32 + 0x0d], 0);
    sched.h_object = OSVGPU_CHANNEL_H_OBJECT;
    expect_int("ce schedule graphics object",
               osvgpu_encode_ce_schedule(msg, sizeof msg, &sched, 44), OSVGPU_ERR_FORMAT);
    sched.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
    expect_u32("ce schedule padding 0", msg[32 + 0x0e], 0);
    expect_u32("ce schedule padding 1", msg[32 + 0x0f], 0);
    memcpy(expected, msg, sizeof msg);
    expected[32 + 0x0c] = 0;
    memset(msg, 0xff, sizeof msg);
    sched.b_enable = 0;
    expect_int("ce schedule off",
               osvgpu_encode_ce_schedule(msg, sizeof msg, &sched, 44), OSVGPU_OK);
    expect_int("ce schedule off packet", memcmp(msg, expected, sizeof msg), 0);
    sched.b_enable = 0x100u;
    expect_int("ce schedule invalid state",
               osvgpu_encode_ce_schedule(msg, sizeof msg, &sched, 44), OSVGPU_ERR_FORMAT);
    expect_int("ce schedule rejected packet unchanged", memcmp(msg, expected, sizeof msg), 0);
}

static void test_alloc_ce_channel(void)
{
    uint8_t msg[OSVGPU_CHANNEL_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_channel channel;

    memset(&channel, 0, sizeof channel);
    channel.h_client = 0xc1d00001u;
    channel.h_parent = OSVGPU_CE_TSG_H_OBJECT;
    channel.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
    channel.h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A;
    channel.h_object_error = OSVGPU_NOTIFIER_H_CTX;
    channel.gp_fifo_offset = OSVGPU_CE_GPFIFO_GPU_OFFSET;
    channel.gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES;
    channel.flags = OSVGPU_CHANNEL_FLAGS;
    channel.h_context_share = 0;
    channel.h_userd = OSVGPU_CE_USERD_H_MEMORY;
    channel.engine_type = OSVGPU_ENGINE_TYPE_COPY0;
    expect_int("encode ce channel",
               osvgpu_encode_alloc_ce_channel(msg, sizeof msg, &channel, 43), OSVGPU_OK);
    expect_int("read ce channel", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce channel fn", header.function, OSVGPU_FN_ALLOC_CHANNEL_DMA);
    expect_u32("ce channel seq", header.sequence, 43u);
    expect_u32("ce channel parent", *(uint32_t *)(msg + 32 + 4), OSVGPU_CE_TSG_H_OBJECT);
    expect_u32("ce channel object", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_CHANNEL_H_OBJECT);
    expect_u32("ce channel userd", *(uint32_t *)(msg + 32 + 0x38), OSVGPU_CE_USERD_H_MEMORY);
    expect_u32("ce channel share", *(uint32_t *)(msg + 32 + 0x30), 0);
    expect_u32("ce channel engine", *(uint32_t *)(msg + 32 + 0x48), OSVGPU_ENGINE_TYPE_COPY0);
    expect_u32("ce channel gpu lo", *(uint32_t *)(msg + 32 + 0x20), 0x80000u);
    expect_u32("ce channel gpu hi", *(uint32_t *)(msg + 32 + 0x24), 1u);
    channel.h_parent = OSVGPU_TSG_H_OBJECT;
    expect_int("ce channel graphics parent",
               osvgpu_encode_alloc_ce_channel(msg, sizeof msg, &channel, 43), OSVGPU_ERR_FORMAT);
    channel.h_parent = OSVGPU_CE_TSG_H_OBJECT;
    channel.h_context_share = OSVGPU_CTXSHARE_H_OBJECT;
    expect_int("ce channel graphics share",
               osvgpu_encode_alloc_ce_channel(msg, sizeof msg, &channel, 43), OSVGPU_ERR_FORMAT);
}

static void test_work_token(void)
{
    uint8_t msg[OSVGPU_TOKEN_MESSAGE];
    osvgpu_header header;
    osvgpu_work_token token;

    memset(&token, 0, sizeof token);
    token.h_client = 0xc1d00001u;
    token.h_object = OSVGPU_CHANNEL_H_OBJECT;
    expect_int("encode token", osvgpu_encode_work_token(msg, sizeof msg, &token, 35),
               OSVGPU_OK);
    expect_int("read token", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("token length", header.length, 0x2cu);
    expect_u32("token fn", header.function, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN);
    expect_u32("token seq", header.sequence, 35u);
    expect_u32("token client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("token object", *(uint32_t *)(msg + 32 + 4), OSVGPU_CHANNEL_H_OBJECT);
    expect_u32("token slot", *(uint32_t *)(msg + 32 + 8), 0);
    token.h_object = OSVGPU_TSG_H_OBJECT;
    expect_int("token tsg", osvgpu_encode_work_token(msg, sizeof msg, &token, 35),
               OSVGPU_ERR_FORMAT);
    token.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
    expect_int("token ce object", osvgpu_encode_work_token(msg, sizeof msg, &token, 35),
               OSVGPU_ERR_FORMAT);
}

static void test_ce_work_token(void)
{
    uint8_t msg[OSVGPU_TOKEN_MESSAGE];
    osvgpu_header header;
    osvgpu_work_token token;

    memset(&token, 0, sizeof token);
    token.h_client = 0xc1d00001u;
    token.h_object = OSVGPU_CE_CHANNEL_H_OBJECT;
    expect_int("encode ce token",
               osvgpu_encode_ce_work_token(msg, sizeof msg, &token, 45), OSVGPU_OK);
    expect_int("read ce token", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce token length", header.length, 0x2cu);
    expect_u32("ce token fn", header.function, OSVGPU_FN_CTRL_GET_WORK_SUBMIT_TOKEN);
    expect_u32("ce token seq", header.sequence, 45u);
    expect_u32("ce token client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("ce token object", *(uint32_t *)(msg + 32 + 4), OSVGPU_CE_CHANNEL_H_OBJECT);
    expect_u32("ce token slot", *(uint32_t *)(msg + 32 + 8), 0);
    token.h_object = OSVGPU_CHANNEL_H_OBJECT;
    expect_int("ce token graphics object",
               osvgpu_encode_ce_work_token(msg, sizeof msg, &token, 45), OSVGPU_ERR_FORMAT);
}

static void test_alloc_ce_push(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push",
               osvgpu_encode_alloc_ce_push(msg, sizeof msg, &mem, 46), OSVGPU_OK);
    expect_int("read ce push", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push length", header.length, 0x58u);
    expect_u32("ce push fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push seq", header.sequence, 46u);
    expect_u32("ce push handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH_H_MEMORY);
    expect_u32("ce push class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_PUSH_H_MEMORY;
    expect_int("ce push graphics handle",
               osvgpu_encode_alloc_ce_push(msg, sizeof msg, &mem, 46), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH_H_MEMORY;
    mem.page_pfn = 0x27fe3cu;
    expect_int("ce push graphics page",
               osvgpu_encode_alloc_ce_push(msg, sizeof msg, &mem, 46), OSVGPU_ERR_RANGE);
    mem.page_pfn = OSVGPU_CE_GPFIFO_PFN;
    expect_int("ce push gpfifo page",
               osvgpu_encode_alloc_ce_push(msg, sizeof msg, &mem, 46), OSVGPU_ERR_RANGE);
    mem.page_pfn = OSVGPU_CE_USERD_PFN;
    expect_int("ce push userd page",
               osvgpu_encode_alloc_ce_push(msg, sizeof msg, &mem, 46), OSVGPU_ERR_RANGE);
}

static void test_alloc_ce_dst(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_DST_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce dst",
               osvgpu_encode_alloc_ce_dst(msg, sizeof msg, &mem, 50), OSVGPU_OK);
    expect_int("read ce dst", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce dst length", header.length, 0x58u);
    expect_u32("ce dst fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce dst seq", header.sequence, 50u);
    expect_u32("ce dst handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_DST_H_MEMORY);
    expect_u32("ce dst class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce dst page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH_H_MEMORY;
    expect_int("ce dst push handle",
               osvgpu_encode_alloc_ce_dst(msg, sizeof msg, &mem, 50), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_DST_H_MEMORY;
    mem.page_pfn = OSVGPU_CE_PUSH_PFN;
    expect_int("ce dst push page",
               osvgpu_encode_alloc_ce_dst(msg, sizeof msg, &mem, 50), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe3cu;
    expect_int("ce dst graphics page",
               osvgpu_encode_alloc_ce_dst(msg, sizeof msg, &mem, 50), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce dst null", osvgpu_encode_alloc_ce_dst(NULL, sizeof msg, &mem, 50),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_dst2(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_DST2_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce dst2",
               osvgpu_encode_alloc_ce_dst2(msg, sizeof msg, &mem, 53), OSVGPU_OK);
    expect_int("read ce dst2", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce dst2 length", header.length, 0x58u);
    expect_u32("ce dst2 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce dst2 seq", header.sequence, 53u);
    expect_u32("ce dst2 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_DST2_H_MEMORY);
    expect_u32("ce dst2 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce dst2 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_DST_H_MEMORY;
    expect_int("ce dst2 old handle",
               osvgpu_encode_alloc_ce_dst2(msg, sizeof msg, &mem, 53), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_DST2_H_MEMORY;
    mem.page_pfn = 0x27fe38u;
    expect_int("ce dst2 live page",
               osvgpu_encode_alloc_ce_dst2(msg, sizeof msg, &mem, 53), OSVGPU_ERR_RANGE);
    mem.page_pfn = OSVGPU_CE_PUSH_PFN;
    expect_int("ce dst2 push page",
               osvgpu_encode_alloc_ce_dst2(msg, sizeof msg, &mem, 53), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce dst2 null", osvgpu_encode_alloc_ce_dst2(NULL, sizeof msg, &mem, 53),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push2(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH2_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push2",
               osvgpu_encode_alloc_ce_push2(msg, sizeof msg, &mem, 56), OSVGPU_OK);
    expect_int("read ce push2", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push2 length", header.length, 0x58u);
    expect_u32("ce push2 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push2 seq", header.sequence, 56u);
    expect_u32("ce push2 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH2_H_MEMORY);
    expect_u32("ce push2 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push2 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_DST2_H_MEMORY;
    expect_int("ce push2 old handle",
               osvgpu_encode_alloc_ce_push2(msg, sizeof msg, &mem, 56), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH2_H_MEMORY;
    mem.page_pfn = 0x27fe37u;
    expect_int("ce push2 second page",
               osvgpu_encode_alloc_ce_push2(msg, sizeof msg, &mem, 56), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe38u;
    expect_int("ce push2 dest page",
               osvgpu_encode_alloc_ce_push2(msg, sizeof msg, &mem, 56), OSVGPU_ERR_RANGE);
    mem.page_pfn = OSVGPU_CE_PUSH_PFN;
    expect_int("ce push2 push page",
               osvgpu_encode_alloc_ce_push2(msg, sizeof msg, &mem, 56), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce push2 null", osvgpu_encode_alloc_ce_push2(NULL, sizeof msg, &mem, 56),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push3(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH3_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push3",
               osvgpu_encode_alloc_ce_push3(msg, sizeof msg, &mem, 59), OSVGPU_OK);
    expect_int("read ce push3", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push3 length", header.length, 0x58u);
    expect_u32("ce push3 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push3 seq", header.sequence, 59u);
    expect_u32("ce push3 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH3_H_MEMORY);
    expect_u32("ce push3 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push3 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH2_H_MEMORY;
    expect_int("ce push3 old handle",
               osvgpu_encode_alloc_ce_push3(msg, sizeof msg, &mem, 59), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH3_H_MEMORY;
    mem.page_pfn = 0x27fe36u;
    expect_int("ce push3 full page",
               osvgpu_encode_alloc_ce_push3(msg, sizeof msg, &mem, 59), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe37u;
    expect_int("ce push3 second page",
               osvgpu_encode_alloc_ce_push3(msg, sizeof msg, &mem, 59), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe3fu;
    expect_int("ce push3 first page",
               osvgpu_encode_alloc_ce_push3(msg, sizeof msg, &mem, 59), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce push3 null", osvgpu_encode_alloc_ce_push3(NULL, sizeof msg, &mem, 59),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push4(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH4_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push4",
               osvgpu_encode_alloc_ce_push4(msg, sizeof msg, &mem, 62), OSVGPU_OK);
    expect_int("read ce push4", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push4 length", header.length, 0x58u);
    expect_u32("ce push4 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push4 seq", header.sequence, 62u);
    expect_u32("ce push4 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH4_H_MEMORY);
    expect_u32("ce push4 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push4 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH3_H_MEMORY;
    expect_int("ce push4 old handle",
               osvgpu_encode_alloc_ce_push4(msg, sizeof msg, &mem, 62), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH4_H_MEMORY;
    mem.page_pfn = 0x27fe35u;
    expect_int("ce push4 third page",
               osvgpu_encode_alloc_ce_push4(msg, sizeof msg, &mem, 62), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe36u;
    expect_int("ce push4 full page",
               osvgpu_encode_alloc_ce_push4(msg, sizeof msg, &mem, 62), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe3fu;
    expect_int("ce push4 first page",
               osvgpu_encode_alloc_ce_push4(msg, sizeof msg, &mem, 62), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce push4 null", osvgpu_encode_alloc_ce_push4(NULL, sizeof msg, &mem, 62),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push5(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH5_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push5",
               osvgpu_encode_alloc_ce_push5(msg, sizeof msg, &mem, 65), OSVGPU_OK);
    expect_int("read ce push5", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push5 length", header.length, 0x58u);
    expect_u32("ce push5 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push5 seq", header.sequence, 65u);
    expect_u32("ce push5 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH5_H_MEMORY);
    expect_u32("ce push5 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push5 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH4_H_MEMORY;
    expect_int("ce push5 old handle",
               osvgpu_encode_alloc_ce_push5(msg, sizeof msg, &mem, 65), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH5_H_MEMORY;
    mem.page_pfn = 0x27fe34u;
    expect_int("ce push5 fourth page",
               osvgpu_encode_alloc_ce_push5(msg, sizeof msg, &mem, 65), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe35u;
    expect_int("ce push5 third page",
               osvgpu_encode_alloc_ce_push5(msg, sizeof msg, &mem, 65), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe36u;
    expect_int("ce push5 full page",
               osvgpu_encode_alloc_ce_push5(msg, sizeof msg, &mem, 65), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce push5 null", osvgpu_encode_alloc_ce_push5(NULL, sizeof msg, &mem, 65),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push6(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH6_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push6",
               osvgpu_encode_alloc_ce_push6(msg, sizeof msg, &mem, 68), OSVGPU_OK);
    expect_int("read ce push6", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push6 length", header.length, 0x58u);
    expect_u32("ce push6 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push6 seq", header.sequence, 68u);
    expect_u32("ce push6 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH6_H_MEMORY);
    expect_u32("ce push6 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push6 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH5_H_MEMORY;
    expect_int("ce push6 old handle",
               osvgpu_encode_alloc_ce_push6(msg, sizeof msg, &mem, 68), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH6_H_MEMORY;
    mem.page_pfn = 0x27fe33u;
    expect_int("ce push6 fifth page",
               osvgpu_encode_alloc_ce_push6(msg, sizeof msg, &mem, 68), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe34u;
    expect_int("ce push6 fourth page",
               osvgpu_encode_alloc_ce_push6(msg, sizeof msg, &mem, 68), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe35u;
    expect_int("ce push6 third page",
               osvgpu_encode_alloc_ce_push6(msg, sizeof msg, &mem, 68), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe36u;
    expect_int("ce push6 full page",
               osvgpu_encode_alloc_ce_push6(msg, sizeof msg, &mem, 68), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce push6 null", osvgpu_encode_alloc_ce_push6(NULL, sizeof msg, &mem, 68),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push19(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH19_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push19",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_OK);
    expect_int("read ce push19", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push19 length", header.length, 0x58u);
    expect_u32("ce push19 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push19 seq", header.sequence, 107u);
    expect_u32("ce push19 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH19_H_MEMORY);
    expect_u32("ce push19 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push19 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    expect_int("ce push19 old handle",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH19_H_MEMORY;
    mem.page_pfn = 0x27fc3bu;
    expect_int("ce push19 eighteenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3cu;
    expect_int("ce push19 seventeenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3du;
    expect_int("ce push19 sixteenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3eu;
    expect_int("ce push19 fifteenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push19 fourteenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push19 thirteenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push19 twelfth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push19 eleventh page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push19 tenth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push19 ninth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push19 eighth page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push19 seventh page",
               osvgpu_encode_alloc_ce_push19(msg, sizeof msg, &mem, 107), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push18 fresh page still accepted",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_OK);
    mem.page_pfn = 0x27fc3bu;
    expect_int("ce push18 eighteenth pfn still accepted",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_OK);
    mem.page_pfn = 0x27fc3cu;
    expect_int("ce push18 seventeenth pfn still rejected",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH19_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push19 null", osvgpu_encode_alloc_ce_push19(NULL, sizeof msg, &mem, 107),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push18(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push18",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_OK);
    expect_int("read ce push18", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push18 length", header.length, 0x58u);
    expect_u32("ce push18 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push18 seq", header.sequence, 104u);
    expect_u32("ce push18 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH18_H_MEMORY);
    expect_u32("ce push18 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push18 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    expect_int("ce push18 old handle",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    mem.page_pfn = 0x27fc3cu;
    expect_int("ce push18 seventeenth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3du;
    expect_int("ce push18 sixteenth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3eu;
    expect_int("ce push18 fifteenth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push18 fourteenth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push18 thirteenth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push18 twelfth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push18 eleventh page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push18 tenth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push18 ninth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push18 eighth page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push18 seventh page",
               osvgpu_encode_alloc_ce_push18(msg, sizeof msg, &mem, 104), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push17 fresh page still accepted",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_OK);
    mem.page_pfn = 0x27fc3cu;
    expect_int("ce push17 seventeenth pfn still accepted",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_OK);
    mem.page_pfn = 0x27fc3du;
    expect_int("ce push17 sixteenth pfn still rejected",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push17 still requires its handle",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push18 null", osvgpu_encode_alloc_ce_push18(NULL, sizeof msg, &mem, 104),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push17(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push17",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_OK);
    expect_int("read ce push17", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push17 length", header.length, 0x58u);
    expect_u32("ce push17 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push17 seq", header.sequence, 101u);
    expect_u32("ce push17 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH17_H_MEMORY);
    expect_u32("ce push17 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push17 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    expect_int("ce push17 old handle",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    mem.page_pfn = 0x27fc3du;
    expect_int("ce push17 sixteenth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3eu;
    expect_int("ce push17 fifteenth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push17 fourteenth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push17 thirteenth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push17 twelfth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push17 eleventh page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push17 tenth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push17 ninth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push17 eighth page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push17 seventh page",
               osvgpu_encode_alloc_ce_push17(msg, sizeof msg, &mem, 101), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push16 fresh page still accepted",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_OK);
    mem.page_pfn = 0x27fc3du;
    expect_int("ce push16 sixteenth pfn still accepted",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_OK);
    mem.page_pfn = 0x27fc3eu;
    expect_int("ce push16 fifteenth pfn still rejected",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push16 still requires its handle",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push17 null", osvgpu_encode_alloc_ce_push17(NULL, sizeof msg, &mem, 101),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push16(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push16",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_OK);
    expect_int("read ce push16", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push16 length", header.length, 0x58u);
    expect_u32("ce push16 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push16 seq", header.sequence, 98u);
    expect_u32("ce push16 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH16_H_MEMORY);
    expect_u32("ce push16 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push16 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    expect_int("ce push16 old handle",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    mem.page_pfn = 0x27fc3eu;
    expect_int("ce push16 fifteenth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push16 fourteenth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push16 thirteenth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push16 twelfth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push16 eleventh page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push16 tenth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push16 ninth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push16 eighth page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push16 seventh page",
               osvgpu_encode_alloc_ce_push16(msg, sizeof msg, &mem, 98), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push15 fresh page still accepted",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_OK);
    mem.page_pfn = 0x27fc3eu;
    expect_int("ce push15 fifteenth pfn still accepted",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_OK);
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push15 fourteenth pfn still rejected",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push15 still requires its handle",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push16 null", osvgpu_encode_alloc_ce_push16(NULL, sizeof msg, &mem, 98),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push15(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push15",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_OK);
    expect_int("read ce push15", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push15 length", header.length, 0x58u);
    expect_u32("ce push15 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push15 seq", header.sequence, 95u);
    expect_u32("ce push15 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH15_H_MEMORY);
    expect_u32("ce push15 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push15 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    expect_int("ce push15 old handle",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push15 fourteenth page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push15 thirteenth page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push15 twelfth page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push15 eleventh page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push15 tenth page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push15 ninth page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push15 eighth page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push15 seventh page",
               osvgpu_encode_alloc_ce_push15(msg, sizeof msg, &mem, 95), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push14 fresh page still accepted",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_OK);
    mem.page_pfn = 0x27fc3fu;
    expect_int("ce push14 fourteenth pfn still accepted",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_OK);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push14 thirteenth pfn still rejected",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push14 still requires its handle",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push15 null", osvgpu_encode_alloc_ce_push15(NULL, sizeof msg, &mem, 95),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push14(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push14",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_OK);
    expect_int("read ce push14", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push14 length", header.length, 0x58u);
    expect_u32("ce push14 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push14 seq", header.sequence, 92u);
    expect_u32("ce push14 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH14_H_MEMORY);
    expect_u32("ce push14 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push14 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    expect_int("ce push14 old handle",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push14 thirteenth page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push14 twelfth page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push14 eleventh page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push14 tenth page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push14 ninth page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push14 eighth page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push14 seventh page",
               osvgpu_encode_alloc_ce_push14(msg, sizeof msg, &mem, 92), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push13 fresh page still accepted",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_OK);
    mem.page_pfn = 0x27fc40u;
    expect_int("ce push13 thirteenth pfn still accepted",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_OK);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push13 twelfth page still rejected",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push14 null", osvgpu_encode_alloc_ce_push14(NULL, sizeof msg, &mem, 92),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push13(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push13",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_OK);
    expect_int("read ce push13", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push13 length", header.length, 0x58u);
    expect_u32("ce push13 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push13 seq", header.sequence, 89u);
    expect_u32("ce push13 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH13_H_MEMORY);
    expect_u32("ce push13 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push13 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    expect_int("ce push13 old handle",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push13 twelfth page",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push13 eleventh page",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push13 tenth page",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push13 ninth page",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push13 eighth page",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push13 seventh page",
               osvgpu_encode_alloc_ce_push13(msg, sizeof msg, &mem, 89), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push12 fresh page still accepted",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_OK);
    mem.page_pfn = 0x27fc41u;
    expect_int("ce push12 twelfth pfn still accepted",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_OK);
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push12 eleventh page still rejected",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push13 null", osvgpu_encode_alloc_ce_push13(NULL, sizeof msg, &mem, 89),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push12(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push12",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_OK);
    expect_int("read ce push12", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push12 length", header.length, 0x58u);
    expect_u32("ce push12 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push12 seq", header.sequence, 86u);
    expect_u32("ce push12 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH12_H_MEMORY);
    expect_u32("ce push12 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push12 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    expect_int("ce push12 old handle",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    mem.page_pfn = 0x27fc42u;
    expect_int("ce push12 eleventh page",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push12 tenth page",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push12 ninth page",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push12 eighth page",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push12 seventh page",
               osvgpu_encode_alloc_ce_push12(msg, sizeof msg, &mem, 86), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push11 fresh page still accepted",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_OK);
    mem.page_pfn = 0x1001u;
    expect_int("ce push11 other fresh page still accepted",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_OK);
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push11 tenth page still rejected",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push12 null", osvgpu_encode_alloc_ce_push12(NULL, sizeof msg, &mem, 86),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push11(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push11",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_OK);
    expect_int("read ce push11", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push11 length", header.length, 0x58u);
    expect_u32("ce push11 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push11 seq", header.sequence, 83u);
    expect_u32("ce push11 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH11_H_MEMORY);
    expect_u32("ce push11 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push11 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    expect_int("ce push11 old handle",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push11 tenth page",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push11 ninth page",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push11 eighth page",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push11 seventh page",
               osvgpu_encode_alloc_ce_push11(msg, sizeof msg, &mem, 83), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    mem.page_pfn = 0x27fc43u;
    expect_int("ce push10 tenth page still accepted",
               osvgpu_encode_alloc_ce_push10(msg, sizeof msg, &mem, 80), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push9 ninth page still accepted by push11 test",
               osvgpu_encode_alloc_ce_push9(msg, sizeof msg, &mem, 77), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push8 eighth page still accepted by push11 test",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push11 null", osvgpu_encode_alloc_ce_push11(NULL, sizeof msg, &mem, 83),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push10(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push10",
               osvgpu_encode_alloc_ce_push10(msg, sizeof msg, &mem, 80), OSVGPU_OK);
    expect_int("read ce push10", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push10 length", header.length, 0x58u);
    expect_u32("ce push10 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push10 seq", header.sequence, 80u);
    expect_u32("ce push10 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH10_H_MEMORY);
    expect_u32("ce push10 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push10 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    expect_int("ce push10 old handle",
               osvgpu_encode_alloc_ce_push10(msg, sizeof msg, &mem, 80), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push10 ninth page",
               osvgpu_encode_alloc_ce_push10(msg, sizeof msg, &mem, 80), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push10 eighth page",
               osvgpu_encode_alloc_ce_push10(msg, sizeof msg, &mem, 80), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push10 seventh page",
               osvgpu_encode_alloc_ce_push10(msg, sizeof msg, &mem, 80), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    mem.page_pfn = 0x27fc44u;
    expect_int("ce push9 ninth page still accepted",
               osvgpu_encode_alloc_ce_push9(msg, sizeof msg, &mem, 77), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push8 eighth page still accepted by push10 test",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push10 null", osvgpu_encode_alloc_ce_push10(NULL, sizeof msg, &mem, 80),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push9(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push9",
               osvgpu_encode_alloc_ce_push9(msg, sizeof msg, &mem, 77), OSVGPU_OK);
    expect_int("read ce push9", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push9 length", header.length, 0x58u);
    expect_u32("ce push9 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push9 seq", header.sequence, 77u);
    expect_u32("ce push9 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH9_H_MEMORY);
    expect_u32("ce push9 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push9 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    expect_int("ce push9 old handle",
               osvgpu_encode_alloc_ce_push9(msg, sizeof msg, &mem, 77), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push9 eighth page",
               osvgpu_encode_alloc_ce_push9(msg, sizeof msg, &mem, 77), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push9 seventh page",
               osvgpu_encode_alloc_ce_push9(msg, sizeof msg, &mem, 77), OSVGPU_ERR_RANGE);
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    mem.page_pfn = 0x27fc4du;
    expect_int("ce push8 eighth page still accepted",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push9 null", osvgpu_encode_alloc_ce_push9(NULL, sizeof msg, &mem, 77),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push8(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push8",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_OK);
    expect_int("read ce push8", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push8 length", header.length, 0x58u);
    expect_u32("ce push8 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push8 seq", header.sequence, 74u);
    expect_u32("ce push8 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH8_H_MEMORY);
    expect_u32("ce push8 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push8 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH7_H_MEMORY;
    expect_int("ce push8 old handle",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push8 seventh page",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe32u;
    expect_int("ce push8 sixth page",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe33u;
    expect_int("ce push8 fifth page",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe34u;
    expect_int("ce push8 fourth page",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe35u;
    expect_int("ce push8 third page",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe36u;
    expect_int("ce push8 full page",
               osvgpu_encode_alloc_ce_push8(msg, sizeof msg, &mem, 74), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe31u;
    expect_int("ce push7 still accepts seventh page",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH7_H_MEMORY;
    expect_int("ce push7 seventh page not taken",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    mem.page_pfn = 0x1000u;
    expect_int("ce push8 null", osvgpu_encode_alloc_ce_push8(NULL, sizeof msg, &mem, 74),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push7(void)
{
    uint8_t msg[OSVGPU_ALLOC_MEMORY_WIRE];
    osvgpu_header header;
    osvgpu_alloc_memory mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_memory = OSVGPU_CE_PUSH7_H_MEMORY;
    mem.h_class = OSVGPU_NV01_MEMORY_SYSTEM;
    mem.length = OSVGPU_PAGE_BYTES;
    mem.page_count = 1;
    mem.page_pfn = 0x1000u;
    expect_int("encode ce push7",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_OK);
    expect_int("read ce push7", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push7 length", header.length, 0x58u);
    expect_u32("ce push7 fn", header.function, OSVGPU_FN_ALLOC_MEMORY);
    expect_u32("ce push7 seq", header.sequence, 71u);
    expect_u32("ce push7 handle", *(uint32_t *)(msg + 32 + 0x08), OSVGPU_CE_PUSH7_H_MEMORY);
    expect_u32("ce push7 class", *(uint32_t *)(msg + 32 + 0x0c), 0x3eu);
    expect_u32("ce push7 page", *(uint32_t *)(msg + 0x58), 0x1000u);
    mem.h_memory = OSVGPU_CE_PUSH6_H_MEMORY;
    expect_int("ce push7 old handle",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH7_H_MEMORY;
    mem.page_pfn = 0x27fe32u;
    expect_int("ce push7 sixth page",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe33u;
    expect_int("ce push7 fifth page",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe34u;
    expect_int("ce push7 fourth page",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe35u;
    expect_int("ce push7 third page",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x27fe36u;
    expect_int("ce push7 full page",
               osvgpu_encode_alloc_ce_push7(msg, sizeof msg, &mem, 71), OSVGPU_ERR_RANGE);
    mem.page_pfn = 0x1000u;
    expect_int("ce push7 null", osvgpu_encode_alloc_ce_push7(NULL, sizeof msg, &mem, 71),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push2_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH2_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push2 virt",
               osvgpu_encode_alloc_ce_push2_virt(msg, sizeof msg, &mem, 57), OSVGPU_OK);
    expect_int("read ce push2 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push2 virt length", header.length, 0x80u);
    expect_u32("ce push2 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push2 virt seq", header.sequence, 57u);
    expect_u32("ce push2 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push2 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH2_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_DST2_VIRT_H_MEMORY;
    expect_int("ce push2 virt old handle",
               osvgpu_encode_alloc_ce_push2_virt(msg, sizeof msg, &mem, 57),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push2 virt null",
               osvgpu_encode_alloc_ce_push2_virt(msg, sizeof msg, NULL, 57),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push3_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH3_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push3 virt",
               osvgpu_encode_alloc_ce_push3_virt(msg, sizeof msg, &mem, 60), OSVGPU_OK);
    expect_int("read ce push3 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push3 virt length", header.length, 0x80u);
    expect_u32("ce push3 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push3 virt seq", header.sequence, 60u);
    expect_u32("ce push3 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push3 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH3_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH2_VIRT_H_MEMORY;
    expect_int("ce push3 virt old handle",
               osvgpu_encode_alloc_ce_push3_virt(msg, sizeof msg, &mem, 60),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push3 virt null",
               osvgpu_encode_alloc_ce_push3_virt(msg, sizeof msg, NULL, 60),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push4_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH4_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push4 virt",
               osvgpu_encode_alloc_ce_push4_virt(msg, sizeof msg, &mem, 63), OSVGPU_OK);
    expect_int("read ce push4 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push4 virt length", header.length, 0x80u);
    expect_u32("ce push4 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push4 virt seq", header.sequence, 63u);
    expect_u32("ce push4 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push4 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH4_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH3_VIRT_H_MEMORY;
    expect_int("ce push4 virt old handle",
               osvgpu_encode_alloc_ce_push4_virt(msg, sizeof msg, &mem, 63),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push4 virt null",
               osvgpu_encode_alloc_ce_push4_virt(msg, sizeof msg, NULL, 63),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push5_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH5_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push5 virt",
               osvgpu_encode_alloc_ce_push5_virt(msg, sizeof msg, &mem, 66), OSVGPU_OK);
    expect_int("read ce push5 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push5 virt length", header.length, 0x80u);
    expect_u32("ce push5 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push5 virt seq", header.sequence, 66u);
    expect_u32("ce push5 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push5 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH5_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH4_VIRT_H_MEMORY;
    expect_int("ce push5 virt old handle",
               osvgpu_encode_alloc_ce_push5_virt(msg, sizeof msg, &mem, 66),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push5 virt null",
               osvgpu_encode_alloc_ce_push5_virt(msg, sizeof msg, NULL, 66),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push6_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH6_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push6 virt",
               osvgpu_encode_alloc_ce_push6_virt(msg, sizeof msg, &mem, 69), OSVGPU_OK);
    expect_int("read ce push6 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push6 virt length", header.length, 0x80u);
    expect_u32("ce push6 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push6 virt seq", header.sequence, 69u);
    expect_u32("ce push6 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push6 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH6_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH5_VIRT_H_MEMORY;
    expect_int("ce push6 virt old handle",
               osvgpu_encode_alloc_ce_push6_virt(msg, sizeof msg, &mem, 69),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push6 virt null",
               osvgpu_encode_alloc_ce_push6_virt(msg, sizeof msg, NULL, 69),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push19_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH19_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push19 virt",
               osvgpu_encode_alloc_ce_push19_virt(msg, sizeof msg, &mem, 108), OSVGPU_OK);
    expect_int("read ce push19 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push19 virt length", header.length, 0x80u);
    expect_u32("ce push19 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push19 virt seq", header.sequence, 108u);
    expect_u32("ce push19 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push19 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH19_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    expect_int("ce push19 virt old handle",
               osvgpu_encode_alloc_ce_push19_virt(msg, sizeof msg, &mem, 108),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH19_VIRT_H_MEMORY;
    expect_int("ce push18 virt still requires its handle",
               osvgpu_encode_alloc_ce_push18_virt(msg, sizeof msg, &mem, 105),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    expect_int("ce push18 virt still accepted",
               osvgpu_encode_alloc_ce_push18_virt(msg, sizeof msg, &mem, 105), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH19_VIRT_H_MEMORY;
    expect_int("ce push19 virt null",
               osvgpu_encode_alloc_ce_push19_virt(NULL, sizeof msg, &mem, 108),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push18_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push18 virt",
               osvgpu_encode_alloc_ce_push18_virt(msg, sizeof msg, &mem, 105), OSVGPU_OK);
    expect_int("read ce push18 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push18 virt length", header.length, 0x80u);
    expect_u32("ce push18 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push18 virt seq", header.sequence, 105u);
    expect_u32("ce push18 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push18 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH18_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    expect_int("ce push18 virt old handle",
               osvgpu_encode_alloc_ce_push18_virt(msg, sizeof msg, &mem, 105),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    expect_int("ce push17 virt still requires its handle",
               osvgpu_encode_alloc_ce_push17_virt(msg, sizeof msg, &mem, 102),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    expect_int("ce push17 virt still accepted",
               osvgpu_encode_alloc_ce_push17_virt(msg, sizeof msg, &mem, 102), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    expect_int("ce push18 virt null",
               osvgpu_encode_alloc_ce_push18_virt(msg, sizeof msg, NULL, 105),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push17_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push17 virt",
               osvgpu_encode_alloc_ce_push17_virt(msg, sizeof msg, &mem, 102), OSVGPU_OK);
    expect_int("read ce push17 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push17 virt length", header.length, 0x80u);
    expect_u32("ce push17 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push17 virt seq", header.sequence, 102u);
    expect_u32("ce push17 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push17 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH17_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    expect_int("ce push17 virt old handle",
               osvgpu_encode_alloc_ce_push17_virt(msg, sizeof msg, &mem, 102),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    expect_int("ce push16 virt still requires its handle",
               osvgpu_encode_alloc_ce_push16_virt(msg, sizeof msg, &mem, 99),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    expect_int("ce push16 virt still accepted",
               osvgpu_encode_alloc_ce_push16_virt(msg, sizeof msg, &mem, 99), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    expect_int("ce push17 virt null",
               osvgpu_encode_alloc_ce_push17_virt(msg, sizeof msg, NULL, 102),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push16_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push16 virt",
               osvgpu_encode_alloc_ce_push16_virt(msg, sizeof msg, &mem, 99), OSVGPU_OK);
    expect_int("read ce push16 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push16 virt length", header.length, 0x80u);
    expect_u32("ce push16 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push16 virt seq", header.sequence, 99u);
    expect_u32("ce push16 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push16 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH16_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    expect_int("ce push16 virt old handle",
               osvgpu_encode_alloc_ce_push16_virt(msg, sizeof msg, &mem, 99),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    expect_int("ce push15 virt still requires its handle",
               osvgpu_encode_alloc_ce_push15_virt(msg, sizeof msg, &mem, 96),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    expect_int("ce push15 virt still accepted",
               osvgpu_encode_alloc_ce_push15_virt(msg, sizeof msg, &mem, 96), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    expect_int("ce push16 virt null",
               osvgpu_encode_alloc_ce_push16_virt(msg, sizeof msg, NULL, 99),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push15_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push15 virt",
               osvgpu_encode_alloc_ce_push15_virt(msg, sizeof msg, &mem, 96), OSVGPU_OK);
    expect_int("read ce push15 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push15 virt length", header.length, 0x80u);
    expect_u32("ce push15 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push15 virt seq", header.sequence, 96u);
    expect_u32("ce push15 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push15 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH15_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH14_VIRT_H_MEMORY;
    expect_int("ce push15 virt old handle",
               osvgpu_encode_alloc_ce_push15_virt(msg, sizeof msg, &mem, 96),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    expect_int("ce push14 virt still requires its handle",
               osvgpu_encode_alloc_ce_push14_virt(msg, sizeof msg, &mem, 93),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH14_VIRT_H_MEMORY;
    expect_int("ce push14 virt still accepted",
               osvgpu_encode_alloc_ce_push14_virt(msg, sizeof msg, &mem, 93), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    expect_int("ce push15 virt null",
               osvgpu_encode_alloc_ce_push15_virt(msg, sizeof msg, NULL, 96),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push14_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH14_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push14 virt",
               osvgpu_encode_alloc_ce_push14_virt(msg, sizeof msg, &mem, 93), OSVGPU_OK);
    expect_int("read ce push14 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push14 virt length", header.length, 0x80u);
    expect_u32("ce push14 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push14 virt seq", header.sequence, 93u);
    expect_u32("ce push14 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push14 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH14_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH13_VIRT_H_MEMORY;
    expect_int("ce push14 virt old handle",
               osvgpu_encode_alloc_ce_push14_virt(msg, sizeof msg, &mem, 93),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH13_VIRT_H_MEMORY;
    expect_int("ce push13 virt still accepted",
               osvgpu_encode_alloc_ce_push13_virt(msg, sizeof msg, &mem, 90), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH14_VIRT_H_MEMORY;
    expect_int("ce push14 virt null",
               osvgpu_encode_alloc_ce_push14_virt(msg, sizeof msg, NULL, 93),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push13_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH13_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push13 virt",
               osvgpu_encode_alloc_ce_push13_virt(msg, sizeof msg, &mem, 90), OSVGPU_OK);
    expect_int("read ce push13 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push13 virt length", header.length, 0x80u);
    expect_u32("ce push13 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push13 virt seq", header.sequence, 90u);
    expect_u32("ce push13 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push13 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH13_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH12_VIRT_H_MEMORY;
    expect_int("ce push13 virt old handle",
               osvgpu_encode_alloc_ce_push13_virt(msg, sizeof msg, &mem, 90),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH12_VIRT_H_MEMORY;
    expect_int("ce push12 virt still accepted",
               osvgpu_encode_alloc_ce_push12_virt(msg, sizeof msg, &mem, 87), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH13_VIRT_H_MEMORY;
    expect_int("ce push13 virt null",
               osvgpu_encode_alloc_ce_push13_virt(msg, sizeof msg, NULL, 90),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push12_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH12_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push12 virt",
               osvgpu_encode_alloc_ce_push12_virt(msg, sizeof msg, &mem, 87), OSVGPU_OK);
    expect_int("read ce push12 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push12 virt length", header.length, 0x80u);
    expect_u32("ce push12 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push12 virt seq", header.sequence, 87u);
    expect_u32("ce push12 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push12 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH12_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH11_VIRT_H_MEMORY;
    expect_int("ce push12 virt old handle",
               osvgpu_encode_alloc_ce_push12_virt(msg, sizeof msg, &mem, 87),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH11_VIRT_H_MEMORY;
    expect_int("ce push11 virt still accepted",
               osvgpu_encode_alloc_ce_push11_virt(msg, sizeof msg, &mem, 84), OSVGPU_OK);
    mem.h_memory = OSVGPU_CE_PUSH12_VIRT_H_MEMORY;
    expect_int("ce push12 virt null",
               osvgpu_encode_alloc_ce_push12_virt(msg, sizeof msg, NULL, 87),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push11_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH11_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push11 virt",
               osvgpu_encode_alloc_ce_push11_virt(msg, sizeof msg, &mem, 84), OSVGPU_OK);
    expect_int("read ce push11 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push11 virt length", header.length, 0x80u);
    expect_u32("ce push11 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push11 virt seq", header.sequence, 84u);
    expect_u32("ce push11 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push11 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH11_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH10_VIRT_H_MEMORY;
    expect_int("ce push11 virt old handle",
               osvgpu_encode_alloc_ce_push11_virt(msg, sizeof msg, &mem, 84),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH11_VIRT_H_MEMORY;
    expect_int("ce push11 virt null",
               osvgpu_encode_alloc_ce_push11_virt(msg, sizeof msg, NULL, 84),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push10_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH10_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push10 virt",
               osvgpu_encode_alloc_ce_push10_virt(msg, sizeof msg, &mem, 81), OSVGPU_OK);
    expect_int("read ce push10 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push10 virt length", header.length, 0x80u);
    expect_u32("ce push10 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push10 virt seq", header.sequence, 81u);
    expect_u32("ce push10 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push10 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH10_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH9_VIRT_H_MEMORY;
    expect_int("ce push10 virt old handle",
               osvgpu_encode_alloc_ce_push10_virt(msg, sizeof msg, &mem, 81),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH10_VIRT_H_MEMORY;
    expect_int("ce push10 virt null",
               osvgpu_encode_alloc_ce_push10_virt(msg, sizeof msg, NULL, 81),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push9_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH9_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push9 virt",
               osvgpu_encode_alloc_ce_push9_virt(msg, sizeof msg, &mem, 78), OSVGPU_OK);
    expect_int("read ce push9 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push9 virt length", header.length, 0x80u);
    expect_u32("ce push9 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push9 virt seq", header.sequence, 78u);
    expect_u32("ce push9 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push9 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH9_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH8_VIRT_H_MEMORY;
    expect_int("ce push9 virt old handle",
               osvgpu_encode_alloc_ce_push9_virt(msg, sizeof msg, &mem, 78),
               OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_CE_PUSH9_VIRT_H_MEMORY;
    expect_int("ce push9 virt null",
               osvgpu_encode_alloc_ce_push9_virt(msg, sizeof msg, NULL, 78),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push8_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH8_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push8 virt",
               osvgpu_encode_alloc_ce_push8_virt(msg, sizeof msg, &mem, 75), OSVGPU_OK);
    expect_int("read ce push8 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push8 virt length", header.length, 0x80u);
    expect_u32("ce push8 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push8 virt seq", header.sequence, 75u);
    expect_u32("ce push8 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push8 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH8_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH7_VIRT_H_MEMORY;
    expect_int("ce push8 virt old handle",
               osvgpu_encode_alloc_ce_push8_virt(msg, sizeof msg, &mem, 75),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push8 virt null",
               osvgpu_encode_alloc_ce_push8_virt(msg, sizeof msg, NULL, 75),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push7_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH7_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push7 virt",
               osvgpu_encode_alloc_ce_push7_virt(msg, sizeof msg, &mem, 72), OSVGPU_OK);
    expect_int("read ce push7 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push7 virt length", header.length, 0x80u);
    expect_u32("ce push7 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push7 virt seq", header.sequence, 72u);
    expect_u32("ce push7 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push7 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH7_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH6_VIRT_H_MEMORY;
    expect_int("ce push7 virt old handle",
               osvgpu_encode_alloc_ce_push7_virt(msg, sizeof msg, &mem, 72),
               OSVGPU_ERR_FORMAT);
    expect_int("ce push7 virt null",
               osvgpu_encode_alloc_ce_push7_virt(msg, sizeof msg, NULL, 72),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_dst2_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_DST2_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce dst2 virt",
               osvgpu_encode_alloc_ce_dst2_virt(msg, sizeof msg, &mem, 54), OSVGPU_OK);
    expect_int("read ce dst2 virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce dst2 virt length", header.length, 0x80u);
    expect_u32("ce dst2 virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce dst2 virt seq", header.sequence, 54u);
    expect_u32("ce dst2 virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce dst2 virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_DST2_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_DST_VIRT_H_MEMORY;
    expect_int("ce dst2 virt old handle",
               osvgpu_encode_alloc_ce_dst2_virt(msg, sizeof msg, &mem, 54),
               OSVGPU_ERR_FORMAT);
    expect_int("ce dst2 virt null",
               osvgpu_encode_alloc_ce_dst2_virt(msg, sizeof msg, NULL, 54),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_dst_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_DST_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce dst virt",
               osvgpu_encode_alloc_ce_dst_virt(msg, sizeof msg, &mem, 51), OSVGPU_OK);
    expect_int("read ce dst virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce dst virt length", header.length, 0x80u);
    expect_u32("ce dst virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce dst virt seq", header.sequence, 51u);
    expect_u32("ce dst virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce dst virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_DST_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_PUSH_VIRT_H_MEMORY;
    expect_int("ce dst virt push handle",
               osvgpu_encode_alloc_ce_dst_virt(msg, sizeof msg, &mem, 51), OSVGPU_ERR_FORMAT);
    expect_int("ce dst virt null",
               osvgpu_encode_alloc_ce_dst_virt(msg, sizeof msg, NULL, 51),
               OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_push_virt(void)
{
    uint8_t msg[OSVGPU_VIRTMEM_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_virtmem mem;

    memset(&mem, 0, sizeof mem);
    mem.h_client = 0xc1d00001u;
    mem.h_device = 0xc1d10001u;
    mem.h_vaspace = OSVGPU_VAS_H_OBJECT;
    mem.h_memory = OSVGPU_CE_PUSH_VIRT_H_MEMORY;
    mem.flags = OSVGPU_VIRT_FLAGS;
    mem.attr = OSVGPU_VIRT_ATTR;
    mem.size = OSVGPU_VIRT_SIZE;
    expect_int("encode ce push virt",
               osvgpu_encode_alloc_ce_push_virt(msg, sizeof msg, &mem, 47), OSVGPU_OK);
    expect_int("read ce push virt", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push virt length", header.length, 0x80u);
    expect_u32("ce push virt fn", header.function, OSVGPU_FN_ALLOC_VIRTMEM);
    expect_u32("ce push virt seq", header.sequence, 47u);
    expect_u32("ce push virt vas", *(uint32_t *)(msg + 32 + 8), OSVGPU_VAS_H_OBJECT);
    expect_u32("ce push virt memory", *(uint32_t *)(msg + 32 + 0x0c),
               OSVGPU_CE_PUSH_VIRT_H_MEMORY);
    mem.h_memory = OSVGPU_CE_VIRT_H_MEMORY;
    expect_int("ce push virt gpfifo handle",
               osvgpu_encode_alloc_ce_push_virt(msg, sizeof msg, &mem, 47), OSVGPU_ERR_FORMAT);
    mem.h_memory = OSVGPU_PUSH_VIRT_H_MEMORY;
    expect_int("ce push virt graphics handle",
               osvgpu_encode_alloc_ce_push_virt(msg, sizeof msg, &mem, 47), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH_GPU_OFFSET;
    expect_int("encode ce push map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 48), OSVGPU_OK);
    expect_int("read ce push map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push map seq", header.sequence, 48u);
    expect_u32("ce push map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH_VIRT_H_MEMORY);
    expect_u32("ce push map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH_H_MEMORY);
    expect_u32("ce push map lo", *(uint32_t *)(msg + 32 + 0x28), 0x000c0000u);
    expect_u32("ce push map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_GPFIFO_GPU_OFFSET;
    expect_int("ce push map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 48), OSVGPU_ERR_FORMAT);
    map.dma_offset = OSVGPU_CE_PUSH_GPU_OFFSET;
    map.h_dma = OSVGPU_CE_VIRT_H_MEMORY;
    expect_int("ce push map gpfifo dma",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 48), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_dst(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_DST_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_DST_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_DST_GPU_OFFSET;
    expect_int("encode ce dst map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 52), OSVGPU_OK);
    expect_int("read ce dst map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce dst map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce dst map seq", header.sequence, 52u);
    expect_u32("ce dst map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_DST_VIRT_H_MEMORY);
    expect_u32("ce dst map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_DST_H_MEMORY);
    expect_u32("ce dst map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00100000u);
    expect_u32("ce dst map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = 0x100040000ull;
    expect_int("encode ce dst map returned VA",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 52), OSVGPU_OK);
    expect_u32("ce dst map returned VA lo", *(uint32_t *)(msg + 32 + 0x28),
               0x00040000u);
    expect_u32("ce dst map returned VA hi", *(uint32_t *)(msg + 32 + 0x2c),
               1u);
    map.dma_offset = 0x100040001ull;
    expect_int("ce dst map unaligned returned VA",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 52),
               OSVGPU_ERR_FORMAT);
    map.dma_offset = 0;
    expect_int("ce dst map zero offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 52), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_dst2(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_DST2_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_DST2_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_DST2_GPU_OFFSET;
    expect_int("encode ce dst2 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 55), OSVGPU_OK);
    expect_int("read ce dst2 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce dst2 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce dst2 map seq", header.sequence, 55u);
    expect_u32("ce dst2 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_DST2_VIRT_H_MEMORY);
    expect_u32("ce dst2 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_DST2_H_MEMORY);
    expect_u32("ce dst2 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00140000u);
    expect_u32("ce dst2 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_DST_GPU_OFFSET;
    expect_int("ce dst2 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 55), OSVGPU_ERR_FORMAT);
    map.dma_offset = OSVGPU_CE_DST2_GPU_OFFSET;
    map.h_dma = OSVGPU_CE_DST_VIRT_H_MEMORY;
    expect_int("ce dst2 map old dma",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 55), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push2(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH2_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH2_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH2_GPU_OFFSET;
    expect_int("encode ce push2 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 58), OSVGPU_OK);
    expect_int("read ce push2 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push2 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push2 map seq", header.sequence, 58u);
    expect_u32("ce push2 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH2_VIRT_H_MEMORY);
    expect_u32("ce push2 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH2_H_MEMORY);
    expect_u32("ce push2 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00180000u);
    expect_u32("ce push2 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_DST2_GPU_OFFSET;
    expect_int("ce push2 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 58), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push3(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH3_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH3_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH3_GPU_OFFSET;
    expect_int("encode ce push3 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 61), OSVGPU_OK);
    expect_int("read ce push3 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push3 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push3 map seq", header.sequence, 61u);
    expect_u32("ce push3 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH3_VIRT_H_MEMORY);
    expect_u32("ce push3 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH3_H_MEMORY);
    expect_u32("ce push3 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x001c0000u);
    expect_u32("ce push3 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH2_GPU_OFFSET;
    expect_int("ce push3 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 61), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push4(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH4_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH4_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH4_GPU_OFFSET;
    expect_int("encode ce push4 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 64), OSVGPU_OK);
    expect_int("read ce push4 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push4 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push4 map seq", header.sequence, 64u);
    expect_u32("ce push4 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH4_VIRT_H_MEMORY);
    expect_u32("ce push4 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH4_H_MEMORY);
    expect_u32("ce push4 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00200000u);
    expect_u32("ce push4 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH3_GPU_OFFSET;
    expect_int("ce push4 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 64), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push5(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH5_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH5_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH5_GPU_OFFSET;
    expect_int("encode ce push5 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 67), OSVGPU_OK);
    expect_int("read ce push5 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push5 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push5 map seq", header.sequence, 67u);
    expect_u32("ce push5 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH5_VIRT_H_MEMORY);
    expect_u32("ce push5 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH5_H_MEMORY);
    expect_u32("ce push5 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00240000u);
    expect_u32("ce push5 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH4_GPU_OFFSET;
    expect_int("ce push5 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 67), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push6(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH6_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH6_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH6_GPU_OFFSET;
    expect_int("encode ce push6 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 70), OSVGPU_OK);
    expect_int("read ce push6 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push6 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push6 map seq", header.sequence, 70u);
    expect_u32("ce push6 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH6_VIRT_H_MEMORY);
    expect_u32("ce push6 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH6_H_MEMORY);
    expect_u32("ce push6 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00380000u);
    expect_u32("ce push6 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH5_GPU_OFFSET;
    expect_int("ce push6 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 70), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push19(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH19_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH19_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH19_GPU_OFFSET;
    expect_int("encode ce push19 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 109), OSVGPU_OK);
    expect_int("read ce push19 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push19 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push19 map seq", header.sequence, 109u);
    expect_u32("ce push19 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH19_VIRT_H_MEMORY);
    expect_u32("ce push19 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH19_H_MEMORY);
    expect_u32("ce push19 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x006c0000u);
    expect_u32("ce push19 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH18_GPU_OFFSET;
    expect_int("ce push19 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 109), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH18_GPU_OFFSET;
    expect_int("ce push18 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 106), OSVGPU_OK);
}

static void test_map_ce_push18(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH18_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH18_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH18_GPU_OFFSET;
    expect_int("encode ce push18 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 106), OSVGPU_OK);
    expect_int("read ce push18 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push18 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push18 map seq", header.sequence, 106u);
    expect_u32("ce push18 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH18_VIRT_H_MEMORY);
    expect_u32("ce push18 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH18_H_MEMORY);
    expect_u32("ce push18 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00680000u);
    expect_u32("ce push18 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH17_GPU_OFFSET;
    expect_int("ce push18 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 106), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH17_GPU_OFFSET;
    expect_int("ce push17 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 103), OSVGPU_OK);
}

static void test_map_ce_push17(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH17_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH17_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH17_GPU_OFFSET;
    expect_int("encode ce push17 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 103), OSVGPU_OK);
    expect_int("read ce push17 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push17 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push17 map seq", header.sequence, 103u);
    expect_u32("ce push17 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH17_VIRT_H_MEMORY);
    expect_u32("ce push17 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH17_H_MEMORY);
    expect_u32("ce push17 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00640000u);
    expect_u32("ce push17 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH16_GPU_OFFSET;
    expect_int("ce push17 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 103), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH16_GPU_OFFSET;
    expect_int("ce push16 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 100), OSVGPU_OK);
}

static void test_map_ce_push16(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH16_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH16_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH16_GPU_OFFSET;
    expect_int("encode ce push16 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 100), OSVGPU_OK);
    expect_int("read ce push16 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push16 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push16 map seq", header.sequence, 100u);
    expect_u32("ce push16 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH16_VIRT_H_MEMORY);
    expect_u32("ce push16 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH16_H_MEMORY);
    expect_u32("ce push16 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00600000u);
    expect_u32("ce push16 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH15_GPU_OFFSET;
    expect_int("ce push16 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 100), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH15_GPU_OFFSET;
    expect_int("ce push15 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 97), OSVGPU_OK);
}

static void test_map_ce_push15(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH15_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH15_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH15_GPU_OFFSET;
    expect_int("encode ce push15 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 97), OSVGPU_OK);
    expect_int("read ce push15 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push15 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push15 map seq", header.sequence, 97u);
    expect_u32("ce push15 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH15_VIRT_H_MEMORY);
    expect_u32("ce push15 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH15_H_MEMORY);
    expect_u32("ce push15 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x005c0000u);
    expect_u32("ce push15 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH14_GPU_OFFSET;
    expect_int("ce push15 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 97), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH14_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH14_GPU_OFFSET;
    expect_int("ce push14 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 94), OSVGPU_OK);
}

static void test_map_ce_push14(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH14_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH14_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH14_GPU_OFFSET;
    expect_int("encode ce push14 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 94), OSVGPU_OK);
    expect_int("read ce push14 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push14 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push14 map seq", header.sequence, 94u);
    expect_u32("ce push14 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH14_VIRT_H_MEMORY);
    expect_u32("ce push14 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH14_H_MEMORY);
    expect_u32("ce push14 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00580000u);
    expect_u32("ce push14 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH13_GPU_OFFSET;
    expect_int("ce push14 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 94), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH13_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH13_GPU_OFFSET;
    expect_int("ce push13 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 91), OSVGPU_OK);
}

static void test_map_ce_push13(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH13_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH13_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH13_GPU_OFFSET;
    expect_int("encode ce push13 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 91), OSVGPU_OK);
    expect_int("read ce push13 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push13 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push13 map seq", header.sequence, 91u);
    expect_u32("ce push13 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH13_VIRT_H_MEMORY);
    expect_u32("ce push13 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH13_H_MEMORY);
    expect_u32("ce push13 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00540000u);
    expect_u32("ce push13 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH12_GPU_OFFSET;
    expect_int("ce push13 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 91), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH12_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH12_GPU_OFFSET;
    expect_int("ce push12 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 88), OSVGPU_OK);
}

static void test_map_ce_push12(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH12_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH12_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH12_GPU_OFFSET;
    expect_int("encode ce push12 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 88), OSVGPU_OK);
    expect_int("read ce push12 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push12 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push12 map seq", header.sequence, 88u);
    expect_u32("ce push12 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH12_VIRT_H_MEMORY);
    expect_u32("ce push12 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH12_H_MEMORY);
    expect_u32("ce push12 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00500000u);
    expect_u32("ce push12 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH11_GPU_OFFSET;
    expect_int("ce push12 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 88), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH11_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH11_GPU_OFFSET;
    expect_int("ce push11 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 85), OSVGPU_OK);
}

static void test_map_ce_push11(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH11_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH11_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH11_GPU_OFFSET;
    expect_int("encode ce push11 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 85), OSVGPU_OK);
    expect_int("read ce push11 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push11 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push11 map seq", header.sequence, 85u);
    expect_u32("ce push11 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH11_VIRT_H_MEMORY);
    expect_u32("ce push11 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH11_H_MEMORY);
    expect_u32("ce push11 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x004c0000u);
    expect_u32("ce push11 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH10_GPU_OFFSET;
    expect_int("ce push11 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 85), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH10_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH10_GPU_OFFSET;
    expect_int("ce push10 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 82), OSVGPU_OK);
}

static void test_map_ce_push10(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH10_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH10_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH10_GPU_OFFSET;
    expect_int("encode ce push10 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 82), OSVGPU_OK);
    expect_int("read ce push10 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push10 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push10 map seq", header.sequence, 82u);
    expect_u32("ce push10 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH10_VIRT_H_MEMORY);
    expect_u32("ce push10 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH10_H_MEMORY);
    expect_u32("ce push10 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00480000u);
    expect_u32("ce push10 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH9_GPU_OFFSET;
    expect_int("ce push10 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 82), OSVGPU_ERR_FORMAT);
    map.h_dma = OSVGPU_CE_PUSH9_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    map.dma_offset = OSVGPU_CE_PUSH9_GPU_OFFSET;
    expect_int("ce push9 map still accepted",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 79), OSVGPU_OK);
}

static void test_map_ce_push9(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH9_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH9_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH9_GPU_OFFSET;
    expect_int("encode ce push9 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 79), OSVGPU_OK);
    expect_int("read ce push9 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push9 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push9 map seq", header.sequence, 79u);
    expect_u32("ce push9 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH9_VIRT_H_MEMORY);
    expect_u32("ce push9 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH9_H_MEMORY);
    expect_u32("ce push9 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00440000u);
    expect_u32("ce push9 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH8_GPU_OFFSET;
    expect_int("ce push9 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 79), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push8(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH8_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH8_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH8_GPU_OFFSET;
    expect_int("encode ce push8 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 76), OSVGPU_OK);
    expect_int("read ce push8 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push8 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push8 map seq", header.sequence, 76u);
    expect_u32("ce push8 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH8_VIRT_H_MEMORY);
    expect_u32("ce push8 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH8_H_MEMORY);
    expect_u32("ce push8 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x00400000u);
    expect_u32("ce push8 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH7_GPU_OFFSET;
    expect_int("ce push8 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 76), OSVGPU_ERR_FORMAT);
}

static void test_map_ce_push7(void)
{
    uint8_t msg[OSVGPU_MAP_DMA_MESSAGE];
    osvgpu_header header;
    osvgpu_map_dma map;

    memset(&map, 0, sizeof map);
    map.h_client = 0xc1d00001u;
    map.h_device = 0xc1d10001u;
    map.h_dma = OSVGPU_CE_PUSH7_VIRT_H_MEMORY;
    map.h_memory = OSVGPU_CE_PUSH7_H_MEMORY;
    map.offset = 0;
    map.length = OSVGPU_MAP_DMA_LENGTH;
    map.flags = OSVGPU_MAP_DMA_FLAGS;
    map.dma_offset = OSVGPU_CE_PUSH7_GPU_OFFSET;
    expect_int("encode ce push7 map",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 73), OSVGPU_OK);
    expect_int("read ce push7 map", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce push7 map fn", header.function, OSVGPU_FN_MAP_MEMORY_DMA);
    expect_u32("ce push7 map seq", header.sequence, 73u);
    expect_u32("ce push7 map dma", *(uint32_t *)(msg + 32 + 8), OSVGPU_CE_PUSH7_VIRT_H_MEMORY);
    expect_u32("ce push7 map mem", *(uint32_t *)(msg + 32 + 0x0c), OSVGPU_CE_PUSH7_H_MEMORY);
    expect_u32("ce push7 map lo", *(uint32_t *)(msg + 32 + 0x28), 0x003c0000u);
    expect_u32("ce push7 map hi", *(uint32_t *)(msg + 32 + 0x2c), 1u);
    map.dma_offset = OSVGPU_CE_PUSH6_GPU_OFFSET;
    expect_int("ce push7 map old offset",
               osvgpu_encode_map_dma(msg, sizeof msg, &map, 73), OSVGPU_ERR_FORMAT);
}

static void test_alloc_ce_copy(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_ce ce;

    memset(&ce, 0, sizeof ce);
    ce.h_client = 0xc1d00001u;
    ce.h_parent = OSVGPU_CE_CHANNEL_H_OBJECT;
    ce.h_object = OSVGPU_CE_COPY_H_OBJECT;
    ce.h_class = OSVGPU_AMPERE_DMA_COPY_B;
    ce.version = OSVGPU_CE_COPY_VERSION;
    ce.engine_instance = OSVGPU_CE_COPY_ENGINE;
    expect_int("encode ce copy", osvgpu_encode_alloc_ce(msg, sizeof msg, &ce, 49), OSVGPU_OK);
    expect_int("read ce copy", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce copy length", header.length, 0x70u);
    expect_u32("ce copy fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("ce copy seq", header.sequence, 49u);
    expect_u32("ce copy client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("ce copy parent", *(uint32_t *)(msg + 36), OSVGPU_CE_CHANNEL_H_OBJECT);
    expect_u32("ce copy object", *(uint32_t *)(msg + 40), OSVGPU_CE_COPY_H_OBJECT);
    expect_u32("ce copy class", *(uint32_t *)(msg + 44), 0xc7b5u);
    expect_u32("ce copy plen", *(uint32_t *)(msg + 48), 8u);
    expect_u32("ce copy version", *(uint32_t *)(msg + 56), 0u);
    expect_u32("ce copy engine", *(uint32_t *)(msg + 60), 0u);
    ce.h_parent = OSVGPU_CHANNEL_H_OBJECT;
    expect_int("ce copy graphics parent",
               osvgpu_encode_alloc_ce(msg, sizeof msg, &ce, 49), OSVGPU_ERR_FORMAT);
    ce.h_parent = OSVGPU_CE_CHANNEL_H_OBJECT;
    ce.h_class = OSVGPU_ADA_A;
    expect_int("ce copy ada class",
               osvgpu_encode_alloc_ce(msg, sizeof msg, &ce, 49), OSVGPU_ERR_FORMAT);
    ce.h_class = OSVGPU_AMPERE_DMA_COPY_B;
    ce.version = 1u;
    expect_int("ce copy version 1",
               osvgpu_encode_alloc_ce(msg, sizeof msg, &ce, 49), OSVGPU_ERR_FORMAT);
    ce.version = OSVGPU_CE_COPY_VERSION;
    ce.engine_instance = 1u;
    expect_int("ce copy engine 1",
               osvgpu_encode_alloc_ce(msg, sizeof msg, &ce, 49), OSVGPU_ERR_FORMAT);
}

static void test_ce_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce sema", osvgpu_encode_ce_sema(push, gp), OSVGPU_OK);
    expect_u32("ce sema hdr", push[0], 0x20040004u);
    expect_u32("ce sema a", push[1], 0x00000001u);
    expect_u32("ce sema b", push[2], 0x000c0100u);
    expect_u32("ce sema c", push[3], 0x53515541u);
    expect_u32("ce sema d", push[4], 0x01100002u);
    expect_u32("ce gp0", gp[0], 0x000c0000u);
    expect_u32("ce gp1", gp[1], 0x00001401u);
    expect_u32("ce sema cpu", OSVGPU_CE_SEMA_CPU, 0x100u);
    expect_u32("ce sema put", OSVGPU_CE_GPPUT, 1u);
    expect_int("ce sema null", osvgpu_encode_ce_sema(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma", osvgpu_encode_ce_dma(push, gp), OSVGPU_OK);
    expect_u32("ce dma set hdr", push[0], 0x20018000u);
    expect_u32("ce dma set data", push[1], 0x0000c7b5u);
    expect_u32("ce dma off hdr", push[2], 0x20088100u);
    expect_u32("ce dma in hi", push[3], 1u);
    expect_u32("ce dma in lo", push[4], 0x000c0100u);
    expect_u32("ce dma out hi", push[5], 1u);
    expect_u32("ce dma out lo", push[6], 0x000c0200u);
    expect_u32("ce dma pitch in", push[7], 4u);
    expect_u32("ce dma pitch out", push[8], 4u);
    expect_u32("ce dma length", push[9], 4u);
    expect_u32("ce dma lines", push[10], 1u);
    expect_u32("ce dma launch hdr", push[11], 0x200180c0u);
    expect_u32("ce dma launch", push[12], 0x00000185u);
    expect_u32("ce dma sema hdr", push[13], 0x20040004u);
    expect_u32("ce dma sema b", push[15], 0x000c0300u);
    expect_u32("ce dma sema c", push[16], 0x53515542u);
    expect_u32("ce dma sema d", push[17], 0x01100002u);
    expect_u32("ce dma gp0", gp[0], 0x000c0040u);
    expect_u32("ce dma gp1", gp[1], 0x00004801u);
    expect_u32("ce dma off", OSVGPU_CE_DMA_OFF, 0x40u);
    expect_u32("ce dma dst", OSVGPU_CE_DMA_DST_CPU, 0x200u);
    expect_u32("ce dma put", OSVGPU_CE_DMA_GPPUT, 2u);
    expect_int("ce dma null", osvgpu_encode_ce_dma(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma2(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma2", osvgpu_encode_ce_dma2(push, gp), OSVGPU_OK);
    expect_u32("ce dma2 set", push[0], 0x20018000u);
    expect_u32("ce dma2 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma2 in", push[4], 0x000c0200u);
    expect_u32("ce dma2 out", push[6], 0x000c0380u);
    expect_u32("ce dma2 launch", push[12], 0x00000185u);
    expect_u32("ce dma2 sema b", push[15], 0x000c0180u);
    expect_u32("ce dma2 sema c", push[16], 0x53515543u);
    expect_u32("ce dma2 gp0", gp[0], 0x000c0088u);
    expect_u32("ce dma2 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma2 off", OSVGPU_CE_DMA2_OFF, 0x88u);
    expect_u32("ce dma2 dst", OSVGPU_CE_DMA2_DST_CPU, 0x380u);
    expect_u32("ce dma2 put", OSVGPU_CE_DMA2_GPPUT, 3u);
    expect_int("ce dma2 null", osvgpu_encode_ce_dma2(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma3(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma3", osvgpu_encode_ce_dma3(push, gp), OSVGPU_OK);
    expect_u32("ce dma3 set", push[0], 0x20018000u);
    expect_u32("ce dma3 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma3 in", push[4], 0x000c0200u);
    expect_u32("ce dma3 out", push[6], 0x00100000u);
    expect_u32("ce dma3 launch", push[12], 0x00000185u);
    expect_u32("ce dma3 sema b", push[15], 0x000c0480u);
    expect_u32("ce dma3 sema c", push[16], 0x53515544u);
    expect_u32("ce dma3 gp0", gp[0], 0x000c0400u);
    expect_u32("ce dma3 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma3 off", OSVGPU_CE_DMA3_OFF, 0x400u);
    expect_u32("ce dma3 put", OSVGPU_CE_DMA3_GPPUT, 4u);
    expect_int("ce dma3 null", osvgpu_encode_ce_dma3(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma4(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma4", osvgpu_encode_ce_dma4(push, gp), OSVGPU_OK);
    expect_u32("ce dma4 set", push[0], 0x20018000u);
    expect_u32("ce dma4 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma4 in", push[4], 0x000c0480u);
    expect_u32("ce dma4 out", push[6], 0x00100004u);
    expect_u32("ce dma4 launch", push[12], 0x00000185u);
    expect_u32("ce dma4 sema b", push[15], 0x000c0540u);
    expect_u32("ce dma4 sema c", push[16], 0x53515545u);
    expect_u32("ce dma4 gp0", gp[0], 0x000c04c0u);
    expect_u32("ce dma4 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma4 off", OSVGPU_CE_DMA4_OFF, 0x4c0u);
    expect_u32("ce dma4 dst", OSVGPU_CE_DMA4_DST_CPU, 4u);
    expect_u32("ce dma4 put", OSVGPU_CE_DMA4_GPPUT, 5u);
    expect_int("ce dma4 null", osvgpu_encode_ce_dma4(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma5(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma5", osvgpu_encode_ce_dma5(push, gp), OSVGPU_OK);
    expect_u32("ce dma5 set", push[0], 0x20018000u);
    expect_u32("ce dma5 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma5 in", push[4], 0x000c0540u);
    expect_u32("ce dma5 out", push[6], 0x00100008u);
    expect_u32("ce dma5 launch", push[12], 0x00000185u);
    expect_u32("ce dma5 sema b", push[15], 0x000c0600u);
    expect_u32("ce dma5 sema c", push[16], 0x53515546u);
    expect_u32("ce dma5 gp0", gp[0], 0x000c0580u);
    expect_u32("ce dma5 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma5 off", OSVGPU_CE_DMA5_OFF, 0x580u);
    expect_u32("ce dma5 dst", OSVGPU_CE_DMA5_DST_CPU, 8u);
    expect_u32("ce dma5 put", OSVGPU_CE_DMA5_GPPUT, 6u);
    expect_int("ce dma5 null", osvgpu_encode_ce_dma5(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma6(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma6", osvgpu_encode_ce_dma6(push, gp), OSVGPU_OK);
    expect_u32("ce dma6 set", push[0], 0x20018000u);
    expect_u32("ce dma6 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma6 in", push[4], 0x000c0600u);
    expect_u32("ce dma6 out", push[6], 0x0010000cu);
    expect_u32("ce dma6 launch", push[12], 0x00000185u);
    expect_u32("ce dma6 sema b", push[15], 0x000c06c0u);
    expect_u32("ce dma6 sema c", push[16], 0x53515547u);
    expect_u32("ce dma6 gp0", gp[0], 0x000c0640u);
    expect_u32("ce dma6 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma6 off", OSVGPU_CE_DMA6_OFF, 0x640u);
    expect_u32("ce dma6 dst", OSVGPU_CE_DMA6_DST_CPU, 12u);
    expect_u32("ce dma6 put", OSVGPU_CE_DMA6_GPPUT, 7u);
    expect_int("ce dma6 null", osvgpu_encode_ce_dma6(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma7(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma7", osvgpu_encode_ce_dma7(push, gp), OSVGPU_OK);
    expect_u32("ce dma7 set", push[0], 0x20018000u);
    expect_u32("ce dma7 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma7 in", push[4], 0x000c06c0u);
    expect_u32("ce dma7 out", push[6], 0x00100010u);
    expect_u32("ce dma7 launch", push[12], 0x00000185u);
    expect_u32("ce dma7 sema b", push[15], 0x000c0780u);
    expect_u32("ce dma7 sema c", push[16], 0x53515548u);
    expect_u32("ce dma7 gp0", gp[0], 0x000c0700u);
    expect_u32("ce dma7 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma7 off", OSVGPU_CE_DMA7_OFF, 0x700u);
    expect_u32("ce dma7 dst", OSVGPU_CE_DMA7_DST_CPU, 16u);
    expect_u32("ce dma7 put", OSVGPU_CE_DMA7_GPPUT, 8u);
    expect_int("ce dma7 null", osvgpu_encode_ce_dma7(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma8(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma8", osvgpu_encode_ce_dma8(push, gp), OSVGPU_OK);
    expect_u32("ce dma8 set", push[0], 0x20018000u);
    expect_u32("ce dma8 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma8 in", push[4], 0x000c0780u);
    expect_u32("ce dma8 out", push[6], 0x00100014u);
    expect_u32("ce dma8 launch", push[12], 0x00000185u);
    expect_u32("ce dma8 sema b", push[15], 0x000c0840u);
    expect_u32("ce dma8 sema c", push[16], 0x53515549u);
    expect_u32("ce dma8 gp0", gp[0], 0x000c07c0u);
    expect_u32("ce dma8 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma8 off", OSVGPU_CE_DMA8_OFF, 0x7c0u);
    expect_u32("ce dma8 dst", OSVGPU_CE_DMA8_DST_CPU, 20u);
    expect_u32("ce dma8 put", OSVGPU_CE_DMA8_GPPUT, 9u);
    expect_int("ce dma8 null", osvgpu_encode_ce_dma8(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma9(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma9", osvgpu_encode_ce_dma9(push, gp), OSVGPU_OK);
    expect_u32("ce dma9 set", push[0], 0x20018000u);
    expect_u32("ce dma9 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma9 in", push[4], 0x00100000u);
    expect_u32("ce dma9 out", push[6], 0x00100020u);
    expect_u32("ce dma9 length", push[9], 16u);
    expect_u32("ce dma9 launch", push[12], 0x00000185u);
    expect_u32("ce dma9 sema b", push[15], 0x000c0900u);
    expect_u32("ce dma9 sema c", push[16], 0x5351554au);
    expect_u32("ce dma9 gp0", gp[0], 0x000c0880u);
    expect_u32("ce dma9 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma9 off", OSVGPU_CE_DMA9_OFF, 0x880u);
    expect_u32("ce dma9 dst", OSVGPU_CE_DMA9_DST_CPU, 32u);
    expect_u32("ce dma9 put", OSVGPU_CE_DMA9_GPPUT, 10u);
    expect_int("ce dma9 null", osvgpu_encode_ce_dma9(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma10(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma10", osvgpu_encode_ce_dma10(push, gp), OSVGPU_OK);
    expect_u32("ce dma10 set", push[0], 0x20018000u);
    expect_u32("ce dma10 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma10 in", push[4], 0x00100020u);
    expect_u32("ce dma10 out", push[6], 0x00100040u);
    expect_u32("ce dma10 length", push[9], 16u);
    expect_u32("ce dma10 launch", push[12], 0x00000185u);
    expect_u32("ce dma10 sema b", push[15], 0x000c09c0u);
    expect_u32("ce dma10 sema c", push[16], 0x5351554bu);
    expect_u32("ce dma10 gp0", gp[0], 0x000c0940u);
    expect_u32("ce dma10 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma10 off", OSVGPU_CE_DMA10_OFF, 0x940u);
    expect_u32("ce dma10 dst", OSVGPU_CE_DMA10_DST_CPU, 64u);
    expect_u32("ce dma10 put", OSVGPU_CE_DMA10_GPPUT, 11u);
    expect_int("ce dma10 null", osvgpu_encode_ce_dma10(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma11(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma11", osvgpu_encode_ce_dma11(push, gp), OSVGPU_OK);
    expect_u32("ce dma11 set", push[0], 0x20018000u);
    expect_u32("ce dma11 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma11 in", push[4], 0x00100040u);
    expect_u32("ce dma11 out", push[6], 0x00100060u);
    expect_u32("ce dma11 length", push[9], 16u);
    expect_u32("ce dma11 launch", push[12], 0x00000185u);
    expect_u32("ce dma11 sema b", push[15], 0x000c0a80u);
    expect_u32("ce dma11 sema c", push[16], 0x5351554cu);
    expect_u32("ce dma11 gp0", gp[0], 0x000c0a00u);
    expect_u32("ce dma11 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma11 off", OSVGPU_CE_DMA11_OFF, 0xa00u);
    expect_u32("ce dma11 dst", OSVGPU_CE_DMA11_DST_CPU, 96u);
    expect_u32("ce dma11 put", OSVGPU_CE_DMA11_GPPUT, 12u);
    expect_int("ce dma11 null", osvgpu_encode_ce_dma11(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma12(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma12", osvgpu_encode_ce_dma12(push, gp), OSVGPU_OK);
    expect_u32("ce dma12 set", push[0], 0x20018000u);
    expect_u32("ce dma12 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma12 in", push[4], 0x00100060u);
    expect_u32("ce dma12 out", push[6], 0x00100080u);
    expect_u32("ce dma12 length", push[9], 16u);
    expect_u32("ce dma12 launch", push[12], 0x00000185u);
    expect_u32("ce dma12 sema b", push[15], 0x000c0b40u);
    expect_u32("ce dma12 sema c", push[16], 0x5351554du);
    expect_u32("ce dma12 gp0", gp[0], 0x000c0ac0u);
    expect_u32("ce dma12 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma12 off", OSVGPU_CE_DMA12_OFF, 0xac0u);
    expect_u32("ce dma12 dst", OSVGPU_CE_DMA12_DST_CPU, 128u);
    expect_u32("ce dma12 put", OSVGPU_CE_DMA12_GPPUT, 13u);
    expect_int("ce dma12 null", osvgpu_encode_ce_dma12(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma13(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma13", osvgpu_encode_ce_dma13(push, gp), OSVGPU_OK);
    expect_u32("ce dma13 set", push[0], 0x20018000u);
    expect_u32("ce dma13 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma13 in", push[4], 0x00100000u);
    expect_u32("ce dma13 out", push[6], 0x001000a0u);
    expect_u32("ce dma13 pitch", push[7], 64u);
    expect_u32("ce dma13 pitch out", push[8], 64u);
    expect_u32("ce dma13 length", push[9], 64u);
    expect_u32("ce dma13 lines", push[10], 1u);
    expect_u32("ce dma13 launch", push[12], 0x00000185u);
    expect_u32("ce dma13 sema b", push[15], 0x000c0c00u);
    expect_u32("ce dma13 sema c", push[16], 0x5351554eu);
    expect_u32("ce dma13 gp0", gp[0], 0x000c0b80u);
    expect_u32("ce dma13 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma13 off", OSVGPU_CE_DMA13_OFF, 0xb80u);
    expect_u32("ce dma13 dst", OSVGPU_CE_DMA13_DST_CPU, 160u);
    expect_u32("ce dma13 put", OSVGPU_CE_DMA13_GPPUT, 14u);
    expect_int("ce dma13 null", osvgpu_encode_ce_dma13(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma14(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma14", osvgpu_encode_ce_dma14(push, gp), OSVGPU_OK);
    expect_u32("ce dma14 set", push[0], 0x20018000u);
    expect_u32("ce dma14 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma14 in", push[4], 0x00100000u);
    expect_u32("ce dma14 out", push[6], 0x00140000u);
    expect_u32("ce dma14 pitch", push[7], 16u);
    expect_u32("ce dma14 pitch out", push[8], 16u);
    expect_u32("ce dma14 length", push[9], 16u);
    expect_u32("ce dma14 lines", push[10], 1u);
    expect_u32("ce dma14 launch", push[12], 0x00000185u);
    expect_u32("ce dma14 sema b", push[15], 0x000c0cc0u);
    expect_u32("ce dma14 sema c", push[16], 0x5351554fu);
    expect_u32("ce dma14 gp0", gp[0], 0x000c0c40u);
    expect_u32("ce dma14 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma14 off", OSVGPU_CE_DMA14_OFF, 0xc40u);
    expect_u32("ce dma14 sema cpu", OSVGPU_CE_DMA14_SEMA_CPU, 0xcc0u);
    expect_u32("ce dma14 put", OSVGPU_CE_DMA14_GPPUT, 15u);
    expect_int("ce dma14 null", osvgpu_encode_ce_dma14(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma15(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma15", osvgpu_encode_ce_dma15(push, gp), OSVGPU_OK);
    expect_u32("ce dma15 set", push[0], 0x20018000u);
    expect_u32("ce dma15 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma15 in", push[4], 0x00140000u);
    expect_u32("ce dma15 out", push[6], 0x00100100u);
    expect_u32("ce dma15 pitch", push[7], 16u);
    expect_u32("ce dma15 length", push[9], 16u);
    expect_u32("ce dma15 launch", push[12], 0x00000185u);
    expect_u32("ce dma15 sema b", push[15], 0x000c0d80u);
    expect_u32("ce dma15 sema c", push[16], 0x53515550u);
    expect_u32("ce dma15 gp0", gp[0], 0x000c0d00u);
    expect_u32("ce dma15 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma15 off", OSVGPU_CE_DMA15_OFF, 0xd00u);
    expect_u32("ce dma15 dst", OSVGPU_CE_DMA15_DST_CPU, 0x100u);
    expect_u32("ce dma15 put", OSVGPU_CE_DMA15_GPPUT, 16u);
    expect_int("ce dma15 null", osvgpu_encode_ce_dma15(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma16(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma16", osvgpu_encode_ce_dma16(push, gp), OSVGPU_OK);
    expect_u32("ce dma16 set", push[0], 0x20018000u);
    expect_u32("ce dma16 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma16 in", push[4], 0x00100000u);
    expect_u32("ce dma16 out", push[6], 0x00140100u);
    expect_u32("ce dma16 pitch", push[7], 256u);
    expect_u32("ce dma16 length", push[9], 256u);
    expect_u32("ce dma16 lines", push[10], 1u);
    expect_u32("ce dma16 launch", push[12], 0x00000185u);
    expect_u32("ce dma16 sema b", push[15], 0x000c0e40u);
    expect_u32("ce dma16 sema c", push[16], 0x53515551u);
    expect_u32("ce dma16 gp0", gp[0], 0x000c0dc0u);
    expect_u32("ce dma16 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma16 off", OSVGPU_CE_DMA16_OFF, 0xdc0u);
    expect_u32("ce dma16 dst", OSVGPU_CE_DMA16_DST_CPU, 0x100u);
    expect_u32("ce dma16 put", OSVGPU_CE_DMA16_GPPUT, 17u);
    expect_int("ce dma16 null", osvgpu_encode_ce_dma16(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_dma17(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce dma17", osvgpu_encode_ce_dma17(push, gp), OSVGPU_OK);
    expect_u32("ce dma17 set", push[0], 0x20018000u);
    expect_u32("ce dma17 class", push[1], 0x0000c7b5u);
    expect_u32("ce dma17 in", push[4], 0x00100000u);
    expect_u32("ce dma17 out", push[6], 0x00140000u);
    expect_u32("ce dma17 pitch", push[7], 0x1000u);
    expect_u32("ce dma17 length", push[9], 0x1000u);
    expect_u32("ce dma17 lines", push[10], 1u);
    expect_u32("ce dma17 launch", push[12], 0x00000185u);
    expect_u32("ce dma17 sema b", push[15], 0x000c0f00u);
    expect_u32("ce dma17 sema c", push[16], 0x53515552u);
    expect_u32("ce dma17 gp0", gp[0], 0x000c0e80u);
    expect_u32("ce dma17 gp1", gp[1], 0x00004801u);
    expect_u32("ce dma17 off", OSVGPU_CE_DMA17_OFF, 0xe80u);
    expect_u32("ce dma17 sema cpu", OSVGPU_CE_DMA17_SEMA_CPU, 0xf00u);
    expect_u32("ce dma17 put", OSVGPU_CE_DMA17_GPPUT, 18u);
    expect_int("ce dma17 null", osvgpu_encode_ce_dma17(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 sema", osvgpu_encode_ce_push2_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push2 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push2 sema a", push[1], 1u);
    expect_u32("ce push2 sema b", push[2], 0x00180040u);
    expect_u32("ce push2 sema c", push[3], 0x53515553u);
    expect_u32("ce push2 sema d", push[4], 0x01100002u);
    expect_u32("ce push2 sema gp0", gp[0], 0x00180000u);
    expect_u32("ce push2 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push2 sema cpu", OSVGPU_CE_PUSH2_SEMA_CPU, 0x40u);
    expect_u32("ce push2 sema put", OSVGPU_CE_PUSH2_SEMA_GPPUT, 19u);
    expect_int("ce push2 sema null", osvgpu_encode_ce_push2_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 sema", osvgpu_encode_ce_push3_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push3 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push3 sema a", push[1], 1u);
    expect_u32("ce push3 sema b", push[2], 0x001c0040u);
    expect_u32("ce push3 sema c", push[3], 0x5351555bu);
    expect_u32("ce push3 sema d", push[4], 0x01100002u);
    expect_u32("ce push3 sema gp0", gp[0], 0x001c0000u);
    expect_u32("ce push3 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push3 sema cpu", OSVGPU_CE_PUSH3_SEMA_CPU, 0x40u);
    expect_u32("ce push3 sema put", OSVGPU_CE_PUSH3_SEMA_GPPUT, 27u);
    expect_int("ce push3 sema null", osvgpu_encode_ce_push3_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 sema", osvgpu_encode_ce_push4_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push4 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push4 sema a", push[1], 1u);
    expect_u32("ce push4 sema b", push[2], 0x00200040u);
    expect_u32("ce push4 sema c", push[3], 0x53515563u);
    expect_u32("ce push4 sema d", push[4], 0x01100002u);
    expect_u32("ce push4 sema gp0", gp[0], 0x00200000u);
    expect_u32("ce push4 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push4 sema cpu", OSVGPU_CE_PUSH4_SEMA_CPU, 0x40u);
    expect_u32("ce push4 sema put", OSVGPU_CE_PUSH4_SEMA_GPPUT, 35u);
    expect_int("ce push4 sema null", osvgpu_encode_ce_push4_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 sema", osvgpu_encode_ce_push5_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push5 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push5 sema a", push[1], 1u);
    expect_u32("ce push5 sema b", push[2], 0x00240040u);
    expect_u32("ce push5 sema c", push[3], 0x5351556bu);
    expect_u32("ce push5 sema d", push[4], 0x01100002u);
    expect_u32("ce push5 sema gp0", gp[0], 0x00240000u);
    expect_u32("ce push5 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push5 sema cpu", OSVGPU_CE_PUSH5_SEMA_CPU, 0x40u);
    expect_u32("ce push5 sema put", OSVGPU_CE_PUSH5_SEMA_GPPUT, 43u);
    expect_int("ce push5 sema null", osvgpu_encode_ce_push5_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 sema", osvgpu_encode_ce_push6_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push6 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push6 sema a", push[1], 1u);
    expect_u32("ce push6 sema b", push[2], 0x00380040u);
    expect_u32("ce push6 sema c", push[3], 0x53515573u);
    expect_u32("ce push6 sema d", push[4], 0x01100002u);
    expect_u32("ce push6 sema gp0", gp[0], 0x00380000u);
    expect_u32("ce push6 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push6 sema cpu", OSVGPU_CE_PUSH6_SEMA_CPU, 0x40u);
    expect_u32("ce push6 sema put", OSVGPU_CE_PUSH6_SEMA_GPPUT, 51u);
    expect_int("ce push6 sema null", osvgpu_encode_ce_push6_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 tail", osvgpu_encode_ce_push9_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push9 tail set", push[0], 0x20018000u);
    expect_u32("ce push9 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 tail in", push[4], 0x00440d00u);
    expect_u32("ce push9 tail out", push[6], 0x00440f00u);
    expect_u32("ce push9 tail pitch", push[7], 256u);
    expect_u32("ce push9 tail length", push[9], 256u);
    expect_u32("ce push9 tail lines", push[10], 1u);
    expect_u32("ce push9 tail launch", push[12], 0x00000185u);
    expect_u32("ce push9 tail sema b", push[15], 0x00440e80u);
    expect_u32("ce push9 tail sema c", push[16], 0x53515592u);
    expect_u32("ce push9 tail gp0", gp[0], 0x00440e00u);
    expect_u32("ce push9 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 tail off", OSVGPU_CE_PUSH9_TAIL_OFF, 0xe00u);
    expect_u32("ce push9 tail dst", OSVGPU_CE_PUSH9_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push9 tail sema cpu", OSVGPU_CE_PUSH9_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push9 tail put", OSVGPU_CE_PUSH9_TAIL_GPPUT, 82u);
    expect_int("ce push9 tail null", osvgpu_encode_ce_push9_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 src256", osvgpu_encode_ce_push9_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push9 src256 set", push[0], 0x20018000u);
    expect_u32("ce push9 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 src256 in", push[4], 0x00440a00u);
    expect_u32("ce push9 src256 out", push[6], 0x00440d00u);
    expect_u32("ce push9 src256 pitch", push[7], 256u);
    expect_u32("ce push9 src256 length", push[9], 256u);
    expect_u32("ce push9 src256 lines", push[10], 1u);
    expect_u32("ce push9 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push9 src256 sema b", push[15], 0x00440c80u);
    expect_u32("ce push9 src256 sema c", push[16], 0x53515591u);
    expect_u32("ce push9 src256 gp0", gp[0], 0x00440c00u);
    expect_u32("ce push9 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 src256 off", OSVGPU_CE_PUSH9_SRC256_OFF, 0xc00u);
    expect_u32("ce push9 src256 dst", OSVGPU_CE_PUSH9_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push9 src256 sema cpu", OSVGPU_CE_PUSH9_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push9 src256 put", OSVGPU_CE_PUSH9_SRC256_GPPUT, 81u);
    expect_int("ce push9 src256 null", osvgpu_encode_ce_push9_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 src512", osvgpu_encode_ce_push9_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push9 src512 set", push[0], 0x20018000u);
    expect_u32("ce push9 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 src512 in", push[4], 0x00440500u);
    expect_u32("ce push9 src512 out", push[6], 0x00440a00u);
    expect_u32("ce push9 src512 pitch", push[7], 512u);
    expect_u32("ce push9 src512 length", push[9], 512u);
    expect_u32("ce push9 src512 lines", push[10], 1u);
    expect_u32("ce push9 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push9 src512 sema b", push[15], 0x00440980u);
    expect_u32("ce push9 src512 sema c", push[16], 0x53515590u);
    expect_u32("ce push9 src512 gp0", gp[0], 0x00440900u);
    expect_u32("ce push9 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 src512 off", OSVGPU_CE_PUSH9_SRC512_OFF, 0x900u);
    expect_u32("ce push9 src512 dst", OSVGPU_CE_PUSH9_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push9 src512 sema cpu", OSVGPU_CE_PUSH9_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push9 src512 put", OSVGPU_CE_PUSH9_SRC512_GPPUT, 80u);
    expect_int("ce push9 src512 null", osvgpu_encode_ce_push9_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 dma1024", osvgpu_encode_ce_push9_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push9 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push9 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push9 dma1024 out", push[6], 0x00440500u);
    expect_u32("ce push9 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push9 dma1024 length", push[9], 1024u);
    expect_u32("ce push9 dma1024 lines", push[10], 1u);
    expect_u32("ce push9 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push9 dma1024 sema b", push[15], 0x00440480u);
    expect_u32("ce push9 dma1024 sema c", push[16], 0x5351558fu);
    expect_u32("ce push9 dma1024 gp0", gp[0], 0x00440400u);
    expect_u32("ce push9 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 dma1024 off", OSVGPU_CE_PUSH9_DMA1024_OFF, 0x400u);
    expect_u32("ce push9 dma1024 dst", OSVGPU_CE_PUSH9_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push9 dma1024 sema cpu", OSVGPU_CE_PUSH9_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push9 dma1024 put", OSVGPU_CE_PUSH9_DMA1024_GPPUT, 79u);
    expect_int("ce push9 dma1024 null", osvgpu_encode_ce_push9_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 dma256", osvgpu_encode_ce_push9_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push9 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push9 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push9 dma256 out", push[6], 0x00440300u);
    expect_u32("ce push9 dma256 pitch", push[7], 256u);
    expect_u32("ce push9 dma256 length", push[9], 256u);
    expect_u32("ce push9 dma256 lines", push[10], 1u);
    expect_u32("ce push9 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push9 dma256 sema b", push[15], 0x004402c0u);
    expect_u32("ce push9 dma256 sema c", push[16], 0x5351558eu);
    expect_u32("ce push9 dma256 gp0", gp[0], 0x00440240u);
    expect_u32("ce push9 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 dma256 off", OSVGPU_CE_PUSH9_DMA256_OFF, 0x240u);
    expect_u32("ce push9 dma256 dst", OSVGPU_CE_PUSH9_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push9 dma256 sema cpu", OSVGPU_CE_PUSH9_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push9 dma256 put", OSVGPU_CE_PUSH9_DMA256_GPPUT, 78u);
    expect_int("ce push9 dma256 null", osvgpu_encode_ce_push9_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 dma64", osvgpu_encode_ce_push9_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push9 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push9 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push9 dma64 out", push[6], 0x00440200u);
    expect_u32("ce push9 dma64 pitch", push[7], 64u);
    expect_u32("ce push9 dma64 length", push[9], 64u);
    expect_u32("ce push9 dma64 lines", push[10], 1u);
    expect_u32("ce push9 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push9 dma64 sema b", push[15], 0x00440180u);
    expect_u32("ce push9 dma64 sema c", push[16], 0x5351558du);
    expect_u32("ce push9 dma64 gp0", gp[0], 0x00440110u);
    expect_u32("ce push9 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 dma64 off", OSVGPU_CE_PUSH9_DMA64_OFF, 0x110u);
    expect_u32("ce push9 dma64 dst", OSVGPU_CE_PUSH9_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push9 dma64 sema cpu", OSVGPU_CE_PUSH9_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push9 dma64 put", OSVGPU_CE_PUSH9_DMA64_GPPUT, 77u);
    expect_int("ce push9 dma64 null", osvgpu_encode_ce_push9_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 dma", osvgpu_encode_ce_push9_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push9 dma set", push[0], 0x20018000u);
    expect_u32("ce push9 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push9 dma in", push[4], 0x00100000u);
    expect_u32("ce push9 dma out", push[6], 0x00440100u);
    expect_u32("ce push9 dma pitch", push[7], 16u);
    expect_u32("ce push9 dma length", push[9], 16u);
    expect_u32("ce push9 dma lines", push[10], 1u);
    expect_u32("ce push9 dma launch", push[12], 0x00000185u);
    expect_u32("ce push9 dma sema b", push[15], 0x004400e0u);
    expect_u32("ce push9 dma sema c", push[16], 0x5351558cu);
    expect_u32("ce push9 dma gp0", gp[0], 0x00440060u);
    expect_u32("ce push9 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push9 dma off", OSVGPU_CE_PUSH9_DMA_OFF, 0x60u);
    expect_u32("ce push9 dma dst", OSVGPU_CE_PUSH9_DMA_DST_CPU, 0x100u);
    expect_u32("ce push9 dma sema cpu", OSVGPU_CE_PUSH9_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push9 dma put", OSVGPU_CE_PUSH9_DMA_GPPUT, 76u);
    expect_int("ce push9 dma null", osvgpu_encode_ce_push9_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 tail", osvgpu_encode_ce_push10_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push10 tail set", push[0], 0x20018000u);
    expect_u32("ce push10 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 tail in", push[4], 0x00480d00u);
    expect_u32("ce push10 tail out", push[6], 0x00480f00u);
    expect_u32("ce push10 tail pitch", push[7], 256u);
    expect_u32("ce push10 tail length", push[9], 256u);
    expect_u32("ce push10 tail lines", push[10], 1u);
    expect_u32("ce push10 tail launch", push[12], 0x00000185u);
    expect_u32("ce push10 tail sema b", push[15], 0x00480e80u);
    expect_u32("ce push10 tail sema c", push[16], 0x5351559au);
    expect_u32("ce push10 tail gp0", gp[0], 0x00480e00u);
    expect_u32("ce push10 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 tail off", OSVGPU_CE_PUSH10_TAIL_OFF, 0xe00u);
    expect_u32("ce push10 tail dst", OSVGPU_CE_PUSH10_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push10 tail sema cpu", OSVGPU_CE_PUSH10_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push10 tail put", OSVGPU_CE_PUSH10_TAIL_GPPUT, 90u);
    expect_int("ce push10 tail null", osvgpu_encode_ce_push10_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 src256", osvgpu_encode_ce_push10_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push10 src256 set", push[0], 0x20018000u);
    expect_u32("ce push10 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 src256 in", push[4], 0x00480a00u);
    expect_u32("ce push10 src256 out", push[6], 0x00480d00u);
    expect_u32("ce push10 src256 pitch", push[7], 256u);
    expect_u32("ce push10 src256 length", push[9], 256u);
    expect_u32("ce push10 src256 lines", push[10], 1u);
    expect_u32("ce push10 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push10 src256 sema b", push[15], 0x00480c80u);
    expect_u32("ce push10 src256 sema c", push[16], 0x53515599u);
    expect_u32("ce push10 src256 gp0", gp[0], 0x00480c00u);
    expect_u32("ce push10 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 src256 off", OSVGPU_CE_PUSH10_SRC256_OFF, 0xc00u);
    expect_u32("ce push10 src256 dst", OSVGPU_CE_PUSH10_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push10 src256 sema cpu", OSVGPU_CE_PUSH10_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push10 src256 put", OSVGPU_CE_PUSH10_SRC256_GPPUT, 89u);
    expect_int("ce push10 src256 null", osvgpu_encode_ce_push10_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 src512", osvgpu_encode_ce_push10_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push10 src512 set", push[0], 0x20018000u);
    expect_u32("ce push10 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 src512 in", push[4], 0x00480500u);
    expect_u32("ce push10 src512 out", push[6], 0x00480a00u);
    expect_u32("ce push10 src512 pitch", push[7], 512u);
    expect_u32("ce push10 src512 length", push[9], 512u);
    expect_u32("ce push10 src512 lines", push[10], 1u);
    expect_u32("ce push10 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push10 src512 sema b", push[15], 0x00480980u);
    expect_u32("ce push10 src512 sema c", push[16], 0x53515598u);
    expect_u32("ce push10 src512 gp0", gp[0], 0x00480900u);
    expect_u32("ce push10 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 src512 off", OSVGPU_CE_PUSH10_SRC512_OFF, 0x900u);
    expect_u32("ce push10 src512 dst", OSVGPU_CE_PUSH10_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push10 src512 sema cpu", OSVGPU_CE_PUSH10_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push10 src512 put", OSVGPU_CE_PUSH10_SRC512_GPPUT, 88u);
    expect_int("ce push10 src512 null", osvgpu_encode_ce_push10_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 dma1024", osvgpu_encode_ce_push10_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push10 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push10 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push10 dma1024 out", push[6], 0x00480500u);
    expect_u32("ce push10 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push10 dma1024 length", push[9], 1024u);
    expect_u32("ce push10 dma1024 lines", push[10], 1u);
    expect_u32("ce push10 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push10 dma1024 sema b", push[15], 0x00480480u);
    expect_u32("ce push10 dma1024 sema c", push[16], 0x53515597u);
    expect_u32("ce push10 dma1024 gp0", gp[0], 0x00480400u);
    expect_u32("ce push10 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 dma1024 off", OSVGPU_CE_PUSH10_DMA1024_OFF, 0x400u);
    expect_u32("ce push10 dma1024 dst", OSVGPU_CE_PUSH10_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push10 dma1024 sema cpu", OSVGPU_CE_PUSH10_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push10 dma1024 put", OSVGPU_CE_PUSH10_DMA1024_GPPUT, 87u);
    expect_int("ce push10 dma1024 null", osvgpu_encode_ce_push10_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 dma256", osvgpu_encode_ce_push10_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push10 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push10 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push10 dma256 out", push[6], 0x00480300u);
    expect_u32("ce push10 dma256 pitch", push[7], 256u);
    expect_u32("ce push10 dma256 length", push[9], 256u);
    expect_u32("ce push10 dma256 lines", push[10], 1u);
    expect_u32("ce push10 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push10 dma256 sema b", push[15], 0x004802c0u);
    expect_u32("ce push10 dma256 sema c", push[16], 0x53515596u);
    expect_u32("ce push10 dma256 gp0", gp[0], 0x00480240u);
    expect_u32("ce push10 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 dma256 off", OSVGPU_CE_PUSH10_DMA256_OFF, 0x240u);
    expect_u32("ce push10 dma256 dst", OSVGPU_CE_PUSH10_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push10 dma256 sema cpu", OSVGPU_CE_PUSH10_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push10 dma256 put", OSVGPU_CE_PUSH10_DMA256_GPPUT, 86u);
    expect_int("ce push10 dma256 null", osvgpu_encode_ce_push10_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 dma64", osvgpu_encode_ce_push10_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push10 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push10 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push10 dma64 out", push[6], 0x00480200u);
    expect_u32("ce push10 dma64 pitch", push[7], 64u);
    expect_u32("ce push10 dma64 length", push[9], 64u);
    expect_u32("ce push10 dma64 lines", push[10], 1u);
    expect_u32("ce push10 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push10 dma64 sema b", push[15], 0x00480180u);
    expect_u32("ce push10 dma64 sema c", push[16], 0x53515595u);
    expect_u32("ce push10 dma64 gp0", gp[0], 0x00480110u);
    expect_u32("ce push10 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 dma64 off", OSVGPU_CE_PUSH10_DMA64_OFF, 0x110u);
    expect_u32("ce push10 dma64 dst", OSVGPU_CE_PUSH10_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push10 dma64 sema cpu", OSVGPU_CE_PUSH10_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push10 dma64 put", OSVGPU_CE_PUSH10_DMA64_GPPUT, 85u);
    expect_int("ce push10 dma64 null", osvgpu_encode_ce_push10_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 dma", osvgpu_encode_ce_push10_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push10 dma set", push[0], 0x20018000u);
    expect_u32("ce push10 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push10 dma in", push[4], 0x00100000u);
    expect_u32("ce push10 dma out", push[6], 0x00480100u);
    expect_u32("ce push10 dma pitch", push[7], 16u);
    expect_u32("ce push10 dma length", push[9], 16u);
    expect_u32("ce push10 dma lines", push[10], 1u);
    expect_u32("ce push10 dma launch", push[12], 0x00000185u);
    expect_u32("ce push10 dma sema b", push[15], 0x004800e0u);
    expect_u32("ce push10 dma sema c", push[16], 0x53515594u);
    expect_u32("ce push10 dma gp0", gp[0], 0x00480060u);
    expect_u32("ce push10 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push10 dma off", OSVGPU_CE_PUSH10_DMA_OFF, 0x60u);
    expect_u32("ce push10 dma dst", OSVGPU_CE_PUSH10_DMA_DST_CPU, 0x100u);
    expect_u32("ce push10 dma sema cpu", OSVGPU_CE_PUSH10_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push10 dma put", OSVGPU_CE_PUSH10_DMA_GPPUT, 84u);
    expect_int("ce push10 dma null", osvgpu_encode_ce_push10_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 tail", osvgpu_encode_ce_push11_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push11 tail set", push[0], 0x20018000u);
    expect_u32("ce push11 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 tail in", push[4], 0x004c0d00u);
    expect_u32("ce push11 tail out", push[6], 0x004c0f00u);
    expect_u32("ce push11 tail pitch", push[7], 256u);
    expect_u32("ce push11 tail length", push[9], 256u);
    expect_u32("ce push11 tail lines", push[10], 1u);
    expect_u32("ce push11 tail launch", push[12], 0x00000185u);
    expect_u32("ce push11 tail sema b", push[15], 0x004c0e80u);
    expect_u32("ce push11 tail sema c", push[16], 0x535155a2u);
    expect_u32("ce push11 tail gp0", gp[0], 0x004c0e00u);
    expect_u32("ce push11 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 tail off", OSVGPU_CE_PUSH11_TAIL_OFF, 0xe00u);
    expect_u32("ce push11 tail dst", OSVGPU_CE_PUSH11_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push11 tail sema cpu", OSVGPU_CE_PUSH11_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push11 tail put", OSVGPU_CE_PUSH11_TAIL_GPPUT, 98u);
    expect_int("ce push11 tail null", osvgpu_encode_ce_push11_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 src256", osvgpu_encode_ce_push11_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push11 src256 set", push[0], 0x20018000u);
    expect_u32("ce push11 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 src256 in", push[4], 0x004c0a00u);
    expect_u32("ce push11 src256 out", push[6], 0x004c0d00u);
    expect_u32("ce push11 src256 pitch", push[7], 256u);
    expect_u32("ce push11 src256 length", push[9], 256u);
    expect_u32("ce push11 src256 lines", push[10], 1u);
    expect_u32("ce push11 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push11 src256 sema b", push[15], 0x004c0c80u);
    expect_u32("ce push11 src256 sema c", push[16], 0x535155a1u);
    expect_u32("ce push11 src256 gp0", gp[0], 0x004c0c00u);
    expect_u32("ce push11 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 src256 off", OSVGPU_CE_PUSH11_SRC256_OFF, 0xc00u);
    expect_u32("ce push11 src256 dst", OSVGPU_CE_PUSH11_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push11 src256 sema cpu", OSVGPU_CE_PUSH11_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push11 src256 put", OSVGPU_CE_PUSH11_SRC256_GPPUT, 97u);
    expect_int("ce push11 src256 null", osvgpu_encode_ce_push11_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 src512", osvgpu_encode_ce_push11_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push11 src512 set", push[0], 0x20018000u);
    expect_u32("ce push11 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 src512 in", push[4], 0x004c0500u);
    expect_u32("ce push11 src512 out", push[6], 0x004c0a00u);
    expect_u32("ce push11 src512 pitch", push[7], 512u);
    expect_u32("ce push11 src512 length", push[9], 512u);
    expect_u32("ce push11 src512 lines", push[10], 1u);
    expect_u32("ce push11 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push11 src512 sema b", push[15], 0x004c0980u);
    expect_u32("ce push11 src512 sema c", push[16], 0x535155a0u);
    expect_u32("ce push11 src512 gp0", gp[0], 0x004c0900u);
    expect_u32("ce push11 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 src512 off", OSVGPU_CE_PUSH11_SRC512_OFF, 0x900u);
    expect_u32("ce push11 src512 dst", OSVGPU_CE_PUSH11_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push11 src512 sema cpu", OSVGPU_CE_PUSH11_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push11 src512 put", OSVGPU_CE_PUSH11_SRC512_GPPUT, 96u);
    expect_int("ce push11 src512 null", osvgpu_encode_ce_push11_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 dma1024", osvgpu_encode_ce_push11_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push11 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push11 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push11 dma1024 out", push[6], 0x004c0500u);
    expect_u32("ce push11 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push11 dma1024 length", push[9], 1024u);
    expect_u32("ce push11 dma1024 lines", push[10], 1u);
    expect_u32("ce push11 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push11 dma1024 sema b", push[15], 0x004c0480u);
    expect_u32("ce push11 dma1024 sema c", push[16], 0x5351559fu);
    expect_u32("ce push11 dma1024 gp0", gp[0], 0x004c0400u);
    expect_u32("ce push11 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 dma1024 off", OSVGPU_CE_PUSH11_DMA1024_OFF, 0x400u);
    expect_u32("ce push11 dma1024 dst", OSVGPU_CE_PUSH11_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push11 dma1024 sema cpu", OSVGPU_CE_PUSH11_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push11 dma1024 put", OSVGPU_CE_PUSH11_DMA1024_GPPUT, 95u);
    expect_int("ce push11 dma1024 null", osvgpu_encode_ce_push11_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 dma256", osvgpu_encode_ce_push11_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push11 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push11 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push11 dma256 out", push[6], 0x004c0300u);
    expect_u32("ce push11 dma256 pitch", push[7], 256u);
    expect_u32("ce push11 dma256 length", push[9], 256u);
    expect_u32("ce push11 dma256 lines", push[10], 1u);
    expect_u32("ce push11 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push11 dma256 sema b", push[15], 0x004c02c0u);
    expect_u32("ce push11 dma256 sema c", push[16], 0x5351559eu);
    expect_u32("ce push11 dma256 gp0", gp[0], 0x004c0240u);
    expect_u32("ce push11 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 dma256 off", OSVGPU_CE_PUSH11_DMA256_OFF, 0x240u);
    expect_u32("ce push11 dma256 dst", OSVGPU_CE_PUSH11_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push11 dma256 sema cpu", OSVGPU_CE_PUSH11_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push11 dma256 put", OSVGPU_CE_PUSH11_DMA256_GPPUT, 94u);
    expect_int("ce push11 dma256 null", osvgpu_encode_ce_push11_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 dma64", osvgpu_encode_ce_push11_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push11 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push11 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push11 dma64 out", push[6], 0x004c0200u);
    expect_u32("ce push11 dma64 pitch", push[7], 64u);
    expect_u32("ce push11 dma64 length", push[9], 64u);
    expect_u32("ce push11 dma64 lines", push[10], 1u);
    expect_u32("ce push11 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push11 dma64 sema b", push[15], 0x004c0180u);
    expect_u32("ce push11 dma64 sema c", push[16], 0x5351559du);
    expect_u32("ce push11 dma64 gp0", gp[0], 0x004c0110u);
    expect_u32("ce push11 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 dma64 off", OSVGPU_CE_PUSH11_DMA64_OFF, 0x110u);
    expect_u32("ce push11 dma64 dst", OSVGPU_CE_PUSH11_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push11 dma64 sema cpu", OSVGPU_CE_PUSH11_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push11 dma64 put", OSVGPU_CE_PUSH11_DMA64_GPPUT, 93u);
    expect_int("ce push11 dma64 null", osvgpu_encode_ce_push11_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push11_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 dma", osvgpu_encode_ce_push11_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push11 dma set", push[0], 0x20018000u);
    expect_u32("ce push11 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push11 dma in", push[4], 0x00100000u);
    expect_u32("ce push11 dma out", push[6], 0x004c0100u);
    expect_u32("ce push11 dma pitch", push[7], 16u);
    expect_u32("ce push11 dma length", push[9], 16u);
    expect_u32("ce push11 dma lines", push[10], 1u);
    expect_u32("ce push11 dma launch", push[12], 0x00000185u);
    expect_u32("ce push11 dma sema b", push[15], 0x004c00e0u);
    expect_u32("ce push11 dma sema c", push[16], 0x5351559cu);
    expect_u32("ce push11 dma gp0", gp[0], 0x004c0060u);
    expect_u32("ce push11 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push11 dma off", OSVGPU_CE_PUSH11_DMA_OFF, 0x60u);
    expect_u32("ce push11 dma dst", OSVGPU_CE_PUSH11_DMA_DST_CPU, 0x100u);
    expect_u32("ce push11 dma sema cpu", OSVGPU_CE_PUSH11_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push11 dma put", OSVGPU_CE_PUSH11_DMA_GPPUT, 92u);
    expect_int("ce push11 dma null", osvgpu_encode_ce_push11_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push12_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 tail", osvgpu_encode_ce_push12_tail(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 tail set", push[0], 0x20018000u);
    expect_u32("ce push12 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 tail in", push[4], 0x00500d00u);
    expect_u32("ce push12 tail out", push[6], 0x00500f00u);
    expect_u32("ce push12 tail pitch", push[7], 256u);
    expect_u32("ce push12 tail length", push[9], 256u);
    expect_u32("ce push12 tail lines", push[10], 1u);
    expect_u32("ce push12 tail launch", push[12], 0x00000185u);
    expect_u32("ce push12 tail sema b", push[15], 0x00500e80u);
    expect_u32("ce push12 tail sema c", push[16], 0x535155aau);
    expect_u32("ce push12 tail gp0", gp[0], 0x00500e00u);
    expect_u32("ce push12 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 tail off", OSVGPU_CE_PUSH12_TAIL_OFF, 0xe00u);
    expect_u32("ce push12 tail dst", OSVGPU_CE_PUSH12_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push12 tail sema cpu", OSVGPU_CE_PUSH12_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push12 tail put", OSVGPU_CE_PUSH12_TAIL_GPPUT, 106u);
    expect_int("ce push12 tail null", osvgpu_encode_ce_push12_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 src256 still encodes", osvgpu_encode_ce_push12_src256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 src256 c unchanged", push[16], 0x535155a9u);
}

static void test_ce_push12_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 src256", osvgpu_encode_ce_push12_src256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 src256 set", push[0], 0x20018000u);
    expect_u32("ce push12 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 src256 in", push[4], 0x00500a00u);
    expect_u32("ce push12 src256 out", push[6], 0x00500d00u);
    expect_u32("ce push12 src256 pitch", push[7], 256u);
    expect_u32("ce push12 src256 length", push[9], 256u);
    expect_u32("ce push12 src256 lines", push[10], 1u);
    expect_u32("ce push12 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push12 src256 sema b", push[15], 0x00500c80u);
    expect_u32("ce push12 src256 sema c", push[16], 0x535155a9u);
    expect_u32("ce push12 src256 gp0", gp[0], 0x00500c00u);
    expect_u32("ce push12 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 src256 off", OSVGPU_CE_PUSH12_SRC256_OFF, 0xc00u);
    expect_u32("ce push12 src256 dst", OSVGPU_CE_PUSH12_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push12 src256 sema cpu", OSVGPU_CE_PUSH12_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push12 src256 put", OSVGPU_CE_PUSH12_SRC256_GPPUT, 105u);
    expect_int("ce push12 src256 null", osvgpu_encode_ce_push12_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 src512 still encodes", osvgpu_encode_ce_push12_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 src512 c unchanged", push[16], 0x535155a8u);
}

static void test_ce_push12_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 src512", osvgpu_encode_ce_push12_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 src512 set", push[0], 0x20018000u);
    expect_u32("ce push12 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 src512 in", push[4], 0x00500500u);
    expect_u32("ce push12 src512 out", push[6], 0x00500a00u);
    expect_u32("ce push12 src512 pitch", push[7], 512u);
    expect_u32("ce push12 src512 length", push[9], 512u);
    expect_u32("ce push12 src512 lines", push[10], 1u);
    expect_u32("ce push12 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push12 src512 sema b", push[15], 0x00500980u);
    expect_u32("ce push12 src512 sema c", push[16], 0x535155a8u);
    expect_u32("ce push12 src512 gp0", gp[0], 0x00500900u);
    expect_u32("ce push12 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 src512 off", OSVGPU_CE_PUSH12_SRC512_OFF, 0x900u);
    expect_u32("ce push12 src512 dst", OSVGPU_CE_PUSH12_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push12 src512 sema cpu", OSVGPU_CE_PUSH12_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push12 src512 put", OSVGPU_CE_PUSH12_SRC512_GPPUT, 104u);
    expect_int("ce push12 src512 null", osvgpu_encode_ce_push12_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 dma1024 still encodes", osvgpu_encode_ce_push12_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma1024 c unchanged", push[16], 0x535155a7u);
}

static void test_ce_push12_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 dma1024", osvgpu_encode_ce_push12_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push12 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push12 dma1024 out", push[6], 0x00500500u);
    expect_u32("ce push12 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push12 dma1024 length", push[9], 1024u);
    expect_u32("ce push12 dma1024 lines", push[10], 1u);
    expect_u32("ce push12 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push12 dma1024 sema b", push[15], 0x00500480u);
    expect_u32("ce push12 dma1024 sema c", push[16], 0x535155a7u);
    expect_u32("ce push12 dma1024 gp0", gp[0], 0x00500400u);
    expect_u32("ce push12 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 dma1024 off", OSVGPU_CE_PUSH12_DMA1024_OFF, 0x400u);
    expect_u32("ce push12 dma1024 dst", OSVGPU_CE_PUSH12_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push12 dma1024 sema cpu", OSVGPU_CE_PUSH12_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push12 dma1024 put", OSVGPU_CE_PUSH12_DMA1024_GPPUT, 103u);
    expect_int("ce push12 dma1024 null", osvgpu_encode_ce_push12_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 dma256 still encodes", osvgpu_encode_ce_push12_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma256 c unchanged", push[16], 0x535155a6u);
}

static void test_ce_push12_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 dma256", osvgpu_encode_ce_push12_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push12 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push12 dma256 out", push[6], 0x00500300u);
    expect_u32("ce push12 dma256 pitch", push[7], 256u);
    expect_u32("ce push12 dma256 length", push[9], 256u);
    expect_u32("ce push12 dma256 lines", push[10], 1u);
    expect_u32("ce push12 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push12 dma256 sema b", push[15], 0x005002c0u);
    expect_u32("ce push12 dma256 sema c", push[16], 0x535155a6u);
    expect_u32("ce push12 dma256 gp0", gp[0], 0x00500240u);
    expect_u32("ce push12 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 dma256 off", OSVGPU_CE_PUSH12_DMA256_OFF, 0x240u);
    expect_u32("ce push12 dma256 dst", OSVGPU_CE_PUSH12_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push12 dma256 sema cpu", OSVGPU_CE_PUSH12_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push12 dma256 put", OSVGPU_CE_PUSH12_DMA256_GPPUT, 102u);
    expect_int("ce push12 dma256 null", osvgpu_encode_ce_push12_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 dma64 still encodes", osvgpu_encode_ce_push12_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma64 c unchanged", push[16], 0x535155a5u);
}

static void test_ce_push12_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 dma64", osvgpu_encode_ce_push12_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push12 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push12 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push12 dma64 out", push[6], 0x00500200u);
    expect_u32("ce push12 dma64 pitch", push[7], 64u);
    expect_u32("ce push12 dma64 length", push[9], 64u);
    expect_u32("ce push12 dma64 lines", push[10], 1u);
    expect_u32("ce push12 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push12 dma64 sema b", push[15], 0x00500180u);
    expect_u32("ce push12 dma64 sema c", push[16], 0x535155a5u);
    expect_u32("ce push12 dma64 gp0", gp[0], 0x00500110u);
    expect_u32("ce push12 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 dma64 off", OSVGPU_CE_PUSH12_DMA64_OFF, 0x110u);
    expect_u32("ce push12 dma64 dst", OSVGPU_CE_PUSH12_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push12 dma64 sema cpu", OSVGPU_CE_PUSH12_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push12 dma64 put", OSVGPU_CE_PUSH12_DMA64_GPPUT, 101u);
    expect_int("ce push12 dma64 null", osvgpu_encode_ce_push12_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 dma still encodes", osvgpu_encode_ce_push12_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma c unchanged", push[16], 0x535155a4u);
}

static void test_ce_push15_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 tail",
               osvgpu_encode_ce_push15_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push15 tail set", push[0], 0x20018000u);
    expect_u32("ce push15 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 tail in", push[4], 0x005c0d00u);
    expect_u32("ce push15 tail out", push[6], 0x005c0f00u);
    expect_u32("ce push15 tail pitch", push[7], 256u);
    expect_u32("ce push15 tail length", push[9], 256u);
    expect_u32("ce push15 tail lines", push[10], 1u);
    expect_u32("ce push15 tail launch", push[12], 0x00000185u);
    expect_u32("ce push15 tail sema b", push[15], 0x005c0e80u);
    expect_u32("ce push15 tail sema c", push[16], 0x535155c2u);
    expect_u32("ce push15 tail gp0", gp[0], 0x005c0e00u);
    expect_u32("ce push15 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 tail off", OSVGPU_CE_PUSH15_TAIL_OFF, 0xe00u);
    expect_u32("ce push15 tail dst", OSVGPU_CE_PUSH15_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push15 tail sema cpu", OSVGPU_CE_PUSH15_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push15 tail put", OSVGPU_CE_PUSH15_TAIL_GPPUT, 130u);
    expect_int("ce push15 tail null", osvgpu_encode_ce_push15_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 tail still encodes",
               osvgpu_encode_ce_push14_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push14 tail c unchanged", push[16], 0x535155bau);
}

static void test_ce_push14_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 tail",
               osvgpu_encode_ce_push14_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push14 tail set", push[0], 0x20018000u);
    expect_u32("ce push14 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 tail in", push[4], 0x00580d00u);
    expect_u32("ce push14 tail out", push[6], 0x00580f00u);
    expect_u32("ce push14 tail pitch", push[7], 256u);
    expect_u32("ce push14 tail length", push[9], 256u);
    expect_u32("ce push14 tail lines", push[10], 1u);
    expect_u32("ce push14 tail launch", push[12], 0x00000185u);
    expect_u32("ce push14 tail sema b", push[15], 0x00580e80u);
    expect_u32("ce push14 tail sema c", push[16], 0x535155bau);
    expect_u32("ce push14 tail gp0", gp[0], 0x00580e00u);
    expect_u32("ce push14 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 tail off", OSVGPU_CE_PUSH14_TAIL_OFF, 0xe00u);
    expect_u32("ce push14 tail dst", OSVGPU_CE_PUSH14_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push14 tail sema cpu", OSVGPU_CE_PUSH14_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push14 tail put", OSVGPU_CE_PUSH14_TAIL_GPPUT, 122u);
    expect_int("ce push14 tail null", osvgpu_encode_ce_push14_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 tail still encodes",
               osvgpu_encode_ce_push13_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push13 tail c unchanged", push[16], 0x535155b2u);
}

static void test_ce_push13_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 tail",
               osvgpu_encode_ce_push13_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push13 tail set", push[0], 0x20018000u);
    expect_u32("ce push13 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 tail in", push[4], 0x00540d00u);
    expect_u32("ce push13 tail out", push[6], 0x00540f00u);
    expect_u32("ce push13 tail pitch", push[7], 256u);
    expect_u32("ce push13 tail length", push[9], 256u);
    expect_u32("ce push13 tail lines", push[10], 1u);
    expect_u32("ce push13 tail launch", push[12], 0x00000185u);
    expect_u32("ce push13 tail sema b", push[15], 0x00540e80u);
    expect_u32("ce push13 tail sema c", push[16], 0x535155b2u);
    expect_u32("ce push13 tail gp0", gp[0], 0x00540e00u);
    expect_u32("ce push13 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 tail off", OSVGPU_CE_PUSH13_TAIL_OFF, 0xe00u);
    expect_u32("ce push13 tail dst", OSVGPU_CE_PUSH13_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push13 tail sema cpu", OSVGPU_CE_PUSH13_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push13 tail put", OSVGPU_CE_PUSH13_TAIL_GPPUT, 114u);
    expect_int("ce push13 tail null", osvgpu_encode_ce_push13_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 src256 still encodes",
               osvgpu_encode_ce_push13_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push13 src256 c unchanged", push[16], 0x535155b1u);
}

static void test_ce_push19_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 tail",
               osvgpu_encode_ce_push19_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push19 tail set", push[0], 0x20018000u);
    expect_u32("ce push19 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 tail in", push[4], 0x006c0d00u);
    expect_u32("ce push19 tail out", push[6], 0x006c0f00u);
    expect_u32("ce push19 tail pitch", push[7], 256u);
    expect_u32("ce push19 tail length", push[9], 256u);
    expect_u32("ce push19 tail lines", push[10], 1u);
    expect_u32("ce push19 tail launch", push[12], 0x00000185u);
    expect_u32("ce push19 tail sema b", push[15], 0x006c0e80u);
    expect_u32("ce push19 tail sema c", push[16], 0x535155e2u);
    expect_u32("ce push19 tail gp0", gp[0], 0x006c0e00u);
    expect_u32("ce push19 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 tail off", OSVGPU_CE_PUSH19_TAIL_OFF, 0xe00u);
    expect_u32("ce push19 tail dst", OSVGPU_CE_PUSH19_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push19 tail sema cpu", OSVGPU_CE_PUSH19_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push19 tail put", OSVGPU_CE_PUSH19_TAIL_GPPUT, 162u);
    expect_int("ce push19 tail null", osvgpu_encode_ce_push19_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 src256 still encodes",
               osvgpu_encode_ce_push18_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push18 src256 c unchanged", push[16], 0x535155d9u);
}
static void test_ce_push18_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 tail",
               osvgpu_encode_ce_push18_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push18 tail set", push[0], 0x20018000u);
    expect_u32("ce push18 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 tail in", push[4], 0x00680d00u);
    expect_u32("ce push18 tail out", push[6], 0x00680f00u);
    expect_u32("ce push18 tail pitch", push[7], 256u);
    expect_u32("ce push18 tail length", push[9], 256u);
    expect_u32("ce push18 tail lines", push[10], 1u);
    expect_u32("ce push18 tail launch", push[12], 0x00000185u);
    expect_u32("ce push18 tail sema b", push[15], 0x00680e80u);
    expect_u32("ce push18 tail sema c", push[16], 0x535155dau);
    expect_u32("ce push18 tail gp0", gp[0], 0x00680e00u);
    expect_u32("ce push18 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 tail off", OSVGPU_CE_PUSH18_TAIL_OFF, 0xe00u);
    expect_u32("ce push18 tail dst", OSVGPU_CE_PUSH18_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push18 tail sema cpu", OSVGPU_CE_PUSH18_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push18 tail put", OSVGPU_CE_PUSH18_TAIL_GPPUT, 154u);
    expect_int("ce push18 tail null", osvgpu_encode_ce_push18_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 src256 still encodes",
               osvgpu_encode_ce_push18_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push18 src256 c unchanged", push[16], 0x535155d9u);
}static void test_ce_push17_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 tail",
               osvgpu_encode_ce_push17_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push17 tail set", push[0], 0x20018000u);
    expect_u32("ce push17 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 tail in", push[4], 0x00640d00u);
    expect_u32("ce push17 tail out", push[6], 0x00640f00u);
    expect_u32("ce push17 tail pitch", push[7], 256u);
    expect_u32("ce push17 tail length", push[9], 256u);
    expect_u32("ce push17 tail lines", push[10], 1u);
    expect_u32("ce push17 tail launch", push[12], 0x00000185u);
    expect_u32("ce push17 tail sema b", push[15], 0x00640e80u);
    expect_u32("ce push17 tail sema c", push[16], 0x535155d2u);
    expect_u32("ce push17 tail gp0", gp[0], 0x00640e00u);
    expect_u32("ce push17 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 tail off", OSVGPU_CE_PUSH17_TAIL_OFF, 0xe00u);
    expect_u32("ce push17 tail dst", OSVGPU_CE_PUSH17_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push17 tail sema cpu", OSVGPU_CE_PUSH17_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push17 tail put", OSVGPU_CE_PUSH17_TAIL_GPPUT, 146u);
    expect_int("ce push17 tail null", osvgpu_encode_ce_push17_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 src256 still encodes",
               osvgpu_encode_ce_push17_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push17 src256 c unchanged", push[16], 0x535155d1u);
}
static void test_ce_push16_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 tail",
               osvgpu_encode_ce_push16_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push16 tail set", push[0], 0x20018000u);
    expect_u32("ce push16 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 tail in", push[4], 0x00600d00u);
    expect_u32("ce push16 tail out", push[6], 0x00600f00u);
    expect_u32("ce push16 tail pitch", push[7], 256u);
    expect_u32("ce push16 tail length", push[9], 256u);
    expect_u32("ce push16 tail lines", push[10], 1u);
    expect_u32("ce push16 tail launch", push[12], 0x00000185u);
    expect_u32("ce push16 tail sema b", push[15], 0x00600e80u);
    expect_u32("ce push16 tail sema c", push[16], 0x535155cau);
    expect_u32("ce push16 tail gp0", gp[0], 0x00600e00u);
    expect_u32("ce push16 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 tail off", OSVGPU_CE_PUSH16_TAIL_OFF, 0xe00u);
    expect_u32("ce push16 tail dst", OSVGPU_CE_PUSH16_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push16 tail sema cpu", OSVGPU_CE_PUSH16_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push16 tail put", OSVGPU_CE_PUSH16_TAIL_GPPUT, 138u);
    expect_int("ce push16 tail null", osvgpu_encode_ce_push16_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 src256 still encodes",
               osvgpu_encode_ce_push16_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push16 src256 c unchanged", push[16], 0x535155c9u);
}

static void test_ce_push19_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 src256",
               osvgpu_encode_ce_push19_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push19 src256 set", push[0], 0x20018000u);
    expect_u32("ce push19 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 src256 in", push[4], 0x006c0a00u);
    expect_u32("ce push19 src256 out", push[6], 0x006c0d00u);
    expect_u32("ce push19 src256 pitch", push[7], 256u);
    expect_u32("ce push19 src256 length", push[9], 256u);
    expect_u32("ce push19 src256 lines", push[10], 1u);
    expect_u32("ce push19 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push19 src256 sema b", push[15], 0x006c0c80u);
    expect_u32("ce push19 src256 sema c", push[16], 0x535155e1u);
    expect_u32("ce push19 src256 gp0", gp[0], 0x006c0c00u);
    expect_u32("ce push19 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 src256 off", OSVGPU_CE_PUSH19_SRC256_OFF, 0xc00u);
    expect_u32("ce push19 src256 dst", OSVGPU_CE_PUSH19_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push19 src256 sema cpu", OSVGPU_CE_PUSH19_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push19 src256 put", OSVGPU_CE_PUSH19_SRC256_GPPUT, 161u);
    expect_int("ce push19 src256 null", osvgpu_encode_ce_push19_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 src256 still encodes",
               osvgpu_encode_ce_push18_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push18 src256 c unchanged", push[16], 0x535155d9u);
}
static void test_ce_push18_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 src256",
               osvgpu_encode_ce_push18_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push18 src256 set", push[0], 0x20018000u);
    expect_u32("ce push18 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 src256 in", push[4], 0x00680a00u);
    expect_u32("ce push18 src256 out", push[6], 0x00680d00u);
    expect_u32("ce push18 src256 pitch", push[7], 256u);
    expect_u32("ce push18 src256 length", push[9], 256u);
    expect_u32("ce push18 src256 lines", push[10], 1u);
    expect_u32("ce push18 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push18 src256 sema b", push[15], 0x00680c80u);
    expect_u32("ce push18 src256 sema c", push[16], 0x535155d9u);
    expect_u32("ce push18 src256 gp0", gp[0], 0x00680c00u);
    expect_u32("ce push18 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 src256 off", OSVGPU_CE_PUSH18_SRC256_OFF, 0xc00u);
    expect_u32("ce push18 src256 dst", OSVGPU_CE_PUSH18_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push18 src256 sema cpu", OSVGPU_CE_PUSH18_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push18 src256 put", OSVGPU_CE_PUSH18_SRC256_GPPUT, 153u);
    expect_int("ce push18 src256 null", osvgpu_encode_ce_push18_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 src256 still encodes",
               osvgpu_encode_ce_push17_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push17 src256 c unchanged", push[16], 0x535155d1u);
}
static void test_ce_push17_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 src256",
               osvgpu_encode_ce_push17_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push17 src256 set", push[0], 0x20018000u);
    expect_u32("ce push17 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 src256 in", push[4], 0x00640a00u);
    expect_u32("ce push17 src256 out", push[6], 0x00640d00u);
    expect_u32("ce push17 src256 pitch", push[7], 256u);
    expect_u32("ce push17 src256 length", push[9], 256u);
    expect_u32("ce push17 src256 lines", push[10], 1u);
    expect_u32("ce push17 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push17 src256 sema b", push[15], 0x00640c80u);
    expect_u32("ce push17 src256 sema c", push[16], 0x535155d1u);
    expect_u32("ce push17 src256 gp0", gp[0], 0x00640c00u);
    expect_u32("ce push17 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 src256 off", OSVGPU_CE_PUSH17_SRC256_OFF, 0xc00u);
    expect_u32("ce push17 src256 dst", OSVGPU_CE_PUSH17_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push17 src256 sema cpu", OSVGPU_CE_PUSH17_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push17 src256 put", OSVGPU_CE_PUSH17_SRC256_GPPUT, 145u);
    expect_int("ce push17 src256 null", osvgpu_encode_ce_push17_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 src256 still encodes",
               osvgpu_encode_ce_push16_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push16 src256 c unchanged", push[16], 0x535155c9u);
}
static void test_ce_push16_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 src256",
               osvgpu_encode_ce_push16_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push16 src256 set", push[0], 0x20018000u);
    expect_u32("ce push16 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 src256 in", push[4], 0x00600a00u);
    expect_u32("ce push16 src256 out", push[6], 0x00600d00u);
    expect_u32("ce push16 src256 pitch", push[7], 256u);
    expect_u32("ce push16 src256 length", push[9], 256u);
    expect_u32("ce push16 src256 lines", push[10], 1u);
    expect_u32("ce push16 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push16 src256 sema b", push[15], 0x00600c80u);
    expect_u32("ce push16 src256 sema c", push[16], 0x535155c9u);
    expect_u32("ce push16 src256 gp0", gp[0], 0x00600c00u);
    expect_u32("ce push16 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 src256 off", OSVGPU_CE_PUSH16_SRC256_OFF, 0xc00u);
    expect_u32("ce push16 src256 dst", OSVGPU_CE_PUSH16_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push16 src256 sema cpu", OSVGPU_CE_PUSH16_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push16 src256 put", OSVGPU_CE_PUSH16_SRC256_GPPUT, 137u);
    expect_int("ce push16 src256 null", osvgpu_encode_ce_push16_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 src256 still encodes",
               osvgpu_encode_ce_push15_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push15 src256 c unchanged", push[16], 0x535155c1u);
}
static void test_ce_push15_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 src256",
               osvgpu_encode_ce_push15_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push15 src256 set", push[0], 0x20018000u);
    expect_u32("ce push15 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 src256 in", push[4], 0x005c0a00u);
    expect_u32("ce push15 src256 out", push[6], 0x005c0d00u);
    expect_u32("ce push15 src256 pitch", push[7], 256u);
    expect_u32("ce push15 src256 length", push[9], 256u);
    expect_u32("ce push15 src256 lines", push[10], 1u);
    expect_u32("ce push15 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push15 src256 sema b", push[15], 0x005c0c80u);
    expect_u32("ce push15 src256 sema c", push[16], 0x535155c1u);
    expect_u32("ce push15 src256 gp0", gp[0], 0x005c0c00u);
    expect_u32("ce push15 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 src256 off", OSVGPU_CE_PUSH15_SRC256_OFF, 0xc00u);
    expect_u32("ce push15 src256 dst", OSVGPU_CE_PUSH15_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push15 src256 sema cpu", OSVGPU_CE_PUSH15_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push15 src256 put", OSVGPU_CE_PUSH15_SRC256_GPPUT, 129u);
    expect_int("ce push15 src256 null", osvgpu_encode_ce_push15_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 src256 still encodes",
               osvgpu_encode_ce_push14_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push14 src256 c unchanged", push[16], 0x535155b9u);
}
static void test_ce_push14_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 src256",
               osvgpu_encode_ce_push14_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push14 src256 set", push[0], 0x20018000u);
    expect_u32("ce push14 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 src256 in", push[4], 0x00580a00u);
    expect_u32("ce push14 src256 out", push[6], 0x00580d00u);
    expect_u32("ce push14 src256 pitch", push[7], 256u);
    expect_u32("ce push14 src256 length", push[9], 256u);
    expect_u32("ce push14 src256 lines", push[10], 1u);
    expect_u32("ce push14 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push14 src256 sema b", push[15], 0x00580c80u);
    expect_u32("ce push14 src256 sema c", push[16], 0x535155b9u);
    expect_u32("ce push14 src256 gp0", gp[0], 0x00580c00u);
    expect_u32("ce push14 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 src256 off", OSVGPU_CE_PUSH14_SRC256_OFF, 0xc00u);
    expect_u32("ce push14 src256 dst", OSVGPU_CE_PUSH14_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push14 src256 sema cpu", OSVGPU_CE_PUSH14_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push14 src256 put", OSVGPU_CE_PUSH14_SRC256_GPPUT, 121u);
    expect_int("ce push14 src256 null", osvgpu_encode_ce_push14_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 src256 still encodes",
               osvgpu_encode_ce_push13_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push13 src256 c unchanged", push[16], 0x535155b1u);
}

static void test_ce_push13_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 src256",
               osvgpu_encode_ce_push13_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push13 src256 set", push[0], 0x20018000u);
    expect_u32("ce push13 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 src256 in", push[4], 0x00540a00u);
    expect_u32("ce push13 src256 out", push[6], 0x00540d00u);
    expect_u32("ce push13 src256 pitch", push[7], 256u);
    expect_u32("ce push13 src256 length", push[9], 256u);
    expect_u32("ce push13 src256 lines", push[10], 1u);
    expect_u32("ce push13 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push13 src256 sema b", push[15], 0x00540c80u);
    expect_u32("ce push13 src256 sema c", push[16], 0x535155b1u);
    expect_u32("ce push13 src256 gp0", gp[0], 0x00540c00u);
    expect_u32("ce push13 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 src256 off", OSVGPU_CE_PUSH13_SRC256_OFF, 0xc00u);
    expect_u32("ce push13 src256 dst", OSVGPU_CE_PUSH13_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push13 src256 sema cpu", OSVGPU_CE_PUSH13_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push13 src256 put", OSVGPU_CE_PUSH13_SRC256_GPPUT, 113u);
    expect_int("ce push13 src256 null", osvgpu_encode_ce_push13_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 src512 still encodes",
               osvgpu_encode_ce_push13_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push13 src512 c unchanged", push[16], 0x535155b0u);
}

static void test_ce_push19_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 src512", osvgpu_encode_ce_push19_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push19 src512 set", push[0], 0x20018000u);
    expect_u32("ce push19 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 src512 in", push[4], 0x006c0500u);
    expect_u32("ce push19 src512 out", push[6], 0x006c0a00u);
    expect_u32("ce push19 src512 pitch", push[7], 512u);
    expect_u32("ce push19 src512 length", push[9], 512u);
    expect_u32("ce push19 src512 lines", push[10], 1u);
    expect_u32("ce push19 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push19 src512 sema b", push[15], 0x006c0980u);
    expect_u32("ce push19 src512 sema c", push[16], 0x535155e0u);
    expect_u32("ce push19 src512 gp0", gp[0], 0x006c0900u);
    expect_u32("ce push19 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 src512 off", OSVGPU_CE_PUSH19_SRC512_OFF, 0x900u);
    expect_u32("ce push19 src512 dst", OSVGPU_CE_PUSH19_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push19 src512 sema cpu", OSVGPU_CE_PUSH19_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push19 src512 put", OSVGPU_CE_PUSH19_SRC512_GPPUT, 160u);
    expect_int("ce push19 src512 null", osvgpu_encode_ce_push19_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 src512 still encodes", osvgpu_encode_ce_push18_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push18 src512 c unchanged", push[16], 0x535155d8u);
}
static void test_ce_push18_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 src512", osvgpu_encode_ce_push18_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push18 src512 set", push[0], 0x20018000u);
    expect_u32("ce push18 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 src512 in", push[4], 0x00680500u);
    expect_u32("ce push18 src512 out", push[6], 0x00680a00u);
    expect_u32("ce push18 src512 pitch", push[7], 512u);
    expect_u32("ce push18 src512 length", push[9], 512u);
    expect_u32("ce push18 src512 lines", push[10], 1u);
    expect_u32("ce push18 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push18 src512 sema b", push[15], 0x00680980u);
    expect_u32("ce push18 src512 sema c", push[16], 0x535155d8u);
    expect_u32("ce push18 src512 gp0", gp[0], 0x00680900u);
    expect_u32("ce push18 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 src512 off", OSVGPU_CE_PUSH18_SRC512_OFF, 0x900u);
    expect_u32("ce push18 src512 dst", OSVGPU_CE_PUSH18_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push18 src512 sema cpu", OSVGPU_CE_PUSH18_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push18 src512 put", OSVGPU_CE_PUSH18_SRC512_GPPUT, 152u);
    expect_int("ce push18 src512 null", osvgpu_encode_ce_push18_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 src512 still encodes", osvgpu_encode_ce_push17_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push17 src512 c unchanged", push[16], 0x535155d0u);
}

static void test_ce_push17_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 src512", osvgpu_encode_ce_push17_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push17 src512 set", push[0], 0x20018000u);
    expect_u32("ce push17 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 src512 in", push[4], 0x00640500u);
    expect_u32("ce push17 src512 out", push[6], 0x00640a00u);
    expect_u32("ce push17 src512 pitch", push[7], 512u);
    expect_u32("ce push17 src512 length", push[9], 512u);
    expect_u32("ce push17 src512 lines", push[10], 1u);
    expect_u32("ce push17 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push17 src512 sema b", push[15], 0x00640980u);
    expect_u32("ce push17 src512 sema c", push[16], 0x535155d0u);
    expect_u32("ce push17 src512 gp0", gp[0], 0x00640900u);
    expect_u32("ce push17 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 src512 off", OSVGPU_CE_PUSH17_SRC512_OFF, 0x900u);
    expect_u32("ce push17 src512 dst", OSVGPU_CE_PUSH17_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push17 src512 sema cpu", OSVGPU_CE_PUSH17_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push17 src512 put", OSVGPU_CE_PUSH17_SRC512_GPPUT, 144u);
    expect_int("ce push17 src512 null", osvgpu_encode_ce_push17_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 src512 still encodes", osvgpu_encode_ce_push16_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push16 src512 c unchanged", push[16], 0x535155c8u);
}
static void test_ce_push16_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 src512", osvgpu_encode_ce_push16_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push16 src512 set", push[0], 0x20018000u);
    expect_u32("ce push16 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 src512 in", push[4], 0x00600500u);
    expect_u32("ce push16 src512 out", push[6], 0x00600a00u);
    expect_u32("ce push16 src512 pitch", push[7], 512u);
    expect_u32("ce push16 src512 length", push[9], 512u);
    expect_u32("ce push16 src512 lines", push[10], 1u);
    expect_u32("ce push16 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push16 src512 sema b", push[15], 0x00600980u);
    expect_u32("ce push16 src512 sema c", push[16], 0x535155c8u);
    expect_u32("ce push16 src512 gp0", gp[0], 0x00600900u);
    expect_u32("ce push16 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 src512 off", OSVGPU_CE_PUSH16_SRC512_OFF, 0x900u);
    expect_u32("ce push16 src512 dst", OSVGPU_CE_PUSH16_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push16 src512 sema cpu", OSVGPU_CE_PUSH16_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push16 src512 put", OSVGPU_CE_PUSH16_SRC512_GPPUT, 136u);
    expect_int("ce push16 src512 null", osvgpu_encode_ce_push16_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 src512 still encodes", osvgpu_encode_ce_push15_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push15 src512 c unchanged", push[16], 0x535155c0u);
}
static void test_ce_push15_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 src512", osvgpu_encode_ce_push15_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push15 src512 set", push[0], 0x20018000u);
    expect_u32("ce push15 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 src512 in", push[4], 0x005c0500u);
    expect_u32("ce push15 src512 out", push[6], 0x005c0a00u);
    expect_u32("ce push15 src512 pitch", push[7], 512u);
    expect_u32("ce push15 src512 length", push[9], 512u);
    expect_u32("ce push15 src512 lines", push[10], 1u);
    expect_u32("ce push15 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push15 src512 sema b", push[15], 0x005c0980u);
    expect_u32("ce push15 src512 sema c", push[16], 0x535155c0u);
    expect_u32("ce push15 src512 gp0", gp[0], 0x005c0900u);
    expect_u32("ce push15 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 src512 off", OSVGPU_CE_PUSH15_SRC512_OFF, 0x900u);
    expect_u32("ce push15 src512 dst", OSVGPU_CE_PUSH15_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push15 src512 sema cpu", OSVGPU_CE_PUSH15_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push15 src512 put", OSVGPU_CE_PUSH15_SRC512_GPPUT, 128u);
    expect_int("ce push15 src512 null", osvgpu_encode_ce_push15_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 src512 still encodes", osvgpu_encode_ce_push14_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push14 src512 c unchanged", push[16], 0x535155b8u);
}
static void test_ce_push14_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 src512", osvgpu_encode_ce_push14_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push14 src512 set", push[0], 0x20018000u);
    expect_u32("ce push14 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 src512 in", push[4], 0x00580500u);
    expect_u32("ce push14 src512 out", push[6], 0x00580a00u);
    expect_u32("ce push14 src512 pitch", push[7], 512u);
    expect_u32("ce push14 src512 length", push[9], 512u);
    expect_u32("ce push14 src512 lines", push[10], 1u);
    expect_u32("ce push14 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push14 src512 sema b", push[15], 0x00580980u);
    expect_u32("ce push14 src512 sema c", push[16], 0x535155b8u);
    expect_u32("ce push14 src512 gp0", gp[0], 0x00580900u);
    expect_u32("ce push14 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 src512 off", OSVGPU_CE_PUSH14_SRC512_OFF, 0x900u);
    expect_u32("ce push14 src512 dst", OSVGPU_CE_PUSH14_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push14 src512 sema cpu", OSVGPU_CE_PUSH14_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push14 src512 put", OSVGPU_CE_PUSH14_SRC512_GPPUT, 120u);
    expect_int("ce push14 src512 null", osvgpu_encode_ce_push14_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 src512 still encodes", osvgpu_encode_ce_push13_src512(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 src512 c unchanged", push[16], 0x535155b0u);
}

static void test_ce_push13_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 src512",
               osvgpu_encode_ce_push13_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push13 src512 set", push[0], 0x20018000u);
    expect_u32("ce push13 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 src512 in", push[4], 0x00540500u);
    expect_u32("ce push13 src512 out", push[6], 0x00540a00u);
    expect_u32("ce push13 src512 pitch", push[7], 512u);
    expect_u32("ce push13 src512 length", push[9], 512u);
    expect_u32("ce push13 src512 lines", push[10], 1u);
    expect_u32("ce push13 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push13 src512 sema b", push[15], 0x00540980u);
    expect_u32("ce push13 src512 sema c", push[16], 0x535155b0u);
    expect_u32("ce push13 src512 gp0", gp[0], 0x00540900u);
    expect_u32("ce push13 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 src512 off", OSVGPU_CE_PUSH13_SRC512_OFF, 0x900u);
    expect_u32("ce push13 src512 dst", OSVGPU_CE_PUSH13_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push13 src512 sema cpu", OSVGPU_CE_PUSH13_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push13 src512 put", OSVGPU_CE_PUSH13_SRC512_GPPUT, 112u);
    expect_int("ce push13 src512 null", osvgpu_encode_ce_push13_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma1024 still encodes",
               osvgpu_encode_ce_push13_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push13 dma1024 c unchanged", push[16], 0x535155afu);
}

static void test_ce_push19_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 dma1024", osvgpu_encode_ce_push19_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push19 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push19 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push19 dma1024 out", push[6], 0x006c0500u);
    expect_u32("ce push19 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push19 dma1024 length", push[9], 1024u);
    expect_u32("ce push19 dma1024 lines", push[10], 1u);
    expect_u32("ce push19 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push19 dma1024 sema b", push[15], 0x006c0480u);
    expect_u32("ce push19 dma1024 sema c", push[16], 0x535155dfu);
    expect_u32("ce push19 dma1024 gp0", gp[0], 0x006c0400u);
    expect_u32("ce push19 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 dma1024 off", OSVGPU_CE_PUSH19_DMA1024_OFF, 0x400u);
    expect_u32("ce push19 dma1024 dst", OSVGPU_CE_PUSH19_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push19 dma1024 sema cpu", OSVGPU_CE_PUSH19_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push19 dma1024 put", OSVGPU_CE_PUSH19_DMA1024_GPPUT, 159u);
    expect_int("ce push19 dma1024 null", osvgpu_encode_ce_push19_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 dma1024 still encodes", osvgpu_encode_ce_push18_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push18 dma1024 c unchanged", push[16], 0x535155d7u);
}
static void test_ce_push18_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 dma1024", osvgpu_encode_ce_push18_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push18 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push18 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push18 dma1024 out", push[6], 0x00680500u);
    expect_u32("ce push18 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push18 dma1024 length", push[9], 1024u);
    expect_u32("ce push18 dma1024 lines", push[10], 1u);
    expect_u32("ce push18 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push18 dma1024 sema b", push[15], 0x00680480u);
    expect_u32("ce push18 dma1024 sema c", push[16], 0x535155d7u);
    expect_u32("ce push18 dma1024 gp0", gp[0], 0x00680400u);
    expect_u32("ce push18 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 dma1024 off", OSVGPU_CE_PUSH18_DMA1024_OFF, 0x400u);
    expect_u32("ce push18 dma1024 dst", OSVGPU_CE_PUSH18_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push18 dma1024 sema cpu", OSVGPU_CE_PUSH18_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push18 dma1024 put", OSVGPU_CE_PUSH18_DMA1024_GPPUT, 151u);
    expect_int("ce push18 dma1024 null", osvgpu_encode_ce_push18_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 dma1024 still encodes", osvgpu_encode_ce_push17_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push17 dma1024 c unchanged", push[16], 0x535155cfu);
}

static void test_ce_push17_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 dma1024", osvgpu_encode_ce_push17_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push17 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push17 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push17 dma1024 out", push[6], 0x00640500u);
    expect_u32("ce push17 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push17 dma1024 length", push[9], 1024u);
    expect_u32("ce push17 dma1024 lines", push[10], 1u);
    expect_u32("ce push17 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push17 dma1024 sema b", push[15], 0x00640480u);
    expect_u32("ce push17 dma1024 sema c", push[16], 0x535155cfu);
    expect_u32("ce push17 dma1024 gp0", gp[0], 0x00640400u);
    expect_u32("ce push17 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 dma1024 off", OSVGPU_CE_PUSH17_DMA1024_OFF, 0x400u);
    expect_u32("ce push17 dma1024 dst", OSVGPU_CE_PUSH17_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push17 dma1024 sema cpu", OSVGPU_CE_PUSH17_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push17 dma1024 put", OSVGPU_CE_PUSH17_DMA1024_GPPUT, 143u);
    expect_int("ce push17 dma1024 null", osvgpu_encode_ce_push17_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 dma1024 still encodes", osvgpu_encode_ce_push16_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push16 dma1024 c unchanged", push[16], 0x535155c7u);
}

static void test_ce_push16_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 dma1024", osvgpu_encode_ce_push16_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push16 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push16 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push16 dma1024 out", push[6], 0x00600500u);
    expect_u32("ce push16 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push16 dma1024 length", push[9], 1024u);
    expect_u32("ce push16 dma1024 lines", push[10], 1u);
    expect_u32("ce push16 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push16 dma1024 sema b", push[15], 0x00600480u);
    expect_u32("ce push16 dma1024 sema c", push[16], 0x535155c7u);
    expect_u32("ce push16 dma1024 gp0", gp[0], 0x00600400u);
    expect_u32("ce push16 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 dma1024 off", OSVGPU_CE_PUSH16_DMA1024_OFF, 0x400u);
    expect_u32("ce push16 dma1024 dst", OSVGPU_CE_PUSH16_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push16 dma1024 sema cpu", OSVGPU_CE_PUSH16_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push16 dma1024 put", OSVGPU_CE_PUSH16_DMA1024_GPPUT, 135u);
    expect_int("ce push16 dma1024 null", osvgpu_encode_ce_push16_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 dma1024 still encodes", osvgpu_encode_ce_push15_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push15 dma1024 c unchanged", push[16], 0x535155bfu);
}

static void test_ce_push15_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 dma1024", osvgpu_encode_ce_push15_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push15 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push15 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push15 dma1024 out", push[6], 0x005c0500u);
    expect_u32("ce push15 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push15 dma1024 length", push[9], 1024u);
    expect_u32("ce push15 dma1024 lines", push[10], 1u);
    expect_u32("ce push15 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push15 dma1024 sema b", push[15], 0x005c0480u);
    expect_u32("ce push15 dma1024 sema c", push[16], 0x535155bfu);
    expect_u32("ce push15 dma1024 gp0", gp[0], 0x005c0400u);
    expect_u32("ce push15 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 dma1024 off", OSVGPU_CE_PUSH15_DMA1024_OFF, 0x400u);
    expect_u32("ce push15 dma1024 dst", OSVGPU_CE_PUSH15_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push15 dma1024 sema cpu", OSVGPU_CE_PUSH15_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push15 dma1024 put", OSVGPU_CE_PUSH15_DMA1024_GPPUT, 127u);
    expect_int("ce push15 dma1024 null", osvgpu_encode_ce_push15_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 dma1024 still encodes", osvgpu_encode_ce_push14_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push14 dma1024 c unchanged", push[16], 0x535155b7u);
}

static void test_ce_push14_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 dma1024", osvgpu_encode_ce_push14_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push14 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push14 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push14 dma1024 out", push[6], 0x00580500u);
    expect_u32("ce push14 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push14 dma1024 length", push[9], 1024u);
    expect_u32("ce push14 dma1024 lines", push[10], 1u);
    expect_u32("ce push14 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push14 dma1024 sema b", push[15], 0x00580480u);
    expect_u32("ce push14 dma1024 sema c", push[16], 0x535155b7u);
    expect_u32("ce push14 dma1024 gp0", gp[0], 0x00580400u);
    expect_u32("ce push14 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 dma1024 off", OSVGPU_CE_PUSH14_DMA1024_OFF, 0x400u);
    expect_u32("ce push14 dma1024 dst", OSVGPU_CE_PUSH14_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push14 dma1024 sema cpu", OSVGPU_CE_PUSH14_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push14 dma1024 put", OSVGPU_CE_PUSH14_DMA1024_GPPUT, 119u);
    expect_int("ce push14 dma1024 null", osvgpu_encode_ce_push14_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma1024 still encodes", osvgpu_encode_ce_push13_dma1024(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 dma1024 c unchanged", push[16], 0x535155afu);
}

static void test_ce_push13_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 dma1024",
               osvgpu_encode_ce_push13_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push13 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push13 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push13 dma1024 out", push[6], 0x00540500u);
    expect_u32("ce push13 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push13 dma1024 length", push[9], 1024u);
    expect_u32("ce push13 dma1024 lines", push[10], 1u);
    expect_u32("ce push13 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push13 dma1024 sema b", push[15], 0x00540480u);
    expect_u32("ce push13 dma1024 sema c", push[16], 0x535155afu);
    expect_u32("ce push13 dma1024 gp0", gp[0], 0x00540400u);
    expect_u32("ce push13 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 dma1024 off", OSVGPU_CE_PUSH13_DMA1024_OFF, 0x400u);
    expect_u32("ce push13 dma1024 dst", OSVGPU_CE_PUSH13_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push13 dma1024 sema cpu", OSVGPU_CE_PUSH13_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push13 dma1024 put", OSVGPU_CE_PUSH13_DMA1024_GPPUT, 111u);
    expect_int("ce push13 dma1024 null", osvgpu_encode_ce_push13_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma256 still encodes",
               osvgpu_encode_ce_push13_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push13 dma256 c unchanged", push[16], 0x535155aeu);
}

static void test_ce_push19_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 dma256", osvgpu_encode_ce_push19_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push19 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push19 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push19 dma256 out", push[6], 0x006c0300u);
    expect_u32("ce push19 dma256 pitch", push[7], 256u);
    expect_u32("ce push19 dma256 length", push[9], 256u);
    expect_u32("ce push19 dma256 lines", push[10], 1u);
    expect_u32("ce push19 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push19 dma256 sema b", push[15], 0x006c02c0u);
    expect_u32("ce push19 dma256 sema c", push[16], 0x535155deu);
    expect_u32("ce push19 dma256 gp0", gp[0], 0x006c0240u);
    expect_u32("ce push19 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 dma256 off", OSVGPU_CE_PUSH19_DMA256_OFF, 0x240u);
    expect_u32("ce push19 dma256 dst", OSVGPU_CE_PUSH19_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push19 dma256 sema cpu", OSVGPU_CE_PUSH19_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push19 dma256 put", OSVGPU_CE_PUSH19_DMA256_GPPUT, 158u);
    expect_int("ce push19 dma256 null", osvgpu_encode_ce_push19_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 dma256 still encodes", osvgpu_encode_ce_push18_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push18 dma256 c unchanged", push[16], 0x535155d6u);
}
static void test_ce_push18_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 dma256", osvgpu_encode_ce_push18_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push18 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push18 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push18 dma256 out", push[6], 0x00680300u);
    expect_u32("ce push18 dma256 pitch", push[7], 256u);
    expect_u32("ce push18 dma256 length", push[9], 256u);
    expect_u32("ce push18 dma256 lines", push[10], 1u);
    expect_u32("ce push18 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push18 dma256 sema b", push[15], 0x006802c0u);
    expect_u32("ce push18 dma256 sema c", push[16], 0x535155d6u);
    expect_u32("ce push18 dma256 gp0", gp[0], 0x00680240u);
    expect_u32("ce push18 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 dma256 off", OSVGPU_CE_PUSH18_DMA256_OFF, 0x240u);
    expect_u32("ce push18 dma256 dst", OSVGPU_CE_PUSH18_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push18 dma256 sema cpu", OSVGPU_CE_PUSH18_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push18 dma256 put", OSVGPU_CE_PUSH18_DMA256_GPPUT, 150u);
    expect_int("ce push18 dma256 null", osvgpu_encode_ce_push18_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 dma256 still encodes", osvgpu_encode_ce_push17_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push17 dma256 c unchanged", push[16], 0x535155ceu);
}

static void test_ce_push17_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 dma256", osvgpu_encode_ce_push17_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push17 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push17 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push17 dma256 out", push[6], 0x00640300u);
    expect_u32("ce push17 dma256 pitch", push[7], 256u);
    expect_u32("ce push17 dma256 length", push[9], 256u);
    expect_u32("ce push17 dma256 lines", push[10], 1u);
    expect_u32("ce push17 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push17 dma256 sema b", push[15], 0x006402c0u);
    expect_u32("ce push17 dma256 sema c", push[16], 0x535155ceu);
    expect_u32("ce push17 dma256 gp0", gp[0], 0x00640240u);
    expect_u32("ce push17 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 dma256 off", OSVGPU_CE_PUSH17_DMA256_OFF, 0x240u);
    expect_u32("ce push17 dma256 dst", OSVGPU_CE_PUSH17_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push17 dma256 sema cpu", OSVGPU_CE_PUSH17_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push17 dma256 put", OSVGPU_CE_PUSH17_DMA256_GPPUT, 142u);
    expect_int("ce push17 dma256 null", osvgpu_encode_ce_push17_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 dma256 still encodes", osvgpu_encode_ce_push16_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push16 dma256 c unchanged", push[16], 0x535155c6u);
}

static void test_ce_push16_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 dma256", osvgpu_encode_ce_push16_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push16 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push16 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push16 dma256 out", push[6], 0x00600300u);
    expect_u32("ce push16 dma256 pitch", push[7], 256u);
    expect_u32("ce push16 dma256 length", push[9], 256u);
    expect_u32("ce push16 dma256 lines", push[10], 1u);
    expect_u32("ce push16 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push16 dma256 sema b", push[15], 0x006002c0u);
    expect_u32("ce push16 dma256 sema c", push[16], 0x535155c6u);
    expect_u32("ce push16 dma256 gp0", gp[0], 0x00600240u);
    expect_u32("ce push16 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 dma256 off", OSVGPU_CE_PUSH16_DMA256_OFF, 0x240u);
    expect_u32("ce push16 dma256 dst", OSVGPU_CE_PUSH16_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push16 dma256 sema cpu", OSVGPU_CE_PUSH16_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push16 dma256 put", OSVGPU_CE_PUSH16_DMA256_GPPUT, 134u);
    expect_int("ce push16 dma256 null", osvgpu_encode_ce_push16_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 dma256 still encodes", osvgpu_encode_ce_push15_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push15 dma256 c unchanged", push[16], 0x535155beu);
}

static void test_ce_push15_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 dma256", osvgpu_encode_ce_push15_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push15 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push15 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push15 dma256 out", push[6], 0x005c0300u);
    expect_u32("ce push15 dma256 pitch", push[7], 256u);
    expect_u32("ce push15 dma256 length", push[9], 256u);
    expect_u32("ce push15 dma256 lines", push[10], 1u);
    expect_u32("ce push15 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push15 dma256 sema b", push[15], 0x005c02c0u);
    expect_u32("ce push15 dma256 sema c", push[16], 0x535155beu);
    expect_u32("ce push15 dma256 gp0", gp[0], 0x005c0240u);
    expect_u32("ce push15 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 dma256 off", OSVGPU_CE_PUSH15_DMA256_OFF, 0x240u);
    expect_u32("ce push15 dma256 dst", OSVGPU_CE_PUSH15_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push15 dma256 sema cpu", OSVGPU_CE_PUSH15_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push15 dma256 put", OSVGPU_CE_PUSH15_DMA256_GPPUT, 126u);
    expect_int("ce push15 dma256 null", osvgpu_encode_ce_push15_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 dma256 still encodes", osvgpu_encode_ce_push14_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push14 dma256 c unchanged", push[16], 0x535155b6u);
}

static void test_ce_push14_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 dma256", osvgpu_encode_ce_push14_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push14 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push14 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push14 dma256 out", push[6], 0x00580300u);
    expect_u32("ce push14 dma256 pitch", push[7], 256u);
    expect_u32("ce push14 dma256 length", push[9], 256u);
    expect_u32("ce push14 dma256 lines", push[10], 1u);
    expect_u32("ce push14 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push14 dma256 sema b", push[15], 0x005802c0u);
    expect_u32("ce push14 dma256 sema c", push[16], 0x535155b6u);
    expect_u32("ce push14 dma256 gp0", gp[0], 0x00580240u);
    expect_u32("ce push14 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 dma256 off", OSVGPU_CE_PUSH14_DMA256_OFF, 0x240u);
    expect_u32("ce push14 dma256 dst", OSVGPU_CE_PUSH14_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push14 dma256 sema cpu", OSVGPU_CE_PUSH14_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push14 dma256 put", OSVGPU_CE_PUSH14_DMA256_GPPUT, 118u);
    expect_int("ce push14 dma256 null", osvgpu_encode_ce_push14_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma256 still encodes", osvgpu_encode_ce_push13_dma256(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 dma256 c unchanged", push[16], 0x535155aeu);
}

static void test_ce_push13_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 dma256", osvgpu_encode_ce_push13_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push13 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push13 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push13 dma256 out", push[6], 0x00540300u);
    expect_u32("ce push13 dma256 pitch", push[7], 256u);
    expect_u32("ce push13 dma256 length", push[9], 256u);
    expect_u32("ce push13 dma256 lines", push[10], 1u);
    expect_u32("ce push13 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push13 dma256 sema b", push[15], 0x005402c0u);
    expect_u32("ce push13 dma256 sema c", push[16], 0x535155aeu);
    expect_u32("ce push13 dma256 gp0", gp[0], 0x00540240u);
    expect_u32("ce push13 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 dma256 off", OSVGPU_CE_PUSH13_DMA256_OFF, 0x240u);
    expect_u32("ce push13 dma256 dst", OSVGPU_CE_PUSH13_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push13 dma256 sema cpu", OSVGPU_CE_PUSH13_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push13 dma256 put", OSVGPU_CE_PUSH13_DMA256_GPPUT, 110u);
    expect_int("ce push13 dma256 null", osvgpu_encode_ce_push13_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma64 still encodes", osvgpu_encode_ce_push13_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 dma64 c unchanged", push[16], 0x535155adu);
}

static void test_ce_push19_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 dma64", osvgpu_encode_ce_push19_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push19 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push19 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push19 dma64 out", push[6], 0x006c0200u);
    expect_u32("ce push19 dma64 pitch", push[7], 64u);
    expect_u32("ce push19 dma64 length", push[9], 64u);
    expect_u32("ce push19 dma64 lines", push[10], 1u);
    expect_u32("ce push19 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push19 dma64 sema b", push[15], 0x006c0180u);
    expect_u32("ce push19 dma64 sema c", push[16], 0x535155ddu);
    expect_u32("ce push19 dma64 gp0", gp[0], 0x006c0110u);
    expect_u32("ce push19 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 dma64 off", OSVGPU_CE_PUSH19_DMA64_OFF, 0x110u);
    expect_u32("ce push19 dma64 dst", OSVGPU_CE_PUSH19_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push19 dma64 sema cpu", OSVGPU_CE_PUSH19_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push19 dma64 put", OSVGPU_CE_PUSH19_DMA64_GPPUT, 157u);
    expect_int("ce push19 dma64 null", osvgpu_encode_ce_push19_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 dma64 still encodes", osvgpu_encode_ce_push18_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push18 dma64 c unchanged", push[16], 0x535155d5u);
}
static void test_ce_push18_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 dma64", osvgpu_encode_ce_push18_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push18 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push18 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push18 dma64 out", push[6], 0x00680200u);
    expect_u32("ce push18 dma64 pitch", push[7], 64u);
    expect_u32("ce push18 dma64 length", push[9], 64u);
    expect_u32("ce push18 dma64 lines", push[10], 1u);
    expect_u32("ce push18 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push18 dma64 sema b", push[15], 0x00680180u);
    expect_u32("ce push18 dma64 sema c", push[16], 0x535155d5u);
    expect_u32("ce push18 dma64 gp0", gp[0], 0x00680110u);
    expect_u32("ce push18 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 dma64 off", OSVGPU_CE_PUSH18_DMA64_OFF, 0x110u);
    expect_u32("ce push18 dma64 dst", OSVGPU_CE_PUSH18_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push18 dma64 sema cpu", OSVGPU_CE_PUSH18_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push18 dma64 put", OSVGPU_CE_PUSH18_DMA64_GPPUT, 149u);
    expect_int("ce push18 dma64 null", osvgpu_encode_ce_push18_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 dma64 still encodes", osvgpu_encode_ce_push17_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push17 dma64 c unchanged", push[16], 0x535155cdu);
}

static void test_ce_push17_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 dma64", osvgpu_encode_ce_push17_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push17 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push17 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push17 dma64 out", push[6], 0x00640200u);
    expect_u32("ce push17 dma64 pitch", push[7], 64u);
    expect_u32("ce push17 dma64 length", push[9], 64u);
    expect_u32("ce push17 dma64 lines", push[10], 1u);
    expect_u32("ce push17 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push17 dma64 sema b", push[15], 0x00640180u);
    expect_u32("ce push17 dma64 sema c", push[16], 0x535155cdu);
    expect_u32("ce push17 dma64 gp0", gp[0], 0x00640110u);
    expect_u32("ce push17 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 dma64 off", OSVGPU_CE_PUSH17_DMA64_OFF, 0x110u);
    expect_u32("ce push17 dma64 dst", OSVGPU_CE_PUSH17_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push17 dma64 sema cpu", OSVGPU_CE_PUSH17_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push17 dma64 put", OSVGPU_CE_PUSH17_DMA64_GPPUT, 141u);
    expect_int("ce push17 dma64 null", osvgpu_encode_ce_push17_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 dma64 still encodes", osvgpu_encode_ce_push16_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push16 dma64 c unchanged", push[16], 0x535155c5u);
}

static void test_ce_push16_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 dma64", osvgpu_encode_ce_push16_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push16 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push16 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push16 dma64 out", push[6], 0x00600200u);
    expect_u32("ce push16 dma64 pitch", push[7], 64u);
    expect_u32("ce push16 dma64 length", push[9], 64u);
    expect_u32("ce push16 dma64 lines", push[10], 1u);
    expect_u32("ce push16 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push16 dma64 sema b", push[15], 0x00600180u);
    expect_u32("ce push16 dma64 sema c", push[16], 0x535155c5u);
    expect_u32("ce push16 dma64 gp0", gp[0], 0x00600110u);
    expect_u32("ce push16 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 dma64 off", OSVGPU_CE_PUSH16_DMA64_OFF, 0x110u);
    expect_u32("ce push16 dma64 dst", OSVGPU_CE_PUSH16_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push16 dma64 sema cpu", OSVGPU_CE_PUSH16_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push16 dma64 put", OSVGPU_CE_PUSH16_DMA64_GPPUT, 133u);
    expect_int("ce push16 dma64 null", osvgpu_encode_ce_push16_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 dma64 still encodes", osvgpu_encode_ce_push15_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push15 dma64 c unchanged", push[16], 0x535155bdu);
}

static void test_ce_push15_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 dma64", osvgpu_encode_ce_push15_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push15 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push15 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push15 dma64 out", push[6], 0x005c0200u);
    expect_u32("ce push15 dma64 pitch", push[7], 64u);
    expect_u32("ce push15 dma64 length", push[9], 64u);
    expect_u32("ce push15 dma64 lines", push[10], 1u);
    expect_u32("ce push15 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push15 dma64 sema b", push[15], 0x005c0180u);
    expect_u32("ce push15 dma64 sema c", push[16], 0x535155bdu);
    expect_u32("ce push15 dma64 gp0", gp[0], 0x005c0110u);
    expect_u32("ce push15 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 dma64 off", OSVGPU_CE_PUSH15_DMA64_OFF, 0x110u);
    expect_u32("ce push15 dma64 dst", OSVGPU_CE_PUSH15_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push15 dma64 sema cpu", OSVGPU_CE_PUSH15_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push15 dma64 put", OSVGPU_CE_PUSH15_DMA64_GPPUT, 125u);
    expect_int("ce push15 dma64 null", osvgpu_encode_ce_push15_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 dma64 still encodes", osvgpu_encode_ce_push14_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push14 dma64 c unchanged", push[16], 0x535155b5u);
}

static void test_ce_push14_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 dma64", osvgpu_encode_ce_push14_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push14 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push14 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push14 dma64 out", push[6], 0x00580200u);
    expect_u32("ce push14 dma64 pitch", push[7], 64u);
    expect_u32("ce push14 dma64 length", push[9], 64u);
    expect_u32("ce push14 dma64 lines", push[10], 1u);
    expect_u32("ce push14 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push14 dma64 sema b", push[15], 0x00580180u);
    expect_u32("ce push14 dma64 sema c", push[16], 0x535155b5u);
    expect_u32("ce push14 dma64 gp0", gp[0], 0x00580110u);
    expect_u32("ce push14 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 dma64 off", OSVGPU_CE_PUSH14_DMA64_OFF, 0x110u);
    expect_u32("ce push14 dma64 dst", OSVGPU_CE_PUSH14_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push14 dma64 sema cpu", OSVGPU_CE_PUSH14_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push14 dma64 put", OSVGPU_CE_PUSH14_DMA64_GPPUT, 117u);
    expect_int("ce push14 dma64 null", osvgpu_encode_ce_push14_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma64 still encodes", osvgpu_encode_ce_push13_dma64(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 dma64 c unchanged", push[16], 0x535155adu);
}

static void test_ce_push13_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 dma64", osvgpu_encode_ce_push13_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push13 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push13 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push13 dma64 out", push[6], 0x00540200u);
    expect_u32("ce push13 dma64 pitch", push[7], 64u);
    expect_u32("ce push13 dma64 length", push[9], 64u);
    expect_u32("ce push13 dma64 lines", push[10], 1u);
    expect_u32("ce push13 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push13 dma64 sema b", push[15], 0x00540180u);
    expect_u32("ce push13 dma64 sema c", push[16], 0x535155adu);
    expect_u32("ce push13 dma64 gp0", gp[0], 0x00540110u);
    expect_u32("ce push13 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 dma64 off", OSVGPU_CE_PUSH13_DMA64_OFF, 0x110u);
    expect_u32("ce push13 dma64 dst", OSVGPU_CE_PUSH13_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push13 dma64 sema cpu", OSVGPU_CE_PUSH13_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push13 dma64 put", OSVGPU_CE_PUSH13_DMA64_GPPUT, 109u);
    expect_int("ce push13 dma64 null", osvgpu_encode_ce_push13_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma still encodes", osvgpu_encode_ce_push13_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 dma c unchanged", push[16], 0x535155acu);
}

static void test_ce_push19_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 dma", osvgpu_encode_ce_push19_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push19 dma set", push[0], 0x20018000u);
    expect_u32("ce push19 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push19 dma in", push[4], 0x00100000u);
    expect_u32("ce push19 dma out", push[6], 0x006c0100u);
    expect_u32("ce push19 dma pitch", push[7], 16u);
    expect_u32("ce push19 dma length", push[9], 16u);
    expect_u32("ce push19 dma lines", push[10], 1u);
    expect_u32("ce push19 dma launch", push[12], 0x00000185u);
    expect_u32("ce push19 dma sema b", push[15], 0x006c00e0u);
    expect_u32("ce push19 dma sema c", push[16], 0x535155dcu);
    expect_u32("ce push19 dma gp0", gp[0], 0x006c0060u);
    expect_u32("ce push19 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push19 dma off", OSVGPU_CE_PUSH19_DMA_OFF, 0x60u);
    expect_u32("ce push19 dma dst", OSVGPU_CE_PUSH19_DMA_DST_CPU, 0x100u);
    expect_u32("ce push19 dma sema cpu", OSVGPU_CE_PUSH19_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push19 dma put", OSVGPU_CE_PUSH19_DMA_GPPUT, 156u);
    expect_int("ce push19 dma null", osvgpu_encode_ce_push19_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 dma still encodes", osvgpu_encode_ce_push18_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push18 dma c unchanged", push[16], 0x535155d4u);
}
static void test_ce_push18_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 dma", osvgpu_encode_ce_push18_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push18 dma set", push[0], 0x20018000u);
    expect_u32("ce push18 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push18 dma in", push[4], 0x00100000u);
    expect_u32("ce push18 dma out", push[6], 0x00680100u);
    expect_u32("ce push18 dma pitch", push[7], 16u);
    expect_u32("ce push18 dma length", push[9], 16u);
    expect_u32("ce push18 dma lines", push[10], 1u);
    expect_u32("ce push18 dma launch", push[12], 0x00000185u);
    expect_u32("ce push18 dma sema b", push[15], 0x006800e0u);
    expect_u32("ce push18 dma sema c", push[16], 0x535155d4u);
    expect_u32("ce push18 dma gp0", gp[0], 0x00680060u);
    expect_u32("ce push18 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push18 dma off", OSVGPU_CE_PUSH18_DMA_OFF, 0x60u);
    expect_u32("ce push18 dma dst", OSVGPU_CE_PUSH18_DMA_DST_CPU, 0x100u);
    expect_u32("ce push18 dma sema cpu", OSVGPU_CE_PUSH18_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push18 dma put", OSVGPU_CE_PUSH18_DMA_GPPUT, 148u);
    expect_int("ce push18 dma null", osvgpu_encode_ce_push18_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 dma still encodes", osvgpu_encode_ce_push17_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push17 dma c unchanged", push[16], 0x535155ccu);
}

static void test_ce_push17_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 dma", osvgpu_encode_ce_push17_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push17 dma set", push[0], 0x20018000u);
    expect_u32("ce push17 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push17 dma in", push[4], 0x00100000u);
    expect_u32("ce push17 dma out", push[6], 0x00640100u);
    expect_u32("ce push17 dma pitch", push[7], 16u);
    expect_u32("ce push17 dma length", push[9], 16u);
    expect_u32("ce push17 dma lines", push[10], 1u);
    expect_u32("ce push17 dma launch", push[12], 0x00000185u);
    expect_u32("ce push17 dma sema b", push[15], 0x006400e0u);
    expect_u32("ce push17 dma sema c", push[16], 0x535155ccu);
    expect_u32("ce push17 dma gp0", gp[0], 0x00640060u);
    expect_u32("ce push17 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push17 dma off", OSVGPU_CE_PUSH17_DMA_OFF, 0x60u);
    expect_u32("ce push17 dma dst", OSVGPU_CE_PUSH17_DMA_DST_CPU, 0x100u);
    expect_u32("ce push17 dma sema cpu", OSVGPU_CE_PUSH17_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push17 dma put", OSVGPU_CE_PUSH17_DMA_GPPUT, 140u);
    expect_int("ce push17 dma null", osvgpu_encode_ce_push17_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 dma still encodes", osvgpu_encode_ce_push16_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push16 dma c unchanged", push[16], 0x535155c4u);
}

static void test_ce_push16_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 dma", osvgpu_encode_ce_push16_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push16 dma set", push[0], 0x20018000u);
    expect_u32("ce push16 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push16 dma in", push[4], 0x00100000u);
    expect_u32("ce push16 dma out", push[6], 0x00600100u);
    expect_u32("ce push16 dma pitch", push[7], 16u);
    expect_u32("ce push16 dma length", push[9], 16u);
    expect_u32("ce push16 dma lines", push[10], 1u);
    expect_u32("ce push16 dma launch", push[12], 0x00000185u);
    expect_u32("ce push16 dma sema b", push[15], 0x006000e0u);
    expect_u32("ce push16 dma sema c", push[16], 0x535155c4u);
    expect_u32("ce push16 dma gp0", gp[0], 0x00600060u);
    expect_u32("ce push16 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push16 dma off", OSVGPU_CE_PUSH16_DMA_OFF, 0x60u);
    expect_u32("ce push16 dma dst", OSVGPU_CE_PUSH16_DMA_DST_CPU, 0x100u);
    expect_u32("ce push16 dma sema cpu", OSVGPU_CE_PUSH16_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push16 dma put", OSVGPU_CE_PUSH16_DMA_GPPUT, 132u);
    expect_int("ce push16 dma null", osvgpu_encode_ce_push16_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 dma still encodes", osvgpu_encode_ce_push15_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push15 dma c unchanged", push[16], 0x535155bcu);
}

static void test_ce_push15_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 dma", osvgpu_encode_ce_push15_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push15 dma set", push[0], 0x20018000u);
    expect_u32("ce push15 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push15 dma in", push[4], 0x00100000u);
    expect_u32("ce push15 dma out", push[6], 0x005c0100u);
    expect_u32("ce push15 dma pitch", push[7], 16u);
    expect_u32("ce push15 dma length", push[9], 16u);
    expect_u32("ce push15 dma lines", push[10], 1u);
    expect_u32("ce push15 dma launch", push[12], 0x00000185u);
    expect_u32("ce push15 dma sema b", push[15], 0x005c00e0u);
    expect_u32("ce push15 dma sema c", push[16], 0x535155bcu);
    expect_u32("ce push15 dma gp0", gp[0], 0x005c0060u);
    expect_u32("ce push15 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push15 dma off", OSVGPU_CE_PUSH15_DMA_OFF, 0x60u);
    expect_u32("ce push15 dma dst", OSVGPU_CE_PUSH15_DMA_DST_CPU, 0x100u);
    expect_u32("ce push15 dma sema cpu", OSVGPU_CE_PUSH15_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push15 dma put", OSVGPU_CE_PUSH15_DMA_GPPUT, 124u);
    expect_int("ce push15 dma null", osvgpu_encode_ce_push15_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 dma still encodes", osvgpu_encode_ce_push14_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push14 dma c unchanged", push[16], 0x535155b4u);
}

static void test_ce_push14_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 dma", osvgpu_encode_ce_push14_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push14 dma set", push[0], 0x20018000u);
    expect_u32("ce push14 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push14 dma in", push[4], 0x00100000u);
    expect_u32("ce push14 dma out", push[6], 0x00580100u);
    expect_u32("ce push14 dma pitch", push[7], 16u);
    expect_u32("ce push14 dma length", push[9], 16u);
    expect_u32("ce push14 dma lines", push[10], 1u);
    expect_u32("ce push14 dma launch", push[12], 0x00000185u);
    expect_u32("ce push14 dma sema b", push[15], 0x005800e0u);
    expect_u32("ce push14 dma sema c", push[16], 0x535155b4u);
    expect_u32("ce push14 dma gp0", gp[0], 0x00580060u);
    expect_u32("ce push14 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push14 dma off", OSVGPU_CE_PUSH14_DMA_OFF, 0x60u);
    expect_u32("ce push14 dma dst", OSVGPU_CE_PUSH14_DMA_DST_CPU, 0x100u);
    expect_u32("ce push14 dma sema cpu", OSVGPU_CE_PUSH14_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push14 dma put", OSVGPU_CE_PUSH14_DMA_GPPUT, 116u);
    expect_int("ce push14 dma null", osvgpu_encode_ce_push14_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 dma still encodes", osvgpu_encode_ce_push13_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 dma c unchanged", push[16], 0x535155acu);
}

static void test_ce_push13_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 dma", osvgpu_encode_ce_push13_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push13 dma set", push[0], 0x20018000u);
    expect_u32("ce push13 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push13 dma in", push[4], 0x00100000u);
    expect_u32("ce push13 dma out", push[6], 0x00540100u);
    expect_u32("ce push13 dma pitch", push[7], 16u);
    expect_u32("ce push13 dma length", push[9], 16u);
    expect_u32("ce push13 dma lines", push[10], 1u);
    expect_u32("ce push13 dma launch", push[12], 0x00000185u);
    expect_u32("ce push13 dma sema b", push[15], 0x005400e0u);
    expect_u32("ce push13 dma sema c", push[16], 0x535155acu);
    expect_u32("ce push13 dma gp0", gp[0], 0x00540060u);
    expect_u32("ce push13 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push13 dma off", OSVGPU_CE_PUSH13_DMA_OFF, 0x60u);
    expect_u32("ce push13 dma dst", OSVGPU_CE_PUSH13_DMA_DST_CPU, 0x100u);
    expect_u32("ce push13 dma sema cpu", OSVGPU_CE_PUSH13_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push13 dma put", OSVGPU_CE_PUSH13_DMA_GPPUT, 108u);
    expect_int("ce push13 dma null", osvgpu_encode_ce_push13_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 dma still encodes", osvgpu_encode_ce_push12_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 dma c unchanged", push[16], 0x535155a4u);
}

static void test_ce_push12_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 dma", osvgpu_encode_ce_push12_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push12 dma set", push[0], 0x20018000u);
    expect_u32("ce push12 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push12 dma in", push[4], 0x00100000u);
    expect_u32("ce push12 dma out", push[6], 0x00500100u);
    expect_u32("ce push12 dma pitch", push[7], 16u);
    expect_u32("ce push12 dma length", push[9], 16u);
    expect_u32("ce push12 dma lines", push[10], 1u);
    expect_u32("ce push12 dma launch", push[12], 0x00000185u);
    expect_u32("ce push12 dma sema b", push[15], 0x005000e0u);
    expect_u32("ce push12 dma sema c", push[16], 0x535155a4u);
    expect_u32("ce push12 dma gp0", gp[0], 0x00500060u);
    expect_u32("ce push12 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push12 dma off", OSVGPU_CE_PUSH12_DMA_OFF, 0x60u);
    expect_u32("ce push12 dma dst", OSVGPU_CE_PUSH12_DMA_DST_CPU, 0x100u);
    expect_u32("ce push12 dma sema cpu", OSVGPU_CE_PUSH12_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push12 dma put", OSVGPU_CE_PUSH12_DMA_GPPUT, 100u);
    expect_int("ce push12 dma null", osvgpu_encode_ce_push12_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push11 dma still encodes", osvgpu_encode_ce_push11_dma(push, gp),
               OSVGPU_OK);
    expect_u32("ce push11 dma c unchanged", push[16], 0x5351559cu);
}

static void test_ce_push19_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push19 sema", osvgpu_encode_ce_push19_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push19 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push19 sema a", push[1], 1u);
    expect_u32("ce push19 sema b", push[2], 0x006c0040u);
    expect_u32("ce push19 sema c", push[3], 0x535155dbu);
    expect_u32("ce push19 sema d", push[4], 0x01100002u);
    expect_u32("ce push19 sema gp0", gp[0], 0x006c0000u);
    expect_u32("ce push19 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push19 sema cpu", OSVGPU_CE_PUSH19_SEMA_CPU, 0x40u);
    expect_u32("ce push19 sema put", OSVGPU_CE_PUSH19_SEMA_GPPUT, 155u);
    expect_int("ce push19 sema null", osvgpu_encode_ce_push19_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push18 sema still encodes", osvgpu_encode_ce_push18_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push18 sema c unchanged", push[3], 0x535155d3u);
}

static void test_ce_push18_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push18 sema", osvgpu_encode_ce_push18_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push18 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push18 sema a", push[1], 1u);
    expect_u32("ce push18 sema b", push[2], 0x00680040u);
    expect_u32("ce push18 sema c", push[3], 0x535155d3u);
    expect_u32("ce push18 sema d", push[4], 0x01100002u);
    expect_u32("ce push18 sema gp0", gp[0], 0x00680000u);
    expect_u32("ce push18 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push18 sema cpu", OSVGPU_CE_PUSH18_SEMA_CPU, 0x40u);
    expect_u32("ce push18 sema put", OSVGPU_CE_PUSH18_SEMA_GPPUT, 147u);
    expect_int("ce push18 sema null", osvgpu_encode_ce_push18_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push17 sema still encodes", osvgpu_encode_ce_push17_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push17 sema c unchanged", push[3], 0x535155cbu);
}

static void test_ce_push17_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push17 sema", osvgpu_encode_ce_push17_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push17 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push17 sema a", push[1], 1u);
    expect_u32("ce push17 sema b", push[2], 0x00640040u);
    expect_u32("ce push17 sema c", push[3], 0x535155cbu);
    expect_u32("ce push17 sema d", push[4], 0x01100002u);
    expect_u32("ce push17 sema gp0", gp[0], 0x00640000u);
    expect_u32("ce push17 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push17 sema cpu", OSVGPU_CE_PUSH17_SEMA_CPU, 0x40u);
    expect_u32("ce push17 sema put", OSVGPU_CE_PUSH17_SEMA_GPPUT, 139u);
    expect_int("ce push17 sema null", osvgpu_encode_ce_push17_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push16 sema still encodes", osvgpu_encode_ce_push16_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push16 sema c unchanged", push[3], 0x535155c3u);
}

static void test_ce_push16_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push16 sema", osvgpu_encode_ce_push16_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push16 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push16 sema a", push[1], 1u);
    expect_u32("ce push16 sema b", push[2], 0x00600040u);
    expect_u32("ce push16 sema c", push[3], 0x535155c3u);
    expect_u32("ce push16 sema d", push[4], 0x01100002u);
    expect_u32("ce push16 sema gp0", gp[0], 0x00600000u);
    expect_u32("ce push16 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push16 sema cpu", OSVGPU_CE_PUSH16_SEMA_CPU, 0x40u);
    expect_u32("ce push16 sema put", OSVGPU_CE_PUSH16_SEMA_GPPUT, 131u);
    expect_int("ce push16 sema null", osvgpu_encode_ce_push16_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push15 sema still encodes", osvgpu_encode_ce_push15_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push15 sema c unchanged", push[3], 0x535155bbu);
}

static void test_ce_push15_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push15 sema", osvgpu_encode_ce_push15_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push15 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push15 sema a", push[1], 1u);
    expect_u32("ce push15 sema b", push[2], 0x005c0040u);
    expect_u32("ce push15 sema c", push[3], 0x535155bbu);
    expect_u32("ce push15 sema d", push[4], 0x01100002u);
    expect_u32("ce push15 sema gp0", gp[0], 0x005c0000u);
    expect_u32("ce push15 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push15 sema cpu", OSVGPU_CE_PUSH15_SEMA_CPU, 0x40u);
    expect_u32("ce push15 sema put", OSVGPU_CE_PUSH15_SEMA_GPPUT, 123u);
    expect_int("ce push15 sema null", osvgpu_encode_ce_push15_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push14 sema still encodes", osvgpu_encode_ce_push14_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push14 sema c unchanged", push[3], 0x535155b3u);
}

static void test_ce_push14_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push14 sema", osvgpu_encode_ce_push14_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push14 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push14 sema a", push[1], 1u);
    expect_u32("ce push14 sema b", push[2], 0x00580040u);
    expect_u32("ce push14 sema c", push[3], 0x535155b3u);
    expect_u32("ce push14 sema d", push[4], 0x01100002u);
    expect_u32("ce push14 sema gp0", gp[0], 0x00580000u);
    expect_u32("ce push14 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push14 sema cpu", OSVGPU_CE_PUSH14_SEMA_CPU, 0x40u);
    expect_u32("ce push14 sema put", OSVGPU_CE_PUSH14_SEMA_GPPUT, 115u);
    expect_int("ce push14 sema null", osvgpu_encode_ce_push14_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push13 sema still encodes", osvgpu_encode_ce_push13_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push13 sema c unchanged", push[3], 0x535155abu);
}

static void test_ce_push13_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push13 sema", osvgpu_encode_ce_push13_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push13 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push13 sema a", push[1], 1u);
    expect_u32("ce push13 sema b", push[2], 0x00540040u);
    expect_u32("ce push13 sema c", push[3], 0x535155abu);
    expect_u32("ce push13 sema d", push[4], 0x01100002u);
    expect_u32("ce push13 sema gp0", gp[0], 0x00540000u);
    expect_u32("ce push13 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push13 sema cpu", OSVGPU_CE_PUSH13_SEMA_CPU, 0x40u);
    expect_u32("ce push13 sema put", OSVGPU_CE_PUSH13_SEMA_GPPUT, 107u);
    expect_int("ce push13 sema null", osvgpu_encode_ce_push13_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push12 sema still encodes", osvgpu_encode_ce_push12_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push12 sema c unchanged", push[3], 0x535155a3u);
}

static void test_ce_push12_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push12 sema", osvgpu_encode_ce_push12_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push12 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push12 sema a", push[1], 1u);
    expect_u32("ce push12 sema b", push[2], 0x00500040u);
    expect_u32("ce push12 sema c", push[3], 0x535155a3u);
    expect_u32("ce push12 sema d", push[4], 0x01100002u);
    expect_u32("ce push12 sema gp0", gp[0], 0x00500000u);
    expect_u32("ce push12 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push12 sema cpu", OSVGPU_CE_PUSH12_SEMA_CPU, 0x40u);
    expect_u32("ce push12 sema put", OSVGPU_CE_PUSH12_SEMA_GPPUT, 99u);
    expect_int("ce push12 sema null", osvgpu_encode_ce_push12_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
    expect_int("ce push11 sema still encodes", osvgpu_encode_ce_push11_sema(push, gp),
               OSVGPU_OK);
    expect_u32("ce push11 sema c unchanged", push[3], 0x5351559bu);
}

static void test_ce_push11_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push11 sema", osvgpu_encode_ce_push11_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push11 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push11 sema a", push[1], 1u);
    expect_u32("ce push11 sema b", push[2], 0x004c0040u);
    expect_u32("ce push11 sema c", push[3], 0x5351559bu);
    expect_u32("ce push11 sema d", push[4], 0x01100002u);
    expect_u32("ce push11 sema gp0", gp[0], 0x004c0000u);
    expect_u32("ce push11 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push11 sema cpu", OSVGPU_CE_PUSH11_SEMA_CPU, 0x40u);
    expect_u32("ce push11 sema put", OSVGPU_CE_PUSH11_SEMA_GPPUT, 91u);
    expect_int("ce push11 sema null", osvgpu_encode_ce_push11_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push10_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push10 sema", osvgpu_encode_ce_push10_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push10 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push10 sema a", push[1], 1u);
    expect_u32("ce push10 sema b", push[2], 0x00480040u);
    expect_u32("ce push10 sema c", push[3], 0x53515593u);
    expect_u32("ce push10 sema d", push[4], 0x01100002u);
    expect_u32("ce push10 sema gp0", gp[0], 0x00480000u);
    expect_u32("ce push10 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push10 sema cpu", OSVGPU_CE_PUSH10_SEMA_CPU, 0x40u);
    expect_u32("ce push10 sema put", OSVGPU_CE_PUSH10_SEMA_GPPUT, 83u);
    expect_int("ce push10 sema null", osvgpu_encode_ce_push10_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push9_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push9 sema", osvgpu_encode_ce_push9_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push9 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push9 sema a", push[1], 1u);
    expect_u32("ce push9 sema b", push[2], 0x00440040u);
    expect_u32("ce push9 sema c", push[3], 0x5351558bu);
    expect_u32("ce push9 sema d", push[4], 0x01100002u);
    expect_u32("ce push9 sema gp0", gp[0], 0x00440000u);
    expect_u32("ce push9 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push9 sema cpu", OSVGPU_CE_PUSH9_SEMA_CPU, 0x40u);
    expect_u32("ce push9 sema put", OSVGPU_CE_PUSH9_SEMA_GPPUT, 75u);
    expect_int("ce push9 sema null", osvgpu_encode_ce_push9_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 sema", osvgpu_encode_ce_push8_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push8 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push8 sema a", push[1], 1u);
    expect_u32("ce push8 sema b", push[2], 0x00400040u);
    expect_u32("ce push8 sema c", push[3], 0x53515583u);
    expect_u32("ce push8 sema d", push[4], 0x01100002u);
    expect_u32("ce push8 sema gp0", gp[0], 0x00400000u);
    expect_u32("ce push8 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push8 sema cpu", OSVGPU_CE_PUSH8_SEMA_CPU, 0x40u);
    expect_u32("ce push8 sema put", OSVGPU_CE_PUSH8_SEMA_GPPUT, 67u);
    expect_int("ce push8 sema null", osvgpu_encode_ce_push8_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 sema", osvgpu_encode_ce_push7_sema(push, gp), OSVGPU_OK);
    expect_u32("ce push7 sema hdr", push[0], 0x20040004u);
    expect_u32("ce push7 sema a", push[1], 1u);
    expect_u32("ce push7 sema b", push[2], 0x003c0040u);
    expect_u32("ce push7 sema c", push[3], 0x5351557bu);
    expect_u32("ce push7 sema d", push[4], 0x01100002u);
    expect_u32("ce push7 sema gp0", gp[0], 0x003c0000u);
    expect_u32("ce push7 sema gp1", gp[1], 0x00001401u);
    expect_u32("ce push7 sema cpu", OSVGPU_CE_PUSH7_SEMA_CPU, 0x40u);
    expect_u32("ce push7 sema put", OSVGPU_CE_PUSH7_SEMA_GPPUT, 59u);
    expect_int("ce push7 sema null", osvgpu_encode_ce_push7_sema(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 tail", osvgpu_encode_ce_push8_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push8 tail set", push[0], 0x20018000u);
    expect_u32("ce push8 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 tail in", push[4], 0x00400d00u);
    expect_u32("ce push8 tail out", push[6], 0x00400f00u);
    expect_u32("ce push8 tail pitch", push[7], 256u);
    expect_u32("ce push8 tail length", push[9], 256u);
    expect_u32("ce push8 tail lines", push[10], 1u);
    expect_u32("ce push8 tail launch", push[12], 0x00000185u);
    expect_u32("ce push8 tail sema b", push[15], 0x00400e80u);
    expect_u32("ce push8 tail sema c", push[16], 0x5351558au);
    expect_u32("ce push8 tail gp0", gp[0], 0x00400e00u);
    expect_u32("ce push8 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 tail off", OSVGPU_CE_PUSH8_TAIL_OFF, 0xe00u);
    expect_u32("ce push8 tail dst", OSVGPU_CE_PUSH8_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push8 tail sema cpu", OSVGPU_CE_PUSH8_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push8 tail put", OSVGPU_CE_PUSH8_TAIL_GPPUT, 74u);
    expect_int("ce push8 tail null", osvgpu_encode_ce_push8_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 src256", osvgpu_encode_ce_push8_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push8 src256 set", push[0], 0x20018000u);
    expect_u32("ce push8 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 src256 in", push[4], 0x00400a00u);
    expect_u32("ce push8 src256 out", push[6], 0x00400d00u);
    expect_u32("ce push8 src256 pitch", push[7], 256u);
    expect_u32("ce push8 src256 length", push[9], 256u);
    expect_u32("ce push8 src256 lines", push[10], 1u);
    expect_u32("ce push8 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push8 src256 sema b", push[15], 0x00400c80u);
    expect_u32("ce push8 src256 sema c", push[16], 0x53515589u);
    expect_u32("ce push8 src256 gp0", gp[0], 0x00400c00u);
    expect_u32("ce push8 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 src256 off", OSVGPU_CE_PUSH8_SRC256_OFF, 0xc00u);
    expect_u32("ce push8 src256 dst", OSVGPU_CE_PUSH8_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push8 src256 sema cpu", OSVGPU_CE_PUSH8_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push8 src256 put", OSVGPU_CE_PUSH8_SRC256_GPPUT, 73u);
    expect_int("ce push8 src256 null", osvgpu_encode_ce_push8_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 src512", osvgpu_encode_ce_push8_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push8 src512 set", push[0], 0x20018000u);
    expect_u32("ce push8 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 src512 in", push[4], 0x00400500u);
    expect_u32("ce push8 src512 out", push[6], 0x00400a00u);
    expect_u32("ce push8 src512 pitch", push[7], 512u);
    expect_u32("ce push8 src512 length", push[9], 512u);
    expect_u32("ce push8 src512 lines", push[10], 1u);
    expect_u32("ce push8 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push8 src512 sema b", push[15], 0x00400980u);
    expect_u32("ce push8 src512 sema c", push[16], 0x53515588u);
    expect_u32("ce push8 src512 gp0", gp[0], 0x00400900u);
    expect_u32("ce push8 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 src512 off", OSVGPU_CE_PUSH8_SRC512_OFF, 0x900u);
    expect_u32("ce push8 src512 dst", OSVGPU_CE_PUSH8_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push8 src512 sema cpu", OSVGPU_CE_PUSH8_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push8 src512 put", OSVGPU_CE_PUSH8_SRC512_GPPUT, 72u);
    expect_int("ce push8 src512 null", osvgpu_encode_ce_push8_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 dma1024", osvgpu_encode_ce_push8_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push8 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push8 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push8 dma1024 out", push[6], 0x00400500u);
    expect_u32("ce push8 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push8 dma1024 length", push[9], 1024u);
    expect_u32("ce push8 dma1024 lines", push[10], 1u);
    expect_u32("ce push8 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push8 dma1024 sema b", push[15], 0x00400480u);
    expect_u32("ce push8 dma1024 sema c", push[16], 0x53515587u);
    expect_u32("ce push8 dma1024 gp0", gp[0], 0x00400400u);
    expect_u32("ce push8 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 dma1024 off", OSVGPU_CE_PUSH8_DMA1024_OFF, 0x400u);
    expect_u32("ce push8 dma1024 dst", OSVGPU_CE_PUSH8_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push8 dma1024 sema cpu", OSVGPU_CE_PUSH8_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push8 dma1024 put", OSVGPU_CE_PUSH8_DMA1024_GPPUT, 71u);
    expect_int("ce push8 dma1024 null", osvgpu_encode_ce_push8_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 dma256", osvgpu_encode_ce_push8_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push8 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push8 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push8 dma256 out", push[6], 0x00400300u);
    expect_u32("ce push8 dma256 pitch", push[7], 256u);
    expect_u32("ce push8 dma256 length", push[9], 256u);
    expect_u32("ce push8 dma256 lines", push[10], 1u);
    expect_u32("ce push8 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push8 dma256 sema b", push[15], 0x004002c0u);
    expect_u32("ce push8 dma256 sema c", push[16], 0x53515586u);
    expect_u32("ce push8 dma256 gp0", gp[0], 0x00400240u);
    expect_u32("ce push8 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 dma256 off", OSVGPU_CE_PUSH8_DMA256_OFF, 0x240u);
    expect_u32("ce push8 dma256 dst", OSVGPU_CE_PUSH8_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push8 dma256 sema cpu", OSVGPU_CE_PUSH8_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push8 dma256 put", OSVGPU_CE_PUSH8_DMA256_GPPUT, 70u);
    expect_int("ce push8 dma256 null", osvgpu_encode_ce_push8_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 dma64", osvgpu_encode_ce_push8_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push8 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push8 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push8 dma64 out", push[6], 0x00400200u);
    expect_u32("ce push8 dma64 pitch", push[7], 64u);
    expect_u32("ce push8 dma64 length", push[9], 64u);
    expect_u32("ce push8 dma64 lines", push[10], 1u);
    expect_u32("ce push8 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push8 dma64 sema b", push[15], 0x00400180u);
    expect_u32("ce push8 dma64 sema c", push[16], 0x53515585u);
    expect_u32("ce push8 dma64 gp0", gp[0], 0x00400110u);
    expect_u32("ce push8 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 dma64 off", OSVGPU_CE_PUSH8_DMA64_OFF, 0x110u);
    expect_u32("ce push8 dma64 dst", OSVGPU_CE_PUSH8_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push8 dma64 sema cpu", OSVGPU_CE_PUSH8_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push8 dma64 put", OSVGPU_CE_PUSH8_DMA64_GPPUT, 69u);
    expect_int("ce push8 dma64 null", osvgpu_encode_ce_push8_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push8_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push8 dma", osvgpu_encode_ce_push8_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push8 dma set", push[0], 0x20018000u);
    expect_u32("ce push8 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push8 dma in", push[4], 0x00100000u);
    expect_u32("ce push8 dma out", push[6], 0x00400100u);
    expect_u32("ce push8 dma pitch", push[7], 16u);
    expect_u32("ce push8 dma length", push[9], 16u);
    expect_u32("ce push8 dma lines", push[10], 1u);
    expect_u32("ce push8 dma launch", push[12], 0x00000185u);
    expect_u32("ce push8 dma sema b", push[15], 0x004000e0u);
    expect_u32("ce push8 dma sema c", push[16], 0x53515584u);
    expect_u32("ce push8 dma gp0", gp[0], 0x00400060u);
    expect_u32("ce push8 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push8 dma off", OSVGPU_CE_PUSH8_DMA_OFF, 0x60u);
    expect_u32("ce push8 dma dst", OSVGPU_CE_PUSH8_DMA_DST_CPU, 0x100u);
    expect_u32("ce push8 dma sema cpu", OSVGPU_CE_PUSH8_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push8 dma put", OSVGPU_CE_PUSH8_DMA_GPPUT, 68u);
    expect_int("ce push8 dma null", osvgpu_encode_ce_push8_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 dma", osvgpu_encode_ce_push7_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push7 dma set", push[0], 0x20018000u);
    expect_u32("ce push7 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 dma in", push[4], 0x00100000u);
    expect_u32("ce push7 dma out", push[6], 0x003c0100u);
    expect_u32("ce push7 dma pitch", push[7], 16u);
    expect_u32("ce push7 dma length", push[9], 16u);
    expect_u32("ce push7 dma lines", push[10], 1u);
    expect_u32("ce push7 dma launch", push[12], 0x00000185u);
    expect_u32("ce push7 dma sema b", push[15], 0x003c00e0u);
    expect_u32("ce push7 dma sema c", push[16], 0x5351557cu);
    expect_u32("ce push7 dma gp0", gp[0], 0x003c0060u);
    expect_u32("ce push7 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 dma off", OSVGPU_CE_PUSH7_DMA_OFF, 0x60u);
    expect_u32("ce push7 dma dst", OSVGPU_CE_PUSH7_DMA_DST_CPU, 0x100u);
    expect_u32("ce push7 dma sema cpu", OSVGPU_CE_PUSH7_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push7 dma put", OSVGPU_CE_PUSH7_DMA_GPPUT, 60u);
    expect_int("ce push7 dma null", osvgpu_encode_ce_push7_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 dma64", osvgpu_encode_ce_push7_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push7 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push7 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push7 dma64 out", push[6], 0x003c0200u);
    expect_u32("ce push7 dma64 pitch", push[7], 64u);
    expect_u32("ce push7 dma64 length", push[9], 64u);
    expect_u32("ce push7 dma64 lines", push[10], 1u);
    expect_u32("ce push7 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push7 dma64 sema b", push[15], 0x003c0180u);
    expect_u32("ce push7 dma64 sema c", push[16], 0x5351557du);
    expect_u32("ce push7 dma64 gp0", gp[0], 0x003c0110u);
    expect_u32("ce push7 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 dma64 off", OSVGPU_CE_PUSH7_DMA64_OFF, 0x110u);
    expect_u32("ce push7 dma64 dst", OSVGPU_CE_PUSH7_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push7 dma64 sema cpu", OSVGPU_CE_PUSH7_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push7 dma64 put", OSVGPU_CE_PUSH7_DMA64_GPPUT, 61u);
    expect_int("ce push7 dma64 null", osvgpu_encode_ce_push7_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 dma256", osvgpu_encode_ce_push7_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push7 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push7 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push7 dma256 out", push[6], 0x003c0300u);
    expect_u32("ce push7 dma256 pitch", push[7], 256u);
    expect_u32("ce push7 dma256 length", push[9], 256u);
    expect_u32("ce push7 dma256 lines", push[10], 1u);
    expect_u32("ce push7 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push7 dma256 sema b", push[15], 0x003c02c0u);
    expect_u32("ce push7 dma256 sema c", push[16], 0x5351557eu);
    expect_u32("ce push7 dma256 gp0", gp[0], 0x003c0240u);
    expect_u32("ce push7 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 dma256 off", OSVGPU_CE_PUSH7_DMA256_OFF, 0x240u);
    expect_u32("ce push7 dma256 dst", OSVGPU_CE_PUSH7_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push7 dma256 sema cpu", OSVGPU_CE_PUSH7_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push7 dma256 put", OSVGPU_CE_PUSH7_DMA256_GPPUT, 62u);
    expect_int("ce push7 dma256 null", osvgpu_encode_ce_push7_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 tail", osvgpu_encode_ce_push7_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push7 tail set", push[0], 0x20018000u);
    expect_u32("ce push7 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 tail in", push[4], 0x003c0d00u);
    expect_u32("ce push7 tail out", push[6], 0x003c0f00u);
    expect_u32("ce push7 tail pitch", push[7], 256u);
    expect_u32("ce push7 tail length", push[9], 256u);
    expect_u32("ce push7 tail lines", push[10], 1u);
    expect_u32("ce push7 tail launch", push[12], 0x00000185u);
    expect_u32("ce push7 tail sema b", push[15], 0x003c0e80u);
    expect_u32("ce push7 tail sema c", push[16], 0x53515582u);
    expect_u32("ce push7 tail gp0", gp[0], 0x003c0e00u);
    expect_u32("ce push7 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 tail off", OSVGPU_CE_PUSH7_TAIL_OFF, 0xe00u);
    expect_u32("ce push7 tail dst", OSVGPU_CE_PUSH7_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push7 tail sema cpu", OSVGPU_CE_PUSH7_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push7 tail put", OSVGPU_CE_PUSH7_TAIL_GPPUT, 66u);
    expect_int("ce push7 tail null", osvgpu_encode_ce_push7_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 src256", osvgpu_encode_ce_push7_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push7 src256 set", push[0], 0x20018000u);
    expect_u32("ce push7 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 src256 in", push[4], 0x003c0a00u);
    expect_u32("ce push7 src256 out", push[6], 0x003c0d00u);
    expect_u32("ce push7 src256 pitch", push[7], 256u);
    expect_u32("ce push7 src256 length", push[9], 256u);
    expect_u32("ce push7 src256 lines", push[10], 1u);
    expect_u32("ce push7 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push7 src256 sema b", push[15], 0x003c0c80u);
    expect_u32("ce push7 src256 sema c", push[16], 0x53515581u);
    expect_u32("ce push7 src256 gp0", gp[0], 0x003c0c00u);
    expect_u32("ce push7 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 src256 off", OSVGPU_CE_PUSH7_SRC256_OFF, 0xc00u);
    expect_u32("ce push7 src256 dst", OSVGPU_CE_PUSH7_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push7 src256 sema cpu", OSVGPU_CE_PUSH7_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push7 src256 put", OSVGPU_CE_PUSH7_SRC256_GPPUT, 65u);
    expect_int("ce push7 src256 null", osvgpu_encode_ce_push7_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 src512", osvgpu_encode_ce_push7_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push7 src512 set", push[0], 0x20018000u);
    expect_u32("ce push7 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 src512 in", push[4], 0x003c0500u);
    expect_u32("ce push7 src512 out", push[6], 0x003c0a00u);
    expect_u32("ce push7 src512 pitch", push[7], 512u);
    expect_u32("ce push7 src512 length", push[9], 512u);
    expect_u32("ce push7 src512 lines", push[10], 1u);
    expect_u32("ce push7 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push7 src512 sema b", push[15], 0x003c0980u);
    expect_u32("ce push7 src512 sema c", push[16], 0x53515580u);
    expect_u32("ce push7 src512 gp0", gp[0], 0x003c0900u);
    expect_u32("ce push7 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 src512 off", OSVGPU_CE_PUSH7_SRC512_OFF, 0x900u);
    expect_u32("ce push7 src512 dst", OSVGPU_CE_PUSH7_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push7 src512 sema cpu", OSVGPU_CE_PUSH7_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push7 src512 put", OSVGPU_CE_PUSH7_SRC512_GPPUT, 64u);
    expect_int("ce push7 src512 null", osvgpu_encode_ce_push7_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push7_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push7 dma1024", osvgpu_encode_ce_push7_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push7 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push7 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push7 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push7 dma1024 out", push[6], 0x003c0500u);
    expect_u32("ce push7 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push7 dma1024 length", push[9], 1024u);
    expect_u32("ce push7 dma1024 lines", push[10], 1u);
    expect_u32("ce push7 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push7 dma1024 sema b", push[15], 0x003c0480u);
    expect_u32("ce push7 dma1024 sema c", push[16], 0x5351557fu);
    expect_u32("ce push7 dma1024 gp0", gp[0], 0x003c0400u);
    expect_u32("ce push7 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push7 dma1024 off", OSVGPU_CE_PUSH7_DMA1024_OFF, 0x400u);
    expect_u32("ce push7 dma1024 dst", OSVGPU_CE_PUSH7_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push7 dma1024 sema cpu", OSVGPU_CE_PUSH7_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push7 dma1024 put", OSVGPU_CE_PUSH7_DMA1024_GPPUT, 63u);
    expect_int("ce push7 dma1024 null", osvgpu_encode_ce_push7_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 dma", osvgpu_encode_ce_push6_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push6 dma set", push[0], 0x20018000u);
    expect_u32("ce push6 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 dma in", push[4], 0x00100000u);
    expect_u32("ce push6 dma out", push[6], 0x00380100u);
    expect_u32("ce push6 dma pitch", push[7], 16u);
    expect_u32("ce push6 dma length", push[9], 16u);
    expect_u32("ce push6 dma lines", push[10], 1u);
    expect_u32("ce push6 dma launch", push[12], 0x00000185u);
    expect_u32("ce push6 dma sema b", push[15], 0x003800e0u);
    expect_u32("ce push6 dma sema c", push[16], 0x53515574u);
    expect_u32("ce push6 dma gp0", gp[0], 0x00380060u);
    expect_u32("ce push6 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 dma off", OSVGPU_CE_PUSH6_DMA_OFF, 0x60u);
    expect_u32("ce push6 dma dst", OSVGPU_CE_PUSH6_DMA_DST_CPU, 0x100u);
    expect_u32("ce push6 dma sema cpu", OSVGPU_CE_PUSH6_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push6 dma put", OSVGPU_CE_PUSH6_DMA_GPPUT, 52u);
    expect_int("ce push6 dma null", osvgpu_encode_ce_push6_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 dma64", osvgpu_encode_ce_push6_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push6 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push6 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push6 dma64 out", push[6], 0x00380200u);
    expect_u32("ce push6 dma64 pitch", push[7], 64u);
    expect_u32("ce push6 dma64 length", push[9], 64u);
    expect_u32("ce push6 dma64 lines", push[10], 1u);
    expect_u32("ce push6 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push6 dma64 sema b", push[15], 0x00380180u);
    expect_u32("ce push6 dma64 sema c", push[16], 0x53515575u);
    expect_u32("ce push6 dma64 gp0", gp[0], 0x00380110u);
    expect_u32("ce push6 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 dma64 off", OSVGPU_CE_PUSH6_DMA64_OFF, 0x110u);
    expect_u32("ce push6 dma64 dst", OSVGPU_CE_PUSH6_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push6 dma64 sema cpu", OSVGPU_CE_PUSH6_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push6 dma64 put", OSVGPU_CE_PUSH6_DMA64_GPPUT, 53u);
    expect_int("ce push6 dma64 null", osvgpu_encode_ce_push6_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 dma256", osvgpu_encode_ce_push6_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push6 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push6 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push6 dma256 out", push[6], 0x00380300u);
    expect_u32("ce push6 dma256 pitch", push[7], 256u);
    expect_u32("ce push6 dma256 length", push[9], 256u);
    expect_u32("ce push6 dma256 lines", push[10], 1u);
    expect_u32("ce push6 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push6 dma256 sema b", push[15], 0x003802c0u);
    expect_u32("ce push6 dma256 sema c", push[16], 0x53515576u);
    expect_u32("ce push6 dma256 gp0", gp[0], 0x00380240u);
    expect_u32("ce push6 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 dma256 off", OSVGPU_CE_PUSH6_DMA256_OFF, 0x240u);
    expect_u32("ce push6 dma256 dst", OSVGPU_CE_PUSH6_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push6 dma256 sema cpu", OSVGPU_CE_PUSH6_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push6 dma256 put", OSVGPU_CE_PUSH6_DMA256_GPPUT, 54u);
    expect_int("ce push6 dma256 null", osvgpu_encode_ce_push6_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 dma1024", osvgpu_encode_ce_push6_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push6 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push6 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push6 dma1024 out", push[6], 0x00380500u);
    expect_u32("ce push6 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push6 dma1024 length", push[9], 1024u);
    expect_u32("ce push6 dma1024 lines", push[10], 1u);
    expect_u32("ce push6 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push6 dma1024 sema b", push[15], 0x00380480u);
    expect_u32("ce push6 dma1024 sema c", push[16], 0x53515577u);
    expect_u32("ce push6 dma1024 gp0", gp[0], 0x00380400u);
    expect_u32("ce push6 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 dma1024 off", OSVGPU_CE_PUSH6_DMA1024_OFF, 0x400u);
    expect_u32("ce push6 dma1024 dst", OSVGPU_CE_PUSH6_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push6 dma1024 sema cpu", OSVGPU_CE_PUSH6_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push6 dma1024 put", OSVGPU_CE_PUSH6_DMA1024_GPPUT, 55u);
    expect_int("ce push6 dma1024 null", osvgpu_encode_ce_push6_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 src512", osvgpu_encode_ce_push6_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push6 src512 set", push[0], 0x20018000u);
    expect_u32("ce push6 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 src512 in", push[4], 0x00380500u);
    expect_u32("ce push6 src512 out", push[6], 0x00380a00u);
    expect_u32("ce push6 src512 pitch", push[7], 512u);
    expect_u32("ce push6 src512 length", push[9], 512u);
    expect_u32("ce push6 src512 lines", push[10], 1u);
    expect_u32("ce push6 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push6 src512 sema b", push[15], 0x00380980u);
    expect_u32("ce push6 src512 sema c", push[16], 0x53515578u);
    expect_u32("ce push6 src512 gp0", gp[0], 0x00380900u);
    expect_u32("ce push6 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 src512 off", OSVGPU_CE_PUSH6_SRC512_OFF, 0x900u);
    expect_u32("ce push6 src512 dst", OSVGPU_CE_PUSH6_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push6 src512 sema cpu", OSVGPU_CE_PUSH6_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push6 src512 put", OSVGPU_CE_PUSH6_SRC512_GPPUT, 56u);
    expect_int("ce push6 src512 null", osvgpu_encode_ce_push6_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 src256", osvgpu_encode_ce_push6_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push6 src256 set", push[0], 0x20018000u);
    expect_u32("ce push6 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 src256 in", push[4], 0x00380a00u);
    expect_u32("ce push6 src256 out", push[6], 0x00380d00u);
    expect_u32("ce push6 src256 pitch", push[7], 256u);
    expect_u32("ce push6 src256 length", push[9], 256u);
    expect_u32("ce push6 src256 lines", push[10], 1u);
    expect_u32("ce push6 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push6 src256 sema b", push[15], 0x00380c80u);
    expect_u32("ce push6 src256 sema c", push[16], 0x53515579u);
    expect_u32("ce push6 src256 gp0", gp[0], 0x00380c00u);
    expect_u32("ce push6 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 src256 off", OSVGPU_CE_PUSH6_SRC256_OFF, 0xc00u);
    expect_u32("ce push6 src256 dst", OSVGPU_CE_PUSH6_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push6 src256 sema cpu", OSVGPU_CE_PUSH6_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push6 src256 put", OSVGPU_CE_PUSH6_SRC256_GPPUT, 57u);
    expect_int("ce push6 src256 null", osvgpu_encode_ce_push6_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push6_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push6 tail", osvgpu_encode_ce_push6_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push6 tail set", push[0], 0x20018000u);
    expect_u32("ce push6 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push6 tail in", push[4], 0x00380d00u);
    expect_u32("ce push6 tail out", push[6], 0x00380f00u);
    expect_u32("ce push6 tail pitch", push[7], 256u);
    expect_u32("ce push6 tail length", push[9], 256u);
    expect_u32("ce push6 tail lines", push[10], 1u);
    expect_u32("ce push6 tail launch", push[12], 0x00000185u);
    expect_u32("ce push6 tail sema b", push[15], 0x00380e80u);
    expect_u32("ce push6 tail sema c", push[16], 0x5351557au);
    expect_u32("ce push6 tail gp0", gp[0], 0x00380e00u);
    expect_u32("ce push6 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push6 tail off", OSVGPU_CE_PUSH6_TAIL_OFF, 0xe00u);
    expect_u32("ce push6 tail dst", OSVGPU_CE_PUSH6_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push6 tail sema cpu", OSVGPU_CE_PUSH6_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push6 tail put", OSVGPU_CE_PUSH6_TAIL_GPPUT, 58u);
    expect_int("ce push6 tail null", osvgpu_encode_ce_push6_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 dma", osvgpu_encode_ce_push4_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push4 dma set", push[0], 0x20018000u);
    expect_u32("ce push4 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 dma in", push[4], 0x00100000u);
    expect_u32("ce push4 dma out", push[6], 0x00200100u);
    expect_u32("ce push4 dma pitch", push[7], 16u);
    expect_u32("ce push4 dma length", push[9], 16u);
    expect_u32("ce push4 dma lines", push[10], 1u);
    expect_u32("ce push4 dma launch", push[12], 0x00000185u);
    expect_u32("ce push4 dma sema b", push[15], 0x002000e0u);
    expect_u32("ce push4 dma sema c", push[16], 0x53515564u);
    expect_u32("ce push4 dma gp0", gp[0], 0x00200060u);
    expect_u32("ce push4 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 dma off", OSVGPU_CE_PUSH4_DMA_OFF, 0x60u);
    expect_u32("ce push4 dma dst", OSVGPU_CE_PUSH4_DMA_DST_CPU, 0x100u);
    expect_u32("ce push4 dma sema cpu", OSVGPU_CE_PUSH4_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push4 dma put", OSVGPU_CE_PUSH4_DMA_GPPUT, 36u);
    expect_int("ce push4 dma null", osvgpu_encode_ce_push4_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 dma", osvgpu_encode_ce_push5_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push5 dma set", push[0], 0x20018000u);
    expect_u32("ce push5 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 dma in", push[4], 0x00100000u);
    expect_u32("ce push5 dma out", push[6], 0x00240100u);
    expect_u32("ce push5 dma pitch", push[7], 16u);
    expect_u32("ce push5 dma length", push[9], 16u);
    expect_u32("ce push5 dma lines", push[10], 1u);
    expect_u32("ce push5 dma launch", push[12], 0x00000185u);
    expect_u32("ce push5 dma sema b", push[15], 0x002400e0u);
    expect_u32("ce push5 dma sema c", push[16], 0x5351556cu);
    expect_u32("ce push5 dma gp0", gp[0], 0x00240060u);
    expect_u32("ce push5 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 dma off", OSVGPU_CE_PUSH5_DMA_OFF, 0x60u);
    expect_u32("ce push5 dma dst", OSVGPU_CE_PUSH5_DMA_DST_CPU, 0x100u);
    expect_u32("ce push5 dma sema cpu", OSVGPU_CE_PUSH5_DMA_SEMA_CPU, 0xe0u);
    expect_u32("ce push5 dma put", OSVGPU_CE_PUSH5_DMA_GPPUT, 44u);
    expect_int("ce push5 dma null", osvgpu_encode_ce_push5_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 dma64", osvgpu_encode_ce_push5_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push5 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push5 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push5 dma64 out", push[6], 0x00240200u);
    expect_u32("ce push5 dma64 pitch", push[7], 64u);
    expect_u32("ce push5 dma64 length", push[9], 64u);
    expect_u32("ce push5 dma64 lines", push[10], 1u);
    expect_u32("ce push5 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push5 dma64 sema b", push[15], 0x00240180u);
    expect_u32("ce push5 dma64 sema c", push[16], 0x5351556du);
    expect_u32("ce push5 dma64 gp0", gp[0], 0x00240110u);
    expect_u32("ce push5 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 dma64 off", OSVGPU_CE_PUSH5_DMA64_OFF, 0x110u);
    expect_u32("ce push5 dma64 dst", OSVGPU_CE_PUSH5_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push5 dma64 sema cpu", OSVGPU_CE_PUSH5_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push5 dma64 put", OSVGPU_CE_PUSH5_DMA64_GPPUT, 45u);
    expect_int("ce push5 dma64 null", osvgpu_encode_ce_push5_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 dma256", osvgpu_encode_ce_push5_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push5 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push5 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push5 dma256 out", push[6], 0x00240300u);
    expect_u32("ce push5 dma256 pitch", push[7], 256u);
    expect_u32("ce push5 dma256 length", push[9], 256u);
    expect_u32("ce push5 dma256 lines", push[10], 1u);
    expect_u32("ce push5 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push5 dma256 sema b", push[15], 0x002402c0u);
    expect_u32("ce push5 dma256 sema c", push[16], 0x5351556eu);
    expect_u32("ce push5 dma256 gp0", gp[0], 0x00240240u);
    expect_u32("ce push5 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 dma256 off", OSVGPU_CE_PUSH5_DMA256_OFF, 0x240u);
    expect_u32("ce push5 dma256 dst", OSVGPU_CE_PUSH5_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push5 dma256 sema cpu", OSVGPU_CE_PUSH5_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push5 dma256 put", OSVGPU_CE_PUSH5_DMA256_GPPUT, 46u);
    expect_int("ce push5 dma256 null", osvgpu_encode_ce_push5_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 dma1024", osvgpu_encode_ce_push5_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push5 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push5 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push5 dma1024 out", push[6], 0x00240500u);
    expect_u32("ce push5 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push5 dma1024 length", push[9], 1024u);
    expect_u32("ce push5 dma1024 lines", push[10], 1u);
    expect_u32("ce push5 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push5 dma1024 sema b", push[15], 0x00240480u);
    expect_u32("ce push5 dma1024 sema c", push[16], 0x5351556fu);
    expect_u32("ce push5 dma1024 gp0", gp[0], 0x00240400u);
    expect_u32("ce push5 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 dma1024 off", OSVGPU_CE_PUSH5_DMA1024_OFF, 0x400u);
    expect_u32("ce push5 dma1024 dst", OSVGPU_CE_PUSH5_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push5 dma1024 sema cpu", OSVGPU_CE_PUSH5_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push5 dma1024 put", OSVGPU_CE_PUSH5_DMA1024_GPPUT, 47u);
    expect_int("ce push5 dma1024 null", osvgpu_encode_ce_push5_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 src512", osvgpu_encode_ce_push5_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push5 src512 set", push[0], 0x20018000u);
    expect_u32("ce push5 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 src512 in", push[4], 0x00240500u);
    expect_u32("ce push5 src512 out", push[6], 0x00240a00u);
    expect_u32("ce push5 src512 pitch", push[7], 512u);
    expect_u32("ce push5 src512 length", push[9], 512u);
    expect_u32("ce push5 src512 lines", push[10], 1u);
    expect_u32("ce push5 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push5 src512 sema b", push[15], 0x00240980u);
    expect_u32("ce push5 src512 sema c", push[16], 0x53515570u);
    expect_u32("ce push5 src512 gp0", gp[0], 0x00240900u);
    expect_u32("ce push5 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 src512 off", OSVGPU_CE_PUSH5_SRC512_OFF, 0x900u);
    expect_u32("ce push5 src512 dst", OSVGPU_CE_PUSH5_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push5 src512 sema cpu", OSVGPU_CE_PUSH5_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push5 src512 put", OSVGPU_CE_PUSH5_SRC512_GPPUT, 48u);
    expect_int("ce push5 src512 null", osvgpu_encode_ce_push5_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 src256", osvgpu_encode_ce_push5_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push5 src256 set", push[0], 0x20018000u);
    expect_u32("ce push5 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 src256 in", push[4], 0x00240a00u);
    expect_u32("ce push5 src256 out", push[6], 0x00240d00u);
    expect_u32("ce push5 src256 pitch", push[7], 256u);
    expect_u32("ce push5 src256 length", push[9], 256u);
    expect_u32("ce push5 src256 lines", push[10], 1u);
    expect_u32("ce push5 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push5 src256 sema b", push[15], 0x00240c80u);
    expect_u32("ce push5 src256 sema c", push[16], 0x53515571u);
    expect_u32("ce push5 src256 gp0", gp[0], 0x00240c00u);
    expect_u32("ce push5 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 src256 off", OSVGPU_CE_PUSH5_SRC256_OFF, 0xc00u);
    expect_u32("ce push5 src256 dst", OSVGPU_CE_PUSH5_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push5 src256 sema cpu", OSVGPU_CE_PUSH5_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push5 src256 put", OSVGPU_CE_PUSH5_SRC256_GPPUT, 49u);
    expect_int("ce push5 src256 null", osvgpu_encode_ce_push5_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push5_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push5 tail", osvgpu_encode_ce_push5_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push5 tail set", push[0], 0x20018000u);
    expect_u32("ce push5 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push5 tail in", push[4], 0x00240d00u);
    expect_u32("ce push5 tail out", push[6], 0x00240f00u);
    expect_u32("ce push5 tail pitch", push[7], 256u);
    expect_u32("ce push5 tail length", push[9], 256u);
    expect_u32("ce push5 tail lines", push[10], 1u);
    expect_u32("ce push5 tail launch", push[12], 0x00000185u);
    expect_u32("ce push5 tail sema b", push[15], 0x00240e80u);
    expect_u32("ce push5 tail sema c", push[16], 0x53515572u);
    expect_u32("ce push5 tail gp0", gp[0], 0x00240e00u);
    expect_u32("ce push5 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push5 tail off", OSVGPU_CE_PUSH5_TAIL_OFF, 0xe00u);
    expect_u32("ce push5 tail dst", OSVGPU_CE_PUSH5_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push5 tail sema cpu", OSVGPU_CE_PUSH5_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push5 tail put", OSVGPU_CE_PUSH5_TAIL_GPPUT, 50u);
    expect_int("ce push5 tail null", osvgpu_encode_ce_push5_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 dma64", osvgpu_encode_ce_push4_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push4 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push4 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push4 dma64 out", push[6], 0x00200200u);
    expect_u32("ce push4 dma64 pitch", push[7], 64u);
    expect_u32("ce push4 dma64 length", push[9], 64u);
    expect_u32("ce push4 dma64 lines", push[10], 1u);
    expect_u32("ce push4 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push4 dma64 sema b", push[15], 0x00200180u);
    expect_u32("ce push4 dma64 sema c", push[16], 0x53515565u);
    expect_u32("ce push4 dma64 gp0", gp[0], 0x00200110u);
    expect_u32("ce push4 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 dma64 off", OSVGPU_CE_PUSH4_DMA64_OFF, 0x110u);
    expect_u32("ce push4 dma64 dst", OSVGPU_CE_PUSH4_DMA64_DST_CPU, 0x200u);
    expect_u32("ce push4 dma64 sema cpu", OSVGPU_CE_PUSH4_DMA64_SEMA_CPU, 0x180u);
    expect_u32("ce push4 dma64 put", OSVGPU_CE_PUSH4_DMA64_GPPUT, 37u);
    expect_int("ce push4 dma64 null", osvgpu_encode_ce_push4_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 dma256", osvgpu_encode_ce_push4_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push4 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push4 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push4 dma256 out", push[6], 0x00200300u);
    expect_u32("ce push4 dma256 pitch", push[7], 256u);
    expect_u32("ce push4 dma256 length", push[9], 256u);
    expect_u32("ce push4 dma256 lines", push[10], 1u);
    expect_u32("ce push4 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push4 dma256 sema b", push[15], 0x002002c0u);
    expect_u32("ce push4 dma256 sema c", push[16], 0x53515566u);
    expect_u32("ce push4 dma256 gp0", gp[0], 0x00200240u);
    expect_u32("ce push4 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 dma256 off", OSVGPU_CE_PUSH4_DMA256_OFF, 0x240u);
    expect_u32("ce push4 dma256 dst", OSVGPU_CE_PUSH4_DMA256_DST_CPU, 0x300u);
    expect_u32("ce push4 dma256 sema cpu", OSVGPU_CE_PUSH4_DMA256_SEMA_CPU, 0x2c0u);
    expect_u32("ce push4 dma256 put", OSVGPU_CE_PUSH4_DMA256_GPPUT, 38u);
    expect_int("ce push4 dma256 null", osvgpu_encode_ce_push4_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 dma1024", osvgpu_encode_ce_push4_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push4 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push4 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push4 dma1024 out", push[6], 0x00200500u);
    expect_u32("ce push4 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push4 dma1024 length", push[9], 1024u);
    expect_u32("ce push4 dma1024 lines", push[10], 1u);
    expect_u32("ce push4 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push4 dma1024 sema b", push[15], 0x00200480u);
    expect_u32("ce push4 dma1024 sema c", push[16], 0x53515567u);
    expect_u32("ce push4 dma1024 gp0", gp[0], 0x00200400u);
    expect_u32("ce push4 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 dma1024 off", OSVGPU_CE_PUSH4_DMA1024_OFF, 0x400u);
    expect_u32("ce push4 dma1024 dst", OSVGPU_CE_PUSH4_DMA1024_DST_CPU, 0x500u);
    expect_u32("ce push4 dma1024 sema cpu", OSVGPU_CE_PUSH4_DMA1024_SEMA_CPU, 0x480u);
    expect_u32("ce push4 dma1024 put", OSVGPU_CE_PUSH4_DMA1024_GPPUT, 39u);
    expect_int("ce push4 dma1024 null", osvgpu_encode_ce_push4_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 src512", osvgpu_encode_ce_push4_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push4 src512 set", push[0], 0x20018000u);
    expect_u32("ce push4 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 src512 in", push[4], 0x00200500u);
    expect_u32("ce push4 src512 out", push[6], 0x00200a00u);
    expect_u32("ce push4 src512 pitch", push[7], 512u);
    expect_u32("ce push4 src512 length", push[9], 512u);
    expect_u32("ce push4 src512 lines", push[10], 1u);
    expect_u32("ce push4 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push4 src512 sema b", push[15], 0x00200980u);
    expect_u32("ce push4 src512 sema c", push[16], 0x53515568u);
    expect_u32("ce push4 src512 gp0", gp[0], 0x00200900u);
    expect_u32("ce push4 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 src512 off", OSVGPU_CE_PUSH4_SRC512_OFF, 0x900u);
    expect_u32("ce push4 src512 dst", OSVGPU_CE_PUSH4_SRC512_DST_CPU, 0xa00u);
    expect_u32("ce push4 src512 sema cpu", OSVGPU_CE_PUSH4_SRC512_SEMA_CPU, 0x980u);
    expect_u32("ce push4 src512 put", OSVGPU_CE_PUSH4_SRC512_GPPUT, 40u);
    expect_int("ce push4 src512 null", osvgpu_encode_ce_push4_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 src256", osvgpu_encode_ce_push4_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push4 src256 set", push[0], 0x20018000u);
    expect_u32("ce push4 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 src256 in", push[4], 0x00200a00u);
    expect_u32("ce push4 src256 out", push[6], 0x00200d00u);
    expect_u32("ce push4 src256 pitch", push[7], 256u);
    expect_u32("ce push4 src256 length", push[9], 256u);
    expect_u32("ce push4 src256 lines", push[10], 1u);
    expect_u32("ce push4 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push4 src256 sema b", push[15], 0x00200c80u);
    expect_u32("ce push4 src256 sema c", push[16], 0x53515569u);
    expect_u32("ce push4 src256 gp0", gp[0], 0x00200c00u);
    expect_u32("ce push4 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 src256 off", OSVGPU_CE_PUSH4_SRC256_OFF, 0xc00u);
    expect_u32("ce push4 src256 dst", OSVGPU_CE_PUSH4_SRC256_DST_CPU, 0xd00u);
    expect_u32("ce push4 src256 sema cpu", OSVGPU_CE_PUSH4_SRC256_SEMA_CPU, 0xc80u);
    expect_u32("ce push4 src256 put", OSVGPU_CE_PUSH4_SRC256_GPPUT, 41u);
    expect_int("ce push4 src256 null", osvgpu_encode_ce_push4_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push4_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push4 tail", osvgpu_encode_ce_push4_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push4 tail set", push[0], 0x20018000u);
    expect_u32("ce push4 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push4 tail in", push[4], 0x00200d00u);
    expect_u32("ce push4 tail out", push[6], 0x00200f00u);
    expect_u32("ce push4 tail pitch", push[7], 256u);
    expect_u32("ce push4 tail length", push[9], 256u);
    expect_u32("ce push4 tail lines", push[10], 1u);
    expect_u32("ce push4 tail launch", push[12], 0x00000185u);
    expect_u32("ce push4 tail sema b", push[15], 0x00200e80u);
    expect_u32("ce push4 tail sema c", push[16], 0x5351556au);
    expect_u32("ce push4 tail gp0", gp[0], 0x00200e00u);
    expect_u32("ce push4 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push4 tail off", OSVGPU_CE_PUSH4_TAIL_OFF, 0xe00u);
    expect_u32("ce push4 tail dst", OSVGPU_CE_PUSH4_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push4 tail sema cpu", OSVGPU_CE_PUSH4_TAIL_SEMA_CPU, 0xe80u);
    expect_u32("ce push4 tail put", OSVGPU_CE_PUSH4_TAIL_GPPUT, 42u);
    expect_int("ce push4 tail null", osvgpu_encode_ce_push4_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 dma", osvgpu_encode_ce_push3_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push3 dma set", push[0], 0x20018000u);
    expect_u32("ce push3 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 dma in", push[4], 0x00100000u);
    expect_u32("ce push3 dma out", push[6], 0x001c0100u);
    expect_u32("ce push3 dma pitch", push[7], 16u);
    expect_u32("ce push3 dma length", push[9], 16u);
    expect_u32("ce push3 dma lines", push[10], 1u);
    expect_u32("ce push3 dma launch", push[12], 0x00000185u);
    expect_u32("ce push3 dma sema b", push[15], 0x001c00e0u);
    expect_u32("ce push3 dma sema c", push[16], 0x5351555cu);
    expect_u32("ce push3 dma gp0", gp[0], 0x001c0060u);
    expect_u32("ce push3 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 dma off", OSVGPU_CE_PUSH3_DMA_OFF, 0x60u);
    expect_u32("ce push3 dma put", OSVGPU_CE_PUSH3_DMA_GPPUT, 28u);
    expect_int("ce push3 dma null", osvgpu_encode_ce_push3_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 dma64", osvgpu_encode_ce_push3_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push3 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push3 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push3 dma64 out", push[6], 0x001c0200u);
    expect_u32("ce push3 dma64 pitch", push[7], 64u);
    expect_u32("ce push3 dma64 length", push[9], 64u);
    expect_u32("ce push3 dma64 lines", push[10], 1u);
    expect_u32("ce push3 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push3 dma64 sema b", push[15], 0x001c0180u);
    expect_u32("ce push3 dma64 sema c", push[16], 0x5351555du);
    expect_u32("ce push3 dma64 gp0", gp[0], 0x001c0110u);
    expect_u32("ce push3 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 dma64 off", OSVGPU_CE_PUSH3_DMA64_OFF, 0x110u);
    expect_u32("ce push3 dma64 put", OSVGPU_CE_PUSH3_DMA64_GPPUT, 29u);
    expect_int("ce push3 dma64 null", osvgpu_encode_ce_push3_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 dma256", osvgpu_encode_ce_push3_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push3 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push3 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push3 dma256 out", push[6], 0x001c0300u);
    expect_u32("ce push3 dma256 pitch", push[7], 256u);
    expect_u32("ce push3 dma256 length", push[9], 256u);
    expect_u32("ce push3 dma256 lines", push[10], 1u);
    expect_u32("ce push3 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push3 dma256 sema b", push[15], 0x001c02c0u);
    expect_u32("ce push3 dma256 sema c", push[16], 0x5351555eu);
    expect_u32("ce push3 dma256 gp0", gp[0], 0x001c0240u);
    expect_u32("ce push3 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 dma256 off", OSVGPU_CE_PUSH3_DMA256_OFF, 0x240u);
    expect_u32("ce push3 dma256 put", OSVGPU_CE_PUSH3_DMA256_GPPUT, 30u);
    expect_int("ce push3 dma256 null", osvgpu_encode_ce_push3_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 dma1024", osvgpu_encode_ce_push3_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push3 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push3 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push3 dma1024 out", push[6], 0x001c0500u);
    expect_u32("ce push3 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push3 dma1024 length", push[9], 1024u);
    expect_u32("ce push3 dma1024 lines", push[10], 1u);
    expect_u32("ce push3 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push3 dma1024 sema b", push[15], 0x001c0480u);
    expect_u32("ce push3 dma1024 sema c", push[16], 0x5351555fu);
    expect_u32("ce push3 dma1024 gp0", gp[0], 0x001c0400u);
    expect_u32("ce push3 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 dma1024 off", OSVGPU_CE_PUSH3_DMA1024_OFF, 0x400u);
    expect_u32("ce push3 dma1024 put", OSVGPU_CE_PUSH3_DMA1024_GPPUT, 31u);
    expect_int("ce push3 dma1024 null", osvgpu_encode_ce_push3_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 src512", osvgpu_encode_ce_push3_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push3 src512 set", push[0], 0x20018000u);
    expect_u32("ce push3 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 src512 in", push[4], 0x001c0500u);
    expect_u32("ce push3 src512 out", push[6], 0x001c0a00u);
    expect_u32("ce push3 src512 pitch", push[7], 512u);
    expect_u32("ce push3 src512 length", push[9], 512u);
    expect_u32("ce push3 src512 lines", push[10], 1u);
    expect_u32("ce push3 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push3 src512 sema b", push[15], 0x001c0980u);
    expect_u32("ce push3 src512 sema c", push[16], 0x53515560u);
    expect_u32("ce push3 src512 gp0", gp[0], 0x001c0900u);
    expect_u32("ce push3 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 src512 off", OSVGPU_CE_PUSH3_SRC512_OFF, 0x900u);
    expect_u32("ce push3 src512 put", OSVGPU_CE_PUSH3_SRC512_GPPUT, 32u);
    expect_int("ce push3 src512 null", osvgpu_encode_ce_push3_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 src256", osvgpu_encode_ce_push3_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push3 src256 set", push[0], 0x20018000u);
    expect_u32("ce push3 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 src256 in", push[4], 0x001c0a00u);
    expect_u32("ce push3 src256 out", push[6], 0x001c0d00u);
    expect_u32("ce push3 src256 pitch", push[7], 256u);
    expect_u32("ce push3 src256 length", push[9], 256u);
    expect_u32("ce push3 src256 lines", push[10], 1u);
    expect_u32("ce push3 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push3 src256 sema b", push[15], 0x001c0c80u);
    expect_u32("ce push3 src256 sema c", push[16], 0x53515561u);
    expect_u32("ce push3 src256 gp0", gp[0], 0x001c0c00u);
    expect_u32("ce push3 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 src256 off", OSVGPU_CE_PUSH3_SRC256_OFF, 0xc00u);
    expect_u32("ce push3 src256 put", OSVGPU_CE_PUSH3_SRC256_GPPUT, 33u);
    expect_int("ce push3 src256 null", osvgpu_encode_ce_push3_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push3_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push3 tail", osvgpu_encode_ce_push3_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push3 tail set", push[0], 0x20018000u);
    expect_u32("ce push3 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push3 tail in", push[4], 0x001c0d00u);
    expect_u32("ce push3 tail out", push[6], 0x001c0f00u);
    expect_u32("ce push3 tail pitch", push[7], 256u);
    expect_u32("ce push3 tail length", push[9], 256u);
    expect_u32("ce push3 tail lines", push[10], 1u);
    expect_u32("ce push3 tail launch", push[12], 0x00000185u);
    expect_u32("ce push3 tail sema b", push[15], 0x001c0e80u);
    expect_u32("ce push3 tail sema c", push[16], 0x53515562u);
    expect_u32("ce push3 tail gp0", gp[0], 0x001c0e00u);
    expect_u32("ce push3 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push3 tail off", OSVGPU_CE_PUSH3_TAIL_OFF, 0xe00u);
    expect_u32("ce push3 tail dst", OSVGPU_CE_PUSH3_TAIL_DST_CPU, 0xf00u);
    expect_u32("ce push3 tail put", OSVGPU_CE_PUSH3_TAIL_GPPUT, 34u);
    expect_int("ce push3 tail null", osvgpu_encode_ce_push3_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_dma(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 dma", osvgpu_encode_ce_push2_dma(push, gp), OSVGPU_OK);
    expect_u32("ce push2 dma set", push[0], 0x20018000u);
    expect_u32("ce push2 dma class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 dma in", push[4], 0x00100000u);
    expect_u32("ce push2 dma out", push[6], 0x00180100u);
    expect_u32("ce push2 dma pitch", push[7], 16u);
    expect_u32("ce push2 dma length", push[9], 16u);
    expect_u32("ce push2 dma lines", push[10], 1u);
    expect_u32("ce push2 dma launch", push[12], 0x00000185u);
    expect_u32("ce push2 dma sema b", push[15], 0x001800e0u);
    expect_u32("ce push2 dma sema c", push[16], 0x53515554u);
    expect_u32("ce push2 dma gp0", gp[0], 0x00180060u);
    expect_u32("ce push2 dma gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 dma off", OSVGPU_CE_PUSH2_DMA_OFF, 0x60u);
    expect_u32("ce push2 dma put", OSVGPU_CE_PUSH2_DMA_GPPUT, 20u);
    expect_int("ce push2 dma null", osvgpu_encode_ce_push2_dma(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_dma64(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 dma64", osvgpu_encode_ce_push2_dma64(push, gp), OSVGPU_OK);
    expect_u32("ce push2 dma64 set", push[0], 0x20018000u);
    expect_u32("ce push2 dma64 class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 dma64 in", push[4], 0x00100000u);
    expect_u32("ce push2 dma64 out", push[6], 0x00180200u);
    expect_u32("ce push2 dma64 pitch", push[7], 64u);
    expect_u32("ce push2 dma64 length", push[9], 64u);
    expect_u32("ce push2 dma64 lines", push[10], 1u);
    expect_u32("ce push2 dma64 launch", push[12], 0x00000185u);
    expect_u32("ce push2 dma64 sema b", push[15], 0x00180180u);
    expect_u32("ce push2 dma64 sema c", push[16], 0x53515555u);
    expect_u32("ce push2 dma64 gp0", gp[0], 0x00180110u);
    expect_u32("ce push2 dma64 gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 dma64 off", OSVGPU_CE_PUSH2_DMA64_OFF, 0x110u);
    expect_u32("ce push2 dma64 put", OSVGPU_CE_PUSH2_DMA64_GPPUT, 21u);
    expect_int("ce push2 dma64 null", osvgpu_encode_ce_push2_dma64(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_dma256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 dma256", osvgpu_encode_ce_push2_dma256(push, gp), OSVGPU_OK);
    expect_u32("ce push2 dma256 set", push[0], 0x20018000u);
    expect_u32("ce push2 dma256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 dma256 in", push[4], 0x00100000u);
    expect_u32("ce push2 dma256 out", push[6], 0x00180300u);
    expect_u32("ce push2 dma256 pitch", push[7], 256u);
    expect_u32("ce push2 dma256 length", push[9], 256u);
    expect_u32("ce push2 dma256 lines", push[10], 1u);
    expect_u32("ce push2 dma256 launch", push[12], 0x00000185u);
    expect_u32("ce push2 dma256 sema b", push[15], 0x001802c0u);
    expect_u32("ce push2 dma256 sema c", push[16], 0x53515556u);
    expect_u32("ce push2 dma256 gp0", gp[0], 0x00180240u);
    expect_u32("ce push2 dma256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 dma256 off", OSVGPU_CE_PUSH2_DMA256_OFF, 0x240u);
    expect_u32("ce push2 dma256 put", OSVGPU_CE_PUSH2_DMA256_GPPUT, 22u);
    expect_int("ce push2 dma256 null", osvgpu_encode_ce_push2_dma256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_dma1024(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 dma1024", osvgpu_encode_ce_push2_dma1024(push, gp), OSVGPU_OK);
    expect_u32("ce push2 dma1024 set", push[0], 0x20018000u);
    expect_u32("ce push2 dma1024 class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 dma1024 in", push[4], 0x00100000u);
    expect_u32("ce push2 dma1024 out", push[6], 0x00180500u);
    expect_u32("ce push2 dma1024 pitch", push[7], 1024u);
    expect_u32("ce push2 dma1024 length", push[9], 1024u);
    expect_u32("ce push2 dma1024 lines", push[10], 1u);
    expect_u32("ce push2 dma1024 launch", push[12], 0x00000185u);
    expect_u32("ce push2 dma1024 sema b", push[15], 0x00180480u);
    expect_u32("ce push2 dma1024 sema c", push[16], 0x53515557u);
    expect_u32("ce push2 dma1024 gp0", gp[0], 0x00180400u);
    expect_u32("ce push2 dma1024 gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 dma1024 off", OSVGPU_CE_PUSH2_DMA1024_OFF, 0x400u);
    expect_u32("ce push2 dma1024 put", OSVGPU_CE_PUSH2_DMA1024_GPPUT, 23u);
    expect_int("ce push2 dma1024 null", osvgpu_encode_ce_push2_dma1024(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_src512(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 src512", osvgpu_encode_ce_push2_src512(push, gp), OSVGPU_OK);
    expect_u32("ce push2 src512 set", push[0], 0x20018000u);
    expect_u32("ce push2 src512 class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 src512 in", push[4], 0x00180500u);
    expect_u32("ce push2 src512 out", push[6], 0x00180a00u);
    expect_u32("ce push2 src512 pitch", push[7], 512u);
    expect_u32("ce push2 src512 length", push[9], 512u);
    expect_u32("ce push2 src512 lines", push[10], 1u);
    expect_u32("ce push2 src512 launch", push[12], 0x00000185u);
    expect_u32("ce push2 src512 sema b", push[15], 0x00180980u);
    expect_u32("ce push2 src512 sema c", push[16], 0x53515558u);
    expect_u32("ce push2 src512 gp0", gp[0], 0x00180900u);
    expect_u32("ce push2 src512 gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 src512 off", OSVGPU_CE_PUSH2_SRC512_OFF, 0x900u);
    expect_u32("ce push2 src512 put", OSVGPU_CE_PUSH2_SRC512_GPPUT, 24u);
    expect_int("ce push2 src512 null", osvgpu_encode_ce_push2_src512(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_src256(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 src256", osvgpu_encode_ce_push2_src256(push, gp), OSVGPU_OK);
    expect_u32("ce push2 src256 set", push[0], 0x20018000u);
    expect_u32("ce push2 src256 class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 src256 in", push[4], 0x00180a00u);
    expect_u32("ce push2 src256 out", push[6], 0x00180d00u);
    expect_u32("ce push2 src256 pitch", push[7], 256u);
    expect_u32("ce push2 src256 length", push[9], 256u);
    expect_u32("ce push2 src256 lines", push[10], 1u);
    expect_u32("ce push2 src256 launch", push[12], 0x00000185u);
    expect_u32("ce push2 src256 sema b", push[15], 0x00180c80u);
    expect_u32("ce push2 src256 sema c", push[16], 0x53515559u);
    expect_u32("ce push2 src256 gp0", gp[0], 0x00180c00u);
    expect_u32("ce push2 src256 gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 src256 off", OSVGPU_CE_PUSH2_SRC256_OFF, 0xc00u);
    expect_u32("ce push2 src256 put", OSVGPU_CE_PUSH2_SRC256_GPPUT, 25u);
    expect_int("ce push2 src256 null", osvgpu_encode_ce_push2_src256(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_ce_push2_tail(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode ce push2 tail", osvgpu_encode_ce_push2_tail(push, gp), OSVGPU_OK);
    expect_u32("ce push2 tail set", push[0], 0x20018000u);
    expect_u32("ce push2 tail class", push[1], 0x0000c7b5u);
    expect_u32("ce push2 tail in", push[4], 0x00180d00u);
    expect_u32("ce push2 tail out", push[6], 0x00180f00u);
    expect_u32("ce push2 tail pitch", push[7], 256u);
    expect_u32("ce push2 tail length", push[9], 256u);
    expect_u32("ce push2 tail lines", push[10], 1u);
    expect_u32("ce push2 tail launch", push[12], 0x00000185u);
    expect_u32("ce push2 tail sema b", push[15], 0x00180e80u);
    expect_u32("ce push2 tail sema c", push[16], 0x5351555au);
    expect_u32("ce push2 tail gp0", gp[0], 0x00180e00u);
    expect_u32("ce push2 tail gp1", gp[1], 0x00004801u);
    expect_u32("ce push2 tail off", OSVGPU_CE_PUSH2_TAIL_OFF, 0xe00u);
    expect_u32("ce push2 tail put", OSVGPU_CE_PUSH2_TAIL_GPPUT, 26u);
    expect_int("ce push2 tail null", osvgpu_encode_ce_push2_tail(NULL, gp),
               OSVGPU_ERR_ARGUMENT);
}

static void test_c997_program(void)
{
    uint32_t push[OSVGPU_C997_PROGRAM_DWORDS + 1u];
    size_t count;
    for (unsigned stage = 0; stage < 3; ++stage) {
        const uint32_t types[] = {5, 1, 4};
        const uint32_t groups[] = {4, 0, 3};
        uint32_t type = types[stage];
        memset(push, 0xcc, sizeof(push));
        expect_int("program encode", osvgpu_encode_c997_program(
            UINT64_C(0x1234567800), stage, 24, stage == 1 ? 112 : 256,
            push, OSVGPU_C997_PROGRAM_DWORDS, &count), OSVGPU_OK);
        expect_u32("program words", (uint32_t)count, 11);
        expect_u32("program class", push[1], 0xc997);
        /* Decode packet addresses/counts independently from emitted data. */
        expect_u32("program enable method", (push[2] & 0x1fffu) * 4, 0x2000 + 64*type);
        expect_u32("program enable count", (push[2] >> 16) & 0x1fff, 1);
        expect_u32("program enable data", push[3], (type << 4) | 1);
        expect_u32("program address method", (push[4] & 0x1fff) * 4, 0x2014 + 64*type);
        expect_u32("program address count", (push[4] >> 16) & 0x1fff, 3);
        expect_u32("program upper", push[5], 0x12);
        expect_u32("program lower", push[6], 0x34567800);
        expect_u32("program prefetch", push[7], stage == 1 ? 1 : 2);
        expect_u32("program register method", (push[8] & 0x1fff) * 4, 0x200c + 64*type);
        expect_u32("program register count", (push[8] >> 16) & 0x1fff, 2);
        expect_u32("program gprs", push[9], 24);
        expect_u32("program binding", push[10], groups[stage]);
        expect_u32("program capacity guard", push[11], 0xcccccccc);
    }
    expect_int("program prefetch clamp", osvgpu_encode_c997_program(0x1000,1,24,65536,push,11,&count),OSVGPU_OK);
    expect_u32("program clamp value",push[7],127);
    memset(push,0xcc,sizeof(push));
    expect_int("program bad alignment",osvgpu_encode_c997_program(0x1001,1,24,112,push,11,&count),OSVGPU_ERR_RANGE);
    expect_u32("program untouched",push[0],0xcccccccc);
    expect_int("program bad stage",osvgpu_encode_c997_program(0x1000,3,24,112,push,11,&count),OSVGPU_ERR_RANGE);
    expect_int("program bad gprs",osvgpu_encode_c997_program(0x1000,1,256,112,push,11,&count),OSVGPU_ERR_RANGE);
    expect_int("program short buffer",osvgpu_encode_c997_program(0x1000,1,24,112,push,10,&count),OSVGPU_ERR_RANGE);
    expect_int("program VA wrap",osvgpu_encode_c997_program(OSVGPU_GPFIFO_GPU_VA_LIMIT-128,1,24,112,push,11,&count),OSVGPU_ERR_RANGE);
}

static void test_graphics_fence(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS], gp[2];
    expect_int("graphics fence", osvgpu_encode_graphics_fence(push, gp), OSVGPU_OK);
    expect_u32("fence legacy method", (push[0] & 0x1fffu) * 4, 0x10u);
    expect_u32("fence method count", (push[0] >> 16) & 0x1fffu, 4u);
    expect_u32("fence release operation", push[4] & 0x1fu, 2u);
    expect_u32("fence WFI enabled", (push[4] >> 20) & 1u, 0u);
    expect_u32("fence 4-byte payload", (push[4] >> 24) & 1u, 1u);
    expect_u32("fence release payload", push[3], 0x53515531u);
    expect_int("fence null push", osvgpu_encode_graphics_fence(NULL, gp), OSVGPU_ERR_ARGUMENT);
    expect_int("fence null fifo", osvgpu_encode_graphics_fence(push, NULL), OSVGPU_ERR_ARGUMENT);
}

static void test_host_sema(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode sema", osvgpu_encode_host_sema(push, gp), OSVGPU_OK);
    expect_u32("sema hdr", push[0], 0x20040004u);
    expect_u32("sema a", push[1], 1u);
    expect_u32("sema b", push[2], 0x00040100u);
    expect_u32("sema c", push[3], 0x53515531u);
    expect_u32("sema d", push[4], 0x01100002u);
    expect_u32("gp0", gp[0], 0x00040000u);
    expect_u32("gp1", gp[1], 0x00001401u);
    expect_int("sema null", osvgpu_encode_host_sema(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_gpfifo_entry(void)
{
    uint32_t entry[2] = {0, 0};

    expect_int("gpfifo encode", osvgpu_encode_gpfifo_entry(
        0x0000000100040000ull, 5, entry), OSVGPU_OK);
    expect_u32("gpfifo low", entry[0], OSVGPU_HOST_GP_ENTRY0);
    expect_u32("gpfifo high length", entry[1], OSVGPU_HOST_GP_ENTRY1);

    expect_int("gpfifo max", osvgpu_encode_gpfifo_entry(
        OSVGPU_GPFIFO_GPU_VA_LIMIT - 4ull,
        OSVGPU_GPFIFO_MAX_DWORDS, entry),
        OSVGPU_OK);
    expect_u32("gpfifo max low", entry[0], 0xfffffffcu);
    expect_u32("gpfifo max high length", entry[1], 0x3ffffcffu);
    expect_int("gpfifo null", osvgpu_encode_gpfifo_entry(
        0x1000, 1, NULL), OSVGPU_ERR_ARGUMENT);
    expect_int("gpfifo zero length", osvgpu_encode_gpfifo_entry(
        0x1000, 0, entry), OSVGPU_ERR_RANGE);
    expect_int("gpfifo oversized length", osvgpu_encode_gpfifo_entry(
        0x1000, OSVGPU_GPFIFO_MAX_DWORDS + 1u, entry), OSVGPU_ERR_RANGE);
    expect_int("gpfifo unaligned address", osvgpu_encode_gpfifo_entry(
        0x1001, 1, entry), OSVGPU_ERR_RANGE);
    expect_int("gpfifo address over 40 bits", osvgpu_encode_gpfifo_entry(
        OSVGPU_GPFIFO_GPU_VA_LIMIT, 1, entry), OSVGPU_ERR_RANGE);
}

static void test_gpfifo_ring_reserve(void)
{
    uint32_t next_put = 0;

    expect_int("gpfifo ring empty", osvgpu_gpfifo_ring_reserve(
        0, 0, OSVGPU_CHANNEL_ENTRIES, 1, &next_put), OSVGPU_OK);
    expect_u32("gpfifo ring empty next", next_put, 1);
    expect_int("gpfifo ring wrap", osvgpu_gpfifo_ring_reserve(
        OSVGPU_CHANNEL_ENTRIES - 1u, OSVGPU_CHANNEL_ENTRIES - 1u,
        OSVGPU_CHANNEL_ENTRIES, 1, &next_put), OSVGPU_OK);
    expect_u32("gpfifo ring wrapped next", next_put, 0);
    expect_int("gpfifo ring one slot", osvgpu_gpfifo_ring_reserve(
        2, 0, 4, 1, &next_put), OSVGPU_OK);
    expect_u32("gpfifo ring one slot next", next_put, 3);
    expect_int("gpfifo ring full", osvgpu_gpfifo_ring_reserve(
        2, 0, 4, 2, &next_put), OSVGPU_ERR_RANGE);
    expect_int("gpfifo ring bad put", osvgpu_gpfifo_ring_reserve(
        4, 0, 4, 1, &next_put), OSVGPU_ERR_RANGE);
    expect_int("gpfifo ring tiny", osvgpu_gpfifo_ring_reserve(
        0, 0, 1, 1, &next_put), OSVGPU_ERR_RANGE);
    expect_int("gpfifo ring null", osvgpu_gpfifo_ring_reserve(
        0, 0, 4, 1, NULL), OSVGPU_ERR_ARGUMENT);
}

static void test_nv9097_clear_encoder(void)
{
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t rgba[4] = {
        0x3f800000u, 0x3f000000u, 0x00000000u, 0x3f800000u
    };
    size_t written = 0;

    expect_int("nv9097 clear encode", osvgpu_encode_nv9097_clear_b8g8r8a8(
        0x0000000123456000ull, 128, 32, 16, rgba, push,
        OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_OK);
    expect_u32("nv9097 clear dwords", (uint32_t)written,
               OSVGPU_NV9097_CLEAR_DWORDS);
    expect_u32("nv9097 set object header", push[0], 0x20010000u);
    expect_u32("nv9097 set object class", push[1], OSVGPU_ADA_A);
    expect_u32("nv9097 MME start header", push[2], 0x20020047u);
    expect_u32("nv9097 MME start macro id", push[3], 0u);
    expect_u32("nv9097 MME start address", push[4], 0u);
    expect_u32("nv9097 MME instruction header", push[5], 0xa02e0045u);
    expect_u32("nv9097 MME instruction pointer", push[6], 0u);
    expect_u32("nv9097 MME instruction first", push[7], 0x00000003u);
    expect_u32("nv9097 MME instruction last", push[51], 0x318c0300u);
    expect_u32("nv9097 MME FIFO config", push[52], 0x8001015du);
    expect_u32("nv9097 MME view mask scratch", push[53], 0x80000d08u);
    expect_u32("nv9097 target header", push[54], 0x20020200u);
    expect_u32("nv9097 target high", push[55], 1u);
    expect_u32("nv9097 target low", push[56], 0x23456000u);
    expect_u32("nv9097 dimension header", push[57], 0x20020202u);
    expect_u32("nv9097 pitch", push[58], 128u);
    expect_u32("nv9097 format", push[61], 0xcfu);
    expect_u32("nv9097 pitch layout", push[62], 0x1000u);
    expect_u32("nv9097 target enable header", push[73], 0x200100c4u);
    expect_u32("nv9097 target enable", push[74], 1u);
    expect_u32("nv9097 color write mask", push[78], 0x1111u);
    expect_u32("nv9097 single CT write", push[80], 1u);
    expect_u32("nv9097 single ROP control header", push[81], 0x200104d7u);
    expect_u32("nv9097 single ROP control", push[82], 0u);
    expect_u32("nv9097 MRT enable", push[84], 1u);
    expect_u32("nv9097 surface clip horizontal header", push[87], 0x200103fdu);
    expect_u32("nv9097 surface clip width", push[88], 32u << 16);
    expect_u32("nv9097 surface clip vertical header", push[89], 0x200103feu);
    expect_u32("nv9097 surface clip height", push[90], 16u << 16);
    expect_u32("nv9097 clear control header", push[91], 0x2001043eu);
    expect_u32("nv9097 clear control uses rect", push[92], 0x10u);
    expect_u32("nv9097 clear-value header", push[93], 0x20040360u);
    expect_u32("nv9097 clear-value red", push[94], rgba[0]);
    expect_u32("nv9097 render override header", push[98], 0x20010651u);
    expect_u32("nv9097 render override always", push[99], 1u);
    expect_u32("nv9097 clear-rect header", push[100], 0x2002035bu);
    expect_u32("nv9097 clear-rect right", push[101], 32u << 16);
    expect_u32("nv9097 clear-rect bottom", push[102], 16u << 16);
    expect_u32("nv9097 window-clip enable header", push[103], 0x20010653u);
    expect_u32("nv9097 window-clip disabled", push[104], 0u);
    expect_u32("nv9097 MME clear call header", push[105], 0xa0020e00u);
    expect_u32("nv9097 MME clear payload", push[106], 0x3cu);
    expect_u32("nv9097 MME layer count", push[107], 1u);
    expect_u32("nv9097 render override restore header", push[108], 0x20010651u);
    expect_u32("nv9097 render override restore", push[109], 0u);

    expect_int("nv9097 clear short buffer", osvgpu_encode_nv9097_clear_b8g8r8a8(
        0x1000, 128, 32, 16, rgba, push,
        OSVGPU_NV9097_CLEAR_DWORDS - 1u, &written), OSVGPU_ERR_RANGE);
    expect_int("nv9097 clear bad pitch", osvgpu_encode_nv9097_clear_b8g8r8a8(
        0x1000, 64, 16, 16, rgba, push,
        OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_ERR_RANGE);
    expect_int("nv9097 clear unaligned target", osvgpu_encode_nv9097_clear_b8g8r8a8(
        0x1040, 128, 32, 16, rgba, push,
        OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_ERR_RANGE);
    expect_int("nv9097 clear null", osvgpu_encode_nv9097_clear_b8g8r8a8(
        0x1000, 128, 32, 16, rgba, NULL,
        OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_ERR_ARGUMENT);

    expect_int("nv9097 RGBA clear encode",
        osvgpu_encode_nv9097_clear_r8g8b8a8(
            0x0000000123456000ull, 128, 32, 16, rgba, push,
            OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_OK);
    expect_u32("nv9097 RGBA clear dwords", (uint32_t)written,
               OSVGPU_NV9097_CLEAR_DWORDS);
    expect_u32("nv9097 RGBA surface format", push[61], 0xd5u);
}

static void test_r16_float_render_target(void)
{
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t color[4] = {0x3e800000u, 0, 0, 0};
    size_t written;
    expect_u32("R16_FLOAT storage bytes", osvgpu_color_texel_bytes(OSVGPU_DXGI_FORMAT_R16_FLOAT), 2);
    expect_int("R16_FLOAT tiled clear", osvgpu_encode_c997_tiled_color_clear(
        0x1000, 128, 64, 16, 4096, OSVGPU_DXGI_FORMAT_R16_FLOAT, color, push,
        OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_OK);
    expect_u32("R16_FLOAT format selector", push[61], 0xf2u);
    expect_u32("R16_FLOAT red clear word", push[94], color[0]);
}

static void test_r32_float_render_target(void)
{
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t color[4] = {0x3e800000u, 0, 0, 0};
    size_t written;
    expect_u32("R32_FLOAT storage bytes", osvgpu_color_texel_bytes(OSVGPU_DXGI_FORMAT_R32_FLOAT), 4);
    expect_int("R32_FLOAT tiled clear", osvgpu_encode_c997_tiled_color_clear(
        0x1000, 128, 32, 16, 4096, OSVGPU_DXGI_FORMAT_R32_FLOAT, color, push,
        OSVGPU_NV9097_CLEAR_DWORDS, &written), OSVGPU_OK);
    expect_u32("R32_FLOAT format selector", push[61], 0xe5u);
    expect_u32("R32_FLOAT red clear word", push[94], color[0]);
}

static void test_rgb10a2_clear_encoder(void)
{
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t rgba[4] = {0x3e800000u, 0x3e000000u, 0x3f400000u, 0x3ec00000u};
    const uint32_t format = OSVGPU_DXGI_FORMAT_RGB10A2_UNORM;
    const size_t capacity = OSVGPU_NV9097_CLEAR_DWORDS;
    size_t written;

    expect_int("RGB10A2 linear clear", osvgpu_encode_c997_linear_color_clear(
        0x1000, 128, 32, 16, format, rgba, push, capacity, &written), OSVGPU_OK);
    expect_u32("RGB10A2 linear format", push[61], 0xd1u);
    expect_u32("RGB10A2 pitch layout", push[62], 0x1000u);
    for (unsigned i = 0; i < 4; ++i)
        expect_u32("RGB10A2 float clear component", push[94 + i], rgba[i]);

    expect_int("RGB10A2 block-linear clear", osvgpu_encode_c997_tiled_color_clear(
        0x1000, 128, 32, 16, 4096, format, rgba, push, capacity, &written), OSVGPU_OK);
    expect_u32("RGB10A2 block-linear format", push[61], 0xd1u);
    expect_u32("RGB10A2 block-linear layout", push[62], 0u);
    expect_u32("RGB10A2 block-linear width", push[58], 32u);
    expect_int("RGB10A2 short MME configuration", osvgpu_encode_c997_linear_color_clear(
        0x1000, 128, 32, 16, format, rgba, push, 52, &written), OSVGPU_ERR_RANGE);
    expect_u32("RGB10A2 rejected word count", (uint32_t)written, 0u);
    expect_int("RGB10A2 typeless clear rejected", osvgpu_encode_c997_linear_color_clear(
        0x1000, 128, 32, 16, 23u, rgba, push, capacity, &written), OSVGPU_ERR_RANGE);
}

static void test_bgrx8_clear_encoder(void)
{
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t rgba[4] = {0x3e800000u, 0x3e000000u, 0x3f400000u, 0};
    const size_t capacity = OSVGPU_NV9097_CLEAR_DWORDS;
    size_t written;

    expect_int("BGRX8 linear clear", osvgpu_encode_c997_linear_color_clear(
        0x1000, 512, 65, 9, OSVGPU_DXGI_FORMAT_BGRX8_UNORM, rgba, push, capacity, &written),
        OSVGPU_OK);
    expect_u32("BGRX8 linear dwords", written, capacity);
    expect_u32("BGRX8 BGRA format", push[61], 0xcfu);
    expect_u32("BGRX8 pitch layout", push[62], 0x1000u);
    for (unsigned i = 0; i < 3; ++i)
        expect_u32("BGRX8 float clear component", push[94 + i], rgba[i]);
    expect_u32("BGRX8 opaque X byte", push[97], 0x3f800000u);
}

static void test_rgba8_4x_clear_encoder(void)
{
    uint32_t push[OSVGPU_NV9097_CLEAR_DWORDS];
    const uint32_t rgba[4] = {0, 0, 0, 0x3f800000};
    const size_t capacity = OSVGPU_NV9097_CLEAR_DWORDS;
    size_t written;

    expect_int("RGBA8 4x clear", osvgpu_encode_c997_rgba8_4x_clear(
        0x1000, 128, 9, 5, 2048, rgba, push, capacity, &written), OSVGPU_OK);
    expect_u32("RGBA8 4x dwords", (uint32_t)written, capacity);
    expect_u32("RGBA8 4x sample stride", push[58], 32);
    expect_u32("RGBA8 4x sample height", push[59], 10);
    expect_u32("RGBA8 4x format", push[61], 0xd5);
    expect_u32("RGBA8 4x block-linear memory", push[62], 0);
    expect_u32("RGBA8 4x array pitch", push[65], 512);
    expect_u32("RGBA8 4x AA enable", push[68], 1);
    expect_u32("RGBA8 4x AA mode", push[70], 2);
    expect_u32("RGBA8 4x clip width", push[88], 9u << 16);
    expect_u32("RGBA8 4x clip height", push[90], 5u << 16);
    expect_u32("RGBA8 4x clear width", push[101], 9u << 16);
    expect_u32("RGBA8 4x clear height", push[102], 5u << 16);
    expect_int("RGBA8 4x truncated backing", osvgpu_encode_c997_rgba8_4x_clear(
        0x1000, 128, 9, 5, 2047, rgba, push, capacity, &written), OSVGPU_ERR_RANGE);
    expect_u32("RGBA8 4x truncated word count", (uint32_t)written, 0);
    expect_int("RGBA8 4x single-sample pitch", osvgpu_encode_c997_rgba8_4x_clear(
        0x1000, 64, 9, 5, 2048, rgba, push, capacity, &written), OSVGPU_ERR_RANGE);
}

static void test_nv9097_report_semaphore(void)
{
    uint32_t push[OSVGPU_NV9097_REPORT_DWORDS];

    expect_int("nv9097 report encode", osvgpu_encode_nv9097_report_semaphore(
        0x0000000100480008ull, OSVGPU_NV9097_REPORT_MARKER, push), OSVGPU_OK);
    expect_u32("nv9097 report dwords", OSVGPU_NV9097_REPORT_DWORDS, 7u);
    expect_u32("nv9097 report flush header", push[0], 0x20010451u);
    expect_u32("nv9097 report flush payload", push[1], 0u);
    expect_u32("nv9097 report fields header", push[2], 0x200406c0u);
    expect_u32("nv9097 report address high", push[3], 1u);
    expect_u32("nv9097 report address low", push[4], 0x00480008u);
    expect_u32("nv9097 report payload", push[5], OSVGPU_NV9097_REPORT_MARKER);
    expect_u32("nv9097 report release control", push[6], 0x1000f010u);
    expect_int("nv9097 report unaligned address",
        osvgpu_encode_nv9097_report_semaphore(0x1001u, 1u, push),
        OSVGPU_ERR_RANGE);
    expect_int("nv9097 report address too high",
        osvgpu_encode_nv9097_report_semaphore(
            OSVGPU_GPFIFO_GPU_VA_LIMIT, 1u, push), OSVGPU_ERR_RANGE);
    expect_int("nv9097 report null",
        osvgpu_encode_nv9097_report_semaphore(0x1000u, 1u, NULL),
        OSVGPU_ERR_ARGUMENT);
}

static void test_nv9097_class_probe(void)
{
    uint32_t push[OSVGPU_NV9097_CLASS_PROBE_DWORDS];
    size_t written = 0;

    expect_int("nv9097 class probe encode", osvgpu_encode_nv9097_class_probe(
        0x0000000100480008ull, OSVGPU_NV9097_REPORT_MARKER, push,
        &written), OSVGPU_OK);
    expect_u32("nv9097 class probe dwords", (uint32_t)written,
               OSVGPU_NV9097_CLASS_PROBE_DWORDS);
    expect_u32("nv9097 class probe bind header", push[0], 0x20010000u);
    expect_u32("nv9097 class probe class", push[1], OSVGPU_ADA_A);
    expect_u32("nv9097 class probe nop header", push[2], 0x20010040u);
    expect_u32("nv9097 class probe nop value", push[3], 0u);
    expect_u32("nv9097 class probe report flush", push[4], 0x20010451u);
    expect_u32("nv9097 class probe report header", push[6], 0x200406c0u);
    expect_u32("nv9097 class probe report address", push[7], 1u);
    expect_u32("nv9097 class probe report payload", push[9],
               OSVGPU_NV9097_REPORT_MARKER);
    expect_int("nv9097 class probe unaligned report",
        osvgpu_encode_nv9097_class_probe(0x1001u, 1u, push, &written),
        OSVGPU_ERR_RANGE);
    expect_int("nv9097 class probe null push",
        osvgpu_encode_nv9097_class_probe(0x1000u, 1u, NULL, &written),
        OSVGPU_ERR_ARGUMENT);
    expect_int("nv9097 class probe null written",
        osvgpu_encode_nv9097_class_probe(0x1000u, 1u, push, NULL),
        OSVGPU_ERR_ARGUMENT);
}

static void test_nv9097_mme_load_probe(void)
{
    uint32_t push[OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS];
    size_t written = 0;

    expect_int("nv9097 MME load probe encode",
        osvgpu_encode_nv9097_mme_load_probe(0x0000000100480008ull,
            OSVGPU_NV9097_REPORT_MARKER, push, &written), OSVGPU_OK);
    expect_u32("nv9097 MME load probe dwords", (uint32_t)written,
               OSVGPU_NV9097_MME_LOAD_PROBE_DWORDS);
    expect_u32("nv9097 MME load probe bind", push[1], OSVGPU_ADA_A);
    expect_u32("nv9097 MME load probe start header", push[2],
               0x20020047u);
    expect_u32("nv9097 MME load probe instruction header", push[5],
               0xa00a0045u);
    expect_u32("nv9097 MME load probe instruction pointer", push[6], 0u);
    expect_u32("nv9097 MME load probe first word", push[7], 0x00d40007u);
    expect_u32("nv9097 MME load probe final word", push[15], 0x318c0300u);
    expect_u32("nv9097 MME load probe nop", push[16], 0x20010040u);
    expect_u32("nv9097 MME load probe report", push[20], 0x200406c0u);
    expect_u32("nv9097 MME load probe payload", push[23],
               OSVGPU_NV9097_REPORT_MARKER);
    expect_int("nv9097 MME load probe unaligned report",
        osvgpu_encode_nv9097_mme_load_probe(0x1001u, 1u, push, &written),
        OSVGPU_ERR_RANGE);
    expect_int("nv9097 MME load probe null push",
        osvgpu_encode_nv9097_mme_load_probe(0x1000u, 1u, NULL, &written),
        OSVGPU_ERR_ARGUMENT);
    expect_int("nv9097 MME load probe null written",
        osvgpu_encode_nv9097_mme_load_probe(0x1000u, 1u, push, NULL),
        OSVGPU_ERR_ARGUMENT);
}

static void test_nv9097_mme_call_probe(void)
{
    uint32_t push[OSVGPU_NV9097_MME_CALL_PROBE_DWORDS];
    size_t written = 0;

    expect_int("nv9097 MME call probe encode",
        osvgpu_encode_nv9097_mme_call_probe(0x0000000100480008ull,
            OSVGPU_NV9097_REPORT_MARKER, push, &written), OSVGPU_OK);
    expect_u32("nv9097 MME call probe dwords", (uint32_t)written,
               OSVGPU_NV9097_MME_CALL_PROBE_DWORDS);
    expect_u32("nv9097 MME call probe load header", push[5],
               0xa00a0045u);
    expect_u32("nv9097 MME call probe call header", push[16],
               0xa0020e00u);
    expect_u32("nv9097 MME call probe arg0", push[17], 0u);
    expect_u32("nv9097 MME call probe arg1", push[18], 0u);
    expect_u32("nv9097 MME call probe report", push[21], 0x200406c0u);
    expect_u32("nv9097 MME call probe marker", push[24],
               OSVGPU_NV9097_REPORT_MARKER);
    expect_int("nv9097 MME call probe unaligned report",
        osvgpu_encode_nv9097_mme_call_probe(0x1001u, 1u, push, &written),
        OSVGPU_ERR_RANGE);
    expect_int("nv9097 MME call probe null push",
        osvgpu_encode_nv9097_mme_call_probe(0x1000u, 1u, NULL, &written),
        OSVGPU_ERR_ARGUMENT);
    expect_int("nv9097 MME call probe null written",
        osvgpu_encode_nv9097_mme_call_probe(0x1000u, 1u, push, NULL),
        OSVGPU_ERR_ARGUMENT);
}

static void test_host_sema2(void)
{
    uint32_t push[OSVGPU_HOST_SEMA_DWORDS];
    uint32_t gp[2];

    expect_int("encode sema2", osvgpu_encode_host_sema2(push, gp), OSVGPU_OK);
    expect_u32("sema2 hdr", push[0], 0x20040004u);
    expect_u32("sema2 a", push[1], 1u);
    expect_u32("sema2 b", push[2], 0x00040200u);
    expect_u32("sema2 c", push[3], 0x53515532u);
    expect_u32("sema2 d", push[4], 0x01100002u);
    expect_u32("gp2_0", gp[0], 0x00040020u);
    expect_u32("gp2_1", gp[1], 0x00001401u);
    expect_u32("sema2 off", OSVGPU_HOST_SEMA2_OFF, 0x20u);
    expect_u32("sema2 cpu", OSVGPU_HOST_SEMA2_CPU, 0x200u);
    expect_u32("sema2 put", OSVGPU_HOST_GPPUT2, 2u);
    expect_int("sema2 null", osvgpu_encode_host_sema2(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_i2m(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_i2m i2m;

    memset(&i2m, 0, sizeof i2m);
    i2m.h_client = 0xc1d00001u;
    i2m.h_parent = OSVGPU_CHANNEL_H_OBJECT;
    i2m.h_object = OSVGPU_I2M_H_OBJECT;
    i2m.h_class = OSVGPU_KEPLER_INLINE_TO_MEMORY_B;
    expect_int("encode i2m", osvgpu_encode_alloc_i2m(msg, sizeof msg, &i2m, 36), OSVGPU_OK);
    expect_int("read i2m", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("i2m length", header.length, 0x70u);
    expect_u32("i2m fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("i2m seq", header.sequence, 36u);
    expect_u32("i2m client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("i2m parent", *(uint32_t *)(msg + 36), OSVGPU_CHANNEL_H_OBJECT);
    expect_u32("i2m object", *(uint32_t *)(msg + 40), OSVGPU_I2M_H_OBJECT);
    expect_u32("i2m class", *(uint32_t *)(msg + 44), 0xa140u);
    expect_u32("i2m plen", *(uint32_t *)(msg + 48), 0u);
    i2m.h_parent = OSVGPU_TSG_H_OBJECT;
    expect_int("i2m tsg parent", osvgpu_encode_alloc_i2m(msg, sizeof msg, &i2m, 36),
               OSVGPU_ERR_FORMAT);
}

static void test_ce_dma_copy(void)
{
    uint32_t push[OSVGPU_CE_DMA_DWORDS];
    uint32_t gp[2];
    expect_int("encode ce dma copy",
               osvgpu_encode_ce_dma_copy(push, gp, 0x100000000ull,
                                         0x100100000ull, 16u, 0x53515542u),
               OSVGPU_OK);
    expect_u32("ce copy source hi", push[3], 1u);
    expect_u32("ce copy source lo", push[4], 0u);
    expect_u32("ce copy destination lo", push[6], 0x00100000u);
    expect_u32("ce copy length", push[9], 16u);
    expect_u32("ce copy completion", push[16], 0x53515542u);
    expect_u32("ce copy gp0", gp[0], OSVGPU_CE_DMA_GP0);
    expect_u32("ce copy gp1", gp[1], OSVGPU_CE_DMA_GP1);
    expect_int("ce copy unaligned", osvgpu_encode_ce_dma_copy(
                   push, gp, 0x100000001ull, 0x100100000ull, 16u, 1u),
               OSVGPU_ERR_RANGE);
    expect_int("ce copy oversized", osvgpu_encode_ce_dma_copy(
                   push, gp, 0x100000000ull, 0x100100000ull, 0x1004u, 1u),
               OSVGPU_ERR_RANGE);
}

static void test_ce_d16_upload(void)
{
    /* A padded source and an odd rectangle crossing both GOB axes. The
     * final row ends exactly at byte 116 and has no trailing pitch padding. */
    osvgpu_twod_buffer source = {UINT64_C(0x100000000), 116u};
    const uint64_t depth = UINT64_C(0x100100000);
    uint32_t push[OSVGPU_CE_D16_UPLOAD_DWORDS];
    size_t words = 0;
    const uint32_t expected[] = {
        0x20018000u, 0xc7b5u,
        0x200581c3u, 0x1000u, 64u, 11u, 1u, 0u,
        0x200281d3u, 30u, 6u,
        0x200181c2u, 0x10000u,
        0x20088100u, 1u, 4u, 1u, 0x100000u, 34u, 0u, 5u, 4u,
        0x200180c0u, 0x686u,
    };
    expect_int("D16 upload", osvgpu_encode_ce_d16_upload(&source, 4, 34, depth,
        2048, 35, 11, 30, 6, 5, 4, push, OSVGPU_CE_D16_UPLOAD_DWORDS, &words),
        OSVGPU_OK);
    expect_u32("D16 upload words", (uint32_t)words,
        (uint32_t)(sizeof(expected) / sizeof(expected[0])));
    expect_int("D16 upload methods", memcmp(push, expected, sizeof(expected)), 0);

    source.allocation_bytes = 115;
    expect_int("D16 upload truncated source", osvgpu_encode_ce_d16_upload(&source,
        4, 34, depth, 2048, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_u32("D16 rejection words", (uint32_t)words, 0);
    expect_int("D16 rejected push untouched", memcmp(push, expected, sizeof(expected)), 0);

    source.allocation_bytes = 116;
    expect_int("D16 upload truncated target", osvgpu_encode_ce_d16_upload(&source,
        4, 34, depth, 2047, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload logical right edge", osvgpu_encode_ce_d16_upload(&source,
        4, 34, depth, 2048, 34, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload logical bottom edge", osvgpu_encode_ce_d16_upload(&source,
        4, 34, depth, 2048, 35, 9, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload short pitch", osvgpu_encode_ce_d16_upload(&source,
        4, 8, depth, 2048, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload unaligned offset", osvgpu_encode_ce_d16_upload(&source,
        2, 34, depth, 2048, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload short push", osvgpu_encode_ce_d16_upload(&source,
        4, 34, depth, 2048, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS - 1, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload VA alias", osvgpu_encode_ce_d16_upload(&source,
        4, 34, source.gpu_va, 2048, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
    expect_int("D16 upload target VA overflow", osvgpu_encode_ce_d16_upload(&source,
        4, 34, (UINT64_C(1) << 49) - 512, 2048, 35, 11, 30, 6, 5, 4, push,
        OSVGPU_CE_D16_UPLOAD_DWORDS, &words), OSVGPU_ERR_RANGE);
}

static void test_ce_d16_batch(void)
{
    const osvgpu_twod_buffer source = {UINT64_C(0x100000000), 4096u};
    const osvgpu_twod_buffer destination = {UINT64_C(0x100100000), 4096u};
    const osvgpu_ce_d16_upload_region region = {4, 34, 30, 6, 5, 4};
    const uint64_t push_va = UINT64_C(0x210000fe0);
    const uint64_t completion_va = UINT64_C(0x210001060);
    const uint32_t ticket = 91u;
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], gp[2];
    uint32_t copy[OSVGPU_CE_D16_UPLOAD_DWORDS];
    size_t copy_words;

    expect_int("D16 batch encode", osvgpu_encode_ce_d16_batch(&source, 116,
        &destination, 35, 11, &region, push_va, completion_va, ticket, push, gp), OSVGPU_OK);
    expect_int("D16 batch copy fixture", osvgpu_encode_ce_d16_upload(&source, 4,
        34, destination.gpu_va, destination.allocation_bytes, 35, 11, 30, 6, 5, 4,
        copy, OSVGPU_CE_D16_UPLOAD_DWORDS, &copy_words), OSVGPU_OK);
    expect_int("D16 batch copies before release", memcmp(push, copy, sizeof(copy)), 0);
    const uint32_t release[] = {0x20040004u, 2u, 0x10001060u, ticket, 0x01000002u};
    expect_int("D16 batch wait-for-idle release",
        memcmp(push + OSVGPU_CE_D16_UPLOAD_DWORDS, release, sizeof(release)), 0);
    expect_u32("D16 batch GP address", gp[0], (uint32_t)push_va);
    expect_u32("D16 batch GP length", gp[1],
        (OSVGPU_CE_D16_BATCH_DWORDS << OSVGPU_GPFIFO_LENGTH_SHIFT) | 2u);

    uint32_t saved_push[OSVGPU_CE_D16_BATCH_DWORDS], saved_gp[2];
    memcpy(saved_push, push, sizeof(push));
    memcpy(saved_gp, gp, sizeof(gp));
    expect_int("D16 batch rejects logical overread into backing padding",
        osvgpu_encode_ce_d16_batch(&source, 115, &destination, 35, 11, &region,
            push_va, completion_va, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects completion in source padding",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            push_va, source.gpu_va + 128, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects push overlapping target",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            destination.gpu_va - 4, completion_va, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects release overlapping push",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            push_va, push_va + 16, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects push crossing GPFIFO address limit",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            OSVGPU_GPFIFO_GPU_VA_LIMIT - 4, completion_va, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects unaligned GPFIFO address",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            push_va + 1, completion_va, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects unaligned completion slot",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            push_va, completion_va + 4, ticket, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejects idle ticket",
        osvgpu_encode_ce_d16_batch(&source, 116, &destination, 35, 11, &region,
            push_va, completion_va, 0, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 batch rejected push untouched", memcmp(push, saved_push, sizeof(push)), 0);
    expect_int("D16 batch rejected GP entry untouched", memcmp(gp, saved_gp, sizeof(gp)), 0);
}

static void test_ce_d16_readback_batch(void)
{
    const osvgpu_twod_buffer image = {UINT64_C(0x3500010000), 4096};
    const osvgpu_twod_buffer buffer = {UINT64_C(0x3400020000), 8192};
    const osvgpu_ce_d16_upload_region region = {4, 34, 30, 6, 5, 4};
    const uint64_t push_va = UINT64_C(0x210000fe0);
    const uint64_t completion_va = UINT64_C(0x210001060);
    uint32_t push[OSVGPU_CE_D16_BATCH_DWORDS], gp[2];
    const uint32_t expected[] = {
        OSVGPU_CE_DMA_SET_HDR, OSVGPU_CE_DMA_SET_DATA,
        0x200581cau, 0x1000u, 64, 11, 1, 0,
        0x200281d1u, 30, 6, 0x200181c2u, 0x10000u,
        OSVGPU_CE_DMA_OFF_HDR, 0x35, 0x10000, 0x34, 0x20004,
        0, 34, 5, 4, OSVGPU_CE_DMA_LAUNCH_HDR, 0x706,
        0x20040004u, 2, 0x10001060, 91, 0x01000002u,
    };
    expect_int("D16 readback exact logical destination end",
        osvgpu_encode_ce_d16_readback_batch(&image, &buffer, 116, 35, 11,
            &region, push_va, completion_va, 91, push, gp), OSVGPU_OK);
    expect_int("D16 readback COPY0 and release words", memcmp(push, expected, sizeof(push)), 0);
    expect_u32("D16 readback GPFIFO address", gp[0], (uint32_t)push_va);
    expect_u32("D16 readback GPFIFO length", gp[1],
        (OSVGPU_CE_D16_BATCH_DWORDS << OSVGPU_GPFIFO_LENGTH_SHIFT) | 2u);
    uint32_t saved_gp[2];
    memcpy(saved_gp, gp, sizeof(gp));

    expect_int("D16 readback rejects logical overflow into allocation padding",
        osvgpu_encode_ce_d16_readback_batch(&image, &buffer, 115, 35, 11,
            &region, push_va, completion_va, 91, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 readback rejects allocation VA overlap",
        osvgpu_encode_ce_d16_readback_batch(&image, &image, 116, 35, 11,
            &region, push_va, completion_va, 91, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 readback rejects completion in destination padding",
        osvgpu_encode_ce_d16_readback_batch(&image, &buffer, 116, 35, 11,
            &region, push_va, buffer.gpu_va + 128, 91, push, gp), OSVGPU_ERR_RANGE);
    osvgpu_ce_d16_upload_region bad = region;
    bad.buffer_row_pitch_bytes = 8;
    expect_int("D16 readback rejects undersized pitch",
        osvgpu_encode_ce_d16_readback_batch(&image, &buffer, 116, 35, 11,
            &bad, push_va, completion_va, 91, push, gp), OSVGPU_ERR_RANGE);
    bad.buffer_row_pitch_bytes = UINT32_MAX - 1;
    expect_int("D16 readback rejects large pitch without wraparound",
        osvgpu_encode_ce_d16_readback_batch(&image, &buffer, 116, 35, 11,
            &bad, push_va, completion_va, 91, push, gp), OSVGPU_ERR_RANGE);
    bad = region;
    bad.image_x++;
    expect_int("D16 readback rejects source rectangle outside image",
        osvgpu_encode_ce_d16_readback_batch(&image, &buffer, 116, 35, 11,
            &bad, push_va, completion_va, 91, push, gp), OSVGPU_ERR_RANGE);
    expect_int("D16 readback rejected push untouched", memcmp(push, expected, sizeof(push)), 0);
    expect_int("D16 readback rejected GP untouched", memcmp(gp, saved_gp, sizeof(gp)), 0);
}

static void test_host_copy(void)
{
    uint32_t push[OSVGPU_COPY_DWORDS];
    uint32_t gp[2];

    expect_int("encode copy", osvgpu_encode_host_copy(push, gp), OSVGPU_OK);
    expect_u32("copy set", push[0], 0x20010000u);
    expect_u32("copy obj", push[1], OSVGPU_I2M_H_OBJECT);
    expect_u32("copy setup", push[2], 0x20050060u);
    expect_u32("copy len", push[3], 16u);
    expect_u32("copy lines", push[4], 1u);
    expect_u32("copy hi", push[5], 1u);
    expect_u32("copy lo", push[6], 0x00040300u);
    expect_u32("copy pitch", push[7], 16u);
    expect_u32("copy launch hdr", push[8], 0xa005006cu);
    expect_u32("copy launch", push[9], 0x11u);
    expect_u32("copy w0", push[10], OSVGPU_COPY_WORD0);
    expect_u32("copy w3", push[13], OSVGPU_COPY_WORD3);
    expect_u32("copy sema d", push[18], OSVGPU_COPY_SEMA_D);
    expect_u32("copy gp0", gp[0], OSVGPU_COPY_GP0);
    expect_u32("copy gp1", gp[1], (OSVGPU_COPY_DWORDS << 10) | 1u);
    expect_u32("copy put", OSVGPU_COPY_GPPUT, 3u);
    expect_int("copy null", osvgpu_encode_host_copy(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_gr(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_gr gr;

    memset(&gr, 0, sizeof gr);
    gr.h_client = 0xc1d00001u;
    gr.h_parent = OSVGPU_CHANNEL_H_OBJECT;
    gr.h_object = OSVGPU_GR_H_OBJECT;
    gr.h_class = OSVGPU_ADA_A;
    gr.version = OSVGPU_GR_VERSION;
    gr.flags = 0;
    gr.size = OSVGPU_GR_PARAM_SIZE;
    gr.caps = 0;
    expect_int("encode gr", osvgpu_encode_alloc_gr(msg, sizeof msg, &gr, 37), OSVGPU_OK);
    expect_int("read gr", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("gr length", header.length, 0x70u);
    expect_u32("gr fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("gr seq", header.sequence, 37u);
    expect_u32("gr client", *(uint32_t *)(msg + 32), 0xc1d00001u);
    expect_u32("gr parent", *(uint32_t *)(msg + 36), OSVGPU_CHANNEL_H_OBJECT);
    expect_u32("gr object", *(uint32_t *)(msg + 40), OSVGPU_GR_H_OBJECT);
    expect_u32("gr class", *(uint32_t *)(msg + 44), 0xc997u);
    expect_u32("gr plen", *(uint32_t *)(msg + 48), 0x10u);
    expect_u32("gr version", *(uint32_t *)(msg + 56), 2u);
    expect_u32("gr flags", *(uint32_t *)(msg + 60), 0u);
    expect_u32("gr size", *(uint32_t *)(msg + 64), 0x10u);
    expect_u32("gr caps", *(uint32_t *)(msg + 68), 0u);
    gr.h_class = OSVGPU_KEPLER_INLINE_TO_MEMORY_B;
    expect_int("gr class i2m", osvgpu_encode_alloc_gr(msg, sizeof msg, &gr, 37),
               OSVGPU_ERR_FORMAT);

    gr.h_class = OSVGPU_ADA_A;
    gr.h_parent = OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 7u;
    gr.h_object = OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 8u;
    expect_int("encode isolated gr", osvgpu_encode_alloc_gr_isolated(msg,
        sizeof msg, &gr, 38), OSVGPU_OK);
    expect_int("read isolated gr", osvgpu_header_read(msg, sizeof msg, &header),
               OSVGPU_OK);
    expect_u32("isolated gr sequence", header.sequence, 38u);
    expect_u32("isolated gr parent", *(uint32_t *)(msg + 36), gr.h_parent);
    expect_u32("isolated gr object", *(uint32_t *)(msg + 40), gr.h_object);
    expect_u32("isolated gr class", *(uint32_t *)(msg + 44), OSVGPU_ADA_A);
    expect_int("fixed gr rejects process handles",
        osvgpu_encode_alloc_gr(msg, sizeof msg, &gr, 38), OSVGPU_ERR_FORMAT);
    gr.h_parent = OSVGPU_CHANNEL_H_OBJECT;
    expect_int("isolated gr rejects fixed parent",
        osvgpu_encode_alloc_gr_isolated(msg, sizeof msg, &gr, 38),
        OSVGPU_ERR_FORMAT);
    gr.h_parent = gr.h_object;
    expect_int("isolated gr rejects parent alias",
        osvgpu_encode_alloc_gr_isolated(msg, sizeof msg, &gr, 38),
        OSVGPU_ERR_FORMAT);
}

static void test_host_gr_copy(void)
{
    uint32_t push[OSVGPU_COPY_DWORDS];
    uint32_t gp[2];

    expect_int("encode gr copy", osvgpu_encode_host_gr_copy(push, gp), OSVGPU_OK);
    expect_u32("gr copy set", push[0], 0x20010000u);
    expect_u32("gr copy obj", push[1], OSVGPU_GR_H_OBJECT);
    expect_u32("gr copy setup", push[2], 0x20050060u);
    expect_u32("gr copy launch", push[9], 0x11u);
    expect_u32("gr copy sema d", push[18], OSVGPU_COPY_SEMA_D);
    expect_u32("gr copy gp0", gp[0], OSVGPU_COPY_GP0);
    expect_u32("gr copy gp1", gp[1], OSVGPU_COPY_GP1);
    expect_int("gr copy null", osvgpu_encode_host_gr_copy(NULL, gp), OSVGPU_ERR_ARGUMENT);
}

static void test_alloc_ce_tsg(void)
{
    uint8_t msg[OSVGPU_ALLOC_OBJECT_MESSAGE];
    osvgpu_header header;
    osvgpu_alloc_tsg tsg;

    memset(&tsg, 0, sizeof tsg);
    tsg.h_client = 0xc1d00001u;
    tsg.h_parent = 0xc1d10001u;
    tsg.h_object = OSVGPU_CE_TSG_H_OBJECT;
    tsg.h_class = OSVGPU_KEPLER_CHANNEL_GROUP_A;
    tsg.h_object_error = 0;
    tsg.h_vaspace = OSVGPU_VAS_H_OBJECT;
    expect_int("encode ce tsg", osvgpu_encode_alloc_ce_tsg(msg, sizeof msg, &tsg, 38),
               OSVGPU_OK);
    expect_int("read ce tsg", osvgpu_header_read(msg, sizeof msg, &header), OSVGPU_OK);
    expect_u32("ce tsg length", header.length, 0x70u);
    expect_u32("ce tsg fn", header.function, OSVGPU_FN_ALLOC_OBJECT);
    expect_u32("ce tsg seq", header.sequence, 38u);
    expect_u32("ce tsg parent", *(uint32_t *)(msg + 36), 0xc1d10001u);
    expect_u32("ce tsg object", *(uint32_t *)(msg + 40), OSVGPU_CE_TSG_H_OBJECT);
    expect_u32("ce tsg class", *(uint32_t *)(msg + 44), 0xa06cu);
    expect_u32("ce tsg plen", *(uint32_t *)(msg + 48), 0xcu);
    expect_u32("ce tsg engine", *(uint32_t *)(msg + 64), OSVGPU_ENGINE_TYPE_COPY0);
    tsg.h_object = OSVGPU_TSG_H_OBJECT;
    expect_int("ce tsg graphics handle",
               osvgpu_encode_alloc_ce_tsg(msg, sizeof msg, &tsg, 38), OSVGPU_ERR_FORMAT);
}

/* The launch method's twelve values end the packet: destination rectangle,
 * the two steps and the source start, the last four in 32.32 fixed point. */
static uint64_t twod_fixed(const uint32_t *push, unsigned value)
{
    const uint32_t *words = push + OSVGPU_TWOD_COPY_DWORDS - 12u;
    return words[value] | (uint64_t)words[value + 1] << 32;
}

static void test_twod_stretch(void)
{
    osvgpu_twod_surface src = {0x100002000ull, 1280, 300, 300, 1, 0, 1280u * 300u};
    osvgpu_twod_surface dst = {0x100080000ull, 3200, 800, 600, 0, 0, 0};
    uint32_t push[OSVGPU_TWOD_RECT_DWORDS + 1];
    size_t n = 0;
    memset(push, 0xcd, sizeof(push));
    /* Twice as wide, three times as high; part of the destination only. */
    const osvgpu_twod_stretch up = {4, 5, 64, 32, 100, 120, 128, 96};
    expect_int("2D stretch", osvgpu_encode_twod_stretch(&src, &dst, &up, 110, 123, 7, 5,
        push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D stretch size", (uint32_t)n, OSVGPU_TWOD_COPY_DWORDS);
    expect_u32("2D stretch dest x", push[OSVGPU_TWOD_COPY_DWORDS - 12u], 110);
    expect_u32("2D stretch dest width", push[OSVGPU_TWOD_COPY_DWORDS - 10u], 7);
    expect_int("2D stretch du", twod_fixed(push, 4) == 0x80000000ull, 1);
    expect_int("2D stretch dv", twod_fixed(push, 6) == 0x55555555ull, 1);
    /* 4 + 1/4 + 10 halves; 5 + 3.5 thirds, each rounded down. */
    expect_int("2D stretch x0", twod_fixed(push, 8) == 0x940000000ull, 1);
    expect_int("2D stretch y0", twod_fixed(push, 10) == 0x62aaaaaa9ull, 1);
    expect_u32("2D stretch destination patch",
        push[OSVGPU_TWOD_RECT_DST_ADDRESS_DWORD + 1], 0x80000);
    expect_u32("2D stretch source patch",
        push[OSVGPU_TWOD_RECT_SRC_ADDRESS_DWORD + 1], 0x2000);
    expect_u32("2D stretch no overflow", push[OSVGPU_TWOD_RECT_DWORDS], 0xcdcdcdcd);
    /* Over many size pairs the first sample is the one nearest the first
     * destination centre and no sample leaves the source rectangle. */
    unsigned outside = 0, off_centre = 0;
    for (uint32_t from = 1; from <= 96; ++from)
        for (uint32_t to = 1; to <= 96; ++to) {
            const osvgpu_twod_stretch s = {3, 7, from, from, 11, 13, to, to};
            if (!osvgpu_twod_stretch_valid(&s)) continue;
            if (osvgpu_encode_twod_stretch(&src, &dst, &s, 11, 13, to, to, push,
                    OSVGPU_TWOD_RECT_DWORDS, &n) != OSVGPU_OK) {
                ++outside;
                continue;
            }
            const uint64_t du = twod_fixed(push, 4), x0 = twod_fixed(push, 8);
            outside += x0 >> 32 < 3 || (x0 + (to - 1) * du) >> 32 >= 3 + from;
            off_centre += x0 >> 32 != 3 + from / (2 * to);
        }
    expect_u32("2D stretch samples inside the source", outside, 0);
    expect_u32("2D stretch first sample", off_centre, 0);
    osvgpu_twod_stretch bad = up;
    bad.source_width = 17 * 8; bad.destination_width = 8;
    expect_int("2D stretch shrinks too far", osvgpu_twod_stretch_valid(&bad), 0);
    bad = up;
    bad.source_height = 1; bad.destination_height = 65;
    expect_int("2D stretch grows too far", osvgpu_twod_stretch_valid(&bad), 0);
    bad = up;
    bad.source_width = 0;
    expect_int("2D stretch empty source", osvgpu_twod_stretch_valid(&bad), 0);
    const struct {
        const char *what;
        uint32_t x, y, width, height;
    } parts[] = {
        {"2D stretch part left", 99, 120, 1, 1}, {"2D stretch part above", 100, 119, 1, 1},
        {"2D stretch part right", 200, 120, 29, 1},
        {"2D stretch part below", 100, 200, 1, 17}, {"2D stretch part empty", 100, 120, 0, 1},
    };
    for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); ++i)
        expect_int(parts[i].what, osvgpu_encode_twod_stretch(&src, &dst, &up, parts[i].x,
            parts[i].y, parts[i].width, parts[i].height, push, OSVGPU_TWOD_RECT_DWORDS, &n),
            OSVGPU_ERR_RANGE);
    bad = up;
    bad.source_x = 237; /* 237 + 64 passes the 300 columns */
    expect_int("2D stretch source outside", osvgpu_encode_twod_stretch(&src, &dst, &bad,
        100, 120, 1, 1, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    bad = up;
    bad.destination_x = 700;
    expect_int("2D stretch destination outside", osvgpu_encode_twod_stretch(&src, &dst,
        &bad, 700, 120, 1, 1, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    osvgpu_twod_surface same = dst;
    same.gpu_va = src.gpu_va;
    expect_int("2D stretch onto itself", osvgpu_encode_twod_stretch(&src, &same, &up,
        100, 120, 1, 1, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_int("2D stretch capacity", osvgpu_encode_twod_stretch(&src, &dst, &up,
        100, 120, 1, 1, push, OSVGPU_TWOD_COPY_DWORDS - 1, &n), OSVGPU_ERR_RANGE);
}

static void test_twod_present(void)
{
    /* A 300-pixel row occupies 1200 bytes before the UMD's 256-byte alignment. */
    osvgpu_twod_surface src = {0x100002000ull, 1280, 300, 300, 1, 0, 1280u * 300u};
    osvgpu_twod_surface dst = {0x100080000ull, 3200, 800, 600, 0, 0, 0};
    uint32_t push[OSVGPU_TWOD_RECT_DWORDS + 1];
    uint32_t registers[0x1000 / 4] = {0};
    uint8_t request[OSVGPU_ALLOC_OBJECT_MESSAGE];
    size_t n = 0, i, j;
    memset(push, 0xcd, sizeof(push));
    expect_int("2D clipped blit", osvgpu_encode_twod_rect(&src, &dst,
        4, 5, 100, 120, 64, 32, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    /* Independently decode incrementing FIFO methods and check the hardware
     * contract: subchannel, formats, full 40-bit addresses and launch geometry. */
    for (i = 0; i < n;) {
        uint32_t h = push[i++], count = (h >> 16) & 0x1fffu;
        uint32_t m = (h & 0x1fffu) * 4u;
        expect_u32("2D subchannel", (h >> 13) & 7u, 3);
        expect_u32("2D opcode", h >> 29, 1);
        if (count == 0 || i + count > n || m + count * 4 > sizeof(registers)) {
            expect_int("2D decode bounds", 1, 0); break;
        }
        for (j = 0; j < count; ++j) registers[m / 4 + j] = push[i++];
    }
    expect_u32("2D destination BGRA", registers[0x200 / 4], 0xcf);
    expect_u32("2D source RGBA", registers[0x230 / 4], 0xd5);
    expect_u32("2D source padded pitch", registers[0x244 / 4], 1280);
    expect_u32("2D source logical width", registers[0x248 / 4], 300);
    expect_u32("2D source logical height", registers[0x24c / 4], 300);
    expect_u32("2D destination high", registers[0x220 / 4], 1);
    expect_u32("2D source low", registers[0x254 / 4], 0x2000);
    expect_u32("2D destination patch high", push[OSVGPU_TWOD_RECT_DST_ADDRESS_DWORD], 1);
    expect_u32("2D destination patch low", push[OSVGPU_TWOD_RECT_DST_ADDRESS_DWORD + 1], 0x80000);
    expect_u32("2D source patch high", push[OSVGPU_TWOD_RECT_SRC_ADDRESS_DWORD], 1);
    expect_u32("2D source patch low", push[OSVGPU_TWOD_RECT_SRC_ADDRESS_DWORD + 1], 0x2000);
    expect_u32("2D dest x", registers[0x8b0 / 4], 100);
    expect_u32("2D dest width", registers[0x8b8 / 4], 64);
    expect_u32("2D source x", registers[0x8d4 / 4], 4);
    expect_u32("2D source y launch", registers[0x8dc / 4], 5);
    expect_u32("2D no overflow", push[OSVGPU_TWOD_RECT_DWORDS], 0xcdcdcdcd);
    memset(registers, 0, sizeof(registers));
    expect_int("G04 rectangle fill", osvgpu_encode_twod_rect(NULL, &dst,
        0, 0, 7, 11, 13, 17, 0xff1278e4u, push,
        OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("G04 rectangle fill words", (uint32_t)n, OSVGPU_TWOD_FILL_DWORDS);
    for (i = 0; i < n;) {
        uint32_t h = push[i++], count = (h >> 16) & 0x1fffu;
        uint32_t m = (h & 0x1fffu) * 4u;
        if (!count || i + count > n || m + count * 4 > sizeof(registers)) {
            expect_int("G04 fill decode bounds", 1, 0); break;
        }
        for (j = 0; j < count; ++j) registers[m / 4 + j] = push[i++];
    }
    expect_u32("G04 fill resident address high", registers[0x220 / 4], 1);
    expect_u32("G04 fill resident address low", registers[0x224 / 4], 0x80000);
    expect_u32("G04 fill color", registers[0x540 / 4], 0xff1278e4u);
    expect_u32("G04 fill left", registers[0x600 / 4], 7);
    expect_u32("G04 fill top", registers[0x604 / 4], 11);
    expect_u32("G04 fill right", registers[0x608 / 4], 20);
    expect_u32("G04 fill bottom", registers[0x60c / 4], 28);
    expect_int("G04 invalid fill", osvgpu_encode_twod_rect(NULL, &dst,
        0, 0, 799, 0, 2, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_u32("G04 invalid fill emits no words", (uint32_t)n, 0);
    --src.backing_bytes;
    push[0] = 0x12345678;
    expect_int("2D padded source backing too short", osvgpu_encode_twod_rect(&src, &dst,
        0, 0, 0, 0, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_u32("2D short backing emits no words", (uint32_t)n, 0);
    expect_u32("2D short backing leaves output", push[0], 0x12345678);
    ++src.backing_bytes;
    expect_int("2D full padded source backing", osvgpu_encode_twod_rect(&src, &dst,
        0, 0, 0, 0, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    osvgpu_twod_surface window = {0x100080000ull, 1264, 316, 339, 0, 0, 1264u * 339u};
    expect_int("2D G04 tightly packed destination", osvgpu_encode_twod_rect(&src, &window,
        0, 0, 8, 31, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_u32("2D unaligned destination emits no words", (uint32_t)n, 0);
    window.pitch = 1280;
    window.backing_bytes = window.pitch * window.height;
    expect_int("2D G04 aligned destination", osvgpu_encode_twod_rect(&src, &window,
        0, 0, 8, 31, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    osvgpu_twod_surface tutorial_src = {0x100002000ull, 768, 192, 192, 1, 0, 768u * 192u};
    osvgpu_twod_surface tutorial_dst = {0x100080000ull, 768, 192, 192, 1, 0, 768u * 192u};
    expect_int("2D Tutorial07 192x192 aligned", osvgpu_encode_twod_rect(&tutorial_src,
        &tutorial_dst, 0, 0, 0, 0, 192, 192, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D Tutorial07 192x192 words", (uint32_t)n, 49);
    tutorial_src.width = tutorial_dst.width = 184;
    tutorial_dst.pitch = 736;
    tutorial_dst.backing_bytes = 736u * 192u;
    expect_int("2D Tutorial07 184x192 tight destination", osvgpu_encode_twod_rect(&tutorial_src,
        &tutorial_dst, 0, 0, 0, 0, 184, 192, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_u32("2D Tutorial07 184x192 tight words", (uint32_t)n, 0);
    tutorial_dst.pitch = 768;
    tutorial_dst.backing_bytes = 768u * 192u;
    expect_int("2D Tutorial07 184x192 aligned destination", osvgpu_encode_twod_rect(&tutorial_src,
        &tutorial_dst, 0, 0, 0, 0, 184, 192, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D Tutorial07 184x192 aligned words", (uint32_t)n, 49);
    expect_int("2D fill", osvgpu_encode_twod_rect(NULL, &dst, 0, 0,
        4, 8, 12, 16, 0xff112233, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D fill final y", push[n - 1], 24);
    expect_u32("2D fill patch low", push[OSVGPU_TWOD_RECT_DST_ADDRESS_DWORD + 1], 0x80000);
    expect_int("2D source extent", osvgpu_encode_twod_rect(&src, &dst,
        299, 0, 0, 0, 2, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_int("2D destination extent", osvgpu_encode_twod_rect(&src, &dst,
        0, 0, 799, 0, 2, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    osvgpu_twod_surface bgrx = src;
    bgrx.rgba_order = 2;
    expect_int("2D X8R8G8B8 source", osvgpu_encode_twod_rect(&bgrx, &dst,
        0, 0, 0, 0, 1, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D X8R8G8B8 source format", push[22], 0xe6);
    expect_u32("2D X8R8G8B8 destination format", push[3], 0xcf);
    expect_int("2D X8R8G8B8 destination", osvgpu_encode_twod_rect(&src, &bgrx,
        0, 0, 0, 0, 1, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_u32("2D X8R8G8B8 destination emits no words", (uint32_t)n, 0);
    bgrx.rgba_order = 3;
    expect_int("2D unknown source order", osvgpu_encode_twod_rect(&bgrx, &dst,
        0, 0, 0, 0, 1, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    push[0] = 0x12345678;
    expect_int("2D insufficient capacity", osvgpu_encode_twod_rect(&src, &dst,
        0, 0, 0, 0, 1, 1, 0, push, 1, &n), OSVGPU_ERR_RANGE);
    expect_u32("2D rejected leaves output", push[0], 0x12345678);
    /* The pitch of a 400-pixel row at 64-byte alignment: the engine raised a
     * host Xid 69 for it. A tiled surface keeps its 64-byte pitch rule. */
    osvgpu_twod_surface narrow = {0x100080000ull, 1600, 400, 300, 0, 0, 1664u * 300u};
    expect_int("2D 64-aligned linear destination", osvgpu_encode_twod_rect(&src, &narrow,
        0, 0, 0, 0, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_u32("2D 64-aligned linear destination emits no words", (uint32_t)n, 0);
    expect_int("2D 64-aligned linear source", osvgpu_encode_twod_rect(&narrow, &dst,
        0, 0, 0, 0, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    narrow.pitch = 1664;
    expect_int("2D 128-aligned linear destination", osvgpu_encode_twod_rect(&src, &narrow,
        0, 0, 0, 0, 300, 300, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    osvgpu_twod_surface wide_tiled = {0x1000a0000ull, 192, 33, 9, 1, 1, 4096};
    expect_int("2D tiled keeps a 64-byte pitch", osvgpu_encode_twod_rect(&src, &wide_tiled,
        0, 0, 0, 0, 12, 6, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    osvgpu_twod_surface tiled = {0x1000a0000ull, 128, 17, 9, 1, 1, 2048};
    expect_int("2D upload to tiled", osvgpu_encode_twod_rect(&src, &tiled,
        5, 7, 1, 2, 12, 6, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D tiled destination layout", push[4], 0);
    expect_u32("2D linear source layout", push[23], 1);
    expect_int("2D download from tiled", osvgpu_encode_twod_rect(&tiled, &src,
        1, 2, 5, 7, 12, 6, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_OK);
    expect_u32("2D linear destination layout", push[4], 1);
    expect_u32("2D tiled source layout", push[23], 0);
    tiled.backing_bytes--;
    expect_int("2D tiled padding bounded", osvgpu_encode_twod_rect(&src, &tiled,
        0, 0, 0, 0, 1, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    tiled.backing_bytes++;
    tiled.gpu_va += 64;
    expect_int("2D tiled GOB alignment", osvgpu_encode_twod_rect(&tiled, &dst,
        0, 0, 0, 0, 1, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    dst.gpu_va = 0xfffffff000ull;
    expect_int("2D address overflow", osvgpu_encode_twod_rect(NULL, &dst,
        0, 0, 0, 0, 1, 1, 0, push, OSVGPU_TWOD_RECT_DWORDS, &n), OSVGPU_ERR_RANGE);
    expect_int("2D object allocation", osvgpu_encode_alloc_twod(request,
        sizeof(request), 0x3456), OSVGPU_OK);
    expect_int("2D object short buffer", osvgpu_encode_alloc_twod(request,
        4, 0x3456), OSVGPU_ERR_RANGE);
}

static void test_surface_rpcs(void)
{
    uint8_t msg[0x70];
    const uint8_t expected_set[] = {
        0,0,0,3, 0x56,0x52,0x50,0x43, 0x6c,0,0,0, 45,0,0,0,
        0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0x78,0x56,0x34,0x12, 0,0,0,0,
        0x04,0x03,0x02,0x01, 2,0,0,0, 1,0,0,0, 4,0,0,0,
        5,0,0,0, 6,0,0,0, 7,0,0,0, 8,0,0,0,
        9,0,0,0, 10,0,0,0, 11,0,0,0, 12,0,0,0,
        13,0,0,0, 14,0,0,0, 15,0,0,0, 16,0,0,0,
        17,0,0,0, 18,0,0,0, 19,0,0,0,
    };
    const uint8_t expected_cleanup[] = {
        0,0,0,3, 0x56,0x52,0x50,0x43, 0x28,0,0,0, 46,0,0,0,
        0xff,0xff,0xff,0xff, 0xff,0xff,0xff,0xff, 0x78,0x56,0x34,0x12, 0,0,0,0,
        0x04,0x03,0x02,0x01, 1,0,0,0,
    };
    osvgpu_surface_properties surface = {
        .h_client = 0x01020304, .head_index = 2, .is_primary = 1,
        .framebuffer_offset = 4, .surface_type = 5, .block_height = 6,
        .encoded_pitch = 7, .format = 8, .width = 9, .height = 10,
        .rect_x = 11, .rect_y = 12, .rect_width = 13, .rect_height = 14,
        .size = 15, .kind = 16, .h_resource_device = 17, .h_resource = 18,
        .effective_fb_page_size = 19,
    };
    memset(msg, 0xa5, sizeof(msg));
    expect_int("set surface short", osvgpu_encode_set_surface_properties(
        msg, sizeof(expected_set) - 1, &surface, 0), OSVGPU_ERR_RANGE);
    surface.is_primary = 2;
    expect_int("set surface invalid primary", osvgpu_encode_set_surface_properties(
        msg, sizeof(msg), &surface, 0), OSVGPU_ERR_ARGUMENT);
    expect_int("cleanup short", osvgpu_encode_cleanup_surface(
        msg, sizeof(expected_cleanup) - 1, 0, 1, 0), OSVGPU_ERR_RANGE);
    expect_int("cleanup invalid blanking", osvgpu_encode_cleanup_surface(
        msg, sizeof(msg), 0, 2, 0), OSVGPU_ERR_ARGUMENT);
    for (size_t i = 0; i < sizeof(msg); ++i)
        expect_u32("surface rejection leaves buffer untouched", msg[i], 0xa5);

    surface.is_primary = 1;
    expect_int("set surface", osvgpu_encode_set_surface_properties(
        msg, sizeof(msg), &surface, 0x12345678), OSVGPU_OK);
    expect_int("set surface exact bytes", memcmp(msg, expected_set, sizeof(expected_set)), 0);
    expect_u32("set surface end", msg[sizeof(expected_set)], 0xa5);
    memset(msg, 0xa5, sizeof(msg));
    expect_int("cleanup", osvgpu_encode_cleanup_surface(
        msg, sizeof(msg), 0x01020304, 1, 0x12345678), OSVGPU_OK);
    expect_int("cleanup exact bytes", memcmp(msg, expected_cleanup, sizeof(expected_cleanup)), 0);
    expect_u32("cleanup end", msg[sizeof(expected_cleanup)], 0xa5);
}

static uint32_t va_read32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* Card #25: a reservation at a caller-chosen address, and function 15. */
static void test_va_remap_encoders(void)
{
    uint8_t msg[0x100], before[0x100];
    const osvgpu_alloc_virtmem mem = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u,
        .h_vaspace = OSVGPU_VAS_H_OBJECT, .h_memory = 0xc1df0003u,
        .flags = OSVGPU_VIRT_FLAGS | OSVGPU_VIRT_FIXED_ADDRESS,
        .attr = OSVGPU_VIRT_ATTR, .size = 0x10000,
    };
    const uint64_t va = 0x700000000ull;
    const uint8_t *p = msg + OSVGPU_RPC_HEADER_BYTES;
    expect_int("fixed reservation",
        osvgpu_encode_alloc_virtmem_fixed(msg, sizeof msg, &mem, va, 7), OSVGPU_OK);
    expect_int("fixed reservation function", msg[12], OSVGPU_FN_ALLOC_VIRTMEM);
    expect_int("fixed reservation fields",
        va_read32(p) == mem.h_client && va_read32(p + 4) == mem.h_device &&
        va_read32(p + 8) == mem.h_vaspace && va_read32(p + 0xc) == mem.h_memory &&
        va_read32(p + 0x14) == 0x88010u && va_read32(p + 0x18) == OSVGPU_VIRT_ATTR &&
        va_read32(p + 0x30) == 0x10000u && !va_read32(p + 0x34) &&
        va_read32(p + 0x40) == 0 && va_read32(p + 0x44) == 7, 1);
    osvgpu_alloc_virtmem bad_mem = mem;
    bad_mem.flags = OSVGPU_VIRT_FLAGS;
    memcpy(before, msg, sizeof msg);
    expect_int("fixed reservation needs the flag",
        osvgpu_encode_alloc_virtmem_fixed(msg, sizeof msg, &bad_mem, va, 7), OSVGPU_ERR_RANGE);
    expect_int("fixed reservation needs an address",
        osvgpu_encode_alloc_virtmem_fixed(msg, sizeof msg, &mem, 0, 7), OSVGPU_ERR_RANGE);
    expect_int("fixed reservation needs page alignment",
        osvgpu_encode_alloc_virtmem_fixed(msg, sizeof msg, &mem, va + 4, 7), OSVGPU_ERR_RANGE);
    expect_int("fixed reservation inside 49 bits",
        osvgpu_encode_alloc_virtmem_fixed(msg, sizeof msg, &mem, (1ull << 49) - 4096, 7), OSVGPU_ERR_RANGE);
    bad_mem = mem; bad_mem.h_vaspace = mem.h_memory;
    expect_int("fixed reservation VA space",
        osvgpu_encode_alloc_virtmem_fixed(msg, sizeof msg, &bad_mem, va, 7), OSVGPU_ERR_ARGUMENT);
    expect_int("refusals leave the message", !memcmp(before, msg, sizeof msg), 1);

    /* Card #99: the same reservation in a separate address space. */
    osvgpu_alloc_virtmem apart = mem;
    apart.h_vaspace = OSVGPU_COMPUTE_PROCESS_HANDLE_BASE | 5u;
    apart.h_memory = 0xc1d90123u;
    apart.size = 0x200000;
    expect_int("isolated fixed reservation",
        osvgpu_encode_alloc_virtmem_fixed_isolated(msg, sizeof msg, &apart, va, 8), OSVGPU_OK);
    expect_int("isolated fixed reservation fields",
        msg[12] == OSVGPU_FN_ALLOC_VIRTMEM && va_read32(p + 8) == apart.h_vaspace &&
        va_read32(p + 0xc) == apart.h_memory && va_read32(p + 0x14) == 0x88010u &&
        va_read32(p + 0x30) == 0x200000u && va_read32(p + 0x40) == 0 &&
        va_read32(p + 0x44) == 7, 1);
    memcpy(before, msg, sizeof msg);
    expect_int("isolated reservation refuses the shared space",
        osvgpu_encode_alloc_virtmem_fixed_isolated(msg, sizeof msg, &mem, va, 8), OSVGPU_ERR_ARGUMENT);
    bad_mem = apart; bad_mem.h_memory = apart.h_vaspace;
    expect_int("isolated reservation object is not its space",
        osvgpu_encode_alloc_virtmem_fixed_isolated(msg, sizeof msg, &bad_mem, va, 8), OSVGPU_ERR_ARGUMENT);
    expect_int("isolated reservation needs an address",
        osvgpu_encode_alloc_virtmem_fixed_isolated(msg, sizeof msg, &apart, 0, 8), OSVGPU_ERR_RANGE);
    expect_int("isolated refusals leave the message", !memcmp(before, msg, sizeof msg), 1);

    const struct osvgpu_unmap_dma unmap = {
        .h_client = 0xc1d00001u, .h_device = 0xc1d10001u, .h_dma = 0xc1df0003u,
        .h_memory = 0xc1df0001u, .dma_offset = 0x700003000ull,
    };
    expect_int("unmap", osvgpu_encode_unmap_dma(msg, sizeof msg, &unmap, 9), OSVGPU_OK);
    expect_int("unmap function", msg[12], 15);
    expect_int("unmap length", va_read32(msg + 8), OSVGPU_RPC_HEADER_BYTES + 0x28);
    expect_int("unmap fields",
        va_read32(p) == unmap.h_client && va_read32(p + 4) == unmap.h_device &&
        va_read32(p + 8) == unmap.h_dma && va_read32(p + 0xc) == unmap.h_memory &&
        !va_read32(p + 0x10) && !va_read32(p + 0x14) && va_read32(p + 0x18) == 0x3000u &&
        va_read32(p + 0x1c) == 7 && !va_read32(p + 0x20) && !va_read32(p + 0x24), 1);
    struct osvgpu_unmap_dma bad = unmap;
    bad.dma_offset = 0x700003004ull;
    expect_int("unmap alignment", osvgpu_encode_unmap_dma(msg, sizeof msg, &bad, 9), OSVGPU_ERR_RANGE);
    bad = unmap; bad.h_memory = 0;
    expect_int("unmap handle", osvgpu_encode_unmap_dma(msg, sizeof msg, &bad, 9), OSVGPU_ERR_ARGUMENT);
    expect_int("unmap short buffer",
        osvgpu_encode_unmap_dma(msg, OSVGPU_UNMAP_DMA_MESSAGE - 1, &unmap, 9), OSVGPU_ERR_RANGE);
}

/* The compute channel encoders in the shared address space take the shared
 * channel's fixed handles and, only in a build with OSVGPU_INTERNAL_SCREEN_CAPTURE
 * (make test builds this file both ways), the screen capture's (card #324); never
 * a mixture. The capture handles are written out as numbers here. */
static void check_fixed_compute_channels(void)
{
    static uint8_t msg[4096];
    const struct {
        uint32_t channel, class_object, userd;
    } sets[] = {
        {0xc1d50004u, 0xc1db0002u, 0xc1d3001du},
        {0xc1d50004u, 0xc1db0002u, 0xc1d30020u}, /* the legacy USERD */
        {0xc1de0001u, 0xc1de0002u, 0xc1de0003u},
    };
    for (unsigned i = 0; i < 3; ++i) {
        /* Whether this build knows the set's channel at all. */
        const int known = i < 2 || OSVGPU_INTERNAL_SCREEN_CAPTURE;
        for (unsigned j = 0; j < 3; ++j) {
            const int same = known && sets[i].channel == sets[j].channel;
            osvgpu_alloc_channel channel = {
                .h_client = 0xc1d00001u, .h_parent = OSVGPU_TSG_H_OBJECT,
                .h_object = sets[i].channel, .h_class = OSVGPU_AMPERE_CHANNEL_GPFIFO_A,
                .h_object_error = OSVGPU_NOTIFIER_H_CTX, .gp_fifo_offset = 0x2200000000ull,
                .gp_fifo_entries = OSVGPU_CHANNEL_ENTRIES, .flags = OSVGPU_CHANNEL_FLAGS,
                .h_context_share = OSVGPU_CTXSHARE_H_OBJECT, .h_userd = sets[j].userd,
                .engine_type = OSVGPU_ENGINE_TYPE_GRAPHICS,
            };
            expect_int("compute channel takes its own set's USERD only",
                osvgpu_encode_alloc_compute_channel(msg, sizeof(msg), &channel, 5),
                same ? OSVGPU_OK : OSVGPU_ERR_FORMAT);
            expect_int("compute class takes its own channel's object only",
                osvgpu_encode_alloc_compute_class(msg, sizeof(msg), 0xc1d00001u,
                    sets[i].channel, sets[j].class_object, 6),
                same ? OSVGPU_OK : OSVGPU_ERR_FORMAT);
            if (i != j) continue;
            const osvgpu_schedule schedule = {0xc1d00001u, sets[i].channel,
                OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE, 1};
            expect_int("compute schedule", osvgpu_encode_compute_schedule(msg, sizeof(msg),
                &schedule, 7), known ? OSVGPU_OK : OSVGPU_ERR_FORMAT);
            const osvgpu_work_token token = {.h_client = 0xc1d00001u,
                .h_object = sets[i].channel};
            expect_int("compute work token", osvgpu_encode_compute_work_token(msg,
                sizeof(msg), &token, 8), known ? OSVGPU_OK : OSVGPU_ERR_FORMAT);
            /* The isolated forms take per-process handles only. */
            expect_int("isolated channel refuses a fixed set",
                osvgpu_encode_alloc_compute_channel_isolated(msg, sizeof(msg), &channel, 9),
                OSVGPU_ERR_FORMAT);
            expect_int("isolated schedule refuses a fixed channel",
                osvgpu_encode_compute_schedule_isolated(msg, sizeof(msg), &schedule, 9),
                OSVGPU_ERR_FORMAT);
        }
    }
    /* Neither set's neighbour is a channel. */
    const uint32_t others[] = {0xc1d50003u, 0xc1d50005u, 0xc1de0000u, 0xc1de0002u,
        OSVGPU_CHANNEL_H_OBJECT};
    for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); ++i) {
        const osvgpu_schedule schedule = {0xc1d00001u, others[i],
            OSVGPU_CTRL_CMD_GPFIFO_SCHEDULE, 1};
        expect_int("compute schedule refuses another channel",
            osvgpu_encode_compute_schedule(msg, sizeof(msg), &schedule, 7), OSVGPU_ERR_FORMAT);
        const osvgpu_work_token token = {.h_client = 0xc1d00001u, .h_object = others[i]};
        expect_int("compute work token refuses another channel",
            osvgpu_encode_compute_work_token(msg, sizeof(msg), &token, 8), OSVGPU_ERR_FORMAT);
    }
}

int main(void)
{
    test_va_remap_encoders();
    test_admit();
    test_surface_rpcs();
    test_ring_vector();
    test_guest_info();
    test_alloc_root();
    test_unloading_guest_driver();
    test_free_client();
    test_share_device();
    test_subdevice();
    test_static_info();
    test_fb_profile_query();
    test_static_window();
    test_alloc_memory();
    test_alloc_memory_indirect();
    test_alloc_memory_depth_kinds();
    test_alloc_ctx_dma();
    test_alloc_vas();
    test_alloc_virtmem();
    test_map_dma();
    test_alloc_channel();
    test_alloc_ce_channel();
    test_schedule();
    test_ce_schedule();
    test_work_token();
    test_ce_work_token();
    test_alloc_ce_push();
    test_alloc_ce_dst();
    test_alloc_ce_dst2();
    test_alloc_ce_push2();
    test_alloc_ce_push3();
    test_alloc_ce_push4();
    test_alloc_ce_push5();
    test_alloc_ce_push6();
    test_alloc_ce_push19();
    test_alloc_ce_push18();
    test_alloc_ce_push17();
    test_alloc_ce_push16();
    test_alloc_ce_push15();
    test_alloc_ce_push14();
    test_alloc_ce_push13();
    test_alloc_ce_push12();
    test_alloc_ce_push11();
    test_alloc_ce_push10();
    test_alloc_ce_push9();
    test_alloc_ce_push8();
    test_alloc_ce_push7();
    test_alloc_ce_push2_virt();
    test_alloc_ce_push3_virt();
    test_alloc_ce_push4_virt();
    test_alloc_ce_push5_virt();
    test_alloc_ce_push6_virt();
    test_alloc_ce_push19_virt();
    test_alloc_ce_push18_virt();
    test_alloc_ce_push17_virt();
    test_alloc_ce_push16_virt();
    test_alloc_ce_push15_virt();
    test_alloc_ce_push14_virt();
    test_alloc_ce_push13_virt();
    test_alloc_ce_push12_virt();
    test_alloc_ce_push11_virt();
    test_alloc_ce_push10_virt();
    test_alloc_ce_push9_virt();
    test_alloc_ce_push8_virt();
    test_alloc_ce_push7_virt();
    test_alloc_ce_dst2_virt();
    test_alloc_ce_dst_virt();
    test_alloc_ce_push_virt();
    test_map_ce_push();
    test_map_ce_dst();
    test_map_ce_dst2();
    test_map_ce_push2();
    test_map_ce_push3();
    test_map_ce_push4();
    test_map_ce_push5();
    test_map_ce_push6();
    test_map_ce_push19();
    test_map_ce_push18();
    test_map_ce_push17();
    test_map_ce_push16();
    test_map_ce_push15();
    test_map_ce_push14();
    test_map_ce_push13();
    test_map_ce_push12();
    test_map_ce_push11();
    test_map_ce_push10();
    test_map_ce_push9();
    test_map_ce_push8();
    test_map_ce_push7();
    test_alloc_ce_copy();
    test_ce_sema();
    test_ce_dma();
    test_ce_dma2();
    test_ce_dma3();
    test_ce_dma4();
    test_ce_dma5();
    test_ce_dma6();
    test_ce_dma7();
    test_ce_dma8();
    test_ce_dma9();
    test_ce_dma10();
    test_ce_dma11();
    test_ce_dma12();
    test_ce_dma13();
    test_ce_dma14();
    test_ce_dma15();
    test_ce_dma16();
    test_ce_dma17();
    test_ce_push2_sema();
    test_ce_push3_sema();
    test_ce_push4_sema();
    test_ce_push5_sema();
    test_ce_push6_sema();
    test_ce_push9_tail();
    test_ce_push9_src256();
    test_ce_push9_src512();
    test_ce_push9_dma1024();
    test_ce_push9_dma256();
    test_ce_push9_dma64();
    test_ce_push9_dma();
    test_ce_push10_tail();
    test_ce_push10_src256();
    test_ce_push10_src512();
    test_ce_push10_dma1024();
    test_ce_push10_dma256();
    test_ce_push10_dma64();
    test_ce_push10_dma();
    test_ce_push11_tail();
    test_ce_push11_src256();
    test_ce_push11_src512();
    test_ce_push11_dma1024();
    test_ce_push11_dma256();
    test_ce_push11_dma64();
    test_ce_push11_dma();
    test_ce_push15_tail();
    test_ce_push14_tail();
    test_ce_push13_tail();
    test_ce_push19_tail();
    test_ce_push18_tail();
    test_ce_push17_tail();
    test_ce_push16_tail();
    test_ce_push19_src256();
    test_ce_push18_src256();
    test_ce_push17_src256();
    test_ce_push16_src256();
    test_ce_push15_src256();
    test_ce_push14_src256();
    test_ce_push13_src256();
    test_ce_push19_src512();
    test_ce_push18_src512();
    test_ce_push17_src512();
    test_ce_push16_src512();
    test_ce_push15_src512();
    test_ce_push14_src512();
    test_ce_push13_src512();
    test_ce_push19_dma1024();
    test_ce_push18_dma1024();
    test_ce_push17_dma1024();
    test_ce_push16_dma1024();
    test_ce_push15_dma1024();
    test_ce_push14_dma1024();
    test_ce_push13_dma1024();
    test_ce_push19_dma256();
    test_ce_push18_dma256();
    test_ce_push17_dma256();
    test_ce_push16_dma256();
    test_ce_push15_dma256();
    test_ce_push14_dma256();
    test_ce_push13_dma256();
    test_ce_push19_dma64();
    test_ce_push18_dma64();
    test_ce_push17_dma64();
    test_ce_push16_dma64();
    test_ce_push15_dma64();
    test_ce_push14_dma64();
    test_ce_push13_dma64();
    test_ce_push19_dma();
    test_ce_push18_dma();
    test_ce_push17_dma();
    test_ce_push16_dma();
    test_ce_push15_dma();
    test_ce_push14_dma();
    test_ce_push13_dma();
    test_ce_push12_dma();
    test_ce_push12_dma64();
    test_ce_push12_dma256();
    test_ce_push12_dma1024();
    test_ce_push12_src512();
    test_ce_push12_src256();
    test_ce_push12_tail();
    test_ce_push19_sema();
    test_ce_push18_sema();
    test_ce_push17_sema();
    test_ce_push16_sema();
    test_ce_push15_sema();
    test_ce_push14_sema();
    test_ce_push13_sema();
    test_ce_push12_sema();
    test_ce_push11_sema();
    test_ce_push10_sema();
    test_ce_push9_sema();
    test_ce_push8_sema();
    test_ce_push7_sema();
    test_ce_push8_tail();
    test_ce_push8_src256();
    test_ce_push8_src512();
    test_ce_push8_dma1024();
    test_ce_push8_dma256();
    test_ce_push8_dma64();
    test_ce_push8_dma();
    test_ce_push7_dma();
    test_ce_push7_dma64();
    test_ce_push7_dma256();
    test_ce_push7_tail();
    test_ce_push7_src256();
    test_ce_push7_src512();
    test_ce_push7_dma1024();
    test_ce_push6_dma();
    test_ce_push6_dma64();
    test_ce_push6_dma256();
    test_ce_push6_dma1024();
    test_ce_push6_src512();
    test_ce_push6_src256();
    test_ce_push6_tail();
    test_ce_push4_dma();
    test_ce_push5_dma();
    test_ce_push5_dma64();
    test_ce_push5_dma256();
    test_ce_push5_dma1024();
    test_ce_push5_src512();
    test_ce_push5_src256();
    test_ce_push5_tail();
    test_ce_push4_dma64();
    test_ce_push4_dma256();
    test_ce_push4_dma1024();
    test_ce_push4_src512();
    test_ce_push4_src256();
    test_ce_push4_tail();
    test_ce_push3_dma();
    test_ce_push3_dma64();
    test_ce_push3_dma256();
    test_ce_push3_dma1024();
    test_ce_push3_src512();
    test_ce_push3_src256();
    test_ce_push3_tail();
    test_ce_push2_dma();
    test_ce_push2_dma64();
    test_ce_push2_dma256();
    test_ce_push2_dma1024();
    test_ce_push2_src512();
    test_ce_push2_src256();
    test_ce_push2_tail();
    test_host_sema();
    test_graphics_fence();
    test_c997_program();
    test_gpfifo_entry();
    test_gpfifo_ring_reserve();
    test_nv9097_clear_encoder();
    test_r16_float_render_target();
    test_r32_float_render_target();
    test_rgb10a2_clear_encoder();
    test_bgrx8_clear_encoder();
    test_rgba8_4x_clear_encoder();
    test_nv9097_report_semaphore();
    test_nv9097_class_probe();
    test_nv9097_mme_load_probe();
    test_nv9097_mme_call_probe();
    test_host_sema2();
    test_alloc_i2m();
    test_host_copy();
    test_ce_dma_copy();
    test_ce_d16_upload();
    test_ce_d16_batch();
    test_ce_d16_readback_batch();
    test_twod_present();
    test_twod_stretch();
    test_alloc_gr();
    test_host_gr_copy();
    test_alloc_ce_tsg();
    test_alloc_tsg();
    test_alloc_ctxshare();
    test_program();
    {
        uint8_t nv_msg[OSVGPU_CHANNEL_MESSAGE + 8];
        uint32_t nv_push[OSVGPU_NVENC_PROBE_DWORDS], nv_gp[2], word;
        osvgpu_alloc_tsg nv_tsg = {0xc1d00001u, 0xc1d10001u, OSVGPU_NVENC_TSG_H_OBJECT,
            OSVGPU_KEPLER_CHANNEL_GROUP_A, 0, OSVGPU_VAS_H_OBJECT};
        osvgpu_alloc_nvenc nv = {0xc1d00001u, OSVGPU_NVENC_CHANNEL_H_OBJECT,
            OSVGPU_NVENC_H_OBJECT, OSVGPU_NVC9B7_VIDEO_ENCODER, OSVGPU_NVENC_PARAM_LEN, 0, 0};
        expect_int("encode nvenc tsg", osvgpu_encode_alloc_nvenc_tsg(
            nv_msg, sizeof nv_msg, &nv_tsg, 77), OSVGPU_OK);
        memcpy(&word, nv_msg + OSVGPU_RPC_HEADER_BYTES + 0x20, 4);
        expect_int("nvenc tsg engine type", (int)word, 0x1b);
        nv_tsg.h_object = OSVGPU_CE_TSG_H_OBJECT;
        expect_int("nvenc tsg rejects the copy group", osvgpu_encode_alloc_nvenc_tsg(
            nv_msg, sizeof nv_msg, &nv_tsg, 77), OSVGPU_ERR_FORMAT);
        expect_int("encode nvenc object", osvgpu_encode_alloc_nvenc(
            nv_msg, sizeof nv_msg, &nv, 78), OSVGPU_OK);
        memcpy(&word, nv_msg + OSVGPU_RPC_HEADER_BYTES + 0x0c, 4);
        expect_int("nvenc class", (int)word, 0xc9b7);
        memcpy(&word, nv_msg + OSVGPU_RPC_HEADER_BYTES + 0x18, 4);
        expect_int("nvenc param size", (int)word, 0xc);
        nv.engine_instance = 1;
        expect_int("nvenc rejects another instance", osvgpu_encode_alloc_nvenc(
            nv_msg, sizeof nv_msg, &nv, 78), OSVGPU_ERR_FORMAT);
        expect_int("encode nvenc probe", osvgpu_encode_nvenc_probe(
            nv_push, nv_gp, 0x100700000ull), OSVGPU_OK);
        expect_int("nvenc probe first marker address", (int)nv_push[2], 0x00700100);
        expect_int("nvenc probe set object", (int)nv_push[6], 0xc9b7);
        expect_int("nvenc probe unaligned", osvgpu_encode_nvenc_probe(
            nv_push, nv_gp, 0x100700010ull), OSVGPU_ERR_RANGE);
    }
    check_fixed_compute_channels();
    if (g_failed) {
        fprintf(stderr, "%d failed\n", g_failed);
        return 1;
    }
    puts("ok");
    return 0;
}
