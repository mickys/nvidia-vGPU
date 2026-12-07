# PLAN6 — Develop on base/overlay rounds

> Historical procedure for the retired Python tools. For managed lifecycle and
> custody commands, see the [rounds design](../tools/rounds/DESIGN.md).

PLAN6 replaces the four long-lived Windows guests (W11-01..04, lanes G01–G04) with disposable children on a shared, gated base image. The work goals from PLAN5 (and `planV3.md`'s API table) are unchanged; only how guests are obtained, reset and retired changes. The host tool is `vgpu-rounds` on `edi`; its design and ledger are in `notes/vgpu-rounds-spec.md`.

**ASAP:** implement the Vulkan graphics queue and the Vulkan compute queue (`TODO.md`).

## The model

- **Base.** A read-only Windows image with the latest working driver, the test root and signer, test signing, automatic logon to the desktop and a formatted 20 GiB work disk. Every base passes a gate before it is published: cold boot, no bugcheck, driver Code 0 with its service running, desktop session up, every `dwm.exe` with the vGPU user-mode driver loaded, and no `dwm.exe` crash or failing `Dwminit` event since boot.
- **Round.** `round open` gives every slot a fresh overlay on the current base. Workers test on their child. `round close` throws all children away.
- **Next base.** When a worker's change is merged, `base build` installs the resulting package on a fresh overlay of the current base, gates it and writes the next standalone base. The following round starts from that.

```
b0002 ──overlay──► c01 c02 c03 c04      (round r0003)
   └── base build --package <merged 358> ──► b0003 ──► next round
```

## Host facts

| Item | Value |
|---|---|
| Host | `edi`, 32 CPUs, 125 GB RAM (64 GB for guests) |
| GPU | RTX 4090 24 GB presented as RTX 6000 Ada; 4 × `nvidia-945` (6Q), 6 GB framebuffer each |
| Root | `/mnt/vgpu` on the host NVMe. Never put rounds on the shared SATA SSD: four children took 330 s there, 37 s on the NVMe. |
| Slots | `vgpu-round-c01`..`c04`, 8 GB RAM, 4 vCPU each. Builder `vgpu-round-c00` borrows c01's mdev between rounds. |
| Current base | `b0002`: driver 2026.11.27.357 (`oem6.inf`), computer `VGPU-BASE`, user `micky` |
| Guest access | QEMU guest agent: `virsh qemu-agent-command <domain> guest-exec …` (see `_guest_ps` in the tool) |
| VNC | `192.168.88.3:5960` (c00), `:5961`–`:5964` (c01–c04) |

## Commands (run on `edi` as root)

| Command | Use |
|---|---|
| `vgpu-rounds status` / `audit` | State of bases, round and slots; `audit` must be clean before a round opens. |
| `vgpu-rounds round open` | Fresh children on the current base. |
| `vgpu-rounds child start cNN` | Cold boot a child (≈30–40 s to a responding agent). |
| `vgpu-rounds child reset cNN --start` | Revert system disk, NVRAM and TPM to the base and boot. `W:` is kept. Use this between driver versions. |
| `vgpu-rounds child release cNN --evidence <files>` | Copy evidence (≤ 50 MiB) to `/mnt/vgpu/evidence/rNNNN/cNN/`, then delete the child including `W:`. |
| `vgpu-rounds round close` | Release every child. |
| `vgpu-rounds base build --package <iso> --pins <pins.json> --publish` | Build, gate and publish the next base from a merged release package. |
| `vgpu-rounds base build --support <virtio-win.iso> --publish` | Build the next base with the virtio balloon driver and its statistics service (`blnsvr`). The gate also requires the balloon at Code 0 and the service running. |
| `vgpu-rounds gc [--apply]` | Clean up after an interrupted operation. Never removes files the ledger does not name. |

## Rules

1. **Cold boots only.** A reboot inside Windows keeps the QEMU process, the vGPU is not reset, and our driver comes back with Code 43. Restart a child with `child reset --start` or `child stop` + `child start`; never `virsh reboot`, never an in-guest restart. Windows Update is set not to install or reboot on its own.
2. **Power off disposable guests.** A reset or release can discard the child immediately. After selecting a replacement package, disable Windows Fast Startup and let the guest shut down cleanly so Windows persists the new binding. Copy results out before resetting or releasing a child.
3. **Only the tool creates or deletes round resources.** No hand-made overlays, domains or mdevs; no `virsh undefine` of slots. Domains are only started and destroyed.
4. **Hardware layout is pinned.** Slot domains copy the base's PCI and drive addresses. Changing them makes Windows reinstall the vGPU driver on every boot.
5. **Results live outside the child.** `W:` survives `child reset` but not `release` or `round close`. Anything needed later goes into `--evidence` or the workspace `tmp/runs/<lane>/<run-id>/`.

## Worker loop

1. Take a slot (`c01`–`c04`) and a lane checkout (`tmp/lanes/<slot>`), detached at current `src` HEAD.
2. Build the candidate package in the lane (`make wddm-trial-package` with `OSVGPU_PACKAGE_DIR` set to the trial media directory’s `wddm` child) with output under `tmp/runs/<slot>/<run-id>/`. Set `WDDM_DRIVER_VER` to the trial date and version. The target builds, signs, and checks the package and writes the selector, version and hash manifest for the ISO.
3. Insert the candidate ISO into the child's empty CD drive (`virsh change-media vgpu-round-cNN sdb <iso> --live`) and install it the way `base build` does: `pnputil /add-driver`, then `select.exe`. Disable Fast Startup with `HiberbootEnabled=0`, use `child stop --require-clean` and confirm success, then run `child start` and verify the bound package and Code 0.
4. Run the test. On a bugcheck or a bad result, `child reset cNN --start` and try again; the child is back on the clean base in about 40 s.
5. When the change works, export the patch and handoff exactly as in the workspace `AGENTS.md`, copy the evidence out, and `child release`.
6. The merger applies accepted patches to `src`, builds one release package, and runs `base build --publish`. The next `round open` uses it.

## Not yet done

- The old windrivers disks on `edi` (G02–G08 guest folders, W11-01/W11-03 chains, the 8 November template, `g03-recovery` on `ssd4tb2`, about 700 GiB), the four `windrivers-tpm-0x` services and the four shut-off `windrivers-w11-*` domains still exist. They are no longer used; remove them only with the owner's go-ahead.
- The tool has no command for inserting a candidate ISO yet; step 3 of the worker loop does it by hand with `virsh change-media`.
