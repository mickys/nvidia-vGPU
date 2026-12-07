# Over-committing the 256 MiB aperture: device removal, and one host GPU fault (card #81)

2026-11-30, slot `vgpu-round-c04`, round r0009, base b0004, release driver 2026.11.30.6000 (built from `80f2e2d4`).
The driver commits between `80f2e2d4` and `df47321f` do not change UMD residency or aperture paging, except GPU-MMU
code behind a switch that is off by default.

**Safety:** no over-commit, shrunken-aperture or other memory-pressure run on any guest until the coordinator lifts
the ban (`BRIEF.md`, 2026-11-30). A GPU-using over-commit run faulted the host GPU (Xid 31), and the host is shared.

## Probe

`tests/test_d3d11_aperture_pressure.cpp` (`make d3d11-aperture-pressure-test`). It creates 16 MiB BGRA8
render-target textures, clears each once, and keeps them all. `--no-clear` only creates them, so the user-mode driver
takes no residency reference. The binary that ran has SHA-256
`001b9ae1f611abd95e363b203747e68afc8e0faa7f0c7a1b913b883067aa6548` (single-instance runs; the committed source builds
to the same bytes). The two-instance run used an earlier build without `--no-clear`.

## What ran

| Run | Result |
| --- | --- |
| Two instances at once, `--mb 320 --hold 30` each (15:27) | Both devices removed (`0x887a0007`, DEVICE_RESET), at 224 and 240 MiB, about 5 s apart. No call over 3 s. No Xid. |
| One instance, `--mb 320 --hold 5 --no-clear` (16:24) | Passed: 20 textures, 320 MiB, worst call 43.6 ms. |
| One instance, `--mb 192 --hold 5` (16:25) | Passed: 12 textures, worst create+clear 434 ms. |
| One instance, `--mb 320 --hold 5` (16:25) | Device removed (`0x887a0007`) at 240 MiB. Host Xid 31. The next clean shutdown hung for 60 s. |

No minidump, no `MEMORY.DMP` and no bugcheck event in any boot.

The 40-60 s stall that card #81 describes did **not** reproduce on this build. Its cause is unknown.

## Why the device is removed

- `osvgpu_make_resource_resident` (`src/um/osvgpu_umd_stub.c:817`) takes one residency reference. Draws, copies,
  clears, Present and internal buffers all call it. Nothing calls EvictCb: the reference ends only when the allocation
  is destroyed (`:3793`, since #54, because an early EvictCb got the device marked hung).
- So one device's residency list grows to every live resource it has ever used on the GPU. WDDM 2 must have that
  whole list resident before the device's work can run. The aperture is the only segment with a commit limit
  (256 MiB, `src/kmd/wddm.c:174`, `:5486`).
- Evidence: a single process dies at 240 MiB; 192 MiB passes; 320 MiB that the GPU never uses passes.
- DxgKrnl ETL of the two-instance run: `VidMmTryOperation` fails 24 times with `0xc0000001` (294 succeed), in two
  groups, each after a MakeResident and ending in "WORKER_THREAD: Unrecoverable page in failure", then
  `VidSchMarkDeviceAsError` reason 12, then 14. VidMm was evicting in the same window (919 aperture unmaps).
  There is no ETL of the single-instance run, so the same path there is inferred, not traced.

## The invalid-NTSTATUS events are a different thing

All 385 "Driver returned an invalid NTSTATUS code" records carry `0xC00000BB` (STATUS_NOT_SUPPORTED). They repeat
about every 47 ms from the first millisecond of the trace, before any load, so they are not what fails the page-in.
The likely source is `osvgpu_wddm_calibrate_gpu_clock` (`src/kmd/wddm.c:13999`), which returns that status on every
valid call, and `CalibrateGpuClockTask` sits just before most of them. The trace does not name the DDI, so this is
not proven. The BuildPagingBuffer fallback returns the same status for operations other than map and unmap.

When reading this event with PowerShell, take `EventData1` as unsigned: casting it to `[int64]` fails on a
sign-extended status, and with `SilentlyContinue` the field just disappears.

## The host GPU fault (single-instance run)

Times are host time; guest and host clocks agree to about a second.

1. 16:23:56: vGPU manager pid 3578827 starts mdev `6f73ca47-45cd-4d06-ba4c-318e9c42bacc`, which is `vgpu-round-c04`.
2. 16:25:19.764, host kernel:
   `NVRM: Xid (PCI:0000:0e:00): 31, pid=3578827, name=nvidia-vgpu-mgr, Ch 0000000a, intr 00000000. MMU Fault:
   ENGINE GRAPHICS GPCCLIENT_T1_0 faulted @ 0x1_03f14000. Fault is of type FAULT_PTE ACCESS_TYPE_VIRT_READ`
   followed by 3015 lines of encoded `nvrm-nvlog` dump.
3. 16:25:19.786, vGPU manager: `Error 1 sending event index 0 for client c1d00001 object 00ff0002` (client
   `c1d00001` is the miniport's RM client).
4. Guest, `WddmAsyncTerminalTimeoutTrace` at 84.70 s after boot (about 16:25:24.7): first head timeout (the limit is
   5 s), pending fence 7799, completed 7798, GPGet 238 = expected 238, queue depth 2, submit active 1. The host
   consumed the GPFIFO entry and the packet never completed.
5. Guest System log: no display or TDR event (no id 4101), no LiveKernelReport, no WER report, no application error.
   The last record of that boot is qemu-ga's power-off request at 16:25:27.8. The shutdown did not finish within
   60 s and the guest was powered off hard. The two-instance run caused no Xid, and a shutdown long after it was
   clean in 6 s.

No other Xid followed, and the other guests kept running.

The miniport saw no fault notification of its own: its first record is its own 5 s timeout. The trace does not show
whether DxgKrnl called ResetEngine afterwards. Whether this run's removal came from the paging failure or from the
engine timeout cannot be told from what was recorded.

## What could be at 0x1_03f14000 (not established)

The address is inside the range the driver's GPU VAs come from (the VAs in the registry traces, read in the following
boot, lie between `0x1_0010_0000` and `0x1_0D0C_0000`). No log maps VAs to allocations over time, so the owner is
unknown.

The reader is a texture unit. The probe's clear uses ROP clear methods (`osvgpu_encode_c997_linear_color_clear`) and
samples nothing, so the faulting draw was probably another client's, most likely DWM composing. A read of an unmapped
page then means a VA was freed, or never mapped, while a sampling draw still used it. Places to check, in order:

1. `DXGK_OPERATION_UNMAP_APERTURE_SEGMENT` frees the GPU backing and VA of standard and section-backed allocations
   (shared surfaces, primaries) at once (`src/kmd/wddm.c:13226`). Over-commit is what makes VidMm unmap. The
   miniport writes VAs into the DMA buffer in DxgkDdiRender and does not itself check its queued packets before
   freeing; it relies on VidMm having waited for them. Whether VidMm does, for an allocation that has no residency
   reference or belongs to a device being torn down, is not shown.
2. DestroyAllocation frees the VA (`src/kmd/wddm.c:9239`) with the same reliance on VidMm, with a device in error.
3. A page-in that failed: DWM's own surfaces may have lost their backing, with a draw naming them already built.

## Directions for the fix (not tried)

- UMD residency management: keep a per-device budget, evict the least recently used allocations only after the fence
  of their last use has retired, and make them resident again before the next use. A resource set that cannot fit
  must fail with E_OUTOFMEMORY at the call that causes it. The D3D9 path (`make_allocation_resident`) holds
  references the same way.
- Miniport: never free a VA that a queued or running packet names (defer the free until that fence retires), or prove
  from VidMm's contract and a replay that it cannot happen.
- A larger aperture moves the limit but fixes neither (#58 went from 64 to 256 MiB).
- Develop and prove these with offline replays first. A native over-commit run needs the miniport side settled, and
  may happen only after the coordinator lifts the ban.

## First piece of the follow-up (card #158, 2026-11-30): finding the owner of a faulting address

**This fixes none of the above.** Device removal and the host fault are as described, and the safety line at the top
still holds. The piece was handed in with offline checks only; card #209 later read two of its values on a guest
(below).

- **GPU address history in the miniport** (`src/kmd/osvgpu_wddm_va_history.inc`). The last 256 events of allocation
  backings: each map, and each free just before the host is asked (so a free the host refuses appears again when it is
  retried). A record holds the range, the mapping's serial, the time, whether the allocation is standard,
  section-backed or primary, and the miniport's queue at that moment: its depth and the oldest and newest fence.
  Channel pages, compute aliases and GPU-MMU mappings are not recorded.
- **Where to read it** (the driver's `Parameters` registry key):
  - `VaHistoryTrace`: the whole ring, written by the same worker as the terminal head-timeout record, so once per
    completion-timer lifetime and only on a head timeout (the first thing the miniport saw of the #81 fault, 5 s after
    it). `tools/va_history.py <file> --address 0x103f14000` prints the kept records that covered an address. A fault
    that never stalls the queue writes no history.
  - `VaFreeWhileQueuedCountTrace` and `VaLastFreeWhileQueuedTrace`: how many times the miniport has asked the host to
    free a recorded address while it had packets queued, and the last such record. **These are requests, not completed
    frees:** each is counted before the host answers, so a refused one counts although nothing was given up, and its
    retry counts again. The count in memory includes every such request, but the registry is written only from
    DestroyAllocation and from a standard or section-backed aperture unmap: a request made elsewhere (a primary rebind,
    say) reaches it only at their next call. Two of those callbacks running at once can each take its snapshot and then
    write in the opposite order, which leaves the older count, or a count and a last record from different snapshots, in
    the registry until the next change. Nothing is written while the count is zero, and the values stay across boots, so
    delete them before a run that is meant to read them.
- **What these values can show.** The miniport cannot tell which allocations a queued packet names, so a free requested
  with packets queued is not by itself a free of an address in use; VidMm may well have waited for every packet that
  names it. A history with no such request would show that for none of the recorded backings was a free asked of the
  host while any packet sat in the miniport's queue. It says nothing about the addresses that are not recorded, or about
  packets DxgKrnl has built and not yet submitted. A head packet that has finished on the GPU but is not yet retired
  also counts as queued.
- **On a guest (card #209, 2026-11-30):** c04, trial 2026.11.30.6407, a default build of `d1bb7331` (without card
  #201's wait), a safe workload only, one run. About a minute after the boot `VaFreeWhileQueuedCountTrace` read 16:
  **16 free requests** made with packets queued as of the last export, not 16 completed frees.
  `VaLastFreeWhileQueuedTrace` decoded as one such request, for a section-backed allocation, 19.86 s into the boot with
  1 packet queued (with `va_history.py`'s record layout and formatter; its command line reads only the whole history).
  The record does not say whether that packet used the allocation. Both values were then deleted, and one D3D11 test
  run left no new value. **`VaHistoryTrace` was not produced** (no head timeout), so the ring, with its map records,
  has still not been read from a real kernel.
- **The probe is opt-in above 96 MiB.** `test_d3d11_aperture_pressure` now defaults to 96 MiB (two instances stay at
  192 MiB) and refuses a larger GPU-using run without `--allow-overcommit`. Binaries built before this change still
  default to the dangerous 384 MiB.

## Second piece (card #201, 2026-11-30): a free waits for the DMA that may list the allocation

**Offline only. No guest has run this second piece, and it is active in default builds.** The device removal under
over-commit is as described above: this changes nothing in the user-mode driver. The ban on memory-pressure runs on any
guest stays until the coordinator lifts the ban; merging this piece does not end it.

**What it does.** `DxgkDdiRender` and `DxgkDdiPresent` give each DMA buffer a number, write it into the DMA private
data and onto every allocation in the buffer's list (Present: the source, and the destination of a copy or a fill).
`SubmitCommand` copies it into the queued packet. Before the miniport frees a GPU address, in `DestroyAllocation`,
in the aperture unmap of a standard or section-backed allocation and in the primary rebind, it waits until no queued
packet has a number at or below the allocation's newest one. A packet with a newer number cannot have listed it.

- An allocation no DMA buffer has listed, or one whose users have retired, is not waited for. When VidMm has waited
  for every packet that lists an allocation, as its contract says, and packets retire in the order they were
  rendered, there should be nothing to wait for. The completion timer notifies DxgKrnl before it takes the packet off
  the queue, though, so a free that arrives in between can still sleep for a moment. A buffer rendered earlier and
  still queued behind the allocation's last user (another context's, say) is waited for although it may not name it.
- A packet without a number (a virtual submission with GPU-MMU, or a private record nothing tagged) may name
  anything, so it is waited for. The private data is zeroed before each Render and Present, so a record cannot carry
  a stale number. One exception since card #215: a virtual packet held back at its turn (below).
- The wait is outside `escape_mutex`, which an engine reset takes, sleeps 1 ms at a time and gives up after 2 s, under
  the 5 s DxgKrnl gives a driver to leave a callback before a TDR bugcheck. It also gives up at once when the queue
  is terminal or in reset. **Then the free goes ahead as before.**
- **What the two counters count is wait episodes in a callback, not frees.** `VaDrainWaitCountTrace` goes up by one
  each time one of the three callbacks finds a possible user queued, whether or not it then sleeps.
  `DestroyAllocation` waits once, for the newest use among all the allocations of its call, and an episode counts even
  when no free follows (`STATUS_DEVICE_BUSY`, or the host refuses the free). `VaDrainGaveUpCountTrace` counts the
  episodes that ended with a possible user still queued, including one cut short by a reset, although that free then
  queues behind the reset on `escape_mutex`. Both are written when they change and stay across boots.

**So the address can still be freed under a queued packet** when the queue does not retire within 2 s or cannot
retire. A hung channel that may still be reading is exactly such a case. Stop is another limit:
`osvgpu_wddm_stop_graphics_completion` empties the queue without proof that the GPU has stopped, and a free after it
would neither wait nor count as given up. No free is expected there (StopDevice should run alone, and the BAR is
unmapped when it returns); this was not verified. Also not covered: DMA DxgKrnl has built but not submitted (VidMm's to order), a preempted buffer submitted
again after the address changed (Render, not Patch, writes the addresses), and anything a buffer names without
listing it. By reading each Render and Present function, the addresses they write belong to listed allocations or to
the driver's own buffers, which these three paths do not free; this was not proven mechanically.

**It does not explain the Xid.** The owner of `0x1_03f14000` is still unknown. This closes the first two places
listed above only as far as the limits say, and does nothing about the third (a draw naming a surface that never got
its backing).

**Offline checks.** `test_wddm_present_pitch` runs the real numbering, Render wrapper, wait and DestroyAllocation:
which packets are waited for, the 2 s limit, a terminal and a resetting queue, no spin lock or fast mutex held while
sleeping, and, at every free its fake host sees, no queued packet that may list the allocation. A copy through the
real Present wrapper tags the buffer and both surfaces. The legacy allocation-formats harness runs the real aperture
unmap and primary rebind and requires the wait for that allocation, without `escape_mutex`, before each free. The C6
replay checks that `SubmitCommand` queues the buffer's number. Not run by any test: the two entries in the DDI
table, the registry writes of the two counters from a real kernel, and the wait against a real completion timer
(the replay's sleep retires the packet itself, so that the completion timer and DxgKrnl's notification make
progress while a paging callback sleeps is assumed, not shown).

## Step 1 on a guest, no memory pressure (card #219, 2026-11-30)

#201's own commit, `90f993a3` (clean tree, recorded by the trial script before the build), default switches, signed
trial 2026.11.30.6127, slot c01, round r0009, one cold boot after the install. A live `journalctl -k -f` watch for
`NVRM: Xid` ran on the host from before the guest started, under #201's stop rule; nothing stopped the run. The only
workload besides the desktop was `test_d3d11_byte_targets`: `PASS checks=220 failures=0`.

| Read (seconds after boot) | `VaDrainWaitCountTrace` | `VaDrainGaveUpCountTrace` | `VaFreeWhileQueuedCountTrace` | `WddmAsyncTerminalTimeoutTrace`, `VaHistoryTrace` |
| --- | --- | --- | --- | --- |
| first, before clearing (25) | absent | absent | 14 | absent |
| after clearing all of them (28) | absent | absent | 15 | absent |
| after the test (59) | absent | absent | 15 | absent |

- **No wait episode and no give-up was recorded** up to 59 s after boot, although the driver counted 15 free requests
  made with packets queued (#209's counter). That count is kept in the driver and written when it changes, so it came
  back after the clear; it did not change during the test. Which condition spared the wait in those requests was not
  recorded.
- Step 1's pass conditions held: Code 0 before and after the test, the desktop on both screenshots, no recorded head
  timeout, no minidump, no bugcheck 1001, no display or TDR event, and no `NVRM: Xid` in the host's journal for the
  run (27 kernel lines; the same search over 16:25 to 16:26 finds that day's Xid 31). The guest then shut down
  cleanly. Values were not read after the last read, so frees during the shutdown are not covered.

**Not shown:** the wait has not been seen to run on a guest, and nothing here shows that it prevents a fault. This was
no pressure step. The memory-pressure ban stands until the coordinator lifts it.

## Third piece (card #215, first piece, 2026-11-30): a held virtual packet is not waited for

With `OSVGPU_INTERNAL_GPUMMU=1` only (off by default). Card #174 holds back a queued virtual packet whose address
space has failed, or whose RPC reply was lost, when its turn comes. It stays at the head until its fault report,
when the head's time is up, about 5 s later. It had no DMA number, so in that time a free of any address a DMA buffer
had used slept up to 2 s, gave up, freed anyway and raised `VaDrainGaveUpCountTrace` (found in the #174 review; that
wait was not run).

When a queued virtual packet's start fails at its turn, it now gets the DMA number `~0`, which the predicate never
matches. **Why it cannot read the address:** every failure of the virtual start returns before a GPFIFO entry is
written, and publishing has no failure path. By the call sites, a packet is started only when it is submitted (and is
removed if that fails) and when the one ahead of it retires; a held head does not retire, so it is not started again.
That is read from the code.

**Unchanged:** packets queued behind a held head still count, as does a running virtual packet; once the fault makes
the queue terminal, a free gives up at once, and counts, while any of those remain. A packet of the other kinds whose
queued start fails is waited for as before.

**Offline.** `make test-wddm-virtual` (not part of `make test`), `virtual_queued_recheck`, for a failed space and for
a lost reply, with the real submission, completion path and predicate: a free would wait while both packets are
queued, not once the second is held back, and again once a packet is accepted behind it (failed space). It fails when
the held packet is not marked, and when virtual packets are ignored altogether. The wait function itself was not run
on a held head in this piece (card #272 since runs it offline; see the last section), and nothing ran on a guest. The
memory-pressure ban stands.

### #215 on a guest with GPU-MMU, no memory pressure (card #258, 2026-12-01)

Signed trial 2026.11.30.6134 with `OSVGPU_INTERNAL_GPUMMU=1` from `52eb50a9` (`main` as it was, with #215 and #240;
clean tree, recorded by the build script before the build). Slot c01, round r0009, one install and one cold boot after
it, under a live `journalctl -k -f` watch on the host, separate from the session script, with a hard stop at the first
`NVRM: Xid`; the script would also have stopped on a recorded head timeout, a bugcheck or event 4101. No memory
pressure and no provoked fault.

| Read (seconds after boot) | `VaDrainWaitCountTrace`, `VaDrainGaveUpCountTrace` | `VaFreeWhileQueuedCountTrace` | `WddmAsyncTerminalTimeoutTrace`, `VaHistoryTrace` |
| --- | --- | --- | --- |
| before the test, then all cleared (36) | absent | 6 | absent |
| after the test (59) | absent | absent | absent |

- Boot: device code 0; `explorer`, `dwm` and the signed-in user were there. **The console picture is incomplete**, as
  card #270 describes for GPU-MMU builds: in both `virsh screenshot` captures (after the boot, after the test) the
  task bar with Start and Search is drawn, the rest of the screen is black and task bar icons are missing. The first
  capture has no clock; the second has one.
- One ordinary Direct3D 11 test, `test_d3d11_byte_textures` on the vGPU by name (feature level 10_1; draws, copies,
  updates and readbacks): `PASS checks=43 failures=0`. It was not run on WARP in this session.
- **`VaDrainGaveUpCountTrace` and `VaDrainWaitCountTrace` stayed absent.** `VaFreeWhileQueuedCountTrace` did not come
  back after the clear, so the driver wrote no new count of it between the clear and the second read. Nothing was read
  after that read; the shutdown that followed is not covered.
- At the last guest readings: code 0, no minidump, bugcheck 1001, application error or display or TDR event, no
  `RpcFailureTrace`. Clean shutdown. `journalctl -k` over the run window (47 kernel lines, the same count as the live
  watch) has no `NVRM: Xid`; the same search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. The child was
  then reset to the base and shut off.
- **No virtual submission was run: I found no record of one on any guest.** The guest program for one,
  `test_wddm_virtual_native`, has one recorded run that tried to make a virtual context: card #167's, before card
  #182, which failed at `D3DKMTCreateContextVirtual`. #182's later runs of it (trials 6224 and 6225, `--map-only`)
  only mapped memory, with no virtual context and no submission. It was not run here. A first virtual submission
  belongs to card #175, which is blocked and carries a review's request to check the host's behaviour with
  overlapping mappings before one is made. The `GpuVa*` traces were not read.
- **Not shown:** #215's changed path, a virtual packet held back at its turn, did not run; it stays offline only. No
  wait episode was recorded, so the wait has still not been seen to run on a guest. The memory-pressure ban stands.

## Fourth piece (card #255, 2026-12-01): the wait is asked with real DMA numbers on a guest

#219 saw no wait and could not tell whether numbers reach allocations at all. **This adds a record, changes nothing in
the wait, and applied no memory pressure.** The ban stands.

**The record** (`OSVGPU_DIAGNOSTIC_VA_DRAIN_TAG=1`, new, default 0; `src/kmd/osvgpu_wddm_va_tags.inc`). Each call of
`osvgpu_wddm_drain_va_users` (one per callback about to free: DestroyAllocation, the aperture unmap of a standard or
section-backed allocation, the primary rebind) is counted before it waits, under the queue's lock: all calls; those
with a DMA number (`tagged`: the allocation, or the newest of a DestroyAllocation call, had been listed by a numbered
buffer); of those, the ones with any packet queued, and the ones with a queued packet that might have listed it (the
wait's own predicate). It also keeps the newest tagged call's number and the last number handed out then. A call
writes it to `VaDrainTagTrace` when its clock reading is a second or more past the one saved by the last such write.
That limits the writes of calls that follow one another; it is not "at most once a second": the clock is read before
the lock is taken, so a call that gets the lock with an older reading than the saved one writes again (the unsigned
difference wraps; the review showed the extra write by setting the saved time ahead of the clock), and the write is
made outside the lock, so an older copy can land last. A value is the counts as one call copied them, which need not be
the newest. `VaDrainTagStopTrace` is written as the adapter leaves D0 and in StopDevice. With default switches the
miniport is byte for byte the one built without this change.

**Offline.** `test_wddm_present_pitch` built with the switch checks the counts over its existing wait cases and then
the write cadence, a queue with only newer buffers, a call without a number and the stop copy; eight changes to the
record each fail it. `test-wddm-stop` with the switch checks that StopDevice asks for the last copy once (the
power-state callback is not in that replay). With the switch the miniport builds, with GPU-MMU off and on, and
`test-wddm-c6-callbacks`, `test-wddm-virtual` and `test-wddm-gpuva-host` pass.

**Guest.** c02, base b0004: reset, release driver, then trial 2026.11.30.6238 (default switches plus this one; the
package log records `80a45151` plus the staged files before `make`; archived tree `8e3daa4b`, which on that base held
this change's miniport sources; the miniport has changed upstream since, with cards #248, #251 and #250) installed. The
first start after the reset went off by itself during boot and was started again; the reset's own output was not saved.
The drain values were deleted, the guest was shut down and cold booted; that boot is the one counted. #219's
workload, `test_d3d11_byte_targets`, as the signed-in user: `PASS checks=220 failures=0`.

| `VaDrainTagTrace`, counts since the driver started | as written 36 s after boot, before the test | 75 s after boot, after it |
| --- | --- | --- |
| calls of the wait | 297 | 635 |
| with a DMA number | 194 | 289 |
| of those, with a packet queued | 19 | 49 |
| of those, with a queued packet that might list the allocation | **0** | **0** |
| newest tagged call's number / last number handed out then | 2276 / 2287 | 3724 / 4332 |
| `VaDrainWaitCountTrace`, `VaDrainGaveUpCountTrace` | absent | absent |
| `VaFreeWhileQueuedCountTrace` (requests, counted per address) | 32 | 87 |

No head-timeout record and no `VaHistoryTrace`. A second cold boot, read about 22 s after it, showed the same picture
(221 calls, 125 with a number, 9 of them with a packet queued, 0 with a possible user).

**What it shows.** DMA buffers get numbers on a guest and the numbers reach allocations: 289 frees asked about a
numbered allocation, 49 of them while packets were queued, and in none of those was a queued number at or below the
allocation's. So in this run the missing wait was not for want of tags, at least in those calls.

**What it does not show.** The other 346 calls carried no number: allocations no buffer had listed, or a tag that was
missed; the record cannot tell these apart, so it does not show that every listed allocation is tagged. It says nothing
about #219's own run (another build and boot). **The wait itself has still not been seen to run on a guest**, and
nothing here shows that it prevents a fault. **Frees during shutdown are still not covered:** after the counted boot's
clean shutdown there was no `VaDrainTagStopTrace`. There was also no `StopDeviceTime100nsTrace`, which the driver
writes beside every StopDevice status; an undated `StopDeviceStatusTrace` of 0 was there from the first reading on, and
the newest dated stop record was a RemoveDevice of 2026-11-27, older than this child. Each power-state call writes one
record: `AdapterPowerD0Trace`, `AdapterPowerTransitionTrace` or `AdapterShutdownResetTrace` for the adapter,
`ChildPowerD0Trace`, `ChildPowerTransitionTrace` or `ChildShutdownResetTrace` for a child. On the second cold boot a
search of the driver's Parameters key for names beginning `Adapter` or `Child` (and the stop, remove and restart
records) found none of these; the only `Child*` values were the child-relations ones. Whether Windows made neither the
StopDevice nor the power-state calls, or their writes were not kept, is not known. One counted boot.

**Health.** The searches differ between the two cold boots. Counted boot: device Code 0, no minidump or `MEMORY.DMP`
and no bugcheck event, searched before the first reading and again after the second; no display or TDR event since
boot, searched after the second. **Application error events were not searched on the counted boot.** Second cold boot,
after its reading: the same searches with the same results, and no application error event since boot. The three
requested shutdowns were clean; the child was then reset to the base. Host `journalctl -k` from
14:57:00 to 15:01:52 (44 kernel lines, also watched every 2 s while the scripts ran): no `NVRM: Xid` (the search over
2026-11-30 16:25 to 16:26 finds that day's Xid 31).

## Fifth piece (card #272, first piece, 2026-12-01): the wait itself on a held head, offline

**Test only; the driver is unchanged.** `make test-wddm-virtual` now takes `osvgpu_wddm_drain_va_users` and its time
limit from `wddm.c`, as it already took the wait's predicate, and `virtual_queued_recheck` calls it, for an allocation
last used by DMA buffer 1, on the queues the real submission and completion code leaves. The replay's delay stub moves
the clock 1 ms for each of the wait's sleeps where a case asks for it; any other sleep still ends the process. Nothing
else runs during a sleep in these rows (card #295 added one case where something does: the next section), so in them no
queued packet retires while the wait is in it.

| queue | completion state | 1 ms sleeps | wait counted | give-up counted |
| --- | --- | --- | --- | --- |
| the held packet alone (failed space, and lost reply) | `MARKERS_MATCHED` | 0 | no | no |
| failed space, a packet accepted behind the held one | `MARKERS_MATCHED` | 2000 | yes | **yes** |
| failed space, after the fault report, both still queued | `TERMINAL` | 0 | yes | **yes** |
| lost reply, after the fault report, the held packet alone | `TERMINAL` | 0 | no | no |

Each row also checks that each of the two registry traces is written exactly where its count rises. So the held packet
by itself no longer delays a free, here through the wait and not only its predicate. **In the two rows with a give-up
the wait returns with a packet queued that its predicate counts as a possible user, and by the code its caller then
frees.** Those are two of the open give-up paths. Neither is fixed here: both move, with the rest of card #272's
list, to card #295. The test records today's behaviour, so a change that closes one has to change these cases. Five
changed copies of the wait each fail them: a terminal queue not taken as stuck, a 4 s limit, a give-up not counted,
never waiting, and a wait counted with nothing queued for it. The delay stub also ends the replay at 10,000 sleeps, so
a wait without a time limit fails it.

**Not shown:** what happens when a packet retires during the wait (the present-pitch replay covers that on a queue it
writes itself), a resetting queue with a held head (card #295 added both: the next section), and anything on a guest.
The memory-pressure ban stands, and no guest ran.

## Sixth piece (card #295, first piece, 2026-12-01): a retirement during the wait, and a resetting queue, offline

**Test only; the driver is unchanged.** The two held-head cases the fifth piece left out are added to
`virtual_queued_recheck` in `make test-wddm-virtual`. **Over-commit still removes the device, and no give-up path is
fixed.** The rest of card #295's list, including the give-up paths, is open on card #313.

**A retirement during the wait** (failed space, and lost reply). A and B are queued, A running. The wait is called for
an allocation last used by DMA buffer 1, and during its third sleep the replay's delay stub runs a hook: the stand-in
GPU finishes A and the completion timer routine runs. That routine retires A and holds B back, which gives B the "never
started" mark. The wait looks again, finds no possible user, and returns after 3 sleeps: a wait counted, no give-up. The
hook runs on the waiting thread, from inside the stub, with no lock and no mutex held: **there is no second thread**, so
this shows what the loop does when the queue changes between two looks, and nothing about two processors racing.

**A resetting queue** (failed space, with the packet accepted behind the held one). The replay **sets** the completion
state to `RESETTING` on the queue the fifth piece's 2 s row leaves, calls the wait, and sets the state back. **No reset
runs.** The wait returns without a sleep and counts a wait and a give-up, and by the code its caller then frees with
that packet still queued. This is today's behaviour and another open give-up path; the test records it.

Four changed copies of `wddm.c`, each run through `test-wddm-virtual`, once with the new test files and once with those
of `d960e80a`:

| change in the copy | old test files | new test files |
| --- | --- | --- |
| the queue is looked at on the wait's first turn only | passes | fails |
| every wait counted and traced as a give-up | passes | fails |
| a resetting queue not taken as stuck | passes | fails |
| a held virtual packet not marked "never started" | fails | fails |

This is about this one test only; I did not run the other replays on the changed copies. **Not shown:** anything on a
guest (the memory-pressure ban stands, and no guest ran), a real reset while the wait sleeps, and the one chain of
Render, Submit and a free in a single replay.
