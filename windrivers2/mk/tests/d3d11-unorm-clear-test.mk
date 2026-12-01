# What ClearRenderTargetView stores in an RGBA8 target, vGPU and WARP (card #238).
.PHONY: d3d11-unorm-clear-test
d3d11-unorm-clear-test: $(BUILD)/test_d3d11_unorm_clear.exe

$(BUILD)/test_d3d11_unorm_clear.exe: tests/test_d3d11_unorm_clear.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-unorm-clear-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi
