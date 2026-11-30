# Batching, step 1: the gain on identical draws, and how long batchable runs are in shell use (card #78, 2026-11-30)

Follows `d3d-draw-batching-design-20261130.md`. **Batching is not implemented.**
Both builds below are scratch builds that are not in the tree. Child `c04`,
`main` at `8fac24e5`.

## Draws per second at 1, 2, 4 and 8 records

Signed trial 2026.11.29.5503. The user-mode driver held an untextured draw back
while the next one was byte-identical with the same allocations, up to K, and
submitted K as one packet. The miniport validated and encoded the draw K times,
as the design's `Render` would for K records, but repeated only the
begin/draw/end method in the push words. K was chosen per process by an
environment variable. One boot; a small test program drew bursts of 4096
identical 3-vertex draws, each followed by a wait.

**Every draw of every batch ran.** With additive blending, 1, 7, 8, 9 and 200
draws of 1/255 read exactly 1, 7, 8, 9 and 200 at every K. No device removal, no
refused batch, no minidump or display event; the host logged no Xid.

| K | us per draw, median (bursts) | draws per second | against K = 1 |
|---|---|---|---|
| 1 | 179 (6) | 5600 | 1 |
| 2 | 91 (3) | 11000 | 2.0 |
| 4 | 45 (3) | 22200 | 4.0 |
| 8 | 25 (6) | 39600 | 7.1 |

The figures fit about 175 us per packet and a few microseconds per further
identical record. **They are a best case:** the real design also sends each
record's state, so its pushes are longer and the GPU does more per record. That
cost was not measured.

**The design's stop criterion (8 records give less than twice the rate of 1) is
not met.**

## How long the batchable runs are in shell use

Signed trial 2026.11.29.5505: no batching, only counting. A run ends when the
driver flushes pending work from anywhere other than the draw path (every such
call site was recorded) or when the render targets change. One scripted desktop
session of about 4 minutes (`desktop_use.ps1` of card #6: Start, search, eight
applications, window moves, task view), 11 devices, ETW with no lost events.

The counts are an **upper bound** on what the design could join: it also flushes
on resource destruction, which does not flush today, and it has further hazard
rules. A report is written, for the device then drawing, when its process's draw
count reaches a multiple of 128. So each process's last draws are missing, and so
are processes with under 128 draws and devices that never drew such a draw.

| process | runs | draws | draws per run | runs of 1 / 2 / 3-4 / 5-8 / 9-32 / 33+ draws |
|---|---|---|---|---|
| all | 4156 | 17268 | 4.15 | 2217 / 495 / 717 / 337 / 363 / 27 |
| dwm.exe | 2916 | 13769 | 4.72 | 1162 / 445 / 683 / 308 / 318 / 0 |
| CalculatorApp.exe | 26 | 720 | 27.7 | 0 / 5 / 0 / 4 / 6 / 11 |
| SystemSettings.exe | 25 | 620 | 24.8 | 0 / 4 / 2 / 2 / 6 / 11 |
| mspaint.exe | 549 | 639 | 1.16 | 539 / 4 / 1 / 2 / 2 / 1 |
| Photos.exe | 183 | 383 | 2.09 | 165 / 7 / 2 / 1 / 7 / 1 |
| explorer.exe (two) | 303 | 533 | 1.76 | 253 / 18 / 15 / 11 / 5 / 1 |
| Notepad.exe | 139 | 378 | 2.72 | 98 / 10 / 14 / 7 / 10 / 0 |
| Taskmgr.exe | 15 | 226 | 15.1 | 0 / 2 / 0 / 2 / 9 / 2 |

What ends a run:

| Ended by | Runs | Draws in them |
|---|---|---|
| `UpdateSubresource` | 1606 | 2842 |
| a copy (`CopyResource`, `CopySubresourceRegion`) | 958 | 4209 |
| a shader resource read after a write | 622 | 1331 |
| `Present` | 592 | 6808 |
| `ClearRenderTargetView` | 162 | 559 |
| `Map` | 118 | 1271 |
| `Flush` | 96 | 243 |
| a change of render targets with nothing else in between | 2 | 5 |

## What this means

- For draw-heavy work with long runs of compatible draws, batching is the
  largest gain left in the submission path: up to about 7 times on this
  microbenchmark.
- **For the shell it is worth little.** Even with no limit on a run's length, at
  most 13112 of the 17268 packets (76 %) would go away: at about 175 us each,
  **at most about 2.3 s of per-packet time over the 4-minute session, in all
  processes together.** (This is time through the pipeline, not processor time,
  which was not measured.) The session draws about 70 times a second.
- `UpdateSubresource` and copies end most runs. A version that kept a batch open
  across an `UpdateSubresource` of a resource no open record uses would join
  more; that is not in the design and was not counted.
- No game or draw-heavy application was measured, so how long its runs are is
  not known.

## Recommendation

Do not build the full design (a new command format and ABI, 64 KiB buffers, a
per-slot push area, pool slots and a flush rule on every DDI) until a
draw-heavy workload has been measured and shown to be limited by submission.
The stop criterion written in the design is not what stops it: the reason is
the small gain on the only real workload measured.
