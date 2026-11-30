.PHONY: d3d11-one-row-pitch-test
d3d11-one-row-pitch-test: $(BUILD)/test_d3d11_one_row_pitch.exe

$(BUILD)/test_d3d11_one_row_pitch.exe: tests/test_d3d11_one_row_pitch.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-one-row-pitch-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d10 -ld3d11 -ldxgi -ldxguid
