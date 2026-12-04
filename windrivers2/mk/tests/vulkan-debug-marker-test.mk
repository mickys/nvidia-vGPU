# VK_EXT_debug_marker: a loader program for the target and a fixture that links
# the ICD with controlled WDDM callbacks (no submission).
.PHONY: vulkan-debug-marker-test
vulkan-debug-marker-test: $(BUILD)/test_vulkan_debug_marker.exe $(BUILD)/test_vulkan_debug_marker_fixture.exe

$(BUILD)/test_vulkan_debug_marker.exe: tests/test_vulkan_debug_marker.cpp tests/vulkan_limit_gates.hpp Makefile mk/tests/vulkan-debug-marker-test.mk
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/test_vulkan_debug_marker_fixture.exe: tests/test_vulkan_debug_marker.cpp tests/vulkan_limit_gates.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile mk/tests/vulkan-debug-marker-test.mk
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid
