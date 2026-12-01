# sRGB linear filtering precision: first piece — the measured quantization (card #191, reworked 2026-11-30)

Rest of #154 (note `d3d11-srgb-border-filtering-20261130.md`). #154 showed the
vGPU loses a dark texel's share next to a bright one and left open at what
precision the GPU filters sRGB, whether a texture-header or sampler field
changes it, what NVIDIA's own driver returns, and whether Direct3D allows it.
This note is the first piece: the measured precision. The rest — the vendor
comparison or a coordinator decision on it, the unread spec parts, a
sampler-field test and a real point-filter pass — is filed as card #225. Its
point-filter pass has since run: see "The point-filter pass" at the end; the
sections before it are #191's, from its own run.

Every number below is recomputed from the run's 17,408 readings
(`evidence/native/guest-run.txt`; one reading = one case, code and weight).

## Run

Slot c03, base b0004, signed trial 2026.11.30.6314 (`main` at `d86e7567`,
default switches), one run as the signed-in user. The test
`tests/test_d3d11_srgb_precision.cpp` (`make d3d11-srgb-precision-test`) draws
a 512x1 texture of 256 pairs — texel 2i is an anchor code, texel 2i+1 is code i
(red, alpha 255) — into an R16G16B16A16_FLOAT target (the vGPU again refused
R32G32B32A32_FLOAT with `0x8007000e`), on the vGPU and on WARP in one process,
with one `D3D11_FILTER_MIN_MAG_MIP_LINEAR` sampler. Four rows: sRGB anchor 255,
sRGB anchor 128, and the same two on a UNORM texture as the control. Column
i*17+k samples between the pair's centres at nominal weight k/16 on code i (k=0..16);
all coordinates are exact binary fractions, so the nominal weights are exact.
k=0 and k=16 are linear-filter samples at the texel centres;
**no point filter was run.**

## Measured

- **sRGB blend error, UNORM control.** The sRGB rows differ from exact math by
  up to **1.82 levels** (anchor 255) and **1.24 levels** (anchor 128); WARP
  stays at 0.124. On UNORM the vGPU is within one fp16 step of WARP at every
  reading: 91 of 8,704 readings differ by exactly one fp16 step (44 below, 47
  above, at most 0.1245 levels), and of the 328 UNORM readings whose exact
  answer fp16 stores exactly, the vGPU misses 30 and WARP misses none (for
  example code 0, k=1: exact and WARP 0.9375, the vGPU 0.93701172). So the
  blend and weights are *not* shown to be exact; what is shown is that on
  UNORM the vGPU stays within one fp16 step of WARP, far smaller than the
  sRGB error.
- **The fitted decode values lie on a 2^(e-7) grid of the brighter exact
  texel.** Fitting `value = (1-w)*Da + w*Db` per pair over k=1..15 gives
  endpoints that, without an exception in either anchor row, are within 0.048
  of a grid step of integer multiples of `2^(e-7)`, where `e` is the exponent
  of the pair's brighter *exact* decoded texel (anchor 255: the offset is
  0.000). The least-squares fit is not exact everywhere: the per-reading
  residual, measured in fp16 steps of the reading's value, reaches **1.400
  fp16 steps** (anchor 128, code 7) and 7 of 256 pairs exceed one step; with
  anchor 255 it is 0.000. With the endpoints snapped to the grid, the worst
  per-reading residual is **0.500 fp16 steps** (anchor 128) and 0.000
  (anchor 255). Next to white (e=0) every fitted
  share is a multiple of 1/128. In the anchor-128 rows the anchor filters as
  **221/1024** next to codes 0-135, **55/256** next to codes 136-247 and
  **27/128** next to codes 248-255 (with code 255 the brighter exact texel is
  1.0, e=0, grid 1/128). The quantization is not a plain floor or round of the
  exact decode: code 110 quantizes up (19.96/128 → 20), codes 60 and 61 down
  (5.78/128 → 5, 5.97/128 → 5). Per-code fitted decode error next to white runs
  from -0.0076 linear (code 61) to +0.0031 (code 252): 228 codes negative, 26
  positive; next to code 128 it runs from -0.0037 (code 251) to +0.0031, with
  156 negative and 98 positive.
- **A dark texel's share is lost from about one grid step down.** Next to
  white, codes 0-21 (exact decode below 0.0075 ≈ the 1/128 grid step)
  contribute nothing: the blend returns exactly `(1-w)`, which is #154's
  example pixel (red 20 at weight 9/16 returns exactly 7/16). Code 22 (decode
  0.008023) is the first with a share, at 1/128. Next to code 128 (grid step
  2^(e-7) = 1/1024), codes 0-3 contribute nothing; codes 4 and 5 — whose exact
  decodes 0.00121 and 0.00152 are below 0.0017 — **do** contribute, at 1/1024.
- **Blended error in sRGB codes.** Worst over both anchors and all weights:
  **3.85 sRGB codes**, at code 21, weight 15/16, anchor 255 (also the worst
  within codes 0-21). With anchor 128 the worst is 1.19 codes.
- **Linear texel-centre samples (k=0, k=16), sRGB anchor-255 row.** These stay
  within **0.430 sRGB codes** of exact — but they are not fp16-exact: 202 of
  256 codes are more
  than one fp16 step from exact (WARP: 0), the worst code 251 at 0.96093750
  against exact 0.96468625 (7.7 fp16 steps, 0.956 levels), and every code
  1-255 lies on the `2^(e-7)` grid of its own exponent even at the texel
  centre. So the quantization is not confined to blended samples either.
  #154 reported its own point-filter result separately; this test ran no
  point filter.

## Texture header and sampler fields

What was compared (source only; **no setting was tested on the guest**):

- Texture header: this driver writes the sRGB field as one boolean, bit 150
  (`SRGB_CONVERSION`, `include/osvgpu/texture.h` word 4 bit 22). Mesa NIL's
  `descriptor.rs` writes the same boolean
  (`TEXHEADV2_S_R_G_B_CONVERSION = is_srgb()`, and
  `TEXHEAD_BL_S_R_G_B_CONVERSION` likewise). The bit matches.
- Sampler: the ordinary sampler path sets bit 13, `SRGB_CONVERSION`
  (`texture.h:484-486`); NVK sets the same bit (`nvk_sampler.c:166`). NVK also
  sets other sampler fields — `FONT_FILTER_WIDTH`/`FONT_FILTER_HEIGHT`
  (`SIZE_2`) and `TRILIN_OPT` (`nvk_sampler.c:167-168, 244`) — which were not
  compared against `texture.h`.

Whether any texture-header or sampler field changes the measured quantization
is untested: no field was varied on the guest.

## NVIDIA's own driver

**Not run.** No Windows installation with NVIDIA's proprietary driver exists
in this setup (the GPU is passed through to the guests; the host runs Linux).
Nothing here is evidence about the vendor driver's results; see #225.

## Direct3D

(#191's text. Card #252 has since read more of the specification: see "Reading the specification" at the end.)

Only #154's quotes were read; **19.1 and the other parts question 4 of the
card names are still unread** (filed under #225). From the quoted parts of the
Direct3D 11.3 functional specification:

- 3.2.3.7 (sRGB conversion within 0.5 ULP on the sRGB side): next to white,
  the blended readings of code 21 are low by 0.120 levels at k=1, 0.956 at
  k=8 and at most 1.793 at k=15 (1.912 levels is the texel's own decoded
  value, and its fitted share is zero), against a 0.134-level sRGB step at
  that code; at code 61 the decode error of 0.0076 linear is about five sRGB
  steps. Whether this clause's 0.5-ULP allowance applies to blended results
  is not established from the quoted text.
- 7.18.16.2 ("Texture filtering operations performed on fixed point formats
  must be done with at least as much precision as the format"): the measured
  decode precision is a 7-bit-mantissa shared-exponent grid on an 8-bit
  format.

Position recorded: the difference is **not shown to be within tolerance**.

## Run health

Code 0 before and after, 0 minidumps, no `MEMORY.DMP`, no bugcheck 1001, no
display 4101, no application fault. Host kernel journal for the run window
(19:31:15-19:34:25 host clock, 40 kernel lines) had no `NVRM: Xid`; the same
search over 16:25:00-16:26:00 finds the day's Xid 31 (one line, 3016 kernel
lines in that window). c03 was reset to base b0004 (reset 30) and is shut off
(the reset output was not saved; `session.log` ends at "shut off").

## The point-filter pass (card #225, one piece, 2026-11-30)

**Run.** Slot c02, round r0009, base b0004, one cold boot after installing signed trial 2026.11.30.6233 from
`1d51f0bf` (default switches; the package log starts with the commit, an empty `git status --porcelain` and the start
time), the test run once as the signed-in user; the guest's copy of the `.exe` was hashed before it ran. The test now
draws #191's four cases again with a `D3D11_FILTER_MIN_MAG_MIP_POINT` sampler, in four further rows of the same target
(again R16G16B16A16_FLOAT), on the vGPU and WARP. Figures below are recomputed from the raw lines, each printed value
turned back into its fp16 value first.

- **The linear rows repeat #191 exactly:** all 17,408 readings, vGPU and WARP, equal those of #191's run (trial 6314,
  `d86e7567`).
- **A point sample reads what the linear sampler reads at a texel centre.** In all four cases, on the vGPU and on WARP,
  the 512 point samples at k=0 and k=16 are bit-identical to the linear ones. So #191's texel-centre figures are the
  vGPU's per-texel sRGB decode. In every column but k=8 (halfway, where either texel may be taken), each sRGB point
  reading of the vGPU equals its nearer texel's value, and both anchor rows give the same value for each of the 256
  codes.
- **The decode table, read directly.** Codes 1-255 each read a value on the `2^(e-7)` grid of the code's *own* exact
  decoded value (`e` its exponent): 255 of 255; code 0 reads 0. For comparison, only 27 of WARP's readings and 28 of
  the exact values rounded to fp16 lie on that grid. The 256 values are distinct.
- **It is not simply the nearest grid value:** 226 of codes 1-255 read the exact value rounded to nearest on that
  grid; the other 29 do not.
- **Error of the decode alone:** vGPU minus exact runs from -0.00375 linear (code 251) to +0.00312 (code 252), 113
  codes below, 141 above, 2 equal; at most **0.956 levels** (code 251), against WARP's 0.124. Converted back to sRGB
  codes the worst is **0.430** (WARP 0.080). #191's figures next to white, fitted from blends, reach -0.0076: those
  fitted values lie on the brighter texel's coarser grid, these on each code's own.
- **UNORM point rows:** the vGPU equals WARP in every column; both are within 0.124 levels of exact outside k=8.

Health: Code 0 before and after, 0 minidumps, no bugcheck event, no application error and no display/TDR event; host
`journalctl -k` from 21:42:45 to 21:50:14: 40 kernel lines, no `NVRM: Xid` (the 16:25 control search finds that day's
Xid 31). c02 was shut down cleanly. A first attempt to start the test in the same boot ran nothing: the runner's
quoting broke the PowerShell command, so no output file and no test process existed.

This does not show that the decode is within or outside Direct3D's allowance, what NVIDIA's own driver returns, or
whether any header or sampler field changes the table; those stay open. (The first has since been taken up: see the next
section.)

## Reading the specification (card #252, item 2, 2026-12-01)

The rules found are first applied to the saved raw readings of #225's run (trial 6233; its 34,816 lines include the
linear rows that repeat #191's); one short guest run then checks the one rule those readings cannot. Source: Microsoft's
[Direct3D 11.3 functional specification](https://microsoft.github.io/DirectX-Specs/d3d/archive/D3D11_3_FunctionalSpec.htm),
fetched 2026-12-01 (2,208,643 bytes, SHA-256 `b3eeee59…76f9`).

**Read:** 3.1.2, 3.2.2, 3.2.3.5 to 3.2.3.8, 7.18.7, 7.18.8, 7.18.9.1, 7.18.14, 7.18.16, 17.4, 19.1.1 to 19.1.3.4, the
BC1 to BC3 decoding text in 19.5, and the lines mentioning sRGB found elsewhere outside 25.1.1 (legacy format mapping)
and 26 (constants). **Not read:** the rest of the specification, the format spreadsheets that 19.1.4 links to, and the
reference rasterizer, which 19.1.1 names as where ambiguity about filtering "will likely be clarified in this spec, and
certainly in the D3D11.3 reference rasterizer".

**Order.** 19.1.3.2 says of `_SRGB` formats that conversion "is required (pre-filtering)" (5.6.6 and 22.4.15 say the
same order). So each texel is converted, then filtered.

**How to read the fp16 readings.** The sweep's target is fp16, and 3.2.2 requires of a conversion to a lower range
format: "Round-to-zero must be used during conversion to another float format." So each sample lies from its reading up
to the next fp16 value. The readings agree: for the single texels of the UNORM anchor-255 case, where the exact value
is known to be code/255, 254 readings are below it, none above and 2 equal; all 256 equal it rounded to zero and only
133 equal it rounded to nearest. That holds on the vGPU and on WARP, with both samplers. WARP's single texels of the
sRGB anchor-255 case (linear sampler) split the same way against 3.2.3.7's ideal value. The figures below use this
range. Passages of the sections above that speak of values rounded to fp16 were not recomputed.

**One texel's conversion: within 3.2.3.7.** It allows "a tolerance of 0.5f ULP (on the SRGB side)", measured by
converting the result back with 3.2.3.8's ideal conversion without its rounding and subtracting the stored code; 0.0
and 1.0 "must be exactly achievable". Measured that way on a read of one texel (point sample, or the linear sampler at
its centre; the two are bit-identical), the vGPU is off by at most **0.4296** codes (code 251) and no code of the 256
is over 0.5. Over the whole range from each reading to the next fp16 value, codes 1 to 254 stay within the same 0.4296.
Code 0 reads 0 and code 255 reads 1. WARP's worst is 0.0800. So the **single-texel decode is allowed by this clause**,
as seen through an fp16 target; #191 and #225 had left that open.

**Two rules for filtered results: met in these readings.** 7.18.16.3: a filtered output "must fall between the min and
the max values of the texels accessed", and in bilinear filtering "colors must increase or decrease monotonically as a
function of the U or V filter weights". In the four linear cases (two sRGB, two UNORM; 256 pairs each, 17 weights) no
vGPU or WARP reading is outside the two texels' readings and no step goes against the pair's direction. This covers one
axis, these two anchors and what fp16 resolves. Its third statement used here, "Point sampling always yields a single
texel", agrees with point = texel centre.

**Blends are outside what allowed texel values give.** For each sRGB reading at k=1 to 15 I took every pair of texel
values 3.2.3.7 allows and filtered them exactly. Next to white, **1,693 of 3,840** vGPU readings (148 of the 256 codes)
cannot be reached that way, even with the whole fp16 range, by up to **1.72 levels** (code 21, k=15); next to code 128,
121 readings (37 codes), by up to 0.68 levels. **No WARP reading is outside**, in either case. (Allowing a full fp16 step
on both sides gives the same four counts.) So the single-texel result above does not carry over to the vGPU's blends.
Readings cannot tell whether the coarse step belongs to the conversion on its way into the filter or to the filtering
arithmetic. As conversion, it would be outside 3.2.3.7 (next to white, code 21 would reach the filter as 0). As
arithmetic, the rule found for it is 7.18.16.2.

**7.18.16.2, if the step is filtering arithmetic: not decided by what was read.** For fixed point formats it says only
that filtering "must be done with at least as much precision as the format". In what I read it gives no error bound for
sRGB, and does not say whether an sRGB format counts as fixed point here or how its precision is measured. (7.18.9.1
speaks of "the precision the hardware performs filtering at for the format" without a number. The numeric bound seen,
"at least UNORM8 precision" with an `absolute_error` of 1/255, is in the block-compression text.) What is measured:
next to white, codes 0 to 21 give **one and the same** vGPU result at every weight k=1 to 15, though they are 22 stored
values that a single-texel read tells apart. At k=1, 8 and 15, WARP returns 1, 8 and 22 different values for them, the
same counts as exact arithmetic rounded to zero in fp16. The position for blended results stays **not shown to be
within tolerance**; this reading does not show a violation either.

**Data Invertability (19.1.2): met in one run.** The rule: data read by a point sample, or by a filtered read exactly
on a texel, and written unchanged to the same format "must be identical in memory". The saved readings cannot show it,
because the GPU's own conversion on writing is part of it. `test_d3d11_srgb_precision --roundtrip` holds every code
once in each channel of a 256x1 `R8G8B8A8_UNORM_SRGB` texture, reads it at exact texel centres with a point and with a
linear sampler, and writes each sample, blending off, into a 256x1 `R8G8B8A8_UNORM_SRGB` target: **0 of 1,024 bytes
differ from the input**, with both samplers, on the vGPU and on WARP. Control, the same samples into a UNORM target: 762
of the 1,024 bytes differ from the input on both (no alpha byte does), so the draw converts the texels and does not just
copy them. There the vGPU's R, G and B bytes are up to 0.995 of 255 from the exact linear value, 54 of 768 more than
3.2.3.6's 0.6 (WARP at most 0.499), and each of the 768 is within 0.6 of some value 3.2.3.7 allows for its input code.
In the control the vGPU and WARP differ on 87 bytes.
`--roundtrip` only records: it exits 0 whether or not the bytes come back unchanged, so it cannot catch a regression;
its lines have to be read.

**Run.** Slot c04, round r0009, base b0004, signed trial 2026.11.30.6411 from `0c14ca51` (default switches; the package
log records the commit, the staged tree and the status before `make`; the staged changes were this note's draft and the
test). One cold boot after installing, the test run once with `--roundtrip` as the signed-in user; the guest's copy of
the `.exe` was hashed before it ran. The first start after the child reset ended by itself after about three seconds
(libvirt: `shutting down, reason=shutdown`) and was started again. Health: Code 0 and driver 6411 at the three checks, 0
minidumps, no memory dump, no bugcheck, unexpected shutdown, display 4101 or application error. Host `journalctl -k`
over the slot (14:40:20 to 14:44:51): 27 kernel lines, no `NVRM: Xid` (the 16:25 control search finds that day's
Xid 31). c04 was shut down cleanly and its child reset to b0004.

Still open from #225: the vendor driver or a coordinator decision on it (item 1), the sampler and header field test
(item 3), and, of item 2, whether blended results are within what Direct3D allows.
(Card #283 has since run the field test; see the next section.)

## The unset header and sampler fields (card #283, field test, 2026-12-01)

**Result: setting the fields that Mesa sets and the driver leaves at zero changed none of the readings.** So they are
not what puts the vGPU's blends where the section above found them. Nothing is changed in the driver.

**The fields.** Compared with NVK's sampler (`src/nouveau/vulkan/nvk_sampler.c`) and NIL's texture header for this
GPU's header form (`src/nouveau/nil/descriptor.rs`, the `nvb097` function) in the Mesa 26.3.0 tree the shader
compiler is built from, for what this test uses (a 2D pitch-linear, one-level texture; point and linear clamp
samplers without anisotropy). Mesa sets these and `include/osvgpu/texture.h` leaves them zero:

| where | field and Mesa's value | bits |
|---|---|---|
| texture header | `LOD_ANISO_QUALITY2` set, `LOD_ANISO_QUALITY` high, `LOD_ISO_QUALITY` high | word 3, bits 16, 17, 18 |
| texture header | `ANISO_FINE_SPREAD_FUNC` two, `ANISO_COARSE_SPREAD_FUNC` one | word 6, bits 23 to 26 |
| sampler | `FONT_FILTER_WIDTH` and `FONT_FILTER_HEIGHT` 2 | word 0, bits 14 to 19 |
| sampler | `CUBEMAP_INTERFACE_FILTERING` auto span seam | word 1, bits 8 and 9 |

In the rest that these two Mesa functions set for this case, I found no value that differs from the driver's
(`TRILIN_OPT` among them: NVK's is 0 without anisotropy), apart from the sampler's border colour words, which NVK
fills whatever the address mode is and a clamp sampler does not use. This is a comparison by reading.

**Method.** `test_d3d11_srgb_precision` (no argument: 34,816 readings, each with the vGPU's and WARP's value) on c03,
base b0004, round r0009, three signed trials with default switches, each from `main` at `421e35e1`, installed and
cold booted once, the test run once each; each build script recorded its source before `make`:

- **6325** (a), clean: the baseline.
- **6326** (b): all the fields of the table set at once, in `osvgpu_texture_header` and in the general path of
  `osvgpu_sampler_header_borders` (a diagnostic, not committed). A host program built from the same header showed
  that it writes the table's field values and changes no other bit: it sets word 3 bits 16 to 18 and word 6 bits 24
  and 25 of the header, and word 0 bits 14 and 17 and word 1 bit 9 of the samplers; none is cleared.
- **6327** (c), a positive control at the same two places: the header reports half the texture's width, and the
  sampler is forced to point filtering.

**Readings.**

- **a against b: no difference.** Leaving out the lines that hold the adapter's LUID or the DLL's path, all 34,829
  output lines are identical, the 34,816 readings among them.
- **c reaches the GPU through both places.** 30,158 of the vGPU's readings differ from a (the point rows too, which
  forcing point filtering cannot change). In c every linear reading equals the point reading of the same case, code
  and weight (4,352 of 4,352 in each of the four cases); in a and b that holds for 527 or 528 of 4,352.
- WARP's readings are the same in all three runs.

**What this does and does not show.** Together with the control, it shows that in this test the added bits, set
together, do not change what is read. Not shown: each field by itself (they were set together; two that cancel each
other would not be seen); anything about block-linear or mipped textures, or about anisotropic or mip filtering,
which is where the quality and spread fields would be expected to act; fields that neither the driver nor these Mesa
functions set; what NVIDIA's own driver sets. The control shows that the two places reach the GPU, not that each
added bit is read by it. One run of each trial.

**Health.** At each run: Code 0, no minidump, bugcheck event or application error, no display or TDR event. Host
`journalctl -k` from 16:00:48 to 16:17:19 on 2026-12-01 (the three sessions and the time between them), 119 kernel
lines: no `NVRM: Xid` (the search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31). No memory pressure.

Still open from card #283: whether Direct3D allows the blended results (with the filter-weight tolerance question),
and the vendor-driver comparison or a coordinator decision on it. (Both have since
been taken up: see the next section.)

## Whether Direct3D allows the blends (card #311, 2026-12-01)

**Answer: undecidable from what was read.** The one weight-related tolerance read that has a number (0.6 ULP, on the
coordinate conversion) allows nothing at these coordinates; a sentence without a number lets weights be kept with
less precision; and no sentence read says clearly whether the filter arithmetic may be this coarse. Nothing new ran on a guest or a
GPU. **The vendor-driver comparison is closed, not done,** by the coordinator's decision of 2026-12-01 on card #311:
no Windows install with NVIDIA's driver can run here, and WARP stays the reference.

**Read this time:** the specification as in the section before (the same 2,208,643 bytes, SHA-256
`b3eeee59…76f9`, fetched again): 3.1.2, 3.2.2, 3.2.4 to 3.2.4.2, 7.18.5 to 7.18.8, 7.18.16.1 to 7.18.16.3, the
lines that say "fixed point format", and the blending text on precision in chapter 17. Of the spreadsheets that 19.1.4
links to, those for feature levels 10_0, 10_1 and 11_0: tables of which uses each format supports, with no mention of
precision, ULP or tolerance in them. The other four were not fetched. **Still not read:** the rest of the
specification and the reference rasterizer, which was neither read nor run.

**The coordinate conversion gives these samples no weight allowance.** 7.18.8: the coordinate, multiplied by the size
and then reduced by 0.5, "is converted to at least 16.8 Fixed Point(3.2.4.1)", and the weight is its fraction. 3.2.4.1 permits "0.6f
ULP(3.1.2) tolerance in the integer result vs. the infinitely precise value n*2^f", and 3.2.2 names this tolerance
for the sampler's conversion. In this test the scaled coordinate is exactly `2j + k/16` (the shader builds it from
integers and sixteenths, all exact in float32), so with 8 or more fraction bits `n*2^f` is itself an integer. By
3.1.2 a ULP of the integer result is 1, and no other integer lies within 0.6 of it. **So the exact weight `k/16` is
the only one this clause allows here.** The `±0.6/256` figures quoted on cards #283 and #311 apply the 0.6 on both
sides of a value that cannot move; they are more generous than the clause.

**One looser sentence, with no number.** 7.18.8 also says that "using less than full float32 precision for computing
and processing wCeilU and wFloorU is permitted". It states no bound. Eight fraction bits, which 7.18.16.1 requires of
the subtexel position, hold every `k/16` exactly.

**A weight error that covered the readings would have to be large, and partly particular to sRGB.** Recomputed from
#225's saved readings with the most generous model (each texel any value 3.2.3.7 allows, the weight anywhere within
`e` of `k/16`, exact arithmetic, a reading standing for its value up to the next fp16): of 3,840 filtered sRGB readings,
those left unexplained are:

| `e` | next to white | next to code 128 |
| --- | --- | --- |
| 0 | 1,693 | 121 |
| 0.6/256 | 500 | 24 |
| 1/256 | 174 | 0 |

The smallest `e` that explains every reading is **2.101/256** next to white and 0.901/256 next to code 128. The
UNORM rows, drawn in the same run by the same linear sampler at the same coordinates, need at most **0.375/256**
(0.004/256 next to code 128); with exact weights 27 and 34 of their readings are unexplained too, and with `e` =
0.6/256 none is. Those are maxima at different positions, and where a UNORM pair has little contrast it hardly
constrains the weight. So the two were also compared **position by position**: one weight for the sRGB reading and
for both UNORM readings of its column, the UNORM ones given the 0.375/256 they need somewhere. For **684 of the
1,693** readings next to white, and 40 of the 121 next to code 128, no such weight exists (with 1/256 for the UNORM
ones: 144 and 0); for the others one does. WARP needs no weight but `k/16` anywhere. 7.18.8 derives the weight from
the coordinate and says nothing of the format, so for those 684 readings weight error is an explanation only if the
vGPU's weights for an sRGB texture differ from its weights for a UNORM one.

**What is left is the filter's arithmetic or the value that enters it, and the text does not settle the first.**
7.18.16.2 asks of fixed point formats only "at least as much precision as the format". The specification, in what was
read, does not say that an `_SRGB` format is a "fixed point format" there, nor how the precision of one is measured.
Counted in sRGB steps, a filter that gives one result for codes 0 to 21 next to white (as measured) keeps fewer
distinct values than the format stores, which WARP keeps apart; counted as 8 bits of a linear value it could be said
to keep as many bits. The text chooses neither. If instead the coarse step is the texel's conversion on its way into
the filter, then it is 3.2.3.7 that applies, and values such as 0 for code 21 are outside what it allows; a read of
one texel is within it (#252's section), and the readings cannot tell the two apart. So the vGPU's blends are neither
shown allowed nor shown forbidden. They remain what the sections above measured: coarser than WARP's, and not
reachable from texel values the specification allows by exact filtering.
