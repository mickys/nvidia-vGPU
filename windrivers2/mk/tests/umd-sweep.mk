# Every UMD replay, with the arguments and files it needs. Fails unless each run
# exits 0, so a merge can require a clean sweep.
#
#   make umd-sweep WINDOWS_TEST_RUNNER=<wine> \
#       UMD_SWEEP_FIXTURES=<dir with geometry/ and tessellation/> \
#       UMD_SWEEP_COMPILER=<dir with the tree's compiler DLL and its runtime DLLs> \
#       UMD_SWEEP_TESS_COMPILER=<compiler DLL with the tessellation export>
#
# tests/run_umd_sweep.py says what each input is. Missing inputs stop the sweep
# with exit status 2; no run is skipped.
UMD_SWEEP_DIR ?= $(BUILD)/umd-sweep
UMD_SWEEP_FIXTURES ?=
UMD_SWEEP_COMPILER ?=
UMD_SWEEP_TESS_COMPILER ?=
UMD_SWEEP_TESTS := draw shader_ownership shader_ownership_geometry tessellation spirv \
    d3d12_adapter d3d9_caps d3d9_context probe_record adapter_record

.PHONY: umd-sweep
umd-sweep: $(UMD_SWEEP_TESTS:%=$(BUILD)/test_umd_%.exe) $(BUILD)/osvgpu-wddm-umd.dll
	$(MAKE) BUILD="$(UMD_SWEEP_DIR)/msaa4x-build" OSVGPU_INTERNAL_RGBA8_4X=1 \
	  "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll"
	python3 tests/run_umd_sweep.py --build "$(BUILD)" \
	  --msaa4x-umd "$(UMD_SWEEP_DIR)/msaa4x-build/osvgpu-wddm-umd.dll" --work "$(UMD_SWEEP_DIR)/run" \
	  --fixtures "$(UMD_SWEEP_FIXTURES)" --compiler "$(UMD_SWEEP_COMPILER)" \
	  --tess-compiler "$(UMD_SWEEP_TESS_COMPILER)" --runner "$(WINDOWS_TEST_RUNNER)"
