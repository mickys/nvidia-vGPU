# SPDX-License-Identifier: MIT
# Run from a private copy of windrivers2 containing an unlisted test_umd source.
# BUILD must contain the compiled c_test_umd_sweep_list from the tree under test.
include mk/tests/umd-sweep.mk

# Exercise the real recipe without rebuilding the Windows prerequisites.
# The list checker still scans the actual mutated tree.
.PHONY: check
check:
	@status=0; $(MAKE) -f "$(firstword $(MAKEFILE_LIST))" MAKE=true WINDOWS_TEST_RUNNER="$(WINDOWS_TEST_RUNNER)" \
	  $(foreach test,$(UMD_SWEEP_TESTS),-o "$(BUILD)/test_umd_$(test).exe") \
	  $(foreach file,osvgpu-wddm-umd.dll hlsl_to_dxbc.exe compiler-abi-probe.exe tessellation_fixtures.exe test_capture_program_compile.exe c_run_umd_sweep c_test_umd_sweep_list,-o "$(BUILD)/$(file)") \
	  umd-sweep || status=$$?; \
	  test "$$status" = 2 && test "$$(cat "$(UMD_SWEEP_DIR)/run/result")" = failed
