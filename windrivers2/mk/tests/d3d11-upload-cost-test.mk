.PHONY: d3d11-upload-cost-test
d3d11-upload-cost-test: $(BUILD)/test_d3d11_upload_cost.exe

$(BUILD)/test_d3d11_upload_cost.exe: tests/test_d3d11_upload_cost.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-upload-cost-test.mk tests/d3d11_resource_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d11 -ldxgi -ld3dcompiler_47 -ld3d9 -ld3d10 -ld3d12 -ldxguid
