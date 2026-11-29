#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract current WDDM callback bodies for the opt-in C6 replay."""
import re
import sys
from pathlib import Path

s = Path(sys.argv[1]).read_text()
# Keep the recorder and adapter state in sync with the extracted callbacks.
print(s[s.index("#define OSVGPU_PREEMPT_RECORDS "):s.index("#define OSVGPU_WDDM_DEVICE_TAG ")])
start = s.index("#define OSVGPU_WDDM_SUBMIT_QUEUE_SIZE ")
end = s.index("} osvgpu_wddm_adapter;", start) + len("} osvgpu_wddm_adapter;")
print(s[start:end])
print("typedef struct osvgpu_wddm_context osvgpu_wddm_context;")
print("typedef struct osvgpu_wddm_resource osvgpu_wddm_resource;")
for name in ("ALLOCATION_MAGIC", "CONTEXT_TAG", "PROCESS_TAG", "PROCESS_MAGIC", "DEVICE_MAGIC", "CONTEXT_MAGIC", "DMA_PRIVATE_MAGIC", "BUFFER_COPY_KIND"):
    print(re.search(rf"^#define OSVGPU_WDDM_{name} .+$", s, re.M)[0])
for name in ("process", "allocation", "compute_general_dma", "dma_private", "device", "context", "fault_report",
             "completion_markers", "fence_report_context"):
    print(re.search(rf"^typedef struct osvgpu_wddm_{name} \{{.*?^\}} osvgpu_wddm_{name};", s, re.M | re.S)[0])

start = s.index("#define OSVGPU_COMPUTE_BINDING_SEALED ")
print(s[start:s.index("typedef struct osvgpu_wddm_context {", start)])
