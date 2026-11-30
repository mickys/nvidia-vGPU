.PHONY: d3d11-aperture-pressure-test
d3d11-aperture-pressure-test: $(BUILD)/test_d3d11_aperture_pressure.exe

$(BUILD)/test_d3d11_aperture_pressure.exe: tests/test_d3d11_aperture_pressure.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-aperture-pressure-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ldxguid
