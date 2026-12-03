.PHONY: d3d9-window-ops-test
d3d9-window-ops-test: $(BUILD)/test_d3d9_window_ops.exe

$(BUILD)/test_d3d9_window_ops.exe: tests/test_d3d9_window_ops.cpp tests/d3d9_reference.h Makefile mk/tests/d3d9-window-ops-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d9 -lversion -lbcrypt -lgdi32 -luser32
