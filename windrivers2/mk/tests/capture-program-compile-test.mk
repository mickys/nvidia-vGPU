# The screen stream's colour pass through the shader compiler. Run under Wine or
# Windows with the path of an osvgpu-shader-compiler.dll built from the tree.
.PHONY: capture-program-compile-test
capture-program-compile-test: $(BUILD)/test_capture_program_compile.exe

$(BUILD)/test_capture_program_compile.exe: tests/test_capture_program_compile.c src/capture_program.c include/osvgpu/capture_program.h include/osvgpu/compiler.h include/osvgpu/wddm_compute_general_protocol.h src/kmd/osvgpu_wddm_capture_native.inc Makefile mk/tests/capture-program-compile-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -Iinclude -o "$@" tests/test_capture_program_compile.c src/capture_program.c
