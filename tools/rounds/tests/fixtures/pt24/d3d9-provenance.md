# PT-24-6 legacy D3D9 recordings

- `d3d9-376-present-stats-1.{txt,exit}` comes from
  `tmp/runs/G01/376-20261203T101500Z/native/present-stats-1.{txt,exit}`.
  The legacy session waited for Explorer, then ran `test_d3d9_window_ops.exe present-stats`
  in the interactive account with a 300-second deadline. Trial 6376 used
  `OSVGPU_DDI_TRACE=1 OSVGPU_INTERNAL_D3D9_HAL=1`. See that run's
  `session.py`, `session.log`, `native/guest-exe-sha256.txt` and
  `logs/source-and-flags.txt`. The current legacy source adds reference-file
  bookkeeping to this mode. The captured six required creates, 240-present
  loops, screen checks and legacy verdict are the same cases. Timing and
  statistics fields are measurements in this invocation. The fixture
  supports the vGPU manifest and supplies no Microsoft expectation.
  The legacy exit file is empty. Capture the actual process exit during c04.
- `d3d9-368-reference-interactive-1{,-exit}.txt` comes from
  `tmp/runs/G03/368-20261203T104210Z/evidence/` with the `d3d9-368-` prefix
  added. The command was `C:\card368\probe.exe reference 0` in the
  interactive Windows task with the project device disabled. It identified
  Microsoft Basic Render Driver 1414:008c and system d3d10warp.dll.
  This is the #368 reproducer, a different binary from the #242 unbound-stage
  probe. Its exit 1 denotes divergence from the reproducer's historical model.
  The actual pixels are evidence for the overlapping #368 cases only.
- `d3d9-reference-self-test.txt` records an offline invocation of the legacy
  binary built from `10f457f5481a244203c1ece4e8dba81ec6defd0f`.
  It ran without arguments under a private Wine prefix and exited 0.
  It creates no graphics device. The Windows path and identity printed
  are synthetic inputs to the format test.

The captures are normalized to UTF-8 with LF endings and stripped trailing whitespace.
