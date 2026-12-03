.PHONY: d3d11-srgb-border-test
d3d11-srgb-border-test: $(BUILD)/test_d3d11_srgb_border.exe

$(BUILD)/test_d3d11_srgb_border.exe: tests/test_d3d11_srgb_border.cpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d11-srgb-border-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47
