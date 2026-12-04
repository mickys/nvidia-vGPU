# What ClearRenderTargetView stores in an RGBA8 target, vGPU and WARP (card #238).
.PHONY: d3d11-unorm-clear-test
d3d11-unorm-clear-test: $(BUILD)/test_d3d11_unorm_clear.exe

$(BUILD)/test_d3d11_unorm_clear.exe: tests/test_d3d11_unorm_clear.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-unorm-clear-test.mk tests/d3d11_resource_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d11 -ldxgi -ld3d9 -ld3d10 -ld3d12 -ldxguid
