# test_vulkan_memory_allocation_boundary.exe, a Vulkan loader program (signed trial
# 16815), with that trial's flags. The trial linked a loader DLL that is not in
# the repository, so this rule makes an import library for vulkan-1.dll with
# dlltool that names exactly the functions the program imports from it.
.PHONY: vulkan-memory-allocation-boundary-test
vulkan-memory-allocation-boundary-test: $(BUILD)/test_vulkan_memory_allocation_boundary.exe

$(BUILD)/test_vulkan_memory_allocation_boundary.exe: tests/test_vulkan_memory_allocation_boundary.c Makefile mk/tests/vulkan-memory-allocation-boundary-test.mk
	@mkdir -p "$(@D)"
	printf 'LIBRARY vulkan-1.dll\nEXPORTS\n' > "$@.def"
	printf '%s\n' \
	  vkAllocateMemory vkCreateDevice vkCreateInstance vkDestroyDevice vkDestroyInstance \
	  vkEnumerateDeviceExtensionProperties vkEnumeratePhysicalDevices vkFreeMemory \
	  vkGetInstanceProcAddr vkGetPhysicalDeviceMemoryProperties \
	  vkGetPhysicalDeviceQueueFamilyProperties vkMapMemory vkUnmapMemory >> "$@.def"
	$(subst -gcc,-dlltool,$(WINCC)) -d "$@.def" -D vulkan-1.dll -l "$@.vulkan-1.a"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -Wl,--no-insert-timestamp -o "$@" "$<" "$@.vulkan-1.a"
