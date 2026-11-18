# Experimental Windows vGPU driver milestone: .282

On 2026-11-17, G04 ran the authored WDDM kernel and D3D10 user-mode driver
with native SM89 shader compilation, GPU rendering, and sustained visible
presentation. Installed package: 2026.11.17.282, oem280.inf, PnP Code0.
The NVIDIA host vGPU manager/plugin remains a proprietary dependency.

## Verified results

| Check | Result |
|---|---|
| Compiler ABI/unsigned buffer lowering | CPU suite passed; captured DWM shader compiled |
| Actual UMD draw callbacks | CPU packet/lifetime suite passed, including single-instance bounds/rejections |
| Single-instance indexed draw | Six WARP and six OSVGPU cases passed (16/32-bit, offsets, signed base vertex) |
| R8_UINT buffer rendering | Five OSVGPU cases, 160 exact pixels, passed on .281 and .282 |
| Output-to-input hazard regression | Three cases, 3072 exact pixels, passed on .281 |
| Interactive sustained presentation | 240 consecutive exact alternating red/green screen pixels, 240 S_OK presents, child6188 exit0 |
| Final device health | Code0; validation status/reason, queue depth, RPC poison and preemption all zero |
| Final shell health | No Application/1000 shell crash events since boot; DWM, Explorer, Search and Start Menu alive |

The interactive probe ran as micky in session1 on attached OSVGPU DISPLAY2
(rect1280,0,2080,600), checking screen coordinates1456,136 after every frame.
The original 600-second watcher expired, retaining the child/task; a read-only
observer recovered the same child's successful result and removed the task.
The test was never relaunched. A second local parser independently checked
all 240 sequential frame numbers, expected colors and S_OK returns.

Final observation19:46:49 (guest local time), boot19:18:37:
DWM1168 started19:22:37; Explorer4412 started19:27:39; SearchHost4700
started19:32:21; StartMenuExperienceHost3096 started19:32:43. The previously
crashing shell processes stayed alive through the presentation run.

## Changes closing the blockers

.280 introduced bounded R8_UINT buffer descriptors/views. .281 added unsigned
buffer txf lowering, retaining opt-in and range checks. .282 registered
DrawIndexedInstanced/DrawInstanced for one instance starting at zero through
the existing validated draw encoders. This removed Explorer's null-callback
CFG failure. See the [R8 report](r8-buffer-shader-280-20261117.md) and
[Explorer report](explorer-single-instance-281-20261117.md).

## Scope and limits

This is an experimental bounded driver, not full Direct3D compatibility or
production qualification. General instancing/per-instance streams, depth and
stencil, broader formats/shader operations, complete timeout recovery and
resource backing reclamation remain unfinished. A pre-login LogonUI
single-instance state rejection remains in the trace; login completed and
post-login shell validation passed. Performance was not qualified: host I/O
pressure materially slowed installation, boot and test execution.

Only G04 and its assigned mdev were changed. The preserved overlay remained
at the recorded path with inode9831773/size49314398208. No shared service or
other guest was changed. All temporary WER keys/ACLs and debug sessions were
cleaned up; no GPU probe or scheduled presentation task remains active.
No files were committed or staged. Binaries/dumps remain ignored locally.

## Local evidence

- tmp/g04-single-instance-probe-282-output.txt
- tmp/g04-r8-probe-282-recovered-output.txt
- tmp/g04-present-soak-282-full.txt (40590 bytes)
- tmp/g04-observe-soak-282-final-output.txt
- tmp/g04-health-282-final-output.txt
- tmp/g04-shell-health-282-final-output.txt
- out/stage-wddm-282/ (signed immutable package)

Presentation log SHA256:
`e73ba9faa2121b4557e2da73da0e332f67aeb9e65f0244b50c31420b170cb856`.
