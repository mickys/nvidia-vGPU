test: $(BUILD)/test_vk653_sampled_d16
HOST_TEST_CASES += test_vk653_sampled_d16
host-test-test_vk653_sampled_d16 = $(BUILD)/test_vk653_sampled_d16
$(BUILD)/test_vk653_sampled_d16: tests/test_vulkan_sampled_encoder.c src/draw.c src/wire.c $(DRAW_INTERNAL_HEADERS) include/osvgpu/spirv_graphics.h
	mkdir -p "$(BUILD)"
	$(CC) $(CFLAGS) $(addprefix -DOSVGPU_INTERNAL_,$(addsuffix =1,$(vk653-clear-switches) SPIRV_SAMPLED VULKAN_WIN32_INTEROP)) -o "$@" $< src/draw.c src/wire.c
