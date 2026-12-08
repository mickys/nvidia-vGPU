# SPDX-License-Identifier: MIT
# Run from windrivers2 with an absolute private BUILD and
# UMD_SWEEP_DIR. Build the two C executables with the normal Makefile first.
include mk/tests/umd-sweep.mk

standins := $(UMD_SWEEP_TESTS:%=test_umd_%.exe) osvgpu-wddm-umd.dll hlsl_to_dxbc.exe \
  compiler-abi-probe.exe tessellation_fixtures.exe test_capture_program_compile.exe
skip_build := $(foreach file,$(standins) c_run_umd_sweep c_test_umd_sweep_list,-o "$(BUILD)/$(file)")
sweep_make = $(MAKE) -f "$(firstword $(MAKEFILE_LIST))" WINDOWS_TEST_RUNNER="$(WINDOWS_TEST_RUNNER)" $(skip_build)

# In a private tree with an unlisted test_umd source, the failed list check
# must publish its verdict even if the subsequent 4x build would fail.
.PHONY: check
check:
	@status=0; $(sweep_make) MAKE=false umd-sweep || status=$$?; \
	  test "$$status" = 2 && test "$$(cat "$(UMD_SWEEP_DIR)/run/result")" = failed

# Use the C recipe with a fake Wine loader and the gate's compiler inputs.
.PHONY: replay
replay:
	mkdir -p "$(UMD_SWEEP_DIR)/pass/rgba8-4x-off-build" "$(UMD_SWEEP_DIR)/fail/rgba8-4x-off-build" \
	  "$(UMD_SWEEP_DIR)/cannot-run/rgba8-4x-off-build" "$(UMD_SWEEP_DIR)/cannot-run/run"
	touch $(foreach file,$(standins),"$(BUILD)/$(file)") \
	  $(foreach mode,pass fail cannot-run,"$(UMD_SWEEP_DIR)/$(mode)/rgba8-4x-off-build/osvgpu-wddm-umd.dll")
	$(sweep_make) MAKE=true UMD_SWEEP_DIR="$(UMD_SWEEP_DIR)/pass" umd-sweep > "$(UMD_SWEEP_DIR)/pass.log" 2>&1
	test "$$(cat "$(UMD_SWEEP_DIR)/pass/run/result")" = passed
	sed -n 's/^CASE \(test_umd_.*\|test_capture_program_compile\) PASS$$/\1=0/p' "$(UMD_SWEEP_DIR)/pass.log" > "$(UMD_SWEEP_DIR)/cases"
	sed -n '/^test_/p' ../tools/rounds/tests/fixtures/umd-sweep-verdicts.txt | cmp - "$(UMD_SWEEP_DIR)/cases"
	@status=0; UMD_SWEEP_FAKE_REJECT=test_umd_counters.exe $(sweep_make) MAKE=true \
	  UMD_SWEEP_DIR="$(UMD_SWEEP_DIR)/fail" umd-sweep > "$(UMD_SWEEP_DIR)/fail.log" 2>&1 || status=$$?; \
	  test "$$status" = 2 && test "$$(cat "$(UMD_SWEEP_DIR)/fail/run/result")" = failed
	printf 'passed\n' > "$(UMD_SWEEP_DIR)/cannot-run/run/result"
	@status=0; $(sweep_make) MAKE=true UMD_SWEEP_DIR="$(UMD_SWEEP_DIR)/cannot-run" \
	  UMD_SWEEP_D3DCOMPILER="$(UMD_SWEEP_DIR)/absent.dll" umd-sweep \
	  > "$(UMD_SWEEP_DIR)/cannot-run.log" 2>&1 || status=$$?; \
	  test "$$status" = 2 && test ! -e "$(UMD_SWEEP_DIR)/cannot-run/run/result"
