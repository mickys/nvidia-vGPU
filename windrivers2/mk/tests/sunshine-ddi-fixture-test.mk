.PHONY: test-sunshine-ddi
SUNSHINE_D3DCOMPILER ?= $(if $(ROUNDS_DRIVER_TOOLCHAIN),$(ROUNDS_DRIVER_TOOLCHAIN)/d3dcompiler/d3dcompiler_47.dll)
# Older gate runners only wrap the GL goals. Use their private Xvfb helper
# here when the gate has not already supplied a display.
sunshine-ddi-xrun = $(if $(and $(ROUNDS_BUILD_SCRATCH),$(if $(DISPLAY),,1)),osvgpu-xrun --)
test-sunshine-ddi: $(BUILD)/test_sunshine_ddi.exe $(addprefix $(BUILD)/,$(OSVGPU_COMPILER_DLLS))
	@test -f "$(SUNSHINE_D3DCOMPILER)" || { echo "Set SUNSHINE_D3DCOMPILER to the Microsoft D3DCompiler 47 DLL" >&2; exit 1; }
	cp "$(SUNSHINE_D3DCOMPILER)" "$(BUILD)/d3dcompiler_47.dll"
	WINEDLLOVERRIDES='d3dcompiler_47=n;$(WINEDLLOVERRIDES)' $(sunshine-ddi-xrun) $(WINDOWS_TEST_RUNNER) "$<" --warp

$(BUILD)/sunshine_ddi_fixture.obj: tests/sunshine_ddi_fixture.c tests/sunshine_ddi_fixture.h $(UMD_SOURCES) $(UMD_HEADERS) $(DRAW_INTERNAL_HEADERS) mk/tests/sunshine-ddi-fixture-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude 	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) 	  -DOSVGPU_ENABLE_D3D10_CLEAR=1 -DOSVGPU_INTERNAL_D3D11_DDI=1 	  -DOSVGPU_INTERNAL_D3D11_FL11=1 -DOSVGPU_INTERNAL_PLANE_VIEWS=1 	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" 	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" 	  -o "$@" -c $<

$(BUILD)/sunshine_ddi_draw.obj: src/draw.c $(DRAW_INTERNAL_HEADERS) include/osvgpu/plane_views.h mk/tests/sunshine-ddi-fixture-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -DOSVGPU_INTERNAL_PLANE_VIEWS=1 -c -o "$@" $<

$(BUILD)/sunshine_ddi_shader.obj $(BUILD)/sunshine_ddi_wire.obj: $(BUILD)/sunshine_ddi_%.obj: src/%.c include/osvgpu/shader.h include/osvgpu/wire.h mk/tests/sunshine-ddi-fixture-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Wall -Wextra -Werror -Iinclude -c -o "$@" $<

$(BUILD)/test_sunshine_ddi.exe: tests/sunshine_shaders_681.cpp tests/sunshine_shaders_681_dxbc.inc tests/sunshine_ddi_fixture.h $(BUILD)/sunshine_ddi_fixture.obj $(BUILD)/sunshine_ddi_draw.obj $(BUILD)/sunshine_ddi_shader.obj $(BUILD)/sunshine_ddi_wire.obj mk/tests/sunshine-ddi-fixture-test.mk
	$(WINCXX) -std=c++17 -O2 -Wall -Wextra -Werror -static -DOSVGPU_SUNSHINE_DDI_FIXTURE=1 	  -o "$@" $< $(filter %.obj,$^) -ld3d11 -ldxgi -ld3dcompiler_47 -ldxguid -ladvapi32
