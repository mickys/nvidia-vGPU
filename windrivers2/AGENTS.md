# windrivers2

This tree is the open-source vGPU guest driver. Another agent owns `windrivers/`.
Do not edit that tree, `windows/`, `linux/`, `macos/`, or the host plugin.

## Native testing

Follow the [workspace rounds process](../AGENTS.md#native-lanes-and-edi).
Direct BAR0 writes require specific authorization.

## Code

Authored sources are MIT (`LICENSE`). Read NVIDIA's open 535 headers and the
project notes. Do not copy those trees into this directory. Do not commit
binaries, dumps, or vendor snapshots. Use the workspace-level `AGENTS.md` for all build, scratch, and artifact paths.
