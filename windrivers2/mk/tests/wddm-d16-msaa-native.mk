.PHONY: wddm-d16-msaa-native-test
wddm-d16-msaa-native-test: $(BUILD)/test_wddm_d16_msaa_native.exe

$(BUILD)/test_wddm_d16_msaa_native.exe: tests/test_wddm_d16_msaa_native.cpp $(BUILD)/libnative-harness.a src/um/osvgpu_vulkan_wddm.hpp $(VULKAN_ICD_PARTS) Makefile src/shader.c
	@mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 \
	  -Iinclude -Isrc/um -idirafter "$(SDK_SHARED)" -idirafter /usr/include -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" -x c++ src/shader.c -x none $(BUILD)/libnative-harness.a -lgdi32 -ldxgi -ldxguid
