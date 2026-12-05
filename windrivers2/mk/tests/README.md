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

Run the offline gate against the prepared tree you want to qualify:

```sh
rounds gate <tree> --suite offline-goals
```

The gate selects goals from the tree's test inventory. Its `umd-sweep` goal
uses the C list checker and replay runner in a private Wine environment.
`make test` also runs the C list checker, which checks that the sweep covers
every UMD replay source, replay binary and draw mode.

The gate verifies the imported driver toolchain before staging its pinned
shader compiler and runtime DLLs. The same pinned compiler supplies the
tessellation export. The sweep builds shader fixtures from `tests/shaders/`
using the toolchain's Windows SDK `d3dcompiler_47.dll`. Trees with compiler
source changes use the pinned DLL until the coordinator imports a toolchain
with the rebuilt compiler.

Check the `umd-sweep` row in `evidence/gate/offline-goals/offline-goals.json`.
A `pass` means the C sweep passed and make exited successfully. A `fail` means
the list checker or a replay reported failure. A `cannot-run` result means the
goal could not produce a usable verdict, for example because a build or fixture
setup failed. A `timeout` means the gate interrupted the goal at its deadline.
The row also links to the goal log.
