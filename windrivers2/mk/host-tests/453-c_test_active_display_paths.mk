$(BUILD)/host/active-display-collector.o: tests/host/fake-display/collector.cpp \
		tests/host/fake-display/windows.h src/um/osvgpu_active_display_paths.cpp src/um/osvgpu_active_display_paths.h
	@mkdir -p "$(@D)"
	$(CXX) -std=c++17 -Wall -Wextra -Werror -Itests/host/fake-display -c -o $@ $<

$(BUILD)/host/active-display-cases.o: tests/host/test_active_display_paths.c \
		tests/host/fake-display/windows.h tests/host/ctest.h
	@mkdir -p "$(@D)"
	$(CC) -std=gnu11 -Wall -Wextra -Werror -Itests/host/fake-display -c -o $@ $<

$(BUILD)/c_test_active_display_paths: $(BUILD)/host/active-display-cases.o \
		$(BUILD)/host/active-display-collector.o $(CTEST_OBJECT)
	$(CXX) $(CTEST_LSAN_FLAGS) -o $@ $^

test test-c: $(BUILD)/c_test_active_display_paths
HOST_TEST_CASES += c_test_active_display_paths
C_HOST_TEST_CASES += c_test_active_display_paths
host-test-c_test_active_display_paths = $(BUILD)/c_test_active_display_paths
