/* Card #605: the two PROVISIONAL NVIDIA escapes (nvumd_escape.h). The
 * GPU-MMU miniport accepts exactly the form seen on c03 from a live virtual
 * context of the caller and leaves the buffer as received; anything else is
 * refused as before. Included by test_wddm_virtual_cases.inc. */
#ifndef OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL
#define OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL OSVGPU_NVESC_PROVISIONAL_605
#endif

/* As the library sent it: NVDA header, version 0x00010002, size `bytes`. */
static void provisional_packet(UCHAR *packet, ULONG id, ULONG bytes,
    ULONG at1c, ULONG at30, ULONG at34)
{
    memset(packet, 0, 0x40);
    osvgpu_nvesc_put32(packet, 0, OSVGPU_NVESC_MAGIC);
    osvgpu_nvesc_put32(packet, 4, OSVGPU_NVESC_VERSION);
    osvgpu_nvesc_put32(packet, 8, bytes);
    osvgpu_nvesc_put32(packet, 0x0c, OSVGPU_NVESC_TAG);
    osvgpu_nvesc_put32(packet, 0x10, id);
    osvgpu_nvesc_put32(packet, 0x1c, at1c);
    osvgpu_nvesc_put32(packet, 0x30, at30);
    osvgpu_nvesc_put32(packet, 0x34, at34);
}

static NTSTATUS provisional_escape(osvgpu_wddm_device *device,
    osvgpu_wddm_context *context, UCHAR *packet, ULONG bytes)
{
    DXGKARG_ESCAPE args;
    UCHAR before[0x40];
    memset(&args, 0, sizeof(args));
    args.hDevice = device;
    args.hContext = context;
    args.pPrivateDriverData = packet;
    args.PrivateDriverDataSize = bytes;
    memcpy(before, packet, sizeof(before));
    /* osvgpu_wddm_escape hands every NVDA packet to this function. */
    CHECK(osvgpu_nvesc_matches(packet, bytes));
    const NTSTATUS status = osvgpu_wddm_nvumd_escape_from(&adapter, &args);
    /* Accepted or refused, the buffer goes back as received. */
    CHECK(!memcmp(before, packet, sizeof(before)));
    CHECK(!locks && !mutex_depth);
    return status;
}

/* Replay the complete 539.72 debugger allocation and check both the
 * transport result and the exact returned packet, including the handles. */
static void replay_debugger_alloc(osvgpu_wddm_device *device,
    osvgpu_wddm_context *context, ULONG class_id, ULONG params_size, BOOLEAN replied)
{
    UCHAR packet[0x54] = {0}, expected[sizeof(packet)];
    DXGKARG_ESCAPE args = {0};
    const LONG64 unknown = osvgpu_wddm_nvumd_unknown_escapes;
    const ULONG calls = host_calls;
    provisional_packet(packet, 0x0500002a, sizeof(packet), 0, 0, 0xff020000);
    osvgpu_nvesc_put32(packet, 0x3c, class_id);
    osvgpu_nvesc_put32(packet, 0x40, params_size);
    osvgpu_nvesc_put32(packet, 0x50, 0xff1fe032);
    memcpy(expected, packet, sizeof(packet));
    if (replied)
        osvgpu_nvesc_put32(expected, 0x44, 0x56);
    args.hDevice = device;
    args.hContext = context;
    args.pPrivateDriverData = packet;
    args.PrivateDriverDataSize = sizeof(packet);
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) ==
          (replied ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
    CHECK(!memcmp(packet, expected, sizeof(packet)));
    CHECK(osvgpu_wddm_nvumd_unknown_escapes == unknown + !replied);
    CHECK(host_calls == calls && !locks && !mutex_depth);
}

#ifndef OSVGPU_TEST_EXPECT_NVESC_CUDA_LIMIT
#define OSVGPU_TEST_EXPECT_NVESC_CUDA_LIMIT OSVGPU_NVESC_CUDA_LIMIT_607
#endif

/* Card #607: c02 partd607-run2 escape #204 byte for byte (RM_CONTROL
 * 0x00809909, one parameter byte of 1), with `command` at +0x38 and a
 * poison RM status at +0x40 so that writing 0 is seen. Replied: RM status 0
 * (NV_OK) at +0x40, nothing else changed, and the answered trace counts it
 * with the parameter byte. Refused: the packet as received and the
 * refused-control traces naming it. */
static void replay_cuda_limit(osvgpu_wddm_device *device,
    osvgpu_wddm_context *context, ULONG command, BOOLEAN replied)
{
    static const UCHAR esc204[0x45] = {
        0x41, 0x44, 0x56, 0x4e, 0x02, 0x00, 0x01, 0x00, 0x45, 0x00, 0x00, 0x00,
        0x2a, 0x2a, 0x56, 0x4e, 0x2b, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x10, 0x80, 0x02, 0xff, 0x10, 0x00, 0x02, 0xff, 0x09, 0x99, 0x80, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    UCHAR packet[sizeof(esc204)], expected[sizeof(esc204)];
    DXGKARG_ESCAPE args = {0};
    const LONG64 unknown = osvgpu_wddm_nvumd_unknown_escapes;
    const ULONG calls = host_calls;
    const ULONGLONG answered = traced_value(L"NvUmdCudaLimitAnsweredTrace");
    const ULONGLONG answers = answered == ~0ull ? 0 : answered >> 32;
    memcpy(packet, esc204, sizeof(packet));
    osvgpu_nvesc_put32(packet, 0x38, command);
    osvgpu_nvesc_put32(packet, 0x40, 0xdeadbeefu);
    memcpy(expected, packet, sizeof(packet));
    if (replied)
        osvgpu_nvesc_put32(expected, 0x40, 0);
    args.hDevice = device;
    args.hContext = context;
    args.pPrivateDriverData = packet;
    args.PrivateDriverDataSize = sizeof(packet);
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) ==
          (replied ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
    CHECK(!memcmp(packet, expected, sizeof(packet)));
    CHECK(osvgpu_wddm_nvumd_unknown_escapes == unknown + !replied);
    if (replied)
        CHECK(traced_value(L"NvUmdCudaLimitAnsweredTrace") ==
              ((answers + 1) << 32 | 1u));
    else
        CHECK(traced_value(L"NvUmdCudaLimitAnsweredTrace") == answered);
    if (!replied)
        CHECK(traced_value(L"NvUmdRefusedRmControlTrace") ==
                  ((ULONGLONG)command << 32 | 1u) &&
              traced_value(L"NvUmdRefusedRmObjectTrace") ==
                  (0xff028010ull << 32 | 0xff020010u));
    CHECK(host_calls == calls && !locks && !mutex_depth);
}

#ifndef OSVGPU_TEST_EXPECT_DISCOVER
#define OSVGPU_TEST_EXPECT_DISCOVER OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
#endif

/* Card #607 discovery build: an RM control with no entry of ours, command
 * `command`, `params_bytes` parameter bytes (0x11, 0x12, ...) and a packet
 * of `bytes` bytes, from `device`/`context`. Answered: RM status 0 over a
 * poison value, the parameters as sent, NT success and no unknown-escape
 * count. Refused: the packet as received and STATUS_INVALID_PARAMETER, as in
 * every build without the switch, counted as unknown when well-formed. */
static void replay_discover(osvgpu_wddm_device *device, osvgpu_wddm_context *context,
    ULONG command, ULONG params_bytes, ULONG bytes, BOOLEAN answered, BOOLEAN malformed)
{
    UCHAR packet[0x44 + 0x48], expected[sizeof(packet)];
    DXGKARG_ESCAPE args = {0};
    const LONG64 unknown = osvgpu_wddm_nvumd_unknown_escapes;
    const ULONG calls = host_calls;
    CHECK(bytes <= sizeof(packet));
    memset(packet, 0, sizeof(packet));
    osvgpu_nvesc_put32(packet, 0, OSVGPU_NVESC_MAGIC);
    osvgpu_nvesc_put32(packet, 4, OSVGPU_NVESC_VERSION);
    osvgpu_nvesc_put32(packet, 8, bytes);
    osvgpu_nvesc_put32(packet, 0x0c, OSVGPU_NVESC_TAG);
    osvgpu_nvesc_put32(packet, 0x10, 0x0500002b);
    osvgpu_nvesc_put32(packet, 0x30, 0xff028010);
    osvgpu_nvesc_put32(packet, 0x34, 0xff020010);
    osvgpu_nvesc_put32(packet, 0x38, command);
    osvgpu_nvesc_put32(packet, 0x3c, params_bytes);
    osvgpu_nvesc_put32(packet, 0x40, 0xdeadbeefu);
    for (ULONG i = 0x44; i < bytes; ++i)
        packet[i] = (UCHAR)(0x11 + i - 0x44);
    memcpy(expected, packet, sizeof(packet));
    if (answered)
        osvgpu_nvesc_put32(expected, 0x40, 0);
    args.hDevice = device;
    args.hContext = context;
    args.pPrivateDriverData = packet;
    args.PrivateDriverDataSize = bytes;
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) ==
          (answered ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
    CHECK(!memcmp(packet, expected, sizeof(packet)));
    CHECK(osvgpu_wddm_nvumd_unknown_escapes == unknown + (!answered && !malformed));
    CHECK(host_calls == calls && !locks && !mutex_depth);
}

static void virtual_discover_escapes(osvgpu_wddm_device *da, osvgpu_wddm_device *db,
    osvgpu_wddm_context *ca, osvgpu_wddm_context *plain)
{
    const BOOLEAN on = OSVGPU_TEST_EXPECT_NVUMD_SUBMIT && OSVGPU_TEST_EXPECT_DISCOVER;
    puts("nvumd discovery: unknown RM controls");
    /* Within the bound, the caller's own device, with or without its live
     * virtual context: answered only with the switch. 0x00809908 twice, so
     * the log counts it. */
    replay_discover(da, NULL, 0x00809908, 1, 0x45, on, FALSE);
    replay_discover(da, ca, 0x00809908, 1, 0x45, on, FALSE);
    replay_discover(da, NULL, 0x20800101, 0x40, 0x84, on, FALSE);
    replay_discover(da, NULL, 0x20800102, 0, 0x44, on, FALSE);
    /* Refused in every build: oversized, an inconsistent size, no device,
     * another process's context, an ordinary context, a known command. */
    replay_discover(da, NULL, 0x20800103, 0x41, 0x85, FALSE, FALSE);
    replay_discover(da, NULL, 0x20800104, 8, 0x48, FALSE, TRUE);
    replay_discover(NULL, NULL, 0x20800105, 4, 0x48, FALSE, FALSE);
    replay_discover(db, ca, 0x20800106, 4, 0x48, FALSE, FALSE);
    replay_discover(da, plain, 0x20800107, 4, 0x48, FALSE, FALSE);
    replay_discover(da, NULL, 0x20808159, 4, 0x48, FALSE, TRUE);
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
    {
        /* The log: three distinct controls in first-seen order. */
        const osvgpu_nvesc_discovered_log *log = &exported_discovered;
        printf("nvumd discovery: log total=%u used=%u first=0x%08x/0x%x/%u count=%u\n",
               log->total, log->used, log->records[0].command,
               log->records[0].params_bytes, log->records[0].object, log->records[0].count);
        CHECK(log->version == 3 && log->record_bytes == 48 && log->total == 4 &&
              log->used == 3 && discovered_exports == 4);
        CHECK(log->records[0].command == 0x00809908 && log->records[0].object == 0xff020010 &&
              log->records[0].params_bytes == 1 && log->records[0].count == 2 &&
              log->records[0].first[0] == 0x11 && log->records[0].first[1] == 0);
        CHECK(log->records[1].command == 0x20800101 && log->records[1].params_bytes == 0x40 &&
              log->records[1].count == 1 && log->records[1].first[0] == 0x11 &&
              log->records[1].first[7] == 0x18);
        CHECK(log->records[2].command == 0x20800102 && log->records[2].params_bytes == 0 &&
              log->records[2].first[0] == 0);
    }
    {
        /* A refused escape that is not an RM control is logged and still
         * refused; RM controls refused above are not in this log. */
        UCHAR other[0x40] = {0};
        DXGKARG_ESCAPE args = {0};
        const ULONG before = exported_refused.total;
        osvgpu_nvesc_put32(other, 0, OSVGPU_NVESC_MAGIC);
        osvgpu_nvesc_put32(other, 4, OSVGPU_NVESC_VERSION);
        osvgpu_nvesc_put32(other, 8, sizeof(other));
        osvgpu_nvesc_put32(other, 0x0c, OSVGPU_NVESC_TAG);
        osvgpu_nvesc_put32(other, 0x10, 0x01000140);
        args.hDevice = da;
        args.pPrivateDriverData = other;
        args.PrivateDriverDataSize = sizeof(other);
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == STATUS_INVALID_PARAMETER);
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == STATUS_INVALID_PARAMETER);
        ULONG i = 0;
        while (i < exported_refused.used && exported_refused.records[i].id != 0x01000140)
            ++i;
        printf("nvumd discovery: refused log total=%u used=%u 0x01000140 count=%u\n",
               exported_refused.total, exported_refused.used,
               i < exported_refused.used ? exported_refused.records[i].count : 0);
        CHECK(exported_refused.version == 2 && exported_refused.record_bytes == 20 &&
              exported_refused.total == before + 2 && i < exported_refused.used &&
              exported_refused.records[i].bytes == 0x40 &&
              exported_refused.records[i].count == 2 &&
              exported_refused.records[i].status == (ULONG)STATUS_INVALID_PARAMETER &&
              exported_refused.records[i].flags == 0);
        for (ULONG j = 0; j < exported_refused.used; ++j)
            CHECK(exported_refused.records[j].id != 0x0500002b);
    }
#endif
    puts("nvumd discovery passed");
}

#ifndef OSVGPU_TEST_EXPECT_DISCOVER_609
#define OSVGPU_TEST_EXPECT_DISCOVER_609 OSVGPU_NVESC_DISCOVER_609
#endif

#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
/* Card #609: c02 run 8 escape #214 (00214-esc-in.bin) byte for byte, with
 * `command`, `size` and `pointer` at +0x38/+0x48/+0x40 and a poison RM
 * status at +0x4C so that writing it is seen. */
static void rm_ptr_packet(UCHAR *packet, ULONG command, ULONG size, ULONGLONG pointer)
{
    static const UCHAR esc214[0x40] = {
        0x41, 0x44, 0x56, 0x4e, 0x02, 0x00, 0x01, 0x00, 0x50, 0x00, 0x00, 0x00,
        0x2a, 0x2a, 0x56, 0x4e, 0x24, 0x00, 0x00, 0x05, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x90, 0x02, 0xff, 0x00, 0x00, 0x02, 0xff, 0x08, 0x99, 0x80, 0x00,
        0x00, 0x00, 0x00, 0x00};
    memset(packet, 0, 0x58);
    memcpy(packet, esc214, sizeof(esc214));
    osvgpu_nvesc_put32(packet, 0x38, command);
    memcpy(packet + 0x40, &pointer, sizeof(pointer));
    osvgpu_nvesc_put32(packet, 0x48, size);
    osvgpu_nvesc_put32(packet, 0x4c, 0xdeadbeefu);
}

static UCHAR nvumd_user_params[OSVGPU_NVESC_SM_ORDER_BYTES];

/* One pointer-form escape from `device`/`context` over the user buffer
 * (`size` bytes registered at the pointer the packet carries). Checks the NT
 * status, the packet (only +0x4C may change, to `rm_status`), the user
 * buffer (no handler used here writes parameters back, so it must come back
 * as sent), the copies made and that the host is asked nothing. */
static void run_rm_ptr(osvgpu_wddm_device *device, osvgpu_wddm_context *context,
    UCHAR *packet, ULONG bytes, NTSTATUS expected, ULONG rm_status, ULONG reads,
    ULONG writes)
{
    UCHAR before[0x58], user_before[sizeof(nvumd_user_params)];
    DXGKARG_ESCAPE args = {0};
    const ULONG r = nvumd_user_reads, w = nvumd_user_writes, calls = host_calls;
    ULONGLONG pointer;
    memcpy(&pointer, packet + 0x40, sizeof(pointer));
    nvumd_user = (UCHAR *)(ULONG_PTR)pointer;
    nvumd_user_bytes = osvgpu_nvesc_get32(packet, 0x48);
    memcpy(before, packet, sizeof(before));
    memcpy(user_before, nvumd_user_params, sizeof(user_before));
    args.hDevice = device;
    args.hContext = context;
    args.pPrivateDriverData = packet;
    args.PrivateDriverDataSize = bytes;
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == expected);
    if (expected == STATUS_SUCCESS)
        osvgpu_nvesc_put32(before, 0x4c, rm_status);
    CHECK(!memcmp(before, packet, sizeof(before)));
    CHECK(!memcmp(user_before, nvumd_user_params, sizeof(user_before)));
    CHECK(nvumd_user_reads - r == reads && nvumd_user_writes - w == writes);
    CHECK(host_calls == calls && !locks && !mutex_depth);
    nvumd_user = NULL;
    nvumd_user_fault = 0;
}

/* The refused-escape record for (id, bytes, status, flags): its count. */
static uint32_t refused_count(uint32_t id, uint32_t bytes, NTSTATUS status, uint32_t flags)
{
    for (uint32_t i = 0; i < exported_refused.used; ++i)
        if (exported_refused.records[i].id == id && exported_refused.records[i].bytes == bytes &&
            exported_refused.records[i].status == (ULONG)status &&
            exported_refused.records[i].flags == flags)
            return exported_refused.records[i].count;
    return 0;
}
#endif

#ifndef OSVGPU_TEST_609_BLIND_ONLY
#define OSVGPU_TEST_609_BLIND_ONLY 0
#endif
#ifndef OSVGPU_TEST_EXPECT_KIND80_609
#define OSVGPU_TEST_EXPECT_KIND80_609 OSVGPU_NVUMD_ALLOC_KIND80_609
#endif

#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
/* CreateAllocation's admission of a 0x24E NVDA descriptor (the decision
 * that refused run 9's call #216): admitted or not, with kind and size. The
 * rest of CreateAllocation (backing, VidMm flags) is the kind-0x800 path and
 * needs the memory manager, which this replay does not model. */
static BOOLEAN kind80_admit(const UCHAR *desc, unsigned int *kind, unsigned long long *bytes)
{
    UCHAR before[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
    memcpy(before, desc, sizeof(before));
    const BOOLEAN admitted = osvgpu_wddm_nvumd_alloc_admit(desc, kind, bytes);
    CHECK(!memcmp(before, desc, sizeof(before)) && !locks && !mutex_depth);
    return admitted;
}

/* Card #609 609/2: c02 run 9 call #216, the kind-0x80 descriptor (its
 * nonzero bytes past the header; nvumd_alloc.h). Discovery build: admitted
 * with 1 MiB of driver pages since 609/3 (a guess); malformed variants and
 * the measured kinds as before. */
static void virtual_kind80_allocation(void)
{
    static const struct { USHORT at; UCHAR value; } call216[] = {
        {0x010, 0x80}, {0x014, 0x04}, {0x028, 0x72}, {0x031, 0x10}, {0x034, 0x10},
        {0x06a, 0x10}, {0x06e, 0x01}, {0x072, 0x02}, {0x076, 0x02}, {0x07a, 0x02},
        {0x08e, 0x01}, {0x09a, 0x01}, {0x0a0, 0xf0}, {0x0a1, 0x7f}, {0x0a2, 0xff},
        {0x0b2, 0x03}, {0x0bb, 0x10}, {0x0be, 0x10}, {0x0c3, 0x10}, {0x0e6, 0x01},
        {0x102, 0x09}, {0x107, 0x10}, {0x10c, 0x01}, {0x11a, 0x09}};
    const BOOLEAN on = OSVGPU_TEST_EXPECT_NVUMD_SUBMIT && OSVGPU_TEST_EXPECT_KIND80_609;
    static UCHAR desc[OSVGPU_NVUMD_ALLOC_DESC_BYTES];
    unsigned int kind = 0;
    unsigned long long bytes = 0;

    memset(desc, 0, sizeof(desc));
    osvgpu_nvesc_put32(desc, 0, OSVGPU_NVUMD_SIGNATURE);
    osvgpu_nvesc_put32(desc, 4, OSVGPU_NVUMD_ALLOC_VERSION);
    osvgpu_nvesc_put32(desc, 8, OSVGPU_NVUMD_ALLOC_DESC_BYTES);
    osvgpu_nvesc_put32(desc, 0x0c, OSVGPU_NVUMD_REQUEST_TAG);
    for (ULONG i = 0; i < RTL_NUMBER_OF(call216); ++i)
        desc[call216[i].at] = call216[i].value;
    puts("nvumd 609: kind 0x80 allocation");
    const BOOLEAN admitted = kind80_admit(desc, &kind, &bytes);
    printf("nvumd 609: kind 0x80 admitted=%u kind 0x%x bytes 0x%llx refused-kind 0x%llx\n",
           admitted, kind, bytes, traced_value(L"CreateAllocationNvumdRefusedKindTrace"));
    CHECK(admitted == on);
    if (on)
        CHECK(kind == 0x80 && bytes == OSVGPU_NVUMD_ALLOC_KIND80_BACKING_BYTES &&
              traced_value(L"CreateAllocationNvumdKind80FieldTrace") == 0x1000 &&
              traced_value(L"CreateAllocationNvumdKind80BytesTrace") == 0x100000);
    else
        CHECK(traced_value(L"CreateAllocationNvumdRefusedKindTrace") == 0x80);
    /* Refused in every build: a measured size field set (a sized
     * descriptor with an unknown kind bit), 0 or 64 KiB + 1 at 0x30, a size
     * that is not whole pages, another kind. */
    desc[0xc8] = 0x20;
    CHECK(!kind80_admit(desc, &kind, &bytes));
    desc[0xc8] = 0;
    osvgpu_nvesc_put32(desc, 0x30, 0);
    CHECK(!kind80_admit(desc, &kind, &bytes));
    osvgpu_nvesc_put32(desc, 0x30, 0x10001);
    CHECK(!kind80_admit(desc, &kind, &bytes));
    osvgpu_nvesc_put32(desc, 0x30, 0x1800);
    CHECK(!kind80_admit(desc, &kind, &bytes));
    osvgpu_nvesc_put32(desc, 0x30, 0x1000);
    desc[0x10] = 0x40;
    CHECK(!kind80_admit(desc, &kind, &bytes) &&
          traced_value(L"CreateAllocationNvumdRefusedKindTrace") == 0x40);
    /* The measured device kind is unchanged: 2 MiB at 0xC6. */
    memset(desc + 0x10, 0, sizeof(desc) - 0x10);
    osvgpu_nvesc_put32(desc, 0x10, OSVGPU_NVUMD_ALLOC_KIND_DEVICE);
    desc[0xc8] = 0x20;
    CHECK(kind80_admit(desc, &kind, &bytes) && kind == 0x800 && bytes == 0x200000);
    puts("nvumd 609: kind 0x80 passed");
}
#endif

#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER && OSVGPU_NVESC_DISCOVER_609
#include "run9_nvenc_packets.inc"

static void replay_run9_nvenc(osvgpu_wddm_device *device)
{
    UCHAR blind[sizeof(run9_blind)], descriptor[sizeof(run9_descriptor)];
    UCHAR control[sizeof(run9_control)], params[16] = {0};
    DXGKARG_ESCAPE escape = {0};
    unsigned int kind = 0;
    unsigned long long bytes = 0;
    memcpy(blind, run9_blind, sizeof(blind));
    escape.pPrivateDriverData = blind;
    escape.PrivateDriverDataSize = sizeof(blind);
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &escape) == STATUS_SUCCESS);

    memcpy(descriptor, run9_descriptor, sizeof(descriptor));
    /* #216 (kind 0x80) is admitted since the #609 kind-0x80 change (798ece7e0).
     * The admission decision only, as in virtual_kind80_allocation: this
     * replay host has no page or MDL services for a full CreateAllocation. */
    CHECK(kind80_admit(descriptor, &kind, &bytes) == (BOOLEAN)OSVGPU_NVUMD_ALLOC_KIND80_609);
    printf("run 9 NVENC: #216 kind 0x%x bytes 0x%llx\n", kind, bytes);

    memcpy(control, run9_control, sizeof(control));
    /* Only the packet was captured. Relocate its guest VA to local parameters. */
    nvumd_user = params;
    nvumd_user_bytes = sizeof(params);
    memcpy(control + 0x40, &nvumd_user, sizeof(nvumd_user));
    escape.hDevice = device;
    escape.pPrivateDriverData = control;
    escape.PrivateDriverDataSize = sizeof(control);
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &escape) == STATUS_SUCCESS);
    nvumd_user = NULL;
    puts("run 9 NVENC: #215 success, #216 success (kind 0x80), #217 success");
}
#endif

/* Card #609: 0x05000024 (RM control, NVOS54 parameter pointer) and
 * 0x0100000F (answered blind) in the discovery build. */
static void virtual_discover_609(osvgpu_wddm_device *da, osvgpu_wddm_device *db,
    osvgpu_wddm_context *ca, osvgpu_wddm_context *plain)
{
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER
    const BOOLEAN on = OSVGPU_TEST_EXPECT_NVUMD_SUBMIT && OSVGPU_TEST_EXPECT_DISCOVER_609;
    const NTSTATUS answered = on ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    const NTSTATUS bad = STATUS_INVALID_PARAMETER;
    const ULONGLONG user = (ULONGLONG)(ULONG_PTR)nvumd_user_params;
    const ULONG found = exported_discovered.total;
    UCHAR packet[0x58];

    for (ULONG i = 0; i < sizeof(nvumd_user_params); ++i)
        nvumd_user_params[i] = (UCHAR)(0x21 + i);
    (void)db; (void)plain; (void)user; (void)found; (void)packet;
#if !OSVGPU_TEST_609_BLIND_ONLY
    /* Skipped only by the blind revert control, so that the blind cases
     * below must fail on their own (R609d). */
    puts("nvumd 609: pointer form");
    /* #214 as sent: unknown 0x00809908, 0x10 bytes, the caller's device with
     * and without its live virtual context. Discovery answer: RM status 0,
     * parameters copied in once and out once. */
    rm_ptr_packet(packet, 0x00809908, 0x10, user);
    run_rm_ptr(da, NULL, packet, 0x50, answered, 0, on, on);
    rm_ptr_packet(packet, 0x00809908, 0x10, user);
    run_rm_ptr(da, ca, packet, 0x50, answered, 0, on, on);
    /* Known commands go to the inline handlers: the CUDA limit (status 0)
     * and FB info (status NOT_SUPPORTED, 0x56). */
    rm_ptr_packet(packet, 0x00809909, 1, user);
    run_rm_ptr(da, NULL, packet, 0x50, answered, 0, on, on);
    rm_ptr_packet(packet, 0x20808159, 0x14c, user);
    run_rm_ptr(da, NULL, packet, 0x50, answered, 0x56, on, on);
    /* Size 0 with a NULL pointer: no copy at all. */
    rm_ptr_packet(packet, 0x20800102, 0, 0);
    run_rm_ptr(da, NULL, packet, 0x50, answered, 0, 0, 0);
    if (on) {
        printf("nvumd 609: pointer trace 0x%llx command 0x%llx\n",
               traced_value(L"NvUmdRmControlPtrTrace"),
               traced_value(L"NvUmdRmControlPtrCmdTrace"));
        CHECK(traced_value(L"NvUmdRmControlPtrTrace") == 5ull << 32 &&
              traced_value(L"NvUmdRmControlPtrCmdTrace") == 0x20800102ull << 32);
        /* The log: 0x00809908 on object 0xFF020000 twice with the first 8
         * parameter bytes; the size-0 control once; nothing for the known. */
        CHECK(exported_discovered.total == found + 3);
        ULONG i = 0;
        while (i < exported_discovered.used &&
               !(exported_discovered.records[i].command == 0x00809908 &&
                 exported_discovered.records[i].object == 0xff020000))
            ++i;
        CHECK(i < exported_discovered.used && exported_discovered.records[i].count == 2 &&
              exported_discovered.records[i].params_bytes == 0x10 &&
              exported_discovered.records[i].first[0] == 0x21 &&
              exported_discovered.records[i].first[7] == 0x28 &&
              exported_discovered.records[i].first[15] == 0x30);
    }

    puts("nvumd 609: pointer form refusals");
    {
        const uint32_t refused = refused_count(0x05000024, 0x50, bad, 0);
        /* Refused before any copy: size 0 with a pointer, a NULL pointer with
         * a size, a kernel address, a range ending past user space, over the
         * bound (0x201, SM order 0x1818), a flag set, another packet size, no
         * device, another process's context, an ordinary context. */
        rm_ptr_packet(packet, 0x00809908, 0, user);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x10, 0);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x10, 0xffff800000001000ull);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x10, 0x7ffffffefff8ull);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x201, user);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x2080121b, 0x1818, user);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x10, user);
        osvgpu_nvesc_put32(packet, 0x3c, 1);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x10, user);
        osvgpu_nvesc_put32(packet, 8, 0x58);
        run_rm_ptr(da, NULL, packet, 0x58, bad, 0, 0, 0);
        rm_ptr_packet(packet, 0x00809908, 0x10, user);
        run_rm_ptr(NULL, NULL, packet, 0x50, bad, 0, 0, 0);
        run_rm_ptr(db, ca, packet, 0x50, bad, 0, 0, 0);
        run_rm_ptr(da, plain, packet, 0x50, bad, 0, 0, 0);
#ifdef OSVGPU_TEST_NVUMD_CALLER_MODE
        /* A kernel-mode caller. */
        nvumd_caller_mode = KernelMode;
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, 0, 0);
        nvumd_caller_mode = UserMode;
#endif
        /* Copied in, then refused on the kernel copy: an unknown command
         * over the discovery bound (0x41), and GPC info of the wrong size. */
        rm_ptr_packet(packet, 0x00809908, 0x41, user);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, on, 0);
        rm_ptr_packet(packet, 0x20800137, 8, user);
        run_rm_ptr(da, NULL, packet, 0x50, bad, 0, on, 0);
        if (on) {
            /* A faulting read or write: STATUS_INVALID_USER_BUFFER, RM status
             * not written, nothing logged as answered. */
            const ULONG found_before = exported_discovered.total;
            rm_ptr_packet(packet, 0x00809908, 0x10, user);
            nvumd_user_fault = 1;
            run_rm_ptr(da, NULL, packet, 0x50, STATUS_INVALID_USER_BUFFER, 0, 1, 0);
            rm_ptr_packet(packet, 0x00809908, 0x10, user);
            nvumd_user_fault = 2;
            run_rm_ptr(da, NULL, packet, 0x50, STATUS_INVALID_USER_BUFFER, 0, 1, 1);
            CHECK(exported_discovered.total == found_before);
            CHECK(refused_count(0x05000024, 0x50, STATUS_INVALID_USER_BUFFER, 0) == 2);
        }
        /* Each refusal is in the escape log with its status: the 12 above
         * (13 with the kernel-mode case; the 0x58 packet is its own record),
         * and with the switch off also the 5 answered ones. */
        printf("nvumd 609: refused 0x05000024 count=%u (was %u)\n",
               refused_count(0x05000024, 0x50, bad, 0), refused);
#ifdef OSVGPU_TEST_NVUMD_CALLER_MODE
        const uint32_t kernel_case = 1;
#else
        const uint32_t kernel_case = 0;
#endif
        CHECK(refused_count(0x05000024, 0x50, bad, 0) - refused ==
              (on ? 12u : 17u) + kernel_case);
        CHECK(refused_count(0x05000024, 0x58, bad, 0) == 1);
    }
#endif

    puts("nvumd 609: 0x0100000f answered blind");
    {
        static UCHAR blind[0x31c];
        DXGKARG_ESCAPE args = {0};
        const uint32_t blind_before = refused_count(0x0100000f, 0x31c, STATUS_SUCCESS, 1);
        /* #213: all zero after the id; poison +0x14 and the payload so that
         * the header words are seen kept and the payload zeroed. */
        memset(blind, 0, sizeof(blind));
        osvgpu_nvesc_put32(blind, 0, OSVGPU_NVESC_MAGIC);
        osvgpu_nvesc_put32(blind, 4, OSVGPU_NVESC_VERSION);
        osvgpu_nvesc_put32(blind, 8, sizeof(blind));
        osvgpu_nvesc_put32(blind, 0x0c, OSVGPU_NVESC_TAG);
        osvgpu_nvesc_put32(blind, 0x10, 0x0100000f);
        osvgpu_nvesc_put32(blind, 0x14, 0x5a5a5a5au);
        memset(blind + 0x30, 0xa5, sizeof(blind) - 0x30);
        args.pPrivateDriverData = blind;
        args.PrivateDriverDataSize = sizeof(blind);
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == answered);
        CHECK(osvgpu_nvesc_get32(blind, 0x14) == 0x5a5a5a5au);
        CHECK(blind[0x30] == (on ? 0 : 0xa5) && blind[0x31b] == (on ? 0 : 0xa5));
        /* With the caller's own device: answered too. */
        args.hDevice = da;
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == answered);
        /* Refused: a context, another size, a kernel-mode caller. */
        args.hContext = ca;
        memset(blind + 0x30, 0xa5, sizeof(blind) - 0x30);
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == bad && blind[0x30] == 0xa5);
        args.hContext = NULL;
        osvgpu_nvesc_put32(blind, 8, 0x318);
        args.PrivateDriverDataSize = 0x318;
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == bad && blind[0x30] == 0xa5);
        osvgpu_nvesc_put32(blind, 8, sizeof(blind));
        args.PrivateDriverDataSize = sizeof(blind);
#ifdef OSVGPU_TEST_NVUMD_CALLER_MODE
        nvumd_caller_mode = KernelMode;
        CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == bad && blind[0x30] == 0xa5);
        nvumd_caller_mode = UserMode;
#endif
        printf("nvumd 609: blind 0x0100000f count=%u\n",
               refused_count(0x0100000f, 0x31c, STATUS_SUCCESS, 1));
        CHECK(refused_count(0x0100000f, 0x31c, STATUS_SUCCESS, 1) - blind_before ==
              (on ? 2u : 0u));
        CHECK(refused_count(0x0100000f, 0x318, bad, 0) >= 1);
    }
    puts("nvumd 609: blind passed");
    virtual_kind80_allocation();
    puts("nvumd 609 passed");
#else
    (void)da; (void)db; (void)ca; (void)plain;
#endif
}

#include "mgmt_escape_inputs.h"

static void replay_management_init(void)
{
    UCHAR nvml[sizeof(nvml664_input)], expected[sizeof(nvml)], gfx[sizeof(gfx665_input)];
    DXGKARG_ESCAPE args = {0};
    memcpy(nvml, nvml664_input, sizeof(nvml));
    memcpy(expected, nvml, sizeof(expected));
    args.pPrivateDriverData = nvml;
    args.PrivateDriverDataSize = sizeof(nvml);
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    const ULONG calls = host_calls;
    osvgpu_wddm_process *process = new_process(0xf20, FALSE);
    osvgpu_wddm_device device = {
        .magic = OSVGPU_WDDM_DEVICE_MAGIC, .adapter = &adapter, .process = process,
    };
    args.hDevice = &device;
    adapter.object_stage = 4;
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == STATUS_SUCCESS);
    const ULONG client = osvgpu_nvesc_get32(nvml, OSVGPU_NVESC_ROOT_OBJECT_OFFSET);
    CHECK(client && host_calls == calls + 1 &&
          host_log[calls].function == OSVGPU_FN_ALLOC_ROOT &&
          host_log[calls].handle == client);
    (void)host_expect(client, HOST_ROOT);
    osvgpu_nvesc_put32(expected, OSVGPU_NVESC_ROOT_OBJECT_OFFSET, client);

    CHECK(!memcmp(nvml, expected, sizeof(nvml)));
    memcpy(nvml, nvml664_input, sizeof(nvml));
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    binding_caller = (PEPROCESS)(ULONG_PTR)0xf20;
    device.guard_caller = binding_caller;
    adapter.nvumd_devices = &device;
    args.hDevice = NULL;
#endif
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == STATUS_SUCCESS);
    CHECK(!memcmp(nvml, expected, sizeof(nvml)) && host_calls == calls + 1);
#if OSVGPU_INTERNAL_NVUMD_SUBMIT_GUARD
    adapter.nvumd_devices = NULL;
    binding_caller = NULL;
#endif

    CHECK(osvgpu_wddm_destroy_process(&adapter, process) == STATUS_SUCCESS);
    CHECK(host_calls == calls + 2 && host_log[calls + 1].function == OSVGPU_FN_FREE &&
          host_log[calls + 1].handle == client && host_find(client) == HOST_OBJECTS);
    args.hDevice = NULL;
    adapter.object_stage = 0;
#else
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) == STATUS_INVALID_PARAMETER);
    CHECK(!memcmp(nvml, expected, sizeof(nvml)));
#endif
    const ULONG before_private = host_calls;
    memcpy(gfx, gfx665_input, sizeof(gfx));
    args.Flags.Value = 8;
    args.pPrivateDriverData = gfx;
    args.PrivateDriverDataSize = sizeof(gfx);
    CHECK(osvgpu_wddm_nvumd_escape_from(&adapter, &args) ==
          (OSVGPU_INTERNAL_NV_MGMT_ESCAPES ? STATUS_NOT_SUPPORTED : STATUS_INVALID_PARAMETER));
    CHECK(!memcmp(gfx, gfx665_input, sizeof(gfx)) && host_calls == before_private);
#if OSVGPU_INTERNAL_NV_MGMT_ESCAPES
    puts("NVML captured root allocation and NvAPI refusal passed");
#endif
}

static void virtual_provisional_escapes(void)
{
    const NTSTATUS accepted = OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL ?
        STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    const ULONGLONG n = OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL ? 1u : 0u;
    UCHAR packet[0x40];
    osvgpu_wddm_context *ca, *cb, *plain;

    virtual_adapter();
    replay_management_init();
    virtual_device_count = 0;
    osvgpu_wddm_process *a = new_process(0xf00, FALSE);
    osvgpu_wddm_process *b = new_process(0xf10, FALSE);
    osvgpu_wddm_device *da = new_device(a);
    osvgpu_wddm_device *db = new_device(b);
    CHECK(open_context(da, TRUE, &ca) == STATUS_SUCCESS && ca->virtual_process);
    CHECK(open_context(db, TRUE, &cb) == STATUS_SUCCESS && cb->virtual_process);
    CHECK(open_context(da, FALSE, &plain) == STATUS_SUCCESS &&
          !plain->virtual_process);
    const ULONG calls = host_calls;
    const LONG64 unknown = osvgpu_wddm_nvumd_unknown_escapes;

    /* The forms c03 saw, from a's virtual context, with and without its
     * device handle. */
    puts("nvumd provisional escapes: accepted form");
    provisional_packet(packet, 0x0200001e, 0x38, 0xc8, 0x32, 5);
    CHECK(provisional_escape(da, ca, packet, 0x38) == accepted);
    provisional_packet(packet, 0x01000021, 0x38, 1, 0, 0);
    CHECK(provisional_escape(NULL, ca, packet, 0x38) == accepted);
    CHECK(provisional_escape(da, ca, packet, 0x38) == accepted);

    /* Refused as before: wrong size, no context, an ordinary context, the
     * device of another process, a bad header, another id. */
    provisional_packet(packet, 0x0200001e, 0x3c, 0xc8, 0x32, 5);
    CHECK(provisional_escape(da, ca, packet, 0x3c) == STATUS_INVALID_PARAMETER);
    provisional_packet(packet, 0x0200001e, 0x30, 0xc8, 0, 0);
    CHECK(provisional_escape(da, ca, packet, 0x30) == STATUS_INVALID_PARAMETER);
    provisional_packet(packet, 0x0200001e, 0x38, 0xc8, 0x32, 5);
    CHECK(provisional_escape(da, NULL, packet, 0x38) == STATUS_INVALID_PARAMETER);
    CHECK(provisional_escape(NULL, NULL, packet, 0x38) == STATUS_INVALID_PARAMETER);
    CHECK(provisional_escape(da, plain, packet, 0x38) == STATUS_INVALID_PARAMETER);
    CHECK(provisional_escape(db, ca, packet, 0x38) == STATUS_INVALID_PARAMETER);
    osvgpu_nvesc_put32(packet, 4, 0x00010004);
    CHECK(provisional_escape(da, ca, packet, 0x38) == STATUS_INVALID_PARAMETER);
    provisional_packet(packet, 0x0200001f, 0x38, 0xc8, 0x32, 5);
    CHECK(provisional_escape(da, ca, packet, 0x38) == STATUS_INVALID_PARAMETER);
    /* b's own virtual context is accepted too. */
    provisional_packet(packet, 0x01000021, 0x38, 1, 0, 0);
    CHECK(provisional_escape(db, cb, packet, 0x38) == accepted);
    /* Each refusal but the bad header counts as an unknown escape, as
     * before; the host is asked nothing. */
    CHECK(osvgpu_wddm_nvumd_unknown_escapes - unknown ==
          (OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL ? 7 : 11));
    CHECK(host_calls == calls);
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    /* A context a reset has lost (card #604) is not live: refused. */
    ++a->virtual_generation;
    provisional_packet(packet, 0x01000021, 0x38, 1, 0, 0);
    CHECK(provisional_escape(da, ca, packet, 0x38) == STATUS_INVALID_PARAMETER);
    --a->virtual_generation;
    puts("nvumd provisional escapes: a lost context is refused");
#endif

    replay_debugger_alloc(da, ca, 0x83de, 12, OSVGPU_TEST_EXPECT_NVUMD_SUBMIT);
    replay_debugger_alloc(da, NULL, 0x83de, 12, FALSE);
    replay_debugger_alloc(da, plain, 0x83de, 12, FALSE);
    replay_debugger_alloc(db, ca, 0x83de, 12, FALSE);
    replay_debugger_alloc(da, ca, 0x83df, 12, FALSE);
    replay_debugger_alloc(da, ca, 0x83de, 16, FALSE);
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
    ++a->virtual_generation;
    replay_debugger_alloc(da, ca, 0x83de, 12, FALSE);
    --a->virtual_generation;
#endif

    {
        const BOOLEAN limit = OSVGPU_TEST_EXPECT_NVUMD_SUBMIT &&
                              OSVGPU_TEST_EXPECT_NVESC_CUDA_LIMIT;
        puts("nvumd cuda limit: accepted form");
        replay_cuda_limit(da, NULL, 0x00809909, limit);
        replay_cuda_limit(da, ca, 0x00809909, limit);
        replay_cuda_limit(db, cb, 0x00809909, limit);
        /* Refused and traced: no device, another process's context, an
         * ordinary context, another command. */
        replay_cuda_limit(NULL, NULL, 0x00809909, FALSE);
        replay_cuda_limit(db, ca, 0x00809909, FALSE);
        replay_cuda_limit(da, plain, 0x00809909, FALSE);
        /* The discovery build answers this one (virtual_discover_escapes). */
        if (!(OSVGPU_TEST_EXPECT_NVUMD_SUBMIT && OSVGPU_TEST_EXPECT_DISCOVER))
            replay_cuda_limit(da, NULL, 0x00809908, FALSE);
#if OSVGPU_INTERNAL_VIRTUAL_FAULTS
        ++a->virtual_generation;
        replay_cuda_limit(da, ca, 0x00809909, FALSE);
        --a->virtual_generation;
#endif
        printf("nvumd cuda limit: refused trace 0x%llx object 0x%llx answered 0x%llx\n",
               traced_value(L"NvUmdRefusedRmControlTrace"),
               traced_value(L"NvUmdRefusedRmObjectTrace"),
               traced_value(L"NvUmdCudaLimitAnsweredTrace"));
        CHECK(traced_value(L"NvUmdCudaLimitAnsweredTrace") ==
              (limit ? (3ull << 32 | 1u) : ~0ull));
    }
    virtual_discover_escapes(da, db, ca, plain);
    virtual_discover_609(da, db, ca, plain);
#if OSVGPU_DIAGNOSTIC_NVESC_DISCOVER && OSVGPU_NVESC_DISCOVER_609
    replay_run9_nvenc(da);
#endif

    /* Read when a virtual context goes: count << 32 | the first +0x1C, and
     * the first +0x30 | +0x34 << 32. */
    CHECK(osvgpu_wddm_destroy_context(ca) == STATUS_SUCCESS);
    const ULONGLONG t1e = traced_value(L"NvUmdEscape0200001ETrace");
    const ULONGLONG a1e = traced_value(L"NvUmdEscape0200001EArgsTrace");
    const ULONGLONG t21 = traced_value(L"NvUmdEscape01000021Trace");
    const ULONGLONG a21 = traced_value(L"NvUmdEscape01000021ArgsTrace");
    printf("nvumd provisional escapes: traces 0200001E 0x%llx args 0x%llx, "
           "01000021 0x%llx args 0x%llx\n", t1e, a1e, t21, a21);
    CHECK(t1e == (n << 32 | (n ? 0xc8u : 0u)) &&
          a1e == (n ? (5ull << 32 | 0x32u) : 0u) &&
          t21 == (3 * n << 32 | n) && a21 == 0);
    CHECK(osvgpu_wddm_destroy_context(cb) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_context(plain) == STATUS_SUCCESS);
    osvgpu_wddm_release_process(da->process);
    osvgpu_wddm_release_process(db->process);
    CHECK(osvgpu_wddm_destroy_process(&adapter, a) == STATUS_SUCCESS);
    CHECK(osvgpu_wddm_destroy_process(&adapter, b) == STATUS_SUCCESS);
    puts("nvumd provisional escapes passed");
}
