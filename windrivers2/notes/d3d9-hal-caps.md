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
- **No draws.** The draw, stream, shader and fixed-function state slots are
  null, so an application that draws on this HAL calls a null pointer. The caps
  bits `D3DDEVCAPS_HWRASTERIZATION`, `D3DPTEXTURECAPS_PERSPECTIVE`, `FVFCaps`
  and `FORMATOP_3DACCELERATION` are there only because the runtime requires them
  of a HAL. Keep the switch off until drawing and texturing back them.
- `Clear` takes the whole target only, and refuses a narrower scissor rectangle
  while the scissor test is on. Depth buffers are refused.

The default (0) leaves the caps, the formats and the device table as in release
357.

## Looking at the runtime again

Break on `d3d9!D3DRecordHRESULT` with `@ecx == 0xdeadbeef` and print
`da @rdx`: the runtime names most of its refusals. Checks 1 and 4 log nothing.

Test both switch positions with `test_umd_d3d9_caps.exe`
(`make ... OSVGPU_INTERNAL_D3D9_HAL=1` in a separate `BUILD`).
