# G02 ordinary presentation on 2026-11-19

The games prerequisite remains open on G02. The selected vGPU renders the expected
pixels, but the ordinary windowed presentation test fails on the VGA desktop.
The new opt-in `--require-attached-output` flag gates a native-output validation
before device creation when the selected adapter has no usable attached output.
It also checks that the created window lands on the selected monitor. The
default invocation still exercises the existing fallback window placement.

## Comparison

| Observation | G01 passing combined run | G02 direct depth run |
| --- | --- | --- |
| Selected vGPU LUID | `00000000:000072d9` | `00000000:000069ee` |
| Attached desktop target | vGPU-owned `DISPLAY2`, (1280,0)–(2080,600) | VGA-backed `DISPLAY1`, (0,0)–(1280,800), CCD source LUID `00000000:0000683e` |
| Window origin and GDI sample | (1296,16) and (1456,136) | (64,64) and (224,184) |
| Desktop context | Console DWM PID 1168 | Console DWM PID 1160, composition enabled, active Default desktop |
| Visible result | 120 alternating frames, zero late | Green sampled on both frames |

G02's swap-chain descriptor and GDI hit test returned the same HWND, `0x4019e`.
The window monitor matched VGA `DISPLAY1`. DXGI returned
`DXGI_ERROR_UNSUPPORTED` for both `GetContainingOutput` and
`GetFrameStatistics`. `GetLastPresentCount` advanced from 1 to 2.

The original G02 benchmark log showed red followed by stale red. The bounded
`--depth-direct` run inserted a staging copy and map before each present and
verified red then green in the back buffer. Its first desktop observation
finished 5797 ms after the first present returned, and it saw green before
the probe submitted frame 1. The second observation finished after 312 ms
and also saw green. The latency includes the synchronous desktop and DXGI
queries. The inserted staging readback and changed sample timing make this
a different observation from the original stale-red sequence. An earlier
offscreen diagnostic collected a red first frame and hit its task deadline
during sampling, so it provides no second-frame evidence.

For the direct run, DXGI events 42/43 confirm two interval-one presents on the
same swap chain, both returning zero. DxgKrnl events 166 and 184 identify two
320×240 blit submissions to HWND `0x4019e`. Event 184 has
`VidPnSourceId=0xffffffff` for both, with no destination allocation handle in
that event. The trace establishes HWND submission and the desktop capture
establishes the visible mismatch. The available events do not identify which
surface DWM composed for each submission or where the VGA copy diverged.
There is no supported driver change from these observations.

## Evidence and verification

- G01 reference on the controller: `/tmp/w11-01-coldboot/combined.txt` and
  `final-health.txt`. The G01 combined test also included indexed/textured
  paths, so the reference establishes its topology and visible result.
- G02 evidence on edi:
  `/mnt/ssd4tb1/machines/testing/windrivers/guests/G02/g02-ordinary-diag.JqnD1X/current-child/games-lane/`.
  `vga-only/depth-benchmark.log` is the original failure.
  `final/followup-indexed.log` reports 32 indexed draws and 65,536 exact pixels.
  `final/last-check.log` records CCD, adapter enumeration, and prior VGA input.
- New evidence under `twoframe/`: `direct-run.log`, `direct-etw.log`,
  `direct.etl`, `run.log`, `ordinary.etl`, `gate-run.log`, and
  `SHA256SUMS`. Scratch probe sources and launch scripts are alongside them.
- The repository Makefile built the validation probe. Running
  `osvgpu-d3d10-present-test.exe --require-attached-output --depth-direct`
  in the G02 console returned 1 with the missing-output diagnostic before
  creating a device. This verifies the missing-output branch. An attached
  vGPU output was unavailable on G02 for testing the success branch.
- `twoframe/final-health.log`, `final-vga.ppm`, and `final-blocks.log` record
  the same boot, active console, vGPU version `2026.11.18.325` at Code 0,
  the 1280×800 VGA desktop, and the same child disk and ISO. The VNC endpoint
  answered with RFB 3.8. The existing `rollback/` bundle remains available.

## G02 native secondary follow-up

The running G02 diagnostic instance was `windrivers-w11-02-current-diag`
(UUID `b176ece4-ad80-4d0b-89ca-a30e72058c39`). Its live disk and ISO matched
`twoframe/final-blocks.log`. The unsuffixed domain was powered off on a
different disk. G01 was compared using the saved controller logs.

From the interactive console, `QueryDisplayConfig(QDC_ALL_PATHS)` returned an
inactive, available path whose source and target both used OSVGPU adapter LUID
`00000000:000069ee`. The helper captured the exact active VGA paths and modes
for rollback, then validated both the saved and extended configurations with
`SetDisplayConfig(SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_VALIDATE)`. It applied
the extension without saving to the Windows display database. Both validations
and the apply returned 0.

| Display | CCD source LUID | Desktop rectangle | Primary |
| --- | --- | --- | --- |
| VGA `DISPLAY1` | `00000000:0000683e` | (0,0)–(1280,800) | Yes |
| OSVGPU `DISPLAY2` | `00000000:000069ee` | (1280,0)–(2080,600) | No |

CCD named the OSVGPU monitor `OSVGPU 800x6` at 60 Hz. DXGI enumerated
`DISPLAY2` as attached on the OSVGPU adapter with the same LUID and rectangle.
That output geometry matches the saved G01 run, which logged 120 correct
visible frames with zero late. Its vGPU LUID was `00000000:000072d9`.

The first extension applied after the harness's 12-second wait had expired.
After rollback, a fresh console query confirmed one VGA path. On the next
extension, the stock `7200a52` probe ran with
`--require-attached-output --depth-gpu-readback` for 15 seconds. It reported
the selected OSVGPU LUID and a successful `GetDesc` on its output before
timing out partway through the output description. It recorded no frame
samples. The rollback returned 0 and the console again enumerated VGA alone.

A staging path quoting error caused one repeat to launch the stock 15-second
probe again. The corrected run verified the uploaded binary and script hashes,
then ran the same strict command with a 60-second deadline. Its scratch build
changed only stdout buffering and added flushes at diagnostic checkpoints.
The strict probe exited 0 with the window at (1296,16) and the sample at
(1456,136), matching the G01 probe's coordinates.

| Frame | Staging back-buffer RGBA | Present HRESULT | Visible GDI COLORREF |
| --- | --- | --- | --- |
| 0 | `ff,00,00,ff` | `0x00000000` | `0x000000ff`, expected red |
| 1 | `00,ff,00,ff` | `0x00000000` | `0x0000ff00`, expected green |

The independent D3D11 workload selected the same vGPU and verified its window
was on `DISPLAY2`. A windowed BGRA discard swap chain created successfully
(feature level `0xa100`) and frame 0 returned `S_OK` from `Present(1,0)`.
The desktop sample was `0x00a84501` rather than the requested red before the
22-second deadline terminated the process. A buffered retry was terminated by
its 28-second scheduled-task limit (result `0x00041306`). The final log
recorded `S_OK` from frame 0 and a GDI sample of `CLR_INVALID`
(`0xffffffff`) at (1478,181).
The D3D11 visible-rendering prerequisite remains open. These observations
support a documentation update only.

Evidence is under the existing G02 `games-lane/native-secondary-428f/` on
edi. `long-final.log` contains the verified topology, strict probe, D3D11
attempt, and rollback. `ordinary-retry.log` records the retry's task result.
The archived sources and hashes identify the scratch variants.

The final rollback returned 0 and CCD showed one VGA path. The console and
DWM stayed on the same boot, OSVGPU driver `2026.11.18.325` remained at Code 0,
and the VGA health window reached the expected lime pixel `FF00FF00` after
its first red sample caught a different pixel. The QEMU VGA screenshot,
disk and ISO paths, and RFB 3.8 greeting are in the final host evidence.

## G02 matched D3D10.1 and D3D11 follow-up

Both APIs passed ordinary windowed presentation on the attached OSVGPU
`DISPLAY2` at 800×600 with VGA `DISPLAY1` still primary. Each format run
used one topmost 320×240 popup at (1296,16), then created and released the
D3D10.1 swap chain before creating the D3D11 chain on the same HWND. Both
devices used feature level 10.1 (`0xa100`), adapter LUID
`00000000:000069ee`, and a one-buffer discard chain created through the same
DXGI factory. The probe staged and mapped each back buffer before
`Present(1,0)`, then called `DwmFlush` before sampling the desktop at
(1456,136). The window hit test matched the swap-chain HWND on every frame.

| Format | Shared HWND | Staged bytes, red then green (both APIs) | Visible COLORREF, red then green (both APIs) |
| --- | --- | --- | --- |
| RGBA8 UNORM (28) | `0xc02f6` | `ff 00 00 ff`, `00 ff 00 ff` | `0x000000ff`, `0x0000ff00` |
| BGRA8 UNORM (87) | `0xe024a` | `00 00 ff ff`, `00 ff 00 ff` | `0x000000ff`, `0x0000ff00` |

All eight presents returned `S_OK`. The first synchronized observation on
the RGBA D3D10.1 chain took 10,578 ms from just before `Present`, despite
the nominal two-second sampling loop. Blocking calls within the loop could
overrun that budget. The initial runs with 37-second process limits reached
D3D10.1 resource creation or map before termination. The completed runs
flushed diagnostic output by line and used 120-second (RGBA) and 75-second
(BGRA) process limits.

A separate D3D11 FL 10.1 workload submitted eight indexed draws through the
RGBA discard chain. It used a vertex shader, pixel shader and updated color
constant buffer to draw alternating red and green triangles over a blue
clear. Every staging readback matched the triangle center and blue corner.
All eight presents returned `S_OK`, and each synchronized desktop sample
matched the triangle center. The workload exited 0. The earlier AIO workload
was excluded.

The original D3D11 window and creation path reproduced the mismatch in a
separate control. The topmost `STATIC` overlapped window, combined
`D3D11CreateDeviceAndSwapChain` call, and BGRA discard format yielded
the correct staging bytes and `S_OK` on both frames. The desktop sample at
(1478,181) was `0x00a84501` on both. The hit test returned `0x100e2`
while the swap chain was bound to `0x11030a`.

The visibility control measured `IsWindowVisible=0` for the original
`STATIC` window under the hidden process launch. Both captures hit the
desktop's `SysListView32` at `0x100e2`. Explicitly showing that same HWND
changed its visibility state to 1, but its red frame sampled
`0x00f0f0f0` and its green frame's `DwmFlush` timed out with
`0x800705b4`. The hit test still found the desktop list view. Windows
can skip static text controls in `WindowFromPoint`, so an explicit show
alone did not give the probe a usable capture target.

The next control registered an application window class and explicitly
showed it before swap-chain creation. It kept the original overlapped window
geometry, BGRA format and combined creation call. The hit test now correctly
identified `0xc0310` at (1478,181) on both frames. Both staging pixels were
correct and both presents returned `S_OK`, but synchronized capture still
sampled `0x00a84501` on both frames. This establishes the original launch
and window-class errors and also shows that correcting them alone does not
resolve every failure of the original configuration.

Crossed D3D11 controls held the adapter, FL 10.1, BGRA format, discard
effect and capture method constant. The combined creation call passed on
the 320×240 popup at (1456,136), showing red then green on HWND `0xb0154`.
Separate device and factory creation on the original overlapped window
sampled `0x00ffffff` on both frames at (1478,181), with the correct hit
`0xc0154`. Both crossed controls staged the expected colors and returned
`S_OK` from every present. The result followed the tested window setup
across the two creation APIs.

The final control measured the original 334×241 client and resized it to
320×240 before creating the swap chain. On the exact-size overlapped
window (`0xf00a4`), frame 0 staged BGRA `00 00 ff ff`, returned `S_OK`,
and hit the correct HWND. `DwmFlush` timed out with `0x800705b4` after
20,578 ms measured from before `Present`, so the probe recorded no valid
desktop sample. Frame 1 reached clear/copy/map before the guest restarted.
The same-HWND resize back to 334×241 was never reached. Matching the client
and buffer dimensions alone did not establish visible presentation in
this overlapped control.

Windows event 1001 reported `VIDEO_TDR_FAILURE (0x116)` with arguments
`ffffc183fa7d23e0`, `fffff8047a056bb0`, `ffffffffc00000bb`, and `3`.
The OS saved `C:\Windows\Minidump\111926-23578-01.dmp` with SHA-256
`8985e786028c48a59e4f032fb6fe406077ff79c94f4af75c69ffcac01b1b9e0e`.
The first boot after the bugcheck returned to VGA at 1280×800 with driver
`2026.11.18.325` still installed and OSVGPU at Code 43. The last topology
helper had no rollback return in its log before the restart. Its extension
had been applied without saving to the Windows display database.

Recovery used a graceful shutdown of the diagnostic VM and the existing
`with-mdev.xml` cold-start procedure on the same child disk and ISO.
The console VGA-only validation and apply both returned 0. The fresh
14:57:00 boot had an active Default desktop in session 1, one CCD path and
two modes, and only VGA `DISPLAY1` attached at (0,0)–(1280,800). DXGI still
enumerated OSVGPU on LUID `00000000:000069fa` and PnP reported Code 0 on
driver `2026.11.18.325`. The original test task and the temporary recovery
tasks were removed. VNC answered `RFB 003.008`.

The registered, explicitly shown popup with a verified sample HWND is
the corrected ordinary probe configuration. Windowed D3D11 visibility and
the indexed workload passed in that configuration. The overlapped-window
failure and the subsequent 0x116 remain unattributed to a specific driver
routine. This run supports the probe correction and evidence recording.

The sources, build and binary hashes, `second.log` (matched probes and
workload), `fourth.log` (visibility control), `fifth.log` and `sixth.log`
(window and creation controls), `recovered.log` (last probe output and
bugcheck), and `final-check.log` and `final-host.log` (recovery) are on
edi under the G02 `games-lane/paired-d3d11-20261119/` directory.
