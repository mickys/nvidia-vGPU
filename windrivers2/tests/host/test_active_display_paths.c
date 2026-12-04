/* SPDX-License-Identifier: MIT */
#include "ctest.h"
#include <windows.h>

enum scenario {
    STABLE, RETRY, RETRY_LIMIT, SIZE_ERROR, EMPTY, CHANGED, MODE_CHANGED,
    CONFIRM_ERROR, LOOKUP_ERROR, ADAPTER_ERROR, EMPTY_TARGET, WRONG_MODE,
};
static enum scenario scenario;
static unsigned size_calls, query_calls, lookup_calls;
static const LUID source_luid = {0x1234, 0xfffffffe}, target_luid = {0x5678, 3};
static wchar_t log_output[4096];
static size_t log_size;

static int same_luid(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

int display_fixture_printf(const wchar_t *format, ...)
{
    va_list args;
    va_start(args, format);
    const size_t remaining = sizeof(log_output) / sizeof(*log_output) - log_size;
    const int written = vswprintf(log_output + log_size, remaining, format, args);
    va_end(args);
    CHECK(written >= 0 && (size_t)written < remaining);
    log_size += written;
    return written;
}

LONG GetDisplayConfigBufferSizes(UINT32 flags, UINT32 *paths, UINT32 *modes)
{
    CHECK(flags == QDC_ONLY_ACTIVE_PATHS);
    ++size_calls;
    if (scenario == SIZE_ERROR)
        return ERROR_ACCESS_DENIED;
    *paths = *modes = scenario == EMPTY ? 0 : 1;
    return ERROR_SUCCESS;
}

LONG QueryDisplayConfig(UINT32 flags, UINT32 *paths, DISPLAYCONFIG_PATH_INFO *path,
                        UINT32 *modes, DISPLAYCONFIG_MODE_INFO *mode,
                        DISPLAYCONFIG_TOPOLOGY_ID *topology)
{
    CHECK(flags == QDC_ONLY_ACTIVE_PATHS && !topology);
    CHECK(size_calls == ++query_calls);
    if (scenario == RETRY_LIMIT || (scenario == RETRY && query_calls == 1))
        return ERROR_INSUFFICIENT_BUFFER;
    if (scenario == CONFIRM_ERROR && query_calls == 2)
        return ERROR_GEN_FAILURE;
    if (scenario == EMPTY) {
        CHECK(!*paths && !*modes && path && mode);
        return ERROR_SUCCESS;
    }
    CHECK(*paths == 1 && *modes == 1);
    *path = (DISPLAYCONFIG_PATH_INFO){
        .flags = DISPLAYCONFIG_PATH_ACTIVE,
        .sourceInfo = {.adapterId = source_luid, .id = 4, .statusFlags = DISPLAYCONFIG_SOURCE_IN_USE},
        .targetInfo = {.adapterId = target_luid,
                       .id = scenario == CHANGED && query_calls == 2 ? 8 : 7,
                       .targetAvailable = 1, .outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI},
    };
    *mode = (DISPLAYCONFIG_MODE_INFO){
        .adapterId = source_luid, .id = scenario == WRONG_MODE ? 9 : 4,
        .infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE,
        .sourceMode = {.width = 800, .height = 600,
                       .position.x = scenario == MODE_CHANGED && query_calls == 2 ? 0 : -800},
    };
    return ERROR_SUCCESS;
}

LONG DisplayConfigGetDeviceInfo(DISPLAYCONFIG_DEVICE_INFO_HEADER *header)
{
    ++lookup_calls;
    CHECK(query_calls == (scenario == RETRY ? 2u : 1u));
    switch (header->type) {
    case DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME: {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME *name = (void *)header;
        CHECK(header->size == sizeof(*name));
        CHECK(header->id == 4 && same_luid(header->adapterId, source_luid));
        wcscpy(name->viewGdiDeviceName, L"\\\\.\\DISPLAY2");
        return scenario == LOOKUP_ERROR ? ERROR_NOT_FOUND : ERROR_SUCCESS;
    }
    case DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME: {
        DISPLAYCONFIG_TARGET_DEVICE_NAME *name = (void *)header;
        CHECK(header->size == sizeof(*name));
        CHECK(header->id == 7 && same_luid(header->adapterId, target_luid));
        if (scenario != EMPTY_TARGET)
            wcscpy(name->monitorDevicePath, L"fixture-monitor");
        return ERROR_SUCCESS;
    }
    case DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME: {
        DISPLAYCONFIG_ADAPTER_NAME *name = (void *)header;
        const int source = same_luid(header->adapterId, source_luid);
        CHECK(header->size == sizeof(*name) && header->id == 0);
        CHECK(source || same_luid(header->adapterId, target_luid));
        if (!source && scenario == ADAPTER_ERROR)
            return ERROR_NOT_FOUND;
        wcscpy(name->adapterDevicePath, source ? L"fixture-source-adapter" : L"fixture-target-adapter");
        return ERROR_SUCCESS;
    }
    }
    ctest_fail("unexpected device info type %d", header->type);
}

static void check_display(enum scenario input, int status, const wchar_t *const *expected, size_t count)
{
    scenario = input;
    CHECK(display_fixture_run() == status);
    CHECK(lookup_calls == (input == SIZE_ERROR || input == RETRY_LIMIT || input == EMPTY ? 0u : 4u));
    for (size_t i = 0; i < count; ++i)
        CHECKF(wcsstr(log_output, expected[i]), "missing %.150ls", expected[i]);
    const size_t verdict_size = wcslen(expected[count - 1]);
    CHECK(log_size > verdict_size && log_output[log_size - 1] == L'\n');
    const size_t verdict_start = log_size - verdict_size - 1;
    CHECK(verdict_start == 0 || log_output[verdict_start - 1] == L'\n');
    CHECK(wmemcmp(log_output + verdict_start, expected[count - 1], verdict_size) == 0);
}

#define DISPLAY_CASE(name, input, status, ...) \
    static void name(void) \
    { \
        const wchar_t *const expected[] = {__VA_ARGS__}; \
        check_display(input, status, expected, sizeof(expected) / sizeof(*expected)); \
    }

DISPLAY_CASE(stable, STABLE, 0, L"source_luid=0xfffffffe:0x00001234 source_id=4",
             L"target_luid=0x00000003:0x00005678 target_id=7", L"gdi=\"\\\\.\\DISPLAY2\"",
             L"monitor_path=\"fixture-monitor\"", L"source_mode=800x600 position=-800,0", L"evidence=complete")
DISPLAY_CASE(retry, RETRY, 0, L"capture attempt=1 QueryDisplayConfig status=122",
             L"capture attempt=2 GetDisplayConfigBufferSizes status=0", L"evidence=complete")
DISPLAY_CASE(retry_limit, RETRY_LIMIT, 1, L"capture attempt=5 QueryDisplayConfig status=122",
             L"capture retry_limit_reached", L"evidence=capture_failed")
DISPLAY_CASE(size_error, SIZE_ERROR, 1, L"capture attempt=1 GetDisplayConfigBufferSizes status=5",
             L"evidence=capture_failed")
DISPLAY_CASE(empty, EMPTY, 1, L"capture paths=0 modes=0", L"evidence=incomplete")
DISPLAY_CASE(changed, CHANGED, 1, L"target_id=7", L"evidence=topology_changed")
DISPLAY_CASE(mode_changed, MODE_CHANGED, 1, L"evidence=topology_changed")
DISPLAY_CASE(confirm_error, CONFIRM_ERROR, 1, L"confirm attempt=1 QueryDisplayConfig status=31",
             L"evidence=confirmation_failed")
DISPLAY_CASE(lookup_error, LOOKUP_ERROR, 1, L"GET_SOURCE_NAME status=1168 gdi=\"\"",
             L"monitor_path=\"fixture-monitor\"", L"evidence=incomplete")
DISPLAY_CASE(adapter_error, ADAPTER_ERROR, 1, L"target GET_ADAPTER_NAME status=1168 path=\"\"",
             L"evidence=incomplete")
DISPLAY_CASE(empty_target, EMPTY_TARGET, 1, L"GET_TARGET_NAME status=0 monitor_path=\"\"",
             L"evidence=incomplete")
DISPLAY_CASE(wrong_mode, WRONG_MODE, 1, L"source_mode=unavailable mode_index=0", L"evidence=incomplete")

#define CASE(name) {#name, name, 0}

int main(int argc, char **argv)
{
    const ctest_case cases[] = {
        CASE(stable), CASE(retry), CASE(retry_limit), CASE(size_error), CASE(empty),
        CASE(changed), CASE(mode_changed), CASE(confirm_error), CASE(lookup_error),
        CASE(adapter_error), CASE(empty_target), CASE(wrong_mode),
    };
    return ctest_main("test_active_display_paths", cases, sizeof(cases) / sizeof(*cases), argc, argv);
}
