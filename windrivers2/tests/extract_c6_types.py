#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract current WDDM callback bodies for the opt-in C6 replay."""
import re,sys
from pathlib import Path
s=Path(sys.argv[1]).read_text()
import sys
print(re.search(r'^typedef enum osvgpu_wddm_completion_state .*?^} osvgpu_wddm_completion_state;',s,re.M|re.S)[0])
print('typedef struct osvgpu_wddm_context osvgpu_wddm_context;')
print('typedef struct osvgpu_wddm_resource osvgpu_wddm_resource;')
for name in ('ALLOCATION_MAGIC','CONTEXT_TAG'):
    print(re.search(rf'^#define OSVGPU_WDDM_{name} .+$',s,re.M)[0])
for name in ('SUBMIT_QUEUE_SIZE','DEVICE_MAGIC','CONTEXT_MAGIC','DMA_PRIVATE_MAGIC'):
    print(re.search(rf'^#define OSVGPU_WDDM_{name} .+$',s,re.M)[0])
print(re.search(r'^typedef struct osvgpu_wddm_allocation \{.*?^\} osvgpu_wddm_allocation;',s,re.M|re.S)[0])
for name in ('submit_packet','dma_private','device','context','fault_report','completion_markers','fence_report_context'):
    print(re.search(rf'^typedef struct osvgpu_wddm_{name} \{{.*?^\}} osvgpu_wddm_{name};',s,re.M|re.S)[0])
