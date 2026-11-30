#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract current WDDM callback bodies for the opt-in C6 replay."""
import re,sys
from pathlib import Path
s=Path(sys.argv[1]).read_text()
def emit(name):
    print(re.search(rf'^(?:static )?[^\n]+\bosvgpu_wddm_{name}\([^;{{]*\{{.*?^\}}',s,re.M|re.S)[0])

print("#if OSVGPU_SPIRV_RENDER_PASS_ENABLED")
for name in ("release_resolve_images", "discard_resolves", "pin_resolve_images", "upload_resolve"):
    emit(name)
print("#endif")
for name in ('reserve_resource_handle','release_resource_handle','preempt_event','report_completed_fence','notify_completed_fence','stop_graphics_completion','upload_texture_pool','packet_breadcrumb','head_time','begin_graphics_head','init_completion_kick','kick_graphics_completion','start_graphics_packet','submit_rejected','submit_command',
             'report_graphics_fault','release_d16_head','sample_graphics_completion','graphics_report_overdue','graphics_head_overdue','reconcile_graphics_completion','graphics_completion_timer','completion_kick_dpc','query_fence',
             'query_engine_status','setup_twod_locked','quiesce_scheduled_channel','reset_scheduled_queue',
             'restart_from_timeout','reset_from_timeout','reset_engine'):
    emit(name)
