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
