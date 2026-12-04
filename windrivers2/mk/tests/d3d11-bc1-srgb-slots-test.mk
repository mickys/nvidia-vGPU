# BC1_UNORM_SRGB read at several pixel texture and sampler slots, vGPU and WARP (card #260).
.PHONY: d3d11-bc1-srgb-slots-test
d3d11-bc1-srgb-slots-test: $(BUILD)/test_d3d11_bc1_srgb_slots.exe

$(BUILD)/test_d3d11_bc1_srgb_slots.exe: tests/test_d3d11_bc1_srgb_slots.cpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-bc1-srgb-slots-test.mk tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47
