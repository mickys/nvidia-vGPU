# Shaders that declare a multisampled texture, through a compiler DLL built from
# the tree (card #188). Run the .exe under Wine or on Windows with the DLL's
# path, beside d3dcompiler_47.dll.
.PHONY: compiler-null-multisample-test
compiler-null-multisample-test: $(BUILD)/test_compiler_null_multisample.exe

$(BUILD)/test_compiler_null_multisample.exe: tests/test_compiler_null_multisample.c include/osvgpu/compiler.h include/osvgpu/shader.h Makefile mk/tests/compiler-null-multisample-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -static -Wl,--no-insert-timestamp -Iinclude -o "$@" tests/test_compiler_null_multisample.c -ld3dcompiler_47 -ldxguid
