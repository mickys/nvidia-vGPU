#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract the real stop callbacks and synthetic vblank callbacks."""

from pathlib import Path
import sys


source = Path(sys.argv[1]).read_text()
start = source.index("#define OSVGPU_PREEMPT_RECORDS ")
print(source[start:source.index("enum { OSVGPU_PRE_ACCEPT", start)])
start = source.index("#define OSVGPU_VSYNC_PERIOD_100NS ")
modes = Path(sys.argv[1]).with_name("osvgpu_wddm_modes.inc").read_text()
print(source[start:source.index("#define OSVGPU_DXGK_DRIVERCAPS", start)].replace(
    '#include "osvgpu_wddm_modes.inc"', modes))
start = source.index("#define OSVGPU_WDDM_ALLOCATION_MAGIC ")
print(source[start:source.index("\n", start)])
start = source.index("#define OSVGPU_APERTURE_SEGMENT_ID ")
print(source[start:source.index("\n", start)])
start = source.index("#define OSVGPU_APERTURE_SIZE ")
print(source[start:source.index("\n", start)])
start = source.index("#define OSVGPU_APERTURE_BASE ")
print(source[start:source.index("\n", start)])
start = source.index("#define OSVGPU_WDDM_SUBMIT_QUEUE_SIZE ")
end = source.index("} osvgpu_wddm_adapter;", start)
# The fixture includes both headers itself, ahead of this text.
print(source[start:end + len("} osvgpu_wddm_adapter;")].replace(
    '#include "osvgpu_wddm_primary.inc"', "").replace(
    '#include "osvgpu_wddm_post.inc"', "").replace(
    '#include "osvgpu_wddm_va_history.inc"', ""))
for name in ("PERIOD_100NS", "CACHED_PERIOD_100NS", "MIN_WAIT_100NS",
             "IDLE_TICKS", "STATIC_TICKS"):
    start = source.index(f"#define OSVGPU_WDDM_POST_{name} ")
    print(source[start:source.index("\n", start)])
start = source.index("#define OSVGPU_WDDM_ALLOCATION_TAG ")
print(source[start:source.index("\n", start)])
print("static NTSTATUS osvgpu_wddm_preempt_export(osvgpu_wddm_adapter *, PCWSTR);")

print("typedef struct osvgpu_wddm_process osvgpu_wddm_process;")
start = source.index("typedef struct osvgpu_wddm_resource {")
print(source[start:source.index("typedef struct osvgpu_wddm_allocation {", start)])
start = source.index("typedef struct osvgpu_wddm_allocation {")
end = source.index("} osvgpu_wddm_allocation;", start)
print(source[start:end + len("} osvgpu_wddm_allocation;")])

start = source.index("typedef struct osvgpu_wddm_source_address_event {")
end = source.index("static NTSTATUS APIENTRY osvgpu_wddm_set_vidpn_source_address(", start)
print(source[start:end])

print("#if OSVGPU_SPIRV_RENDER_PASS_ENABLED")
for name in ("release_resolve_images", "discard_resolves"):
    start = source.index(f"static VOID osvgpu_wddm_{name}(")
    print(source[start:source.index("\n}", start) + 2])
print("#endif")

capture_drain = "static void osvgpu_wddm_drain_capture_probe("
if capture_drain in source:
    start = source.index(capture_drain)
    print("#if OSVGPU_INTERNAL_SCREEN_CAPTURE")
    print(source[start:source.index("\n}", start) + 2])
    print("#endif")
adopt_release = "static void osvgpu_wddm_release_adopt_session_pages("
if adopt_release in source:
    start = source.index(adopt_release)
    print("#if OSVGPU_INTERNAL_SAME_BOOT_ADOPT")
    print(source[start:source.index("\n}", start) + 2])
    print("#endif")
for signature in (
    "static const osvgpu_wddm_display_mode *osvgpu_wddm_preferred_mode(",
    "static ULONGLONG osvgpu_wddm_edid_pixel_rate(",
    "static BOOLEAN osvgpu_wddm_report_vsync(",
    "static VOID osvgpu_wddm_arm_vsync(",
    "static VOID osvgpu_wddm_vsync_timer(",
    "static VOID osvgpu_wddm_record_vsync(",
    "static NTSTATUS APIENTRY osvgpu_wddm_get_scanline(",
    "static NTSTATUS APIENTRY osvgpu_wddm_control_interrupt(",
    "static NTSTATUS APIENTRY osvgpu_wddm_set_vidpn_source_address(",
    "static NTSTATUS APIENTRY osvgpu_wddm_commit_vidpn(",
    "static NTSTATUS APIENTRY osvgpu_wddm_set_vidpn_source_visibility(",
    "static VOID osvgpu_wddm_fill_edid(",
    "static NTSTATUS APIENTRY osvgpu_wddm_query_device_descriptor(",
    "static NTSTATUS osvgpu_wddm_pinned_sizes(",
    "static BOOLEAN osvgpu_wddm_mode_fits(",
    "static NTSTATUS APIENTRY osvgpu_wddm_is_supported_vidpn(",
    "static NTSTATUS APIENTRY osvgpu_wddm_enum_vidpn_cofunc_modality(",
    "static NTSTATUS APIENTRY osvgpu_wddm_recommend_monitor_modes(",
    "static void osvgpu_wddm_free_unpublished(",
    "static void osvgpu_wddm_unmap_bar(",
    "static VOID osvgpu_wddm_wait_graphics_snapshot_workers(",
    "static VOID osvgpu_wddm_stop_vsync(",
    "static BOOLEAN osvgpu_wddm_post_readable(",
    "static BOOLEAN osvgpu_wddm_post_refresh(",
    "static VOID osvgpu_wddm_post_drop(",
    "static VOID osvgpu_wddm_post_record(",
    "static VOID osvgpu_wddm_post_thread(",
    "static VOID osvgpu_wddm_post_stop_copy(",
    "static BOOLEAN osvgpu_wddm_post_in_ram(",
    "static PUCHAR osvgpu_wddm_post_kept_view(",
    "static PVOID osvgpu_wddm_post_map_firmware(",
    "static PVOID osvgpu_wddm_post_contiguous(",
    "static BOOLEAN osvgpu_wddm_post_resize(",
    "static VOID osvgpu_wddm_post_withdraw_view(",
    "static VOID osvgpu_wddm_post_restore(",
    "static VOID osvgpu_wddm_post_resume(",
    "static VOID osvgpu_wddm_post_stop(",
    "static VOID osvgpu_wddm_post_start(",
    "static void osvgpu_wddm_open_source_identity(",
    "static void osvgpu_wddm_open_graphics_admission(",
    "static VOID osvgpu_wddm_stop_graphics_completion(",
    "static void osvgpu_wddm_record_teardown_status(",
    "static ULONG osvgpu_wddm_release_private_backing(",
    "static VOID osvgpu_wddm_release_private_backings(",
    "static NTSTATUS osvgpu_wddm_mark_allocations_destroying(",
    "static NTSTATUS NTAPI osvgpu_wddm_stop_device(",
    "static NTSTATUS NTAPI osvgpu_wddm_remove_device(",
    "static void osvgpu_wddm_record_restart_callback(",
    "static NTSTATUS APIENTRY osvgpu_wddm_set_power_state(",
    "static NTSTATUS APIENTRY osvgpu_wddm_stop_and_release_post_display(",
    "static NTSTATUS APIENTRY osvgpu_wddm_system_display_enable(",
    "static VOID APIENTRY osvgpu_wddm_system_display_write(",
):
    if signature in ("static VOID osvgpu_wddm_arm_vsync(",
                     "static VOID osvgpu_wddm_post_withdraw_view(") and \
            signature not in source:
        continue  # Allow the same fixture to run against the prior candidate.
    start = source.index(signature)
    # Skip forward declarations: a definition reaches "{" before ";".
    while source.index(";", start) < source.index("{", start):
        start = source.index(signature, start + 1)
    print(source[start:source.index("\n}", start) + 2])
