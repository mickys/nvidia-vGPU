# The miniport's sampled-draw encoder, with the sampled switch on and off.
SAMPLED_ENCODERS := $(addprefix $(BUILD)/test_vulkan_sampled_encoder_,1 0)

.PHONY: vulkan-sampled-encoder-test
vulkan-sampled-encoder-test: $(SAMPLED_ENCODERS)
	$(BUILD)/test_vulkan_sampled_encoder_1
	$(BUILD)/test_vulkan_sampled_encoder_0

$(SAMPLED_ENCODERS): $(BUILD)/test_vulkan_sampled_encoder_%: tests/test_vulkan_sampled_encoder.c src/draw.c src/wire.c include/osvgpu/draw.h include/osvgpu/texture.h include/osvgpu/spirv_graphics.h include/osvgpu/spirv_sampled.h include/osvgpu/umd_protocol.h include/osvgpu/wire.h $(DRAW_INTERNAL_HEADERS) Makefile mk/tests/vulkan-sampled-encoder-test.mk
	@mkdir -p "$(@D)"
	$(CC) $(CFLAGS) -Iinclude $(VULKAN_RASTER_DEFINES) -DOSVGPU_INTERNAL_SPIRV_RASTER_STATE=1 \
	  -DOSVGPU_INTERNAL_SPIRV_OUTPUT_STATE=1 -DOSVGPU_INTERNAL_SPIRV_SAMPLED=$* \
	  -DOSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED=$(OSVGPU_INTERNAL_VULKAN_OPTIMAL_SAMPLED) \
	  -DOSVGPU_INTERNAL_VULKAN_EXPANDED_SAMPLED=$(OSVGPU_INTERNAL_VULKAN_EXPANDED_SAMPLED) \
	  -DOSVGPU_INTERNAL_VULKAN_FLOAT_SAMPLED=$(OSVGPU_INTERNAL_VULKAN_FLOAT_SAMPLED) \
	  -DOSVGPU_INTERNAL_VULKAN_INTEGER_SAMPLED=$(OSVGPU_INTERNAL_VULKAN_INTEGER_SAMPLED) \
	  -DOSVGPU_INTERNAL_VULKAN_PACKED_FLOAT_SAMPLED=$(OSVGPU_INTERNAL_VULKAN_PACKED_FLOAT_SAMPLED) \
	  -o "$@" src/draw.c src/wire.c tests/test_vulkan_sampled_encoder.c
