$(BUILD)/d3d9_suite_650b.exe: tests/d3d9_suite_650b.cpp tests/d3d9_suite_650b_shaders.hpp $(BUILD)/libnative-harness.a mk/tests/d3d9-suite-650b.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -municode -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid

d3d9-shader-frame-tests: $(BUILD)/d3d9_suite_650b.exe
