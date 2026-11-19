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
