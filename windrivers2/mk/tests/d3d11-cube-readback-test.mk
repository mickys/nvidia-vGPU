.PHONY: d3d11-cube-readback-test
d3d11-cube-readback-test: $(BUILD)/test_d3d11_cube_readback.exe
$(BUILD)/test_d3d11_cube_readback.exe: tests/test_d3d11_cube_readback.cpp tests/d3d11_picture_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d11-cube-readback-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" $(filter %.cpp %.a,$^) -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47
