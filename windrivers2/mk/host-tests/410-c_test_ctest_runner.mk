$(BUILD)/fake-wdk/test_ctest_runner.o: tests/host/test_ctest_runner.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)

$(BUILD)/c_test_ctest_runner: $(BUILD)/fake-wdk/test_ctest_runner.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_ctest_runner
HOST_TEST_CASES += c_test_ctest_runner
C_HOST_TEST_CASES += c_test_ctest_runner
host-test-c_test_ctest_runner = $(BUILD)/c_test_ctest_runner
