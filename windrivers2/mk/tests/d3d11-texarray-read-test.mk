.PHONY: d3d11-texarray-read-test
d3d11-texarray-read-test: $(BUILD)/test_d3d11_texarray_read.exe

$(BUILD)/test_d3d11_texarray_read.exe: tests/test_d3d11_texarray_read.cpp src/um/osvgpu_test_adapter.hpp Makefile mk/tests/d3d11-texarray-read-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ld3dcompiler_47
