$(BUILD)/fake-wdk/test_preempt_recorder.o: tests/host/test_preempt_recorder.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile) -pthread

$(BUILD)/c_test_preempt_recorder: $(BUILD)/fake-wdk/test_preempt_recorder.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -pthread -o $@ $^

test test-c: $(BUILD)/c_test_preempt_recorder
HOST_TEST_CASES += c_test_preempt_recorder
C_HOST_TEST_CASES += c_test_preempt_recorder
host-test-c_test_preempt_recorder = $(BUILD)/c_test_preempt_recorder
