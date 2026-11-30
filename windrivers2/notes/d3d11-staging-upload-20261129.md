# D3D11 staging copies and CPU mapping: where the driver waits (2026-11-29)

## Paths in `osvgpu_umd_stub.c` and its `.inc` files (base `4170d3fc`)

| Call | What the driver does | Waits for the GPU when |
|---|---|---|
| `Map` of a staging texture or buffer | submits pending work, then a synchronized `LockCb` (`DonotWait` when asked) | the runtime lock decides |
| `CopyResource`, `CopySubresourceRegion` | submits pending work, locks source and destination, copies on the CPU, unlocks | either lock waits |
| the one exception: RGBA8/BGRA8, tiled to or from linear, subresource 0, both `DEFAULT` | 2D-engine copy packet | no CPU wait |
| `UpdateSubresource`, CPU-written buffers | renames the backing (card #7) | only at the backing limit, or a partial update over 64 KiB of a busy buffer |
| `UpdateSubresource`, tiled textures | submits pending work, write-only `LockCb`, tiles on the CPU | the lock waits |
| `GenerateMips` | `LockCb`, filters on the CPU | the lock waits |
| `ResourceIsStagingBusy` | reports pending references itself, else a `DonotWait` lock | never |

So an upload from a staging texture into a `DEFAULT` texture, the glyph-atlas
path, never takes the GPU copy: that path needs both resources to be `DEFAULT`.
It is a CPU copy between two synchronized locks.

Card #7 found natively that on this adapter `LockCb` waits even with
`IgnoreSync`, after a design that relied on it passed the offline mock and changed
nothing. That is why this card starts with a native measurement and changes no
driver path yet.

## The probe

`tests/test_d3d11_upload_cost.cpp` (`make d3d11-upload-cost-test`) queues about
60 ms or more of GPU work that samples an atlas, then times one call:

- `write`: `Map(WRITE)` of an unused staging texture, with and without
  `DO_NOT_WAIT`; copy from staging and `UpdateSubresource`, each into an unused
  texture and into the sampled atlas.
- `gpu-order`: `Map(WRITE)` of a staging texture that a queued copy still reads.
- `readback` (controls): `Map(READ)`, with and without `DO_NOT_WAIT`, of data the
  queued work produces.

Correctness is part of every run: uploaded bytes are read back, a draw queued
before an upload into the sampled atlas must see the old texels and one queued
after it the new ones, and a read map that succeeds must return finished data.
`--require-no-wait` fails the run if a `write` probe waits, reports an unused
staging texture as busy, or ran under too little load to tell.

## Offline check of the probe

Under Wine with `--warp` (wined3d on the software rasterizer, `--rounds 1`): all
nine probes report no wrong bytes; the six `write` probes do not wait; the three
others do. With the expected value of the before-upload draw deliberately
swapped, both sampled-atlas probes report a wrong pixel and the run exits 1. This
checks the probe, not our driver.

## Under the shell (what DWM and the shell actually do)

Signed trial 2026.11.29.5210 (`002816a5` plus the records below; no change to
any upload path), slot c02, three cold boots, each a logon and 180 s of Start,
Search, Settings and window drags. A "wait" is an operation that took 1 ms or
more; the records time the whole operation and do not prove what it waited on.
About 11,700 records per boot. Per boot:

| Operation | Count | Waits | Time in waits |
|---|---|---|---|
| **DWM copies between its flip buffers** (`DEFAULT` to `DEFAULT`, BGRA, bind `0xa8`), done by the CPU | 3620 to 3721 | 992 to 1058 | **13.7 to 13.9 s** (p95 19 ms) |
| DWM readbacks (`DEFAULT` to `STAGING`) | 357 to 362 | 169 to 177 | 1.4 to 1.5 s |
| `UpdateSubresource` into a resource the GPU had used (nearly all constant buffers) | about 2200 | 63 to 66 | 0.28 to 0.45 s |
| Copy from a `DYNAMIC` buffer into a used one (Settings) | about 120 | 12 | 0.14 to 0.30 s |
| Staging `Map` for write, with and without `DO_NOT_WAIT` | about 2800 | 6 to 13 | 0.01 to 0.10 s |
| Copy from staging into a texture the GPU had used (Direct2D atlases) | about 1320 | 0 to 3 | 0 to 0.04 s |

- **Write-only uploads are a small cost here**: about 0.5 to 0.7 s of waits per
  boot. The probe shows that they wait whenever GPU work is queued; in this
  shell use it mostly was not.
- **The large cost is a copy that no CPU reads.** DWM copies between flip
  buffers with `CopySubresourceRegion`. The driver copies on the CPU through two
  runtime locks, so DWM waits for the GPU in the middle of a frame.
- `map-write-nowait` also returned "still drawing" about 1300 times per boot,
  in several processes. The probe shows false busy results for idle textures;
  how many of these were false is not known.

Why the copy does not use the 2D engine: both the user-mode driver
(`osvgpu_copy_now`) and the miniport (`osvgpu_wddm_render_copy`) accept the GPU
copy only between a tiled and a linear surface. The encoder
(`osvgpu_encode_twod_rect`) takes either layout on both sides. Before relaxing
the two checks, confirm natively that the miniport has a GPU address and system
pages for flip primaries (a refused submission would remove DWM's device), and
note that Present still locks a destination the GPU copy wrote
(`osvgpu_wait_present_copy`), so part of the wait may move there.

To record (SYSTEM, on a disposable child): run `tools/upload_trace_arm.ps1`,
cold boot, use the shell, run `tools/upload_trace_report.ps1`. The driver writes
one event per staging Map, CPU or GPU copy, `UpdateSubresource` and
`GenerateMips` under keyword `0x2` of the presentation provider, and nothing
when no session listens. `ClearUnorderedAccessView` and resolves also lock and
are not recorded.

## Probe baseline

2026.11.29.5210, as the desktop user, 5 rounds; Windows WARP in the same guest,
3 rounds. Medians in ms; every run read back correct bytes. "copy" is the time
of the CPU copy that sets up the last three probes.

| Probe | Our adapter | WARP |
|---|---|---|
| map-write-staging-idle | 96.0 of 96.3, waited | no wait |
| map-write-staging-donotwait | 0.01, still drawing 5 of 5 | no wait, 0 of 3 |
| copy-upload-idle | 81.5 of 81.7, waited | no wait |
| copy-upload-sampled | 96.5 of 97.8, waited | no wait |
| update-texture-idle | 81.7 of 82.1, waited | no wait |
| update-texture-sampled | 81.9 of 82.9, waited | waited |
| map-write-staging-in-flight | copy 81.1, waited | waited |
| map-read-gpu-written | copy 81.7, waited | no wait (maximum 220) |
| map-read-donotwait | copy 81.2, waited; still drawing 5 of 5 | still drawing 3 of 3 |

**Every upload waits for all queued GPU work, including into memory the GPU has
never touched** (a staging texture it never used, a texture nothing samples), and
`DO_NOT_WAIT` calls such a staging texture busy. So the lock waits for the
context's work, not only for work that uses the allocation, as card #7 found for
buffers.

## What would remove the upload waits (not implemented, card #73)

1. **Allocations the GPU never used.** `osvgpu_make_resource_resident` sets
   `gpu_referenced` on every allocation handed to the GPU. A non-shared,
   non-presentable resource with that flag clear and a driver-owned `pixels`
   pointer can be read and written through that pointer without `LockCb`, as
   card #7 writes buffers. This covers staging upload textures (the CPU copy
   never hands them to the GPU), copies between two such resources, and
   `UpdateSubresource` on a texture before its first use.
2. **Allocations the GPU has finished with.** The flag never clears for
   textures. Clearing it needs the submission that last named an allocation and
   a completed-submission value (card #7 queues a CPU event per retired backing).
3. **Uploads into a texture still being sampled** (the glyph atlas between
   frames) need a GPU copy from the staging allocation, queued in order, or a
   renamed backing. The 2D-engine packet today requires two `DEFAULT` resources.

Only (3) helps an atlas that is updated while earlier frames still sample it.

## State

Measured, not fixed: no wait has been removed. This card (#9) covers the
measurement and its tools. Removing the upload waits, with the measurement after,
is card #73; DWM's copies between its flip buffers are card #72. The shell
figures come from `002816a5` plus these records, before later changes to main.
