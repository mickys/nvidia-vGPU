#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract real miniport callback bodies for the offline WDK fixture."""

import re
import sys
from pathlib import Path

source = Path(sys.argv[1]).read_text()
for name in (
    "OSVGPU_WDDM_ALLOCATION_TAG", "OSVGPU_WDDM_RESOURCE_TAG",
    "OSVGPU_WDDM_ALLOCATION_MAGIC", "OSVGPU_WDDM_RESOURCE_MAGIC",
    "OSVGPU_WDDM_CONTEXT_MAGIC", "OSVGPU_WDDM_DEVICE_MAGIC",
    "OSVGPU_WDDM_DMA_PRIVATE_MAGIC", "OSVGPU_WDDM_MAX_ALLOC_PAGES",
    "OSVGPU_WDDM_D16_KIND", "OSVGPU_WDDM_D16_PATCH_ID",
    "OSVGPU_APERTURE_SEGMENT_ID", "OSVGPU_APERTURE_BASE", "OSVGPU_APERTURE_SIZE",
    "OSVGPU_APERTURE_PAGE_COUNT", "OSVGPU_DXGK_DRIVERCAPS_WDDM1_2_BYTES",
    "OSVGPU_WDDM_SUBMIT_QUEUE_SIZE", "OSVGPU_VA_DRAIN_BOUND_100NS",
):
    print(re.search(rf"^#define {name} .+$", source, re.M)[0])
print(re.search(r"^typedef enum osvgpu_wddm_completion_state \{.*?^\} osvgpu_wddm_completion_state;",
                source, re.M | re.S)[0])
print(re.search(r"^typedef struct osvgpu_wddm_d16_batch \{.*?^\} osvgpu_wddm_d16_batch;",
                source, re.M | re.S)[0])
print(re.search(r"^enum osvgpu_wddm_allocation_operation \{.*?^\};", source, re.M | re.S)[0])
for name in ("compute_channel", "process", "device", "context", "resource", "allocation", "compute_general_dma", "dma_private",
             "present_operand", "present_event", "allocation_event", "present_rejection",
             "source_address_event", "source_identity_event"):
    print(re.search(
        rf"^typedef struct osvgpu_wddm_{name} \{{.*?^\}} osvgpu_wddm_{name};",
        source, re.M | re.S,
    )[0])
start = source.index("#define OSVGPU_COMPUTE_BINDING_SEALED ")
print(source[start:source.index("typedef struct osvgpu_wddm_context {", start)])
print(re.search(r"^typedef .* osvgpu_wddm_primary_desc;$", source, re.M)[0])
print(re.search(r"^static const GUID osvgpu_wddm_present_event_guid\s*=\s*[^;]+;", source, re.M)[0])
print(re.search(r"^static const GUID osvgpu_wddm_allocation_event_guid\s*=\s*[^;]+;", source, re.M)[0])
print(re.search(r"^static const GUID osvgpu_wddm_present_rejection_guid\s*=\s*[^;]+;", source, re.M)[0])
print(re.search(r"^static const GUID osvgpu_wddm_source_address_event_guid\s*=\s*[^;]+;", source, re.M)[0])
print(re.search(r"^static const GUID osvgpu_wddm_source_identity_event_guid\s*=\s*[^;]+;", source, re.M)[0])
print(re.search(r"^static const DEVPROPKEY osvgpu_instance_key = .*?^};", source, re.M | re.S)[0])
print(re.search(r"^enum osvgpu_wddm_present_rejection_reason \{.*?^\};", source, re.M | re.S)[0])
route_layout_start = source.index("/* Versioned Present route rejection event.")
route_layout_end = source.index("/* Present generates GPU 2D DMA.", route_layout_start)
print(source[route_layout_start:route_layout_end])
start = source.find("#if OSVGPU_EXPERIMENTAL_CLEAR_REFERENCE\n#define")
if start >= 0:
    print(source[start:source.index("\n#endif", start) + len("\n#endif")])
# Exercise the real backing retirement for the isolated ownership cases.
for name in ("free_rm_object", "drop_compute_alias", "va_event",
             "export_va_free_queued", "free_gpu_backing",
             "note_dma_use", "track_dma_begin", "track_dma",
             "dma_may_be_queued", "va_tags_write", "va_tags_save", "va_tags_note",
             "drain_va_users",
             "export_va_history", "graphics_timeout_worker"):
    fn = re.search(
        rf"^static [^\n]*\bosvgpu_wddm_{name}\([^;{{]*\{{.*?^\}}",
        source, re.M | re.S,
    )[0]
    if name == "free_gpu_backing":
        fn = fn.replace("osvgpu_wddm_free_gpu_backing", "test_isolated_free_gpu_backing")
    # These exist only with their switch (card #255).
    if name.startswith("va_tags_"):
        fn = f"#if OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG\n{fn}\n#endif"
    print(fn)
for name in (
    "query_adapter_info", "get_standard_allocation_driver_data", "release_allocation_backing",
    "begin_allocation_trace", "emit_allocation_trace",
    "create_allocation_impl", "create_allocation",
    "detach_compute_owner", "post_drop", "mark_allocations_destroying", "destroy_allocation", "open_allocation",
    "close_allocation", "twod_surface", "copy_surface", "present_source", "control_etw_logging", "present_rect_valid",
    "present_describe", "present_kind", "present_covers", "present_frame",
    "present_mmio_flip", "present",
    "tracked_adapter", "render_tracked", "present_tracked",
    "bc1_draw_allocation", "bc3_srgb_draw_allowed", "patch_dma_buffer", "cache_source_identity", "open_source_identity", "set_vidpn_source_address", "system_display_write", "report_vsync",
):
    print(re.search(
        rf"^static [^\n]*\bosvgpu_wddm_{name}\([^;{{]*\{{.*?^\}}",
        source, re.M | re.S,
    )[0])
