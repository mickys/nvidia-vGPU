// SPDX-License-Identifier: MIT
#include <assert.h>

[[maybe_unused]] static int collector_main();
#define main collector_main
#include "../src/um/osvgpu_desktop_adapter_identity.cpp"
#undef main

int main()
{
    Snapshot snapshot;
    snapshot.paths.resize(2);
    auto &primary_path = snapshot.paths[0];
    auto &secondary_path = snapshot.paths[1];
    primary_path.sourceInfo.adapterId = {0x6d40, 0};
    primary_path.sourceInfo.id = 4;
    primary_path.targetInfo.adapterId = primary_path.sourceInfo.adapterId;
    primary_path.targetInfo.id = 7;
    secondary_path.sourceInfo.adapterId = {0x6b91, 0};
    secondary_path.sourceInfo.id = 4;
    secondary_path.targetInfo.adapterId = secondary_path.sourceInfo.adapterId;
    secondary_path.targetInfo.id = 7;

    std::vector<IdentifiedPath> rows = {
        {{L"DISPLAY2", L"osvgpu-interface", L"osvgpu-interface", L"monitor2"}, L"PCI\\osvgpu"},
        {{L"DISPLAY1", L"vga-interface", L"vga-interface", L"monitor1"}, L"PCI\\vga"},
    };
    DesktopPrimary primary;
    primary.name = L"DISPLAY2";
    primary.luid = primary_path.sourceInfo.adapterId;
    assert(join_primary(snapshot, rows, primary));

    primary.luid = secondary_path.sourceInfo.adapterId;
    assert(!join_primary(snapshot, rows, primary));
    primary.luid = primary_path.sourceInfo.adapterId;

    const auto saved = rows[0];
    rows[0].instance.clear();
    assert(!join_primary(snapshot, rows, primary));
    rows[0] = saved;
    rows[0].identity.gdi.clear();
    assert(!join_primary(snapshot, rows, primary));
    rows[0] = saved;

    const auto secondary = secondary_path;
    secondary_path = primary_path;
    assert(!join_primary(snapshot, rows, primary));
    secondary_path = secondary;

    rows[1] = rows[0];
    assert(!join_primary(snapshot, rows, primary));
    secondary_path.sourceInfo = primary_path.sourceInfo;
    assert(!join_primary(snapshot, rows, primary));
    secondary_path.targetInfo = primary_path.targetInfo;
    assert(!join_primary(snapshot, rows, primary));

    auto changed = snapshot;
    changed.paths[0].targetInfo.rotation = DISPLAYCONFIG_ROTATION_ROTATE90;
    assert(!same_paths(snapshot, changed));
    wprintf(L"desktop identity fixture passed\n");
}
