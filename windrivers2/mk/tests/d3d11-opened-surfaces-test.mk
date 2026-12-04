.PHONY: d3d11-opened-surfaces-test
d3d11-opened-surfaces-test: $(BUILD)/test_d3d11_opened_surfaces.exe

$(BUILD)/test_d3d11_opened_surfaces.exe: tests/test_d3d11_opened_surfaces.cpp Makefile mk/tests/d3d11-opened-surfaces-test.mk tests/d3d11_resource_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d11 -ldxgi -ldxguid -lgdi32 -luser32 -ld3d9 -ld3d10 -ld3d12
