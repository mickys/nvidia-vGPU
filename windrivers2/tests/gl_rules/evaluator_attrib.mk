.PHONY: test-gl-evaluator-attrib
test-gl-evaluator-attrib: $(BUILD)/test_gl_evaluator_attrib.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_evaluator_attrib.exe

$(BUILD)/test_gl_evaluator_attrib.exe: tests/test_gl_evaluator_attrib.cpp src/um/osvgpu_gl_icd.cpp src/um/osvgpu_gl_icd_abi.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -ldxguid -ld3dcompiler_47 -lgdi32 -luser32
