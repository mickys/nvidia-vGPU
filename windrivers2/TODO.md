# windrivers2 TODO

## ASAP

- [ ] **Vulkan graphics queue.** Not implemented. The device exposes one
  transfer-only queue family, so applications that need graphics skip it. This
  also blocks native qualification of the render pass, framebuffer, descriptor
  and dynamic state entry points (see `nvos/Changelog.md`).
- [ ] **Vulkan compute queue.** Not implemented. The compute launch image is
  checked only in the offline fixture; there is no public compute queue and no
  native `vkCmdDispatch` result.

Background: `notes/windows-vulkan-loader.md`.

## Other lists

- NVENC: `notes/nvenc-todo.md`
