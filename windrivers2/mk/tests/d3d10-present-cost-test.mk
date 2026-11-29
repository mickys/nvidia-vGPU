.PHONY: d3d10-present-cost-test
d3d10-present-cost-test: $(BUILD)/test_d3d10_present_cost.exe

$(BUILD)/test_d3d10_present_cost.exe: tests/test_d3d10_present_cost.cpp mk/tests/d3d10-present-cost-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -O2 -static -municode -Wl,--no-insert-timestamp -o "$@" "$<" -ld3d10 -ldxgi -ldxguid -lgdi32 -luser32
