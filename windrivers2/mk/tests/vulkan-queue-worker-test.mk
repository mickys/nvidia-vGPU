# The queue worker on the ICD with a fake WDDM backend whose compute completions
# are gated. Run with the tests/spirv/compute.spvasm binary.
.PHONY: vulkan-queue-worker-test
vulkan-queue-worker-test: $(BUILD)/test_vulkan_queue_worker_fixture.exe

$(BUILD)/test_vulkan_queue_worker_fixture.exe: tests/test_vulkan_queue_worker.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile mk/tests/vulkan-queue-worker-test.mk src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_VULKAN_TEST_COMPUTE=1 -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid
