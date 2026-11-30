# D3D9: video-memory offscreen surfaces without draws (card #21, first slice, 2026-11-30)

All of this is behind `OSVGPU_INTERNAL_D3D9_HAL=1`. With the switch off (the
default) the driver behaves as before.

## What works now

For `A8R8G8B8` and `X8R8G8B8`:

- `CreateOffscreenPlainSurface` in `D3DPOOL_DEFAULT`: a linear video allocation,
  the same as a render target's, and lockable.
- `LockRect` on it, for reading and writing, through the runtime lock.
- `UpdateSurface` from system memory into it, whole or part.
- `StretchRect` of equal sizes between such surfaces, and from one into a render
  target.
- `ColorFill` on it.

`A8R8G8B8` also gained `FORMATOP_OFFSCREENPLAIN` in the format list.

The copies run on the CPU through `LockCb`, which waits for submitted GPU work.
So the card's "no GPU wait on write-only locks" is **not** met.

## Check

`tests/test_d3d9_surface_ops.cpp` (`make d3d9-surface-ops-test`) uploads a
pattern, copies it twice, fills part, writes part through a lock and updates part
again. After each step it compares all 4096 pixels, read back through a render
target and `GetRenderTargetData`, or through a read lock.

Run once natively as the signed-in user: signed trial 2026.11.29.5215 (main
`d183a494` and this change, built with the switch on), slot c02. On our adapter,
with `osvgpu-wddm-umd.dll` loaded, every call succeeded, no pixel differed in
either format, and the device released with no reference left. The same program
passed on adapter 0 of the same guest (`--warp-reference`; the Microsoft Basic
Display adapter), which checks the test's own expectations. It does not run under
Wine on the headless build machine, where no Direct3D 9 object is created.

Offline, `test_umd_d3d9_context` covers the new paths with the switch on (lock
flags, one lock for a copy within one surface, refusals), and keeps the old
refusals with it off.

## One-level textures (card #84, first part)

`CreateTexture` in `D3DPOOL_DEFAULT` with one level, A8R8G8B8 and X8R8G8B8, and
`UpdateTexture` from a system-memory texture. `d3d9.dll` sends the video texture
to the driver in the video-memory pool with the flags `Texture` and
`NotLockable` (read from a trace build), so the surface refuses `Lock`. What the
caps needed: `MaxTextureWidth`, `MaxTextureHeight`, `MaxTextureAspectRatio`,
`FORMATOP_TEXTURE` on both formats and
`D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES`, so that the test can read a texture
level back with `StretchRect`. They were added together; none was removed one at
a time. **Nothing samples a texture yet.**

The test's two texture cases compare all 4096 pixels after `UpdateTexture`.

## Not done

Mip chains, cube and volume
textures, other formats (R5G6B5, A8, L8, DXT, float, depth), render targets with
other formats, scaled or format-converting `StretchRect` on video surfaces,
discard and no-overwrite locks, automatic mips and resolve. Sampling needs the
draw calls of card #19.
