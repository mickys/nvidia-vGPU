$(BUILD)/c_test_wddm_delivery: tests/host/test_wddm_delivery.c tests/host/package-test.h tests/host/ctest.h $(CTEST_OBJECT)
	mkdir -p $(BUILD)
	$(CC) -std=gnu11 -Wall -Wextra -Werror $(CTEST_LSAN_FLAGS) -o $@ $< $(CTEST_OBJECT)

test test-c: $(BUILD)/c_test_wddm_delivery
HOST_TEST_CASES += c_test_wddm_delivery
C_HOST_TEST_CASES += c_test_wddm_delivery
host-test-c_test_wddm_delivery = $(BUILD)/c_test_wddm_delivery
