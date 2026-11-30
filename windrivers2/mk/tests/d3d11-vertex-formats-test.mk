.PHONY: d3d11-vertex-formats-test
d3d11-vertex-formats-test: $(BUILD)/test_d3d11_vertex_formats.exe

$(BUILD)/test_d3d11_vertex_formats.exe: tests/test_d3d11_vertex_formats.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-vertex-formats-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
