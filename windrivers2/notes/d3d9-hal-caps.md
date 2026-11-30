# What `d3d9.dll` needs before it reports a HAL (cards #18, #70)

Guest `d3d9.dll` 10.0.26100.9818, base b0003, measured with `cdb` and Microsoft's
public symbols. `GetDeviceCaps(HAL)` returned `D3DERR_NOTAVAILABLE`
(`0x8876086a`) with no failing `D3DKMT` call: every rejecting check works on the
`D3DCAPS9` and format list the UMD returns.

## The rejecting checks

1. `IsD3DHALSupported` tests the driver's `D3DCAPS9` and returns 0 with no
   message. With shader model 2.0 or later it requires, among much else,
   `PrimitiveMiscCaps` bit `0x2000`. That bit is DDI-only: the runtime removes
   it from what `IDirect3D9::GetDeviceCaps` returns. This is why caps copied
   from WARP's *returned* structure failed. Adding only `0x2000` to that copy
   made `GetDeviceCaps(HAL)` succeed.
2. A driver with `MaxStreams` 0 takes the fixed-function path. It requires
   shader versions 0.0, `MaxVertexIndex` exactly `0xffff`, nonzero
   `TextureCaps` and `FVFCaps`, `MaxPointSize` 0 and no bits outside a small
   set in `DevCaps`, `RasterCaps`, `PrimitiveMiscCaps` and `TextureCaps`.
3. Without `D3DDEVCAPS2_STREAMOFFSET` the runtime sets the adapter to
   `DDCAPS_NOHARDWARE` and logs "DX9 Driver did not set
   D3DDEVCAPS2_STREAMOFFSET!" through `D3DRecordHRESULT`.
4. The `CEnum` constructor reads `DevCaps == 0` as a DirectDraw-only adapter.
   For one without a 16 bpp display mode (ours) it drops the **first** format of
   the list. `CEnum::GetDeviceCaps` then finds no format with
   `FORMATOP_3DACCELERATION` and returns `D3DERR_NOTAVAILABLE`.
5. A format with `FORMATOP_3DACCELERATION` must also have
   `FORMATOP_DISPLAYMODE`, or the runtime disables the driver (from the code;
   not varied natively).

Shown natively by changing the returned values: checks 1 (that one bit), 3 and
4. The other values in checks 2 and 5 were read from the code and used as the
code requires; they were not removed one at a time.

Not needed (varied natively): answers to `GETD3DQUERYCOUNT` and `GETGAMMARAMPCAPS`, and
`FORMATOP_SAME_FORMAT_RENDERTARGET`.

## With `OSVGPU_INTERNAL_D3D9_HAL=1`

`GetDeviceCaps(HAL)` returns `S_OK`. These caps claim no hardware transform and
lighting, so the runtime itself refuses `CreateDevice` with hardware or mixed
vertex processing (`D3DERR_INVALIDCALL`). `osvgpu-api-probe` therefore asks for
software vertex processing when the caps claim no hardware T&L.

With software vertex processing `CreateDevice(HAL)` succeeds, and
`osvgpu-api-probe d3d9-readback` clears the back buffer to three colours and
reads every pixel back exactly (card #18). What that took:

- The adapter reports the WDDM 2.0 interface. From 2.1 the runtime requires
  `pfnAcquireResource` and `pfnReleaseResource`.
- A WDDM 2.0 device makes its own allocations resident (paging queue and
  `MakeResidentCb`, then a CPU wait on the paging fence). Without it
  `D3DKMTRender` returned `0xc0000001` for the clear.
- `pfnCreateResource` must be null beside `pfnCreateResource2`. The WDDM 1.3
  slots `pfnFlush1`, `pfnPresent1`, `pfnBufBlt1`, `pfnTexBlt1` and
  `pfnVolBlt1` need their older twins null.
- The runtime flushes through `pfnFlush1` only with the whole WDDM 1.3 group
  filled. With any one of `pfnCheckCounterInfo`, `pfnCheckCounter`,
  `pfnUpdateSubresourceUP`, `pfnSetMarker` or `pfnSetMarkerMode` null,
  `CreateDevice` jumps to address 0 from `d3d9!Flush`, with no message. Found by
  filling every empty slot with a traced stub (none of these five was called)
  and then emptying one at a time. `pfnCheckPresentDurationSupport`,
  `pfnAcquireResource` and `pfnReleaseResource` may stay null.
- While creating the device the runtime also calls `pfnSetRenderState`,
  `pfnUpdateWInfo`, `pfnSetViewport`, `pfnSetScissorRect` and
  `pfnSetDepthStencil`.
- It asks for the swap chain's back buffer in `D3DDDIPOOL_LOCALVIDMEM` with
  `DiscardRenderTarget`, and for its own system-memory vertex and index buffers
  with `Dynamic`, `WriteOnly` and `MightDrawFromLocked`.
- It clears the back buffer without calling `pfnSetRenderTarget`, so the first
  render target created is bound by default.
- `CreateOffscreenPlainSurface` for the readback needs
  `FORMATOP_OFFSCREENPLAIN`; without it the runtime returns
  `D3DERR_INVALIDCALL` before the driver.

### What does not work

- **`Present` crashes inside `d3d9.dll`.** `CSwapChain::PresentMain` locks a
  surface of the swap chain that has the desktop's size (800x600) and for which
  the driver saw no create call; `DdLockLH` reads through a null DirectDraw
  surface pointer. The UMD is not called. `pfnPresent1` only refuses.
  Presentation is card #22.
- **Draws are partial** (see below). Texture, texture-stage, shader and most
  other state slots are still null, so an application that sets a texture or
  creates a shader calls a null pointer. `D3DPTEXTURECAPS_PERSPECTIVE` has
  nothing behind it yet. Keep the switch off until texturing works.
- `Clear` takes the whole target only, and refuses a narrower scissor rectangle
  while the scissor test is on. (Depth buffers came with card #93, below.)

The default (0) leaves the caps, the formats and the device table as in release
357.

## Draws (card #19, first step)

`osvgpu-api-probe d3d9-draw` draws one triangle of `XYZRHW | DIFFUSE` vertices
with `DrawPrimitiveUP`: all 1176 pixels that Direct3D 9's rule covers are red
and every other pixel of the 64x64 target is untouched.

- With software vertex processing the runtime transforms vertices itself and
  copies them into a system-memory vertex buffer of its own, also for
  `DrawPrimitiveUP`. The driver then gets `pfnCreateVertexShaderDecl` and
  `pfnSetVertexShaderDecl`, `pfnLock` with `Discard`, `NotifyOnly` and
  `MightDrawFromLocked`, `pfnSetStreamSource` and `pfnDrawPrimitive2`. It may
  draw while the buffer is locked.
- With every slot filled (the stub method above) it used `pfnLockAsync`
  instead. Without `pfnRename` it uses `pfnLock`.
- `pfnCreateVertexShaderDecl` must return a handle; without one the draw fails
  with `E_INVALIDARG`.
- The miniport draws to `B8G8R8A8`, not `B8G8R8X8`, so under the switch an
  `X8R8G8B8` target is allocated as `B8G8R8A8`.
- The driver converts the screen-space vertices to clip space (adding Direct3D
  9's half pixel) and draws them with two pass-through shaders built from
  Shader Model 4 tokens by the packaged compiler.

Covered: triangle lists and strips with `POSITIONT` and `COLOR0`, culling, the
viewport, the scissor test and the colour write mask (points and lines came with
card #105, below). Refused: other primitive
types and vertex layouts, alpha test, fog, sRGB write, flat shading
and non-solid fill (blending came with card #88 and depth with #93, below). Not
there yet: textures, vertex or pixel shaders.
This step checked only the one triangle natively.

## Indexed draws (card #85)

`osvgpu-api-probe d3d9-indexed` fills a 48x48 square with two draws of two
indexed triangles each, red above the diagonal and green on and below it. Both
are exact (1176 red and 1128 green pixels, every other pixel untouched):

- `DrawIndexedPrimitive` with the application's vertex and 16-bit index
  buffers, `BaseVertexIndex` 2 and `StartIndex` 3;
- `DrawIndexedPrimitiveUP` with 32-bit indices and `MinVertexIndex` 2.

With software vertex processing both arrive as `pfnDrawIndexedPrimitive2`, with
the index size and a CPU pointer to the indices; neither `pfnSetIndices` nor
`pfnDrawIndexedPrimitive` was called under the stubs. `BaseVertexOffset` is a
byte offset in stream 0: 40 in the first draw and -40 in the second.
`StartIndexOffset` was 0 in both, also with `StartIndex` 3; the driver adds it
to the pointer in bytes, as `d3dumddi.h` describes it, and only the offline
test drives a non-zero value.

The driver reads the indices while it converts the vertices, so it submits a
draw without indices, one converted vertex per corner. It checks every named
vertex against the vertex buffer first. A draw of more than 2048 corners is
still refused, indexed or not. Triangle fans, lines and points are refused.

## Alpha blending (card #88)

`osvgpu-api-probe d3d9-blend` draws a 48x48 square over a cleared target for
each of seven blend states and compares all 4096 pixels: inside within one step
per channel, outside exactly. All seven pass: source alpha, additive,
reverse subtract, a blend factor constant, destination alpha on an X8R8G8B8
target cleared with alpha 0, destination alpha on A8R8G8B8, and separate alpha
blending (the alpha byte of the two A8R8G8B8 cases is compared too).

- `D3DBLEND` 1 to 11, `BLENDFACTOR` and `INVBLENDFACTOR`, and `D3DBLENDOP`, have
  the Direct3D 10 values the draw packet takes. A draw with blending enabled and
  another factor (the two legacy `BOTH` ones, the second source) is refused.
- An X8R8G8B8 target is stored as `B8G8R8A8` here, so for it the driver turns
  destination alpha into one, its inverse into zero and `SRCALPHASAT` into zero.
- In the alpha channel the driver turns a colour factor into its alpha factor,
  and `SRCALPHASAT` into one. Only the offline test and the native cases above
  ran; the other factors were not each drawn.
- The caps report `SrcBlendCaps` and `DestBlendCaps`. With
  `PrimitiveMiscCaps = BLENDOP | SEPARATEALPHABLEND` added as well,
  `GetDeviceCaps(HAL)` returned `D3DERR_NOTAVAILABLE`; without that field it
  succeeds. Which of the two bits did it, and why, was not examined, so neither
  is reported although both work.
- With `NumSimultaneousRTs` 0, `SetRenderTarget` returned
  `D3DERR_NOTAVAILABLE`, also for the back buffer. The caps now report 1.

## Depth test (card #93)

`osvgpu-api-probe d3d9-depth` draws a near red square and an overlapping far
green one into a 64x64 target with a D24S8 depth surface, and compares every
pixel in six cases, all exact: less-or-equal with either one drawn first, the
depth test off, the near square's depth writes off, greater, and a depth clear
to zero that rejects both. Each case clears colour, depth and stencil first.

- The depth surface is a default-pool `D3DFMT_D24S8` surface with the layout of
  the Direct3D 11 depth resources. It cannot be locked, sampled or bound as a
  render target. `Clear` takes any mix of target, depth and stencil, whole
  surfaces only.
- `ZENABLE`, `ZWRITEENABLE` and `ZFUNC` go into the draw packet while a depth
  surface is bound (`D3DCMPFUNC` has the Direct3D 10 values). With one bound, a
  draw is refused with a w-buffer or, if it tests depth or stencil, when the depth
  surface's size differs from the render target's.
- The hardware takes no linear colour target beside the block-linear depth
  buffer. The driver keeps a block-linear copy of each render target that is
  drawn with depth: before every such draw it copies the clipped rectangle into
  the copy, and the miniport's batched packet (`OSVGPU_DRAW_BATCHED_BACKING`, as
  Direct3D 11 uses) copies it back. So each depth draw is two submissions and
  two surface copies. Its speed was not measured.
- The caps add `ZCmpCaps` with all eight comparisons. `PrimitiveMiscCaps` still
  has no `MASKZ` bit (see the blending section).

Not there yet: other depth formats, lockable depth, depth textures,
multisampling. (The stencil test came with card #98, below.)

## Stencil test (card #98)

`osvgpu-api-probe d3d9-stencil` uses two overlapping squares and full-target
quads on the D24S8 surface of card #93 and compares every pixel in six cases:
draw where an earlier draw left a mark, and where it did not; count two squares
with `INCR`; the write mask and the read mask against a stencil clear to 0xF0;
`ZFAIL` marking only where the depth test fails; and two-sided mode, where a
clockwise square increments and a counter-clockwise one decrements from a clear
to 5.

- `D3DSTENCILOP` and `D3DCMPFUNC` have the Direct3D 10 values the draw packet
  takes. Clockwise is the front face in this path, so the `D3DRS_CCW_STENCIL*`
  states go to the back face, and only with `TWOSIDEDSTENCILMODE` set.
- The stencil test works with the depth test off. Either test sends the draw
  down the block-linear copy path described above, and the depth surface counts
  as written when depth writes are on or the stencil write mask is not zero.
- Reference, read mask and write mask are taken to eight bits.
- The caps report `StencilCaps` with all eight operations and `TWOSIDED`.

Natively checked operations: `KEEP`, `REPLACE`, `INCR` and `DECR`. `ZERO`,
`INCRSAT`, `DECRSAT` and `INVERT` are passed through by number and were not each
drawn.

## Points and lines (card #105)

`D3DPT_POINTLIST`, `D3DPT_LINELIST` and `D3DPT_LINESTRIP` have the Direct3D 10
numbers the draw packet takes, which draws points of size one and aliased lines
with the diamond-exit rule.

`osvgpu-api-probe d3d9-lines` compares every pixel of six cases: five points,
horizontal and vertical lines, two diagonals, a closed line strip, the lines
again with `D3DRS_LASTPIXEL` off, and lines against a depth buffer. The expected
pixels are what WARP draws: `OSVGPU_PROBE_WARP=1` runs the same probe on adapter
0, where all six matched too (its overall verdict says `FAIL` there only because
our driver is not loaded). A line's end pixel stays unlit with `LASTPIXEL` on as
well as off, so the driver does not look at that state.

Refused: a point size other than 1.0, point sprites, antialiased lines, and a
point or line draw that samples a texture (the textured packet was only checked
with triangles). Lines with fractional end points or other slopes were not
compared.

## Looking at the runtime again

Break on `d3d9!D3DRecordHRESULT` with `@ecx == 0xdeadbeef` and print
`da @rdx`: the runtime names most of its refusals. Checks 1 and 4 log nothing.

Test both switch positions with `test_umd_d3d9_caps.exe`
(`make ... OSVGPU_INTERNAL_D3D9_HAL=1` in a separate `BUILD`).
