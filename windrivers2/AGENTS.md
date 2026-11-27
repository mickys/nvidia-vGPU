# windrivers2

This tree is the open-source vGPU guest driver. Another agent owns `windrivers/`.
Do not edit that tree, `windows/`, `linux/`, `macos/`, or the host plugin.

## Plan and guests

The active plan is `PLAN6.md`. Earlier plans (`PLAN.md` to `PLAN5.md`, `planV3.md`) are history.

Guests are disposable children made by `vgpu-rounds` on `edi` (`PLAN6.md`, `notes/vgpu-rounds-spec.md`). Use only the slot assigned to you (`vgpu-round-c01`..`c04`). Create, reset and delete guests only through `vgpu-rounds`. Always cold boot (`child reset --start` or `child stop` + `child start`), never reboot inside Windows. The old guests `windrivers-w11-01`..`04` are retired; do not start them. Preserve other guests, shared services and guest security settings on `edi`. Follow the authorization in your brief or `PLAN6.md` for reboots and driver installs. Direct BAR0 writes require specific authorization.

## Code

Authored sources are MIT (`LICENSE`). Read NVIDIA's open 535 headers and the
project notes. Do not copy those trees into this directory. Do not commit
binaries, dumps, or vendor snapshots. Use the workspace-level `AGENTS.md` for all build, scratch, and artifact paths.
