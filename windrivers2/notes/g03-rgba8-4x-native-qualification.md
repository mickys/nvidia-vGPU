# G03 native RGBA8 4× qualification

Build a dedicated WDDM candidate with `OSVGPU_INTERNAL_RGBA8_4X=1`,
`OSVGPU_ENABLE_D3D10_CLEAR=1` and `OSVGPU_EXPERIMENTAL_D3D10_1=1`.
The UMD snapshots the process-local `OSVGPU_RGBA8_4X_QUALIFY=1` at device
creation. Only that diagnostic device reports one quality level at 4×
for RGBA8 UNORM and the optional DDI multisample render-target bit.
The same per-device opt-in gates private 4× resource sizing and creation
on both D3D10 dispatch tables. Rejected creation performs no allocation.
4× resources cannot be opened as shared resources, and RTV creation and
binding require an allocated resource owned by the device. Clear and draw
require a valid target. The resolve callback is installed only on opted-in
diagnostic devices. Ordinary 1× resources and capability answers use the
existing paths. The qualification DDI still rejects multisample loads,
other multisample formats and counts, and 4× requests outside the private
allocation restrictions.

After verifying the selected signed package and Code 0 on the isolated
G03 child, run these with a bounded wait and capture the process exit and
output:

- `osvgpu-d3d11-rgba8-4x-test.exe --nvidia` is the public control. Expect
  exit 2 after the 1× draw/readback control, with no 4× submissions.
- `osvgpu-d3d11-rgba8-4x-test.exe --warp` is the pixel reference
  using `D3D11_STANDARD_MULTISAMPLE_PATTERN`.
- `osvgpu-d3d11-rgba8-4x-test.exe --qualify-nvidia` sets the opt-in for
  that process and explicitly selects the NVIDIA PCI adapter. It allocates
  a 9×5 4× render target, clears it to blue, and resolves it to a linear
  1× RGBA8 texture. It then draws a red triangle with all samples enabled.
  Its vertical edge bisects the center column, so the second resolve
  must show four red columns, one half-red/half-blue column, and four
  blue columns. It then checks each of the 16 sample masks with a
  distinct full-coverage draw color and a fresh clear before each draw.
  Another resolve checks the combined result of four singleton draws
  against the same target without an intervening clear. For sample identity
  the probe uses the centroid fixture's odd-sixteenth horizontal and vertical
  edge sweeps with singleton masks. The center pixel brackets the covered
  position of each bit against the standard 4× order. It also checks that
  all 23 non-identity permutations of the captured sweep rows fail the
  same comparison. The NVIDIA path uses quality zero and requires that
  order in the rasterized result. The probe prints both requested and
  runtime-reported texture quality. Every staging readback checks all 45
  pixels and device health. The 1× full-mask
  draw/readback runs before and after the 4× cases. The probe prints
  its selected adapter and loaded UMD/compiler
  paths. Hash those exact paths and match the running SYS to the package.

Use the lane's approved cold procedure on a disposable overlay with
private EFI/TPM. A DISM success establishes staging. Require selected INF,
catalog/signer, loaded hashes, Code 0, device and shell health, and unchanged
security before launching the probe. Stop at failed selection or startup
and restore the saved baseline definition. Preserve the baseline and other
Driver Store packages, and leave the host prototype offline. The draw and
readback are offscreen and require no swap chain, compositor, browser or
game workload.

## Offline integration

`test_umd_draw.exe --rgba8-4x-compiled <absolute-path-to-candidate-umd>`
uses the loaded UMD's OpenAdapter10_2 and 10.1 device table. D3DCompile
compiles the same HLSL as the probe. The candidate UMD loads its package
compiler, compiles the SM4 shaders to SM89, and uploads the SPH and machine
code. The fixture binds the callback allocations, invokes the production
C997 encoders used in WDDM Render, independently decodes target, AA,
sample positions, mask, and program bindings, then observes the resolve
lock/unlock and cleanup. Callback memory and allocation VAs are fixture
inputs. This mode never synthesizes clear or raster pixels, and it does
not exercise the Windows scheduler, actual KMD submission, GPU execution
or hardware readback.

The older `--rgba8-4x-on` callback oracle remains a regression control
for private storage and resolve. It sets the process opt-in.
`--rgba8-4x-compiled-10.0` exercises the compiled route through OpenAdapter10.
`--rgba8-4x-off` and `--rgba8-4x-off-10.1` verify capability, size, direct
creation and downstream rejection with opt-in disabled.
`--rgba8-4x-release` and `--rgba8-4x-release-10.1` repeat those checks on a
build with the 4× flag disabled and the process opt-in requested.

Use `test_umd_draw.exe --rgba8-production <absolute-path-to-production-umd>`
for the FL10.1 production control with the diagnostic environment request
set. `--rgba8-production-10.0` runs the same control on the 10.0 table. This loads the stock DLL and checks the UNORM and sRGB quality levels
and resource admission for counts 0 through 32, the single-sample target
and mask state in an encoded draw, and the absent resolve callback.

## BGRA8 in the same profile (card #140, 2026-11-30)

A build with `OSVGPU_INTERNAL_RGBA8_4X=1` now also takes BGRA8 4x colour
targets. The switch now reaches the miniport too, so build the UMD and the
miniport together with it. On a device that has opted in, the UMD reports one
4x quality level and `MULTISAMPLE_RENDERTARGET` for `B8G8R8A8_UNORM` and
`B8G8R8A8_UNORM_SRGB`, creates them offscreen with the RGBA8 sample storage,
and resolves them on the CPU in their own channel order. The miniport takes
the allocation, its clear and its draws; the packets differ from RGBA8 only in
the render target's hardware format (`test_draw_bgra8_4x`).

Not covered: BGRA8 with 4x D24S8 (at #140 the UMD bound depth only with
`R8G8B8A8_UNORM`; card #228, at the end, changes that binding), the swap-chain discard form, `DXGI` Blt from a BGRA8 4x
surface, typeless parents, and the Vulkan 4x paths and GPU resolve command,
which stay RGBA8. Default builds are unchanged.

Offline, the callback fixture creates, binds, clears, draws and resolves a
BGRA8 4x target through the driver's callbacks after its RGBA8 run, in plain
`test_umd_draw` and in `--rgba8-4x-on`. A software model writes the samples in
place of the GPU's clear and draw, so this checks the driver's packets,
bookkeeping and CPU resolve, not rendering. The two compiled modes stay RGBA8,
because they also bind 4x D24S8.

At #140 none of this BGRA8 work had run on a GPU, and the probe
`osvgpu-d3d11-rgba8-4x-test.exe` was still RGBA8 only; #184 added `--bgra8`,
see below. #140 noted that a native run may fail already at device creation:
`edge-skia-msaa-20261130.md` (card #75) records the runtime failing device
creation when a typed format answered 4x and its typeless parent did not.
`B8G8R8A8_TYPELESS`, like `R8G8B8A8_TYPELESS`, then answered 0 at 4x in this
profile, so typeless parents might have to answer first.
Until card #184, no record in `notes/` showed a native NVIDIA run of this
profile.

## First native run (card #184, 2026-11-30): the opted-in device is not created

Signed trial 2026.11.30.6208 (`main` at `55fb8b99`,
`OSVGPU_INTERNAL_RGBA8_4X=1` for UMD and miniport; the two other switches above
are on by default), slot c02, base b0004, feature level 10_1 requested through
`D3D11CreateDevice`. The probe gained `--bgra8` for this run (same cases,
colours checked in B, G, R, A byte order) and prints the middle row of every
readback.

| Run | RGBA8 | BGRA8 |
|---|---|---|
| `--warp` | exit 0: 4x, all cases and the sample identity | exit 0 |
| `--nvidia`, release 2026.11.30.6000 | exit 2: 4x levels 0, 1x control passed | exit 2 |
| `--qualify-nvidia`, release 6000 | exit 2: levels 0 (a default build ignores the opt-in) | exit 2 |
| `--nvidia`, trial 6208 (opt-in off) | exit 2: levels 0, 1x control passed | exit 2 |
| `--qualify-nvidia`, trial 6208 | **`D3D11CreateDevice`=`0x887a0020`** (`DXGI_ERROR_DRIVER_INTERNAL_ERROR`), exit 1 | the same |

So **no 4x target was created, cleared, drawn or resolved on the GPU**, and no
pixel was compared with WARP. `--bgra8` only chooses the probe's formats: the
device fails before any of them is used. The suspected cause is the
one `edge-skia-msaa-20261130.md` (card #75) records on a throwaway driver, a
typed format that answers 4x while its typeless parent answers 0; that it is the
cause here was not shown (no DDI trace was taken). The fix belongs to card
#155. The guest had no bugcheck or minidump, kept Code 0, and `journalctl -k`
on the host showed no Xid in the run's window.

## The qualification device is now created (card #155, first piece, 2026-11-30)

The runtime fails `D3D11CreateDevice` on an opted-in device with `0x887a0020`
unless its 4x answers are consistent. A DDI trace showed the query where it
stops. Two things were needed, both now in the profile (opt-in only; default
builds answer as before):

- the typeless parents `R8G8B8A8_TYPELESS`, `B8G8R8A8_TYPELESS` and
  `R24G8_TYPELESS` answer one level at 4x, as their typed formats do, and
  `D24_UNORM_S8_UINT` also reports `MULTISAMPLE_RENDERTARGET`;
- the rest of the RGBA8 family, `R8G8B8A8_UINT`, `SNORM` and `SINT`, reports
  `RENDERTARGET`, `MULTISAMPLE_RENDERTARGET` and one level at 4x. **The driver
  renders none of the three:** the answers are there only so that the runtime
  creates the device, and creating a resource of them at 4x is still refused (as
  is every typeless 4x resource). A program that trusts these answers on a
  qualification device fails at creation.

With throwaway diagnostic builds (not in the tree): the typeless parents alone
still failed at the `UINT` query; parents plus the D24S8 bit still failed there;
the BGRA8 and D24S8 families alone, with the D24S8 bit, did create a device (no
RGBA8 4x then). The two view formats of the D24S8 family answer 0, as on WARP.

Native, signed trial 2026.11.30.6214 (this change on `main` `bf504c44`,
`OSVGPU_INTERNAL_RGBA8_4X=1`), slot c02, the probe of card #184 with `--bgra8`:
`--qualify-nvidia` exits 0 for RGBA8 and BGRA8, including the clear, edge, all
16 sample masks, accumulation and the standard-sample-position sweep with its 23
rejected permutations; `--warp` exits 0 too, and all 85 printed readback rows of
each format are byte-identical between WARP and the vGPU. `--nvidia` without the
opt-in still reports 0 levels (exit 2). No bugcheck or minidump, Code 0, and
`journalctl -k` on the host showed no Xid in the session. The probe resolves on
the CPU and uses no depth buffer: 4x D24S8 on the GPU, multisample loads and the
other formats feature level 10_1 requires are not shown.

## Default build, whole readbacks and refused creations (card #198, 2026-11-30)

Signed trials from `main` `ceca6098`: **6216** with default switches and **6217**
with `OSVGPU_INTERNAL_RGBA8_4X=1`, slot c02, base b0004. The probe gained
`--dump-all` (every row of every readback), `--device-levels` (what
`D3D11CreateDevice` answers for 11_0 alone, the list 11_0/10_1/10_0, 10_1 and
10_0, with the 4x levels of RGBA8 UNORM, TYPELESS and UINT) and `--refusals`.

- **Default build (6216):** 10_1 and 10_0 devices are created; every format of
  `d3d11_caps_dump` reports 0 levels at 2x, 4x and 8x at both levels, and its 230
  lines are identical to release 2026.11.30.6000's. With the opt-in set the
  answers are the same (4x probe exit 2). A screenshot taken on 6216 shows the
  desktop with its icons and taskbar.
- **FL 11_0:** a request for 11_0 alone fails with `0x887a0004`
  (`DXGI_ERROR_UNSUPPORTED`) on release 6000 (run with the opt-in off only) and
  on 6216 and 6217 both with and without the opt-in: this driver offers no
  feature level 11_0 (card #189), so no 11_0 device can be created. With the
  list 11_0/10_1/10_0 the opted-in device is created **at 10_1**, with 4x
  (1/1/1).
- **Whole readbacks (6217, opted in):** all 85 readbacks of each format, all 5
  rows of 9 texels (3825 texels per format), are byte-identical to WARP's, for
  RGBA8 and BGRA8.
- **Refused creations (6217, opted in):** `CreateTexture2D` at 4x of
  `R8G8B8A8_UINT`, `SNORM`, `SINT`, `R8G8B8A8_TYPELESS`, `B8G8R8A8_TYPELESS` (as
  render targets) and `R24G8_TYPELESS` (as depth), each answering 4x levels 1,
  returns `0x8007000e` (`E_OUTOFMEMORY`); the device is not removed, and the 1x
  draw and readback afterwards passes. The error code is not the one an
  application would expect for an unsupported format.

No bugcheck or minidump, Code 0 on every boot, and `journalctl -k` on the host
showed no Xid in the run's window.

## 4x D24S8 on the GPU (card #196, first piece, 2026-11-30)

The probe gained `--depth`: 4x `R8G8B8A8_UNORM` with a 4x `D24S8` buffer bound, six cases whose result is known
sample by sample, each resolved and read back (`expected` below is the sum over the four samples). The shader's
vertex stage takes `DEPTH_Z`, 0 by default, so the other cases and the compiled offline fixtures are unchanged.

Slot c02, round r0009, base b0004, trial 2026.11.30.6228 (`main` at `a353d8a0` with `OSVGPU_INTERNAL_RGBA8_4X=1`),
one cold boot. WARP passed all six, exit 0. The vGPU (`--qualify-nvidia`):

| Case | What it shows | vGPU |
| --- | --- | --- |
| red at z 0.5 on samples 0 and 2, then green at 0.7 | depth is stored and tested per sample | equals WARP |
| the same, then green at 0.3 | a nearer draw takes every sample | equals WARP |
| red at 0.5 up to a vertical edge through the middle column, then green at 0.7 | per-sample depth along an edge | equals WARP |
| red with depth writes off, then green at 0.7 | no depth is written | equals WARP |
| clear to 0.25, then red at 0.5 | the clear reaches every sample's depth | equals WARP |
| stencil REPLACE 1 by red on samples 0 and 1, then green with stencil EQUAL 0 | stencil per sample | **fails: every pixel stays the clear colour** |

- For the five depth cases the middle row of the vGPU's readbacks is byte-identical to WARP's, and all 45 pixels of
  every case passed the probe's own check.
- **Stencil does not work at 4x:** neither draw of the case reached the target. The user-mode driver refuses a 4x
  draw whose depth state enables stencil on the bound `D24S8` (`osvgpu_prepare_draw`) and drops it; the device stays
  usable and the application gets no error. So the profile's 4x `D24S8` is not usable for stencil (card #227). The
  depth cases' second run, which also printed the failing row, gave the same results, and `--depth` exits 1.
- The full probe without `--depth` passed on the same boot.
- No bugcheck, minidump, display event or application error, and no host Xid (`journalctl -k` over the run, watched
  while the cases ran). This was the first time a GPU used the driver's 4x depth path.

Not covered: BGRA8 with 4x `D24S8` (not bound by the driver in that build; card #228, below), 4x `D32` formats, depth
bias, depth-only draws, and sizes other than 9x5.

## 4x D24S8 also binds with a BGRA8 4x target (card #228, one piece, offline only, 2026-11-30)

A build with `OSVGPU_INTERNAL_RGBA8_4X=1` now binds 4x `D24S8` with every 4x colour storage format it creates, that is
BGRA8 as well as RGBA8 (`osvgpu_bind_render_targets` asks `osvgpu_4x_color_format`; it compared with
`R8G8B8A8_UNORM`). With the switch at its default of 0 the helper names RGBA8 only, as the old comparison did. Nothing
else in the driver changed, and no new format or sample count is reported. Before this, such a bind was refused.

**Offline.**
- `test_4x_depth_binding` (in `test_umd_draw`) calls the driver's `pfnSetRenderTargets` handler with a 4x colour view
  and a 4x `D24S8` view: RGBA8 and BGRA8 storage, UNORM and sRGB resources, each accepted. Refused each time: a depth
  buffer of another width, a single-sample one, a single-sample colour target, a storage format that is not a 4x colour
  format, and a view format that is not the resource's. It fails with the old comparison put back, and when any colour
  format is let through.
- `test_draw_bgra8_4x` encodes a draw with 4x `D24S8` (compare LESS, depth writes on) for both orders: both pass
  validation, the two packets differ in the render target's hardware format word only, and a single-sample depth buffer
  is refused. The validator and encoder already did this before the change.

**Not shown:** no test here draws through the driver's draw entry point with a BGRA8 4x target and depth (the compiled
route that pairs depth runs RGBA8 only), and **nothing ran on a GPU**: the 4x depth cases that equal WARP natively
(#196) used RGBA8. 4x stencil is card #227. The rest of #228 is not done. (BGRA8 with depth ran on a GPU later:
card #291, last section.)

### The paired draw through the driver, in BGRA8 (card #263, one piece, offline only, 2026-12-01)

Closes the "no test here draws" gap above. Tests only: no driver source changed.

- The UMD sweep has a new mode, `test_umd_draw --bgra8-4x-compiled`: the compiled route of `tests/test_umd_msaa.inc`
  with its 4x targets, their 1x twins and the paired depth draws in BGRA8, on the same 4x UMD DLL, in a process of its
  own. Run after an RGBA8 pass in the same process it stops on leftover fixture state (the #228 review saw that; not
  looked into here). It goes through the 10.1 interface only. The typed sRGB targets inside the route stay RGBA8.
- The fixture's draw check and its packet allocation follow the route's format. The compiled route now checks the
  format of the draws on its 1x and 4x targets, which it did not before. The log lines name the format.
- `test_4x_depth_binding` has one more refused case: a depth resource carrying the 4x `D24S8` flag with the format
  `D32_FLOAT`. Resource creation does not make such a resource, so the case only holds the bind's own format check.
- Shown by mutation, each in a copy of the tree: with that format check removed, the tree before this change passes
  `test_umd_draw` and the new one fails on the added case. The BGRA8 mode fails with the bind's colour test put back to
  RGBA8 only, with a paired BGRA8 draw sent as RGBA8, and with the shared encoder refusing 4x depth under a BGRA8
  target; the RGBA8 compiled mode passes all three.

**Not shown:** BGRA8 colour bytes under depth (the model checks the packet's format and state, and counts depth hits
and writes; only the sRGB pass models colour), and **nothing ran on a GPU**. The comparison with WARP on a guest is
not done (run since: card #291, last section). The rest of #263 is card #291.

## 4x stencil: no longer refused (card #227, 2026-11-30, offline only)

The failing stencil case of the #196 section met a refusal of the driver's own, and
a second one stood behind it (that section names only the first):
`osvgpu_prepare_draw` refused any 4x draw with stencil enabled, and the shared
validator (`draw_validate` in `src/draw.c`, also built into the miniport) took 4x
stencil only from the Vulkan depth packet with `OSVGPU_INTERNAL_D24S8`.

- Both now admit a D3D 4x draw with stencil on a 4x `D24S8`. The Vulkan packet's
  rule is unchanged, and so is the backing rule: only 4x `D24S8` here.
- A 4x draw with stencil enabled also sends `SET_STENCIL_COMPRESSION` (0x111c)
  as 0, as the 4x depth clear already does; the storage is uncompressed. NVK sets
  this method to whether the image is compressed. Whether the GPU needs it in
  this packet was not measured. Draws without 4x stencil are encoded as before.
- Stencil clears at 4x were already encoded and admitted.
- Offline: the UMD callback fixture (`tests/test_umd_msaa.inc`) runs the probe's
  two draws and models stencil per sample (45 samples written with 1, the second
  draw takes the other 45, depth untouched). With the old UMD the new assertion
  fails. `test_draw_bgra8_4x` checks the validator and the packet, that a 4x
  `D32` or a single-sample depth backing is still refused, and the size limit
  below with guard words after the buffer. The model is a CPU model of the
  packet's settings, not GPU execution.

The default user-mode driver makes no 4x resource, so nothing changes for it. The
miniport admits 4x allocations in every build, so a default miniport now accepts
such a draw from any caller that builds the command, and would send this state,
never run on a GPU, to the GPU.

### Size limit of one draw's command

The miniport encodes a draw into 768 words. The encoder counts what it will write
and refuses a draw that does not fit, without writing past the buffer. What counts
is the draw form, the state, and the constant buffers the bound shaders declare
(`cb_mask`, 28 slots for the two stages). Vertex buffers and attributes add no
command words; by reading the code, bound textures add none either.

First refused count of declared constant buffers for a **4x stencil** draw. The
review of card #227 measured these; a CPU program run for the second hand-in got
the same numbers with 1 and with 32 vertex buffers. Scissor changes none of them.
The textured form was measured with no texture bound:

| Draw form | blend | blend + bias | blend + sample mask | blend + bias + mask |
| --- | --- | --- | --- | --- |
| plain, not indexed | all fit | all fit | all fit | all fit |
| textured | 28 | 26 | 27 | 25 |
| indexed | 26 | 24 | 25 | 23 |

Also, in both: indexed with depth bias and no blend is refused from 28, or 27 with
a sample mask. 4x depth **without** stencil was already refused in some cases
before this change (indexed with blend, bias and mask, from 27). 1x depth and 1x
stencil with blend and bias fit in all three forms. That does not cover multiple
render targets, which exist only at 1x: they can exceed the limit too, before and
after this change. For example, a plain draw with 8 blended targets and a depth
buffer needs 805 words with no constant buffer. `test_draw_bgra8_4x` pins the indexed case with
blend, bias, mask and scissor: 22 buffers give 766 words, 23 are refused with
nothing written past the buffer. Without the two words that the stencil
compression method adds to the encoder's count, the 23 case writes past it.

The user-mode driver does not check this limit, so it sends such a draw and the
miniport refuses it. That is worse than before this change, when the driver
dropped every 4x stencil draw and the device stayed usable. By reading the code,
after a failed 4x submit the driver reports the device removed unless `RenderCb`
returns exactly `DXGI_ERROR_UNSUPPORTED`; which result a refused draw gives was
not observed. It needs the opt-in build (`OSVGPU_INTERNAL_RGBA8_4X=1`) and a
process that sets `OSVGPU_RGBA8_4X_QUALIFY=1`. **The user-mode driver should drop
these draws before 4x leaves opt-in.** That is not done here.

**Not run on a guest.** The native pass is the probe's `--depth` case on a build
with `OSVGPU_INTERNAL_RGBA8_4X=1`. (Run since: card #291, below.)

## BGRA8 with 4x D24S8 natively, and the first GPU run of 4x stencil (card #291, one piece, 2026-12-01)

A native run only: no driver or test source changed. It runs the probe's `--depth` cases with BGRA8 colour, which
had not run on a GPU, and with RGBA8 beside them. Both include the stencil case that failed in #196 and that #227
changed offline.

- Trial 2026.11.30.6140 from `main` at `462a65b6` with `OSVGPU_INTERNAL_RGBA8_4X=1` (the build script recorded the
  source in the package log). The probe was built from the same commit, SHA-256
  `3598a82bc2c6efc04a5f137e0f7b41566fb8282f7631cb5356691c4af9a141ea`; the copy in the guest, hashed in the guest,
  is the same.
- Slot c01, round r0009, base b0004. **Three starts** (host time, UTC+2):

| Time | Step |
| --- | --- |
| 16:12:40 | child reset (reset 72) |
| 16:12:41 | start 1, release driver 6000: **the domain shut itself off after 5 s** |
| 16:12:46 | start 2, release driver 6000: agent up at 16:13:06; 6140 installed at 16:13:52 |
| 16:13:55 | clean stop, shut off at 16:14:20 |
| 16:14:20 | start 3, the one test boot on 6140: agent up at 16:14:38 |
| 16:16:09 | clean stop, shut off at 16:16:17 |
| 16:16:34 | child reset (reset 73) |

- On the test boot, in this order, each with `--dump-all`: `--warp --bgra8 --depth`, `--warp --depth`,
  `--qualify-nvidia --bgra8 --depth`, `--qualify-nvidia --depth`. All four exit 0: the six cases of the #196 table
  pass, the single-sample draw before and after them passes, and the device stays usable.
- For each colour format the vGPU's readbacks are **byte-identical to WARP's**: 40 pixel rows, that is 8 readbacks
  (the six cases and the two single-sample draws) of 5 rows of 9 texels, 360 texels. Swapping the R and B bytes of
  the vGPU's BGRA8 rows gives its RGBA8 rows.
- **4x stencil works in this case:** REPLACE 1 by red on samples 0 and 1, then green with stencil EQUAL 0, resolves
  to two red and two green samples in every pixel, as on WARP, in both formats. This is the first GPU run of the 4x
  stencil path since #227.
- Code 0, no minidump, bugcheck event, application error or display event. `journalctl -k` on the host from
  16:12:40 to 16:16:34: 48 lines, no `NVRM: Xid`; a live watch armed to stop the guest saw none. (The same search over
  2026-11-30 16:25:00 to 16:26:00 finds that day's Xid line.)
- **The order of the probe's options matters.** `--bgra8` goes before `--depth`. By reading `main`, the order #228
  named, `--qualify-nvidia --depth --bgra8`, ends in the usage message; it was not run.

**Not shown:** one run of each, 9x5, `D24S8` only, `vs_4_0`/`ps_4_0`, through `ResolveSubresource`. For stencil, only
the operations REPLACE and KEEP, the functions ALWAYS and EQUAL, masks `0xff`, the same state on both faces and depth
testing off. Not stencil together with depth testing, and not the refusal of an oversize 4x stencil draw (the section
above). The run does not show whether the GPU needs the `SET_STENCIL_COMPRESSION` word that #227 added.

## The driver drops 4x draws too large for the miniport (card #307, one piece, offline only, 2026-12-01)

The #227 section left this open: the user-mode driver sent a 4x draw whose command does not fit the miniport's 768
words. The miniport would refuse such a draw. By the code the driver then reports the device removed unless
`RenderCb` returns `DXGI_ERROR_UNSUPPORTED`; what it returns for that refusal was not observed. The driver drops the
draw instead.

**Change.** `osvgpu_c997_4x_draw_words` (`include/osvgpu/draw.h`) gives the words the encoder counts for a D3D draw
into a 4x target: the packet form (plain, textured, indexed), depth and stencil, blend, depth bias, the sample mask
and the declared constant buffers. `osvgpu_prepare_draw` drops a 4x draw that is over the limit, as it drops other
draws it cannot express: nothing is sent, the device stays, `refused_draws` counts it and the reason reads
`4x draw command over the miniport's limit`. It applies to every 4x draw, with or without stencil (#227 noted that
some 4x depth draws without stencil were over the limit too). **The draw is not drawn;** splitting it or a larger
miniport buffer is not done.

**The function is a second description of the encoder's size, so a test holds the two together.**
`tests/test_draw_bgra8_4x.c` encodes 18,560 draws with the real encoder: the three packets, the textured and indexed
ones without and with a bound texture; no depth, depth, stencil alone, both; blend; no depth bias, a constant one, a
sloped one, a clamp alone; with and without a sample mask, and a scissored, culled strip; 0 to 28 declared constant
buffers. 17,944 fit and the encoder wrote exactly the predicted count; the other 616 are over by the prediction and
the encoder refuses them, writing nothing past the buffer. This measures what the #227 section had from reading the
code: a bound texture adds no command words (one `R8G8B8A8` texture was tried). **A change to what the encoder writes
must change the function;** the test fails otherwise only for the forms and states it covers. Not covered, because
the 4x validator refuses them or the driver does not send them at 4x: alpha-to-coverage, points, wireframe, multiple
targets, a missing pixel shader, geometry and tessellation stages, the Vulkan packets.

**Through the driver** (`tests/test_umd_msaa.inc`, in the sweep's 4x modes): with a 4x `D24S8` stencil state, an
indexed draw with a depth bias and a sample mask and 27 declared constant buffers is dropped with that reason; with 26
it passes the size check and stops at the fixture's small command buffer, which names no reason. The constant and
index buffers and the shaders' buffer masks are set in the device structure by the test, not made through the DDI.

Only the opt-in build (`OSVGPU_INTERNAL_RGBA8_4X=1`, with the qualification variable) makes 4x resources, so a default
driver reaches none of this. **Not run on a guest.** What a runtime does with the dropped draw's missing pixels was
not looked at. The rest of #307 is card #326.
