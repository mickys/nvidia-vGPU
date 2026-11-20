# vGPU workspace

Use exactly two top-level directories under `~/.t3/worktrees/vgpu-drivers/` on this machine.

- `src/` is the Git checkout. Put source, tests, and project documentation intended for Git here.
- `tmp/` is the only location for generated files and working data. Put build outputs, caches, downloads, logs, Wine prefixes, captures, qualification artifacts, and temporary checkouts here. Set `TMPDIR`, `TMP`, and `TEMP` to a per-run directory inside it. Configure tool-specific output and cache paths there as well.

Apply this layout to every delegated build, replay, review, and merge. Check the actual output paths of tools and scripts before running them. Use a shared read-only Wine base with private per-run changes. Remove disposable files when the run finishes or is interrupted.

Keep the combined resource use of all project jobs within 50% of the machine. Apply the CPU and memory limits to the jobs together. Check disk space before large runs and clean up after them.
