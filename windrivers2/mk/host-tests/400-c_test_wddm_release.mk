$(BUILD)/c_test_wddm_release: tests/host/test_wddm_release.c tests/host/package-test.h tests/host/ctest.h $(CTEST_OBJECT)
	mkdir -p $(BUILD)
	$(CC) -std=gnu11 -Wall -Wextra -Werror $(CTEST_LSAN_FLAGS) -o $@ $< $(CTEST_OBJECT)

test test-c: $(BUILD)/c_test_wddm_release
HOST_TEST_CASES += c_test_wddm_release
C_HOST_TEST_CASES += c_test_wddm_release
host-test-c_test_wddm_release = $(BUILD)/c_test_wddm_release
