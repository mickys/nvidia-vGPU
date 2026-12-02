# D3D9: one fixed-function texture stage (card #20, first slice, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before. This is the first piece of the
fixed-function pipeline; there are still no shader model 2/3 shaders, no
transforms and no lighting.

## What draws now

Pre-transformed vertices (`XYZRHW`) with one `FLOAT2` texture coordinate, with
or without a diffuse colour, sampling one texture at stage 0:

- level 0 of a video-memory A8R8G8B8 or X8R8G8B8 texture. The X byte is not
  read: the alpha of an X8R8G8B8 texel is one;
- `MODULATE`, `SELECTARG1` and `SELECTARG2` for colour and alpha, with the
  texture, diffuse and current arguments, each at most once; a disabled alpha
  operation keeps the diffuse alpha;
- point and linear minification and magnification;
- wrap, mirror and clamp addressing;
- with the blending and depth test the untextured draws have.

Refused (`D3DERR_NOTAVAILABLE`): other operations or argument modifiers, an
enabled stage 1, another coordinate set or a texture transform, anisotropic
filtering, border and mirror-once addressing, an sRGB read, a mip filter on a
chain (and, since card #217, `D3DSAMP_MAXMIPLEVEL` above 0 on a chain; card
#246 draws it where the miniport takes level views, below), a system-memory
texture and sampling the render target.

The draw is the miniport's existing textured packet with the linear texture
bound to pixel-shader slot 0; the miniport is unchanged. One pair of Shader
Model 4 shaders covers every supported combiner: each channel takes the texel or
one, times the vertex colour, which the driver sets to white where the diffuse
colour is left out. A textured vertex is 48 bytes in the driver's buffer, so one
draw takes at most 1365 of them (a larger draw is drawn in parts since card #356:
`d3d9-combiners-20261130.md`).

The caps add one blend stage, one simultaneous texture, those four operations,
those filters and address modes. `d3d9.dll` still gave a HAL device.

## Three gaps the native run found

None of them is about textures:

- **`pfnSetStreamSourceUm` was null.** `DrawPrimitiveUP` called address 0 in
  `d3d9.dll` (access violation, slot `+0x38` of the device table, read in cdb).
- **`pfnDrawPrimitive` was null too** (slot `+0x50`). The runtime used it after
  `pfnSetStreamSourceUm`.
- **Triangle fans were refused.** The test draws two-triangle strips; the driver
  was given fans of one and of three triangles, and the application got
  `E_FAIL`. I take the fans to be the runtime clipping a quad that reaches half a
  pixel past the target; that is not shown. Fans are now submitted as lists.

The device table on `main` before this change set neither of those two slots, so
`DrawPrimitiveUP` would call address 0 there too; `main` itself was not run.
`pfnSetIndicesUm` and the older `pfnDrawIndexedPrimitive` are still null.
`DrawIndexedPrimitiveUP` was not tried then. Card #101 ran it later: it draws
correctly without either slot (`d3d9-app-calls-20261130.md`).

## Check

`tests/test_d3d9_textured_draw.cpp` (`make d3d9-textured-draw-test`) reads the
whole 64x64 target back after each of 17 cases and compares every pixel: the
texture alone, the stage operations, X8R8G8B8 alpha, point wrap, mirror and
clamp, linear magnification, a vertex without a diffuse colour, alpha blending,
two textured quads with a depth test, a second `UpdateTexture`, a managed
texture, and a draw with the texture removed. All draws use `DrawPrimitiveUP`.
Point cases that only copy or select are compared exactly; the products and the
blend allow 1 per channel and the linear case 2 (largest seen: 1).

`--warp-reference` runs the same cases on adapter 0, to check the expected
values against another implementation.

Run natively on slot c04 on the miniport of signed trial 2026.11.29.5508 with
the final user-mode driver swapped into its driver store: 17/17 on our adapter,
and 17/17 on adapter 0. In the same session `test_d3d9_surface_ops` passed, and
`osvgpu-api-probe` `d3d9-draw`, `d3d9-indexed`, `d3d9-blend` and `d3d9-depth`
passed, which draw from vertex buffers.

Offline, `test_umd_d3d9_context` covers which stage states sample or are
refused, the user-memory stream, the older draw entry and the bounds of a fan,
all with draws that are clipped away. It has no shader compiler, so it does not
check the textured packet.

## Not shown

Textures of other sizes than 64x64 and 8x8, non-square or non-power-of-two
ones, linear minification, perspective correction (every vertex has `rhw` 1),
drawing from a vertex buffer with a texture, sampling a render target that was
drawn into, a textured window that is presented, an application other than the
tests, and speed.

## `D3DSAMP_MAXMIPLEVEL` on a chain was refused (card #217, 2026-11-30; superseded by #246 below)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, offline only. On a guest, a draw from a
mip chain with no mip filter and `D3DSAMP_MAXMIPLEVEL` 1 to 6 returned `S_OK`
and showed level 0 (`d3d9-surface-ops-20261130.md`): the HAL binds level 0 and
did not read the state. #217 made such a draw refused (`D3DERR_NOTAVAILABLE`), as
a mip filter on a chain already was. A texture of one level takes any value, a
chain with `MAXMIPLEVEL` 0 draws as before, and a stage that samples nothing is
not affected.

`tests/test_umd_d3d9_context.c` (HAL build) checks a three-level chain with
`MAXMIPLEVEL` 0 to 3, the same stage disabled, a point mip filter (that refusal
had no offline check before) and a one-level texture with `MAXMIPLEVEL` 3.

**Not shown:** that `d3d9.dll` hands the state to the driver as
`D3DDDITSS_MAXMIPLEVEL` has not been seen on a guest with this change, nor what
the application then gets (the mip filter refusal reached it as `E_FAIL`). A
managed texture's `SetLOD` was not looked at. **When #217 merged, lower levels could not
be sampled:** the levels of a chain share one allocation, each at its own offset,
and the textured draw packet could not name an offset. #246 (next section) now
draws one level named by `MAXMIPLEVEL` with no mip filter; a mip filter is
still refused.

## `D3DSAMP_MAXMIPLEVEL` draws a level (card #246, first piece, 2026-12-01)

Behind `OSVGPU_INTERNAL_D3D9_HAL=1`, in the user-mode driver and in the
miniport. **Offline only: no smaller level has been drawn on a GPU.**

With no mip filter, a draw from a chain with `D3DSAMP_MAXMIPLEVEL` L above 0 now
samples level L alone, with the minify and magnify filters and addressing as
set. It needs the miniport's feature bit
`OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_VIEW`; without it the draw is refused as
before. L at or above the chain's number of levels is refused (what Direct3D 9
does there was not checked). **A mip filter on a chain is still refused**, so
minification still cannot pick a smaller level.

**The packet.** The textured draw's view of slot 0 is
`{OSVGPU_TEXTURE_LINEAR_LEVEL_VIEW, L, 1}`: a level number and no address,
offset or size. The miniport works the level's place out from its own record of
the allocation (`osvgpu_linear_level_make`, `texture.h`: levels follow each
other from the start, each half the one before, rows rounded up to 256 bytes)
and builds a pitch-linear header for that level. It takes the view only for a
linear B8G8R8A8 allocation whose level-0 pitch is the chain's, for a level the
width and height allow that lies inside the allocation, in the pixel stage, and
not for the draw's target. It does not know how many levels the chain was made
with: a level the sides allow that falls in the allocation's padding would be
sampled, from the caller's own memory. The user-mode driver names a level only
below the chain's count, and only where that same function gives the offset,
size and pitch it laid the level out with.

**Default builds are unchanged in what they accept:** a miniport built without
the switch does not set the bit and refuses a textured draw with such a view
(`STATUS_NOT_SUPPORTED`). The check is in the textured `Render`, the one
miniport path that takes views from a packet today. The shared validator in
`texture.h` knows the view in every build; a later path that takes texture
views from a packet (draw batching, card #146) needs the same gate.

**Offline checks.** `test_draw` (`make test`): the 65x9 chain's seven places
written out by hand, the headers, the refusals and the stage and target rules.
`test_wddm_c6_callbacks`: the miniport's whole textured `Render`, with the switch
(levels 1 to 6, and refusals) and without it (every level view refused, the
level-0 view of the same chain drawn). `test_umd_d3d9_context` (UMD sweep, HAL
build), on an adapter with the bit: levels 1 to 3 of a four-level chain leave as
views that the miniport's function accepts for the driver's own allocation, 4
and above and any mip filter are refused, and a one-level texture ignores the
state; on the adapter without the bit every smaller level stays refused.

**Not shown by #246** (the guest check is the next section, card #273): any of it on a guest or GPU: that the hardware samples these
headers as expected, that `d3d9.dll` passes `D3DSAMP_MAXMIPLEVEL` through, and
what the application gets. Dynamic, widened and block-compressed chains use the
same layout and were not drawn in a test with a level above 0. A managed
texture's `SetLOD` was not looked at. Mip filtering needs a layout the hardware
can filter across and is not started.

## `D3DSAMP_MAXMIPLEVEL` levels on a guest (card #273, first piece, 2026-12-01)

No driver change; a new guest probe, `tests/test_d3d9_max_mip_level.cpp` (`make d3d9-max-mip-level-test`). Every texel
of every level says its level (red) and its place (green, blue). With no mip filter and a texture-only stage, one quad
is drawn per case and the whole 64x64 target compared with computed values: point samples exactly, linear within 2; a
point sample within 1/64 texel of an edge is not compared (at most 252 of 4096 pixels in a case).

**Run.** c02, base b0004, round r0009: reset, release driver 6000, signed trial 2026.11.30.6240
(`OSVGPU_INTERNAL_D3D9_HAL=1` for the whole package, the tree's only other change being the probe), one cold boot after
the install, as the signed-in user. **All 50 judged cases right on the vGPU:**

- 65x9 and 64x16 `A8R8G8B8` chains of 7 levels, default pool, filled by `UpdateTexture` of the whole chain: each level
  0 to 6 (point, clamp), levels 0, 1, 2 and 6 with wrap, mirror and clamp coordinates from -0.5 to 1.5, and levels 0,
  1 and 3 with linear filtering (largest difference 1);
- a managed 65x9 chain at levels 0, 3 and 5, and under `SetLOD(2)` with `MAXMIPLEVEL` 0, which showed level 2;
- so `d3d9.dll` hands `D3DSAMP_MAXMIPLEVEL` to the driver and the hardware samples the miniport's level headers as
  computed. This is concluded from the pictures: the driver has no other way to sample a smaller level; no DDI trace
  was taken.

**The refused states** (#217's open question): `MAXMIPLEVEL` 7 and a point mip filter each make `DrawPrimitiveUP`
return `E_FAIL` (`0x80004005`) to the program, and a draw after each is right.

**No reference ran on the guest.** Adapter 0 loads our driver (`--adapter0` says so and stops), and
`Direct3DCreate9On12` over a Direct3D 12 WARP device (`--warp-on12`) gave a device on our driver with `d3d9on12.dll`
not loaded, so it stops too. **This is not a comparison with WARP.** The computed values were also checked against
Wine's `d3d9` (wined3d on Xvfb), for part of the cases: every level 0 case is right there with no difference (point,
wrap, mirror, clamp, linear), and so is the `SetLOD(2)` case, which shows level 2. wined3d showed level 0 for the
`MAXMIPLEVEL` cases above level 0, with no mip filter: its 37 failures. The red channel alone differs by 36 between
neighbouring levels, so a wrong level cannot pass.

**Health.** Code 0, no minidump, bugcheck, application error or display or TDR event, searched before and after the
runs. The first start after the reset went off during boot and was started again. A thread read the host's journal
every 2 s during the scripts; `journalctl -k` over 15:37:38 to 15:41:16 (28 kernel lines) has no `NVRM: Xid`, and the
same search over 2026-11-30 16:25 to 16:26 finds that day's Xid 31. c01 was running when the slot was taken. No memory
pressure.

**Not shown:** dynamic, widened and block-compressed chains with a level above 0; a default-pool chain rewritten after
a draw; larger-chain `UpdateTexture` (#236); how `SetLOD` reached the driver; sizes over 65. Mip filtering is still
refused: card #296.

## The miniport copies from a smaller level of a D3D9 chain (card #296, first piece, 2026-12-01)

**Offline only; the new copy has not run on a GPU, no user-mode code sends it, and a mip filter is still refused.**

Filtering across levels needs a layout the hardware can filter across; this piece is for a block-linear copy of the
chain (the D3D10/11 layout). The miniport's level copy,
`COPY_COLOR_LEVEL`, took its source as a whole linear surface, so it could not read level L of a Direct3D 9 chain,
which lies at an offset inside the chain's one allocation.

**Change** (miniport, behind `OSVGPU_INTERNAL_D3D9_HAL=1`). A new, longer form of the packet,
`osvgpu_wddm_level_source_copy`, is the level copy plus `source_level` (1 or more); the source rectangle is in that
level's texels. The caller names no offset: `osvgpu_wddm_linear_level_source` works the level's place and size out
from the miniport's own record of the allocation with `osvgpu_linear_level_make`, as #246's textured level view
does. It takes the source only if it is linear B8G8R8A8 (not a primary or standard allocation), its pitch is the
chain's level-0 pitch, and the whole level lies inside the allocation; the 2D encoder then bounds the rectangle by the
level's size. As for the view, it does not know how many levels the chain was made with: a level the sides allow that
falls in padding would be read, from the caller's own memory. The destination rules are the level copy's. The miniport
reports `OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE` in these builds.

**Default builds are unchanged:** the code is compiled out, the default miniport differs from the base's only in the PE time stamp (one byte), and the
longer packet is refused.

**Offline.** `test-wddm-c6-callbacks`, the miniport's whole `Render`: with the switch, source levels 1 to 4 of a
1280x800 chain give the words of a copy from surfaces at places written out in the test (the allocation ends with
level 4); thirteen bad requests are refused (level 0, 5, 31 and 0xffffffff, one byte short, another pitch, an RGBA8
chain, a primary, a standard allocation, a rectangle past the level's width, the short size field, the other
operation and an allocation that ends before the level starts). Without the switch the longer packet is refused. Nine changed copies of the miniport each fail the replay
with the switch. The rest of #296 is card #312.

## The Direct3D 9 driver takes a mip filter on a chain (card #312, first piece, 2026-12-01)

**Offline only: no GPU, guest or Windows runtime has run this.** Behind `OSVGPU_INTERNAL_D3D9_HAL=1`.

**Change** (user-mode driver). A draw with `D3DSAMP_MIPFILTER` point or linear on an `A8R8G8B8` or `X8R8G8B8` chain
was refused. It is now submitted when the miniport reports both `OSVGPU_UMD_FEATURE3_COLOR_LEVEL_COPY` and
`OSVGPU_UMD_FEATURE3_LINEAR_LEVEL_SOURCE`. The driver gives the chain a block-linear BGRA8 copy with as many levels
(`prepare_tiled_target`, in the resource's `tiled` allocation, which a chain does not otherwise use: a chain cannot
be a render target). Before each such draw it fills the copy, one submitted copy per level: level 0 with the level
copy, whose source is the whole linear surface at the allocation's start, and each smaller level with
`osvgpu_wddm_level_source_copy` (#296). The draw reads the copy, through a sampler with `mip_filter` 1 or 2,
`min_lod` 0, `max_lod` 4095, no bias and the plain view of all its levels.

**Why it copies every time:** whatever has written the linear chain by then (a lock, `UpdateTexture` and the other
copies) is what the draw's copy is made from, without the driver having to mark each of those paths. The cost is a
copy of the whole chain before every mip-filtered draw; it has not been measured.

**Still refused** with a mip filter (the first two until card #330, next section): `D3DSAMP_MAXMIPLEVEL` other than
0, `D3DSAMP_MIPMAPLODBIAS` other than 0, other
mip filters, and chains of widened or block-compressed formats (those until card #345, the last section). With
either feature missing, every mip filter on a chain is refused as before. A texture of one level draws as before.

**The level-0 source, which #296 left unchecked:** `test-wddm-c6-callbacks`, in both builds, gives the miniport's
`Render` a level copy into level 0 of a block-linear chain whose source is a linear 1280x800 allocation that also
holds levels 1 to 4. It is accepted, with the words of a copy from level 0's size and pitch at the allocation's
start.

**Offline.** `test_umd_d3d9_context`, HAL build, mock callbacks, on a 65x9 chain of four levels: the four copy
packets and their two allocations, before the draw; the same four again before a second draw, into the same
allocation; the draw's list, with and without a depth buffer, naming the copy and not the chain; the sampler; the
copy's description under the shared layout rule, and the draw's texture table under `osvgpu_textures_validate`, which
the miniport also runs (with made-up addresses for the other allocations); a failing second copy (its status is the
draw's, and neither a third copy nor a draw follows); the refusals above, and each missing feature alone; the copy
released with its chain.

**Not shown:** any pixel. Whether the hardware picks the level Direct3D 9 would, and whether a draw reads what the
copies before it have just written, need a guest. `MAXMIPLEVEL` and the LOD bias with a mip filter, `SetLOD`, and
dynamic, widened and block-compressed chains above level 0 are not done (a dynamic `A8R8G8B8` chain does take a mip
filter; covered by a test since card #345).

## `MAXMIPLEVEL` and the LOD bias with a mip filter (card #330, one piece, 2026-12-01)

**Offline only: no GPU, guest or Windows runtime has run this.** Behind `OSVGPU_INTERNAL_D3D9_HAL=1`.

**Change** (user-mode driver). With a mip filter on a chain, the two sampler states #312 refused now go into the
draw's sampler. `D3DSAMP_MAXMIPLEVEL`, the largest level that may be sampled, is its `min_lod` (the level times 256);
a level the chain does not have is refused, as it is without a mip filter. `D3DSAMP_MIPMAPLODBIAS`, a float in the
state's bits, is its `lod_bias` in 256ths, rounded half away from zero as the Direct3D 10/11 path rounds
`MipLODBias`. A bias outside -16 to 15.99609375, which the packet cannot hold, is refused, a NaN or an infinity among
them; what Direct3D 9 does with one was not looked into. The block-linear copy is still the whole chain, read through
the plain view. Without a mip filter nothing changed: `MAXMIPLEVEL` names the one level through the linear level view
and the bias is left out. A texture of one level takes neither. The miniport is unchanged: its shared sampler rules
already take these ranges.

**Offline.** `test_umd_d3d9_context`, HAL build: twelve pairs of the two states (levels 0 to 3; biases up to both
ends of the range, minus zero, and half and quarter steps of 1/256), each with the four copies, the two sampler
fields, the hardware sampler words that `osvgpu_sampler_header_borders` makes of them and the draw's table under
`osvgpu_textures_validate`; ten refused values (levels 4, 16, 0x01000000 and 0xffffffff; biases 16, a step below
-16, a NaN, both infinities and the largest float) and an anisotropic mip filter, with nothing copied or drawn;
both states without a mip filter and on a one-level texture.

**Not shown:** any pixel. Whether the hardware's smallest LOD and bias pick the levels Direct3D 9 would, and which of
the minify and magnify filters it then uses near the clamp, need a guest. By the code, the Direct3D 9 caps this driver
reports name no mip filter in `TextureFilterCaps` (`D3DPTFILTERCAPS_MIPFPOINT`, `MIPFLINEAR`) and do not set
`D3DPRASTERCAPS_MIPMAPLODBIAS` (`osvgpu_umd_d3d9.c`), so an application that reads the caps first would not ask for
either; not changed here. `SetLOD`, widened and block-compressed chains with a mip filter, and copying only after a
write are not done.

## Widened and DXT chains with a mip filter (card #345, one piece, 2026-12-01)

**Offline only: no GPU, guest or Windows runtime has run this.** Behind `OSVGPU_INTERNAL_D3D9_HAL=1`.

**Change** (user-mode driver). A point or linear mip filter is now also taken on a chain of `L8`, `A8`, `R5G6B5`,
`A1R5G5B5`, `X1R5G5B5`, `A4R4G4B4`, `A8L8`, `DXT1`, `DXT3` or `DXT5`. The format test in the mip filter rule is gone.
The copies need nothing new: such a video texture is allocated as B8G8R8A8, with its levels where an `A8R8G8B8`
chain has them, and `UpdateTexture`'s copy and a dynamic level's unlock each convert a level into it as they write it
(other writers of these textures were not looked at for this card). The level copies and the draw are those of an
`A8R8G8B8` chain. What a stage may sample is otherwise unchanged, as are the rules for `MAXMIPLEVEL`, the LOD bias and
where the levels lie. The miniport is unchanged.

**Also** (a test gap from #330's review): a bias with the bits `0x417fffff`, below 16 but rounding to 4096 in 256ths,
is now among the refused values.

**Offline.** `test_umd_d3d9_context`, HAL build, mock callbacks, 65x9 chains of four levels, each level filled with
one texel or block of its own. Ten chains, one per format above, filled by `UpdateTexture`'s copy from a system memory
chain; eleven dynamic chains, the same ten and `A8R8G8B8`, filled level by level through lock and unlock. For each: every
texel of every level, at the offset and pitch `osvgpu_linear_level_make` gives (the rule the miniport's level copy
uses), is the level's texel as B8G8R8A8, before and after the draw (expected values worked out in the test, not with the
driver's conversion); the chain's allocation is B8G8R8A8; a linear mip filter then draws once after four level copies,
from the block-linear copy. The mock runs the miniport's shared draw packet check on the draw.

**Not shown:** any pixel, and so also not that the hardware samples the copy of such a chain as Direct3D 9 would.
Each level holds one value, so a texel written to the wrong place within its level would not be seen by these cases.
(Since card #358 each texel or block has its position's value: the next section.)
The caps still name no mip filter (the section above): not changed here. `SetLOD`, copying only after a write, and the
guest check are not done. The cost of the copies before each draw is not measured.

## Converted chain texels now depend on their position (card #358, one case, 2026-12-01)

**Test only; the driver is unchanged.** Offline: no GPU, guest or Windows runtime. In #345's converted-chain cases of
`test_umd_d3d9_context` each texel now has a value of its own position: neighbours in a row and in a column differ,
for `L8` and `A8` in their one byte. A DXT chain has a block of one colour of its own at each block position (65 distinct block
colours over the four levels). Texels inside one DXT block are alike, so a texel moved within its 4x4 block still does
not show. The checks are the same ones, now per position. The draws are unchanged, and so is #346's packet-count pin.

**Controls** (HAL build under Wine; the test loads the user-mode DLL, so each change is made there). Each moves
converted texels within a level at most 32 texels wide: the `UpdateTexture` copy or the dynamic unlock swaps
neighbouring texels, rows or DXT blocks. The unchanged DLL passes both the earlier test and the new one.

| Change | Earlier test | New test |
| --- | --- | --- |
| the copy swaps neighbouring widened texels in a row | **passes** | fails in the converted-chain check |
| the copy swaps neighbouring DXT blocks | fails (an earlier DXT case) | fails (the same earlier case) |
| the dynamic unlock swaps widened rows | fails (an earlier widened case) | fails (the same earlier case) |
| the dynamic unlock swaps neighbouring DXT blocks | fails (an earlier DXT case) | fails (the same earlier case) |

So only the first change was a gap in the whole test: other cases of the same program, with values by position, already
saw the other three. Those three stop the program before it reaches the converted chains, so what the new cases
themselves would say to them was not seen.
