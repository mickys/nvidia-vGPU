# Colours read through B8G8R8A8 and B8G8R8X8 input elements, vGPU against WARP (card #363).
.PHONY: d3d11-bgra-vertex-test
d3d11-bgra-vertex-test: $(BUILD)/test_d3d11_bgra_vertex.exe

$(BUILD)/test_d3d11_bgra_vertex.exe: tests/test_d3d11_bgra_vertex.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-bgra-vertex-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
