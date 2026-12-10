# The offline-goals gate supplies the verified toolchain compiler inputs and
# private Wine runner for this target. See README.md.
#
# The C sweep builds shader fixtures from tests/shaders/ during the run.
# The gate reads run/result to distinguish failed checks from setup failures,
# which leave the verdict absent.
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
	"$(BUILD)/c_test_umd_sweep_list" || { \
	  mkdir -p "$(UMD_SWEEP_DIR)/run" && \
	  printf 'failed\n' > "$(UMD_SWEEP_DIR)/run/result.tmp" && \
	  mv -f "$(UMD_SWEEP_DIR)/run/result.tmp" "$(UMD_SWEEP_DIR)/run/result"; exit 1; }
	$(MAKE) BUILD="$(UMD_SWEEP_DIR)/rgba8-4x-off-build" OSVGPU_INTERNAL_RGBA8_4X=0 \
	  "$(UMD_SWEEP_DIR)/rgba8-4x-off-build/osvgpu-wddm-umd.dll"
	mkdir -p "$(UMD_SWEEP_DIR)/run"
	"$(BUILD)/c_run_umd_sweep" "$(BUILD)" "$(UMD_SWEEP_DIR)/rgba8-4x-off-build/osvgpu-wddm-umd.dll" \
	  "$(UMD_SWEEP_DIR)/run" "$(UMD_SWEEP_COMPILER)" "$(UMD_SWEEP_TESS_COMPILER)" \
	  "$(UMD_SWEEP_D3DCOMPILER)" $(WINDOWS_TEST_RUNNER)

# Point-position oracle for push streams from the private tessellation replay.
# TESS_REFERENCE_SRC is the pinned Mesa src/ with Microsoft's reference source.
TESS_REFERENCE_SRC ?=
TESS_REFERENCE_DIR = $(TESS_REFERENCE_SRC)/gallium/auxiliary/tessellator
TESS_REPLAY_DIR ?= $(BUILD)

.PHONY: test-tessellation-reference
test-tessellation-reference:
	test -f "$(TESS_REFERENCE_DIR)/tessellator.cpp"
	@mkdir -p "$(BUILD)"
	$(CXX) -std=c++17 -Wall -Wextra -Werror -Wno-shift-negative-value -I"$(TESS_REFERENCE_SRC)" -I"$(TESS_REFERENCE_DIR)" \
	  -o "$(BUILD)/test_tessellation_reference" tests/host/test_tessellation_reference.cpp \
	  "$(TESS_REFERENCE_DIR)/tessellator.cpp"
	"$(BUILD)/test_tessellation_reference" "$(TESS_REPLAY_DIR)/triangle" "$(TESS_REPLAY_DIR)/quad" "$(TESS_REPLAY_DIR)/isoline"
