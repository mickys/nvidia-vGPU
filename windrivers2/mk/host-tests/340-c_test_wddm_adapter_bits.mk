$(BUILD)/c_test_wddm_adapter_bits: tests/host/test_wddm_adapter_bits.c tests/host/ctest.h $(CTEST_OBJECT)
	mkdir -p $(BUILD)
	$(CC) $(FAKE_WDK_CFLAGS) $(CTEST_LSAN_FLAGS) -o $@ $< $(CTEST_OBJECT)

test: $(BUILD)/c_test_wddm_adapter_bits
test-c: $(BUILD)/c_test_wddm_adapter_bits
HOST_TEST_CASES += c_test_wddm_adapter_bits
C_HOST_TEST_CASES += c_test_wddm_adapter_bits
host-test-c_test_wddm_adapter_bits = $(BUILD)/c_test_wddm_adapter_bits
