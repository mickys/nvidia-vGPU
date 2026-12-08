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

The Rust `trace_reports::upload_csv` collector replays the tracerpt export from
an upload ETW session. The driver writes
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

## No lock for allocations the GPU never used (card #73, first step, 2026-11-30)

Item 1 above is implemented, and the never-used half of "Allocations the GPU has
finished with" for renamed buffers follows from it. `osvgpu_cpu_owned` is true
for an allocation with the driver's own pages that the GPU was never given
(`gpu_referenced` clear) and that nothing outside the device can reach: not
shared, opened, presentable or a flip primary. For such an allocation the driver
uses its own pointer instead of `LockCb` in:

- a write-only `Map` of a staging texture (not one with a mip chain in a linear
  layout); with `DO_NOT_WAIT` it is not busy;
- either side of a CPU copy (`CopyResource`, `CopySubresourceRegion`);
- `UpdateSubresource`, tiled and linear.

Read maps, `GenerateMips` and `ResourceIsStagingBusy` are unchanged.
`OSVGPU_DIRECT_UPLOAD=0` in the process environment brings the locks back. The
staging replay checks the lock path with the switch off and has a case for the
default path.

Native, signed trial 2026.11.29.5141 (`e6a2f421` plus this change), slot c01, one
boot, `test_d3d11_upload_cost --rounds 5`, first by default and then with the
switch set to 0. Medians in ms; no wrong bytes in either run.

| Probe | Default | `OSVGPU_DIRECT_UPLOAD=0` |
|---|---|---|
| map-write-staging-idle | 0.016, no wait | 96.7, waited |
| map-write-staging-donotwait | 0.008, not busy | still drawing 5 of 5 |
| copy-upload-idle | 0.010, no wait | 81.5, waited |
| update-texture-idle | 0.011, no wait | 80.9, waited |
| map-write-staging-in-flight | 0.009, no wait | waited |
| copy-upload-sampled | 95.4, waited | 96.2, waited |
| update-texture-sampled | 81.7, waited | 81.0, waited |
| map-read-gpu-written, map-read-donotwait (controls) | waited | waited |

One pass of shell use (Start, Search, Explorer, Settings, Task Manager, Paint,
Calculator, Photos, Terminal, Edge, window moves, task view) on the same boot
kept one `dwm.exe` process and logged no application error or hang. It is not a
visual check. The shell records of this note were not repeated, so what the
change saves in shell use was not measured; before it, the write-only waits
there were 0.5 to 0.7 s a boot.

**Compute dispatch (card #97).** The review found that the compute-prepare
dispatch was the one submission that did not call
`osvgpu_make_resource_resident`, so its storage buffer stayed "never used" and a
later CPU write would have skipped the lock while the GPU might still write. It
now calls it for both allocations. The path runs only under the test switch
`qualify_compute_prepare`, so no shipped build was affected. The offline replay
now fails without the call, and also checks that a real draw, not the test, ends
the CPU's ownership of the texture it samples. No native run: the path cannot
run in the guest.

## Uploads into textures the GPU has used (card #109, first step, 2026-11-30)

Item 3 above, as a queued GPU copy (`osvgpu_umd_upload_ring.inc`). For a
single-mip RGBA8 or BGRA8 texture of default usage that the GPU has been given,
`UpdateSubresource` and a copy from texels the CPU may read without a lock now
write one of eight private 512x256 linear surfaces for that channel order and
queue a `COPY_COLOR` into the texture. Draws queued earlier still see the old
texels and later draws the new ones. A surface is written again only after an
event queued behind its copy has signalled; with all eight outstanding the CPU
waits for the oldest copy only. A larger rectangle, another format, a mip chain
or array, a shared or presentable texture, or `OSVGPU_DIRECT_UPLOAD=0` takes the
lock as before.

**Opened textures (card #153).** Until then that was true only where the shared
or presentable texture was created. One opened with `OpenResource` (another
device's shared surface, a standard surface or the primary) carries none of the
creator's misc or present flags, so once the GPU had used it, it took the ring.
The eligibility test now refuses the three opened pitch origins, in default
builds. No wrong picture or fault from the old behaviour was seen: the CPU wrote
only the ring surface and the copy was queued like a draw.
`test_umd_upload_ring` opens one texture of each origin and requires the lock,
with a control that the same texture takes the ring when only its origin is
changed.

Native (card #157): signed trial 2026.11.30.6304 (`main` at `9f8fb687`, default
switches), slot c03, `test_d3d11_upload_cost --rounds 5`, then the same with
`--opened`, where the atlas is a legacy shared texture that a second device in
the process creates (no keyed mutex) and the probing device opens. Both atlases
are pitch-linear. Medians in ms, with the load still running:

| Probe | Local atlas | Opened atlas |
|---|---|---|
| copy-upload-sampled | 0.129, no wait | 95.8, waited |
| update-texture-sampled | 0.123, no wait | 81.2, waited |

The ring does not wait for queued draws, so the opened atlas was locked. The
driver's upload events (session started live)
show it. A copy event is named `copy-gpu` when the call queued a GPU copy: the
5 copies into the local atlas after the GPU had used it were `copy-gpu` (at most
0.9 ms), the 5 into the opened atlas `copy` (82 to 97 ms), so no ring copy was
queued for them. An `update` event does not name its path: all 5 timed updates
of the opened atlas took over 80 ms, none of the local one over 8 ms.
No byte was wrong in either run: draws queued before and after each upload, the
atlas read back, and, with `--opened`, the creating device's view. Windows WARP
in the same guest passed `--opened` too. An opened primary or standard surface
was not run, nor one opened from another process, nor an NT-handle or
keyed-mutex share. No control run of a driver without the change was made.

**More kinds of opened textures (card #162).** `test_d3d11_upload_cost` gained
`--opened-keyed` (a keyed-mutex share), `--opened-nt` (an NT handle with a keyed
mutex, opened with `OpenSharedResource1`), `--cross-process` (this process
creates a legacy shared atlas and a second one, started with `--open-handle`,
runs the probes on it; the creator then reads the last contents back), `--bgra`
(B8G8R8A8 textures from feature level 10_1 devices, shares bound as render
targets too, as in `test_d3d11_shared_cost`) and `--share-matrix`. Exit 4 means
making or opening the share failed.

Native: signed trial 2026.11.30.6218 (`main` at `8fc1afd3`, default switches),
slot c02, `--rounds 5`, each mode under a live session of the driver's upload
events, once with R8G8B8A8 from feature level 10_0 (a keyed share binds
`SHADER_RESOURCE` only; an NT one also `RENDER_TARGET`) and once with `--bgra`.
All ten runs pass with no wrong byte:

| Atlas | Sampled copy / update | Copy events into the used atlas |
|---|---|---|
| local (controls) | no wait, 0.1 to 0.2 ms | 5 `copy-gpu` |
| legacy share, second device of the process | waited, 96 to 97 / 82 ms | 5 `copy` of 81 to 124 ms, no `copy-gpu` |
| keyed-mutex share | waited, 96 / 81 ms | 5 `copy` of 81 to 97 ms, no `copy-gpu` |
| NT handle with keyed mutex | waited, 96 / 82 to 83 ms | 5 `copy` of 82 to 99 ms, no `copy-gpu` |
| legacy share opened by a **second process**; creator's view right | waited, 96 / 81 to 82 ms | 5 `copy` of 81 to 97 ms, no `copy-gpu` |

`--share-matrix` (feature level 10_0 and 10_1; R8G8B8A8 and B8G8R8A8; bind SRV,
RT and both; legacy, keyed and NT: 36 textures of 256x256) creates all 36, as
WARP does.

**A first run (trial 6215) reported the keyed and NT shares as refused
(`0x80070057`). That was this test's fault, not the driver's:** it took the
adapter from `CreateDXGIFactory`, a DXGI 1.0 factory, and keyed-mutex and NT
shares need DXGI 1.1. With the same driver build as the passing run (6218), the
matrix refused all 24 keyed and NT textures before the test used
`CreateDXGIFactory1` and creates them after.

**An opened primary and an opened standard surface were not run** in that pass: no test that makes the driver open
one and then uploads into it was written. Offline, `test_umd_upload_ring` covers all three opened origins. No
bugcheck or minidump, Code 0, and `journalctl -k` on the host showed no Xid in the run's window. Card #199 looked
for the two cases on a guest: see "The opened primary and standard surface on a guest" below.

**Miniport change.** A shader-only single-mip texture is pitch-linear, and
`COPY_COLOR` took two linear surfaces only as two different flip primaries. It
now takes any two whose address ranges (pitch times height) do not overlap, and
says so with `OSVGPU_UMD_FEATURE3_LINEAR_COLOR_COPY`. The user-mode driver
copies into a linear texture only when it sees that bit, so with an older
miniport such a texture is locked as before.

Native, signed trial 2026.11.29.5146 (`e84cddb1` plus this change), slot c01,
`test_d3d11_upload_cost --rounds 5`, no wrong bytes:

| Probe | Default, ms | `OSVGPU_DIRECT_UPLOAD=0`, ms |
|---|---|---|
| copy-upload-sampled | 0.076, no wait | 96.2, waited |
| update-texture-sampled | 0.098, no wait | 80.9, waited |

All six write probes did not wait by default (the four others as under card #73),
and both readback probes still waited. On the same boot
`osvgpu-d2d-scene-test` passed 28 of 28 scenes against WARP, its three text
scenes among them, a pass of shell use kept one `dwm.exe` with no application
error or hang, and the host logged no new Xid. An earlier run on trial 5145,
without the miniport change, left both sampled probes waiting. What the change
saves in shell use was not measured.

**Rectangles larger than one surface (card #118, first piece, offline, 2026-11-30).**
The same path now takes a rectangle of any size: it is queued as pieces of at
most 512x256, in row order, each on the same context, so the copies are the same
as one copy and the wait rule is unchanged. A piece that finds no surface makes
the caller write the whole rectangle under its lock, after the queued pieces,
which carry the same texels. Offline only: `test_umd_upload_ring` checks a whole
640x320 tiled texture as four pieces, and the UMD sweep and `make test` pass with
the D3D9 switch off and on. No native run yet.

**Levels of a mip chain (card #147, first piece, offline, 2026-11-30).** A
block-linear RGBA8 or BGRA8 mip chain without array layers now takes the same
path, at every level, for `UpdateSubresource` and for a copy from texels the CPU
may read without a lock. The colour layout uses blocks of one GOB at every level,
so a level is a tiled 2D surface of its own at the level's offset. The miniport
gets it as a new packet, `COPY_COLOR_LEVEL` (`osvgpu_wddm_level_copy`:
`COPY_COLOR` plus the destination level): the source must be pitch-linear, the
destination a chain of two or more levels whose descriptor matches the layout, the
level inside it and the channel order the same. `COPY_COLOR` itself still refuses
a chain. The user-mode driver sends the packet only when the miniport reports
`OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY`; with an older miniport a level is locked
as before. This is active in default builds. Offline only:
`test_umd_upload_ring` checks the packet, level and bytes for several levels and
the lock without the feature bit, and `test-wddm-c6-callbacks` compares the
miniport's copy words with the encoder's at all five levels of a 1280x800 chain
and checks 13 refusals. **No guest has run it**: that the 2D engine writes a
level at an offset inside an allocation, and that a draw after it reads the new
texels, are not shown.

**Native run of the levels (card #187, 2026-11-30).** Signed trial
2026.11.30.6403 (`main` at `6a00406d`, default switches), slot c04, vGPU as only
display, `test_d3d11_mip_upload` (vGPU and WARP in one process), 1280x800 chains
of `R8G8B8A8_UNORM` and `B8G8R8A8_UNORM` down to 1x1. **The test reported `FAIL`
(38 failures) with the checks it was written with**; the run does not show
everything the card asked for.

- **Bytes:** after `UpdateSubresource` into every level, a box of level 1 and a
  staging copy into level 2, all 11 levels of both formats read back and drawn
  with `SampleLevel` had 0 wrong texels against the CPU model and 0 differing
  from WARP. In every upload of a whole level (the staging copy too), a draw
  queued before it saw the old texel (0,0) of the level and a draw queued after it
  the new one. The box does not cover (0,0), so its witnesses only show that the
  texel stayed.
- **No wait:** the 24 judged uploads on the vGPU (levels 1 to 10, the box, the
  staging copy, both formats) returned in 0.09 to 0.66 ms while the queued load
  they ran under took 27.8 to 49.9 ms. A shared texture, which the ring does not
  take, waited: 30.33 ms of a 31.3 ms load and 46.79 of 47.4 ms. All 24 are
  counted as failures ("load too short to tell") because the test asks for a load
  of at least 50 ms; that part of the verdict is the test's fault (card #192).
- **Level 0** needs more pieces (12) than the ring has surfaces (8). Its upload
  waited (94.68 of 101.0 ms, 140.81 of 143.2 ms), so the timing cannot show which
  path it took.
- **`GenerateMips` does not match WARP** (the other 14 failures, card #193; the
  two filters and what the test judges now are in
  `d3d11-generate-mips-20261130.md`).
  Levels 1 to 3 are within 1. Both formats gave the same counts:

  | Level | Size | Texels differing | Largest | Bytes off by more than 1 |
  | --- | --- | --- | --- | --- |
  | 4 | 80x50 | 3955 of 4000 | 2 | 960 |
  | 5 | 40x25 | 1000 of 1000 | 2 | 820 |
  | 6 | 20x12 | 240 of 240 | 12 | 364 |
  | 7 | 10x6 | 60 of 60 | 11 | 120 |
  | 8 | 5x3 | 15 of 15 | 10 | 30 |
  | 9 | 2x1 | 2 of 2 | 48 | 4 |
  | 10 | 1x1 | 1 of 1 | 48 | 2 |

  The large steps begin at the first level made from a source with an odd side
  (40x25), but level 4 already differs by 2; the cause is not established.
- A further run of the same install added one comparison: `GenerateMips` after
  the upload to level 0 against the same chain given level 0 at creation, on the
  same adapter: 0 differing texels over 11 levels, both formats. So the vGPU's
  mips did not depend on how level 0 arrived. That build also had the load floor
  lowered and the WARP `GenerateMips` check switched off, changed after the
  failures were seen; its `PASS` line is **not** a result. Both checks are
  restored in the committed test.
- No bugcheck, display reset or application error, and no `NVRM: Xid` line in the
  host's kernel journal over the runs.

**The load is now long enough to judge (card #192, 2026-11-30).** The 50 ms floor
is unchanged. When a judged upload has not waited but its load ran under the
floor, the test now puts the level's old texels back, takes two to four times as
many load instances (aiming at 150 ms, never past 16384 in a repeat) and makes
the same upload again, up to three times. One run on c02 (round r0009, base
b0004, trial 2026.11.30.6226: `main` at `073f5eb4`, default switches):

- All 24 judged uploads returned without waiting, in 0.07 to 0.66 ms, while
  their loads ran 133.9 to 237.3 ms. None was too short to tell.
- One repeat: the first RGBA8 judged load ran 37.8 ms with the 3625 instances
  calibration had chosen; 14370 instances ran 143.2 ms, and the later RGBA8 cases
  kept that count. BGRA8's own calibration chose 25219 and needed no repeat. In
  this one run, calibration's 1024 instances took 84.7 ms before RGBA8 and
  12.2 ms before BGRA8. Why the same sample differs so much is not established.
- Both shared-texture controls waited (134.70 of 135.4 ms, 232.96 of 235.1 ms).
- All 11 levels of both formats equalled the CPU model and WARP, byte for byte.
- The test still ends `FAIL`, with 14 failures: `GenerateMips` against WARP on
  levels 4 to 10 of both formats (card #193), with the counts of the table above.
- No bugcheck, minidump, display event, application error or hang, and no host
  Xid (`journalctl -k` over the run window).

**Still waiting:** a texture the GPU has used that has array layers, or is in
another format (a block-linear one-level or mip-chain RGBA8 or BGRA8 texture no
longer is); `ResourceIsStagingBusy` and `GenerateMips` are
unchanged. A texture the GPU has finished with also still locks outside this path,
because `gpu_referenced` is never cleared for textures. (Card #300 has since cleared it after an `UpdateSubresource` lock, below.)

## State

Card #9 measured and removed no wait; card #73's first step is the section above.
This card (#9) covers the measurement and its tools. Removing the upload waits, with the measurement after,
is card #73; DWM's copies between its flip buffers are card #72. The shell
figures come from `002816a5` plus these records, before later changes to main.

## sRGB and typeless RGBA8 and BGRA8 already take the ring (card #132, 2026-11-30)

The follow-up cards listed sRGB among the formats that still lock. For RGBA8 and
BGRA8 it does not: creation stores their sRGB and typeless forms as UNORM of the
same channel order (`osvgpu_rgba8_storage_format`), and the ring goes by that
storage format. `test_umd_upload_ring` now checks the four formats, with their
bytes unchanged and no lock, and that the ring refuses BGRX8, so that one still
locks. Offline only. (Card #179 has since taken single-level BGRX8 through the
ring: see the end.)

Of what those cards listed, these still lock: arrays (mip chains without layers
no longer do where the miniport copies into a level, card #147 above); every format
other than RGBA8 and BGRA8 and their sRGB and typeless forms (BGRX8, one-byte
and block-compressed among them); shared textures, created or opened (#153), and
presentable ones; `GenerateMips`.
`ResourceIsStagingBusy` is unchanged too: it reports pending references itself
and otherwise asks with a `DonotWait` lock, so it does not wait.

## The opened primary and standard surface on a guest (card #199)

**A first piece: neither case was produced.** No application was seen to be given such a surface and to write into
it by a copy, an update or a DXGI Blt, the three traced routes. The untried and untraced routes were card #233;
its results, in the next section, change what this one says about the standard surface.

An `OSVGPU_DDI_TRACE=1` build now logs each open's pitch origin (`OpenedOrigin`: 2 another UMD's surface, 3 standard
surface, 4 primary) and each copy, update or DXGI Blt whose destination is an opened surface (`OpenedWrite`, whose
last word says whether a copy packet was queued). In the build that ran, a Blt's line came after the Resolve branch,
so a resolve Blt would not have had one. `DXGI Blt entered` is written before that branch and is in no log of the run
(29 logs), so no Blt of either kind was entered. The line now comes before the branch; that change did not run on a
guest.

Signed trial 2026.11.30.6121 (`main` at `a353d8a0` plus the trace lines as they were then, only that switch), slot
For a managed repeat, use the runner's `trace upload-arm` action before the
cold boot. After the capture, use `upload-disarm` with `stop = true` and
`upload-export` to retrieve the CSV for the Rust upload collector.

c01, cold boots, upload ETW autologger on. On one traced boot, with Notepad and an Explorer window open,
`tests/test_d3d11_opened_surfaces.cpp` ran its three modes. The probe was later changed to exit non-zero when a
write or its read-back cannot be made; the guest ran the earlier build (SHA-256 `b5f6ce56…`), in which no write
failed:

| What was tried | Result |
|---|---|
| `windows`: a GDI window painted and moved 60 times, a flip-model window (60 of 60 presents), 10 `CAPTUREBLT` screen captures | ran |
| `primary`: `D3DKMTGetSharedPrimaryHandle` | success with handle 0: nothing to open |
| `duplication`: Desktop Duplication frame, 1280x800 BGRA8; a 64x32 `UpdateSubresource` and a 64x32 copy into it | both read back right, but this is **not** an opened surface: in the probe's process the driver got the frame through `CreateResource` (shared), and that process logged no open |

The 16 per-process logs of that boot, read after the three modes, hold these opens:

| Process | Opens | Standard surfaces (origin 3) | Another UMD's (origin 2) | Primaries (origin 4) |
|---|---|---|---|---|
| `dwm.exe` | 35 | 8: 1x1, 320x240 (3), 600x393, 1280x48, 1280x800, 1296x768 | 27, two of them 256x192, the size and number of the probe's flip-model buffers | 0 |
| `Notepad.exe` | 2 | 0 | 2 | 0 |
| `explorer.exe` | 1 | 0 | 1 | 0 |

The other 13 logs have no open. No log of that boot has an `OpenedWrite` line or a `DXGI Blt entered` line: in the
traced period nothing wrote into any opened surface through a copy, an update or a DXGI Blt. The same `dwm.exe` log,
copied again after the third boot, holds one more open of origin 2 and still no write, and the third boot's
`dwm.exe` (17 opens of origin 2, 3 standard) had no write either.

**Control, that the line fires.** On the third boot, `test_d3d11_upload_cost --opened --rounds 1` (a legacy share
that a second device creates) passed with no wrong byte. Its process logged one open of origin 2, then 11 updates
and 1 copy into it, all with no copy packet queued, and its upload events have `copy` and `update`, no `copy-gpu`. The update and copy lines fired; the Blt line has not
fired in any run, and no automated test covers these lines (the sweeps build with the trace off).

**So, as far as this run goes:**

- **Primary:** no process was given a primary. The desktop compositor opened what look to be the flip-model
  window's buffers as another UMD's surfaces, and the kernel handed the application no shared-primary handle.
- **Standard surface:** only `dwm.exe` was given one, and it wrote into none of them by the three traced routes.
  A D3D11 application has no call that was found here to get one. A plain D3DKMT open would not call the user-mode
  driver, so it would not test this path.

In both cases the rule in the code does not depend on who opens: `OpenResource` never gives the driver its own
pointer to the pages (`pixels` stays null), so `osvgpu_cpu_owned` is false, and the upload ring refuses all three
opened origins (`test_umd_upload_ring`). That is read from the code and the offline test, not shown on a guest for
these two origins.

**Not traced:** writes through `Map`, through `GenerateMips` (written under a lock, `osvgpu_umd_mip.inc`), through
`ResolveSubresource` (its slot exists only with the 4x qualification; by the code it needs the driver's own pointer to
the destination, which an opened surface lacks), the CPU's unordered access view clears, and the GPU's draws and
clears. Treat `Map` as unobserved: boot 2's upload report records `Map` for staging textures only, and
`OpenResource` always sets default usage, so its lack of a `map-write` line for `dwm.exe` says nothing about whether
`dwm.exe` mapped an opened surface. The report has no `genmips` line from any process. A resolve Blt writes with the
CPU and does not check the destination's origin; it needs the 4x qualification, which this build did not have.

**Not tried:** the Direct3D 9 windowed Present (HAL off by default; it opens the window's redirection surface in the
application and has the miniport copy into it, `d3d9-windowed-present.md`), exclusive full screen, a mode change,
the undocumented `DwmDxGetWindowSharedSurface`. The session was a few minutes on one guest. These and the untraced
routes are card #233.

**Boot 1 of the trial ended at Code 43**: the miniport (a default build; the trace switch is the user-mode driver's)
failed in `osvgpu_wddm_setup_ce_channel` with `0xC0000186` (start trace stage 14). That boot's session script then
stopped on a tool error (it read an output file that a launched application still held open), which also ended its
live host journal watch; no saved log records how the boot was ended. The next two cold boots of the same install,
each under its own watch, came up Code 0. No cause is shown; the traces are on card #221. No minidump or bugcheck
was seen at any check, and `journalctl -k` on the host (86 lines) had no NVRM Xid over the whole window.

## An opened standard surface is written by a windowed Present; no opened primary (card #233)

Signed trial 2026.11.30.6129 (`main` at `1d51f0bf`, driver sources unchanged; `OSVGPU_DDI_TRACE=1` and
`OSVGPU_INTERNAL_D3D9_HAL=1`, both off by default), slot c01, round r0009, one install, two traced cold boots, run as
the logged-on user. `tests/test_d3d11_opened_surfaces.cpp` grew between runs (SHA-256 of the guest binaries):

| Runs | Probe |
|---|---|
| boot 1: `shared`, `primary`, `fullscreen` (without taking the foreground), `modeset`; also `tools/d3d9_window_present.cpp` | `c3f0cdf3…` |
| boot 2: `bltwindow`; `fullscreen`, which did not finish | `d9b0e315…` |
| boot 2: `fullscreen` again | `d7fff9eb…`, this source |

**Standard surface (origin 3): written by Present on two routes, content right on screen.**

| Route | What the process was given | What was done | Screen, read back by the same process |
|---|---|---|---|
| Direct3D 11, windowed blt-model swap chain (`bltwindow`) | `OpenResource`: one 320x240 standard surface, pitch 1280, its only open | two per-pixel patterns by `UpdateSubresource` into the back buffer and a clear of it; 3 Presents each, all 9 with flags `0x1` (Blt) and a destination, `PresentCb` 0 each | 0 of 76800 pixels wrong after each of the three; all 76800 differed from the expected picture before its Presents |
| Direct3D 9 HAL, windowed `Present` | `D3D9OpenResource` 320x240, pitch 1280, format 87; the D3D9 `OpenResource` accepts only the miniport's standard-allocation descriptor | 12 `Present1` calls with flags `0x1` | four colours, 0 of 76800 pixels wrong each (4/4) |

On both routes the write into the standard surface is the Present: the user-mode driver gives source and destination to
`pfnPresentCb` and the miniport's `Present` copies (from the code and `d3d9-windowed-present.md`; the trace does not
show which engine copied). The Direct3D 11 trace does not name the destination's allocation in its Present lines: the
destination is taken to be the opened surface because it is the only surface that process opened and the "destination
pitch" line is its 1280. **`OpenedWrite` does not log a Present's destination**, so this is one more route it misses.
#199's `windows` mode used a flip-model swap chain; the flip-model Presents here had no destination. In boot 1's
`fullscreen` mode `SetFullscreenState` failed (`0x887a0022`), so its blt-model chain presented windowed: that process
opened one standard surface and made 30 Presents with a destination (content not read), and its 30 flip-model Presents
had none.

**Not produced on a standard surface:** an update, copy, draw, clear, `Map`, mip generation, resolve or unordered
access clear by an application. On both routes the runtime does the open and the application gets no object for the
surface. `dwm.exe` opens standard surfaces too (19 in boot 1, 17 in boot 2), with no `OpenedWrite` line in either
boot. That covers copies, updates and DXGI Blts only: its logs also hold Presents with a destination (327 in boot 1,
192 in boot 2), whose destinations were not identified.

**A window's DirectX shared surface was another UMD's surface (origin 2), not a standard one.** `shared` calls
`DwmDxGetWindowSharedSurface` (ordinal 100 of `dwmapi.dll`; Microsoft's page says it is for drivers and runtimes and
documents it for Windows 7 only) for a 320x240 popup window painted with GDI. It returned `S_OK`, and Direct3D 11
`OpenSharedResource` opened the handle: B8G8R8A8, default usage, bind shader resource only, misc shared.

- A 64x32 `UpdateSubresource` and a 64x32 copy from a staging texture: no wrong pixel (colour channels) read on the
  writing device, and none read through a second device that opened the same handle. Both `OpenedWrite` lines say no
  copy packet was queued.
- No render target bind, so the probe's clear and draw did not run. `Map` for read and for write returned
  `0x80070057` (no CPU access). One mip level, no generate-mips flag. 2x, 4x and 8x multisample quality levels 0, so
  this build gives no resolve source. `CreateUnorderedAccessView` returned `0x80070057`.
- `DwmDxUpdateWindowSharedSurface`, which must follow each `S_OK`, returned 0. Whether the compositor then showed
  the written pixels was not checked.

**Primary (origin 4): none produced.** `D3DKMTGetSharedPrimaryHandle` returned status 0 with handle 0:

- on the desktop (`primary`);
- while a swap chain held exclusive full screen: blt-model and flip-model in the last `fullscreen` run
  (`SetFullscreenState` `S_OK`, `GetFullscreenState` yes, 30 of 30 Presents each), and blt-model in the run before
  it. Neither of those two processes opened any surface, and none of their Presents had a destination;
- after a mode change to 1024x768 and again after the restore to 1280x800 (`modeset`).

None of the 34 per-process logs on the guest at the end has an `OpenedOrigin` line with origin 4. A process that was
given no opened primary has no resource for an update, copy, Blt, `Map`, mip generation, resolve, unordered access
clear, draw or clear to reach. This is what these cases showed on this guest; it does not show that no Windows
component ever opens a primary.

**The run that did not finish** is put down to the probe. To take the foreground it sends a lone ALT press, which
Windows can turn into the window's menu command, and that waits for further input. The hung thread was in the message
pump right after bringing the second (flip-model) window forward (guest `cdb`, non-invasive: the main thread under the
probe's `DispatchMessageW` in window-message calls, no frame of our driver or of `dxgi`/`d3d11` on that thread). The
probe's window now ignores the menu command, and one rerun in the same boot finished with both swap-chain models. The
menu loop itself is inferred: the stack's system frames have no symbol names.

**Run health.** At the end of each boot: Code 0, no minidump, bugcheck event, application error or display/TDR event in
the searches made. The live `journalctl -k -f` watch stopped with the session script when the probe overran, and was
off for about 12 s and 18 s with the guest up; `journalctl -k` over the whole window (66 kernel lines, from boot 1's
start to the reset) has no `NVRM: Xid`, and the same search over 16:25 to 16:26 finds that day's Xid 31. The child was
then reset to the base and shut off. No memory pressure was run.

**Still open:** a resolve Blt into an opened surface (it needs the 4x qualification), and `OpenedWrite` lines for
`Map`, mip generation, resolve, unordered access clears, draws, clears and Present destinations (none is added here).
(Card #262, next section, pins down and tests what the resolve Blt does, offline; its behaviour is unchanged.)

## The `OpenedWrite` lines offline, and a resolve Blt into an opened surface (card #262, 2026-12-01)

Offline only; nothing ran on a guest.

**The lines now have a test.** The other replays build the user-mode driver with `OSVGPU_DDI_TRACE=0`, so removing an
`OpenedWrite` line passed all of them. `tests/test_umd_opened_trace.c`, a new run of the UMD sweep, builds it with the
trace on and takes over the ETW calls. An update, a copy, a plain DXGI Blt and a `Resolve|Present` Blt into a surface
from `OpenResource` must each give exactly one line, with the operation, origin, allocation, extent and "no copy
packet"; the same routes into a surface of the device's own give none. It fails when any of the three trace sites is
removed, when the Blt line is moved after the resolve branch, and when the primary origin is left out of the trace's
filter. The line's last word is only tested as 0: this device queues no copy packet.

**A resolve Blt into an opened surface is allowed, as before; no behaviour changes.** The reasons:

- the caller chooses the Blt's destination, and the plain DXGI Blt writes an opened surface of any origin without
  looking at where it came from. A refusal only on the resolve path would treat the two differently;
- the write is bounded. `OpenResource` takes a surface only if its rows lie within the allocation size its description
  gives, and the resolve takes only the whole surface, of the source's size, linear, in the matching format;
- it needs the 4x qualification, which is off by default.

The test resolves into another UMD's surface (origin 2), a standard one (3), a primary (4) and a BGRA standard one
with `Convert`: exact bytes, nothing written outside the rows' pixels. Without the qualification, and into an opened
surface one texel narrower than the source, the Blt is refused before any lock; both refusals are still logged,
because the line is written on entry. `ResolveSubresource` is a different path and is not changed: by the code it
requires a destination the device holds pages for, so an opened surface does not pass it (not exercised by this test).

**Not shown:** whether Direct3D or DXGI on a guest ever asks for a resolve into an opened surface; what a window or
another process sees after one; ordering against the surface owner's own writes. `Map`, mip generation, resolve
(`ResolveSubresource`), unordered access clears, draws, clears and Present destinations still have no line.

## Single-level BGRX8 uploads take the ring (card #179, one case, 2026-11-30)

**Before.** An update of a `B8G8R8X8` texture (UNORM or sRGB) the GPU had been given took the lock, which waits for
the context's queued work: the ring admits RGBA8 and BGRA8 storage only, and the miniport's 2D copy took BGRX8 as a
Present source only. The creation rules make a single-level BGRX8 shader resource pitch-linear; a UNORM chain of two
or more levels is block-linear.

**Change** (miniport and user-mode driver; in default builds).

- The miniport reports `OSVGPU_UMD_FEATURE3_BGRX_COLOR_COPY`. With it, `COPY_COLOR` from a pitch-linear
  `B8G8R8A8_UNORM` surface may also write a pitch-linear BGRX8 texture without a layout flag that is neither a primary
  nor a standard allocation. The two address ranges may not overlap, as for any two linear surfaces. The engine writes
  the four bytes of each texel as they are, as the lock path's copy did; a sample of the texture reads the fourth byte
  as one.
- The driver, where the bit is reported (and the two-linear-surfaces copy), takes such a texture through the ring,
  staged in a `B8G8R8A8_UNORM` surface. BGRX8 chains kept the lock in this change: the miniport copied into no level of
  them (card #250, below, changes that). So does a miniport without the bit.

**Offline.** `test_umd_upload_ring`: both formats go through the ring with their bytes unchanged, no lock, from a
BGRA8 surface; they keep the lock without either feature bit, for another subresource, with a block-linear flag, and as
a three-level chain laid out as creation does. The miniport replay (`test-wddm-c6-callbacks`) accepts both formats
with the same push words as a BGRA8 destination, and refuses an RGBA8, BGRX8 or block-linear source, a destination
with a layout flag, a standard or primary one, an overlapping one, and BGRX8 as the source of a copy into BGRA8. The
adapter record check expects the new bit. Seven changes to the two rules each fail one of the two tests.

**Not shown.** Nothing ran on a GPU: that the 2D engine writes the BGRX8 texture's bytes unchanged from an
`A8R8G8B8` source into the same layout rests on the copy being between two surfaces of the same engine format, and no
guest has compared it with the lock path or WARP. How often applications update BGRX8 textures was not measured.
(Card #275 has since compared it with WARP on a guest, in "BGRX8 uploads on a guest".)

## A level of a BGRX8 chain takes the ring (card #250, one case, 2026-12-01)

**Before.** An update of a level of a block-linear `B8G8R8X8_UNORM` mip chain the GPU had been given took the lock: the
miniport's level copy wrote RGBA8 and BGRA8 chains only. An sRGB BGRX8 shader resource is created with one level only,
and `osvgpu_color_mip_layout_make` lays out no sRGB BGRX8 chain.

**Change** (miniport and user-mode driver; in default builds).

- The miniport reports `OSVGPU_UMD_FEATURE3_BGRX_LEVEL_COPY`. With it, `COPY_COLOR_LEVEL` from a pitch-linear
  `B8G8R8A8_UNORM` surface may also write a level of a `B8G8R8X8_UNORM` chain without array layers that is neither a
  primary nor a standard allocation. The push words are those of a BGRA8 chain's level.
- The driver, where that bit, the level copy and the BGRX8 copy are all reported, takes each level of such a chain
  through the ring, staged in a `B8G8R8A8_UNORM` surface. A miniport without the new bit keeps the lock.

**Offline.** `test_umd_upload_ring`: each level of a three-level 640x320 chain goes through the ring with its bytes
unchanged, no lock, from a BGRA8 surface, and the copy names the level; it keeps the lock without any one of the three
bits, for a fourth level, and as sRGB. The miniport replay (`test-wddm-c6-callbacks`) accepts all five levels of a
1280x800 chain with the push words of a BGRA8 chain. It refuses an RGBA8 or BGRX8 source, and as destination an sRGB
BGRX8 chain, a standard or primary one, one with the array flag, and an RGB10A2 chain of the same layout. It also
gained the case the review of card #179 asked for: `COPY_COLOR` refuses a flagless R8 destination of a wide enough
pitch. The adapter record check expects the new bit. Each of these changed copies of the sources fails a test: the
driver's ring file as before, or without the new bit's condition; the miniport's level rule as before, without its
standard condition, without its primary condition, without the whole format condition, or refusing a format other
than RGBA8 and BGRA8 only for a standard or primary allocation (the RGB10A2 case); the linear rule without its BGRX8
format check (the R8 case); and a miniport that does not report the new bit.

**Not shown.** Nothing ran on a GPU: that the 2D engine writes a BGRX8 level's bytes unchanged rests on its words being
those of a BGRA8 level, and no guest has compared a BGRX8 update, single-level or in a chain, with the lock path or
WARP. How often applications update BGRX8 chains was not measured. Arrays, one-byte and block-compressed formats,
other formats and `GenerateMips` still lock (card #250's rest). (Card #275 has since compared what a shader reads
after such updates with WARP on a guest, below.)

## BGRX8 uploads on a guest (card #275, one case, 2026-12-01)

**What ran.** `test_d3d11_mip_upload --bgrx` (new mode) on `vgpu-round-c04`: trial 2026.11.30.6412, default
switches, driver source `23880de1`, on the vGPU and on WARP in one process. The driver makes `B8G8R8X8_UNORM` only
as a sampled default or immutable texture with creation data (read in the creation rules, not tried), so the test
reads no BGRX8 bytes back: it draws each level into an RGBA8 target and compares that with a CPU model (red, green
and blue of the uploaded texel, alpha one; the uploaded fourth byte differs from texel to texel) and with WARP.

**Writes.** A 1280x800 chain of 11 levels: each level whole and one 74x36 box of level 1. Single-level textures of
640x400 and 1280x800: the whole level, drawn, then a 547x291 box, drawn (the box is wider and taller than one
512x256 ring surface). Each write comes while queued work still samples the texture, with a draw of the first texel
before and after it.

**Result.** All 15 vGPU draws match the model and WARP: 0 of 3,925,318 texels differ from WARP, and WARP differs
from the model nowhere. Every draw of the first texel before a write showed the old value and after it the new one.
For the three box writes this says nothing about order: the boxes start at (3,5), so the first texel does not change,
and only a later draw of the whole level checks their content.

**Which path.** Judged by time, as for card #187; no trace names the path. The 14 judged writes (chain levels 1 to
10 and the box, the 640x400 level and its box, the box of the 1280x800 one) did not wait: the calls took 0.08 to
1.28 ms under queued work that ran 132.8 to 139.0 ms. The control, an update of a shared BGRA8 texture, which keeps
the lock, took 133.91 ms. The two whole 1280x800 writes, twelve pieces for a ring of eight surfaces, are not
judged and waited (45.23 ms for the chain's level 0, 134.25 ms for the single level).

**The first session failed on the test's own fault.** The model's `sampled()` did not swap red and blue or set
alpha to one for BGRX8: 73 failures, the same draw counts on WARP as on the vGPU, and 0 texels between the two.
The model was fixed and the session repeated from a fresh child and a new install of the same trial.

**Limits.** One passing run, one boot, feature level 10_0, point sampling, UNORM only. The fourth byte in the
texture's memory was not seen. No driver without #179 or #250 ran: that these writes would have waited there is
read from the code and from the control. `GenerateMips` on BGRX8 and copies into a BGRX8 level other than through
`UpdateSubresource` were not run.

## After an `UpdateSubresource` lock the CPU has the texture again (card #300, one case, 2026-12-01)

**Before.** Only a renamed buffer's `gpu_referenced` was cleared after a lock. A texture that an update had locked
kept the flag, so each later update of it took another lock, even with nothing given to the GPU in between. As above,
a lock waits for the context's work, also work that does not use the texture.

**Change** (user-mode driver only; in default builds). Once the lock of an `UpdateSubresource` has succeeded, the flag
is cleared, in the pitch-linear and the block-linear path. The lock has waited for the work that could use the
allocation, and pending work was submitted before it. Until the GPU is given the resource again, which sets the flag
in `osvgpu_make_resource_resident`, the CPU may write through the driver's own pointer where `osvgpu_cpu_owned`
allows it: so a following update takes no lock, and CPU copies that ask the same question do not either. Shared,
opened, presentable and primary resources and `OSVGPU_DIRECT_UPLOAD=0` are excluded by that question and keep the
lock every time. A lock that fails leaves the flag set.

**What this rests on:** every D3D10/11 path that hands an allocation to the GPU calls that function each time, also
for a resident one. Read in the code for draws (every reference), copies, `Present`, both clear paths, compute, and
the SPIR-V path's target and vertices. That path's two program buffers are marked only when made; they are the
driver's own, which no application can update. D3D9 and D3D12 do not take this update path.

**Offline.** `test_umd_upload_ring`: an R8 texture, a format the ring does not take, locks once, is then updated
twice without a lock with the bytes in place, locks again after `osvgpu_make_resource_resident`, stays the GPU's
after a failed lock, and as a shared texture or with direct access off locks every time. A block-linear chain without
the level copy locks for its first level and not for the next, and a failed lock there keeps the flag. Cases that set
up a following update by hand now set the flag again, as a draw would. Six changed copies of the driver each fail the
replay: either path keeping the flag, either clearing it after a failed lock, a resident allocation not marked again
(caught by an older case), and a shared texture taken for the CPU's.

**Not shown:** nothing ran on a GPU, so no guest has compared a texture written this way, after the GPU sampled it,
with the lock path or WARP. How many locks or how much time this saves in an application was not measured. Locks
taken by `Map`, copies and `GenerateMips` still leave the flag set.

**Still, the rest of #300 (card #317):** array textures, one-byte, block-compressed and other formats through the ring, and
`GenerateMips`. `ResourceIsStagingBusy` already asks with `DonotWait` and never waits; nothing was changed there.

**Re-marking pinned on six more paths (card #317; test only).** An update lock now clears `gpu_referenced`, so every
path that gives the GPU a resource has to mark it again, also when it is resident already. The #300 review found the
draw and compute-storage paths pinned and eight others not. `tests/test_umd_draw.c` now pins six of them: copy-packet
source and destination (the packet function called directly), clear render target view, clear depth view, and Present
source and destination. For each, a changed copy of the driver that skips the mark for an already resident resource
passes the earlier `test_umd_draw` and fails the new one; with all six broken at once, the earlier HAL=0 sweep and
`make test` also pass (shown for that combined run only, not for each break alone). **The other two, the SPIR-V
draw's target and vertices, are not pinned:** they exist only with `OSVGPU_INTERNAL_SPIRV_SUBMIT` (off by default),
and this test's build does not have it. The driver is unchanged, no guest ran, and the rest of card #317 is card #334.

## CPU copies from and into an updated texture, pinned (card #334, one case, 2026-12-01)

**Test only; the driver is unchanged.** Offline: no GPU, guest or Windows runtime. The #300 review left one use of
the cleared flag untested: a CPU copy asks `osvgpu_cpu_owned` too, so after an update's lock it reads or writes through
the driver's pointer without a lock of its own.

`test_umd_upload_ring` now copies a whole 640x320 pitch-linear R8 texture to and from an R8 staging texture that the
GPU never had, through `ResourceCopyRegion` (R8 takes the CPU path). The mock GPU writes one byte of the texture only
once it has been waited for, which the mock `LockCb` does:

- With the texture given to the GPU, a copy out locks it, gets the GPU's byte, and leaves the flag set, so the next
  copy locks again.
- After the GPU writes it and then an update locks, a copy out takes no lock and has both the GPU's byte and the
  update's; a copy into it takes no lock and lands in the driver's pages.
- Given to the GPU again, a copy out and a copy into it each lock; the copy into it comes after the GPU's write, which a
  later wait does not bring back over it.
- A shared texture locks both ways with nothing given to the GPU.

Five changed copies of the copy path each pass the earlier test files and fail the new ones, each on a count of locks:
the source always locked, never locked; the destination always locked, never locked; and a default-usage destination
alone always locked (this one fails at the copy into the updated texture).

**By reading, not by this test:** the copy skips its lock only while `gpu_referenced` is clear, and every D3D10/11
path that gives the GPU a resource sets it again (above; six of those paths are pinned since #317, the draw and
compute-storage paths before it; the SPIR-V draw's two are not).

**Still (card #367):** what the card lists beside this case, and on a guest, whether the driver's pointer shows what
the GPU wrote once the lock has waited. (The upload-ring route's own ownership check: next section.)

## The upload ring's own ownership check on a copy, pinned (card #352, one case, 2026-12-01)

**Test only; the driver is unchanged.** Offline: no GPU, guest or Windows runtime. A copy between two four-byte textures
of one format can be queued through the upload ring: the source's texels are read through the driver's pointer into a
ring surface, with no lock. That branch of `ResourceCopyRegion` asks `osvgpu_cpu_owned(src)` itself
(`src/um/osvgpu_umd_copy.inc`). #334's review found that with that check ignoring `gpu_referenced`, the whole sweep
(D3D9 HAL off) still passed.

`test_umd_upload_ring` now copies a 64x16 pitch-linear RGBA8 texture into a 640x320 pitch-linear one that the GPU
has, with the linear copy feature on (both are linear, so the copy does not go to the GPU's tiled/linear copy). In turn:

- The GPU has the source and has still to write one byte of it. The copy locks both textures, queues nothing, and the
  destination gets the GPU's byte. The source stays marked.
- An `UpdateSubresource` of the source under its lock (the linear copy feature off, so the ring does not take the
  update) clears the mark.
- The same copy then takes no lock and queues one ring copy to the same rectangle. The ring surface holds the source's
  rows, with the GPU's byte and the update's texel.

**Control:** the user-mode DLL built with that one check ignoring the mark passes the earlier test and fails the new one
at its first step (a ring copy queued and no lock). In `--dxgi-flip-table` the copy runs in the built DLL, so the change
has to be made there; the same change in the test program's own build of the driver code passes both tests and shows
nothing.

**Still (card #367):** arrays, one-byte, block-compressed and other formats through the ring, `GenerateMips`, the
SPIR-V paths, and the guest check.

## The ring-copy controls completed: the update's clearing and the later copy (card #367, 2026-12-02)

**Note only; the driver and the tests are unchanged.** Offline: no GPU, guest or Windows runtime. #352's control
broke only the ring branch's own `osvgpu_cpu_owned(src)`; its review left the update's clearing of the mark and the
later ring copy unbroken. Broken separately now, each fails the default sweep 37 of 38 (`test_umd_draw
--dxgi-flip-table` exits 3), and each is caught by an assertion older than #352's section, so none had to be added:

- The DLL built without the clearing after the update's lock (the line `resource->gpu_referenced = FALSE;` removed
  from `src/um/osvgpu_umd_stub.c`) keeps every updated resource marked. Both the earlier test program (the tree at
  `746c2106`) and the current one fail at the rename test's "the lock waited, so the next update needs none"
  (`tests/test_umd_draw.c`, `discard_locks == 1` on the second update): the next update locks again.
- The DLL built with each ring piece's rows read from the mirrored source row (the piece copy in
  `src/um/osvgpu_umd_upload_ring.inc`) fails both test programs at the first ring upload's `upload_expect`
  (`tests/test_umd_upload_ring.inc`, `texel == first + row * 1000u + column`): the surface does not hold the
  source's rows.

The unchanged DLL passes both programs (exit 0; the four "Upload ring ... PASS" lines). Each break's sweep fails
only the flip-table run. This adds no coverage; it completes the record of what #352's section pins. Evidence:
`tmp/qualification-queue/goal6/card367/`.

**Still (card #367):** arrays, one-byte, block-compressed and other formats through the ring, `GenerateMips`, the
SPIR-V paths, and the guest check.

## Tiled arrays through the upload ring (card #367, 2026-12-02)

A tiled RGBA8 or BGRA8 array whose GPU copy feature includes `OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY` now uses the
ring for every subresource, including a one-mip array's layers after layer zero. The level packet's
`destination_level` is the D3D subresource for an array, and remains the mip level for a non-array chain. The
miniport validates the array descriptor with `osvgpu_array_layout_from_resource`, resolves the layer and mip with
`osvgpu_array_span_make`, and bounds the destination rectangle against that mip. Invalid subresources, layouts and
feature-less destinations keep the lock path. Linear arrays also keep it: their kernel descriptor does not carry the
array shape needed to locate a layer.

`test_umd_upload_ring` updates all six subresources of a three-layer, two-mip RGBA8 array and one layer of a
one-mip array, checks every queued row and the absence of locks, and exercises the selector, rectangle and feature
refusals. The C6 callback replay checks the exact DMA for all 15 subresources of a three-layer, five-mip BGRA8
array, plus an out-of-range subresource and a short allocation. As revert controls, the base UMD and miniport with
only the new tests fail respectively at the first array update (exit 3) and first array Render (exit 1); the changed
builds pass.

Offline on the changed tree: both UMD sweeps pass 38 of 38 (D3D9 HAL off and on), `make test` passes in both modes,
`test_wire`, both miniport builds (`OSVGPU_INTERNAL_GPUMMU=0` and `1`), and all three Wine replays pass. No guest or
GPU run. Evidence: `tmp/runs/G05/goal7-card367` and `tmp/runs/G05/goal7-card367-resume`.

**Still (card #367):** linear arrays, one-byte, block-compressed and other formats through the ring, `GenerateMips`,
the SPIR-V paths, and the guest checks.

## Pitch-linear R8 through a one-byte Y8 ring (card #367, 2026-12-02)

A single-level, pitch-linear R8 texture that the GPU has used can now take the upload ring where the miniport supports
linear color copies. This does not widen R8 into RGBA8: a separate ring allocates 512x256 R8 surfaces with a 512-byte
pitch, rows and horizontal pieces advance by one byte per texel, and the miniport accepts only a non-tiled R8-to-R8
pair. `osvgpu_encode_twod_rect_y8` exposes the existing rectangle encoder's NV902D Y8 mode: format `0xf3`, one byte per
pixel, byte pitches and integer coordinates. The 128-byte pitch alignment rule is unchanged. Tiled R8, mip chains,
arrays, shared/opened/presentable textures, and destinations without the linear-copy feature keep their existing lock
path. A8 support is added in the next section. No hardware execution was added by this offline pass.

`test_umd_upload_ring` checks an 8x8 update from 12-byte rows, including four untouched ring guards per row, then a
640x2 update split into 512- and 128-byte pieces with exact source bytes and no locks. The base driver fails the first
eligibility check. Two mutants fail respectively at a guard when four-byte rows are copied, and at the second piece's
byte comparison when the old four-byte offset is used. `test_twod_bytes` decodes a multi-row Y8 rectangle and checks
its pitches, dimensions, coordinates and output guard. The C6 replay checks exact R8 DMA and refuses A8, mixed formats,
tiled surfaces, short backing, primaries/standard allocations and a 64-byte pitch; the base miniport rejects its first
R8 copy.

Offline: UMD sweep 38 of 38 with the D3D9 HAL off and on, `make test` in both modes, `test_wire`, both miniport builds
(`OSVGPU_INTERNAL_GPUMMU=0` and `1`), and the three Wine replays all pass. Evidence:
`tmp/runs/G05/goal7-card367-onebyte`.

**Still (card #367):** A8 and other one-byte shapes, block-compressed and other formats through the ring,
`GenerateMips`, the SPIR-V paths, and the guest checks. The tiled-array case is separately reviewed in #383.

## Pitch-linear A8 through the same raw-byte Y8 ring (card #367, 2026-12-02)

Single-level pitch-linear A8 now shares the one-byte upload ring with R8 where the miniport advertises
`OSVGPU_UMD_FEATURE3_A8_COLOR_COPY` as well as linear color copies. The independent bit is necessary because an older
miniport advertises the linear bit but rejects A8. Y8 is only a byte transport, not an alpha-to-luminance conversion:
the ring stores A8 with its own format tag and 512-byte pitch, and KMD requires matching A8 allocations on both sides.
A slot whose previous allocation has the other one-byte format is dropped only after its copy has retired, then
reallocated with the new format. Mixed R8/A8 pairs are refused, as are tiled, mip, array, shared, opened and presentable
shapes and destinations without the applicable capabilities. Everything else about the R8 route, including 128-byte
pitch alignment and backing bounds, is unchanged.

`test_umd_upload_ring` admits A8 and checks an 8x8 update from 12-byte rows, its A8 surface tag, four guards per row and
no locks; tiled A8 still falls back. Alternating R8 and A8 through ten uploads crosses the ring wrap in both
directions and checks every submitted allocation format and byte. With the A8 capability clear, an A8 update takes the
actual lock while R8 still queues through its old route. The pre-A8 driver fails its eligibility assertion, and a
four-byte A8 row mutant fails at the guard. The C6 replay accepts exact matching-A8 Y8 DMA and continues to reject
R8/A8 mixed pairs; the base miniport fails the first A8 Render. Both UMD sweeps pass 38 of 38 with the D3D9 HAL off and
on, `make test` passes in both modes, `test_wire`, both GPUMMU miniport builds and all three Wine replays pass. No guest
or GPU run. Evidence: `tmp/runs/G05/goal7-card367-next/a8-rework`.

**Still (card #367):** other one-byte shapes, block-compressed and other formats through the ring, `GenerateMips`, the
SPIR-V paths, and the guest checks.

## SPIR-V target and vertex re-mark coverage (card #367, 2026-12-02)

**Test only; no production change.** `test_umd_spirv` now checks the loaded UMD resource objects directly after the
successful SPIR-V draw: both the render target and vertex buffer have `gpu_referenced` set. It then updates the target
and observes a queued color-copy render with no `LockCb`. The fixture models the internal upload allocation and
completes retirement immediately by signalling its CPU event, rather than leaving deferred backing until the
production timeout, while keeping the existing real compiler and callback scenarios. With `OSVGPU_INTERNAL_SPIRV_SUBMIT=1`,
all seven production scenarios pass, including the new re-mark line. A default build still omits the qualification
exports.

Two special-gate mutants preserve residency but clear one flag each. Clearing the target's flag makes the target
update miss its second render; clearing the vertex buffer's flag fails the direct target/vertex assertion. Both exit 3
at the intended new checks. Both UMD sweeps pass 38 of 38 with the D3D9 HAL off and on, and `make test` passes in both
modes plus `test_wire`. No guest or hardware execution. Evidence: `tmp/runs/G05/goal7-card387-rework`.

**Still (card #367):** other one-byte shapes, block-compressed and other formats through the ring, `GenerateMips`, and
the guest checks. The A8 handoff is merged in #385 and is included in this patch's base.
