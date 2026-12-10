test: $(BUILD)/test_vk653_tiled
HOST_TEST_CASES += test_vk653_tiled
host-test-test_vk653_tiled = $(BUILD)/test_vk653_tiled
$(BUILD)/test_vk653_tiled: tests/test_vk653_tiled.cpp src/um/vulkan/present_tiled.hpp include/osvgpu/mip_layout.h
	mkdir -p "$(BUILD)"
	$(CXX) -std=c++17 -Wall -Wextra -Werror -Iinclude -o "$@" "$<"

test: $(BUILD)/test_vk653_clear
HOST_TEST_CASES += test_vk653_clear
host-test-test_vk653_clear = $(BUILD)/test_vk653_clear
vk653-clear-switches := SPIRV_SUBMIT VULKAN_BUFFER_COPY SPIRV_RASTER_STATE SPIRV_OUTPUT_STATE VULKAN_OPTIMAL_COLOR VULKAN_OPTIMAL_FORMATS VULKAN_OPTIMAL_RGBA8_TARGET
$(BUILD)/test_vk653_clear: tests/test_vk653_clear.c src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) include/osvgpu/spirv_graphics.h include/osvgpu/mip_layout.h
	mkdir -p "$(BUILD)"
	$(CC) $(CFLAGS) $(addprefix -DOSVGPU_INTERNAL_,$(addsuffix =1,$(vk653-clear-switches))) -o "$@" $< src/draw.c src/wire.c
