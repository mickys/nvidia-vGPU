// SPDX-License-Identifier: MIT
// The saved copy of the adapter record in osvgpu-umd-probe.exe. The probe's
// source is compiled into this test, with its entry point renamed, and its
// query callback is driven against a stand-in miniport. As on a real miniport,
// bytes the reply does not cover are left as the caller had them, here 0xa5.
#define wmain osvgpu_umd_probe_entry
#include "../src/um/osvgpu_umd_probe.c"
#undef wmain

static ULONG reply_size;
static unsigned checks, failures;

#define CHECK(condition) do { ++checks; if (!(condition)) { ++failures; \
    printf("FAIL asked=%lu reply=%lu line %d: %s\n", asked, reply_size, __LINE__, \
           #condition); } } while (0)

static const osvgpu_umd_adapter_info full = {
    .magic = OSVGPU_UMD_ADAPTER_INFO_MAGIC,
    .version = OSVGPU_UMD_ADAPTER_INFO_VERSION,
    .size = sizeof(osvgpu_umd_adapter_info),
    .device_id = 0x26b1,
    .features = OSVGPU_UMD_FEATURE_COPY_PAGE,
    .reserved = 0x11,
    .features3 = 0x5,
};

static LONG WINAPI stand_in(const osvgpu_query_adapter_info_args *args)
{
    osvgpu_umd_adapter_info record = full;
    ULONG written = reply_size < sizeof(record) ? reply_size : (ULONG)sizeof(record);
    if (written > args->private_data_size)
        written = args->private_data_size;
    record.size = reply_size;
    memcpy(args->private_data, &record, written);
    return 0;
}

static void query_once(ULONG asked, ULONG reply, int kept)
{
    unsigned char buffer[32];
    const osvgpu_d3d_query_adapter_info query = {buffer, asked};
    osvgpu_umd_adapter_info expected = {0};
    const unsigned before = failures;
    size_t i;
    reply_size = reply;
    memset(buffer, 0xa5, sizeof(buffer));
    memset(&g_last_info, 0x5a, sizeof(g_last_info));
    CHECK(query_adapter_info_cb((HANDLE)(ULONG_PTR)7, &query) == S_OK);
    if (kept) {
        memcpy(&expected, &full, reply);
        expected.size = reply;
    }
    CHECK(!memcmp(&g_last_info, &expected, sizeof(expected)));
    CHECK(g_last_info.features3 == (kept && reply == sizeof(full) ? full.features3 : 0u));
    for (i = asked; i < sizeof(buffer); ++i)
        CHECK(buffer[i] == 0xa5);
    printf("%s asked=%lu reply=%lu: kept size=%lu features3=0x%08lx\n",
           failures == before ? "PASS" : "FAIL", asked, reply,
           (unsigned long)g_last_info.size, (unsigned long)g_last_info.features3);
}

int main(void)
{
    const osvgpu_d3d_query_adapter_info short_request = {&checks, 20};
    ULONG asked = 20;
    setvbuf(stdout, NULL, _IONBF, 0);
    g_query_adapter_info = stand_in;
    query_once(28, 28, 1);
    query_once(28, 24, 1); /* an old miniport: features3 was never written */
    query_once(24, 24, 1); /* an old UMD */
    query_once(28, 20, 0);
    query_once(28, 26, 0);
    query_once(28, 32, 0);
    query_once(24, 28, 0); /* a reply larger than the request */
    CHECK(query_adapter_info_cb(NULL, &short_request) == E_INVALIDARG);
    printf("RESULT %s: checks=%u failures=%u\n", failures ? "fail" : "pass", checks,
           failures);
    return failures ? 1 : 0;
}
