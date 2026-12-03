# vGPU workspace

Use exactly two top-level directories under `~/.t3/worktrees/vgpu-drivers/` on this machine.

- `src/` is the Git checkout. Put source, tests, and project documentation intended for Git here.
- `tmp/` is the only location for generated files and working data. Put build outputs, caches, downloads, logs, Wine prefixes, captures, qualification artifacts, and temporary checkouts here. Set `TMPDIR`, `TMP`, and `TEMP` to a per-run directory inside it. Configure tool-specific output and cache paths there as well.

Apply this layout to every delegated build, replay, review, and merge. Check the actual output paths of tools and scripts before running them. Use a shared read-only Wine base with private per-run changes. Remove disposable files when the run finishes or is interrupted.

Keep combined project CPU and memory use at or below 85% of each machine. Count all active and planned project guests, QEMU/TPM overhead, builds, and helpers on that machine. Before adding a workload, check its configured bounds, the current host load, and the headroom needed by unrelated workloads. Use measured load and available memory for that headroom check. Configured vCPUs on unrelated VMs are not project usage or a reservation of physical cores. Record the numbers. Use existing VM allocations, bounded build parallelism, or existing resource controls where they suffice. A new systemd slice or cgroup is optional. Its absence is not a reason to idle lanes. If the next workload would exceed the budget or available headroom, reduce concurrency or the workload and continue with what fits.

## Active plan

Use `plan8.md` for sprint assignments and `windrivers2/PLAN6.md` for the managed VM lifecycle. Windows guests are disposable children on a gated base image, managed with `vgpu-rounds` on `edi` (root `/mnt/vgpu`). Lanes G01–G04 map to slots `vgpu-round-c01`..`c04`.

## Coordinator dispatch

- At the start of every turn and after each handoff, check live c01–c04 state and ownership first, then all other workers and the Review queue. Dispatch **all independent ready assignments in the same pass**, before reporting status. Give each available native lane a distinct eligible card and start available reviewers, fixers, sole merger X01, and publisher concurrently within the sprint limits. The coordinator assigns the work; lane owners execute it. Honor a sprint pause or stop.
- Check the driver already installed and the card's acceptance criteria when selecting native work. If one card needs different media or a retained child, look for a compatible test that can run on the available slot while a separate fixer handles the dependency. Preserve guest custody and evidence. Count a VM as occupied only during active native work. Offline testing is allowed only while all four VMs are doing native work.
- Dispatch a separate fixer as soon as a card stalls. Record each attempt and outcome on the parent card across turns and workers. After three failed fixer attempts on the same blocker, mark the card on hold with the `blocked` label, record what clears it, stop retries, and dispatch the next eligible native card.
- Route completed handoffs to independent review and accepted patches to X01. Keep offline-only cards open with `needs-native` until a reviewer verifies native evidence against the acceptance criteria. Leave Done cards alone.

## Memory balloon statistics (done 2026-11-29)

Slot domains have `<memballoon model='virtio'><stats period='5'/></memballoon>` on their own root port (bus `0x05`), and base `b0003` carries the virtio-win 0.1.302 balloon driver and `BalloonService` (`vgpu-rounds base build --support /mnt/support/virtio-win-0.1.302.iso --publish`). `virsh domstats vgpu-round-c0N --balloon` reports `available`, `unused` and `usable`, which VM Watcher reads.

The vGPU passthrough pins all guest memory, so the balloon cannot reclaim memory; it is for statistics only. Keep `currentMemory` equal to `memory`. The service reports the statistics; the driver alone reports none. A base built from a release package inherits both from its parent base.

## Operating safeguards

- The owner grants standing permission for routine project operations on Edi and its managed disposable vGPU guests, including resource controls, round lifecycle, trial installation, testing, and evidence collection. Use `vgpu-rounds` for managed lifecycle. Assign one owner to shared host changes and one writer per guest. Keep unrelated workloads healthy, preserve retained evidence, and stop affected work on a new NVIDIA Xid, host instability, or uncertain guest state.
- Treat other paths outside `~/.t3/worktrees/vgpu-drivers/` as read-only unless the user has authorized the operation. Standing Edi permission covers the project paths and services needed for managed vGPU work.
- Resolve and print every output path before a build or replay. Stop if any generated output would be written outside `tmp/`.
- Run eligible lanes in parallel within the shared 85% CPU and memory budget. Recheck admission as workloads start and stop. Record any idle lane's actual blocker and give it the next eligible card when available.
- Give each run a directory under `tmp/runs/<lane>/<run-id>/`. Set `TMPDIR`, `TMP`, `TEMP`, `WINEPREFIX`, compiler caches, build directories, logs, captures, and evidence paths inside that run directory.
- Before each run, record available disk space and the size of `tmp/`. The 10 GiB limit applies only to that run's private directory, not the shared `tmp/` tree. Stop if that private run exceeds 10 GiB or available space falls below 100 GiB, unless the user reviews a different limit first. Report the shared total for visibility and leave other runs' evidence alone.
- Cleanup may remove only the exact run directory created for that run. Do not use broad globs, filesystem-wide deletion, shared-directory cleanup, hard-link deduplication, or mass worktree removal.
- Before a Git reset or workspace cleanup, show the user the exact target, `git status`, and the `git clean -ndx` preview. Wait for review before running the destructive command. Managed disposable guest resets are covered by standing permission once required evidence is preserved.
- Ask for review before moving the repository or taking actions outside the standing authorization, including destructive changes to unrelated systems, data, or retained evidence. Routine covered Edi or guest operations do not require a separate approval.
- Give delegated tasks these paths and limits explicitly. Do not start delegated work until its reusable lane checkout and run directory are identified.

## Lane checkout and patch handoff

1. Give each lane one reusable Git worktree at `tmp/lanes/G01` through `tmp/lanes/G04` (lane G0N tests on slot `vgpu-round-c0N`), with one writer at a time. Every successor takes over the same directory. Use a detached checkout of the current `src` HEAD and record its full commit ID as the test base. Keep run output in a separate per-run directory under `tmp/`.
2. Test one logical change. Stage the exact files to keep, including new files and deletions. From the lane's repository root, inspect `git status --short` and the staged diff. Account for any unstaged files that affected the test. Export the source change with `git diff --cached --binary --full-index "$base" --` to a patch outside the lane, in the qualification queue under `tmp/`. Record the base, staged tree ID (`git write-tree`), patch SHA-256, prerequisites, test commands and results. Include any replay fixture needed to reproduce the result in the handoff.
3. Verify that applying the exported patch to its recorded base reproduces the staged tree ID. Publish the verified handoff, route it through independent review, and give the sole merger the queue path and patch digest. Review and merge operate on this handoff after the lane is released. The merger applies approved changes individually to current `src` HEAD and reruns the relevant checks before committing. A conflict or changed patch goes back through testing and review.
4. Once the patch and handoff are safely queued, release the lane for reuse without waiting for merge. For evidence-only work, publish the required evidence first. Stop lane processes and check for unfinished files. In the lane checkout, run `git reset --hard "$current_head"`, where `current_head=$(git -C "$workspace/src" rev-parse HEAD)`. Inspect `git clean -ndx`, then run `git clean -fdx` only after confirming the listed ignored and untracked files are disposable. Verify `git rev-parse HEAD` equals `$current_head` and `git status --porcelain --ignored` is empty. Keep all run output outside the lane under `tmp/runs/<lane>/<run-id>/` and delete it at completion.
5. On interruption, leave a short note with the lane, base, outstanding edits and next check. The successor resumes in that lane. Apply the same reuse and cleanup procedure to the reviewer's checkout.
