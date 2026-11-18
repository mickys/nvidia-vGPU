# windrivers2

This tree is the open-source vGPU guest driver. Another agent owns `windrivers/`.
Do not edit that tree, `windows/`, `linux/`, `macos/`, or the host plugin.

## Guest

Only `windrivers-w11-04`:

- domain `afccf089-a738-40e1-8f22-e7538e140be9`
- mdev `c8db2323-c8d4-41c7-9995-c81c73ac0b44` (`nvidia-945`, RTX 6000 Ada 6Q)
- address `192.168.88.213`, VNC `192.168.88.3:5943`

The live disk is the preserved child overlay
`.../guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`.
Do not delete it, rebase it, or replace it.

Do not reboot this guest, write BAR0, install a driver, or restart
`nvidia-vgpu-mgr` until `PLAN.md` names that step and the current disk is
still the one recorded there. Other domains stay untouched.

## Code

Authored sources are MIT (`LICENSE`). Read NVIDIA's open 535 headers and the
project notes. Do not copy those trees into this directory. Do not commit
binaries, dumps, or vendor snapshots. Scratch goes in `tmp/`, `build/`, and `out/`.
