.PHONY: d3d9-textured-draw-test
d3d9-textured-draw-test: $(BUILD)/test_d3d9_textured_draw.exe

$(BUILD)/test_d3d9_textured_draw.exe: tests/test_d3d9_textured_draw.cpp tests/d3d9_reference.h tests/d3d9_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d9-textured-draw-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47 -lversion -lbcrypt

.PHONY: d3d9-reference-test
d3d9-reference-test: $(BUILD)/test_d3d9_reference.exe

$(BUILD)/test_d3d9_reference.exe: tests/test_d3d9_reference.cpp tests/d3d9_reference.h tests/d3d9_probe.hpp tests/native_harness/d3d.h tests/native_harness/harness.h $(BUILD)/libnative-harness.a Makefile mk/tests/d3d9-textured-draw-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a" -ld3d9 -ld3d10 -ld3d11 -ld3d12 -ldxgi -ldxguid -ld3dcompiler_47 -lversion -lbcrypt

.PHONY: test-d3d9-reference-format
test-d3d9-reference-format: $(BUILD)/test_d3d9_reference.exe
	timeout 45s $(WINDOWS_TEST_RUNNER) "$<"
