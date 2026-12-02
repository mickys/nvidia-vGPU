# D3D9: the stage 0 operations (card #117, first piece, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before. The offline checks came first; the native
run is at the end (card #178).

## What is new

One fixed-function texture stage now takes every `D3DTOP_*` operation except
`PREMODULATE`, `BUMPENVMAP` and `BUMPENVMAPLUMINANCE`, for colour and, where
Direct3D 9 allows it, for alpha; the three-argument `MULTIPLYADD` and `LERP`
with `D3DTSS_COLORARG0`/`ALPHAARG0`; `D3DTA_TFACTOR` with
`D3DRS_TEXTUREFACTOR`; and `D3DTA_COMPLEMENT` and `D3DTA_ALPHAREPLICATE`.
`TextureOpCaps` reports the operations.

Still refused (`D3DERR_NOTAVAILABLE`): `D3DTA_SPECULAR`, `D3DTA_TEMP` and
`D3DTA_CONSTANT`, an enabled stage 1, and the three operations above.
`D3DTSS_RESULTARG` is not read, as before.

## How

A draw whose stage is a plain product of the texel and the diffuse colour (what
was covered before) takes the same two hand-written shaders as before. Every
other covered stage gets a pixel shader built from Shader Model 4 tokens by
`src/um/osvgpu_d3d9_combiner.h`. Its vertex carries the diffuse colour as it
is, the coordinate and the texture factor (flat), 64 bytes, and 80 with the
alpha test, so one such draw takes at most 1024 vertices (819 with the test).
Up to 32 built shaders are kept per device; after that the oldest slot is
reused. A change of `TFACTOR` builds nothing.

A stage that reads no texture samples none: it needs no coordinate, and the
sampler states do not matter. A draw without a diffuse colour reads white.

One behaviour changed where nothing was refused before: with **no texture
bound**, a covered stage that does not name the texture now runs (for example
`ADD` of diffuse and `TFACTOR`, or `MODULATE` of diffuse with itself). Before,
every draw without a texture drew the diffuse colour. A stage that names the
texture with none bound still does.

## Check

`tests/test_d3d9_combiner.c` (in `make test`) runs each generated shader in a
small interpreter and compares it with the operations' formulas written out a
second time: every covered operation, every covered argument with and without
each modifier in each place, as a colour and as an alpha operation, with
random colours, for textures with and without alpha (2527 shaders). A changed
`LERP` operand gave 88 failures. Under Wine the same program compiles every one
of them, each also with the alpha test, and the two pass-through vertex shaders, with the shader compiler DLL
(`test_d3d9_combiner.exe <osvgpu-shader-compiler.dll>`). In some of them the
result does not depend on the texel that is named (only the alpha of an
X8R8G8B8 one is read, for example), and the compiler drops the sample. The
driver's check of a compiled program now allows fewer samplers than expected,
never more; the first run of this compile check failed on 307 shaders without
that.

`tests/test_d3d9_textured_draw.cpp` gained the cases for a guest: 24 stage
settings on A8R8G8B8 and X8R8G8B8, one without a texture and two with the alpha
test, compared per pixel with tolerance 2; `--warp-reference` runs them on
adapter 0. Their first run on a guest is below.

## Native run (card #178, 2026-11-30)

Signed trial 2026.11.30.6207 (`main` at `1bb1a496`, `OSVGPU_INTERNAL_D3D9_HAL=1`),
slot c02, base b0004. `d3d9.dll` still gave a HAL device
(`TextureOpCaps=0x039effff`).

The first run failed 23 checks: 22 of the 24 A8R8G8B8 combiner cases and the
passing half of the alpha test (the two A8R8G8B8 cases that passed sample no
texture). All 24 X8R8G8B8 cases passed. **The test was wrong, not
the driver:** an earlier case writes new contents (`salt` 97) into the texture
those cases then sampled, while their expected values were for the first
contents. The combiner cases now create their own textures. With that, on the
same boot, every check of `test_d3d9_textured_draw` passed (91 of 91, the 51
combiner ones among them, largest difference 1 level). Those 51 draws need more
programs than the 32 kept slots; by the reviewer's replay of the lookup (not by a
counter on the guest) they build 48, hit the cache 3 times and evict 16. No
evicted program is asked for again, so building one a second time did not run. `test_d3d9_alpha_test` and
`test_d3d9_surface_ops` passed too. The guest had no bugcheck or minidump, kept
Code 0, and the host logged no Xid.

**No comparison with WARP was made.** The vGPU is these guests' only display, so
adapter 0, which `--warp-reference` takes, is ours (the test now prints its
name). `Direct3DCreate9On12` with a WARP Direct3D 12 device was tried as a
reference and ignored: `d3d9.dll` loaded our driver and not `d3d9on12.dll`. The
expected values are the operations' formulas as the test computes them. They
were written apart from the shader generator, by the same author. This is a first
piece of the native pass; the comparison with an independent implementation is
card #185.

## Not done

See the follow-up card: shader model 2/3 shaders and the shader DDIs, more
texture stages (with `TEMP`, `SPECULAR`, `CONSTANT` and `RESULTARG`), fog,
sRGB, flat, wireframe and point fill, mip filtering, anisotropy,
border addressing, texture transforms and more coordinate sets. The specular
add of `D3DRS_SPECULARENABLE` has since come with card #172: see "Specular
add" at the end.

## Comparison with an independent implementation (card #185, 2026-11-30)

**The reference is Wine's own Direct3D 9, not WARP:** Wine 10.0 (Debian
`10.0~repack-6`), its builtin `d3d9.dll` and `wined3d.dll` on Mesa 26.1.6's
software OpenGL (`GL_RENDERER` "llvmpipe (LLVM 21.1.8, 256 bits)"), on a private
`Xvfb`, off any guest and off any GPU. It is another project's implementation of
the stage operations. It is not Microsoft's, so agreement with it shows that two
independent readings of the operations agree with the test's expected values,
not what Microsoft's rasterizer would give.

One build of `test_d3d9_textured_draw` ran in both places:
`--warp-reference` under Wine, and plain on slot c03 (signed trial
2026.11.30.6313, `main` at `15bcc4a6`, `OSVGPU_INTERNAL_D3D9_HAL=1`). Each ran
the same 91 checks in the same order, the 51 combiner ones among them, and each
passed all of them, with no pixel outside its case's tolerance. **No expected
value needed a change.** In the combiner cases the largest difference from the
expected value was 1 level in 2 cases on `wined3d` (the two `add signed` ones)
and in 30 cases on the vGPU; elsewhere it was 0. The two runs were not compared
pixel by pixel. `wined3d` reports eight texture stages and the HAL one; only
stage 0 was exercised. The adapter name it prints, "NVIDIA GeForce GTX 470"
(`nvd3dum.dll`), is one `wined3d` makes up; the load trace shows the builtin
`wined3d.dll` and the renderer string above.

**`--warp-reference` no longer compares the driver with itself.** It used to take
adapter 0 and report `PASS` even when that was ours. Now, if
`osvgpu-wddm-umd.dll` is loaded for it, the test prints `NO REFERENCE`, runs no
case and exits 2. On c03 it did that.

To repeat the reference run: as root, in a private mount and network namespace
(`unshare -mn`), run the test through
`tools/umd_sweep.sh --inside <work dir> <Wine tree>`, with an extra tmpfs on
`/var/lib/xkb`, `LIBGL_ALWAYS_SOFTWARE=1`, `GALLIUM_DRIVER=llvmpipe` and
`xvfb-run`. That script appends one `WINDOWS_TEST_RUNNER=` argument to the
command, which has to be dropped before the test sees it. The script used here
is with the card's evidence.

The WARP comparison that #178 asked for has still not been made, and these
guests cannot make it.

## Specular add (card #172, one piece, 2026-11-30)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only: **no pixel of it has been
drawn by a GPU or compared with a reference.**

With `D3DRS_SPECULARENABLE` set, a vertex's second colour (`COLOR` index 1 as
`D3DCOLOR`) was refused before. Now the pixel shader adds its red, green and
blue to the stage's colour, after the stage's result is clamped, and clamps the
sum. Alpha is left alone, and the alpha test comes after. The colour is
interpolated like the diffuse one. A second colour of another type, or two of
them, are still refused while specular is on. With specular off the second
colour is skipped, and a vertex without one adds nothing, both as before.

`D3DTA_SPECULAR` as a stage argument is not covered. (Since card #268 it is
where a texture is bound; see the last section.) With a texture bound such a
stage is refused. With none bound, the driver has always left out a stage that
is not covered and drawn the diffuse colour, and it still does for a draw that
adds no specular colour. A draw that adds one is refused instead: where stage 0
is not covered (this argument, `TEMP`, the stage constant, an operation outside
the list), and also where stage 0 is a product that reads no texture while
stage 1 is enabled, because stage 1 is not looked at on that way. Otherwise the draw
would be one that was refused before and now gets a colour its states did not
ask for.

Such a draw always takes the built-shader path: where stage 0 is a plain
product of the bound texture, its own operations are handed to the builder,
which reads the diffuse colour as it is (the product path puts white in a
channel that leaves it out); where stage 0 samples nothing on this path (it is
disabled, a product without the texture, or reads a texture that is not bound),
the colour under the specular one is the diffuse colour. That choice is
`osvgpu_d3d9_specular_combiner` in the header. The vertex is
80 bytes, 96 with the alpha test, so one such draw takes at most 819 vertices
(682 with the test), fewer than the product path takes. The specular colour is
the shader's fifth input, `v4`, and moves the alpha test's values to `v5`.

**Checks.** `tests/test_d3d9_combiner.c` now runs every shader of its walk with
and without the specular colour (5054 shaders), and checks each shader's
declared inputs, which of them are flat, and that the alpha test reads the last
one. It also compares the pixel of the key chosen for each plain product (ten
colour products, each with the alpha operation disabled and with each of the ten
as alpha) and for five stages that sample nothing (115 cases). Under Wine all of
the walk's shaders compile with the shader compiler DLL, each also with the
alpha test, and the three pass-through vertex shaders (10111 programs, 0
failures). `tests/test_umd_d3d9_context.c` (HAL build) checks the submitted
packet and vertex bytes: off and on, with the alpha test, on a stage already on
the built path, on a textured product, without a diffuse colour, a short stride,
the refused declarations and a vertex without a specular colour. For a stage
left out, the alpha test, an `ADD` stage, two textured products and a disabled
stage it also compiles the expected key with the compiler DLL the driver loaded
and compares the bytes of the submitted pixel shader's image, and it runs a
table of stages with no texture bound, drawn or refused. Seventeen changes to
the header or the draw code each fail a check. The validator of the draw packet
(`src/draw.c`) is not run on this packet by either test.

**Not covered:** a guest run; the sum and its place in the pipeline against
Direct3D 9 or an independent implementation; points and lines with a specular
colour; an `X8R8G8B8` texture together with it.

## Unbound texture on stage 0 (card #242, first piece, 2026-12-01)

Three leftovers of the #172 v2 review. Offline only: nothing new is drawn by a
GPU, and nothing ran on a guest.

**A mock case with different colour and alpha sources.** `check_specular`
(`tests/test_umd_d3d9_context.c`) gained a textured draw whose colour is
`SELECTARG1` of the diffuse colour and whose alpha is `SELECTARG1` of the
texel, with the specular colour added. Every specular mock case before it gave
the two the same first argument, so passing the colour arguments as the alpha
ones in `add_specular` passed the test. The new case checks both the shader the
stage needs and that the comparison tells it from the one the swap would
build. With the swap injected in the lane checkout the run fails at exactly
this case; with the swap taken out again the run passes.

**Wording.** "samples nothing" now reads "a product that reads no texture" in
the `unchecked` comment and in the specular section above: a product that does
read a texture (with none bound) is drawn, not refused.

**Against an independent implementation.** `tests/test_d3d9_unbound_stage.cpp`
(built by `mk/tests/d3d9-unbound-stage-test.mk`) draws one quad per case and
prints the middle pixel; it judges nothing by itself. It ran on Wine 10.0
(Debian `10.0~repack-6`), the builtin `d3d9.dll` and `wined3d.dll` on Mesa
26.1.6's software OpenGL (`GL_RENDERER` "llvmpipe (LLVM 21.1.8, 256 bits)"), on
a private `Xvfb`, off any guest and off any GPU — the same reference as card
#185, with the same made-up adapter name "NVIDIA GeForce GTX 470"
(`nvd3dum.dll`) and `osvgpu-wddm-umd.dll` not loaded; the modules and renderer
are in the queue evidence. With diffuse `0x80402010`, specular `0xcc0a0b0c`,
`TFACTOR` `0x7f103050`, and a second factor `0x40fefdfc`:

- A control `SELECTARG1` of the diffuse colour draws `0x80402010`.
- `SELECTARG1` or `MODULATE` of a texture that is not bound draws `0x80402010`
  too. Stage 0 passes the diffuse colour on rather than sampling anything:
  stage 1 `MODULATE(CURRENT, DIFFUSE)` draws diffuse×diffuse (`0x80100401`), so
  stage 0's output was the diffuse colour.
- **Stage 1 runs.** With stage 1 `SELECTARG1` of `TFACTOR` the pixel is the
  factor (`0x80103050`); its alpha is the diffuse one because stage 1's alpha
  operation is disabled.
- The specular colour's red, green and blue are added to the stages' result
  (`0x804a2b1c`), and the sum is clamped: with stage 1's factor `0x40fefdfc`,
  each channel plus the specular colour's goes over 0xff, and the pixel is
  `0x80ffffff` (0xff for red, green and blue; the diffuse alpha, as in the
  plain factor case). Its alpha (`0xcc`) never takes part. With stage 1 on,
  the sum comes after it (`0x801a3b5c`). That is the place and the channels
  the driver's `add_specular` uses.
- A bound texture's texel comes through (`0xff304050`), so the probe is shown
  to see textures.

So the driver's rule — a stage that names a texture with none bound is left
out, the pixel is the diffuse colour (plus the specular one when it is added),
and stage 1 is ignored — matches wined3d only while stage 1 is disabled. With
stage 1 enabled, wined3d runs stage 1 (the factor's colour where the driver
draws the diffuse one). **wined3d is not Microsoft's Direct3D 9** (see "The
reference is Wine's own Direct3D 9" above), and Microsoft's Direct3D 9 was not
checked here: what it does with an unbound texture on stage 0 and an enabled
stage 1 stays open, as card #268 records. Running stage 1 is part of "more
texture stages"; it is filed as card #268. Nothing is changed here: such a
draw is still drawn, not refused.

## D3DTA_SPECULAR as a stage argument (card #268, one piece, 2026-12-01)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only: **no pixel of it has been drawn by a GPU or compared with
Direct3D 9, wined3d or another implementation.**

**Before.** A stage that read `D3DTA_SPECULAR` was not covered: with a texture bound the draw was refused.

**Change** (user-mode driver only). Such a stage is covered **where a texture is bound and the vertex declaration has one
second colour (`COLOR` index 1) of type `D3DCOLOR`**. The driver takes the argument to be that colour, interpolated like
the diffuse one, with the complement and alpha-replicate modifiers as for other sources. The shader reads it from `v4`,
which it now declares whether the colour is added (`D3DRS_SPECULARENABLE`, as card #172 does: after the stage), read by
the stage, or both; the add still depends on that render state alone. The vertex carries the colour in either case (80
bytes, 96 with the alpha test: at most 819 vertices a draw, 682 with the test). The stage need not sample: with colour
and alpha both from this argument the draw is submitted without the texture.

**What does not change, by the code.** A draw whose stage does not read the argument builds the same key, vertex and
packet as before. With a texture bound, a stage that did read it was refused, so no draw that was accepted before now
differs. With **no** texture bound the stage still counted as not covered, so the diffuse colour was drawn as before
(and a draw that adds the specular colour was refused as before; card #292, last section, changes this with stage 1
off). Still refused with a texture bound: stage 1 enabled, a
vertex without a second colour (what Direct3D 9 would give the argument then was not looked at), a second colour of
another type, and `D3DTA_TEMP` and the stage constant.

**Checks.** `tests/test_d3d9_combiner.c` walks five argument sources where it walked four: 6294 shaders run against the
formulas it writes out again (5054 before), also checking each shader's declared inputs, which are flat, and that the
alpha test reads the last one. Under Wine it compiles them with the shader compiler DLL, each also with the alpha test,
with the pass-through vertex shaders: 12591 programs, 0 failures. `tests/test_umd_d3d9_context.c` (HAL build) checks the
submitted packet, the vertex bytes and the pixel shader's image against the expected key: read with the add off and on,
with the alpha test, read by the alpha operation alone, without a sample, a stride that ends inside the colour, the three
refusals with the add off and on, and the unchanged draw with no texture bound. Eleven changed copies of the header and
the draw code each fail a test: the argument never allowed, allowed without a texture, and allowed without a second
colour; the vertex ignoring that the stage reads it; the colour added whenever the vertex carries it; the driver's
attribute count, the alpha test's register, the input count and the interpolation each following the add alone; the
argument read from the diffuse register; and the plain builder covering it by default. The draw-packet validator
(`src/draw.c`) is not run on these packets by either test.

**Not covered:** a guest run; any comparison with Direct3D 9 or another implementation; the argument with no texture
bound; points and lines; the other items of card #268.

## D3DTA_SPECULAR with no texture bound (card #292, one piece, 2026-12-01)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only: **no pixel of it has been drawn by a GPU.**

**Before.** With no texture bound, a stage that read `D3DTA_SPECULAR` counted as not covered, so the draw succeeded and
showed the diffuse colour, whatever the stage said.

**Change** (user-mode driver only, `specular_argument_allowed`). With no texture bound the argument is now admitted
**where stage 1 is disabled** (and, as with a texture, the vertex declaration has one `D3DCOLOR` second colour). A
stage that reads it and no texture is then run by the combiner, **within the limits below**, and
`D3DRS_SPECULARENABLE` adds the colour after it as usual (such a draw with the add on was refused before).

**Limits, and where the diffuse colour is still drawn.** The combiner's vertex is 80 bytes (96 with an alpha test), so
one draw holds 819 (682) vertices, and nothing splits a draw. The plain diffuse draw, 32 (48) bytes a vertex, holds
2048 (1365). With the add off these draws succeeded before as plain diffuse ones, so **where the combiner cannot make
one, it is still drawn that way**:

- more than 819 (682) vertices: a triangle list of 822 to 2046 (684 to 1365) vertices;
- a vertex that does not hold the second colour (it ends past the stride, or past the vertex buffer).

**Such a draw shows the diffuse colour, not what its stage says, so what it shows depends on its vertex count.** Past
2048 (1365) vertices it is refused, as before. The first hand-in of this card had no such rule: it refused these draws
from 822 (684) vertices on, and returned `E_INVALIDARG` for the layout; its review measured both. Splitting a draw
would remove the rule and is not done (card #308; its first piece, the next section, does it). There is no such rule where the draw was refused before: with the
add on, more than 819 (682) vertices are refused, and a second colour past the stride is `E_INVALIDARG`. A bound
texture that the stage does not sample has taken the combiner since #268, with the same limit and no plain draw.

**Vertices without a diffuse colour.** Untextured, the draws this card newly covers were refused before for such a
vertex (a combiner stage that did not need the second colour already drew them, with white). Where the combiner now draws one (the
stage reads the second colour, or the side effect below with the add on) **it is given white for the diffuse colour**,
so a stage that reads the diffuse colour reads white, and so does a stage that is left out. There is no plain draw for
such a vertex: past 819 (682) vertices it is refused.

**Kept as before:** with stage 1 enabled and no texture, the diffuse colour is drawn (admitting the argument there
would have turned a successful draw into a refused one, since the driver does not run stage 1); without a second
colour, the same.

**Side effect.** A stage that reads the argument and also the missing texture is left out as before. It now counts as
looked at, as other covered stages that read a missing texture do, so a draw with the add on, refused before, is drawn:
the diffuse colour and alpha, plus the second colour. **In wined3d the alpha differs** (below): wherever stage 0's
alpha operation gives something other than the diffuse alpha, these newly drawn pixels have another alpha there.

**What wined3d drew** (another implementation, which is not Microsoft's Direct3D 9; **no pixel of our driver was
drawn**). A throwaway probe (the card's evidence) drew untextured quads with Wine's own `d3d9.dll` and `wined3d.dll`
over Mesa's llvmpipe (LLVM 21.1.8) on Xvfb. Wine reports the adapter as a GeForce GTX 470, which names no hardware
here.

- `SELECTARG1 SPECULAR`, the same with the specular add, and `MODULATE DIFFUSE SPECULAR` (alpha `SELECTARG1 SPECULAR`
  in all three) gave the fixed-function values within 1.
- With the colour operation `MODULATE TEXTURE SPECULAR` and no texture, wined3d's colour was the diffuse one (plus the
  second colour with the add on), **and it still ran the alpha operation**: `SELECTARG1 SPECULAR` and `TFACTOR` gave
  those alphas with the add off and on; `CURRENT` (the diffuse colour at stage 0), with the add on, gave the diffuse
  alpha. Only this one colour operation was tried.
- With stage 1 on, it ran both stages.

So two cases the driver draws as plain diffuse differ in wined3d. **Microsoft's Direct3D 9 was not checked.**

**Checks.** `tests/test_umd_d3d9_context.c` (HAL build), with no texture bound: the submitted packet, vertex bytes and
pixel shader image for the second colour alone (add off and on) and for its product with the diffuse colour; the plain
diffuse draw for a stage that also reads the texture, for stage 1 on and for a vertex without a second colour. **Both
sides of each limit:** 819, 822, 2046 and 2049 vertices, and 681, 684, 1365 and 1368 with an alpha test (stride,
attribute count, vertex count, the colour carried); 819 and 822 with the add on and with a texture bound (refused, no
plain draw); a stride that holds the diffuse colour and not the second one (add off, add on, texture bound) and one
that holds neither; a vertex with no diffuse colour (drawn with white at 3 vertices, refused at 822). The case of a
vertex buffer that ends inside the last second colour is the same function and has no case of its own. With a texture
bound, `D3DTA_TEMP` and `D3DTA_CONSTANT` are refused (the gap #268's review named). Eleven changed copies of the draw
code each fail the test: the old admission rule, no stage-1 condition, no second-colour condition, the highest admitted
argument raised to `TEMP` or to `CONSTANT`, no plain-draw rule, that rule for any draw that samples nothing, that rule
with the add on, no vertex-count part, the count bound one too low, and no stride part. The rest of #292 is card #308.

## Untextured specular argument: large draws are drawn in parts (card #308, one piece, 2026-12-01)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only: **no pixel of it has been drawn by a GPU.**

**Before** (the section above): past 819 vertices (682 with an alpha test) such a draw showed the plain diffuse colour,
up to 2048 (1365), whatever its stage said.

**Change** (user-mode driver only). A combiner draw that reads the second colour with no texture bound, with the add off,
and with more vertices than one draw holds, is submitted as **several combiner draws, in order** (`draw_parts`). Each
part is a window of the vertices as they are submitted (a fan is already a list there) and goes through the whole
ordinary draw path:

| primitive type | a part ends | the next part starts |
| --- | --- | --- |
| point list | at the capacity | after it |
| line list | on an even count | after it |
| triangle list, fan | on a multiple of three | after it |
| line strip | at the capacity | 1 vertex back |
| triangle strip | on an even count | 2 vertices back, so at an even vertex: each triangle keeps its winding |

**What changes for an application, by the code:**

- those draws now show what their stage says, up to the 2048 vertices any draw may have;
- with an alpha test, 1366 to 2048 vertices were refused and are now drawn (triangle lists and fans: 1368 to 2046);
- a vertex without a diffuse colour was refused past one draw and is now drawn, with white for the diffuse colour.

**Unchanged:** a vertex that does not hold the second colour is still drawn as the plain diffuse colour, in one draw of
up to 2048 (1365) vertices. With the specular add on, or a texture bound, more vertices than one draw holds are still
refused (until card #356, the last section). Past 2048 vertices every draw is refused.

**Costs and limits, by the code, none measured:** each part is its own submission. Locking the one vertex buffer waits
for the part before it. With a depth or stencil test each part copies its rectangle into the tiled target first. A
counted draw takes one occlusion report per part. **If a part fails, the call fails with the parts before it already
submitted.**

**Checks** (`tests/test_umd_d3d9_context.c`, HAL build). The test now keeps every submitted draw's vertices, each tagged
with its number in both colours. From each part it rebuilds the primitives, a triangle strip's alternate triangles
swapped, and compares them in order with those of the whole draw: all six primitive types, both sides of the first
split for points, line lists, line strips, triangle strips and fans, three parts for each type, a strip at the alpha
test's capacity, a strip and a fan through an index list, a part that fails (no later part is submitted), and a counted
draw with depth in three parts (three reports, three copies, the query's sum). The limit table of the section above is
rewritten for parts. The new test fails with the base's draw code, and with each of eight copies of the new code: strip
parts or line-strip parts sharing no vertex; a strip, line-list or triangle-list part ending anywhere; the window
ignored; a failed part not ending the draw; every combiner draw split. **The shared check is of the packets only:**
`src/draw.c`'s validator is not run on them, and no GPU drew them.

**Not covered:** a guest run; any comparison with Direct3D 9 or wined3d; speed; the other items of card #308.

## The D3D9 replay now runs the draw-packet validator (card #328, one piece, 2026-12-01)

The sections above say that `src/draw.c`'s validator is not run on their packets. `tests/test_umd_d3d9_context.c` now
runs it, with the HAL switch on, on every draw packet its replay submits. Only the test and its Makefile rule changed.

The miniport calls `osvgpu_draw_validate` for an untextured draw (`osvgpu_wddm_render_draw`) and
`osvgpu_textured_draw_validate` for a textured one (`osvgpu_wddm_render_textured_private`). The replay calls the same
two functions as follows.

- Each allocation's record is built from the description the driver passed to `pfnAllocateCb`: size, flags, width,
  height, pitch and format. The miniport stores that description and adds the GPU address; the test makes up the
  addresses, 16 MiB apart.
- For a counted draw it takes the packet inside, and the list without the report allocation at its end.
- For a draw with a tiled backing it first clears `OSVGPU_DRAW_BATCHED_BACKING` and drops the backing at the end of the
  list, as both miniport paths do.
- The test rule now compiles `src/draw.c` with the miniport's switch list (`SYS_FEATURE_SWITCHES`).

All 12,423 packets were accepted: 28 textured, 6 with a tiled backing. Most are repeats, from the loop that fills the
report ring: only 47 packets differ in their bytes, 14 of them textured (measured once with a temporary hash in the
test, not part of it). These counts are from the handed-in tree `f32168da`; with #330 merged as well, the replay
accepts 12,444 packets, 49 textured, 6 with a tiled backing. (The test pins these counts since card #346: last section.)

Four changes to what the driver sends were each tried; all of them compiled:

| Change | Result |
| --- | --- |
| the depth path keeps the linear pitch for its tiled target | only the new check fails (reason 3, six packets) |
| no pixel shader registers, in every packet | only the new check fails (reason 4, all packets) |
| no pixel shader registers, in textured packets only | only the new check fails (reason 4, the 28 textured ones) |
| a second sampler, all zero, named by textured packets | the mip-filter test's own binding check fails first; the new check also reports reason 11 |

"Only the new check fails" means that the replay reached its last check with every earlier one passed. A fifth change, an
attribute moved past the vertex, was already caught by the specular test and never reached the new check, so it shows
nothing about it.

Not covered: the checks the miniport makes around the validator (allocation objects, write access, the tiled backing and
the report allocation), the encoder that turns a packet into GPU commands, and any GPU or guest. The second lane test,
`tests/test_d3d9_textured_draw.cpp`, runs against the Windows runtime and does not see packets.

## The packet counts are pinned (card #346, one piece, 2026-12-01)

#328's review found that the final check pinned no counts: with the counted draws left unchecked, the replay still
passed. It now requires exactly 12,444 checked packets, 49 of them textured, 6 with a tiled backing, and no refusal.
The line with the counts is printed before the check, so a failing run shows them. **A change that adds or removes a
draw in these tests has to update the three numbers.** The numbers cover every draw packet submitted through
the replay's `draw_render` callback.

Controls, each one change to the test on a copy of the tree, run with the check before and after this change (UMD sweep
build, D3D9 HAL on, under Wine; judged by the last line the run printed as well as its exit status):

| Change | Counts printed (checked / textured / backed) | Old check | New check |
| --- | --- | --- | --- |
| none | 12,444 / 49 / 6 | | passes |
| counted draws not checked | 150 / 48 / 2 | passes | fails |
| the first packet sent outside a counted draw not checked | 12,443 / 49 / 6 | passes | fails |
| textured packets sent outside a counted draw not checked | 12,396 / 1 / 4 | passes | fails |
| only one textured packet counted | 12,444 / 1 / 6 | passes | fails |
| the first tiled backing not counted | 12,444 / 49 / 5 | passes | fails |

Test only; no driver source changed. Nothing ran on a GPU or guest.

**Since card #345:** its cases submit 20 more packets, all textured (21 draws of converted chains and one after the new
refused bias, less the two of the refusal case it replaces). The pin is 12,464 packets, 69 textured, 6 with a tiled
backing.

## Every draw past one draw's capacity is drawn in parts (card #356, one piece, 2026-12-01)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only: **no pixel of it has been drawn by a GPU.**

**Before.** Only #308's case, the untextured stage that reads the second colour with the add off, was split. Any other
draw with more vertices than the 64 KiB vertex buffer holds was refused. A vertex is 48 bytes for the textured product
draw and for the untextured alpha test, 64 for the textured product with the alpha test and for a combiner, 80 for a
combiner with the alpha test or with the second colour, and 96 with both: at most 1365, 1024, 819 and 682 vertices.

**Change** (user-mode driver only). `draw_window` now gives every such draw to `draw_parts` (#308's table above), not
that case alone. This takes in the textured product draw and the untextured alpha test, which the card's item, "other
combiner draws", may not have meant: the same code path decides them. Which states, textures and topologies a draw
takes is unchanged, and so is the limit of 2048 vertices.

**What follows, by the code:** each part is checked and submitted as an ordinary draw. Before the first part, every
vertex of the whole draw is checked against the stream. With a mip filter, each part first makes the chain's
block-linear copy again (one copy per level). The other costs and the partial failure are those of #308's section.

**Checks** (`tests/test_umd_d3d9_context.c`, HAL build). Nineteen cases over the vertex sizes above (a size that fits
one draw among them): the textured product and a combiner (`ADD` of texture and diffuse), with and without the alpha
test and the specular add, and with no texture the add (points, line lists, line strips and a triangle list) and the
alpha test; triangle lists, strips and fans, some indexed backwards. For each, #308's rebuilding of the primitives
from the parts, the number of parts and the stride; the second colour beside the diffuse one where the vertex carries
it; with a texture, every part samples it and each vertex keeps its coordinate. Also: 2049 vertices stay refused; an
indexed draw whose last vertex alone lies before the stream is refused with nothing submitted; a part that fails ends
the draw; a counted draw with depth in three parts (three reports, three copies, the query's sum); and a mip-filtered
draw in two parts, each after its own four level copies. Earlier cases that expected a refusal past one draw now expect
parts. The mock's own allocations went from 32 to 56: these cases' programs filled the 32.

**The packet pin** (#346): 59 more packets, 39 of them textured and 3 with a tiled backing. It is now 12,523 packets,
108 textured, 9 with a tiled backing.

**Not covered:** a GPU or guest; any comparison with Direct3D 9; speed; whether parts of a blended draw give the pixels
of one draw (they are submitted in order). X8R8G8B8, widened and block-compressed textures were not in the split
cases, and the textured draws stay triangles only.
