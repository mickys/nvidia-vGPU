# VK_KHR_synchronization2: a loader program for the target. It uses the harness
# of the compute synchronization runner and the same compute.spv.
.PHONY: vulkan-synchronization2-native-test
vulkan-synchronization2-native-test: $(BUILD)/test_vulkan_synchronization2.exe

$(BUILD)/test_vulkan_synchronization2.exe: tests/test_vulkan_synchronization2.cpp tests/test_vulkan_compute_sync_native.cpp tests/vulkan_limit_gates.hpp Makefile mk/tests/vulkan-synchronization2-native-test.mk
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"
