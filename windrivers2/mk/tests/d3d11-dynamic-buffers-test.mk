.PHONY: d3d11-dynamic-buffers-test
d3d11-dynamic-buffers-test: $(BUILD)/test_d3d11_dynamic_buffers.exe

$(BUILD)/test_d3d11_dynamic_buffers.exe: tests/test_d3d11_dynamic_buffers.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-dynamic-buffers-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
