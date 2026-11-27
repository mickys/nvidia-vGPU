# windrivers2 TODO

## ASAP

- [ ] **Vulkan graphics queue.** Static triangle proven natively on a trial
  miniport only (code commit `e8c0090d`). When the miniport reports the SPIR-V
  submit capability, queue family 0 is GRAPHICS|TRANSFER. Trial 2026.11.27.9048
  on c03, built with the internal SPIR-V submit and buffer-copy switches on,
  drew a static 32x24 RGBA8 triangle through the Windows loader, and the pixel
  readback matched. The capability is off by default, so the released driver
  2026.11.27.357 still exposes one transfer-only queue family. The path is one
  fixed profile. Remaining: generalized extents, dynamic viewport and scissor,
  wider and indexed draws, descriptor sets and push constants, depth/stencil
  and more load/store operations, native qualification of the other render
  pass, descriptor and dynamic state entry points, and turning the capability
  on in a released driver (see `nvos/Changelog.md`).
- [ ] **Vulkan compute queue.** Not implemented. The compute launch image is
  checked only in the offline fixture; there is no public compute queue and no
  native `vkCmdDispatch` result.
- [ ] **Release a driver with the 2D byte-copy fix.** The released driver
  2026.11.27.357 hangs the 2D engine on byte copies with a 64-byte surface
  pitch; code commit `5a58ec0e` fixes it. Release a new driver version from
  that commit (bump the INF version) and rebuild the round base.

Background: `notes/windows-vulkan-loader.md`.

## Other lists

- NVENC: `notes/nvenc-todo.md`
