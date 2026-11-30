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
vertex processing (`D3DERR_INVALIDCALL`), including `osvgpu-api-probe d3d9`.
With software vertex processing the UMD's `pfnCreateDevice` runs and returns
`S_OK`; the runtime then returns `D3DERR_NOTAVAILABLE`, logging that the device
table has no `pfnCreateResource2`/`pfnCreateResource` and no WDDM 2.1
`pfnAcquireResource`/`pfnReleaseResource`. That is card #18's work.

The default (0) leaves the caps and formats as in release 357.

## Looking at the runtime again

Break on `d3d9!D3DRecordHRESULT` with `@ecx == 0xdeadbeef` and print
`da @rdx`: the runtime names most of its refusals. Checks 1 and 4 log nothing.

Test both switch positions with `test_umd_d3d9_caps.exe`
(`make ... OSVGPU_INTERNAL_D3D9_HAL=1` in a separate `BUILD`).
