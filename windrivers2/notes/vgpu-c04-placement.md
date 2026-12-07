# Edi c04 persistent placement and rollback

> Historical procedure for the retired Python tools. For managed lifecycle and
> custody commands, see the [rounds design](../../tools/rounds/DESIGN.md).

This operator action changes one existing persistent definition, for
`vgpu-round-c04` UUID `e404aad2-0efe-42e8-ad0b-60e78f5ed3b8`. The placement
target is `/machine/vgpuwork`. It preserves the retained #366 child
`child/r0009/c04` on b0004 and checks the ledger sequence, inode identities,
persistent disk/NVRAM/TPM sources, UUID and mdev. The G04 reference packet has
SHA-256 `c6d4bbe527b2a59f24cfbe3663bb4fdd53878d593756ac41d93ea29f2f297061`.
Its sequence 4386 is a snapshot input, subject to fresh review.

## Deployment prerequisites

Obtain separate host and custodian review of the exact source/dependency,
launcher and executable hashes, root-owned installation paths, unit and XML
before-state snapshots, roles, and writer exclusion. Provision the existing
`/mnt/vgpu/.admission/project-admission.lock` as a root-controlled regular
file. The operator runs locally as root, outside the empty project slice, with
a pinned Python interpreter, clean environment, approved temporary directory
and exclusive libvirt/systemd mutation authority. Hold alternate libvirt,
manager, broker and systemd writers out through the operation, including
the preflight-to-define interval. Leave the guest SSH role unchanged.

In the separately approved host phase, install only the pinned
`/etc/systemd/system/machine-vgpuwork.slice` unit (candidate SHA-256
`d8945103b4c034cffe6344c1a9e21bd3210a1fec4e7585d13b185c172a5eebe7`).
Record the exact prior unit/drop-in state, then daemon-reload and start
that slice. Verify the unit's source, active state and ControlGroup. Check
`cpu.max=1600000 100000`, `memory.high=60740705894`,
`memory.max=67489673216`, and `populated 0` under
`/sys/fs/cgroup/machine.slice/machine-vgpuwork.slice/`. Check host
disk and headroom, account for the complete project workload, and verify
the unrelated desktop QEMU remains in its existing scope. Keep c00 and
c01–c03 outside this transaction and fenced against starts during maintenance.

Keep the G05-owned `windrivers-tpm-04.service` untouched. Its PID, command,
cgroup and G05 state path are before/after evidence for the host owner.
The action queries only `vgpu-round-c04-tpm.service` for slot TPM inactivity.
The integrated manager configures the placement of that transient round TPM
when separately authorized to start it.

## Placement

Stage the reviewed approval at
`/mnt/vgpu/.admission/c04-placement-<attempt>-apply-approval.json`.
Use a fresh 32-character lowercase hexadecimal attempt. The approval JSON
contains `action` ("apply"), `attempt`, `uuid`, `child`,
`expires_unix_ns` (integer), `before_sha256` (digest of the exact output
of `virsh --connect qemu:///system dumpxml UUID --inactive --security-info`),
`identity` (object with `child_sequence` and `retained_paths`, mapping
disk.qcow2, nvram.fd, tpm-state and work.qcow2 to [device, inode] integer
pairs), and `executables` (map of /usr/bin/virsh and /usr/bin/systemctl to
the reviewed SHA-256 of their resolved binaries).

Invoke the pinned `vgpu_c04_placement.py apply <attempt> <approval-sha256>`
with that exact file digest. Under the common lock and shared ledger lock,
the action verifies the empty capped slice, stopped persistent domain with
autostart disabled, round TPM inactivity, and approved identity. It makes a
partition-only XML edit and records the original XML in the existing
`mutation-uncertain.json` fence before dispatching one validated persistent
define. It verifies the complete normalized XML including storage and device
fields and writes `c04-placement-<attempt>-apply.json` before retiring the
fence. Retain the protected receipt and its exact digest. It contains sensitive
persistent XML and belongs in the root-controlled approval directory.

If output or receipt is missing, a fence remains, or any verification fails,
hold all further dispatch and reconcile under the same lock. Check the
exact original XML, resulting persistent XML, lease/fence records and
retained child identity. A timeout does not establish whether libvirt
accepted the define. Do not retry or remove the fence based on exit status.
Partial or unknown state requires separate exact recovery approval.

## Rollback

Rollback requires a completed apply and independent exact action approval.
With no active lease, transfer, reservation or unresolved dispatch, verify
that the slice is empty, the c04 domain is still off and the round TPM is
inactive. Stage `c04-placement-<attempt>-rollback-approval.json` in the same
directory, with `action` "rollback", the original attempt, current exact
XML digest as `before_sha256`, and the protected apply receipt digest as
`apply_receipt_sha256`. All other fields follow the apply schema with
fresh expiry and observations.

Invoke the pinned `vgpu_c04_placement.py rollback <attempt> <approval-sha256>`.
It restores the exact original bytes through one validated define and
checks the normalized persistent readback before publishing its own receipt.
Retain both receipts. Reverify c04 identity and legacy G05 TPM and unrelated
QEMU state. Under separate host review, with the slice still empty, stop
only the candidate slice and restore the exact original unit state, then
daemon-reload and verify it. This action never modifies a unit or starts
a guest. Persistent definition and cap checks are distinct from later proof
of live QEMU/round TPM/helper membership, which needs separate approval.
