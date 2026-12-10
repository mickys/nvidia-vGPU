# Native check of the D3D12 device built with OSVGPU_INTERNAL_D3D12 (card #27).
.PHONY: d3d12-device-test
d3d12-device-test: $(BUILD)/test_d3d12_device.exe
$(BUILD)/test_d3d12_device.exe: tests/test_d3d12_device.cpp $(BUILD)/libnative-harness.a Makefile mk/tests/d3d12-device-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" $(BUILD)/libnative-harness.a -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid

d3d12-path-probes := $(addprefix $(BUILD)/test_d3d12_,$(addsuffix .exe,root pipeline barrier))
d3d12-device-test: $(d3d12-path-probes)
$(d3d12-path-probes): $(BUILD)/test_d3d12_%.exe: tests/test_d3d12_%.cpp tests/d3d12_path_probe.h $(BUILD)/libnative-harness.a mk/tests/d3d12-device-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" $(BUILD)/libnative-harness.a -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler
