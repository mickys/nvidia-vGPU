.PHONY: d3d11-large-upload-test
d3d11-large-upload-test: $(BUILD)/test_d3d11_large_upload.exe

$(BUILD)/test_d3d11_large_upload.exe: tests/test_d3d11_large_upload.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-large-upload-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
