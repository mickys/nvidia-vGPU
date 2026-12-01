.PHONY: d3d9-max-mip-level-test
d3d9-max-mip-level-test: $(BUILD)/test_d3d9_max_mip_level.exe

$(BUILD)/test_d3d9_max_mip_level.exe: tests/test_d3d9_max_mip_level.cpp Makefile mk/tests/d3d9-max-mip-level-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9 -ldxgi
