# DWM's blt present (goal 5, card #14), 2026-11-29

## Result

- **Every composed frame in the capture is a full-screen copy:** one 800x600 rectangle (about 1.9 MB) on the 2D
  engine, although the application driving composition only updated a 640x480 window.
- **Why DWM does not flip:** the UMD tells DXGI that DWM's optional primaries cannot be scanned out
  (`DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT`).
- **Making them scan-out capable is not done.** An opt-in trial stopped the blits, but it was never checked for
  correct pixels, and the host went down while it was running. Nothing from that trial is in this change.

**Correction (card #41):** the opt-in trial below did not make DWM flip. The miniport refused every flip, so DWM
stalled on its first one, which is why it stopped blitting. The events with id 259 were that flip, resubmitted at
each vblank (about 56 a second). See `g03-dwm-flip-20261129.md`.

Round r0006, base b0003, slot c03. Signed trial 2026.11.29.5307 = main `b70f0688` built with `OSVGPU_DDI_TRACE=1`,
Code 0, `dwm.exe` on the OSVGPU UMD.

## Copy area

ETW session on `Microsoft-Windows-DxgKrnl` (all keywords, level 5) while `test_d3d10_present_cost 640 480 1 nodepth
default 200` ran as the logged-on user. The capture reported no lost events. For the `dwm.exe` process:

| Event | Count | Content, identical in every instance |
| --- | --- | --- |
| 166 (blit) | 27 | flags `0x1`, submitted, not redirected, source and destination `0,0,800,600`, 1 subrectangle |
| 167 (blit rectangles) | 27 | 1 rectangle, `0,0,800,600` |

The card expected the miniport's own present event (`0d2ea40c-...`). It was **not** in either capture made for it
(DxgKrnl keyword `0x1` level 4, and all keywords level 5): 0 events. So the figures come from DxgKrnl's events,
which give the rectangles DWM asked to copy. One short session with one load; idle composition and other window
sizes were not measured.

## Why it blits

DDI trace of a restarted `dwm.exe` (5307). All its primary requests are 800x600 BGRA8, bind `0xa8`:

| Count | `pPrimaryDesc->Flags` | UMD behaviour |
| --- | --- | --- |
| 2 | `0x0` (mandatory) | primary allocation: miniport-described, VidMm backing, can be scanned out |
| 6 | `0x1` (`DXGI_DDI_PRIMARY_OPTIONAL`) | ordinary resource over client pages, returns `NO_SCANOUT` |

In `osvgpu_umd_stub.c`, `mandatory_primary` excludes optional primaries, and every optional primary then gets
`DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT`. By that flag's contract DXGI cannot flip to such a surface, so DWM's
frames are copied to a surface that can be scanned out. That this is the reason rests on the flag's contract and
on the trial below, in which the blits stopped. The scan-out step itself copies nothing (source reading, card #3).

Whether an optional primary could be scanned out as it is now, with only the flag removed, was not tried.

## The opt-in trial, and why it is not in this change

Trial 5308 added `OSVGPU_FLIP_PRIMARIES=1`: allocate optional single-level BGRA8 primaries the way mandatory ones
are allocated. With the variable unset it booted with Code 0 and a healthy DWM. With it set machine-wide, after a
cold boot:

- Observed: `dwm.exe` was on the OSVGPU UMD with no `Dwminit` exit right after boot.
- Observed: during the same load, DxgKrnl logged **0** blit events for `dwm.exe` (27 before).
- Observed: DxgKrnl logged 2280 events with id 259, which carry `FlipToDriverAllocation`, over 40.5 s. The
  16.3 s capture without the variable that was checked for them had none.

Not established:

- **Pixels were never checked.** The flip probe and the present regressions did not run in this configuration.
- Whether the flips complete correctly. How often the flip target changed was not extracted. The application ran at
  8.4 frames per second in this capture; the two captures without the variable gave 15.4 and 31.0, so this does not
  show a slowdown. (The 8.4 figure was read from the run's console output, which was not saved to a log.) A count
  of DxgKrnl event 184 does not help: it shows none from `dwm.exe` while DWM was blitting.
- The miniport's `FlipArmCountTrace` stayed 0. That registry value is only written at certain points, so it says
  nothing either way.

**Host stop.** The guest was left running in this configuration from its cold boot at 18:46:07. The host `edi`'s
journal ends at 19:00:58 in the middle of ordinary SSH sessions; its next boot starts at 19:41:31. At that time c03
was running a query that reads an ETL file inside the guest. Other slots were running guests as well; c04 had been
reset and its vGPU started at 19:00:08. No panic, `Xid` or new `pstore` record was found. **The cause is unknown.
These facts neither show nor rule out that this trial configuration caused it.** After the reboot vGPU was not
available on the host, so no further native run was possible. Slot c03 was reverted to the base without booting.

## To finish flipping

Before this configuration runs again, the host owner should decide whether it may, given the above. Then, on one
slot with the others idle: check pixels with the flip probe and the present regressions; confirm that flip targets
alternate and that vblank reports let DWM's flips retire; check mode changes and DWM restart; only then consider
making it the default. The experiment's diff is kept in the queue evidence
(`flip-primaries-experiment.diff`).

## Tool

`tools/trace_dwm_blits.ps1` records the session and prints DWM's events 166 and 167. It joins into one script the
two steps that were run separately for the figures above. **The joined script has not been run:** the host could not
start a guest when it was written.
