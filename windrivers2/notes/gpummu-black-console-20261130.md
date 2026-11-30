# A GPU-MMU boot's black console: what was seen, and what is still open (card #208)

2026-11-30, slot `vgpu-round-c02` (vGPU-only `ramfb` display), round r0009, base b0004. Diagnosis only; **nothing is
fixed, and the cause is not shown**: it is narrowed to the display path below. Trials 2026.11.30.6231 (default) and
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
