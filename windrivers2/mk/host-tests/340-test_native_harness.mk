test: $(BUILD)/test_native_harness
HOST_TEST_CASES += test_native_harness
host-test-test_native_harness = "$(BUILD)/test_native_harness"

# The aggregate test-c recipe is owned by PT-37.
test-c: $(BUILD)/test_native_harness
C_HOST_TEST_CASES += test_native_harness

.PHONY: test-native-harness
test-native-harness: $(BUILD)/test_native_harness
	$(host-test-test_native_harness)

$(BUILD)/test_native_harness: tests/native_harness/test_harness.c tests/native_harness/harness.c tests/native_harness/harness.h Makefile mk/host-tests/340-test_native_harness.mk
	@mkdir -p "$(@D)"
	$(CC) -std=c11 -O2 -Wall -Wextra -Werror $(filter %.c,$^) -o "$@"
