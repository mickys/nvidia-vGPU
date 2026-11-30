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
chains and arrays of these formats are still refused.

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
typeless, MSAA, shared, mapped and presented textures, which are still refused.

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

Code 0 before and after, no minidump, bugcheck 1001, application error or display or TDR event; `journalctl -k` on
the host (38 kernel lines, watched during the run) had no `NVRM: Xid`. **Not run:** DWM or Edge creating an A8
target, and the opt-in 4x profile (card #239).

## Not covered

Edge was not run: its GPU path needs the 4x sample counts that this build does
not report (`edge-skia-msaa-20261130.md`, cards #75 and #140), and no
diagnostic build with them was made. Mip chains, arrays, `Map` of dynamic
textures and other one-byte uses were not run.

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
- **The 1D texture's contents were not read back on the guest.** The driver creates no 1D staging texture, with or
  without data (`0x8007000e`, also on 6117), and a pixel shader that samples a `Texture1D` is still refused
  (card #216). So on the vGPU this shows creation and an intact device only; WARP reads its 256 bytes back equal.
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
  ordinary pitches. The **A8 and R8 mip chains are refused** (`0x8007000e`) where WARP creates them (card #248).
- **Short pitch:** our adapter refuses all six (`0x8007000e`; for A8 and R8 the control is refused too). **WARP creates
  all six**, and what it reads back differs from the data given. So the card's expectation that both refuse a short
  pitch does not hold (card #249).
- The 1D case is as in #173: created, not read back on our adapter (#218).
- Code 0 before and after, no minidump, bugcheck 1001, application error or display or TDR event; `journalctl -k` on
  the host (27 kernel lines, watched during the run) had no `NVRM: Xid`. No memory pressure.
