# A 2D R32G32B32A32_FLOAT texture read back through a staging one, vGPU and WARP (card #257).
.PHONY: d3d11-rgba32f-staging-test
d3d11-rgba32f-staging-test: $(BUILD)/test_d3d11_rgba32f_staging.exe

$(BUILD)/test_d3d11_rgba32f_staging.exe: tests/test_d3d11_rgba32f_staging.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp Makefile mk/tests/d3d11-rgba32f-staging-test.mk tests/d3d11_resource_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d11 -ldxgi -ld3d9 -ld3d10 -ld3d12 -ldxguid
