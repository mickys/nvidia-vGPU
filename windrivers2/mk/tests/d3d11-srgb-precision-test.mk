.PHONY: d3d11-srgb-precision-test
d3d11-srgb-precision-test: $(BUILD)/test_d3d11_srgb_precision.exe

$(BUILD)/test_d3d11_srgb_precision.exe: tests/test_d3d11_srgb_precision.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-srgb-precision-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
