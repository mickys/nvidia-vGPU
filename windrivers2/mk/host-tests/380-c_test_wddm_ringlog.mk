$(BUILD)/fake-wdk/test_wddm_ringlog.o: tests/host/test_wddm_ringlog.c \
		src/um/osvgpu_ringlog_snapshot.h $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile) -pthread

$(BUILD)/c_test_wddm_ringlog: $(BUILD)/fake-wdk/test_wddm_ringlog.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -pthread -o $@ $^

test test-c: $(BUILD)/c_test_wddm_ringlog
HOST_TEST_CASES += c_test_wddm_ringlog
C_HOST_TEST_CASES += c_test_wddm_ringlog
host-test-c_test_wddm_ringlog = $(BUILD)/c_test_wddm_ringlog
