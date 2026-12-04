.PHONY: d3d10-present-cost-test
d3d10-present-cost-test: $(BUILD)/test_d3d10_present_cost.exe

$(BUILD)/test_d3d10_present_cost.exe: tests/test_d3d10_present_cost.cpp $(BUILD)/libnative-harness.a mk/tests/d3d10-present-cost-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" $(BUILD)/libnative-harness.a -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -lgdi32 -luser32
