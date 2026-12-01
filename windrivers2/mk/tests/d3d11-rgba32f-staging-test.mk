# A 2D R32G32B32A32_FLOAT texture read back through a staging one, vGPU and WARP (card #257).
.PHONY: d3d11-rgba32f-staging-test
d3d11-rgba32f-staging-test: $(BUILD)/test_d3d11_rgba32f_staging.exe

$(BUILD)/test_d3d11_rgba32f_staging.exe: tests/test_d3d11_rgba32f_staging.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-rgba32f-staging-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi
