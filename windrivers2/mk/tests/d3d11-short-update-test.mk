# UpdateSubresource with a pitch shorter than a row, D3D11 and D3D10, vGPU and WARP (card #276).
.PHONY: d3d11-short-update-test
d3d11-short-update-test: $(BUILD)/test_d3d11_short_update.exe

$(BUILD)/test_d3d11_short_update.exe: tests/test_d3d11_short_update.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-short-update-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ld3d10 -ldxgi
