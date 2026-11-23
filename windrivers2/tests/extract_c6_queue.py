#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract current WDDM callback bodies for the opt-in C6 replay."""
import re,sys
from pathlib import Path
s=Path(sys.argv[1]).read_text()
for name in ('preempt_event','report_completed_fence','notify_completed_fence','stop_graphics_completion','upload_texture_pool','packet_breadcrumb','start_graphics_packet','submit_rejected','submit_command',
             'report_graphics_fault','sample_graphics_completion','graphics_completion_timer'):
    print(re.search(rf'^(?:static )?[^\n]+\bosvgpu_wddm_{name}\([^;{{]*\{{.*?^\}}',s,re.M|re.S)[0])
