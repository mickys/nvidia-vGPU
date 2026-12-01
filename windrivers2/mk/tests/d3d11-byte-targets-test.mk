# Guest comparison of A8 and R8 render targets with WARP (card #206).
.PHONY: d3d11-byte-targets-test
d3d11-byte-targets-test: $(BUILD)/test_d3d11_byte_targets.exe

$(BUILD)/test_d3d11_byte_targets.exe: tests/test_d3d11_byte_targets.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_d3d11_draw_replay.hpp Makefile mk/tests/d3d11-byte-targets-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47 -ld2d1 -ldwrite
