# VK_EXT_validation_cache: a loader program for the target and a fixture that
# links the ICD with controlled WDDM callbacks (no submission). On a graphics or
# compute queue both read vertex.spv, fragment.spv and compute.spv.
.PHONY: vulkan-validation-cache-test
vulkan-validation-cache-test: $(BUILD)/test_vulkan_validation_cache.exe $(BUILD)/test_vulkan_validation_cache_fixture.exe

$(BUILD)/test_vulkan_validation_cache.exe: tests/test_vulkan_validation_cache.cpp tests/vulkan_limit_gates.hpp Makefile mk/tests/vulkan-validation-cache-test.mk
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_validation_cache_fixture.exe: tests/test_vulkan_validation_cache.cpp tests/vulkan_limit_gates.hpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp src/shader.c include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile mk/tests/vulkan-validation-cache-test.mk
	mkdir -p "$(BUILD)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -static -Wl,--no-insert-timestamp \
	  -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid
