.PHONY: vulkan-msaa-resolve-native-test
vulkan-msaa-resolve-native-test: $(BUILD)/test_vulkan_msaa_resolve_native.exe

$(BUILD)/test_vulkan_msaa_resolve_native.exe: tests/test_vulkan_msaa_resolve_native.cpp Makefile
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"
