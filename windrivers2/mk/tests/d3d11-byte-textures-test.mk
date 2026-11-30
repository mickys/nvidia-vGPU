.PHONY: d3d11-byte-textures-test
d3d11-byte-textures-test: $(BUILD)/test_d3d11_byte_textures.exe

$(BUILD)/test_d3d11_byte_textures.exe: tests/test_d3d11_byte_textures.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-byte-textures-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
