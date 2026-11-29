# test_vulkan_storage_images.exe, a Vulkan loader program for the compute storage-image rows, and its
# shaders: image-<Format>.spv for the 16 formats and atomic-R32ui.spv, atomic-R32i.spv for --atomics-only.
# They are made from tests/spirv/compute-storage-image.spvasm.in and compute-storage-atomic.spvasm.in for
# Vulkan 1.0 (SPIR-V 1.0) and checked with spirv-val. The shader target is separate so that the stock sweep,
# which builds every vulkan-*-test target, does not need SPIRV-Tools:
#   make vulkan-storage-images-shaders SPIRV_AS=... SPIRV_VAL=...
# The runner loads its shaders from its working directory.
VULKAN_STORAGE_IMAGE_FORMATS := Rgba8 Rgba8Snorm Rgba8ui Rgba8i Rgba16ui Rgba16i Rgba16f R32ui R32i R32f \
	Rg32ui Rg32i Rg32f Rgba32ui Rgba32i Rgba32f
VULKAN_STORAGE_IMAGE_SHADERS := $(patsubst %,$(BUILD)/storage-images/image-%.spv,$(VULKAN_STORAGE_IMAGE_FORMATS)) \
	$(BUILD)/storage-images/atomic-R32ui.spv $(BUILD)/storage-images/atomic-R32i.spv
SPIRV_VAL ?= spirv-val

.PHONY: vulkan-storage-images-test vulkan-storage-images-shaders
vulkan-storage-images-test: $(BUILD)/test_vulkan_storage_images.exe
vulkan-storage-images-shaders: $(VULKAN_STORAGE_IMAGE_SHADERS)

# Unsigned formats use the module's own uint type; signed and float formats declare a second scalar type.
$(BUILD)/storage-images/image-%.spv: tests/spirv/compute-storage-image.spvasm.in Makefile mk/tests/vulkan-storage-images-test.mk
	$(VULKAN_STORAGE_IMAGE_ASSEMBLE)
$(BUILD)/storage-images/atomic-%.spv: tests/spirv/compute-storage-atomic.spvasm.in Makefile mk/tests/vulkan-storage-images-test.mk
	$(VULKAN_STORAGE_IMAGE_ASSEMBLE)
define VULKAN_STORAGE_IMAGE_ASSEMBLE
	@mkdir -p "$(@D)"
	case "$*" in \
	  *ui) scalar='/^%value = /d; s/%value/%u32/g' ;; \
	  *i) scalar='s/@SCALAR@/OpTypeInt 32 1/' ;; \
	  *) scalar='s/@SCALAR@/OpTypeFloat 32/' ;; \
	esac; \
	sed -e "$$scalar" -e 's/@FORMAT@/$*/' "$<" > "$@.spvasm"
	$(SPIRV_AS) --target-env vulkan1.0 -o "$@" "$@.spvasm"
	$(SPIRV_VAL) --target-env vulkan1.0 "$@"
endef

$(BUILD)/test_vulkan_storage_images.exe: tests/test_vulkan_storage_images.c Makefile mk/tests/vulkan-storage-images-test.mk
	@mkdir -p "$(@D)"
	printf 'LIBRARY vulkan-1.dll\nEXPORTS\n' > "$@.def"
	printf '%s\n' vkAllocateCommandBuffers vkAllocateDescriptorSets vkAllocateMemory vkBeginCommandBuffer vkBindBufferMemory vkBindImageMemory vkCmdBindDescriptorSets vkCmdBindPipeline vkCmdCopyBufferToImage vkCmdCopyImageToBuffer vkCmdDispatch vkCmdPipelineBarrier vkCreateBuffer vkCreateCommandPool vkCreateComputePipelines vkCreateDescriptorPool vkCreateDescriptorSetLayout vkCreateDevice vkCreateImage vkCreateImageView vkCreateInstance vkCreatePipelineLayout vkCreateShaderModule vkDestroyBuffer vkDestroyCommandPool vkDestroyDescriptorPool vkDestroyDescriptorSetLayout vkDestroyDevice vkDestroyImage vkDestroyImageView vkDestroyInstance vkDestroyPipeline vkDestroyPipelineLayout vkDestroyShaderModule vkEndCommandBuffer vkEnumeratePhysicalDevices vkFreeMemory vkGetBufferMemoryRequirements vkGetDeviceQueue vkGetImageMemoryRequirements vkGetPhysicalDeviceFormatProperties vkGetPhysicalDeviceImageFormatProperties vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceProperties vkGetPhysicalDeviceQueueFamilyProperties vkMapMemory vkQueueSubmit vkQueueWaitIdle vkUnmapMemory vkUpdateDescriptorSets  >> "$@.def"
	$(subst -gcc,-dlltool,$(WINCC)) -d "$@.def" -D vulkan-1.dll -l "$@.vulkan-1.a"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -Wl,--no-insert-timestamp -o "$@" "$<" "$@.vulkan-1.a"
