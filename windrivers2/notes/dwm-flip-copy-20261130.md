# DWM's flip-buffer copies on the 2D engine, without a wait at the flip (card #72, 2026-11-30)

Desktop flipping is **off by default** since card #45, so everything here happens
only with `OSVGPU_FLIP_PRIMARIES=1`.

## Change

1. The 2D engine copies between two miniport-described flip primaries (both
   linear, pitch 64-byte aligned), in the user-mode driver and the miniport;
   every other linear pair stays refused. `OSVGPU_FLIP_COPY=0` selects the CPU
   copy again.
2. A flip of a primary (a `Present` with no destination whose source is a flip
   primary) no longer calls `osvgpu_wait_present_copy`. A `Present` with a
   destination, and a flip of any other surface, still wait.
   `OSVGPU_FLIP_WAIT=1` makes flips wait again.

The first alone was tried before (lane-2): the copies stopped waiting, but the
whole wait moved into `Present`'s lock on the written buffer, and DWM's total did
not fall.

## Why the flip needs no wait

The writers of the buffer go to `RenderCb` before `PresentCb`, on the same
context. What was missing (note `dwm-present-wait-order-20261130.md`) was whether
Windows holds a flip until those packets have completed. **It was observed**, on
`main` with the wait still in place (signed trial 2026.11.29.5501, `main` at
`6ca5baf7`, before #74's completion change; flipping on): one DxgKrnl capture in each of three cold boots,
90 s of shell use each, no lost events.
`tools/check_flip_order.py` reads them:

| Boot | Flip packets | Flips with a render of the context still incomplete at `Present` | Programmed before that render completed |
|---|---|---|---|
| 1 | 297 | 161 | 0 |
| 2 | 329 | 186 | 0 |
| 3 | 285 | 156 | 0 |

A render counts as complete at the miniport's completion interrupt
(`DXGK_INTERRUPT_DMA_COMPLETED`), and a flip as programmed at
`MMIOFlipMultiPlaneOverlay`. The closest flip was programmed 77 us after its
render completed. **The flip's own queue packet is often taken and retired while
a render still runs** (149 times); DxgKrnl then holds back the programming. So
the queue-packet events alone would suggest the opposite. The checker pairs the
i-th flip packet with the i-th programming event, which assumes one display and
flips in order; it fails if the counts do not agree. It has an offline self-test
(`make flip-order-check-test`), and on a copy of a real capture with one render's
completion moved past its flip it reported that flip.

**What this does not show.** It is about the order of events, not pixels: nothing
in this virtual output reads the flipped buffer. That the completion the miniport
reports covers the 2D engine's writes rests on its wait-for-idle fence
(`osvgpu_encode_graphics_fence`); a capture with the change active was not taken.
Presents with a destination, presents read by another process and writers on
another queue are not covered, and the first of these still wait.

## Native result

Signed trial 2026.11.29.5502 (`72cab185` and the change), one binary, flipping
on, slot `c04`.
**A** is `OSVGPU_FLIP_COPY=0 OSVGPU_FLIP_WAIT=1`, which is `main`'s behaviour;
**B** is both unset. Each boot is `tools/dwm_soak.py`'s: cold boot, logon, 180 s
of Start, Search, Settings and window drags, with the upload records armed from
boot. Times are `dwm.exe` operations of 1 ms or more.

| Boot | All DWM waits | CPU copies between flip primaries | `Present`'s lock | Other CPU copies | 2D-engine copies, waits |
|---|---|---|---|---|---|
| B (1st) | 2.4 s | none | none | 2.2 s | 0.02 s (3701 + 8 copies) |
| A (2nd) | 22.3 s | 2143 copies, 19.8 s | none | 2.3 s | 0.02 s (1556 + 11) |
| A (3rd) | 18.6 s | 2188 copies, 16.4 s | none | 2.0 s | 0.03 s (1724 + 11) |
| B (4th) | 2.1 s | none | none | 1.8 s | 0.07 s (4765 + 11) |
| B (5th) | 3.2 s | none | none | 3.0 s | 0.03 s (3882 + 9) |

**DWM's total wait goes down, from 18.6-22.3 s to 2.1-3.2 s.** What is left is
CPU copies between linear surfaces that are not flip primaries, and updates.

In all five boots DWM was one process with no fault, every one of the 32 shell
steps passed (taskbar answered within 26 ms), and there was no minidump,
`MEMORY.DMP`, BugCheck event, display event 4101 or application fault. The only
failed operations in the records are `DONOTWAIT` replies.
`tools/check_desktop_updates.ps1` matched 85 of 85 captures after the first and
the fifth boot (both B); as card #41 notes, it reads the compositor's output, so
it cannot show what the flipped buffer held.

A sixth boot (A) was not recorded: `vgpu-rounds` failed over SSH (exit 255) as
it began, and the run was then ended under the coordinator's ruling of 08:08 (no
soaks or repeated A/B runs). For the same reason the planned captures with the
change active were not taken. Frame time was not measured.

## Offline

The UMD sweep has the copy's packet and each refusal (`test_umd_mip.inc`) and
the `Present` cases (`test_umd_present_order.inc`): order always holds; only a
flip of a primary leaves the write pending, and a later Blt `Present` of that
buffer still waits. Waiting on every `Present`, skipping the wait for every
flip, and skipping it for every primary each make the sweep fail.
`test-wddm-c6-callbacks` sends the colour copy through the real render entry.

## Before flipping is on by default

Card #76 (one cold boot with flipping on never logged on) is still open.
