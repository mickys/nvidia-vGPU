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
