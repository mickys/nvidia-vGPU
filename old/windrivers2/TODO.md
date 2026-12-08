# windrivers2 TODO

## ASAP

- [ ] **Vulkan graphics queue.** Static triangle proven natively on a trial
  miniport only (code commit `e8c0090d`). When the miniport reports the SPIR-V
  submit capability, queue family 0 is GRAPHICS|TRANSFER. Trial 2026.11.27.9048
  on c03, built with the internal SPIR-V submit and buffer-copy switches on,
  drew a static 32x24 RGBA8 triangle through the Windows loader, and the pixel
  readback matched. The capability is off by default, so the released driver
  2026.11.27.357 exposes one transfer-only queue family. Later offline
  qualification covers wider draw profiles, multi-draw, raster and output
  state, D16 depth state and bias, depth clear, and private D16 transfers and
  4× RGBA8 resolve. Remaining: native qualification of the integrated graphics
  paths, broader depth/stencil and transfer coverage, and release qualification
  with graphics enabled (see `nvos/Changelog.md`).
- [ ] **Vulkan compute queue.** The gated compute path has offline coverage for
  direct and indirect dispatch, descriptor binding, workgroup counts and
  scheduler recovery (`972ce9c6` and `0b4b646e`). The existing release keeps
  compute disabled. Native dispatch and readback on the integrated driver,
  including visibility of GPU-written indirect arguments, remain open.
- [ ] **Release a driver with the 2D byte-copy fix.** The released driver
  2026.11.27.357 hangs the 2D engine on byte copies with a 64-byte surface
  pitch; code commit `5a58ec0e` fixes it. Release a new driver version from
  that commit (bump the INF version) and rebuild the round base.

Background: `notes/windows-vulkan-loader.md`.

## Other lists

- NVENC: `notes/nvenc-todo.md`
