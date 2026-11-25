.PHONY: test-gl-pixels
test-gl-pixels: $(BUILD)/test_gl_draw_pixels.exe $(BUILD)/test_gl_copy_pixels.exe $(BUILD)/test_gl_feedback_edges.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_draw_pixels.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_copy_pixels.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_gl_feedback_edges.exe

$(BUILD)/test_gl_draw_pixels.exe: tests/test_gl_draw_pixels.cpp src/um/osvgpu_gl_icd.cpp src/um/osvgpu_gl_icd_abi.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid

$(BUILD)/test_gl_copy_pixels.exe: tests/test_gl_copy_pixels.cpp src/um/osvgpu_gl_icd.cpp src/um/osvgpu_gl_icd_abi.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid

$(BUILD)/test_gl_feedback_edges.exe: tests/test_gl_feedback_edges.cpp src/um/osvgpu_gl_icd.cpp src/um/osvgpu_gl_icd_abi.h
	mkdir -p $(BUILD)
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-cast-function-type -static -fno-exceptions -fno-rtti -o $@ $< -ld3d11 -ldxgi -lgdi32 -ldxguid
