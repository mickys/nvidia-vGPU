# The OpenedWrite trace lines (cards #199, #233, #262). A UMD sweep run, built
# with the DDI trace on, which the other replays do not use.
$(BUILD)/test_umd_opened_trace.exe: tests/test_umd_opened_trace.c $(UMD_SOURCES) $(UMD_HEADERS) $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/umd-opened-trace.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -DOSVGPU_ENABLE_D3D10_CLEAR=1 -DOSVGPU_DDI_TRACE=1 -DOSVGPU_INTERNAL_RGBA8_4X=1 \
	  -DOSVGPU_EXPERIMENTAL_D3D10_1=$(OSVGPU_EXPERIMENTAL_D3D10_1) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/shader.c src/draw.c src/wire.c -ld3dcompiler_47 -ladvapi32
