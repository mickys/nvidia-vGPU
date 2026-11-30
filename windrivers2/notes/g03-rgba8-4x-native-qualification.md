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

Not covered: BGRA8 with 4x D24S8 (the UMD still binds depth only with
`R8G8B8A8_UNORM`), the swap-chain discard form, `DXGI` Blt from a BGRA8 4x
surface, typeless parents, and the Vulkan 4x paths and GPU resolve command,
which stay RGBA8. Default builds are unchanged.

Offline, the callback fixture creates, binds, clears, draws and resolves a
BGRA8 4x target through the driver's callbacks after its RGBA8 run, in plain
`test_umd_draw` and in `--rgba8-4x-on`. A software model writes the samples in
place of the GPU's clear and draw, so this checks the driver's packets,
bookkeeping and CPU resolve, not rendering. The two compiled modes stay RGBA8,
because they also bind 4x D24S8.

Nothing here has run on a GPU, and the probe
`osvgpu-d3d11-rgba8-4x-test.exe` is still RGBA8 only. A native run may fail
already at device creation: `edge-skia-msaa-20261130.md` (card #75) records
the runtime failing device creation when a typed format answered 4x and its
typeless parent did not. `B8G8R8A8_TYPELESS`, like `R8G8B8A8_TYPELESS`,
answers 0 at 4x in this profile, so typeless parents may have to answer first.
I found no record in `notes/` of a native NVIDIA run of this profile.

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
