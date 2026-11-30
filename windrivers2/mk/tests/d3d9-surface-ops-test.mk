.PHONY: d3d9-surface-ops-test
d3d9-surface-ops-test: $(BUILD)/test_d3d9_surface_ops.exe

$(BUILD)/test_d3d9_surface_ops.exe: tests/test_d3d9_surface_ops.cpp Makefile mk/tests/d3d9-surface-ops-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9
