// SPDX-License-Identifier: MIT
#pragma once
#include <windows.h>
#include <string>
#include <stdio.h>
#include <vector>

struct Snapshot {
    std::vector<DISPLAYCONFIG_PATH_INFO> paths;
    std::vector<DISPLAYCONFIG_MODE_INFO> modes;
};

static bool read_active_paths(Snapshot &snapshot, const wchar_t *phase)
{
    constexpr unsigned max_attempts = 5;
    for (unsigned attempt = 1; attempt <= max_attempts; ++attempt) {
        UINT32 paths = 0, modes = 0;
        LONG status = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes);
        wprintf(L"%ls attempt=%u GetDisplayConfigBufferSizes status=%ld\n",
                phase, attempt, status);
        if (status != ERROR_SUCCESS) return false;

        // Supply valid pointers even when the sizing call reports zero entries.
        snapshot.paths.resize(paths ? paths : 1);
        snapshot.modes.resize(modes ? modes : 1);
        status = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, snapshot.paths.data(),
                                    &modes, snapshot.modes.data(), nullptr);
        wprintf(L"%ls attempt=%u QueryDisplayConfig status=%ld\n", phase, attempt, status);
        if (status == ERROR_INSUFFICIENT_BUFFER) continue;
        if (status != ERROR_SUCCESS) return false;

        snapshot.paths.resize(paths);
        snapshot.modes.resize(modes);
        wprintf(L"%ls paths=%u modes=%u\n", phase, paths, modes);
        return true;
    }
    wprintf(L"%ls retry_limit_reached\n", phase);
    return false;
}

static bool same_luid(LUID a, LUID b)
{
    return a.HighPart == b.HighPart && a.LowPart == b.LowPart;
}

static const DISPLAYCONFIG_SOURCE_MODE *source_mode(
    const Snapshot &snapshot, const DISPLAYCONFIG_PATH_SOURCE_INFO &source)
{
    if (source.modeInfoIdx >= snapshot.modes.size()) return nullptr;
    const auto &mode = snapshot.modes[source.modeInfoIdx];
    if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE ||
        mode.id != source.id || !same_luid(mode.adapterId, source.adapterId)) return nullptr;
    return &mode.sourceMode;
}

static const DISPLAYCONFIG_VIDEO_SIGNAL_INFO *target_signal(
    const Snapshot &snapshot, const DISPLAYCONFIG_PATH_TARGET_INFO &target)
{
    if (target.modeInfoIdx >= snapshot.modes.size()) return nullptr;
    const auto &mode = snapshot.modes[target.modeInfoIdx];
    if (mode.infoType != DISPLAYCONFIG_MODE_INFO_TYPE_TARGET ||
        mode.id != target.id || !same_luid(mode.adapterId, target.adapterId)) return nullptr;
    return &mode.targetMode.targetVideoSignalInfo;
}

static bool same_paths(const Snapshot &a, const Snapshot &b)
{
    if (a.paths.size() != b.paths.size()) return false;
    for (size_t i = 0; i < a.paths.size(); ++i) {
        const auto &x = a.paths[i];
        const auto &y = b.paths[i];
        if (x.flags != y.flags || x.sourceInfo.id != y.sourceInfo.id ||
            !same_luid(x.sourceInfo.adapterId, y.sourceInfo.adapterId) ||
            x.sourceInfo.statusFlags != y.sourceInfo.statusFlags ||
            x.targetInfo.id != y.targetInfo.id ||
            !same_luid(x.targetInfo.adapterId, y.targetInfo.adapterId) ||
            x.targetInfo.statusFlags != y.targetInfo.statusFlags ||
            x.targetInfo.targetAvailable != y.targetInfo.targetAvailable ||
            x.targetInfo.outputTechnology != y.targetInfo.outputTechnology ||
            x.targetInfo.rotation != y.targetInfo.rotation ||
            x.targetInfo.scaling != y.targetInfo.scaling ||
            x.targetInfo.scanLineOrdering != y.targetInfo.scanLineOrdering ||
            x.targetInfo.refreshRate.Numerator != y.targetInfo.refreshRate.Numerator ||
            x.targetInfo.refreshRate.Denominator != y.targetInfo.refreshRate.Denominator) return false;

        const auto *xm = source_mode(a, x.sourceInfo);
        const auto *ym = source_mode(b, y.sourceInfo);
        if ((xm == nullptr) != (ym == nullptr)) return false;
        if (xm && (xm->width != ym->width || xm->height != ym->height ||
                   xm->position.x != ym->position.x || xm->position.y != ym->position.y ||
                   xm->pixelFormat != ym->pixelFormat)) return false;

        const auto *xt = target_signal(a, x.targetInfo);
        const auto *yt = target_signal(b, y.targetInfo);
        if ((xt == nullptr) != (yt == nullptr)) return false;
        if (xt && (xt->pixelRate != yt->pixelRate ||
                   xt->hSyncFreq.Numerator != yt->hSyncFreq.Numerator ||
                   xt->hSyncFreq.Denominator != yt->hSyncFreq.Denominator ||
                   xt->vSyncFreq.Numerator != yt->vSyncFreq.Numerator ||
                   xt->vSyncFreq.Denominator != yt->vSyncFreq.Denominator ||
                   xt->activeSize.cx != yt->activeSize.cx || xt->activeSize.cy != yt->activeSize.cy ||
                   xt->totalSize.cx != yt->totalSize.cx || xt->totalSize.cy != yt->totalSize.cy ||
                   xt->videoStandard != yt->videoStandard ||
                   xt->scanLineOrdering != yt->scanLineOrdering)) return false;
    }
    return true;
}

template <typename Packet>
static LONG device_info(Packet &packet, DISPLAYCONFIG_DEVICE_INFO_TYPE type, LUID adapter, UINT32 id)
{
    packet.header = {type, sizeof(packet), adapter, id};
    return DisplayConfigGetDeviceInfo(&packet.header);
}

struct PathIdentity {
    std::wstring gdi, source_interface, target_interface, monitor;
};

static bool report_adapter(size_t index, const wchar_t *endpoint, LUID adapter,
                           std::wstring &device_interface)
{
    DISPLAYCONFIG_ADAPTER_NAME name = {};
    LONG status = device_info(name, DISPLAYCONFIG_DEVICE_INFO_GET_ADAPTER_NAME, adapter, 0);
    wprintf(L"path[%zu] %ls GET_ADAPTER_NAME status=%ld path=\"%ls\"\n",
            index, endpoint, status, status == ERROR_SUCCESS ? name.adapterDevicePath : L"");
    if (status == ERROR_SUCCESS) device_interface = name.adapterDevicePath;
    return !device_interface.empty();
}

static bool report_path(const Snapshot &snapshot, size_t index, PathIdentity &identity)
{
    const auto &path = snapshot.paths[index];
    const auto &source = path.sourceInfo;
    const auto &target = path.targetInfo;
    wprintf(L"path[%zu] flags=0x%08x source_luid=0x%08lx:0x%08lx source_id=%u "
            L"source_flags=0x%08x target_luid=0x%08lx:0x%08lx target_id=%u "
            L"target_flags=0x%08x target_available=%d output_technology=%u\n",
            index, path.flags, static_cast<unsigned long>(source.adapterId.HighPart),
            source.adapterId.LowPart, source.id, source.statusFlags,
            static_cast<unsigned long>(target.adapterId.HighPart), target.adapterId.LowPart,
            target.id, target.statusFlags, target.targetAvailable,
            static_cast<unsigned>(target.outputTechnology));

    DISPLAYCONFIG_SOURCE_DEVICE_NAME source_name = {};
    LONG source_status = device_info(source_name, DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME,
                                     source.adapterId, source.id);
    wprintf(L"path[%zu] GET_SOURCE_NAME status=%ld gdi=\"%ls\"\n", index,
            source_status, source_status == ERROR_SUCCESS ? source_name.viewGdiDeviceName : L"");

    DISPLAYCONFIG_TARGET_DEVICE_NAME target_name = {};
    LONG target_status = device_info(target_name, DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME,
                                     target.adapterId, target.id);
    wprintf(L"path[%zu] GET_TARGET_NAME status=%ld monitor_path=\"%ls\" friendly_name=\"%ls\"\n",
            index, target_status, target_status == ERROR_SUCCESS ? target_name.monitorDevicePath : L"",
            target_status == ERROR_SUCCESS ? target_name.monitorFriendlyDeviceName : L"");

    const auto *mode = source_mode(snapshot, source);
    if (mode) {
        wprintf(L"path[%zu] source_mode=%ux%u position=%ld,%ld pixel_format=%u\n",
                index, mode->width, mode->height, mode->position.x, mode->position.y,
                static_cast<unsigned>(mode->pixelFormat));
    } else {
        wprintf(L"path[%zu] source_mode=unavailable mode_index=%u\n", index, source.modeInfoIdx);
    }

    if (source_status == ERROR_SUCCESS) identity.gdi = source_name.viewGdiDeviceName;
    if (target_status == ERROR_SUCCESS) identity.monitor = target_name.monitorDevicePath;
    const bool source_adapter = report_adapter(index, L"source", source.adapterId,
                                               identity.source_interface);
    const bool target_adapter = report_adapter(index, L"target", target.adapterId,
                                               identity.target_interface);
    return !identity.gdi.empty() && !identity.monitor.empty() &&
           mode && source_adapter && target_adapter;
}
