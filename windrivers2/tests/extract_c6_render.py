#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract current WDDM callback bodies for the opt-in C6 replay."""
from pathlib import Path
import re
import sys

source = Path(sys.argv[1]).read_text()
# The steps a poisoning outside rpc_exchange is recorded with (card #230).
start = source.index("enum {\n    OSVGPU_RPC_FAILED_DESCRIPTOR")
print(source[start:source.index("\n};", start) + 3])
# Keep the production compute-channel lifecycle and its dynamic mapping helpers
# in the controlled WDDM fixture so its RPC trace exercises the real encoders.
for name in (
    "osvgpu_wddm_alloc_system_page",
    "osvgpu_wddm_map_dynamic_system_page",
    "osvgpu_wddm_compute_handle",
    "osvgpu_wddm_free_rm_object",
    "osvgpu_wddm_map_compute_alias",
    "osvgpu_wddm_setup_compute_state",
    "osvgpu_wddm_setup_compute_channel",
    "osvgpu_wddm_setup_capture_channel",
    "osvgpu_wddm_drain_capture_probe",
    "osvgpu_wddm_probe_capture_channel",
    "osvgpu_wddm_setup_isolated_channel",
    "osvgpu_wddm_setup_process_compute",
    "osvgpu_wddm_get_compute_alias",
):
    match = re.search(r"^static [^\n]*\b" + name + r"\([^;]+?\n\{", source, re.M)
    if not match:
        raise SystemExit(f"missing production callback {name}")
    if name == "osvgpu_wddm_setup_compute_state":
        # As in wddm.c, the mapping layer's host side comes ahead of the
        # channel setup.
        print("#if OSVGPU_INTERNAL_GPUMMU")
        print("#ifndef OSVGPU_APERTURE_SEGMENT_ID")
        print(re.search(r"^#define OSVGPU_APERTURE_SEGMENT_ID [^\n]+$",
                        source, re.M)[0])
        print("#endif")
        print('#include "osvgpu_wddm_gpuva_host.inc"')
        print("#endif")
    if name in ("osvgpu_wddm_setup_capture_channel", "osvgpu_wddm_drain_capture_probe",
                "osvgpu_wddm_probe_capture_channel"):
        print("#if OSVGPU_INTERNAL_SCREEN_CAPTURE")
    print(source[match.start():source.index("\n}", match.end()) + 2])
    if name in ("osvgpu_wddm_setup_capture_channel", "osvgpu_wddm_drain_capture_probe",
                "osvgpu_wddm_probe_capture_channel"):
        print("#endif")

print("#if OSVGPU_INTERNAL_SCREEN_CAPTURE && OSVGPU_INTERNAL_CAPTURE_SETUP_PROBE")
match = re.search(r"^static NTSTATUS osvgpu_wddm_capture_setup_escape\([^;]+?\n\{",
                  source, re.M)
print(source[match.start():source.index("\n}", match.end()) + 2])
print("#endif")

match = re.search(r"^static NTSTATUS osvgpu_wddm_setup_virtual_channel\([^;]+?\n\{",
                  source, re.M)
if not match:
    raise SystemExit("missing production callback osvgpu_wddm_setup_virtual_channel")
print("#if OSVGPU_INTERNAL_GPUMMU")
# The copy consumer comes ahead of it, as in wddm.c (card #264).
copy = re.search(r"^enum \{\n    OSVGPU_VIRTUAL_COPY_NONE = 0,.*?^static NTSTATUS osvgpu_wddm_bind_virtual_copy\([^;]+?\n\{",
                 source, re.M | re.S)
if not copy:
    raise SystemExit("missing production callback osvgpu_wddm_bind_virtual_copy")
print(source[copy.start():source.index("\n}", copy.end()) + 2])
print(source[match.start():source.index("\n}", match.end()) + 2])
print("#endif")
for name in (
    "osvgpu_wddm_twod_surface", "osvgpu_wddm_copy_surface", "osvgpu_wddm_byte_copy_surface", "osvgpu_wddm_bgrx_destination", "osvgpu_wddm_level_surface", "osvgpu_wddm_linear_level_source", "osvgpu_wddm_describe_allocation", "osvgpu_wddm_rg32_render_slice",
    "osvgpu_wddm_render_clear_only", "osvgpu_wddm_emit_draw",
    "osvgpu_wddm_draw_write_access", "osvgpu_wddm_mrt_write_access",
    "osvgpu_wddm_draw_render_slice",
    "osvgpu_wddm_tessellation_program_from_command", "osvgpu_wddm_encode_tessellation",
    "osvgpu_wddm_render_draw",
    "osvgpu_wddm_bc1_draw_allocation", "osvgpu_wddm_bc3_srgb_draw_allowed", "osvgpu_wddm_render_textured_private",
    "osvgpu_wddm_render_textured_draw", "osvgpu_wddm_render_spirv",
    "osvgpu_wddm_render_timestamp", "osvgpu_wddm_render_counted_draw",
    "osvgpu_wddm_buffer_view", "osvgpu_wddm_copy_optimal_view", "osvgpu_wddm_render_copy",
    "osvgpu_wddm_d16_mapped", "osvgpu_wddm_d16_check_alias", "osvgpu_wddm_render_d16",
    "osvgpu_wddm_render_rect_fill",
    "osvgpu_wddm_render_compute_prepare",
    "osvgpu_wddm_render_compute_general",
    "osvgpu_wddm_render_resolve",
    "osvgpu_wddm_render_clear",
    "osvgpu_wddm_patch_dma_buffer",
):
    match = re.search(r"^static [^\n]*\b" + name + r"\([^;]+?\n\{", source, re.M)
    if not match:
        assert name in ("osvgpu_wddm_rg32_render_slice", "osvgpu_wddm_draw_render_slice")
        continue
    gate = {
        "osvgpu_wddm_tessellation_program_from_command": "OSVGPU_INTERNAL_TESSELLATION_DRAW",
        "osvgpu_wddm_encode_tessellation": "OSVGPU_INTERNAL_TESSELLATION_DRAW",
        "osvgpu_wddm_render_spirv": "OSVGPU_INTERNAL_SPIRV_SUBMIT",
        "osvgpu_wddm_render_timestamp": "OSVGPU_TIMESTAMP_PACKET_ENABLED",
        "osvgpu_wddm_render_counted_draw": "OSVGPU_INTERNAL_D3D9_HAL",
        "osvgpu_wddm_linear_level_source": "OSVGPU_INTERNAL_D3D9_HAL",
        "osvgpu_wddm_render_resolve": "OSVGPU_SPIRV_RENDER_PASS_ENABLED",
    }.get(name)
    if gate:
        print(f"#if {gate}")
    if name == "osvgpu_wddm_render_spirv":
        # Since the sampled path, the render entry allocates its scratch and
        # calls the worker; both come before it in wddm.c.
        limit = re.search(r"^#define OSVGPU_WDDM_ALLOCATION_LIST_SIZE [^\n]+$", source, re.M)
        if not limit:
            raise SystemExit("missing OSVGPU_WDDM_ALLOCATION_LIST_SIZE")
        print("#ifndef OSVGPU_WDDM_ALLOCATION_LIST_SIZE")
        print(limit.group(0))
        print("#endif")
        start = source.index("struct osvgpu_wddm_spirv_render_scratch {")
        print(source[start:source.index("\n};", start) + 3])
        helper = re.search(r"^static NTSTATUS osvgpu_wddm_render_spirv_with\([^;]+?\n\{", source, re.M)
        if not helper:
            raise SystemExit("missing production callback osvgpu_wddm_render_spirv_with")
        print(source[helper.start():source.index("\n}", helper.end()) + 2])
    print(source[match.start():source.index("\n}", match.end()) + 2])
    if gate:
        print("#endif")

print("#if OSVGPU_INTERNAL_PROCESS_COMPUTE && OSVGPU_INTERNAL_SPIRV_COMPUTE")
match = re.search(r"^static NTSTATUS osvgpu_wddm_bind_compute_process\([^;]+?\n\{", source, re.M)
print(source[match.start():source.index("\n}", match.end()) + 2])
print("#endif")

print("#if OSVGPU_INTERNAL_GPUMMU")
match = re.search(r"^static NTSTATUS osvgpu_wddm_bind_process_copy\([^;]+?\n\{", source, re.M)
if not match:
    raise SystemExit("missing production callback osvgpu_wddm_bind_process_copy")
print(source[match.start():source.index("\n}", match.end()) + 2])
print("#endif")

# Compile the production private-query branch without unrelated WDDM queries.
query_start = source.index("    if (query->Type == DXGKQAITYPE_UMDRIVERPRIVATE)")
query_end = source.index("\n    }", query_start) + len("\n    }")
print("static NTSTATUS c6_query_private(const DXGKARG_QUERYADAPTERINFO *query)")
print("{\n    const ULONG qai_sequence = 0;")
print(source[query_start:query_end])
print("    return STATUS_NOT_SUPPORTED;\n}")
