$(BUILD)/fake-wdk/test_d3d12_composed_flip.o: tests/host/test_d3d12_composed_flip.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)

$(BUILD)/c_test_d3d12_composed_flip: $(BUILD)/fake-wdk/test_d3d12_composed_flip.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_d3d12_composed_flip
HOST_TEST_CASES += c_test_d3d12_composed_flip
C_HOST_TEST_CASES += c_test_d3d12_composed_flip
host-test-c_test_d3d12_composed_flip = $(BUILD)/c_test_d3d12_composed_flip
