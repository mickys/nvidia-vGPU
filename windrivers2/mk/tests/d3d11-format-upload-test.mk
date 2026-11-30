.PHONY: d3d11-format-upload-test
d3d11-format-upload-test: $(BUILD)/test_d3d11_format_upload.exe

$(BUILD)/test_d3d11_format_upload.exe: tests/test_d3d11_format_upload.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-format-upload-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
