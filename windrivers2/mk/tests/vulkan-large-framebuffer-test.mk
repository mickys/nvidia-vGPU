# maxFramebufferWidth/Height and the viewport limits at 4096: a loader program for
# the target, and a replay through the miniport's encoder with large render targets.
VULKAN_LARGE_RENDER_DEFINES := $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 \
  -DOSVGPU_INTERNAL_LARGE_IMAGE_BACKING=1 -DOSVGPU_INTERNAL_LARGE_RENDER_TARGET=1

.PHONY: vulkan-large-framebuffer-test
vulkan-large-framebuffer-test: $(BUILD)/test_vulkan_large_framebuffer.exe $(BUILD)/test_vulkan_large_framebuffer_fixture.exe

$(BUILD)/test_vulkan_large_framebuffer.exe: tests/test_vulkan_large_framebuffer.cpp Makefile mk/tests/vulkan-large-framebuffer-test.mk
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$(BUILD)/libnative-harness.a"

$(BUILD)/large_draw.o $(BUILD)/large_wire.o: $(BUILD)/large_%.o: src/%.c include/osvgpu/draw.h include/osvgpu/spirv_graphics.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/vulkan-large-framebuffer-test.mk
	@mkdir -p "$(@D)"
	$(WINCC) -std=c11 -O2 -Iinclude $(VULKAN_LARGE_RENDER_DEFINES) -c -o "$@" "$<"

$(BUILD)/test_vulkan_large_framebuffer_fixture.exe: tests/test_vulkan_large_framebuffer.cpp $(BUILD)/large_draw.o $(BUILD)/large_wire.o src/um/osvgpu_vulkan_icd.cpp src/um/osvgpu_vulkan_wddm.hpp include/osvgpu/shader.h include/osvgpu/umd_protocol.h include/osvgpu/compiler.h include/osvgpu/spirv_graphics.h $(VULKAN_ICD_PARTS) Makefile mk/tests/vulkan-large-framebuffer-test.mk src/shader.c
	@mkdir -p "$(@D)"
	$(WINCXX) -std=c++17 -Wall -Wextra -Werror -Wno-missing-field-initializers -O2 -Iinclude -idirafter "$(SDK_SHARED)" \
	  -idirafter "$(VULKAN_HEADERS)" -DOSVGPU_WDDM_FIXTURE $(VULKAN_LARGE_RENDER_DEFINES) \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" \
	  $(BUILD)/large_draw.o $(BUILD)/large_wire.o src/um/osvgpu_vulkan_icd.cpp -x c++ src/shader.c -ldxgi -ldxguid

# Run on a qualified Windows target with the loader and installed ICD from the
# signed trial. Both routes recorded the same summary in native trial 14026.
.PHONY: test-vulkan-large-framebuffer-native-summary
test-vulkan-large-framebuffer-native-summary: $(BUILD)/test_vulkan_large_framebuffer.exe
	@set -eu; \
	test -n "$(LARGE_FRAMEBUFFER_LOADER)" && test -n "$(LARGE_FRAMEBUFFER_ICD)" || { \
		printf '%s\n' 'Set LARGE_FRAMEBUFFER_LOADER and LARGE_FRAMEBUFFER_ICD to the installed Windows paths.' >&2; exit 1; \
	}; \
	receipt=../tools/rounds/tests/fixtures/pt24/vulkan-raster-receipts.md; \
	want=$$(grep '^RESULT PASS:' "$$receipt" | sort -u); \
	check() { \
		output=$$(timeout 240s $(WINDOWS_TEST_RUNNER) "$<" "$(LARGE_FRAMEBUFFER_LOADER)" "$$@"); \
		summary=$$(printf '%s\n' "$$output" | tr -d '\r' | grep '^RESULT PASS:'); \
		if [ "$$summary" != "$$want" ]; then \
			printf 'expected %s, got %s\n' "$$want" "$$summary" >&2; exit 1; \
		fi; \
	}; \
	check; \
	check "--icd=$(LARGE_FRAMEBUFFER_ICD)"
