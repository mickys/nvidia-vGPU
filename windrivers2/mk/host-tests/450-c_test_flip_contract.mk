$(BUILD)/fake-wdk/test_flip_contract.o: tests/host/test_flip_contract.c $(BUILD)/fake-wdk/switch.config
	$(fake-wdk-compile)

$(BUILD)/c_test_flip_contract: $(BUILD)/fake-wdk/test_flip_contract.o $(FAKE_WDK_OBJECTS) $(CTEST_OBJECT)
	$(CC) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_flip_contract
HOST_TEST_CASES += c_test_flip_contract
C_HOST_TEST_CASES += c_test_flip_contract
host-test-c_test_flip_contract = $(BUILD)/c_test_flip_contract
