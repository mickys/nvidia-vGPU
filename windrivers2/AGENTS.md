# windrivers2

This tree is the open-source vGPU guest driver. Another agent owns `windrivers/`.
Do not edit that tree, `windows/`, `linux/`, `macos/`, or the host plugin.

## Guest

Use only the guest assigned in the qualification brief. The four Windows
lanes on `edi` have these domain and mdev identities:

| Lane | Domain | Domain UUID | mdev UUID |
| --- | --- | --- | --- |
| G01 | `windrivers-w11-01` | `0e6aa2c7-7e00-4c6b-ac83-a61f17fffff9` | `8de4b9d9-50d8-413d-82e6-1562d3f03743` |
| G02 | `windrivers-w11-02-current-diag` | `b176ece4-ad80-4d0b-89ca-a30e72058c39` | `d09191a1-9f2a-4b1e-aa85-1eb870637d73` |
| G03 | `windrivers-w11-03` | `db5dbac5-665e-4250-a037-07d8acc6e558` | `6f73ca47-45cd-4d06-ba4c-318e9c42bacc` |
| G04 | `windrivers-w11-04` | `afccf089-a738-40e1-8f22-e7538e140be9` | `c8db2323-c8d4-41c7-9995-c81c73ac0b44` |

G02's unsuffixed domain, UUID `63d151a0-a3d4-406c-923e-5867c75aa280`, is
the powered-off parent. Keep a backing parent shut down while a child
uses its disk. On G04 preserve the original backing overlay
`.../guests/G05/alternative-g04-20261109T190301Z-c085c15b.qcow2`.

Before a guest change, verify the live UUID, mdev, active disk and backing
chain, private EFI and TPM, and rollback against the lane brief or `PLAN.md`.
Use the saved live boot definition when the persistent definition points to a
different disk. Preserve other guests, shared services and guest security
settings. Follow the authorization in the lane brief or `PLAN.md` for
reboots and driver installs. Direct BAR0 writes require specific authorization.

## Code

Authored sources are MIT (`LICENSE`). Read NVIDIA's open 535 headers and the
project notes. Do not copy those trees into this directory. Do not commit
binaries, dumps, or vendor snapshots. Use the workspace-level `AGENTS.md` for all build, scratch, and artifact paths.
