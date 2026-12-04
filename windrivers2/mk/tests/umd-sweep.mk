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
# The Python sweep runs alongside the bounded C sweep until PT-43. Missing
# inputs leave the verdict absent. tools/umd_sweep.sh reads run/result to
# distinguish a failed replay from a sweep that could not run.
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

$(BUILD)/c_run_umd_sweep: tests/host/run_umd_sweep.c tests/host/ctest.h \
    tests/host/test_umd_sweep_cases.h $(CTEST_OBJECT)
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) $(CTEST_LSAN_FLAGS) -o "$@" $< $(CTEST_OBJECT)

.PHONY: umd-sweep
umd-sweep: $(UMD_SWEEP_TESTS:%=$(BUILD)/test_umd_%.exe) $(BUILD)/osvgpu-wddm-umd.dll \
    $(BUILD)/hlsl_to_dxbc.exe $(BUILD)/compiler-abi-probe.exe $(BUILD)/tessellation_fixtures.exe \
    $(BUILD)/test_capture_program_compile.exe $(BUILD)/c_run_umd_sweep $(BUILD)/c_test_umd_sweep_list
	@rm -f "$(UMD_SWEEP_DIR)/run/result"
	$(MAKE) BUILD="$(UMD_SWEEP_DIR)/msaa4x-build" OSVGPU_INTERNAL_RGBA8_4X=1 \
	  "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll"
	"$(BUILD)/c_test_umd_sweep_list" || { \
	  mkdir -p "$(UMD_SWEEP_DIR)/run" && \
	  printf 'failed\n' > "$(UMD_SWEEP_DIR)/run/result.tmp" && \
	  mv -f "$(UMD_SWEEP_DIR)/run/result.tmp" "$(UMD_SWEEP_DIR)/run/result"; exit 1; }
	python3 tests/run_umd_sweep.py --build "$(BUILD)" \
	  --msaa4x-umd "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll" --work "$(UMD_SWEEP_DIR)/run-python" \
	  --compiler "$(UMD_SWEEP_COMPILER)" --tess-compiler "$(UMD_SWEEP_TESS_COMPILER)" \
	  --d3dcompiler "$(UMD_SWEEP_D3DCOMPILER)" --runner "$(WINDOWS_TEST_RUNNER)" || { \
	    if test -f "$(UMD_SWEEP_DIR)/run-python/result"; then \
	      mkdir -p "$(UMD_SWEEP_DIR)/run" && \
	      cp "$(UMD_SWEEP_DIR)/run-python/result" "$(UMD_SWEEP_DIR)/run/result"; \
	    fi; exit 1; }
	mkdir -p "$(UMD_SWEEP_DIR)/run"
	"$(BUILD)/c_run_umd_sweep" "$(BUILD)" "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll" \
	  "$(UMD_SWEEP_DIR)/run" "$(UMD_SWEEP_COMPILER)" "$(UMD_SWEEP_TESS_COMPILER)" \
	  "$(UMD_SWEEP_D3DCOMPILER)" $(WINDOWS_TEST_RUNNER)
