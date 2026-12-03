.PHONY: d3d11-mip-upload-test
d3d11-mip-upload-test: $(BUILD)/test_d3d11_mip_upload.exe

$(BUILD)/test_d3d11_mip_upload.exe: tests/test_d3d11_mip_upload.cpp src/um/osvgpu_test_adapter.hpp src/um/osvgpu_test_phase_log.hpp include/osvgpu/umd_protocol.h include/osvgpu/escape.h Makefile mk/tests/d3d11-mip-upload-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47 -ladvapi32
