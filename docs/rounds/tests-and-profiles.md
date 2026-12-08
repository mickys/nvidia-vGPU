# Tests and build profiles

[Back to the index](../rounds-usage.md)

## Add a native test

1. Write the program under `windrivers2/tests/` (for example `test_d3d11_dcomp_device.cpp`). Use the native harness
   (`tests/native_harness/`) so that it prints a final `EXIT <code>` line.
2. Register the executable in `windrivers2/Makefile`, next to the existing test rules:

   ```make
   $(BUILD)/test_d3d11_dcomp_device.exe: tests/test_d3d11_dcomp_device.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
   	mkdir -p $(BUILD)
   	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -fno-exceptions -fno-rtti \
   	  … -o $@ $< "$(BUILD)/libnative-harness.a" -ld3d11 …
   ```

   The `manifests` gate suite checks that `make -n -C windrivers2 BUILD=../../build ../../build/<program>`
   resolves.
3. Add the manifest `windrivers2/tests/<name>.test.toml`. Copy an existing one:

   ```toml
   schema = 1
   name = "d3d11-dcomp-device"              # unique; ^[a-z0-9][a-z0-9_-]{0,63}$
   program = "test_d3d11_dcomp_device.exe"  # path relative to $(BUILD), ends in .exe
   profile = "default"                      # from windrivers2/profiles.toml
   session = "interactive"                  # system | interactive
   reference = "none"                       # warp | basic-render | none (D3D9: never Wine)
   reference_args = []                      # empty: harness default ["--reference", "<kind>"]
   compare = []                             # judged patterns whose lines must equal the reference's
   legacy_exit_line = false                 # true only for probes without a final EXIT line
   precondition = "desktop"                 # none | driver-code0 | desktop
   args = []
   expected_exit = 0
   timeout_s = 300                          # 1..3600
   risk = "user-mode"                       # at least the profile's risk class
   judged = ["^SUMMARY cases=19 failures=0$", "^RESULT dcomp device PASS$"]
   cards = [586]
   cold = false                             # true: never from a snapshot
   steps = []                               # "restart", "soak:<s>", "verifier:<hex>", "trace:<profile>", "run:<name>"
   collectors = []
   # support_files = ["data.bin"]           # optional: plain filenames shipped beside the exe
   ```

4. Add the program to the gate's inventory lists, or the `tool-tests` suite fails. The #586 G02 test needed
   lines in `tools/rounds/crates/rounds-core/tests/test-manifest-make-targets.txt` (and, depending on the case,
   `test-manifest-inventory.txt` or `OTHER_DISPOSITIONS` in `pt24_recorded_verdicts.rs`). These files are under
   `tools/`, so the change gives a new tool ID, and the coordinator deploys it after the merge.
5. Stage, build, gate (see [Builder workflow](builder.md)), then run it on your lane:
   `$R run <tree> --tests <name> --slot c0N`.

### Verdict rules

A test passes only if all of these hold:

1. the exit code equals `expected_exit`;
2. the last non-empty stdout line is exactly `EXIT <expected_exit>` (skipped when `legacy_exit_line = true`);
3. every `judged` regex (Rust `regex` syntax, matched per line, unanchored unless you use `^`/`$`) matches at least
   one stdout line;
4. for each `compare` pattern, the matching lines equal the reference run's lines.

A timeout is `fail`. A test that cannot start, or a reference that fails or misses its judged lines, is `infra`.

### Manifest notes

- Several modes of one program: one manifest per mode, each with its own `name` and `args`. Name them
  `<stem>-<mode>`. Identical `program`+`profile`+`session`+`args`+`reference_args`+`steps` is refused as a
  duplicate.
- `run:<name>` runs another manifest's program first in the same boot. It must share profile and session, cannot
  chain, and a `restart` may not follow it.
- Interactive browser and desktop checks use `qualification = "<variant>"` (`firefox`, `edge-desktop`,
  `desktop-updates`, `display-changes`, `window-drag`, `flip-logon`, `dwm-soak`, `desktop-paint`). See DESIGN 6.9
  for each variant's arguments and collectors.
- The program writes extra output files under `%ROUNDS_OUT_DIR%`. A reference's files are available in
  `%ROUNDS_REFERENCE_DIR%`.
- Take D3D9 expectations from Microsoft documentation or a Basic Render capture, never from Wine.

## Build profiles

Profiles live in `windrivers2/profiles.toml` (26 of them today). Each one has a description, a risk class and
integer switches that are passed to make as `NAME=value`:

```toml
[profile.rgba8-4x-off]
description = "Disable the internal RGBA8 four-sample path"
risk = "kernel-submit"
switches = { OSVGPU_INTERNAL_RGBA8_4X = 0 }
```

```sh
$R build <tree-or-abs-clone-path> --profile default
$R build <tree> --profile rgba8-4x-off
```

- `default` declares no switches, so it gets the Makefile defaults.
- **RGBA8 4x is on in the default build** since #586 (`OSVGPU_INTERNAL_RGBA8_4X ?= 1` in
  `windrivers2/mk/trial-switches.mk`). Use `--profile rgba8-4x-off` to build without it. `rgba8-4x` sets it to
  1 explicitly.
- Other common profiles: `trace` / `trace-off` (`OSVGPU_DDI_TRACE`), `gpummu` / `gpummu-off`, `d3d9-hal` /
  `d3d9-hal-off`, `d3d12-probe`, `d3d12-trace`, `restart-adopt`.
- A profile's `risk` raises the tree's risk class. A run of a high-risk class needs an accepted review or an owner
  override.
- Rules for a new profile: switch names must match `^OSVGPU_(INTERNAL|DIAGNOSTIC|EXPERIMENTAL|ENABLE|TRIAL)_…` (or
  be `OSVGPU_DDI_TRACE` / `OSVGPU_KMD_SYMBOLS`) and be assigned with `?=` in the Makefile or `mk/`. Tool-owned
  variables (`WDDM_DRIVER_VER`, signing, package directory) are refused.
