# One file per native test target

`windrivers2/Makefile` includes every `mk/tests/*.mk`, in name order. Put a new native test target in its own file
here, so that two changes do not insert rules at the same place in the Makefile.

A file can use the Makefile's variables (`$(BUILD)`, `$(WINCC)`, `$(WINCXX)`, `$(VULKAN_HEADERS)`,
`$(VULKAN_ICD_PARTS)` and so on). Paths are relative to `windrivers2/`. Where a rule in the Makefile lists `Makefile`
as a prerequisite, list the file itself too. For example, `mk/tests/vulkan-example-native-test.mk`:

```make
.PHONY: vulkan-example-native-test
vulkan-example-native-test: $(BUILD)/test_vulkan_example_native.exe

$(BUILD)/test_vulkan_example_native.exe: tests/test_vulkan_example_native.cpp Makefile mk/tests/vulkan-example-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" -static -Wl,--no-insert-timestamp -o "$@" "$<"
```

A file here only adds targets. Feature switches and shared variables stay in the Makefile.

A script that finds test targets by reading the Makefile must read these files too, for example
`grep -ho '^vulkan[a-z0-9-]*-test:' Makefile mk/tests/*.mk`.

## The UMD sweep

`make umd-sweep` runs every `test_umd_*` replay and every `test_umd_draw` mode
and fails unless all exit 0; none is left out. A change to the user-mode driver
is merged only with a clean sweep. `make test` fails if a replay source, a
replay binary built by any rule, or a draw mode is not in the sweep.

`tools/umd_sweep.sh` runs it: it builds the tree's shader compiler, and a second
copy that exports the private tessellation compiler, then runs the target inside
a private mount namespace over a read-only Wine tree. The shader fixtures are
built during the run from `tests/shaders/`; no binary is stored in the
repository. It needs root, and these from outside the repository:

| Option | What |
|---|---|
| `--wine-base` | an extracted Wine 64-bit tree (`usr/lib/wine`, `usr/share/wine`) |
| `--mesa-build` | a Mesa cross-build that has linked the shader compiler once |
| `--runtime-dlls` | `libvkd3d-shader-1.dll`, `libgcc_s_seh-1.dll`, `libwinpthread-1.dll` |
| `--d3dcompiler` | the Windows SDK's redistributable `d3dcompiler_47.dll` (x64) |
| after `--` | the Makefile's header variables (`SDK_UM`, `WDK_UM`, ...) |

On this workstation, from the checkout to test, with a new work directory:

```sh
T=~/.t3/worktrees/vgpu-drivers/tmp/runs
wdk=$T/G03/api-d3d11-compute-scheduler-01/dependencies/wdk/c/Include/10.0.26100.0
sdk=$T/G04/api-merge-003/extract
windrivers2/tools/umd_sweep.sh \
    --work $T/MERGER/<run-id>/sweep --slice vgpuwork.slice \
    --wine-base $T/G02/api-merge-004/extract/wine \
    --mesa-build $T/G03/release-357/compiler/mesa-nak-windows \
    --runtime-dlls $T/G03/release-357c/iso-stage/wddm \
    --d3dcompiler $sdk/sdk/c/Redist/D3D/x64/d3dcompiler_47.dll \
    -- SDK_SHARED=$T/G04/api-review-042/deps/sdk-shared \
    SDK_UM=$sdk/sdk/c/Include/10.0.26100.0/um WDK_UM=$sdk/wdk/c/Include/10.0.26100.0/um \
    WDK_SHARED=$wdk/shared WDK_KM=$wdk/km \
    WDK_KM_LIB=$T/G04/api-review-042/deps/wdk/c/Lib/10.0.26100.0/km/x64
```

A clean run ends with `SUITE run_umd_sweep total=40 passed=40 failed=0`. Exit status of
`umd_sweep.sh`:

| Status | Meaning |
|---|---|
| 0 | every run passed |
| 1 | the tree failed the sweep: a run failed or timed out, or a replay or mode is not listed |
| 2 | the sweep could not run: wrong usage, a missing input, a compiler, test or fixture build that failed, or a runner error |

Calling `make umd-sweep` directly gives make's status, which is 2 for both kinds
of failure. C replay logs are in `<work>/build/umd-sweep/run/logs/` and
legacy Python logs are in `<work>/build/umd-sweep/run-python/logs/`. The
toolchain directories are shared and must be kept.
