$(BUILD)/fake-wdk/test_wddm_debug_snapshot.o: tests/host/test_wddm_debug_snapshot.c \
		$(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)

$(BUILD)/c_test_wddm_debug_snapshot: $(BUILD)/fake-wdk/test_wddm_debug_snapshot.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_wddm_debug_snapshot
HOST_TEST_CASES += c_test_wddm_debug_snapshot
C_HOST_TEST_CASES += c_test_wddm_debug_snapshot
host-test-c_test_wddm_debug_snapshot = $(BUILD)/c_test_wddm_debug_snapshot
