# maxFramebufferWidth/Height and the viewport limits at 4096: a loader program for
# the target, and a replay through the miniport's encoder with large render targets.
VULKAN_LARGE_RENDER_DEFINES := $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 \
  -DOSVGPU_INTERNAL_LARGE_IMAGE_BACKING=1 -DOSVGPU_INTERNAL_LARGE_RENDER_TARGET=1

.PHONY: vulkan-large-framebuffer-test
vulkan-large-framebuffer-test: $(BUILD)/test_vulkan_large_framebuffer.exe $(BUILD)/test_vulkan_large_framebuffer_fixture.exe

$(BUILD)/test_vulkan_large_framebuffer.exe: tests/test_vulkan_large_framebuffer.cpp Makefile mk/tests/vulkan-large-framebuffer-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<"

$(BUILD)/large_draw.o $(BUILD)/large_wire.o: $(BUILD)/large_%.o: src/%.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/vulkan-large-framebuffer-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Iinclude $(VULKAN_LARGE_RENDER_DEFINES) -c -o "$@" "$<"

$(BUILD)/test_vulkan_large_framebuffer_fixture.exe: tests/test_vulkan_large_framebuffer.cpp $(BUILD)/large_draw.o $(BUILD)/large_wire.o src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile mk/tests/vulkan-large-framebuffer-test.mk src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE $(VULKAN_LARGE_RENDER_DEFINES) \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" \
	  $(BUILD)/large_draw.o $(BUILD)/large_wire.o src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid
