.PHONY: d3d11-srgb-border-test
d3d11-srgb-border-test: $(BUILD)/test_d3d11_srgb_border.exe

$(BUILD)/test_d3d11_srgb_border.exe: tests/test_d3d11_srgb_border.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-srgb-border-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
