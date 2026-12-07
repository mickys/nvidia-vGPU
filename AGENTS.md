# vGPU workspace

## Files and limits

- Use two top-level directories under `~/.t3/worktrees/vgpu-drivers/`: `src/`
  for the Git checkout and `tmp/` for worktrees, builds, caches, captures,
  downloads, and evidence.
- For manual work, use `tmp/runs/<lane>/<run-id>/` for generated output. Set
  `TMPDIR`, `TMP`, `TEMP`, `WINEPREFIX`, caches, logs, and build paths there.
  Use a shared read-only Wine base with private per-run changes. Resolve and
  print output paths before running anything that builds or replays. All
  generated output stays under `tmp/`, including tool-managed output.
- Before a run, record free disk space and the size of shared `tmp/`. Stop
  if the private run exceeds 10 GiB or free space falls below 100 GiB, unless
  the owner reviews new limits. The shared size is for visibility.
- Keep project CPU and memory at or below 85% on each machine. Count active
  and planned guests, QEMU/TPM overhead, builds, and helpers. Record workload
  bounds, measured host load, and available memory. Leave headroom for
  unrelated workloads based on measured usage. Use bounded parallelism and
  reduce concurrency when needed. Recheck admission as workloads change.
- Preserve evidence and remove disposable output when finished or interrupted.
  Limit manual cleanup to the exact private run directory. Keep shared data
  and other runs intact. Before a Git reset or destructive workspace cleanup,
  show the owner the exact target, `git status`, and `git clean -ndx`, then
  wait for review. The coordinator handles managed cleanup through `rounds`.

## Work and review

1. Give each piece of work a card. Keep its board status, findings, and
   evidence current through implementation, review, and completion.
2. Start a worktree with `rounds work start <card>` and use a local per-card
   branch there. Agents write code and tests. The tool builds, gates, installs,
   runs tests, and reports results.
3. Stage the intended changes and run `rounds gate . --card <card>` in the
   worktree. Submit with `rounds submit --title "…" --card <card>`. Attach
   the gate and any required native results to the card for the exact tree.
4. The coordinator owns review, merge, push, and deployment. Use
   `rounds review` to record the verdict, `rounds merge <ref>` to merge,
   and `rounds merge --push` to push. Deploy the merged tool with
   `rounds self install <commit>` and `rounds self deploy-host`.

Iterate quickly and investigate breakage when it occurs. Skip soak tests,
duration tests, and edge-case polish. Keep Windows Update disabled. Derive
D3D9 expectations from Microsoft documentation or a Basic Render capture.
Wine is unsuitable as a D3D9 reference.

## Native lanes and Edi

- Edi runs four guests concurrently, each with one vGPU, 8 GB RAM, and
  2 vCPUs. G01–G04 own slots c01–c04 respectively. Each guest has one
  writer, and shared host changes have one owner.
- The coordinator mints a lane token for the assigned slot. Use that token
  only for `rounds run <tree> --tests <name>[,<name>...] --slot c0N` and
  `rounds child …` on that slot. Use the scheduler for guest operations
  and keep host and guest shells off the lane workflow.
- Native runs require a passing gate. High-risk trees require an accepted
  review or an owner override for that exact tree. Route all overrides
  through the coordinator's override script. The scheduler admits the run,
  leases the slot, installs and verifies the driver, and records the result
  and evidence.
- With all slots idle, the coordinator uses
  `rounds base build --recipe <recipe> --publish`. Pin each deployed
  recipe's parent in Edi's `pinned_bases` before publishing.
- Driver installation requires a cold boot. Shut Windows down cleanly with
  Fast Startup disabled and start a fresh QEMU process. An in-guest reboot
  leaves vGPU state intact and can return Code 43. Keep guest PCI and disk
  addresses stable to preserve Windows device bindings.
- The owner's standing Edi permission covers routine managed project
  operations. Keep unrelated workloads and guest security settings intact.
  Stop affected work on a new NVIDIA Xid, host instability, or uncertain
  guest state. Preserve required evidence before any reset or release.
  Get owner review for operations outside standing authorization, including
  changes to unrelated systems, retained evidence, or moving the repository.
  Treat other paths outside the workspace as read-only unless authorized.
- Virtio balloon statistics report guest memory use. vGPU passthrough pins
  guest RAM, so the balloon cannot reclaim it.

## Driver package and tests

- Build the default package from the worktree with
  `rounds build . --profile default`. Choose other profiles from
  `windrivers2/profiles.toml` when required. The tool publishes the signed
  package under `tmp/artifacts/<key>/`.
- Add the test program under `windrivers2/tests/` and register its executable
  target in `windrivers2/Makefile` using the neighboring test rules. Add a
  `windrivers2/tests/<name>.test.toml` manifest naming the executable,
  build profile, session, precondition, reference, arguments, expected exit,
  judged output, timeout, and card. Declare any required support files.
- Use an existing manifest as a template. See
  [test manifest schema](tools/rounds/DESIGN.md#69-test-manifest-windrivers2testsnametesttoml)
  for reference comparisons and collectors. Gate the staged tree, then pass
  the manifest name to the assigned native lane.
