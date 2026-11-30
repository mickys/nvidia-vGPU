.PHONY: d3d11-opened-surfaces-test
d3d11-opened-surfaces-test: $(BUILD)/test_d3d11_opened_surfaces.exe

$(BUILD)/test_d3d11_opened_surfaces.exe: tests/test_d3d11_opened_surfaces.cpp Makefile mk/tests/d3d11-opened-surfaces-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32
