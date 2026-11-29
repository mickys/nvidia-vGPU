# Fragment textures and samplers over linear sampled images: a loader runner and
# the same checks on the ICD with a fake WDDM backend that samples what each draw
# binds. The fixture needs the shader compiler DLLs beside it. Both read the
# tests/spirv/sampled-*.spvasm binaries from the current directory.
.PHONY: vulkan-sampled-native-test
vulkan-sampled-native-test: $(BUILD)/test_vulkan_sampled_native.exe $(BUILD)/test_vulkan_sampled_native_fixture.exe

$(BUILD)/test_vulkan_sampled_native.exe: tests/test_vulkan_sampled_native.cpp Makefile mk/tests/vulkan-sampled-native-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/test_vulkan_sampled_native_fixture.exe: tests/test_vulkan_sampled_native.cpp src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h $(VULKAN_ICD_PARTS) Makefile mk/tests/vulkan-sampled-native-test.mk src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE -DOSVGPU_SAMPLED_FIXTURE -static \
	  -Wl,--no-insert-timestamp -o "$@" "$<" src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid
