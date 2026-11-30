# Over-committing the 256 MiB aperture: device removal, and one host GPU fault (card #81)

2026-11-30, slot `vgpu-round-c04`, round r0009, base b0004, release driver 2026.11.30.6000 (built from `80f2e2d4`).
The driver commits between `80f2e2d4` and `df47321f` do not change UMD residency or aperture paging, except GPU-MMU
code behind a switch that is off by default.

**Safety:** do not run a GPU-using over-commit case again until the follow-up card is fixed. One such run faulted the
host GPU (Xid 31), and the host is shared.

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
- Develop and prove these with offline replays first. A native over-commit run needs the miniport side settled.

## First piece of the follow-up (card #158, 2026-11-30): finding the owner of a faulting address

**This fixes none of the above.** Device removal and the host fault are as described, and the safety line at the top
still holds. Nothing was run on a guest; the checks are offline.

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
  also counts as queued. No guest has run this, so none of these values has been read.
- **The probe is opt-in above 96 MiB.** `test_d3d11_aperture_pressure` now defaults to 96 MiB (two instances stay at
  192 MiB) and refuses a larger GPU-using run without `--allow-overcommit`. Binaries built before this change still
  default to the dangerous 384 MiB.
