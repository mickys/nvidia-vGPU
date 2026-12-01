# Every UMD replay, with the arguments and files it needs. Fails unless each run
# exits 0, so a merge can require a clean sweep. tools/umd_sweep.sh runs this
# target with the compilers it builds and a private Wine; see README.md here.
#
#   make umd-sweep WINDOWS_TEST_RUNNER=<wine> \
#       UMD_SWEEP_COMPILER=<dir with the tree's compiler DLL and its runtime DLLs> \
#       UMD_SWEEP_TESS_COMPILER=<compiler DLL with the tessellation export> \
#       UMD_SWEEP_D3DCOMPILER=<Microsoft's d3dcompiler_47.dll, from the SDK>
#
# The shader fixtures are built from tests/shaders/ during the run.
# tests/run_umd_sweep.py says what each input is. Missing inputs stop the sweep;
# no run is skipped. make reports every failure as 2: tools/umd_sweep.sh tells a
# failed run (1) from a sweep that could not run (2).
UMD_SWEEP_DIR ?= $(BUILD)/umd-sweep
UMD_SWEEP_COMPILER ?=
UMD_SWEEP_TESS_COMPILER ?=
UMD_SWEEP_D3DCOMPILER ?=
UMD_SWEEP_TESTS := draw shader_ownership shader_ownership_geometry tessellation spirv \
    d3d12_adapter d3d12_device d3d9_caps d3d9_context probe_record adapter_record \
    counters format_query multisample_query compiler_reload opened_trace d3d11_table

$(BUILD)/test_umd_compiler_reload.exe: tests/test_umd_compiler_reload.c $(UMD_SOURCES) $(UMD_HEADERS) $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/umd-sweep.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude \
	  -DD3D_UMD_INTERFACE_VERSION=$(OSVGPU_D3D_UMD_INTERFACE_VERSION) \
	  -DOSVGPU_ENABLE_D3D10_CLEAR=1 -DOSVGPU_DDI_TRACE=0 \
	  -DOSVGPU_EXPERIMENTAL_D3D10_1=$(OSVGPU_EXPERIMENTAL_D3D10_1) \
	  -idirafter "$(WDK_UM)" -idirafter "$(SDK_UM)" \
	  -idirafter "$(WDK_SHARED)" -idirafter "$(SDK_SHARED)" \
	  -o $@ $< src/shader.c src/draw.c src/wire.c -ld3dcompiler_47 -ladvapi32

$(BUILD)/hlsl_to_dxbc.exe: tools/hlsl_to_dxbc.c Makefile mk/tests/umd-sweep.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -idirafter "$(SDK_UM)" -idirafter "$(SDK_SHARED)" -o $@ $<

$(BUILD)/tessellation_fixtures.exe: tools/tessellation_fixtures.c src/compiler/osvgpu_tessellation.h include/osvgpu/compiler.h Makefile mk/tests/umd-sweep.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -Iinclude -o $@ $<

.PHONY: umd-sweep
umd-sweep: $(UMD_SWEEP_TESTS:%=$(BUILD)/test_umd_%.exe) $(BUILD)/osvgpu-wddm-umd.dll \
    $(BUILD)/hlsl_to_dxbc.exe $(BUILD)/compiler-abi-probe.exe $(BUILD)/tessellation_fixtures.exe \
    $(BUILD)/test_capture_program_compile.exe
	$(MAKE) BUILD="$(UMD_SWEEP_DIR)/msaa4x-build" OSVGPU_INTERNAL_RGBA8_4X=1 \
	  "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll"
	python3 tests/run_umd_sweep.py --build "$(BUILD)" \
	  --msaa4x-umd "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll" --work "$(UMD_SWEEP_DIR)/run" \
	  --compiler "$(UMD_SWEEP_COMPILER)" --tess-compiler "$(UMD_SWEEP_TESS_COMPILER)" \
	  --d3dcompiler "$(UMD_SWEEP_D3DCOMPILER)" --runner "$(WINDOWS_TEST_RUNNER)"
