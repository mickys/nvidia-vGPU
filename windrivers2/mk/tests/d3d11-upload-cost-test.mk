.PHONY: d3d11-upload-cost-test
d3d11-upload-cost-test: $(BUILD)/test_d3d11_upload_cost.exe

$(BUILD)/test_d3d11_upload_cost.exe: tests/test_d3d11_upload_cost.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-upload-cost-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
