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
draw takes at most 1365 of them.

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

**Not shown:** any of it on a guest or GPU: that the hardware samples these
headers as expected, that `d3d9.dll` passes `D3DSAMP_MAXMIPLEVEL` through, and
what the application gets. Dynamic, widened and block-compressed chains use the
same layout and were not drawn in a test with a level above 0. A managed
texture's `SetLOD` was not looked at. Mip filtering needs a layout the hardware
can filter across and is not started.
