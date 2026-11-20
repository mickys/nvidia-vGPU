// SPDX-License-Identifier: MIT
#include "osvgpu_active_display_paths.h"

int main()
{
    Snapshot captured, confirmed;
    if (!read_active_paths(captured, L"capture")) {
        wprintf(L"evidence=capture_failed\n");
        return 1;
    }

    bool complete = !captured.paths.empty();
    for (size_t i = 0; i < captured.paths.size(); ++i) {
        PathIdentity identity;
        if (!report_path(captured, i, identity)) complete = false;
    }

    if (!read_active_paths(confirmed, L"confirm")) {
        wprintf(L"evidence=confirmation_failed\n");
        return 1;
    }
    if (!same_paths(captured, confirmed)) {
        wprintf(L"evidence=topology_changed\n");
        return 1;
    }

    wprintf(L"evidence=%ls\n", complete ? L"complete" : L"incomplete");
    return complete ? 0 : 1;
}
