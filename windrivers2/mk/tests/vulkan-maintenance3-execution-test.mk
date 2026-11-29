# test_vulkan_maintenance3_execution.exe, a Vulkan loader program (signed trial
# 16816), with that trial's flags. The trial linked a loader DLL that is not in
# the repository, so this rule makes an import library for vulkan-1.dll with
# dlltool that names exactly the functions the program imports from it.
.PHONY: vulkan-maintenance3-execution-test
vulkan-maintenance3-execution-test: $(BUILD)/test_vulkan_maintenance3_execution.exe

$(BUILD)/test_vulkan_maintenance3_execution.exe: tests/test_vulkan_maintenance3_execution.c Makefile mk/tests/vulkan-maintenance3-execution-test.mk
	@mkdir -p "$(@D)"
	printf 'LIBRARY vulkan-1.dll\nEXPORTS\n' > "$@.def"
	printf '%s\n' \
	  vkAllocateDescriptorSets vkAllocateMemory vkBindBufferMemory vkCreateBuffer \
	  vkCreateDescriptorPool vkCreateDescriptorSetLayout vkCreateDevice vkCreateInstance \
	  vkCreateSampler vkDestroyBuffer vkDestroyDescriptorPool vkDestroyDescriptorSetLayout \
	  vkDestroyDevice vkDestroyInstance vkDestroySampler vkEnumerateDeviceExtensionProperties \
	  vkEnumeratePhysicalDevices vkFreeMemory vkGetBufferMemoryRequirements vkGetDeviceProcAddr \
	  vkGetInstanceProcAddr vkGetPhysicalDeviceMemoryProperties \
	  vkGetPhysicalDeviceQueueFamilyProperties vkUpdateDescriptorSets >> "$@.def"
	$(subst -gcc,-dlltool,$(WINCC)) -d "$@.def" -D vulkan-1.dll -l "$@.vulkan-1.a"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -Wl,--no-insert-timestamp -o "$@" "$<" "$@.vulkan-1.a"
