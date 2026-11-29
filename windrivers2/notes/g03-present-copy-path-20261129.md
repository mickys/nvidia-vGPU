# Present copy path (goal 5, card #3), 2026-11-29

## What the copy path is

A depth draw into a linear colour target cannot render there directly. Swap-chain buffers and DWM primaries are such
targets. The UMD renders to a tiled backing instead (`osvgpu_umd_draw.inc`).

| `OSVGPU_GPU_COLOR_COPY` | Work for each such draw |
| --- | --- |
| `0` (default until this change) | Submit pending work, lock, copy the target (or scissor rectangle) into the backing on the CPU, draw, lock again and copy back on the CPU. The CPU waits for the GPU twice. |
| `1` | The same two copies on the 2D engine, each in its own submission. |
| `2` (default with this change) | The miniport puts the copy in, the draw and the copy out into one DMA buffer (`OSVGPU_DRAW_BATCHED_BACKING`). |

Draws without depth render into the linear target and are not affected.

The change makes `2` the default; `0` and `1` still select the older paths. The UMD now uses the separate copies,
and does not reject the draw, in the two cases where batching is not possible: geometry draws (the miniport refuses
the flag) and a full allocation list. With the CPU copies those draws worked, so the new default must not reject them.

## Native results

Round r0006, base b0003, slot c03. Signed trial 2026.11.29.5301 = main `e00f7ef2` + this change + one line that is
**not** part of this change: in `osvgpu_check_multisample`, report 4x `D24_UNORM_S8_UINT` quality only when
`qualify_rgba8_4x` is set (card #2 / #11). Without that line no D3D hardware device can be created: the released
357 driver and trial 5300 (without it) both return `0x887a0020` from `D3D10CreateDevice`, and DWM runs on WARP.
With it, `dwm.exe` loads the OSVGPU UMD, one process, no `Dwminit` exit after cold boot.

### Frame cost, same driver, per-process mode

`tests/test_d3d10_present_cost.cpp`, 120 timed frames each, each frame ending in an event query. All 38 runs exit 0
with no wrong pixel, including the half-screen draw that depends on the copy in. Mode `0` is the old default.
Medians in ms; one run per cell, so differences of a few ms are not significant.

| Size | Depth draw pairs | old (`0`) | new default | `2` | `1` |
| --- | --- | --- | --- | --- | --- |
| 320x240 | 1 | 22.8 | 15.3 | 14.7 | - |
| 320x240 | 8 | 72.3 | 50.5 | 52.1 | - |
| 800x600 | 1 | 37.5 | 16.5 | 17.1 | 25.4 |
| 800x600 | 8 | 149.3 | 50.7 | 47.3 | 120.3 |
| 1280x800 | 1 | 52.3 | 15.0 | 15.5 | - |
| 1280x800 | 8 | 297.4 | 51.6 | 51.9 | - |

Without depth all modes agree (about 10-14 ms with 1 pair, 44-47 ms with 8). With the new default, 8 depth pairs
cost within about 8 ms of 8 pairs without depth. The OSVGPU output is 800x600; the 1280x800 window extends past it.
Many 1-pair runs have a p95 near 100 ms in every mode, with and without depth; the cause was not investigated.

The CPU time moves: with batched copies the clear and draw calls return in 1-7 ms (31-292 ms with mode `0` at
800x600 and 1280x800), and the wait moves into `Present`, which waits for the target (see below).

### Present regressions

`osvgpu-d3d10-present-test.exe --require-attached-output`, variable unset, as the logged-on user: default,
`--soak` (240 frames), `--depth`, `--depth-direct`, `--depth-scissor`, `--depth-benchmark`, `--depth-gpu-copy`,
`--depth-gpu-readback`, `--depth-batched-readback`, `--depth-batched-observe`, `--depth-batched-indexed`,
`--depth-batched-textured`, `--depth-batched-combined`, `--depth-default-combined`: 14 of 14 exit 0; the five
observe modes report `Frames=120 Late=0`. Some of these modes set the variable themselves.

### DWM's own presents

`tools/trace_umd_presents.ps1` records the UMD present callbacks. The figures below come from an earlier form of
that script with the same parser, `OSVGPU_PRESENT_TRACE=1` set machine-wide, cold boot, while an application
presented 400 frames at 640x480 without depth. One run per configuration.

| `OSVGPU_GPU_COLOR_COPY` | DWM presents | UMD Present callback median | p95 |
| --- | --- | --- | --- |
| unset (new default) | 70 | 1.06 ms | 73 ms |
| `0` (old default) | 85 | 1.34 ms | 56 ms |

- Every DWM present: 800x600, DXGI flags `0x1` (Blt), a source **and** a destination allocation. No DXGI `pfnBlt`
  record (the CPU copy path) from any process.
- On a freshly installed child, the miniport's `WddmBatchedBackingDmaBytesTrace` value was still absent after boot,
  logon and this load, with the new default in force. So neither DWM nor the shell issued a draw that takes the
  backing path in this session. **The new default does not change DWM's own drawing here**, and the two rows above
  are the same code path; their difference is run-to-run noise. The gain is for applications that draw with depth
  into their swap-chain buffers. A busier desktop than this one was not traced.
- The guest's performance counter runs at 100 MHz.

## From the primary to scan-out

- DWM's present is a blt present: the UMD hands the runtime DWM's buffer and a second 800x600 surface. From the
  source, the miniport's `DxgkDdiPresent` Blt path copies the dirty rectangles once on the 2D engine (no CPU copy).
  The rectangle sizes were not measured, so whether this is a full-screen copy per frame is not established. Why DWM
  does not flip is a follow-up card.
- An MMIO flip copies no pixels. `DxgkDdiSetVidPnSourceAddress` latches the address, and the software raster clock
  reports it at the next vblank. The output is virtual: nothing in the miniport reads the primary's pixels (source
  reading).
- The DXGI DDI `pfnBlt` entry copies on the CPU twice (source to a heap snapshot, snapshot to destination). Not
  called in the traced sessions. Not changed here.
- In mode `2`, the next Present of a target written by a batched draw still waits on the CPU for that target
  (`osvgpu_wait_present_copy`). Not changed here.

## Offline checks

- `test_umd_draw.exe` under Wine passes on this change alone, including a new check that a new device selects batched
  backing and that `0`, `1` and `2` still select their paths. With the prerequisite line added it fails at an older
  assertion that expects 4x D24S8 quality 1; that expectation belongs to the change that lands the line.
- `test_umd_counters`, `test_umd_multisample_query`, `test_umd_format_query` and `make test` pass.
- `test_umd_shader_ownership` (both builds) and `test_umd_tessellation` were run without their replay input
  arguments and stop at the same assertions on unmodified main, so they give no result either way.
- The WoW64 UMD was not compiled: this machine's i686 MinGW has no `cc1`.
