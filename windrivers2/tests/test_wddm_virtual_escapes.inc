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
        CHECK(log->version == 1 && log->record_bytes == 24 && log->total == 4 &&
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
        CHECK(exported_refused.version == 1 && exported_refused.record_bytes == 12 &&
              exported_refused.total == before + 2 && i < exported_refused.used &&
              exported_refused.records[i].bytes == 0x40 &&
              exported_refused.records[i].count == 2);
        for (ULONG j = 0; j < exported_refused.used; ++j)
            CHECK(exported_refused.records[j].id != 0x0500002b);
    }
#endif
    puts("nvumd discovery passed");
}

static void virtual_provisional_escapes(void)
{
    const NTSTATUS accepted = OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL ?
        STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
    const ULONGLONG n = OSVGPU_TEST_EXPECT_NVESC_PROVISIONAL ? 1u : 0u;
    UCHAR packet[0x40];
    osvgpu_wddm_context *ca, *cb, *plain;

    virtual_adapter();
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
