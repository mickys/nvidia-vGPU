# Empty sampler slots, and which draws are still refused (2026-11-30)

Card #46, follow-up of #15: a draw with state the user-mode driver cannot express
is dropped, so a refusal of legal Direct3D state shows as missing content.

## What is reported now

A dropped draw used to leave one debugger line per device, without the reason.
Now, in every build, each site that refuses a draw writes a line to the debugger
and an event from the ETW provider `{bf351d43-6f0d-405a-9355-fa1f390dd3c9}` when
its count in the process reaches 1, 2, 4, 8 and so on:

    osvgpu: dropped draw site=osvgpu_umd_draw.inc:252 status=0x887a0004 count=1

The line number is the check in that build's source. A shader that did not
compile or has no uploaded program adds `reason=`. Shader creation that fails
reports `osvgpu: shader not created stage=N status=...`: the DDI lets the driver
tell the runtime only "out of memory" or "device removed", so the compiler's
status was lost. To record the events:

    logman start osvgpu -p {bf351d43-6f0d-405a-9355-fa1f390dd3c9} 0xffffffffffffffff 0xff -o report.etl -ets
    logman stop osvgpu -ets
    tracerpt report.etl -of CSV -o report.csv

The event header carries the process ID. A session started late sees only later
counts of a site. A process tracks at most 128 sites; further ones are not
reported. The plain, indexed, instanced and indirect draws are covered. Not
covered: refused views, resources and states (the application gets an error),
compute dispatches, `DrawAuto`, the internal SPIR-V path and D3D9.

Offline: `test_umd_draw` checks the counts at which a site reports, the debugger
and ETW text, separate sites, both shader reasons, that a failed submission is
not reported as a drop, and a full table. `test_umd_shader_ownership` checks that
failed shader creation is counted under its stage and status. Reporting every
drop, or not reporting failed creation, makes these fail.

## Empty sampler slot

`osvgpu_draw_textures` refused a draw when a slot the shader samples through held
no sampler. The DDI allows a NULL sampler handle there. Such a slot now draws
with Direct3D's default state: linear filtering, clamp addressing, every mip
level. `test_umd_draw` asserted the refusal; it now checks the packet.

**This cannot be exercised natively on this Windows build: neither the Direct3D
10 nor the Direct3D 11 runtime gives the driver a NULL sampler.** A logging trial
(2026.11.29.5472, not in the tree) recorded what the driver received from both
readback tests, with the same result for each runtime:

- At device creation the runtime creates its own sampler (filter
  `MIN_MAG_MIP_LINEAR`, clamp on all three axes, comparison `NEVER`, LOD
  -FLT_MAX to FLT_MAX) and sets all 16 slots of each of the three stages (the
  log shows the handle of slot 0).
- Where the application calls `PSSetSamplers` with NULL, the driver receives that
  sampler's handle.
- The test's explicitly created default sampler caused no second
  `CreateSampler`. "Bound explicitly" and "empty" are therefore the same driver
  object, and comparing those two pictures cannot tell them apart; the checks
  against the texels are what verify the picture.

Unpatched `main` (trial 5471, `947b6a92`) agrees: it drops any draw that reaches
it with an empty slot, and it passes every case of both tests. So the change
covers the driver interface only; no application on these runtimes saw the old
refusal. The offline test is its only coverage.

`tests/test_d3d11_default_sampler.cpp` and `tests/test_d3d10_default_sampler.cpp`
draw with a slot never set, set to NULL after another sampler, and after
`ClearState`, and check clamped corners, blended pixels between texel centres,
mip level 3 for a minified draw, and that a point/wrap sampler changes the
picture.

| trial | source | tests | vGPU runs |
|---|---|---|---|
| 2026.11.29.5471 | `947b6a92`, unpatched | D3D10 and D3D11, all cases | 3 of 3 pass each |
| 2026.11.29.5470 | `947b6a92` + this change | D3D10 and D3D11, all cases | 3 of 3 pass each |

Both also pass with `--warp`. c04, child reset before each install and cold
booted, desktop flip at its default (on). After each run: adapter code 0, no
Display or bugcheck events, no `dwm` fault; no NVRM Xid on the host.

Earlier runs of the first test versions (trials 5463, 5464 and 5467 on older
`main`) agree.

## The report on a normal build

`test_d3d11_default_sampler --dropped-draw` draws five times with `MIRROR_ONCE`,
which the driver refuses. On 5470 the recorded provider holds exactly three
events from the test's process, `count=1`, `2` and `4`, all naming
`osvgpu_umd_draw.inc:252`, the unsupported-sampler check. The target keeps its
clear colour and the device stays. The same probe on unpatched 5471 records no
event.

On 5470 the same shell script as below ran again with the provider recorded,
from about 100 s after a cold boot: **no event**, so no dropped draw and no failed
shader creation in that time. The first logon is not covered by this recording.

## Refusals during shell use

Trial 5468 (`1946c48d` + fix, plus a temporary counter that is not in the tree)
logged, per process, a running draw count, every refused draw with the
validation line, rejected samplers with their description, unbound shader
resources, empty sampler slots, and every dropped draw. A counter was used
instead of an `OSVGPU_DDI_TRACE` build, which logs every call. After a cold boot
and logon, a script in the signed-in session did two rounds of: Start menu and a
search, an Explorer window and its context menu, task view, quick settings,
notifications, Settings, the desktop context menu, Paint (with strokes),
Calculator, Notepad and Task Manager.

21 process instances of 15 programs drew through the driver. Counts are logged at
1 to 4, powers of two and multiples of 1000, so these are lower bounds:

| program | draws at least | | program | draws at least |
|---|---|---|---|---|
| dwm | 9000 | | StartMenuExperienceHost | 32 |
| Explorer | 1024 | | Taskmgr | 32 |
| mspaint (2) | 1024 | | SearchHost | 16 |
| CalculatorApp (2) | 256 | | ShellExperienceHost | 16 |
| Notepad (2) | 256 | | TextInputHost | 16 |
| SystemSettings (2) | 130 | | LogonUI (3) | 12 |
| ShellHost | 64 | | CrossDeviceResume, PhoneExperienceHost | 2 each |

**No draw was refused in any of them**: no refusal line, rejected sampler,
unbound shader resource, empty sampler slot or dropped draw. Two earlier runs
with the counter but without the draw count (trial 5466) also logged nothing; the
first of them ran only the start of the script and is not evidence. In 5468 the
readback test's own process logged its draws, which shows the log works.

`LogonUI` still faulted once (`Windows.UI.Xaml.dll`, `c000027b`). That is a
refused buffer view at creation, not a draw (card #57's finding; the fix is card
#2), and this counter does not see view or state creation. Compute dispatches
were not counted either. The script drives the shell blind: that the windows
looked right was not checked.

## Still refused, not seen here

The code still refuses these legal states. None occurred in this run, so they
were not changed:

- a draw whose bound samplers name more than four `BORDER` colours other than transparent black, opaque black and
  opaque white (see below).

**`MIRROR_ONCE` draws since card #68** (2026-11-30). The sampler header takes address mode 5 and writes hardware
selector 5 (mirror once, clamp to edge); selector 4 is OpenGL's clamp. `test_d3d11_default_sampler --mirror-once`
samples from -2 to 2 with point filtering: on trial 2026.11.29.5318 (`c86d5e09` + this change, c03, one run) the vGPU
picture matched the formula in all 4096 pixels and had the same hash as WARP. The Direct3D 10 runtime path, linear
filtering and the SPIR-V sampler path were not run with it. `--dropped-draw` used a grey `BORDER` until card #103;
it now uses 4x anisotropic filtering with a minimum LOD.

**Opaque black and opaque white `BORDER` draw since card #86** (2026-11-30). The packet still has no colour field:
address modes 6 and 7 mean `BORDER` with (0,0,0,1) and (1,1,1,1), and the sampler header writes selector 3 with that
colour as floats in words 4-7 and, for white, as 8-bit sRGB in words 2 and 3, which sRGB textures read (field layout
as in Mesa's NVK). The border axes of one sampler share the mode; a packet that mixes two is refused. Until card
#103 any other colour dropped the draw (the colour needed a draw-packet ABI change; see the next paragraph). A driver whose miniport predates
modes 6 and 7 refuses such a packet.

**Any other `BORDER` colour, since card #103** (2026-11-30, offline only). The draw packet ends with a table of four
colours (`struct osvgpu_border_color`: the four floats as the sampler state has them, and red, green and blue as 8-bit
sRGB for sRGB textures). Address modes 8 to 11 name an entry. The user-mode driver fills the table while it builds a
draw: equal colours share an entry across both stages, and a draw that would need a fifth is dropped. The miniport
validates that an entry no bound sampler names is all zero and that the sRGB word's top byte is zero; the floats are
not restricted. Each textured draw packet is 80 bytes longer (7208, 7224 and 7592 bytes), so the user-mode driver and
the miniport must come from the same package. The SPIR-V (Vulkan) sampler path and Direct3D 9 are unchanged.
How the hardware treats a colour outside 0..1 on a UNORM or sRGB view was not checked against Direct3D; compare it
with WARP natively. `test_d3d11_default_sampler --border` now includes grey and a half-transparent orange.

**Native check of custom border colours (card #149, 2026-11-30).** Slot c02, base b0004, signed trial 2026.11.30.6205
from `83dc6146`, default switches. `test_d3d11_default_sampler --border` passed on the vGPU and on WARP (the grey and
orange read one level apart: the vGPU rounds 0.5 to `0x7f`, WARP to `0x80`). The new `--border-compare` draws, on both
adapters in one process, an orange (1, 0.25, 0, 0.5) and an out-of-range colour (2, -1, 0.5, 1.5, through a shader that
returns sample x 0.25 + 0.5) with point and linear filtering on eleven formats, and compares all 4096 pixels:

- **Match within one level** (30 of the 32 admitted cases): R8G8B8A8 and B8G8R8A8 UNORM, B8G8R8X8, A8, R16G16B16A16_FLOAT
  and R32G32B32A32_FLOAT, all four cases each; R8G8B8A8 and B8G8R8A8 sRGB, point (both colours) and out-of-range linear.
  So the channel order of the BGRA, BGRX and A8 headers carries the border colour correctly.
- **Two levels apart:** the orange with **linear** filtering on the sRGB views, in 28 pixels (R8G8B8A8) and 2
  (B8G8R8A8) of 4096. Every differing pixel blends the border into the picture. The pixels that read texels only agree,
  and a linear `CLAMP` control without a border agrees within one level on all eight admitted formats. Card #154
  found that the border is not the cause: ordinary texels with the same bytes differ from WARP in the same way
  (`d3d11-srgb-border-filtering-20261130.md`).
- **Not run:** the default build makes no R8_UNORM (card #141), BC1_UNORM or BC3_UNORM texture (`CreateTexture2D`
  returns `0x8007000e`).

No new host Xid, no bugcheck or display reset.

**Border colours on R8 and BC formats (card #156, 2026-11-30).** Slot c03, base b0004, one run each of
`--border-compare`.

- **R8_UNORM, default switches** (trial 2026.11.30.6308 from `3c67ab2b`, #154's run; the R8 lines are identical on the
  diagnostic trial below, which had the two BC switches on):
  orange and out-of-range, point and linear, all match WARP within one level (orange point exactly), as does the linear
  `CLAMP` control.
- **BC1_UNORM and BC3_UNORM** are not created by default builds (`0x8007000e`). A diagnostic trial 2026.11.30.6309
  from `df88f512`, built with `OSVGPU_INTERNAL_BC3_SAMPLE=1 OSVGPU_INTERNAL_BC1_SRGB_SAMPLE=1` (both off by default;
  no earlier native run of them is on record in these notes), creates both. Totals: 36 match, 4 differ, 4 dropped, 0
  not admitted of 44.

| Case (4096 pixels) | BC3_UNORM | BC1_UNORM |
| --- | --- | --- |
| orange, point | 256 differ, largest 2 (144 read texels only) | draw dropped |
| orange, linear | 136 differ, largest 2 (82 read texels only) | draw dropped |
| out-of-range, point and linear | match within 1 | draws dropped |
| control: linear `CLAMP`, no border | 862 differ, largest 3 | draw dropped |

So the BC border cases do **not** pass. The `BC1_UNORM` draws are dropped without any border too (all five pictures
are the clear colour). The `BC3_UNORM` control without a border differs more than the border cases, and many differing
orange pixels read texels only, so these differences cannot be put down to the border colour; whether they come from
BC3 decoding was not examined. Two of the 4 differing cases in the totals are the BC3 ones above; the other two are
the sRGB orange linear cases of card #154. Both BC problems are on card #195. Code 0, no minidump or `MEMORY.DMP`, no bugcheck 1001, display
4101 or application fault. The host's kernel journal for the run (17:49:40 to 17:52:40, 32 kernel lines) had no
`NVRM: Xid` line; the same search over 16:25 to 16:26 finds that day's Xid 31.

**Every empty shader-resource slot, since card #145** (2026-11-30). An empty slot leaves the draw packet's SRV mask,
whatever shape the shader declares. The miniport zeroes the whole texture pool and writes headers only for slots in
the mask, so the slot holds an all-zero header: the hardware's null descriptor (Mesa NIL, `Descriptor::null`: "On
Volta+, we can just use zeros", which NVK uses for `nullDescriptor`). Reads return zero and size queries report 0.
The packet and the miniport are unchanged. This replaces the driver's zero texture and zero buffer view of cards #83
and #86, and the reading of the shader's declarations. With no view bound in a stage, an anisotropic sampler is
replaced by the default one, because the miniport admits an anisotropic filter only with a view.

Native, one run: c01, base `b0004`, `test_d3d11_default_sampler --empty-slots` (each case on its own device, 64x64,
feature level 10_0), trial 2026.11.30.6106 (this change), the release driver 2026.11.30.6000 as control, and WARP.
A drawn pixel is zero when every read is zero and every size query reports 0.

| Slot declared as | Release 6000 | Trial 6106 | WARP |
| --- | --- | --- | --- |
| `Texture2D`, sample and load | zero | zero | zero |
| `Texture2D.GetDimensions` | **1x1, 1 level** | zero | zero |
| `Texture2DArray`, sample | draw dropped | zero | zero |
| typed `Buffer`, load | zero | zero | zero |
| `Texture2D`, 16x anisotropic sampler | zero | zero | zero |
| `Texture2D`, white `BORDER`, coordinates outside 0..1 | **the border colour** (3072 pixels) | zero | zero |
| `TextureCube`, sample | draw dropped | draw dropped (any cube sample is) | zero |
| `Texture3D`, `Texture1D`; size query of an array or cube | shader rejected, device removed | the same | zero |

On 6106 a `Texture2D.GetDimensions` read 4x4, one level, with a view bound and 0 after it was removed. The existing
default, `--unbound-texture` and `--unbound-buffer` modes passed on 6106; `--border` passed, and `--border-compare`
gave 34 matches and the 2 sRGB linear differences that card #149 recorded. No bugcheck, adapter code 0, no host Xid.

The last two rows are not about empty slots and are on card #171. The cases this run left out (raw and structured
buffers, multisampled slots, the vertex and compute stages, the Direct3D 10 runtime, a custom border colour) are in
the next table.

**The remaining cases (card #177).** `test_d3d11_default_sampler --empty-rest` runs each on its own device with the
slot empty and, where the case has one, first with a view of non-zero data bound (the control), and prints one line
for each; the multisampled cases and the compute-buffers case have no control. `test_d3d10_default_sampler
--empty-slot` draws a bound and an empty picture through `D3D10CreateDevice`. Signed trial 2026.11.30.6402
(`main` at `6ad97a38`, default switches), slot c04, vGPU as only display, WARP in the same session.

| Case, empty slot | vGPU | WARP |
| --- | --- | --- |
| `Texture2D` load and size, vertex shader | zero, same picture as WARP | zero |
| typed `Buffer` load, vertex shader | zero, same picture | zero |
| `Texture2D` sample, null slot, custom `BORDER` (1, 0.25, 0, 0.5), point and linear, outside 0..1 | zero, same picture | zero |
| Direct3D 10 runtime: `Texture2D` sample and size | zero, same pictures | zero |
| `Texture2DMS<float4,4>` load, `ps_4_0` (10_0) and `ps_4_1` (10_1) | **shader refused, device removed** `0x887a0005` (card #188) | zero |
| `Texture2DMS`, `ps_5_0` | not run: no feature level 11_0 device | zero |
| raw and structured buffer, `ps_5_0` | not run: no 11_0 device | zero |
| raw and structured buffer, `ps_4_0` | not run: shader refused at creation, `0x80070057` (the adapter reports no SM4 raw/structured support) | zero |
| compute `Texture2D` and buffers, `cs_5_0` and `cs_4_0` | not run: `cs_5_0` has no 11_0 device; both `cs_4_0` shaders refused at creation, `0x80070057` | zero |

A shader is created before the test makes the control's view. So for a refused shader no view was made and nothing was
drawn or dispatched: its `[bound]` and `[empty]` lines repeat the same create call on new devices, and no control ran
for those cases. Every control that ran read its data; on the vGPU those were the custom border and the two
vertex-stage cases. The vertex-stage controls drew the same pictures as WARP. The custom border's bound pictures differ
from WARP's, point and linear (different hashes). Only their first pixel was printed: red, green and blue are equal
(`ff`, `40`, `00`) and **alpha** is `0x7f` on the vGPU against `0x80` on WARP, for the border's alpha of 0.5. The
other pixels of those pictures were not compared in this run (card #149 measured RGBA8 border colours within one level
on another trial, 2026.11.30.6205). The Direct3D 10 bound sample's picture also differs from WARP's somewhere (same
first pixel; the pictures were not kept). The compute and raw/structured gaps are card #189. The existing
`--empty-slots` mode passed again (6 drawn, 7 not drawn). No bugcheck, display reset, application error or host Xid.

Other applications, games and browsers were not traced.

## The size of a 2D texture array (card #171, first piece, 2026-11-30)

`Texture2DArray.GetDimensions` in a pixel shader was refused in two places.

1. **The compiler** admitted an array instruction only in the shape of a sample with a three-part coordinate, so
   `CreatePixelShader` answered device removed. It now also admits the two size queries (size and mip count) of a 2D
   array, in Direct3D pixel shaders, under the same array opt-in, and leaves the array coordinate rule to
   instructions that have a coordinate (`src/compiler/osvgpu_tex.inc`).
2. **The draw rules** of the user-mode driver and of the shared packet validator (`include/osvgpu/texture.h`, which
   the miniport uses) refused an array view unless the pixel shader also had a sampler. A shader that only asks for
   the size has none, so with a view bound its draw was dropped. Neither asks for one now; array views are still
   pixel stage only, and each sampler that is bound is checked as before.

**Offline.** With the tree's compiler, the old one refuses both new shaders (`tests/shaders/array-query.hlsl`: size
only, and size plus a sample of the same slot) and the new one compiles them with the array mask; the four programs of
`array-sample.hlsl` that compiled before (`ps_sample`, `ps_2d`, `ps_even_tie`, `ps_grad`) come out byte for byte the
same. The UMD sweep now compiles the two shaders on every run.

**The array sampling replay had not been running.** Its draws run only when `OSVGPU_TEST_TILED_ARRAY` and
`OSVGPU_TEST_ARRAY_SAMPLE` are set. The sweep set neither, so `--array-sample-10.0` and `--array-sample-10.1` passed
after one refused view (`array sample=0`). With them set it failed on an unchanged tree: it expected a DDI error for a
refused draw, which has been a counted dropped draw since cards #15 and #46. Those two expectations are corrected, the
sweep sets both variables for the two modes, and it fails them unless the output says `array sample=1`. The replay
now also draws with a size-only shader and an array view bound and checks the packet (no sampler, the view's texture
header, the vertex stage still refused). Restoring either old sampler rule fails it.

**Native.** `c01`, base `b0004`, feature level 10_0, `test_d3d11_default_sampler`, the vGPU and WARP in one session.
`--array-size` (new) uses a 16x8 RGBA8 array of 4 layers and 3 mips and asks for the view's mip 0 and mip 1, the
mip given at run time. Values are width, height, layers, mip count.

| Case | Trial 6115 (compiler only) | Trial 6116 (this change) | WARP |
| --- | --- | --- | --- |
| all of it, mip 0 | draw dropped | 16, 8, 4, 3 | the same |
| all of it, mip 1 | draw dropped | 8, 4, 4, 3 | the same |
| view of mips 1..2, layers 1..2, mip 0 | draw dropped | 8, 4, 2, 2 | the same |
| the same view, mip 1 | draw dropped | 4, 2, 2, 2 | the same |
| `--empty-slots`, `Texture2DArray.GetDimensions` | zero | zero | zero |

The release driver rejected the last shader and removed the device (the table above, card #145). On 6116
`--empty-slots` draws 7 cases and does not draw 6, all passing, and `test_d3d11_array_sample` (array sampling with a
sampler) has 0 mismatches in 855 pixels. Both boots: adapter code 0, no minidump, bugcheck, display or TDR event
(events read in each test session). The host's `journalctl -k` for the second session has no `NVRM: Xid` line, and for
the first likewise. Neither run puts the aperture under pressure.

**Still refused, the rest of #171:** `Texture3D` and `Texture1D` (sample and size), `TextureCube.GetDimensions`, and
every draw that samples a cube. Not tried: `ps_5_0`, deferred contexts, the Direct3D 10 runtime, sRGB or BGRA arrays.
`SampleLevel` and `Load` on arrays are card #194.

## `SampleLevel` and `Load` on a 2D array (card #194, offline only, 2026-11-30)

Card #187's test had two `ps_4_0` reads of a `Texture2DArray`, and one of them removed the device at
`CreatePixelShader`; which one was not known. The compiler refused **both**. With the compiler before this change,
`ps_level` and `ps_load` (`tests/shaders/array-sample.hlsl`) and the card's two shaders (constant coordinates with
level 0, and a mip level from a constant buffer) fail with "Could not map texture and sampler slots". With this
change all four compile. As for #171, the refusal was the array rule, which admitted only a sample with a
three-part coordinate.

The rule (`src/compiler/osvgpu_tex.inc`) now also admits, for a 2D array in a Direct3D pixel shader under the array
opt-in, with a float result and no texel offset:

- `SampleLevel`: the layer is rounded to nearest even and clamped, as for `Sample`;
- `Load`: no sampler; the coordinates are integers, so the float layer rounding is skipped.

The six array programs of the fixtures that compiled before (`ps_sample`, `ps_2d`, `ps_even_tie`, `ps_grad`,
`ps_array_size`, `ps_array_size_sample`) come out byte for byte the same. `ps_offset` and `ps_bias` are still
refused. The UMD sweep now compiles `ps_level` and `ps_load` on every run and checks that each is refused without
the opt-in, that the array mask is t3, and that the sampler mask is s5 for `SampleLevel` and empty for `Load`. The
user-mode driver is unchanged: the draw rules take a sample's bindings as before, and a `Load` alone has the
bindings of a size query (an array view and no sampler, accepted since #171).

**Not shown.** Nothing here ran on a GPU, so neither read has been compared with WARP. In particular, Direct3D
returns zero for a `Load` whose layer, mip level or texel is out of range. NAK passes an array `Load`'s layer to
the hardware as `umin(layer, 65535)`, taken as unsigned, so a negative layer becomes 65535
(`nak_nir_lower_tex.c`). What the hardware returns for a layer outside the view has not been measured, and the
driver adds no check of its own. The native run has to compare in-range reads, and a `Load` with a layer below zero,
a layer past the last one, and a mip level past the last one. By this rule `SampleLevel` and `Load` with a texel
offset, and array reads in other stages, are still refused, and a refused shader still removes the device.

## A `Texture3D` slot reads zero (card #216, one piece, 2026-11-30)

On trial 6116, with nothing bound, a `ps_4_0` shader that samples a `Texture3D` or asks for its size removed the
device at `CreatePixelShader`: the compiler admits a 3D instruction only on the SPIR-V path.

**Why such a slot is always empty.** No device can create a `Texture3D`: the resource size query and resource creation
refuse the dimension, and none of the driver's shader-resource-view rules or translations takes it. So the question of
what header a 3D slot gets does not arise: the shader claims none.

**Change.** A new compile flag, `OSVGPU_COMPILE_NULL_VOLUME`, which the user-mode driver sets on the compile request
beside card #188's `OSVGPU_COMPILE_NULL_MULTISAMPLE` (`src/um/osvgpu_umd_shader.inc`; it is active in default
builds). Outside the SPIR-V path, `Sample`, `SampleBias`, `SampleLevel`, `SampleGrad`, `Load` and `GetDimensions` on a
`Texture3D` compile to zero; the shader claims no slot in `srv_mask` and, for such reads, no sampler, so whatever is
bound to that slot is not read. `CalculateLevelOfDetail` on a `Texture3D` was still refused by this change, which
removes the device (admitted since by card #271, last section). Whoever adds volume textures must take the flag out.

**Offline.** `test_compiler_null_multisample` (`make compiler-null-multisample-test`, run under Wine with the tree's
compiler DLL; not part of `make test` or the sweep) has eight volume shaders (as of #216): sample, sample with an offset, bias,
level, gradients, `Load` of floats and of unsigned integers, and the size with the mip count. With only the
multisample flag each is unsupported; with the new one each gives the same SM89 bytes as a shader that returns zero,
and claims no slot and no sampler. `CalculateLevelOfDetail` stays refused (as of #216; #271 added the two `lod`
cases), a 2D sample beside an empty volume keeps
its slot and sampler, and a shader without a volume comes out the same with the flag. A compiler built with `Load`
left out of the rule fails the test at `volume-load`. The sweep's draw test checks the driver's exact flags.

**Not shown** by #216 (the guest check is below, card #244). Nothing of this ran on a GPU, so no `Texture3D` case has
been compared with WARP; `test_d3d11_default_sampler --empty-slots` already has a `Texture3D` read and size case for
that. Only pixel shaders
were compiled here; other stages, `ps_5_0` and deferred contexts were not tried.

**Still refused, the rest of #171 and #216:** `Texture1D` (the driver does create `R32G32B32A32_FLOAT` ones, so a
bound slot cannot be taken to be empty), `TextureCube.GetDimensions`, and every draw that samples a cube.

**On a guest (card #244, one piece, 2026-12-01).** Signed trial 2026.11.30.6131 (`main` at `69436945`, default
switches; the probe was the tree's only change), slot c01, round r0009, one cold boot after the install, as the
signed-in user: `test_d3d11_default_sampler --empty-slots`, then the same with `--warp`. The probe now also has
`ps_4_0` `Texture3D` cases for `SampleBias`, `SampleLevel`, `SampleGrad`, `Load` and a `Sample` with a texel offset.

- **All seven `Texture3D` cases were drawn on the vGPU, every pixel (0, 0, 0, 0), the same picture as WARP's:** the
  `Sample` read, the size query (the probe shows its width, depth and mip count, not its height) and the five new ones.
- WARP drew all 18 cases of the run, all zero. The vGPU drew 14, each the same picture as WARP's, and not the other
  four, the shapes #216 left alone: the `TextureCube` read (draw dropped), and the `TextureCube` size and both
  `Texture1D` shaders (`CreatePixelShader` `0x887a0005`). Each case has its own device. Both runs exit 0: the probe
  lists a case that is not drawn without failing it, so the lines were read one by one. Its bound-`Texture2D` control
  reported a size with the view bound and zero after it was removed.
- Not run: `CalculateLevelOfDetail` (still refused; the probe has no case), `ps_5_0`, other stages, deferred contexts.
  No `Texture3D` can be created, so every case here has the slot empty.
- Code 0 before and after, no minidump, bugcheck 1001, application error event or display or TDR event. A live
  `journalctl -k -f` watch on the host ran from before the child's start until after it was shut off; `journalctl -k`
  over 14:05:38 to 14:09:23 (35 kernel lines) has no `NVRM: Xid`, and the same search over 2026-11-30 16:25 to 16:26
  finds that day's Xid 31. No memory pressure.

**Two limits of #171's array size query, from its review, read in the code and unchanged:**

- A bound 2D-array view in the pixel stage counts as array sampling even when the shader only asks for its size. Every
  sampler bound to that stage then has to meet the array limits (a linear or point mip filter, no LOD bias, `MinLOD`
  not above 0 and no clamped `MaxLOD`; the sRGB BGRA array's own 16x form is the exception), or the draw is dropped,
  even when the sampler belongs to another 2D texture.
- Without a sampler only the ordinary RGBA8 array path is open. The `R32G32_FLOAT` and sRGB BGRA array paths still ask
  for their particular sampler bindings, so a size-only shader with one of those views bound is not drawn.

## `CalculateLevelOfDetail` on a `Texture3D` reads zero (card #271, one piece, 2026-12-01)

**Change.** `OSVGPU_COMPILE_NULL_VOLUME` now also takes `lod` (`nir_texop_lod`), so both
`CalculateLevelOfDetail` and `CalculateLevelOfDetailUnclamped` on a `Texture3D` compile to zero and claim no slot and
no sampler (`src/compiler/osvgpu_tex.inc`; active in default builds, D3D shaders). The Direct3D 11.3 functional spec,
22.5.6 `lod`: "If there is no resource bound to the specified slot, 0 is returned." As for #216, this is right only
because no `Texture3D` can be created. The user-mode driver is unchanged.

**Offline.** `test_compiler_null_multisample` now has the two `ps_4_1` cases among its volume shaders (in place of the
check that `lod` stays refused): refused without the volume flag; with it, the same SM89 bytes as a shader returning
zero, with no slot and no sampler. A compiler built without the new line fails the test at `volume-lod`.

**Native.** c02, base b0004, round r0009: reset, release driver 6000, signed trial 2026.11.30.6239 (default switches;
this change and the probe), one cold boot after the install, as the signed-in user: `test_d3d11_default_sampler
--empty-slots`, then the same with `--warp`. The probe's new `Texture3D` case `lod` is `ps_4_1` on a feature level
10_1 device; red is 1 if the clamped level is not 0, green if the unclamped one is not 0.

- **`Texture3D lod`: drawn on the vGPU, every pixel (0, 0, 0, 0), the same picture hash as WARP's.** So WARP returns
  zero for both levels here too.
- WARP drew all 19 cases, all zero. The vGPU drew 15, each with WARP's hash, and not the other four: the `TextureCube`
  read (draw dropped), the `TextureCube` size and both `Texture1D` shaders (`CreatePixelShader` `0x887a0005`), as on
  trial 6131. Both runs exit 0 with `PASS: 0 check(s) failed`; a case that is not drawn does not fail the probe, so
  the lines were read one by one.
- The same shader was not run on a driver without this change; that it was refused rests on the offline test.
- Counted boot: Code 0, no minidump, bugcheck, application error or display or TDR event, searched before and after
  the two runs. The first start after the reset went off during boot and was started again. A thread read the host's
  journal every 2 s during the scripts; `journalctl -k` over 15:30:01 to 15:33:04 (30 kernel lines) has no
  `NVRM: Xid`, and the same search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. Two other slots (c01, c03)
  were running when the slot was taken. No memory pressure.

**Not shown:** other stages, `ps_5_0`, deferred contexts, the Direct3D 10.1 runtime's own device (the probe uses
Direct3D 11 at feature level 10_1). `lod` on the other shapes is not changed by this. The rest of #271 is card #293.

## A draw that samples an empty `TextureCube` slot is drawn (card #293, one piece, 2026-12-01)

**Before.** A pixel shader that samples a `TextureCube` was created, but the user-mode driver dropped every draw with
it, even with nothing in the cube's slot.

**Change** (user-mode driver only; in default builds). The draw is dropped only when a view is bound in one of the
shader's cube slots, because the draw packet still cannot describe a cube. An empty cube slot needs no description:
it leaves the packet's SRV mask like any empty slot, so its sample reads the null header
(`src/um/osvgpu_umd_draw.inc`).

**Offline.** `test_umd_draw`'s Tutorial07 draw, with its shader marked as sampling a cube: at t0 it is submitted with
the slot empty, with the same checks as the empty-t0 draw, and dropped with a view there. With a cube at t127 beside
the 2D texture at t0 it is submitted while t127 is empty and dropped with a view there. A vertex-stage view at t0 does
not drop it. The shader's cube mask is fixture data; no shader is compiled there. Five changed copies of the rule each
fail the replay: any cube slot drops the draw (as before), no check, only the first 32 slots checked, any slot of the
shader's SRV mask counted, and the vertex stage's views looked at.

**Native.** c04, base b0004, round r0009, signed trial 2026.11.30.6414 (`d960e80a` plus this change, default
switches), one boot after the install, as the signed-in user: `test_d3d11_default_sampler --empty-slots`, then the
same with `--warp`, once each, feature level 10_0 except the `lod` case. The probe now also draws the empty
`TextureCube` with the 16x anisotropic sampler (mode 1) and the point, white-`BORDER` one (mode 2).

- **The three empty `TextureCube` `Sample` cases were drawn on the vGPU, every pixel (0, 0, 0, 0), with WARP's picture
  hash.** The target is cleared to magenta first, so a dropped draw does not read as zero.
- WARP drew all 21 cases of the run, all zero. The vGPU drew 18, each with WARP's hash, and not the other three: the
  `TextureCube` size and both `Texture1D` shaders (`CreatePixelShader` `0x887a0005`). Both runs exit 0; a case that
  is not drawn does not fail the probe, so the lines were read one by one.
- At the readings before and after the runs: Code 0, no minidump, `MEMORY.DMP`, bugcheck 1001, application error or
  display reset; no display or TDR event at the end. A live `journalctl -k -f` watch on the host ran during both
  parts of the session; `journalctl -k` over 16:21:41 to 16:25:57 (27 kernel lines) has no `NVRM: Xid`, and the same
  search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. No memory pressure.

**Not shown:** a bound cube on a guest (still dropped; offline only), reads of a cube other than `Sample`, `ps_5_0`,
deferred contexts, other stages. This relies, like the other empty-slot cases, on the all-zero header reading zero on
this GPU, now seen for these three cube samples.

**Still, the rest of #293 (card #314):** `TextureCube.GetDimensions`, `Texture1D` (sample and size), draws with a bound cube, and
#171's two array limits above.

**Test gap from #293's review, closed (card #314; test only).** No case of `tests/test_umd_draw.c` declared two cube
slots, so two wrong forms of the rule passed: one that looks only at the first declared cube slot, and one that drops
only when every declared cube slot is bound. The test now declares cubes at pixel t0 and t127 and binds a view at one
alone, then at the other alone (both draws must drop), then at neither (the draw goes out). Both wrong forms pass the
earlier test and fail this one. The user-mode driver is unchanged, no guest ran, and the rest of card #314 is card
#331.

## A `TextureCube` size query compiles (card #331, one piece, 2026-12-01)

**Change** (compiler; active in default builds, Direct3D pixel shaders). Under the cube opt-in,
`OSVGPU_COMPILE_CUBE_SAMPLE`, the compiler now also admits the size query and the mip-count query of a non-array
`TextureCube` in a pixel shader (`src/compiler/osvgpu_tex.inc`); before, it took only a plain `Sample`. The slot is
reported in `cube_mask`, as a sampled cube's is. The user-mode driver and the miniport are unchanged: the driver
already calls the cube entry point for a pixel shader the other paths refuse, and already drops a draw with a view
bound in a slot of `cube_mask` (above). So the query is only drawn with the slot empty, where it reads the all-zero
header. Unlike the `Texture3D` change (#216) it is a real query, not a compiled-in zero, and it does not rest on cubes
being impossible to create.

**What the GPU is given.** With the same slot, the cube's size query, with and without the mip count, compiles to the
same bytes as a `Texture2D`'s, header and register count included. Card #145's guest run has `Texture2D.GetDimensions`
on an empty slot reading zero, as WARP did. **The cube query has not run on a GPU or guest.**

**Offline.** `test_compiler_null_multisample` (run by hand; the sweep does not run it) through a compiler built from
the tree: three query shaders (`ps_4_0` size and size with mips, `ps_4_1` mip count) are refused by the plain entry
point and compile through the cube one, claiming the slot in both masks and no sampler; the byte comparison above; a
query beside a 2D sample; a cube `Sample`. Still refused through the cube entry point, now run rather than read:
`SampleLevel`, `SampleBias`, `SampleGrad`, `SampleCmp`, `SampleCmpLevelZero`, `Gather`, `CalculateLevelOfDetail`, a
cube array's size, and a cube's size in a vertex shader. A throwaway program (not in the tree) ran the user-mode
driver's compile step, `osvgpu_compile_owned_shader`, with the compiler beside it: with a compiler built from the base,
both pixel shaders with a cube size query are refused (`DXGI_ERROR_UNSUPPORTED`); with the new one they compile and
claim the slot as a cube, with and without the array features. `CreatePixelShader` itself and a draw were not run with
such a shader; the draw rule's cases in `test_umd_draw` mark a shader's cube slots by hand.

**Still (card #343):** `Texture1D` (sample and size); draws with a bound cube; #171's two array limits above. By the
code, the first of those limits cannot be narrowed in the shared validator as the draw packet stands: the packet has a
mask of views and a mask of samplers and does not say which sampler reads which view.

## A `Texture1D` read gives zero (card #343, one piece, 2026-12-01)

**Before.** A shader with a `Texture1D` read or size query did not compile, and `CreatePixelShader` removed the device
(`0x887a0005` on trial 6414 with nothing bound; WARP draws zero).

**Change** (compiler and user-mode driver; active in default builds; Direct3D 10 and 11 vertex and pixel shaders).
Under the new `OSVGPU_COMPILE_ZERO_1D`, a non-array `Texture1D`'s `Sample` (also with an offset, bias, level or
gradient), `Load`, size and mip-count queries and `CalculateLevelOfDetail` compile to the constant zero
(`src/compiler/osvgpu_tex.inc`). The GPU is given no 1D texture instruction, so no header is needed.

**A bound view.** The driver can create a 1D texture, so the slot cannot be taken to be empty. Unlike the `Texture3D`
change (#216), the slot **stays in the shader's `srv_mask`**, with no sampler. The draw's texture loop, unchanged,
takes an empty slot out of the mask, and rejects a view of a 1D texture in a slot that is in it
(`osvgpu_draw_textures`, `DXGI_ERROR_UNSUPPORTED`). So such a shader draws with the slot empty, and a draw with a 1D
view bound there is **dropped**; it never reads zero in place of a bound 1D texture. WARP reads the texture, so this
is a difference that remains. A view of another shape in that slot does not match the shader's declaration. The new
code does not refuse it. A plain 2D view is admitted, and the shader then reads zero; the loop's older checks drop the
draw for a buffer, 2D-array or depth view. (Offline only, those four; none ran on a GPU.)

**Only where the draw checks it.** That loop handles the vertex and pixel stages, so the user-mode driver sets the
flag for those two only; compute and geometry shaders are compiled as before. The compiler also limits the rule to
those two stages. No test reaches the compiler's own limit: from DXBC only vertex, pixel and geometry shaders
arrive there, and the admitted geometry profiles take no texture reads. 1D arrays and comparison samples stay
refused. A shader without a non-array 1D read compiles as before (one plain shader compared byte for byte).

**Offline.** `test_compiler_null_multisample` (run by hand; the sweep does not run it), through a compiler built from
the tree, prints `COMPILER_ZERO_1D=PASS`: eleven pixel shaders and a vertex shader are refused without the flag; with
it they give the zero shader's bytes, claim their slot in `srv_mask` and no sampler. A 2D sample beside a 1D read
keeps its slot and sampler. In `test_umd_draw` (`test_empty_texture_slot`), a draw with a bound 1D view in a pixel or
vertex slot of `srv_mask` is refused, the same draw with the slot empty is sent without it, and the driver's compile
request carries the flag for a vertex and a pixel shader and not for a geometry or a compute shader.

**Native** (c02, round r0009, trial 2026.11.30.6243, default build, one run). `test_d3d11_default_sampler
--empty-slots` ran on the vGPU and with `--warp`: both `PASS: 0 check(s) failed`, and the 21 picture rows are
identical, `Texture1D` `read` and `size` among them (feature level 10_0, pixel shader). A new case draws with a
4-texel `R32G32B32A32_FLOAT` 1D view bound: WARP reads it in all 4096 pixels; the vGPU dropped the whole draw; after
the view is removed both read zero in all 4096 pixels, and no device was removed. The guest's health search showed no
bugcheck, minidump or display event; the host journal showed no Xid. Not run natively: `Load`, offset, bias, level,
gradient and `CalculateLevelOfDetail` on a 1D slot, a vertex shader's reads, and Direct3D 10.

**Still (card #360):** drawing with a bound 1D view; 1D arrays and comparisons; 1D reads in compute and geometry shaders; draws
with a bound cube (#335's validator side is merged as `49c9405f`; the user-mode driver's side, for FP16 cubes behind
the storage switch, is card #360's first piece, `d3d11-fl11-requirements-20261201.md`, last section) and the other
cube reads. #171's two array limits were looked at and
not changed. The first cannot be narrowed in the validator as the packet stands (above). For the second, narrowing it
in the user-mode driver alone would not draw: the miniport (`osvgpu_wddm_render_textured_private`) admits a tiled
sRGB BGRA array only as the single pixel texture binding at `t0`, and a tiled `R32G32_FLOAT` array only as the render
slice, the scene shadow or the horizontal-blur source, so a size-only draw with such a view bound would need those
rules widened.
