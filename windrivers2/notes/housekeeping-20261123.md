# Housekeeping left after the 2026-11-22/23 session

Nothing below has been deleted. Each item needs the owner's go-ahead under the workspace cleanup rules (show the exact target first).

## On host `edi`

- **Clone directories:** 26 under `/mnt/ssd4tb1/machines/testing/windrivers/guests/G03-v3-*`, 16.1 GiB in total (287 MiB to 1.5 GiB each). Each holds a private child disk, EFI variables, TPM state, the candidate ISO and the rollback records for one trial. G03 itself runs from `G03-baseline-0f5aacf`, which must stay.
- **Runtime TPM directories:** 26 under `/run/G03-v3-*` (sockets and pid files; they vanish on host reboot).
- **One leftover `swtpm` process** for a `G03-v3-*` trial was still running at 03:13 UTC on 2026-11-23. Identify which trial it serves before stopping it.
- **Host load:** nine guests were running, several at a full CPU or more. Two trials aborted on timeouts before changing anything; the kit's limits were raised in the later run directories.

## In this workspace (`~/.t3/worktrees/vgpu-drivers/tmp`)

- **Run directories:** 35 under `runs/G03/v3-*`, 7.2 GiB. They hold the evidence cited in `planV3.md` (native results, workload output, encoded streams).
- **Reference clones:** `reference/nvenc`, `reference/kvm-tahoe-nvidia`, `reference/nvidia-macos-driver` (read-only use), `reference/nvenc-vendor` (NVIDIA public headers at the revisions `nvenc` pins) and `reference/open-gpu-doc-video`; 85 MiB together. The NVENC build needs `reference/nvenc` and `reference/nvenc-vendor`.
- **Lane `lanes/G03`:** detached at `34f0acf`, clean. It was advanced with `git checkout --detach`, never reset.
- **Patch queue:** `qualification-queue/v3-*` holds the exported patch for every commit of the session.

## Guest state

- G03 (`windrivers-w11-03`) is on the `.330` baseline, `oem7.inf`, Code 0, verified after every trial.
- The baseline's device key still names NVIDIA's `nvoglv64.dll` as the OpenGL driver (left from an earlier GRID driver install). Our WGL extension replaces it only inside trial clones.

## Blocked by the permission system

- Downloading and running a standalone ffmpeg for local decode checks. Decode verification runs inside the guest with the Windows H.264 decoder instead.
