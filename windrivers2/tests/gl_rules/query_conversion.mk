.PHONY: test-gl-query-conversion
test-gl-query-conversion: $(BUILD)/test_gl_query_conversion.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_query_conversion.exe

$(BUILD)/test_gl_query_conversion.exe: tests/test_gl_query_conversion.cpp src/um/osvgpu_gl_icd.cpp src/um/osvgpu_gl_icd_abi.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32
