.PHONY: d3d9-alpha-test-test
d3d9-alpha-test-test: $(BUILD)/test_d3d9_alpha_test.exe

$(BUILD)/test_d3d9_alpha_test.exe: tests/test_d3d9_alpha_test.cpp tests/d3d9_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d9-alpha-test-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47
