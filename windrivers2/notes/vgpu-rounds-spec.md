# vGPU rounds: host tool and ledger

> Historical procedure for the retired Python tools. For managed lifecycle and
> custody commands, see the [rounds design](../../tools/rounds/DESIGN.md).

Status: draft for review, 2026-11-27. Nothing here is built or applied on `edi` yet.

## Purpose

Run driver development in rounds. A master publishes a base Windows disk holding the latest working driver. Each worker gets a child guest whose disk is a qcow2 overlay on that base. A successful worker hands off a patch; the master builds the next base and the next round starts from it.

This document specifies the single host tool (`vgpu-rounds`) that creates and removes everything on `edi`, and the ledger that makes leftovers detectable.

## Host facts (read from `edi` on 2026-11-27)

- GPU `0000:0e:00.0`: an RTX 4090 (24 GB) presented to the vGPU manager as an RTX 6000 Ada. The type names assume 48 GB, so only half the advertised instances are usable. Rounds use 4 slots of type `nvidia-945` (6Q).
- 8 `nvidia-945` mdevs are defined. 4 were attached to W11-01..04, which are retired; the slots reuse these UUIDs, and the other 4 definitions stay unused.
- `/mnt/ssd4tb1`: ext4, 3.6 TB, 641 GB free, shared with unrelated guests.
- Each 6Q slot gets 6 GB of the card's 24 GB framebuffer (4 x 6 GB).
- 32 CPUs, 125 GB RAM. The owner's dev desktop is capped at 64 GB, which leaves 64 GB for guests; 4 slots at 8 GB of guest RAM use 32 GB.

## Rules

1. Every file the system creates lives under `/mnt/vgpu/`.
2. Only `vgpu-rounds` creates or removes resources. Workers never call `qemu-img`, `virsh` or `mdevctl` directly.
3. The tool writes a ledger entry before it creates a resource and after it removes one.
4. Domains and mdevs are a fixed set of slots. They persist across rounds; their disks do not.
5. Removal targets exact ledger paths only. No globs, no recursive delete of a path the ledger does not name.
6. A round does not open while the audit reports an orphan, a missing resource or a budget overrun.

## Layout

```
/mnt/vgpu/
  ledger.jsonl            append-only event log
  ledger.lock             flock target for every mutating command
  config.json             slot count, mdev type, budget, retention
  bases/
    b0007/disk.qcow2      read-only (0444), may itself back onto an older base
    b0007/base.json       parent base, src commit, driver version, package SHA-256, gate result
  slots/
    c01/slot.json         domain name, domain UUID, mdev UUID, MAC
    c01/disk.qcow2        overlay for the current round; absent between rounds
    c01/nvram.fd          per-round copy of the base's UEFI variables
    c01/media/            candidate ISO for this child
  evidence/
    r0012/c01/            small bundle copied out before release
  dumps/
    r0012/c01/MEMORY.DMP  at most one per failed child
```

### Resources outside the root

Persistent domains put three things outside the root. Each is fixed in number (one per slot), recorded in the ledger with its exact path, and checked by the audit.

| Resource | Location | Owner |
|---|---|---|
| Domain definition | `/etc/libvirt/qemu/vgpu-round-cNN.xml` | libvirt |
| TPM state | `/var/lib/libvirt/swtpm/<domain-uuid>/` | libvirt |
| mdev definition | `/etc/mdevctl.d/0000:0e:00.0/<mdev-uuid>` | mdevctl |

Domain logs under `/var/log/libvirt/qemu/vgpu-round-cNN.log` are rotated by libvirt and are not ledgered.

## Slots

A slot is the permanent pairing of one domain, one mdev, one MAC and one directory.

- Domain name `vgpu-round-cNN`, defined once with `virsh define`, never autostarted.
- The domain XML names `slots/cNN/disk.qcow2`, `slots/cNN/nvram.fd` and the slot's mdev UUID. It does not change between rounds.
- Slot count and mdev type come from `config.json`. Changing either is a `slot` operation that requires all slots idle.
- Slots `c01`..`c04` are worker children; the builder slot `c00` borrows a worker slot's mdev while no round is open, so the card never carries more than 4 active instances.
- W11-01..04 are retired and are not slots.

## Ledger

`ledger.jsonl` holds one JSON object per line. Mutating commands take an exclusive `flock` on `ledger.lock`, append, then `fsync`.

```json
{"seq": 412, "ts": "2026-11-27T14:02:11Z", "op": "intent", "kind": "overlay",
 "id": "r0012/c01/disk", "path": "/mnt/vgpu/slots/c01/disk.qcow2",
 "round": "r0012", "slot": "c01", "base": "b0007", "owner": "worker-G02"}
```

- `op`: `intent` (about to create), `created`, `removing`, `removed`, `failed`.
- `kind`: `base`, `overlay`, `nvram`, `media`, `evidence`, `dump`, `domain`, `tpm`, `mdev`, `round`.
- `path` is absolute and is the only thing a removal may act on.
- Current state is the last event per `id`. An `intent` without a later `created` or `failed` marks an interrupted creation; the audit reports it and `gc` resolves it.
- The log is never rewritten. `vgpu-rounds ledger compact` writes a snapshot line and rotates the old file to `ledger.jsonl.1`, keeping one generation.

## Commands

| Command | Effect |
|---|---|
| `init` | Create the root, empty ledger and `config.json`. Refuses if the root exists. |
| `slot define N` | Define slots up to `cN`: mdev, domain, directory. Idempotent. |
| `slot display cNN vga\|ramfb` | Redefine one shut-off slot with another VNC display; other slots are untouched. `slot define` goes back to `vga`, the default (`ramfb-display-20261130.md`). |
| `slot undefine cNN` | Remove one idle slot's domain, TPM state, mdev definition and directory. |
| `base import <dir> --src <commit>` | Register a gated standalone base already placed at `bases/bNNNN/`. |
| `base build --package <iso> --pins <pins.json> [--publish]` | Build the next base from the current one (see Lifecycles). |
| `base publish bNNNN` | Mark the gated base current and apply retention. |
| `round open` | Run the audit, then create overlays and NVRAM for every slot on the current base. |
| `child start cNN` / `child stop cNN [--require-clean \| --hard]` | Start or shut down the slot's domain. Use `--require-clean` after a deferred install. `--hard` powers off at once and keeps the disks, for a guest that has bugchecked or hangs (it cannot answer a shutdown); it is refused together with `--require-clean`. A start gives up as soon as the domain is shut off again. |
| `child release cNN [--failed]` | Copy evidence out, stop the domain, remove the overlay, NVRAM and media, reset TPM state. |
| `round close` | Release every slot still held, verify no overlay remains. |
| `audit` | Read-only. Compare ledger, root tree, `virsh list --all`, `mdevctl list -d` and backing chains. Exit non-zero on any difference. |
| `gc [--apply]` | Print the removals that would bring disk and ledger into agreement. Acts only with `--apply`. |
| `status` | Rounds, slots, bases, sizes, budget use. |

Every mutating command prints the exact paths it will touch before acting.

## Slot hardware

Slot and builder domains use one fixed layout with pinned PCI and drive addresses, identical to the one the base was installed on. A different layout makes Windows treat the vGPU as a new device and reinstall the driver on every fresh overlay (seen 2026-11-27: 85-90 s boots and a new device instance). With the pinned layout a child keeps the base's device instance.

## Cold boot only

A reboot inside the guest keeps the same QEMU process, so the host vGPU manager never sees a new start and the driver comes back with Code 43 (seen on the seed, 2026-11-27). Every boot must be a fresh QEMU process:

- Slot domains set `<on_reboot>destroy</on_reboot>`; `child start` then powers the slot on again. A guest-initiated reboot therefore becomes power-off plus cold start.
- Bases disable automatic Windows Update installs and reboots.
- Workers restart a child with `child stop` / `child start`, never `virsh reboot` or an in-guest restart.

`swtpm` exits when the guest disconnects. `child start` starts the slot's TPM unit before the domain on every boot.

## Lifecycles

**Child.** `round open` gives every slot a system overlay, NVRAM and TPM copy from the base, plus a work-disk overlay (`W:`, 20 GiB) on the base's formatted template. `child reset cNN [--start]` destroys the VM and recreates the system overlay, NVRAM and TPM from the base; the work disk is kept. `child release` and `round close` destroy the VM and remove everything including the work disk, so copy results out first (`--evidence`). Reset and release never wait for a Windows shutdown. Domains are only started and destroyed, never undefined.

**Base.** `base build [--package <iso> --pins <pins.json>] [--skip-tidy] [--publish]` starts the permanent builder domain `vgpu-round-c00` (files in `slots/c00/`, borrowed `c01` mdev) on an overlay of the current base. If a package is given, the builder checks the INF and miniport versions, stages and selects the package, disables Windows Fast Startup, then shuts down cleanly and cold starts. The gate requires the selected INF and version, Code 0, a running service, and the desktop. It also requires at least one `dwm.exe`, all of them with `osvgpu-wddm-umd.dll` loaded, and no `dwm.exe` Application Error (event 1000) since boot, nor any `Dwminit` event since boot that is critical, error or warning level or reports an exit. An Application log that cannot be read fails the gate. The gate report in `base.json` carries both (`Dwm`, `DwmFaults`). The builder prepares the W: work disk and writes a standalone bases/bNNNN/ with disk.qcow2 and the work.qcow2 template. After the gate and optional tidy, it flushes the guest volumes and powers off to finalize the image. An unfinished or failed build keeps its exact ledgered paths in `slots/c00/`. Audit reports the build ID and a new build refuses until `gc --apply` has collected those paths. GC requires a confirmed shut-off builder or a successful domain listing showing it absent. A rejected destroy or unknown state leaves the build pending.

**Round.** One round is open at a time. `round close` must succeed before `base publish` retires anything.

## Retention

- Keep the current base and the one before it (`keep_bases`, about 34 GiB each).
- Before removing a base, the tool reads the backing file of every qcow2 under the root and keeps the base if anything still references it.
- Evidence bundles are capped at 50 MB per child and kept for 10 rounds. Dumps are removed when the next round opens unless marked `keep`.

## Budget

`config.json` carries `budget_gib` (proposed 200). `round open` and `base build` measure the root and refuse to start if the operation's worst case would exceed it or leave the filesystem under 300 GiB free.

This is a check by the tool, not a kernel limit. A hard cap needs either ext4 project quota (requires unmounting `/mnt/ssd4tb1`, which other guests use) or a fixed-size filesystem image mounted at the root. Either is a host change for the owner to approve; not assumed here.

## Audit checks

1. Every file and directory under the root appears in the ledger as live, or is one of the fixed control files.
2. Every live ledger entry exists at its path.
3. `virsh list --all` shows exactly the defined slot domains under the `vgpu-round-` prefix.
4. `mdevctl list -d` shows the slot mdevs active only while their slot runs, and no other active `nvidia-945` instance.
5. Every overlay's backing file is a live base; no base backs a file outside the root.
6. No `swtpm` or `qemu` process references a slot whose domain is shut off.
7. No `intent` or `removing` entry is unresolved.
8. Root size is within budget.

## Failure handling

- **Tool killed mid-create:** the `intent` entry remains. `gc` removes the partial file at that exact path and appends `failed`.
- **Tool killed mid-remove:** the `removing` entry remains. `gc` repeats the removal, which is safe because the path is exact.
- **Host reboot:** domains stay defined and shut off; overlays persist. `audit` reports slots held by a round with no running unit, and `round close` releases them.
- **Guest will not shut down:** `child release` waits 120 s, then uses `virsh destroy`.

## Where the tool lives

Source in `src/windrivers2/tools/vgpu_rounds.py` (Python standard library only), with unit tests that run against a temporary root and stubbed `virsh`, `qemu-img` and `mdevctl`. Installed on `edi` as one file under `/usr/local/sbin/`. The existing G03 trial kit keeps working until it is ported onto slots.

## Seed base

Base `b0001` (2026-11-27) is W11-01's disk, flattened out of its 7-layer chain and cleaned:

- removed: 25 test scheduled tasks, the Q6 agent, the NVIDIA GRID 539.72 leftovers, USBip, WAEagle, the qualification trees, crash dumps and live kernel reports, temp files, event logs, and the older `osvgpu` driver packages and test certificates;
- kept: only the pinned test root `0674905b…` and signer `5f6cfb55…`; test signing on; automatic logon as `micky`; computer name `VGPU-BASE`; the Windows SDK and debuggers; the QEMU guest agent;
- installed: driver 2026.11.27.357 (`oem6.inf`) from the 357c release ISO, the only `osvgpu` package in the driver store;
- set: hibernation and sleep off; automatic Windows Update installs and reboots off.

The gate for `b0001` is the same as for every later base: cold boot, no bugcheck, driver Code 0 with its service running, automatic logon reaches the desktop, and the DWM checks above. `base.json` records the result. Bases up to `b0003` were published before the DWM checks existed and were not held to them. `b0002` and `b0003` passed with driver 357, on which no D3D hardware device can be created, so a `--support` or refresh build on such a parent is now refused; install a package with a working driver first.

## Decisions (2026-11-27)

- 4 slots; W11-01..04 retired.
- 6 GB vGPU framebuffer (6Q) and 8 GB guest RAM per child.
- Old clone directories on `edi` removed before the first round.
- Soft budget enforced by the tool; a hard cap is still open.

## Storage

The root lives on the host's root NVMe (`/mnt/vgpu`), moved from `/mnt/ssd4tb1` on 2026-11-27. On the shared SATA SSD, four children started together took 330 s to a responding guest: the SSD ran at 100% busy while writing under 20 MB/s, shared with other guests. On the NVMe, one child takes 32 s and four together take 37 s, each with driver 357 at Code 0, its desktop up and `W:` present. The free-space floor is 100 GiB (`min_free_gib`).
