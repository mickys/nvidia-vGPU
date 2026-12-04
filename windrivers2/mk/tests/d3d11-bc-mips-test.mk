# Every level of block-linear BC3 and BC1 sRGB chains on the vGPU and WARP (card #329).
.PHONY: d3d11-bc-mips-test
d3d11-bc-mips-test: $(BUILD)/test_d3d11_bc_mips.exe

$(BUILD)/test_d3d11_bc_mips.exe: tests/test_d3d11_bc_mips.cpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-bc-mips-test.mk tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47
