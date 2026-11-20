// SPDX-License-Identifier: MIT
#include <windows.h>
#include <assert.h>
#include <string.h>
#include <wchar.h>

LONG fixture_buffer_sizes(UINT32, UINT32 *, UINT32 *);
LONG fixture_query(UINT32, UINT32 *, DISPLAYCONFIG_PATH_INFO *, UINT32 *,
                   DISPLAYCONFIG_MODE_INFO *, DISPLAYCONFIG_TOPOLOGY_ID *);
LONG fixture_device_info(DISPLAYCONFIG_DEVICE_INFO_HEADER *);

#define GetDisplayConfigBufferSizes fixture_buffer_sizes
#define QueryDisplayConfig fixture_query
#define DisplayConfigGetDeviceInfo fixture_device_info
#define main probe_main
#include "../src/um/osvgpu_active_display_paths.cpp"
#undef main

static const char *scenario;
static unsigned size_calls, query_calls, lookup_calls;
static const LUID source_luid = {0x1234, -2};
static const LUID target_luid = {0x5678, 3};

static bool is(const char *name)
{
    return strcmp(scenario, name) == 0;
}

LONG fixture_buffer_sizes(UINT32 flags, UINT32 *paths, UINT32 *modes)
{
    assert(flags == QDC_ONLY_ACTIVE_PATHS);
    ++size_calls;
    if (is("size_error")) return ERROR_ACCESS_DENIED;
    *paths = *modes = is("empty") ? 0 : 1;
    return ERROR_SUCCESS;
}

LONG fixture_query(UINT32 flags, UINT32 *paths, DISPLAYCONFIG_PATH_INFO *path,
                   UINT32 *modes, DISPLAYCONFIG_MODE_INFO *mode,
                   DISPLAYCONFIG_TOPOLOGY_ID *topology)
{
    assert(flags == QDC_ONLY_ACTIVE_PATHS && !topology);
    assert(size_calls == ++query_calls);
    if (is("retry_limit") || (is("retry") && query_calls == 1))
        return ERROR_INSUFFICIENT_BUFFER;
    if (is("confirm_error") && query_calls == 2) return ERROR_GEN_FAILURE;
    if (is("empty")) {
        assert(!*paths && !*modes && path && mode);
        return ERROR_SUCCESS;
    }
    assert(*paths == 1 && *modes == 1);
    *path = {};
    *mode = {};
    path->flags = DISPLAYCONFIG_PATH_ACTIVE;
    path->sourceInfo.adapterId = source_luid;
    path->sourceInfo.id = 4;
    path->sourceInfo.statusFlags = DISPLAYCONFIG_SOURCE_IN_USE;
    path->targetInfo.adapterId = target_luid;
    path->targetInfo.id = is("changed") && query_calls == 2 ? 8 : 7;
    path->targetInfo.targetAvailable = TRUE;
    path->targetInfo.outputTechnology = DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    mode->adapterId = source_luid;
    mode->id = is("wrong_mode") ? 9 : 4;
    mode->infoType = DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE;
    mode->sourceMode.width = 800;
    mode->sourceMode.height = 600;
    mode->sourceMode.position.x = is("mode_changed") && query_calls == 2 ? 0 : -800;
    return ERROR_SUCCESS;
}

LONG fixture_device_info(DISPLAYCONFIG_DEVICE_INFO_HEADER *header)
{
    ++lookup_calls;
    assert(query_calls == (is("retry") ? 2u : 1u));
    switch (header->type) {
    case DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME:
        assert(header->size == sizeof(DISPLAYCONFIG_SOURCE_DEVICE_NAME));
        assert(header->id == 4 && same_luid(header->adapterId, source_luid));
        wcscpy(reinterpret_cast<DISPLAYCONFIG_SOURCE_DEVICE_NAME *>(header)->viewGdiDeviceName,
               L"\\\\.\\DISPLAY2");
        return is("lookup_error") ? ERROR_NOT_FOUND : ERROR_SUCCESS;
    case DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME:
        assert(header->size == sizeof(DISPLAYCONFIG_TARGET_DEVICE_NAME));
        assert(header->id == 7 && same_luid(header->adapterId, target_luid));
        if (!is("empty_target")) {
            wcscpy(reinterpret_cast<DISPLAYCONFIG_TARGET_DEVICE_NAME *>(header)->monitorDevicePath,
                   L"fixture-monitor");
        }
        return ERROR_SUCCESS;
    case DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME: {
        assert(header->size == sizeof(DISPLAYCONFIG_ADAPTER_NAME) && header->id == 0);
        const bool source = same_luid(header->adapterId, source_luid);
        assert(source || same_luid(header->adapterId, target_luid));
        if (!source && is("adapter_error")) return ERROR_NOT_FOUND;
        wcscpy(reinterpret_cast<DISPLAYCONFIG_ADAPTER_NAME *>(header)->adapterDevicePath,
               source ? L"fixture-source-adapter" : L"fixture-target-adapter");
        return ERROR_SUCCESS;
    }
    default:
        assert(false);
        return ERROR_INVALID_PARAMETER;
    }
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    scenario = argv[1];
    int result = probe_main();
    assert(lookup_calls == (is("size_error") || is("retry_limit") || is("empty") ? 0u : 4u));
    return result;
}
