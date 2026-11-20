#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract the real stop callbacks and their guest teardown helpers."""

from pathlib import Path
import sys


source = Path(sys.argv[1]).read_text()
start = source.index("#define OSVGPU_WDDM_SUBMIT_QUEUE_SIZE ")
end = source.index("} osvgpu_wddm_adapter;", start)
print(source[start:end + len("} osvgpu_wddm_adapter;")])

for signature in (
    "static void osvgpu_wddm_free_unpublished(",
    "static void osvgpu_wddm_unmap_bar(",
    "static VOID osvgpu_wddm_wait_graphics_snapshot_workers(",
    "static VOID osvgpu_wddm_stop_vsync(",
    "static VOID osvgpu_wddm_stop_graphics_completion(",
    "static void osvgpu_wddm_record_teardown_status(",
    "static NTSTATUS NTAPI osvgpu_wddm_stop_device(",
    "static NTSTATUS NTAPI osvgpu_wddm_remove_device(",
    "static NTSTATUS APIENTRY osvgpu_wddm_stop_and_release_post_display(",
    "static NTSTATUS APIENTRY osvgpu_wddm_system_display_enable(",
):
    start = source.index(signature)
    print(source[start:source.index("\n}", start) + 2])
