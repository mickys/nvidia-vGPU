.PHONY: d3d11-shared-cost-test
d3d11-shared-cost-test: $(BUILD)/test_d3d11_shared_cost.exe

$(BUILD)/test_d3d11_shared_cost.exe: tests/test_d3d11_shared_cost.cpp mk/tests/d3d11-shared-cost-test.mk tests/d3d11_resource_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -O2 -static -municode -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d11 -ldxgi -ldxguid -ld3d9 -ld3d10 -ld3d12
