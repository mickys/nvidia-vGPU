# WDDM scheduler rendering on G04

Candidate `.222` routes D3D10 ClearRenderTargetView through RenderCb with a
bounded command and one allocation marked for writing. The kernel generates
an NV9097 clear stream using its own allocation GPU VA, and SubmitCommand
publishes that stream to the graphics channel. Staging readback locks the
source through the runtime before CPU access.

The first `.222` probe passed all 2048 RGBA8 pixels (`0xff0000ff`). Selected
Render/fence registry values were removed and their absence verified before
the run. New evidence recorded RenderCb success, Render entry 1, reject stage
0, 440 DMA bytes, completed/pending fence 1, submit status 0, completion
success count 1, and successful fence notification. Unlike `.217`/`.218`,
this result establishes scheduler-driven GPU work for that operation.
Evidence is local in `notes/evidence/wddm-20261116/g04-222/`.

A separate sequence test queues two clears before each staging copy/map,
alternating final red/green over 32 frames. `.222` passed 11 complete frames,
then bugchecked 0x119/2 with status `0x80000011` (STATUS_DEVICE_BUSY).
The miniport returned this status when its single-flight gate was already
set. Microsoft documents that an error return from SubmitCommand causes
0x119/2 with that NTSTATUS in argument 2:
https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_submitcommand The dump and debugger output are local in `g04-222-sequence/`.
The minidump is `111626-11203-01.dmp`, 232448 bytes. Its captured stack is a
secondary double fault; the bugcheck parameters identify failed submission.

Candidate `.223` adds a 128-entry nonpaged software queue of bounded DMA
copies. A spinlock protects queue publication/retirement and shared push-page
ownership. Only the active head is submitted to the GPU; the completion DPC
retires it and starts the next head before reporting the saved completed
fence. Timeout preserves the active packet and push page for recovery.
Queue depth and high-water diagnostics are included in the passive observer.
Overflow still returns busy; the implementation remains bounded and has not
been validated for arbitrary queue pressure, engine recovery, or preemption.
`.223` installed with PnP Code 0 and passed all 32 sequence frames: 64
scheduled clears, 65536 verified final-image pixels. The passive snapshot
reports completed/pending fence 64, completion success count 64, DPC notify
count 64, status 0, no timeouts, active 0, queue depth 0, and queue high-water
2. This demonstrates queued submissions and complete drainage for this
workload. Both display devices remained healthy and the probe exited 0.
Evidence is local under `g04-223/`. This validates the demonstrated regression
fix; it does not validate arbitrary pressure or engine recovery.

Display activation and visible presentation remain unresolved. General
shader/draw support is also incomplete. This report does not establish a
complete usable vGPU driver.

Later `.225` backing audit: runtime LockCb mappings read zero while the GPU-
written client backing has the expected pixels. These earlier readback probes
copied/mapped the client pointer after locking, so they establish GPU work
but not correct runtime backing integration. Candidate `.226` sets
ExistingSysMem and reads/copies the actual LockCb pointers. See
`primary-memory-20261116.md`; `.226` now passes 32 frames / 64 clears with LockCb source and client pixels
matching; the runtime mapping path is verified for that workload.

## `.232` RPC construction serialization

The `.231` active-display first-frame test exposed a lazy-initialization race.
`osvgpu_wddm_render_clear` calls graphics channel setup, whose encoders write
`adapter->message_page` before `rpc_exchange` acquires `rpc_mutex`. Concurrent
allocation/map/free callbacks use the same page under `escape_mutex`; Render
was outside that outer lock. Its graphics-object request can overwrite an
allocation transaction before or during exchange. The `.231` failing allocation
snapshot contains function 9 and sequence 6995 with pending results, consistent
with graphics setup interference. This is not sole-cause proof.

`.232` takes `escape_mutex` for Render's lazy setup, matching other setup and
allocation callers. The same lock order (escape, then RPC) is retained. Build
and signature checks pass; first-frame runtime validation is pending.

The separate uncertain-RPC user-page retention path can leave process-charged
locks at exit. The recovered `.231` dump has 75 outstanding pages. Fixing this
construction race does not by itself implement safe failed-RPC teardown.

`.232` runtime: fresh-worker .232 enable Code0, active 800x600. Interactive
swapchain probe exited with user AV 0xc0000005, but G04 stayed up. Its post-
probe snapshot shows graphics stage12, allocation RPC-poisoned0, first-failure
count0. The subsequent 32-frame /64-clear runtime-map sequence passes,
queue depth0/highwater2, completion success65/timeout0. This supports improved
construction serialization under concurrent display activity; it is not
proof of general concurrency or safe failed-RPC teardown.

DWM remains unstable (dwmcore.dll 0x889800b3) with Present returning unsupported.
`.233` removes the physical Present path's use of WDDM2 allocation counts as
presence predicates, following the [fixed-slot allocation-list contract](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/ns-d3dkmddi-_dxgkarg_present).
Build/signatures pass; runtime validation pending. Present's immediate CPU
copy is not yet a scheduled DMA implementation, and Submit still rejects
Present flags. These must be addressed to establish ordered presentation.
