.PHONY: d3d11-cube-readback-test
d3d11-cube-readback-test: $(BUILD)/test_d3d11_cube_readback.exe
$(BUILD)/test_d3d11_cube_readback.exe: tests/test_d3d11_cube_readback.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-cube-readback-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
