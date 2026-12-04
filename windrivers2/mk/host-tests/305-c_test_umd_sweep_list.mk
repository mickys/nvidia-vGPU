# Host-only inventory check. The replay itself needs Windows binaries and
# compiler inputs, so it remains under mk/tests/umd-sweep.mk.
$(BUILD)/c_test_umd_sweep_list: tests/host/test_umd_sweep_list.c \
        tests/host/test_umd_sweep_cases.h tests/host/ctest.h $(CTEST_OBJECT)
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) $(CTEST_LSAN_FLAGS) -o "$@" $< $(CTEST_OBJECT)

test: $(BUILD)/c_test_umd_sweep_list
# Compile the replay runner here to catch host compiler regressions.
test-c: $(BUILD)/c_test_umd_sweep_list $(BUILD)/c_run_umd_sweep
HOST_TEST_CASES += c_test_umd_sweep_list
C_HOST_TEST_CASES += c_test_umd_sweep_list
host-test-c_test_umd_sweep_list = "$(BUILD)/c_test_umd_sweep_list"
