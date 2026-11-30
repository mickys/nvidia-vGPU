# Shared surfaces and the aperture: a map trace, and two host GPU faults (card #96)

2026-11-30, slot `vgpu-round-c02`, round r0009, base b0004. **This does not fix card #96.** A command that names an
unmapped shared surface is still refused in `DxgkDdiRender`.

**Safety: do not run the miniport with a smaller aperture on a guest, or any other memory-pressure case, until the
coordinator lifts the ban.** Merging the first piece of "no GPU VA freed under a queued packet" (#201) is not enough;
its rest is #215. Any later run needs a plan agreed with the coordinator first. The one run below faulted the host GPU
twice (Xid 31), and the host is shared.

## What is in the tree

- `OSVGPU_INTERNAL_SHARED_MAP_TRACE` (default 0, `src/kmd/osvgpu_wddm_shared_trace.inc`). It covers standard and
  section-backed allocations only, and writes one `REG_BINARY` value, `SharedMapTrace`, to the driver's `Parameters`
  key: 19 32-bit words, named in the structure in that file.
  - At Render: such allocation-list entries, those with no backing or GPU address, and the calls with such an entry
    that returned `STATUS_INVALID_PARAMETER`.
  - At Patch: the same entries, with the unmapped ones and those with segment id 0.
  - Calls of SubmitCommand that have a context.
  - Aperture maps and unmaps, remaps to the same or another address, and unmaps while a submission that **Patch saw**
    naming the surface had not completed.
- The value is written at every such map and unmap, at every 64th Patch call, and at a refused Render. A new boot
  overwrites it at its first write, so it has to be read before a reboot.
- An offline fixture in `tests/test_wddm_c6_callbacks.c`: a COPY_COLOR that names a section-backed surface without
  backing or GPU address is refused, as source and as destination.

## The guest run

Trial 2026.11.30.6220, built from tree `326a2620fd8da6a18956c50e23615d46e8c84ef2` (`53a2bf60`, the trace, and a second
switch that set the aperture to 64 MiB), with both switches on. **The aperture switch has since been taken out.** It
redefined `OSVGPU_APERTURE_PAGE_COUNT` to `16384u` in a separate block after the definition in `wddm.c`; the replay
scripts read one-line definitions, so the definition itself must stay on one line. The build does not contain the GPU
VA history of card #158, which was merged during the run.

After a cold boot, the workload was card #6's scripted desktop use. I did not watch the host journal while it ran. The
coordinator saw the faults and hard-stopped the guest at 18:34:12.

### Host faults

Source: `journalctl -k` for 18:27:49 to 18:35:00 (6,494 kernel lines; the 16:25 fault of card #81 appears in a
control search). Process 1539267 is the `nvidia-vgpu-mgr` that started c02's mdev
(`d09191a1-9f2a-4b1e-aa85-1eb870637d73`) at 18:30:18.

| Time | Reader | Address | Fault |
| --- | --- | --- | --- |
| 18:31:54 | `GPCCLIENT_T1_9` (a texture unit) | `0x1_02383000` | Xid 31, `FAULT_PTE`, `ACCESS_TYPE_VIRT_READ` |
| 18:33:11 | `GPCCLIENT_PROP_0` | `0x1_119d7000` | Xid 31, `FAULT_PTE`, `ACCESS_TYPE_VIRT_READ` |

Both name channel `0x22`. The host journal for the two later boots that read the evidence has no `NVRM: Xid` line:
18:35:56 to 18:37:30 (10 kernel lines) and 18:38:23 to 18:40:09 (23 kernel lines). The coordinator captured these two
searches after the first review.

### What the guest showed

- The workload's step log goes on after the first fault: the same DWM process id at every step up to 18:33:05
  ("open calc"), which is its last line. The script logs a step once it is done. The first fault came about 1 s after
  "moves explorer" was logged, so while it was opening Settings; that opening was logged 24 s later, where each of the
  other app openings took 8 s. The second fault came about 6 s after the last line, when the script was due to be
  moving Calculator's window. (Host and guest clocks are taken to agree.)
- Application log: `ApplicationFrameHost.exe` stopped responding and was closed at 18:32:15. Its relation to the
  fault is not shown.
- The filtered System log of that boot has no `Display` and no bugcheck event. That boot ended without a clean
  shutdown (Windows dates its end 18:33:31), so a record written near the end may be missing. Whether dump files exist
  is unknown: listing them timed out in both later boots.
- `WddmAsyncTerminalTimeoutTrace`: head timeout number 2 of that adapter start, 174.4 s after boot, pending fence
  13443, completed 13442, GPGET 12 = expected 12, queue depth 2, submit active. This is the miniport's 5 s head
  timeout. It belongs to the faulting boot: it was read about 21 s into the next boot, and the boot before the faulting
  one lasted about 134 s. The faulting boot started at about 18:30:21, so 174.4 s is about 5 s after the second fault.
  The record of the first timeout was overwritten. A first timeout after the first fault, followed by a recovery, would fit, but nothing saved shows it.

### What the trace showed

Read after the cold boot, **before** the desktop use:

| Counter | Value |
| --- | --- |
| Render calls / shared entries / unmapped / refused with an unmapped entry | 1977 / 973 / 0 / 0 |
| Patch calls / shared entries / unmapped / segment id 0 | 216 / 78 / 0 / 0 |
| SubmitCommand calls with a context | 2260 |
| Maps / unmaps / remaps (same, new address) | 22 / 7 / 0, 0 |
| Unmaps with a Patch-seen submission pending | 0 |

**The counters from the desktop use are lost.** The guest was stopped without a reading, and the next boot overwrote
the value. So this run does not show whether any command was refused during the desktop use, or whether an unmap came
while a packet was queued.

**Patch does not see most submissions.** 216 Patch calls against 2,260 SubmitCommand calls here, and 200 against
1,880 in the next boot. Why is not known. Any check that learns from `DxgkDdiPatch` which surfaces a submission names
is therefore blind to most submissions; this includes the trace's own pending check, and it matters for #201.

## How this compares with the over-commit fault (cards #81, #158, #201)

**The fault signature matches**: Xid 31, `FAULT_PTE` on a virtual read, from a guest's vGPU, with the aperture under
pressure; the addresses are of the `0x1_xxxxxxxx` kind the miniport's GPU VAs have (a primary bind trace read in the
next boot was `0x1_0890_0000`); and the miniport's head timeout has the same shape (pending is completed plus one,
GPGET is the expected one, queue depth 2). One difference: here the desktop use went on after the first fault.

**The cause is not shown.** No saved record names the allocation that owned either address, or tells a freed address
from one that was never mapped. If an address was freed, the trace cannot say by which path (an aperture unmap of a
standard or section-backed surface, or DestroyAllocation). "A draw read a VA that had been unmapped under a queued
packet" is the leading reading, not a finding.

## Not answered, and what is next

- Why VidMm takes a surface out of the aperture while its device holds a residency reference.
- Whether VidMm always maps a surface again before a packet that names it **runs**. Both fixes on the card (a GPU
  address that outlives the mapping, or resolving at Patch) depend on it. Resolving at Patch also needs to know which
  submissions get a Patch call.
- The fix, and the card's 64 MiB desktop check. The native part waits for the coordinator to lift the ban, with a plan
  agreed first. SubmitCommand is only counted, so reading `SharedMapTrace` during a workload would still not show
  whether a surface is mapped again before its packet runs: that needs more instrumentation. A later run also needs
  card #158's `VaHistoryTrace` (it can show which recorded backing covered a faulting address; it is written only at a
  head timeout), a host journal watch that hard-stops the guest at the first Xid, and a way to read `SharedMapTrace`
  while the workload runs.
