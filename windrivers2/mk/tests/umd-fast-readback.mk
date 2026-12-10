.PHONY: test-umd-fast-readback
test-umd-fast-readback: $(BUILD)/test_fast_readback_0.exe $(BUILD)/test_fast_readback_1.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_fast_readback_0.exe
	$(WINDOWS_TEST_RUNNER) $(BUILD)/test_fast_readback_1.exe

$(addprefix $(BUILD)/test_fast_readback_,0.exe 1.exe): $(BUILD)/test_fast_readback_%.exe: tests/test_fast_readback.c $(UMD_SOURCES) $(UMD_HEADERS) mk/tests/umd-fast-readback.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -DOSVGPU_ENABLE_D3D10_CLEAR=1 -DOSVGPU_INTERNAL_FAST_READBACK=$* \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/shader.c src/draw.c src/wire.c -ld3dcompiler_47 -ladvapi32
