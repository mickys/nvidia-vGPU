# Windowed D3D9 `Present` on the HAL (card #82, unblocks #22)

Guest `d3d9.dll` 10.0.26100.9818 (SHA-256 `b5fe0ccd…ffaa2c`), `cdb` with
Microsoft's public `d3d9.pdb`. Everything here is behind
`OSVGPU_INTERNAL_D3D9_HAL=1`; the default is still 0.

## Why `Present` crashed

`CSwapChain::CreateWindowed` builds the front surface of the implicit swap chain
with the `CDriverSurface` constructor (flags `0x20`). At constructor `+0x17f` it
skips `DdCreateSurfaceFilter` when the per-adapter dword at
`[dev+0x4030] + ordinal*0x370 + 0x334` is nonzero and those flags have bit
`0x20`. On our adapter the dword was 1 (back buffer, flags `0x8`: created):

    CTORCHECK  sil=20  ordinal=1  [adapter+0x334]=1     (no DDCREATE follows)
    CTORCHECK  sil=8   ordinal=1  [adapter+0x334]=1     DDCREATE, HRESULT 0

`GetDX8HALCaps` writes it, once, at `Direct3DCreate9` (found with a write
watchpoint). With no 16 bpp display mode in the format list it is 1 if the
DirectDraw caps dword at adapter record `+0x150` has `0x02000000`
(`DDCAPS_NOHARDWARE`), and otherwise the inverse of its bit `0x40`
(`DDCAPS_BLT`). That dword is `D3DCAPS9.Caps` as the runtime holds it: ours was
`0x80000000`. `PresentMain` later locks the surface that was never created.
(`GetDX8HALCaps` has a second path, for a list with a 16 bpp display mode, that
leaves the dword 0; not tried.)

## What the driver does now

1. `D3DCAPS9.Caps = 0x40`. The dword becomes `0x80000040` and the flag 0.
   Setting only this bit (from the debugger first, then from the driver) removes
   the crash. The runtime then takes the DWM path:
   `PresentMain` → `DdBltLH` → `OpenRedirectionSurface` → `OpenResourceLH`.
2. `pfnOpenResource`: with it null, that path calls address 0. The surface is the
   miniport's standard allocation (`osvgpu_umd_standard_desc`, BGRA8), one
   allocation, no resource private data.
3. `pfnPresent1` with `Flags.Blt`, one source and a destination: `pfnPresentCb`
   with both allocations. The miniport's `Present` blit does the copy.
4. The back buffer's allocation must be BGRA8, which HAL render targets are on
   main since cards #19/#21. Found while this was still built on c86d5e09, where
   an X8R8G8B8 target was stored as BGRX8: `Present` returned `S_OK` and the
   window did not change, while an A8R8G8B8 back buffer on the otherwise
   identical UMD was shown. The miniport's `osvgpu_wddm_twod_surface` accepts
   only RGBA8/BGRA8 (read from the code), and its refusal did not reach the
   application. A BGRA8 D3D11 blt-model window was the control and was shown.
   Card #87 changed the miniport: the offline replay shows that this `Present`
   returned `STATUS_INVALID_HANDLE`, and a blit now reads BGRX8 through the 2D
   engine's `X8R8G8B8` source format. BGRX8 is still refused as a destination.
   One native run with a scratch UMD that kept X8R8G8B8 targets BGRX8 showed the
   four colours (4/4). The alpha written to the destination was not read back.

## Native check

`tools/d3d9_window_present.cpp`, run as the logged-on user on a round child: a
320x240 popup window on the vGPU output, a GDI fill as capture control, then four
colours, each `Clear` + `Present` (three frames), read back from the screen.

## Not done

- A stretch (back buffer and window of different sizes): the miniport refuses
  it, and as above the application may not be told. Not tried.
- Flip and full-screen presents, presents without a destination, the flip and
  discard swap effects as flips, present intervals (not honoured), dirty
  rectangles, several back buffers, additional swap chains, resize, `Reset`,
  D3D9Ex and queries: card #22.
- `DDCAPS_BLT` claims DirectDraw blits. `pfnBlt` still does only what it did:
  system-memory copies and render-target readback.
