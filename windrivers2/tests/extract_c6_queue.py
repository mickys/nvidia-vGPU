#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Extract current WDDM callback bodies for the opt-in C6 replay."""
import re,sys
from pathlib import Path
s=Path(sys.argv[1]).read_text()
def emit(name):
    print(re.search(rf'^(?:static )?[^\n]+\bosvgpu_wddm_{name}\([^;{{]*\{{.*?^\}}',s,re.M|re.S)[0])

# What a free of a GPU address asks before it waits (cards #201 and #215); the
# completion path below writes the number a held virtual packet gets.
print('#if OSVGPU_INTERNAL_GPUMMU')
print(re.search(r'^#define OSVGPU_WDDM_DMA_EPOCH_NEVER_STARTED [^\n]+$', s, re.M)[0])
emit('dma_may_be_queued')
# The wait itself, for the cases that run it on a held queue (card #272).
print(re.search(r'^#define OSVGPU_VA_DRAIN_BOUND_100NS [^\n]+$', s, re.M)[0])
emit('drain_va_users')
print('#endif')
print("#if OSVGPU_SPIRV_RENDER_PASS_ENABLED")
for name in ("release_resolve_images", "discard_resolves", "pin_resolve_images", "upload_resolve"):
    emit(name)
print("#endif")
for name in ('reserve_resource_handle','release_resource_handle','preempt_event','report_completed_fence','notify_completed_fence','stop_graphics_completion','upload_texture_pool','packet_breadcrumb','head_time','begin_graphics_head','init_completion_kick','kick_graphics_completion','start_graphics_packet','submit_rejected','submit_command',
             'report_graphics_fault','release_d16_head','sample_graphics_completion','graphics_report_overdue','graphics_head_overdue','reconcile_graphics_completion','graphics_completion_timer','completion_kick_dpc','query_fence',
             'query_engine_status','setup_twod_locked','quiesce_scheduled_channel','reset_scheduled_queue',
             'restart_from_timeout','reset_from_timeout','reset_engine'):
    if name == 'start_graphics_packet':
        # As in wddm.c, virtual submission comes ahead of the packet start.
        print('#if OSVGPU_INTERNAL_GPUMMU')
        print('#include "osvgpu_wddm_virtual.inc"')
        print('#endif')
    emit(name)

# The process, context and channel lifecycle that virtual submission needs.
print('#if OSVGPU_INTERNAL_GPUMMU')
for name in ('PATCH_LIST_SIZE', 'ALLOCATION_LIST_SIZE'):
    print(f'#ifndef OSVGPU_WDDM_{name}')
    print(re.search(rf'^#define OSVGPU_WDDM_{name} [^\n]+$', s, re.M)[0])
    print('#endif')
print('static NTSTATUS osvgpu_wddm_destroy_virtual_channel(osvgpu_wddm_process *process);')
print('static NTSTATUS osvgpu_wddm_destroy_process_compute(osvgpu_wddm_process *process);')
# Card #175's test-only probe, which open_virtual_context calls.
print('#if OSVGPU_INTERNAL_GPUVA_OVERLAP_PROBE')
print('#include "osvgpu_wddm_gpuva_overlap.inc"')
print('#endif')
for name in ('destroy_channel', 'destroy_process_compute', 'destroy_virtual_channel',
             'release_process', 'open_virtual_context', 'create_context',
             'destroy_context', 'create_process', 'destroy_process'):
    # The definition, not a forward declaration.
    print(re.search(rf'^static [^;{{}}]*?\bosvgpu_wddm_{name}\([^;{{]*\)\n\{{.*?^\}}', s, re.M | re.S)[0])
print('#endif')
