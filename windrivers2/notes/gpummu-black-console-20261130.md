# A GPU-MMU boot's black console: what was seen, and what is still open (card #208)

2026-11-30, slot `vgpu-round-c02` (vGPU-only `ramfb` display), round r0009, base b0004. Diagnosis only; **nothing is
fixed, and the cause is not shown**: it is narrowed to the display path below. (Card #240 recorded the order of the
calls and fixed the black console; see the last section, which also corrects two things left open here.) Trials 2026.11.30.6231 (default) and
2026.11.30.6232 (`OSVGPU_INTERNAL_GPUMMU=1`). By the lane's own record both were built from `git archive` of
`7707881f`, with that make variable as the only difference; the build script writes that record after `make`, and no
package log was kept, so the sources are not otherwise shown. Source lines below are those of `7707881f`.

## What ran

One session on one child. 6231 was installed and cold booted, then 6232 was installed over it and cold booted. The
driver's registry values outlive a boot, so after a first look at 6232 the display-related output values (names
beginning `SetVidPnSource`, `CommitVidPn`, `Mode`, `PostDisplay`, `Present`, `PrimaryBind`, `PrimaryUnbind`, `Vsync`,
`GpuVa`, `GpuMmu`, `ApertureMap`, `ApertureUnmap`, `FlipArm`, `FlipLatch`, `DriverCaps`) were deleted and 6232 was cold
booted once more. **The GPU-MMU figures below are from that last boot.** The driver does not read any of those values.

In each boot, after the desktop was up: all values were read, a repainting window was started in the logged-on session,
a capture was taken inside that session and one with `virsh screenshot`, and the values were read again.

## Result

| | 6231 (default) | 6232 (GPU-MMU) |
| --- | --- | --- |
| `virsh screenshot`, 1280x800 | the desktop (3,068,861 of 3,072,000 bytes not zero when idle) | **every byte zero**, idle and with the window |
| Capture inside the session | `\\.\DISPLAY1`, 1280x800 | **`WinDisc`**, 1024x768, black |
| Device | Code 0 | Code 0 |
| `dwm.exe` | running, our UMD loaded | running, our UMD loaded |
| `DxgkDdiSetVidPnSourceAddress`, last call: segment, address, status | segment 1, an aperture address, success | **segment 0, address 0, `STATUS_INVALID_PARAMETER`** |
| Mode DDI failures since boot | 0 | 4, the first and the last from `SetVidPnSourceAddress` (tag 7, `0xC000000D`); 4 calls had been made |
| Last `SetVidPnSourceVisibility` | visible | **not visible** |
| `DxgkDdiPresent` (`PresentSequenceTrace`; every exit after the entry checks writes `PresentStatusTrace`) | 258 → 1500 over the window | **no `Present*` value at all**: no call |
| Copies into the `ramfb` buffer (`PostDisplayFramesTrace`) | 183 → 1408 | never written: **no copy** |
| `PrimaryBind*` (VidMm's pages bound to a standard or section-backed surface through `MapApertureSegment`) | written | never written |
| `VidPN` commit | 1 path, active, success | 1 path, active, success |

The 6231 column is that boot's values; the segment, status, failure and visibility rows are from its first reading,
before the window started. `PrimaryBind*` there is from the second reading. The 6232 boot reported 518 host maps and
`GpuVaStatusTrace` 0.

## What the readings and the code show

**The buffer VNC shows is never written.** No copy into it was made in the GPU-MMU boot (the first copy of a boot
records its count at once), and it starts out zeroed.

**What a copy needs.** `osvgpu_wddm_post_refresh` copies only while the mode is active **and the source visible**, from
a published primary that it can read. In the GPU-MMU boot:

- **The last `SetVidPnSourceVisibility` made the source invisible.** From that call on, nothing is copied, whatever
  primary is published. Why Windows hides the source is not known. Eight visibility calls had been made; the values of
  the earlier ones are not recorded.
- **`DxgkDdiSetVidPnSourceAddress` was refused**: Windows passed `PrimarySegment` 0 and `PrimaryAddress` 0, and
  `osvgpu_wddm_set_vidpn_source_address` accepts a primary only in the aperture segment
  (`OSVGPU_APERTURE_SEGMENT_ID`). Four calls had been made and four mode DDI failures counted; the first and the last
  failure are this call. The tags of the other two are not recorded, so it is not shown that all four calls were
  refused. The refused call publishes and clears nothing.
- **The VidPN commit publishes the primary itself.** A successful `DxgkDdiCommitVidPn` with a path and a primary calls
  `osvgpu_wddm_primary_replace`, which publishes that allocation at offset 0 when the binding holds anything else or
  nothing. The last commit read as success, 1 path, active, with the same allocation handle as the refused call.
  Commit accepts only a primary allocation, and the miniport gives such an allocation pages of its own, mapped for the
  processor, when it creates it (creation fails otherwise). No aperture bind or unbind of a standard or section-backed
  surface was recorded in that boot (no `PrimaryBind*` or `PrimaryUnbind*` value). What would take the published
  primary away is destroying the allocation, or a successful source-address call with no allocation; no saved value
  shows either, and none rules them out. MPO3 disables read 0 (those counters are written again at every allocation
  destroy, and destroys happened in that boot).

So the readings do not show which of the copy's conditions kept the buffer unwritten at each moment. The invisible
source is enough from the last visibility call on. If the committed primary stayed published, the hidden source is what
stops the copy. **Not claimed:** that a visible source would give a picture (what the primary's pages held was not
read), that the refusal is why Windows hides the source, or why the session sits on `WinDisc` and nothing is presented.
Nothing saved puts those events in order; only the first mode failure has a time.

#150's and #167's black consoles look the same; their boots were not examined again.

## What would separate the causes (card #240)

One boot of a diagnostic build that records, at the copy thread's looks, whether the mode is active, the source visible
and a readable primary published, together with the order and results of the mode DDI calls (commit, source address,
visibility). Accepting the segment 0 form under the GPU-MMU switch is a candidate change to try there; it is not shown
to be needed or enough. Address 0 in segment 0 says nothing about where a surface's pages are, and the address checks
and the vblank report assume an aperture address.

## Safety and limits

One session; one boot of 6231 and two of 6232. No fault was provoked and there was no memory pressure. No minidump,
bugcheck event, application error (event 1000) or display/TDR event in the searches at the end of each reading. Host
`journalctl -k` from 20:44:07 to 20:54:17: 70 kernel lines, no `NVRM: Xid` (a control search over 16:25:00 to 16:26:00
shows that day's Xid 31). The guest was shut down cleanly. The virtual-submission counters are written only when a
virtual context is destroyed and were not seen, so whether any context used virtual submission is not known from this
run.

## The records, and the fix (card #240, 2026-12-01)

**The fix, GPU-MMU builds only.** `DxgkDdiSetVidPnSourceAddress` now takes a primary named by `PrimarySegment` 0 and
`PrimaryAddress` 0. Its other checks on the primary (a live allocation of ours, B8G8R8A8, pages mapped for the
processor) are unchanged, nothing else about segment 0 is taken, and a default build still refuses the form. The
miniport reads a primary through the allocation's own pages, so it needs no address; the 0 is what it reports at
vblank. In a GPU-MMU boot the console then shows the shell again. **The desktop is not complete** (below).

**The record.** `OSVGPU_DIAGNOSTIC_DISPLAY_LOG=1` (new, default 0) keeps an ordered list of the commit, source address
and visibility calls, of every destroy of a primary, of the stop, and of each change in what the copy thread sees, in
the `DisplayLogTrace` value (`src/kmd/osvgpu_wddm_display_log.inc`). With default switches the miniport built with
this change differs from the one built without it only in the linker's time stamp (one byte in that comparison).

**Runs.** c02, two sessions, each starting with `child reset` and release driver 6000. First: trial 2026.11.30.6234
(GPU-MMU and the record), installed and cold booted, then 2026.11.30.6235 (the same and a first form of the fix)
installed over it and cold booted. Second: 2026.11.30.6236 (GPU-MMU, the record and the fix as handed in). One
counted boot of each trial. The package logs record the base commit plus the staged files, written before `make`, and
the archived trees: `b62ccd2a` (6234) and `c38de018` (6235) on `27906a58`, `53a96c29` (6236) on `4cd1666d`; on that
base the sources under `src/` of `53a96c29` are those of this change (the miniport's have not changed since). The first form held the condition in a local variable and
skipped the aperture range check for it. The miniport is built without optimisation, so that variable changed the
default build's code too; it was replaced by a condition that is compiled in GPU-MMU builds only, and the skip, which
changes nothing at offset 0, was dropped.

**6234, the black console: 24 entries, 8.3 to 13.2 s after boot, nothing after them while the run read the guest.**
Four times over:

1. a commit succeeds and publishes the new primary: active, readable, B8G8R8A8, source not visible;
2. the source address call for it, segment 0, address 0, flags `0x1`, is refused with `0xC000000D`;
3. two visibility calls both say not visible;
4. that primary, still published, is destroyed.

So **all four source address calls were refused** (card #208 could show that for two of the four failures), **no call
in the boot made the source visible**, and **the committed primary did not stay published**: after the fourth destroy
no commit or source address call followed and nothing was published. A copy needs a visible source and a published
primary, and from the fourth destroy on it had neither. The copy thread looked while the first and the third of
these primaries were published, and the words it sampled were all zero; the other two were never sampled.
`virsh screenshot` was zero in every byte, idle and with the repainting window; the capture in the session was
`WinDisc`, 1024x768.

**6235 and 6236, with the fix: 19 entries each, the same calls in the same order.** The first source address call succeeded and the next call made the source
visible. At 12.3 s Windows hid it, destroyed that primary and named a new one by a source address call with no commit
in between; that was taken and the source made visible, and it stayed so. All four address calls succeeded
(`ModeFailureCountTrace` 0), and at some of the later looks the sampled words of the second primary were not zero.
`virsh screenshot`: 184,298
of 3,072,000 bytes non-zero when idle, 1,562,981 with the window; the session was `\\.\DISPLAY1`, 1280x800;
`PresentSequenceTrace` went from 282 to 1578 (6236: 280 to 1536) and `PostDisplayFramesTrace` from 195 to 1407
(174 to 1386) over the window. The two `virsh screenshot` counts were the same in both boots. **Equal counts do not
mean equal pictures** (both grey background and dark text are bytes that are not zero): the two idle pictures differ in
405 pixels, all where the task bar's clock belongs, and the two with the window in 15,044.

That the refusal caused the hiding is shown only this far: with the fix as the one difference in behaviour between
6234 and 6235, the one boot of each differed as above.

**What is still wrong in the GPU-MMU boot.** The shell is there (task bar, window frames and the repainting window's
title bar), but the wallpaper, what is inside the windows and the repainting window's content are black, there are no
desktop icons, and several task bar icons are missing, the task bar being bare where they belong. **6236, the
handed-in source, shows no clock** in its idle capture: that corner is one plain grey. A clock does show there in the
idle capture of 6235, the first form of the fix (neither build shows one in the picture with the window or in the one
taken in the session). The capture taken inside the session, which does not go through the `ramfb`
copy, shows the same kind of black areas. The default build on this slot and base showed wallpaper, icons and window
contents (card #208's 6231 captures, a day earlier; no default trial was booted in this run). So something before the
copy is missing in this build. Its cause was not read; it has a card of its own (#270).
(#270 found it; see "The incomplete desktop" at the end.)

**Offline.** `test-wddm-stop` gains the segment 0 cases and now also builds with `OSVGPU_INTERNAL_GPUMMU=1` (one include
path in its rule, and a stand-in for the GPU-VA call its stop paths make); it passes both ways. Five changes to the
condition fail it: the switch left out, the form never taken, any address, any segment, and the other checks skipped
for the form. The record has no offline test; it ran only on the guest.

**Safety and limits.** One boot of each trial. No memory pressure and no provoked fault. At the last reading of the
6235 and of the 6236 boot: Code 0, no minidump, bugcheck event, application error or display/TDR event in the
searches; each session ended in a clean shutdown. Host `journalctl -k`, 2026-12-01, 13:51:31 to 13:58:47: 77 kernel
lines; 14:05:26 to 14:09:17: 52 lines; no `NVRM: Xid` in either (the control
window 16:25:00 to 16:26:00 on 2026-11-30 shows its Xid 31), with the journal also watched every 2 s while the install,
boot, reading and stop scripts ran. Not tested: a flip (every address call seen had flags `0x1`, a mode change; flips named by address 0 could not be
told apart by the address reported at vblank), a change of resolution, monitor sleep and resume, MPO calls (an MPO3
flip goes through the same function with its plane's segment and address, so a GPU-MMU build now also takes one that
names segment 0, address 0; no logged call in these boots was such a flip), and a second boot of either fixed trial. The record takes no lock between its writers and the save, so an entry written
during a save can be half old.

## The incomplete desktop (card #270, 2026-12-01)

**Fix, GPU-MMU builds only:** `DxgkDdiCreateAllocation` now sets
`FlagsWddm2.AccessedPhysically` on every allocation it makes. With it, the
GPU-MMU boot's desktop was complete again. A default build does not set it.

**Why it matters (Microsoft, "GPU segments",
<https://learn.microsoft.com/en-us/windows-hardware/drivers/display/gpu-segments>):**
an aperture-segment allocation without the flag is "Not mapped. System memory
pages, only mapped by GPU page tables, not to the aperture segment"; with it,
"Mapped when resident"; and "Primary surfaces that don't have this flag set will
be mapped into the aperture only when being displayed." Every allocation of this
miniport prefers the aperture segment; its `Render` and `Present` take
allocations from the allocation list; and a standard or section-backed surface
gets the miniport's mapping of its pages only from `MapApertureSegment` (read
from the code). **That the missing content was in surfaces left without that
mapping is my reading of these three things and the result below; the run did not
identify the surfaces.**

**The run.** c03, round r0009, base b0004, three counted boots, one each: release
driver 6000 (the reference), then trial 2026.11.30.6322 (`main` at `13a2f2e1`,
clean), then 2026.11.30.6323 (the same tree plus the miniport change and a test
assertion; tree `a173d947`), both trials with `OSVGPU_INTERNAL_GPUMMU=1
OSVGPU_DIAGNOSTIC_DISPLAY_LOG=1`; each build script wrote its source record
before `make`. The two user-mode driver files have the same `.text`. Each boot:
the registry values, a `virsh screenshot` when idle, a repainting window, a
capture inside the session and a second screenshot. (In the reference boot my
start script hid the window, so that boot shows the idle desktop only.) The
miniport's display values were deleted after each install, before the shutdown.

| | 6322, without the flag | 6323, with it |
|---|---|---|
| wallpaper, desktop icons | black, none | shown |
| inside the windows, the repainting window's content | black (frames only) | shown (the moving square and the clock) |
| task bar icons, clock | several missing, no clock | all there |
| capture inside the session | the same black areas | the same content as the screenshot |
| `CreateAllocationOutFlagsWddm2Trace` (the last allocation's) | 21 | 32789 (21 plus bit 15) |
| `DxgkDdiSetVidPnSourceAddress` (display log) | segment 0, address 0 | segment 1, `0xc0000000` |
| `ApertureMapCallCountTrace`, before and after the window | 89, 136 | 586, 757 |
| `ApertureUnmapCallCountTrace` | 8, 8 | 195, 229 |
| `PrimaryBind*`, before and after the window | unchanged (600 pages, one address) | changed (2 pages, then 192, new addresses) |

Above the task bar (962,560 pixels), 6323's idle screenshot is **pixel for pixel
the reference boot's second screenshot** (`release-window.png`). The reference's
first one has another Windows Spotlight picture. In the task bar most pixels
differ slightly and 649 by more than 32 levels (590 in the weather widget, where both read -2°C Sunny but only 6323 shows the weather icon, and 59 in the clock's minute).
6322's idle screenshot is black in all 962,560.

**Not as expected:** 6322's boot also held `PrimaryBind*` values and counted
`MapApertureSegment` calls, although card #208 saw no `PrimaryBind*` in a
GPU-MMU boot after deleting the values and booting again. `PrimaryBind*` did not
change between 6322's two readings, and the install may have started the new
driver in the old boot, so these values cannot be dated to the counted boot. **So
this run does not show that no shared surface was bound without the flag**, only
that binds went on while the window ran with it and none was recorded without
it.

**Segment 0.** In 6323's boot every logged source-address call named the aperture
segment, so card #240's segment 0, address 0 form was not used. It is still
accepted in GPU-MMU builds. Whether to remove it is open.

All three boots at their last reading: Code 0, no minidump, bugcheck event,
application error or display/TDR event. Host `journalctl -k` over the slot's whole
use (15:25:54 to 15:36:32, 85 kernel lines): no `NVRM: Xid`; the same search over
16:25 to 16:26 on 2026-11-30 finds that day's Xid 31. Each boot also ran under a
live watch. No memory pressure and no provoked fault.

**Offline.** The legacy allocation-formats harness compiles the miniport's
`FlagsWddm2` statements with GPU-MMU off and on: the flag is set only with it on
(without the change the GPU-MMU form fails). `test-wddm-present-pitch` asserts the
default build leaves it unset. `test-wddm-stop` gained the two cases #270 listed
for the segment 0 form (segment 0 at the aperture's base address, and a primary
larger than the aperture, both refused); each code change they were listed for now
fails it.

**Not covered:** the card's suggested draw-and-read-back programs were not run;
D3D12 or any virtual-context submission with the flag; flips, MPO, a resolution
change, sleep and resume; aperture use under load (a GPU-MMU build now maps what
a default build maps); a second boot of either trial.
