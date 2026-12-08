# A8_UNORM and R8_UNORM default-usage textures on a guest (card #163, 2026-11-30)

Native pass for #141. Signed trial 2026.11.30.6305 (`main` at `e87c6fed`,
default switches), slot c03, `tests/test_d3d11_byte_textures.cpp`
(`make d3d11-byte-textures-test`), as the signed-in user on our adapter
(feature level 10_1) and, with `--warp`, on WARP (11_0). One run each.

## Texels: correct

A8 and R8, at 64x16 and 2048x2048: creation with initial data (rows 40 bytes
longer than the width), `UpdateSubresource` of the whole texture (source pitch
width+20) and of a rectangle from a wider source, `CopyResource` from staging
and a rectangle `CopySubresourceRegion` from staging. After each step every
texel was compared twice, through a staging readback and sampled with a point
sampler in a draw into an RGBA8 target. On both adapters: 40 checks, no wrong
texel. Each adapter was compared with the same expected texels.

## A one-row update with source pitch 0 removes the device

64x16, one row, `SrcRowPitch` 0:

| Format | Our adapter | WARP |
| --- | --- | --- |
| A8, R8 | removed, `0x887a0020` | row updated |
| R8G8B8A8 (control) | removed, `0x887a0020` | row updated |

`osvgpu_update_untimed` refused `source_pitch < copy_bytes` even when only one
row is read, and the runtime removes the device on such an error. For A8 this
was new with #141, which made one-byte textures use the caller's pitch (by code;
the older build was not run on a guest). For four-byte textures the check was
older. Card #165.

Card #165 makes a one-row update ignore the pitch. The test run above only
recorded these three cases and ended `PASS checks=40 failures=0`. Since #165 it
judges them, one check per format (device still there, every byte of the row
written, no other byte changed), so a full run has 43 checks.

## With #165 the one-row update works (card #183, 2026-11-30)

Signed trial 2026.11.30.6307 (`main` at `55fb8b99`, default switches), slot c03,
one run on each adapter: `PASS checks=43 failures=0`, exit 0, on ours and on
WARP. For A8, R8 and the RGBA8 control the whole row was written (64, 64 and 256
bytes), no other byte changed, and the removed reason was 0 before the update,
before Flush, after it and at the end. After the runs: Code 0, no minidump, no
`MEMORY.DMP`, no bugcheck 1001, no display 4101, no application fault. The
host's kernel journal for the run (17:29:15 to 17:33:20, 59 kernel lines) had no
`NVRM: Xid` line; the same search over 16:25 to 16:26 finds that day's Xid 31.

This confirms the cause given above: #165's driver change only stops a one-row
update from looking at the pitch, and the same calls now succeed. The pitch the
runtime hands the driver was not traced, so its value is not on record.

## R8 and A8 as render targets

On our adapter `CheckFormatSupport` tells the application that A8 and R8
support render targets, although the driver answers sample-only for them (the
driver's answer to the runtime was not traced; the runtime may add what the
feature level requires). Creating a 64x64 texture of either with shader-resource
and render-target binds fails with `0x8007000e`; the device stays. WARP creates
both.

**Card #170, offline:** the cause of `0x8007000e` is in the code: the driver
refused the render-target bind when the resource was sized, and a refused size
reaches the application as `E_OUTOFMEMORY`. Since #170 a one-level 2D A8 or R8
texture in default usage can be a render target (with or without sampling, not
shared and not presented), and the driver reports sample, render-target and
blend support for both. Such a target has the block-linear backing other
offscreen targets have, at one byte a texel, with C997 colour target codes
`0xf3` (R8) and `0xf7` (A8); the miniport's clear no longer refuses the two
formats (its linear path still takes only four-byte texels). Offline: the clear
and draw encoding, and exact texels through the creation upload, a copy to and
from linear staging rows and `UpdateSubresource`. **No GPU had rendered into
one when this was written.** Card #206 then ran clears, draws and blends into
both formats on a guest (next section, "R8 and A8 render targets on a guest");
Direct2D into an A8 target was not part of that run. `_TYPELESS` parents, mip
chains and arrays of these formats are still refused. (Since card #248, at the end
of this note, sampled and staging mip chains are created.)

## R8 and A8 render targets on a guest (card #206, 2026-11-30)

Native pass for #170. Signed trial 2026.11.30.6406 (`main` at `ac062dc3`,
default switches), slot c04, `tests/test_d3d11_byte_targets.cpp`
(`make d3d11-byte-targets-test`), one run as the signed-in user. The program
runs the same operations on our adapter and on WARP and compares every texel
read back: `PASS checks=220 failures=0`, and **no byte differed from WARP in
any comparison**.

- D3D11 devices were created with levels 11_0/10_1/10_0 (10_1 selected), 10_1
  alone and 10_0 alone.
- For R8 and A8, `CheckFormatSupport` reports render-target and blend support
  (`0x00d6f3f3`, `0x0046f3f0`) and a 64x64 SRV+RT texture is created.
- At 16x4, 100x20, 513x257 and 1280x800, for both formats: creation with
  initial data; four clears; a pattern draw (WARP's result also checked against
  the expected texels, so two blank images cannot agree); a scissored draw; ten
  blends (add, reverse subtract, min, max, source alpha 0, 1 and 100/255, one
  and inverse source alpha, destination times source, destination alpha
  factor); three write masks; `UpdateSubresource` of a rectangle of a drawn
  target and an additive blend over it; a copy into an SRV-only texture; and
  both textures sampled into an RGBA8 target. The four blends with a fractional
  result were allowed to differ by 1 and differed nowhere.
- After the test: device code 0, no minidump, `MEMORY.DMP`, bugcheck 1001,
  display 4101 or application fault. The console showed the desktop before and
  after, and `dwm` was the process started at that boot.
- **The host journal for the run (18:30:49 to 18:35:03) has two `NVRM: Xid` 31
  lines, 18:31:54 and 18:33:11, from another guest:** both name pid 1539267,
  the vGPU plugin process of c02's mdev (`d09191a1...`). c04's plugin processes
  were 1550863, 1564328 and 1615070. The second came before this test started
  (18:34).

Not run: the opt-in 4x profile; Direct2D or Edge drawing into A8 targets (DWM
and the shell ran, without anything that is known to use one); mips, arrays,
typeless, MSAA, shared, mapped and presented textures, which are still refused. (Mip chains: see card #248 at the end.)

## With a second target, and Direct2D (card #211, first piece, 2026-11-30)

`test_d3d11_byte_targets --mrt-d2d` (our adapter and WARP in one process). Signed trial 2026.11.30.6125 (built in
the lane at `7707881f` with this test, no driver change, default switches; **no automatic record shows this source**:
the source line in the queued package log was added by hand), slot c01, round r0009, one cold boot after the
install. **`FAIL checks=114 failures=4`**; all four are a clear. In the same session the program's default mode
(card #206's cases) passed: `PASS checks=220 failures=0`.

**Two render targets.** RGBA8 with R8 and with A8, in both slot orders, at 100x20 and 513x257: each target cleared,
then both bound for a patterned draw (WARP's result checked against expected values in all 16 targets: every byte of
the 8 one-byte targets, but only red and alpha of the 8 RGBA8 targets, whose green and blue are only compared between
the two adapters), an additive blend on both, and a draw with the write mask open for slot 0 only and for slot 1
only, each after a fresh patterned draw.

- All 64 comparisons after draws, and 12 of the 16 after the clears, are **byte-identical to WARP**. The device
  stayed.
- The 4 that differ are the clears of an RGBA8 texture in slot 1, behind R8 or A8, with the colour
  (37/255, 0.9, 0.1, 211/255): half of all bytes differ, each by 1. Texel (0,0), green: vGPU 229, WARP 230; the test
  prints only the first differing byte. Each clear is a single-target call made before the targets are bound
  together. Card #238.

**Direct2D** (`CreateDxgiSurfaceRenderTarget` on a texture of our device). Every scene drew with no refused call and
no device removal, on both.

| Scene, 128x64 | Largest difference from WARP | Pixels differing by more than the limit |
| --- | --- | --- |
| A8 surface: pixel-aligned rectangles, alpha 1, 0.5 and 0.25 | 1 | 0 over 1; both pictures within 1 of the alpha the test works out |
| A8 surface: antialiased ellipse, line and rounded rectangle | 30 | 339 over 2, none away from an edge |
| A8 surface: grayscale DirectWrite text | 0 | 0 |
| A8 compatible bitmap target (rectangles and an antialiased ellipse) as the opacity mask of a red fill on BGRA8 | 22 | 46 over 2, none away from an edge |

For the antialiased scenes the test applies **only half** of the Direct2D scene test's rule: nothing above 2 away from
an edge of WARP's picture, and nothing above 48. That test also replays every vGPU draw on a WARP Direct3D device and
requires each to match within 2 (`osvgpu_d2d_scene_test.cpp`); this one does not. **So it is not shown whether the
differences in the antialiased shapes (up to 30) and in the mask scene (up to 22) are Direct2D's or the driver's.**
Those pictures are not equal, and their texels were not saved (card #243).
**Since (card #243, [replay](d3d11-d2d-a8-replay-20261201.md)):** every vGPU draw of these two scenes, repeated on WARP,
matches within 1, and Direct2D makes no draw call on WARP; the pictures are saved with that card.

Code 0 before and after, no minidump, bugcheck 1001, application error or display or TDR event; `journalctl -k` on
the host (38 kernel lines, watched during the run) had no `NVRM: Xid`. **Not run:** DWM or Edge creating an A8
target, and the opt-in 4x profile (card #239).

## Not covered

Edge was not run: its GPU path needs the 4x sample counts that this build does
not report (`edge-skia-msaa-20261130.md`, cards #75 and #140), and no
diagnostic build with them was made. (Card #239, in a later section, ran it.) Mip chains, arrays, `Map` of dynamic
textures and other one-byte uses were not run. (Card #248, at the end, ran sampled and staging mip chains.)

## Creation data with one row and `SysMemPitch` 0 (card #173, 2026-11-30)

Guest test `tests/test_d3d11_one_row_pitch.cpp` (`make d3d11-one-row-pitch-test`): each case on its own device,
feature level 10_0, once with ordinary pitches (control) and once with pitch 0 wherever a subresource has one row, on
the vGPU and on WARP in one session. `c01`, base `b0004`; trial 2026.11.30.6117 is the driver as on `main`
(`d1bb7331`), trial 2026.11.30.6118 adds the change below.

| Case | WARP: control / pitch 0 | vGPU 6117 | vGPU 6118 |
| --- | --- | --- | --- |
| 2D: 64x1 RGBA8, BGRA8, R8, A8; immutable and staging RGBA8; 8x4 with 4 mips, default and staging | created / `E_INVALIDARG` | the same | the same |
| 1D 16 texels `R32G32B32A32_FLOAT` | created / **created** | created / **`E_OUTOFMEMORY`** | created / created |

- **2D, only for the cases in the table** (not arrays, not BC): the Direct3D 11 runtime itself refuses pitch 0 on
  their creation data, on WARP as on the vGPU, so for these D3D11 cases what the driver accepts should make no
  visible difference. All their controls read back equal on both. **Not run on a guest:** arrays, BC formats, the
  Direct3D 10 runtime, and short pitches other than 0.
- **1D: the runtime passes the 0 on, and the driver refused it.** This is the one failure seen on the guest, in
  `CalcPrivateResourceSize`'s `R32G32B32A32_FLOAT` branch, the only one a 1D texture can take here. Trial 6118
  changed this branch only.
- **The same rule on every other creation path** (changed after the guest runs; **not run on a guest**): BC
  (`osvgpu_validate_bc_resource`), linear mip chains and arrays (tiled arrays are checked there too), block-linear
  mip chains, and single-level surfaces. A subresource now needs its pitch to hold a row only when it has more than
  one row, or row of blocks (#165's rule). Missing data, short pitches with more rows and the overflow checks are
  refused as before. The creation uploads multiply the pitch by the row index, so one row never reads it. The shared
  `osvgpu_bc_upload_pitch_valid` is unchanged, and so are updates.
- **This includes an upload route into block-linear BC storage in default builds.** A default-usage `BC3_UNORM` mip
  chain with **no bind flags** needs no switch: the miniport reports `TILED_BC3`, and the driver gives it tiled BC3
  storage. It was refused with pitch 0 on its one-row levels before and is created now. Offline only.
- **The 1D texture's contents were not read back on the guest in these two trials.** The driver then created no 1D
  staging texture, with or without data (`0x8007000e`, also on 6117), and a pixel shader that samples a `Texture1D`
  was still refused (card #216). So these runs show creation and an intact device only on the vGPU; WARP reads its 256
  bytes back equal. Card #218 added the 1D staging texture; the next section reads it on a guest.
- Offline, in `test_umd_draw`. `test_one_row_creation_routes` creates 16 textures against a mock allocation: A8, R8
  and RGBA8 single-level (default, immutable, staging; two two-row ones), RGBA8 mip chains (block-linear and staging),
  linear and tiled RGBA8 arrays, two `BC1_UNORM_SRGB` textures (linear storage, with the storage feature bit), a 32x8
  `BC3_UNORM` with four mips and no bind flags (tiled BC3 storage; its 23 blocks are compared at their tiled offsets)
  and the 1D `R32G32B32A32_FLOAT`. For every subresource it asks the size answer with pitch 0 and with one byte less
  than a row (accepted with one row, refused with more) and with no data (refused); then it creates the texture with
  pitch 0 on the one-row subresources and compares every uploaded row with its source. `test_one_row_creation_data`
  covers two-row `R32G32B32A32_FLOAT`. Restoring any one of the five checks to its old form fails the first. So does
  making the block-linear BC creation upload ignore the pitch, at its block comparison. The older
  `test_mip_resource_creation` expected a short pitch on a 1x1 level to be refused; it now expects that of a two-row
  level. Not covered: **shader-resource** `BC3_UNORM`, which is refused without its sample switch (the first #173
  review's BC3 probe, whose control was refused too, used a shader-resource bind), and tiled **`BC1`** storage, which
  still needs its switches.
- Both boots: adapter code 0, no minidump, bugcheck, application error or display/TDR event; the host's
  `journalctl -k` over each session has no `NVRM: Xid` line.

## 1D staging textures on a guest (card #256, 2026-12-01)

Signed trial 2026.11.30.6133 with default switches: the build script recorded `main` at `fbf94263`, which has #218,
with the staged tree `57ae59e5` (the new probe and an offline test; no driver change). Slot c01, round r0009, one
install and one cold boot after it, each program once for each adapter and runtime.

- `tests/test_d3d11_staging_1d.cpp`, through Direct3D 11 (feature level 10_0) and Direct3D 10: **55 of 55 checks pass
  on the vGPU and on WARP in both**, and each runtime's check lines are the same on the two adapters. At widths 1, 16,
  17, 4096 and 8192 texels of `R32G32B32A32_FLOAT`:
  - a staging texture is created without data (read, write, both) and with data (read; read and write), and the two
    with data read back equal to it;
  - `CopyResource` from a default texture that has initial data into a staging texture reads back equal to that data,
    and so does a boxed copy of a part of it into a staging texture of zeros;
  - bytes written through `Map` of a write-only staging texture and copied into the default texture are read from it;
  - a read/write `Map` shows the bytes the texture held; one texel is changed through it, and the staging texture and
    then a boxed copy of a part of it back into the default texture read as expected.
- A read and a read/write `Map` of the write-only staging texture answer `E_INVALIDARG` at every width, on both
  adapters and in both runtimes, and the device is still there at the end.
- `test_d3d11_one_row_pitch` (Direct3D 11): the 1D 16-texel case, with ordinary pitches and with pitch 0, is now read
  back with 0 of 256 bytes different, as on WARP. The program as a whole exited 1: 14 of its 32 checks failed on the
  vGPU and 18 on WARP, none of them a 1D case. The trial ran the version of that test from before #249; `src` now has
  a newer one.
- **Offline:** `test_staging_1d_writes` in `test_umd_draw` covers the mapped writes, the edit, the boxed copy back
  and the refused read `Map`. It also passes built by hand with `OSVGPU_INTERNAL_TILED_RGBA32_1D=1`, which the make
  rule does not pass, so the sampled texture is block-linear.
- **Not tested:** a shader that samples a `Texture1D` (card #271), block-linear 1D storage on a guest (the switch is
  off by default), 1D arrays and mip chains, other formats.
- Code 0 after the boot and at the end, no minidump, bugcheck 1001, application error or display or TDR event in the
  searches made. A live `journalctl -k -f` watch on the host, separate from the session script, ran while the guest
  did; `journalctl -k` over the window (40 kernel lines) has no `NVRM: Xid`, and the same search over 2026-11-30 16:25
  to 16:26 finds that day's Xid 31. No memory pressure. The child was then reset to the base and shut off.

## The other four creation sites on a guest (card #224, 2026-11-30)

The one-row test now also makes A8 and R8 mip chains, a two-layer RGBA8 array and a `32x8` BC3 chain with no bind
flags, runs a "short pitch" variant (the first level of two or more rows gets its row bytes minus 1) and takes
`--d3d10`. Signed trial 2026.11.30.6128 (`main` at `1d51f0bf` with the new test, no driver change, default switches;
source recorded by the trial script), slot c01, round r0009, one cold boot after the install; D3D11 and D3D10, each on
our adapter and on WARP, one case per device.

- **The four sites cannot be reached from either runtime with pitch 0.** Every 2D create with pitch 0 on its one-row
  subresources returned `E_INVALIDARG`, 12 of 12 through D3D11 and 12 of 12 through D3D10, **on WARP as on our
  adapter**: mip tails, the array and the BC3 chain among them. As far as these runtimes go, the five-site rule is
  seen on a guest only on the 1D branch (#173). The other sites stay offline only.
- **With ordinary pitches** the RGBA8 mip chains, the two-layer array and the no-bind BC3 chain are created and read
  back equal to the data given, as on WARP. By the code the no-bind BC3 chain's creation upload goes into
  block-linear storage on this miniport (its storage was not read in this run), so that route reads back right with
  ordinary pitches. The **A8 and R8 mip chains are refused** (`0x8007000e`) where WARP creates them (card #248,
  changed since: last section).
- **Short pitch:** our adapter refuses all six (`0x8007000e`; for A8 and R8 the control is refused too). **WARP creates
  all six**, and what it reads back differs from the data given. So the card's expectation that both refuse a short
  pitch does not hold (card #249).
- The 1D case is as in #173: created, not read back on our adapter (#218).
- Code 0 before and after, no minidump, bugcheck 1001, application error or display or TDR event; `journalctl -k` on
  the host (27 kernel lines, watched during the run) had no `NVRM: Xid`. No memory pressure.

## Who makes R8 or A8 render targets, and the opt-in 4x profile (card #239, 2026-12-01)

Signed trial 2026.11.30.6130 (`main` at `27906a58`, clean tree; `OSVGPU_DDI_TRACE=1`, `OSVGPU_INTERNAL_RGBA8_4X=1`),
slot c01, round r0009, one install and two traced cold boots. A process opts into the 4x profile only when
`OSVGPU_RGBA8_4X_QUALIFY=1` is in its environment; every other process, `dwm.exe` among them, got none.

**Device creation with the 4x profile: works at 10_0 and 10_1, and R8 and A8 answer as without it.**
`tools/d3d11_caps_dump.c` ran at both levels with and without the variable and made a device each time. With it, the
answers change for 11 formats: the RGBA8 family (27 to 32), BGRA8 (87, 90, 91), and `R24G8_TYPELESS` and `D24S8`
(44, 45). The answers for formats 60 to 65 are the same with and without it: `R8_UNORM` (61) and `A8_UNORM` (65)
say render target, **not** multisample render target, and quality levels 1, 0, 0, 0 for 1, 2, 4 and 8 samples.
WARP says multisample render target for both.

`test_d3d11_byte_targets` ran in both modes, each without and with the variable. The driver's format answers in the
traces carry the 4x render-target bit in one process of each pair, so the opt-in reached the test.

- Default mode: 220 of 220 checks pass both times; the two outputs are the same line for line.
- `--mrt-d2d`: 114 checks and the same 4 failures both times (the outputs differ only in the runner's exit line).
  All four are the clear of the RGBA8 target in slot 1, with an R8 or A8 target in slot 0, to (37/255, 0.9, 0.1,
  211/255), at 100x20 and 513x257: the first difference is green 229 where WARP has 230, card #238's.

**`dwm.exe` and Edge: no R8 or A8 render target seen.** In all 52 per-process logs that were on the guest at the end, a
search read every resource size query (`ResAsk`; the D3D10/11 driver gets one for each resource it is asked to create),
every render-target view query (`RtvAsk`) and every `Opened` line, for formats 60 to 65. R8 or A8 with a render-target
bind, or a view of one, appears **only in the test's processes** (168 lines, so the search finds them). No process
opened a surface of these formats (the opened ones were RGBA8 or BGRA8).

- `dwm.exe` (one log per boot, 544 and 434 size queries): nothing in formats 60 to 65. In the first boot Notepad, an
  Explorer window and Settings' display page were opened as the signed-in user, and the Windows key and then Esc were
  sent. (A first pass of the same script through the guest agent ran in session 0 and showed no window.)
- Edge 158.0.4370.45, without the variable: its processes asked for 0 to 10 resources each, none R8 or A8.
- Edge with the variable (its processes opted in, by the same trace answers): 418 size queries for `R8_UNORM` across
  four processes, **every one with a shader-resource bind only**; no `A8_UNORM`, no R8 render target and no
  multisampled resource.

This is what these runs asked for, not what Edge or the compositor can ask for. The pages:
`tests/desktop_browser_probe.html` with, added for this run, a 2D canvas of ellipses with a shadow blur, a curve and a
line of text (the copy is with the card's evidence); the launches for Edge's own GPU report show `about:blank`. The
trace does not show which target a draw uses.

**Edge itself drew on the vGPU only with the variable** (second boot, no other window open; flags `--use-angle=d3d11
--ignore-gpu-blocklist --disable-features=msEdgeWelcomePage,SkiaGraphite,CalculateNativeWinOcclusion
--disable-gpu-sandbox --force-color-profile=srgb`, one run each with the legacy Edge visible-pixel probe):

- With it: **PASS, 10 of 10 screen captures** matched the probe's blocks, the WebGL one among them. The GPU process had
  loaded `osvgpu-wddm-umd.dll` and `osvgpu-shader-compiler.dll`, the title named the vGPU as WebGL renderer, and the
  first capture (looked at) shows the canvas shapes and text. A separate launch for Edge's own GPU report counted no
  GPU process crash.
- Without it: the window was still blank in the first capture, about 30 s after the start, the title still said
  `starting`, and no capture showed the probe, though the GPU process there at that time had our driver loaded. The
  separate report launch counted 2 GPU process crashes (1 in the first boot, where the GPU process of the check ended
  with `--use-gl=disabled`).
- Edge's report gave `maxMsaaSamples` **0 both ways**. Why the opt-in answers let it draw was not examined, and the
  first boot's captures say nothing about drawing: a Settings window covered the probe and its marker read (249, 0,
  249), so the second boot changed three things at once (no other window, and the last two flag changes). Edge with its
  default flags was not run, and no frame rate was measured.

**Run health.** At the end of each traced boot: Code 0, no minidump, bugcheck 1001, application error event or display
or TDR event in the searches made. A live `journalctl -k -f` watch on the host, separate from the session scripts,
ran whenever the guest did; `journalctl -k` over the whole window (174 kernel lines) has no `NVRM: Xid`, and the same
search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory pressure. The child was then reset to the
base and shut off.

## Creation data whose pitch is shorter than a row (card #249, 2026-12-01)

**The documented rule: it is not an error.** The Direct3D 11.3 functional specification, section 5.5 "Resource
Dimensions" (<https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm>; the copy read on
2026-12-01 has SHA-256 `b3eeee598d3d0737f6aaff7121cd0fff9a2265e35b682ab7f6e62b4b45f476f9`):

> Resource pitches are always expressed in bytes, and indicate the memory delta between the start of pixel rows or
> array slices, with the only exception being block compressed formats, where the pitch is defined as between between
> 'block' rows instead of pixel rows. Pitch values are restricted only to non-negative integers, intentionally
> including zero for which the first row will be replicated to all rows.

So with a short pitch, row y (of blocks, for a block format) still starts y times the pitch after the first, and the
rows overlap in the data given. The Microsoft Learn pages for `D3D11_SUBRESOURCE_DATA`, `D3D10_SUBRESOURCE_DATA`,
`D3D10_DDIARG_SUBRESOURCE_UP` and `CreateTexture2D`, read the same day, call the pitch the distance from one row to
the next and state no minimum. The runtime is stricter than the quoted text in one case seen: 2D creation data with
pitch 0 on a one-row subresource is `E_INVALIDARG` on WARP too (#173, #224, and this run).

**The driver now follows the rule** (default builds). The five creation checks that wanted a pitch of at least a row
for two rows or more (BC, `R32G32B32A32_FLOAT`, arrays, mip chains, single level) are one helper,
`osvgpu_creation_pitch_valid`: any pitch, as long as the data's extent fits the address space. This replaces what the
#173 section above says about short pitches with more rows. The creation uploads already read each row at y times the
pitch, so they are unchanged; they read less of the caller's memory with a short pitch than with a full one.
#249 left `UpdateSubresource` as it was; card #276 changed it (see "Updates with a pitch shorter than a row" at
the end).

**Guest run.** `test_d3d11_one_row_pitch` now compares every byte read back with the byte given at y times the pitch,
for every variant, and expects a short-pitch create to work. c02, base b0004, release driver, then signed trial
2026.11.30.6237 (default switches; the package log records `c0784713` plus the six staged files before `make`;
archived tree `9f00d7ee`, whose driver source is this change's), installed and cold booted once. D3D11 and D3D10,
each on the vGPU and on WARP, as the signed-in user.

| The six short-pitch cases (one byte less than a row) | WARP, D3D11 and D3D10 | vGPU 6237, D3D11 and D3D10 |
| --- | --- | --- |
| 8x4 RGBA8 4 mips, default and staging; 8x4 RGBA8 4 mips 2 layers; 32x8 BC3 4 mips, no bind flags | created, 0 bytes differ | created, 0 bytes differ |
| 8x4 A8 and R8, 4 mips | created, 0 bytes differ | `0x8007000e`, as their ordinary-pitch control is (#248): **not shown on the vGPU** |

Apart from the A8 and R8 mip chain lines, every result line of the vGPU is the same as WARP's under both runtimes.
All four runs end `FAIL`: the 2D pitch 0 variants expect a create that the runtime refuses, and the Direct3D 10
runtime refuses the 64x1 BGRA8 control on both adapters. The vGPU's extra failures are the A8 and R8 mip chains. #224's counts of bytes that differed on WARP (96 of 172 and so on) were against the data taken a full row
apart; by this rule WARP's contents are exactly right.

Offline (`test_umd_draw` in the UMD sweep): the one-row creation route test now makes each of its 16 routes three
times, with two-or-more-row subresources at a wider pitch, one byte short and 0, and compares every uploaded row with
the bytes at y times the pitch. Ten changes each make `test_umd_draw` fail, several at an older test that runs
before the route test: each of the five old refusals put back, and each of five uploads made to take the row's own
size for the pitch (the upload through a lock, for shared surfaces, was not changed this way). Older tests that
expected the refusal now expect the create. Pitch 0 with two or more rows is shown offline only; no guest run reached it.

After the run: Code 0, no minidump, `MEMORY.DMP`, bugcheck, application error or display/TDR event in the searches;
clean shutdown, and the child was reset to the base. `journalctl -k` on the host from 14:30:48 to 14:34:10 (40 kernel
lines, watched during the scripts) had no `NVRM: Xid`; the search over 2026-11-30 16:25 to 16:26 finds that day's
Xid 31. No memory pressure.

## A8 and R8 mip chains (card #248, 2026-12-01)

**Now created:** a 2D, one-layer A8 or R8 texture with more than one level, either to sample (default or immutable
usage, shader-resource bind only) or to stage. **Still refused:** arrays, chains with a render-target bind or
generated mips, dynamic, shared and presented ones, and 1D and 3D textures of these formats.

**Why they were refused.** The user-mode driver's one-byte rule refused any level count but 1, and the shared
block-linear chain rule gave R8 one level only. (A8 chains were already taken by that shared rule, and so by the
miniport's allocation check.)

**Change.** The one-byte rule no longer tests the level count; the rules for chains that follow it take such a
texture only to sample or to stage. The new `osvgpu_resource_mip_layout_make` gives an R8 chain the layout an A8
chain has (one byte a texel, one GOB per block). The driver's admission and creation use it, and so does
`osvgpu_mip_layout_from_resource`, so the miniport's allocation check now takes an R8 chain too.
`osvgpu_color_mip_layout_make` is unchanged, and with it its other callers. The layout of linear (staging) chains
and the two copy paths over it assumed four bytes a texel; they now use the format's size.

**Offline.** `test_mip_layout` compares R8 and A8 chain layouts at six sizes with the one-byte layout.
`test_umd_draw` takes a 300x12, nine-level chain of each format through admission (with the refused shapes), creation
data, staging copies (row padding untouched), `Map` of each level and a boxed one-level copy. The present-pitch
replay runs the miniport's `CreateAllocation` over a 64x64, seven-level chain of each format and refuses five other
descriptors before pinning (pitch, byte count, level count 8 and 0, width). Reverting a new driver line makes one of
these fail; the exception is the zero texel size guard in the linear layout function, which no caller can reach.

**Guest.** Signed trial 2026.11.30.6132 with default switches (the build script recorded `main` at `c0784713` with
the staged tree `a79e2363`, this change without this note), slot c01, round r0009, one install and one cold boot
after it, each program run once on the vGPU and once on WARP. The vGPU device is feature level 10_1 here, WARP's
11_0.

- `test_d3d11_byte_textures --mips`: **84 of 84 checks pass on both**, and the two outputs' check lines are the
  same. A8 and R8 at 64x32 (7 levels), 300x12 (9) and 1024x1024 (11). Steps: an immutable and a default chain with
  initial data; `UpdateSubresource` of a rectangle in levels 1 and 2, then of all of level 0; a mapped staging chain
  copied to a second staging chain and to the texture; a rectangle copy into level 1 and a whole-level copy into
  level 2 from another staging chain; and a view that starts at level 2. After each step on a sampled texture, every
  level is read back through a staging chain **and** point-sampled with `SampleLevel` (ps_4_0) into an RGBA8 target:
  A8 as (0, 0, 0, a), R8 as (r, 0, 0, 1). The staging-to-staging copy is only read back; the view is only sampled.
- The program's single-level cases: 43 of 43 pass on both.
- `test_d3d11_one_row_pitch`, Direct3D 11 and 10: the **8x4, four-level A8 and R8 chains are created and read back
  with 0 of 43 bytes different, as on WARP** (on trial 6128 both runtimes got `0x8007000e`). With pitch 0 both get
  `E_INVALIDARG`, as on WARP. **A short pitch is still refused** (`0x8007000e`) where WARP creates the chain (card
  #249; trial 6132 did not include #249, and the two have not run together on a guest). Against card #224's saved output, the other changed vGPU lines are the 1D RGBA32F case in Direct3D 11,
  which now reads back (#218's change), and the totals. WARP's case lines are the same as then. The program still
  ends `FAIL`: its count includes creates that WARP refuses too (pitch 0). (With #249 in the
  same trial, a short pitch is created too: card #287, in its section below.)

**Not tested:** linear or anisotropic filtering, a level chosen by derivatives, other shader models and stages;
copies from a sampled chain into a part of another texture, and between two sampled chains; chains larger than
1024x1024; any program besides these two.

**Run health.** Code 0 after the boot and at the end, no minidump, bugcheck 1001, application error or display or
TDR event in the searches made. A live `journalctl -k -f` watch on the host, separate from the session script, ran
while the guest did; `journalctl -k` over the window (28 kernel lines) has no `NVRM: Xid`, and the same search over
2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory pressure. The child was then reset to the base and shut
off.

## A8 and R8 chains filtered on a guest (card #278, first piece, 2026-12-01)

**Test only; no driver change.** `test_d3d11_byte_textures --filter` makes a vGPU device and a WARP device in one
process, draws a 64x64 A8 and R8 chain (seven levels, each with its own texels) through the same sampler on both, and
compares every target pixel, allowing a difference of 2 in a channel. It also copies a sampled chain to another one, a
box of level 1 into a single-level texture and a box of level 2 into level 1 of another chain, and compares every byte.

**Guest:** signed trial 2026.11.30.6138 with default switches (the build script recorded `main` at `6db44646` with the
staged test change only), `c01`, base `b0004`, round r0009; two sessions, each one install and one cold boot, the
program once in each. The second run's program also counts the vGPU pixels still holding the clear colour; its 20 check
lines are the same as the first run's. The vGPU device is feature level 10_1 here, WARP's 11_0.

| Case, for A8 and for R8 | Result |
| --- | --- |
| bilinear, point mip: levels 0, 1 and 3 into 48x48 | within 2; at most 9 pixels of 2,304 above 1 |
| trilinear: levels 0.5, 1.25 and 2.75 into 48x48 | within 2; at most 11 above 1 |
| trilinear, level from derivatives: into 24x24 and 10x10 | within 2; at most 2 above 1 |
| copies (the three above) | all 15,018 bytes as WARP's |
| **anisotropic, 4x**, from derivatives into 48x12 | **nothing drawn:** all 576 vGPU pixels keep the clear colour; WARP draws |

- **The anisotropic draw is dropped, and the application is not told.** By the code (`osvgpu_draw_textures`), outside
  its special BC1 and BGRA array profiles, a draw with an anisotropic sampler is admitted only when its stage is the
  pixel stage and binds one view, an RGBA8 or BGRA8 one; an A8 or R8 view does not count, so the draw is rejected.
  The test saw no failed call and no device removal.
  Nothing refuses it where the application could learn of it: the sampler and textures are created, and the draw is
  dropped. This is an open defect, not something the driver declines to offer; nothing was changed here (card #302).
  (Card #302 has since admitted these draws, in "Anisotropic sampling of A8 and R8".)
- At both sessions' guest readings: code 0, no minidump, bugcheck 1001, application error or display or TDR event.
  A live `journalctl -k -f` watch on the host ran during each; `journalctl -k` over the sessions (40 and 35 kernel
  lines) has no `NVRM: Xid`, and the same search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory
  pressure. The child was then reset to the base and shut off.
- **Not tested:** other `MaxAnisotropy` values, address modes other than clamp, other texture sizes, shader models above
  4.0, and anisotropic sampling of an RGBA8 chain in this test. The rest of card #278 (arrays, render-target and
  generated-mip chains) was not looked at.

## #248 and #249 in one trial (card #287, 2026-12-01)

Signed trial 2026.11.30.6139 with default switches from `eb1ca357` (`main` as it was, clean tree, recorded by the build
script before the build; it has #248 and #249). `c01`, base `b0004`, round r0009. Three starts: the first one after the reset shut itself off after 5 s; the second came up
on the release driver 6000, where 6139 was installed; the third was the one cold boot with 6139, where the program ran.
`test_d3d11_one_row_pitch` ran once through Direct3D 11 and once through Direct3D 10, on the vGPU and on WARP. The
build command and the program's hash are saved with the card; a second build with the same command is byte-identical
(`-Wl,--no-insert-timestamp`).

- **Every case line is the same on the vGPU and on WARP, in both runtimes.**
- **The six short-pitch cases are created on both**, the A8 and R8 four-level chains among them, and each reads back
  with 0 bytes different (the program compares with the data at `y * pitch`).
- Pitch 0 is refused (`E_INVALIDARG`) in 12 cases in each runtime; the 1D 16-texel texture is created with it, in
  Direct3D 11, as before (#173). The Direct3D 10 64x1 BGRA8 case is refused at either pitch on both.
- The program ends `FAIL` on both adapters with the same totals (12 of 32 and 13 of 30): its count includes those
  refusals.
- Code 0, no minidump, bugcheck 1001, application error or display or TDR event. A live `journalctl -k -f` watch on the
  host ran during the session; `journalctl -k` over it (47 kernel lines) has no `NVRM: Xid`, and the same search over
  2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory pressure. The child was then reset to the base and shut
  off.
- **Not run:** sampling any of these textures (that is #248's and #278's test), and `UpdateSubresource` with a short
  pitch (#276).

## Updates with a pitch shorter than a row (card #276, 2026-12-01)

**`UpdateSubresource` now takes any source pitch** (default builds): row y, or row y of blocks, is read y times the
pitch after the first, as #249 made creation do, by the specification text quoted above. Before, with two or more
rows, a pitch below a row was refused by the driver, which removed the application's device.

**Measured first.** `tests/test_d3d11_short_update.cpp` (`make d3d11-short-update-test`) updates a `DEFAULT`
texture from a source that is always as large as a full pitch needs, copies it to a staging texture and compares
every byte of level 0 with the rule's result. A device for every run; Direct3D 11 (feature level 10_0) and Direct3D
10; the vGPU and WARP; six shapes (16x4 RGBA8, whole and an 8x2 box; 64x4 R8; 16x8 BC1; 16x8 RGBA8 with 4 mips;
32x8 BC3 with 4 mips and no bind flags); the full pitch (the control), a row minus 1, and 0. 72 runs.

- **WARP, both runtimes: all 36 runs follow the rule**, pitch 0 (the first row repeated) among them.
- **vGPU with release driver 6000:** the full pitch followed the rule on RGBA8, the box and both mip shapes; **every
  short pitch on those four removed the device** (removed reason `0x887a0020`), under both runtimes. So both runtimes
  hand a short pitch to the driver. That driver is older than this tree: it would not create the R8 or the BC1
  texture (`0x8007000e`, the control too).
- **vGPU with the change** (trial 2026.11.30.6324): all 30 runs on the five shapes other than BC1, R8 among them,
  **follow the rule, with the device left usable.** The six BC1 runs, the control too, created the `DEFAULT`
  texture, but the BC1 staging texture to read it back was refused (`0x8007000e`). The program then skips the update,
  so **no BC1 `UpdateSubresource` ran on a guest**: neither BC1's bytes nor the device's state after a BC1 update was
  checked. The result line is `FAIL: 66 of 72 runs follow the rule`, exit 1, for those six.
- **Byte counts of runs with no read-back are placeholders, not measurements.** Where a texture or its staging copy
  could not be created (the six BC1 runs with the change; R8 and BC1 on release 6000), the program's line says that
  every byte differs from the rule and from the texture as it was ("64 of 64", "256 of 256"). It compared nothing
  there. The removed-reason word on such a line is the state of a device that was given no update. (A line of a run
  whose device was removed also has such counts: nothing could be read back.)

**Change.** The two update paths (`osvgpu_update_untimed` and `osvgpu_update_mip_resource`) now ask only what
creation asks, that the rows' extent fits the address space; the helper is renamed `osvgpu_source_pitch_valid`. The
copy loops already read row y at y times the pitch and take one row's bytes (through a lock, through the upload ring
and into block-linear BC). `osvgpu_bc_upload_pitch_valid` has no user left in the driver; `test_mip_layout` still
tests its BC3 form.

**Offline** (`test_umd_draw` in the UMD sweep): the assertions that expected a refusal now compare the stored bytes
with the source at y times the pitch: a linear texture of four and of one byte a texel (boxes and no box), a one-byte
box, pitch-linear BC3, a block-linear RGBA8 chain, a block-linear BC3 chain and #257's 2D `R32G32B32A32_FLOAT` case.

**Guest.** c03, base b0004, round r0009; one measuring boot of release 6000 after a child reset, then, from another
boot of it, trial 6324 installed (default switches; the build script recorded `main` at `65e50306` with the staged
change, tree `9fc84af0`, which has everything in #276 but this note, though not the later `main` changes) and cold
booted once; the program ran once on each
driver. At the end of each: Code 0, no minidump, bugcheck event or application error, no display or TDR event.
Host `journalctl -k` over both sessions had 116 kernel lines and no `NVRM: Xid` (the search over 2026-11-30 16:25 to
16:26 finds that day's Xid 31). No memory pressure.

**Not covered:** any BC1 update on a guest; on a guest, any level but 0 of the two shapes with mips (only level 0
is updated and read); boxes on block-compressed textures with a short pitch on a guest;
buffers (they ignore the pitch), 1D and 3D textures; depth pitch; deferred contexts; feature levels above 10_0; one
run.

## Anisotropic sampling of A8 and R8 (card #302, one piece, 2026-12-01)

**Change** (user-mode driver and miniport, through the header they share; in default builds). An anisotropic sampler
may now read one A8 or R8 view, under the same conditions as one RGBA8 or BGRA8 view: pixel stage, the only view
there, native format. The one function that says which storage counts is now `osvgpu_aniso_unorm8_view`
(`include/osvgpu/texture.h`). No new feature bit: the driver and miniport of one package take the same rule, and a
new user-mode driver on an older miniport would have such a draw refused at `Render`.

**Offline.** `test_texture` (the validator) takes A8, R8, RGBA8 and BGRA8, linear and as seven-level chains, with 4x,
the last extended mode and the pitch-linear 16x mode (refused on a chain, as for RGBA8); a second view and the vertex
stage are refused, and two views with a trilinear sampler are not. BGRX8 stays refused. `test_umd_draw` gathers a
draw over an A8, R8 or RGBA8 view with 4x and 16x, and drops it with a second view or a BGRX8 view.
`test-wddm-c6-callbacks` sends A8 and R8 draws through the miniport's whole `Render`: 4x at pixel slots 0, 7 and 127
with unbound slot 0's unchecked index at four values, 16x at slot 0; two views, the vertex stage and BGRX8 are
refused, and the ratio reaches the sampler words.

**Guest:** signed trial 2026.11.30.6415 with default switches (`fee1b0ee` plus this change, recorded by the build
script), `c04`, base `b0004`, round r0009, one boot after the install, `test_d3d11_byte_textures --filter` once, the
vGPU and WARP in one process: `PASS checks=34 failures=0`. Sources are the 64x64 seven-level chain and its first
level alone (stored pitch-linear), drawn with texture coordinates 0 to 1 into 48x24, 48x12, 48x6 and 48x3 targets
with `MaxAnisotropy` 2, 4, 8 and 16.

- **All 16 anisotropic A8 and R8 pictures are drawn** (no pixel left at the clear colour). **In the stored channel**
  (red for R8, alpha for A8) each is exactly what the vGPU draws from the RGBA8 twin, which holds the same bytes in that
  channel and other values in the rest: largest difference 0. The channels the format does not store equal WARP's.
  The twin's other channels were not compared.
- **They are not WARP's.** In the sampled channel the largest difference from WARP, over A8 and R8, is:

| `MaxAnisotropy` | 2 | 4 | 8 | 16 |
| --- | --- | --- | --- | --- |
| chain | 26 | 32 | 34 | 19 |
| one level | 1 | 20 | 13 | 7 |

  In each of the 16 cases the RGBA8 twin differs from WARP's RGBA8 picture in that channel by the same largest amount and the same
  count of pixels above 2. So the A8 and R8 views add no difference of their own; why this GPU's anisotropic
  pictures differ from WARP's, and whether Direct3D allows that much, was not examined. (Card #325 has since
  read the specification on this: see "What Direct3D specifies about anisotropic filtering".)
- The bilinear and trilinear cases stay within 2 of WARP, and the copies match all 15,018 bytes.
- At the readings before and after the run: code 0, no minidump, `MEMORY.DMP`, bugcheck 1001, application error or
  display reset; no display or TDR event at the end. A live `journalctl -k -f` watch on the host ran during both parts
  of the session; `journalctl -k` over 16:55:10 to 16:59:12 (27 kernel lines) has no `NVRM: Xid`, and the same search
  over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory pressure.

**Not shown:** other `MaxAnisotropy` values, address modes other than clamp, other sizes, BGRA8 on a guest, sRGB
views, and deferred contexts.

**Still, the rest of #302 (card #325):** A8 and R8 arrays, chains with a render-target bind and generated mips are refused as
before.

## What Direct3D specifies about anisotropic filtering (card #325, one piece, 2026-12-01)

**Answer: in what was read, Direct3D does not fix the pixel values of anisotropic filtering of a 2D texture, so
differing from WARP is not by itself a breach of it.** The passages read give no rule that the difference breaks; whether this GPU meets the
parts that are specified is open (card #340). It does not
explain this GPU's pictures in detail, and it does not show that they meet the parts that are specified. Reading
only; nothing ran on a guest or a GPU.

**Source:** Microsoft's [Direct3D 11.3 functional
specification](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm), fetched 2026-12-01
(2,208,643 bytes, SHA-256 `b3eeee59…76f9`). Read: every line that mentions anisotropy, the contents list of 7.18,
7.18.11 from its start to its end, the passage of 7.18.6 on filters built from taps, and 7.18.13. The rest of the
specification was not read for this, nor the reference rasterizer.

- **What is specified for a 2D texture is the footprint's description** (7.18.11): from the derivatives, a ratio of
  anisotropy (clamped to `MaxAnisotropy`), the direction of the line, and an LOD. Even for the footprint it says:
  "it is also important to use these modified vectors to calculate the proper filtering footprint. D3D11.3 will allow
  approximations to this effect. The following describes the ideal transformation". No bound on the approximation is
  given there. Where the footprint's minor length is under one texel, two behaviours are named and "WHQL must
  therefore allow implementations that support either behavior - clamping or not."
- **How the line is sampled is not specified in what was read.** 7.18.6 mentions that such filters "choose their
  "taps" by perturbing normalized texture coordinates (e.g. walking the line of anisotropy in Anisotropic Texture
  Filtering)". No passage read gives the number of taps, their positions or their weights, and the contents of 7.18
  have no section on filtering along the line for 2D textures. (7.18.13, "does not have specified/required behavior
  except that it must at least behave no "worse" than tri-linear filtering would", is about cube textures only and is
  not used here.)
- **#302's cases do not rest on the named clamp:** in all four targets the footprint is 64/48 = 1.33 texels across,
  over one, and its long side is 2, 4, 8 or 16 times that, equal to the case's `MaxAnisotropy`. So the ratio and LOD
  have one ideal value in each case, and what is left open is how it is sampled and how closely the footprint is
  approximated.

**What follows, and what does not.** WARP's picture is one implementation's choice; a test that demands it, within any
number, demands more than was found in the text. #302's measurements stay as they are: up to 34 levels apart, the same
for RGBA8 as for A8 and R8. **Not shown:** that this GPU computes 7.18.11's ratio, direction and LOD, or approximates
them well (no case isolated them); why its pictures differ from WARP's (no tap positions were measured on either);
and anything about quality. No defect is filed: nothing read is shown broken. This is not a finding that the pictures
are correct.

**Still, the rest of #325 (card #340):** A8 and R8 arrays, chains with a render-target bind and generated mips are refused as
before. By the code, `CheckFormatSupport` answers sample, render target and blendable for both formats, while a chain
with a render-target bind is refused; what an application meets there was not run. And the anisotropic difference
from WARP is still not explained, nor shown to meet 7.18.11's ratio, direction and LOD or 7.18.16.3's range rule.

## The 16x16 R8 texture refused on release 6000 (card #340, offline, 2026-12-03)

G01's guest probe on release 2026.11.30.6000 (card #340, 2026-12-03) had a single 16x16 `R8_UNORM` sampled texture
refused with `0x8007000e` while the same `A8_UNORM` texture was created. **The cause is the release's age, not the
size.** Release 6000 was built from `46ba44cd` (on `main`: `213b3268`, 2026-11-30 13:59), before #141 (`71c6eb5a`, 16:51 the same day) gave
R8 storage. In that tree `osvgpu_color_texel_bytes` (`include/osvgpu/escape.h:86-92`) returns 1 for A8 only, so
`osvgpu_resource_admission` refuses R8 as an unknown format (`src/um/osvgpu_umd_stub.c:2795-2801` there). A refused
`CalcPrivateResourceSize` reaches the application as `E_OUTOFMEMORY`. In this tree the same texture is admitted and
created (`escape.h:87-100`, `osvgpu_byte_color_format`). The earlier R8 guest results (64x16 and 2048x2048 in #163,
render targets in #206, chains in #248) ran on trials built after #141, so they agree with this.

**Why the application sees support that the driver refuses.** The runtime reports the feature level's required support
for a format, whatever the driver says. Release 6000's driver said sample-only for A8 and nothing for R8_UINT, yet the
application read `0x0006f3f0` (render target, blend, mip, mip autogen among them) and `0x005251f3` (#340, #386). This
tree's `osvgpu_check_format_support` (`osvgpu_umd_stub.c:4816-4820`) says sample, render target and blend for A8 and R8,
and 0 for the formats below. **The driver cannot withdraw those bits**, and a D3D10/11 driver can refuse a creation only
with a size of -1 (or `E_OUTOFMEMORY` through `pfnSetErrorCb`), which the runtime reports as `E_OUTOFMEMORY`.
`E_INVALIDARG` comes only from the runtime's own checks.

**Still refused in this tree, and why (follow-up of #340):**

- A8 and R8 **arrays**, any usage, staging too (`osvgpu_umd_stub.c:2984-2994`, `ArraySize != 1`). Tiled arrays
  (`osvgpu_color_array_layout_make`, the miniport's `TILED_ARRAY` check and the array texture header) take four-byte
  formats only.
- A8 and R8 **chains with a render-target bind**, with or without `GENERATE_MIPS` (`:2984-2994` for the misc flag,
  `:3071-3080` for the bind). An RGBA8 chain with a render-target bind is refused too, unless it has
  `GENERATE_MIPS`. `osvgpu_generate_mips_untimed` (`osvgpu_umd_mip.inc:203-205`) takes RGBA8 and BGRA8 only, and a draw
  into a chain level goes through a single-level backing and two copies. The miniport takes one-byte copies only between
  pitch-linear single-level surfaces (`osvgpu_wddm_byte_copy_surface`).
- **`R8_UINT`, `R8_SNORM`, `R8_SINT`, the four `R8G8` formats and the five `R16` formats** have no storage
  (`osvgpu_color_texel_bytes` gives 0), so every texture of them is refused. Supporting them needs storage, upload,
  copy, texture-header and draw-admission work in the driver and the miniport. A typed-buffer table exists
  (`osvgpu_texel_formats`, `texture.h`), but no texture path.

`test_umd_draw` (`tests/test_umd_card340.inc`) creates the probe's 16x16 A8, R8 and RGBA8 textures, sampled with and
without data and staging, and checks the rows. It keeps the shapes above refused and the driver's answer 0 for the
twelve formats. Built against `46ba44cd`, the same test stops at the R8 texture.
