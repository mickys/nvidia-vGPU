# test_vulkan_allocation_churn.exe, a Vulkan loader program. The repository has
# no loader import library, so dlltool makes one that names exactly the
# functions the program imports from vulkan-1.dll.
.PHONY: vulkan-allocation-churn-test
vulkan-allocation-churn-test: $(BUILD)/test_vulkan_allocation_churn.exe

$(BUILD)/test_vulkan_allocation_churn.exe: tests/test_vulkan_allocation_churn.c Makefile mk/tests/vulkan-allocation-churn-test.mk
	@mkdir -p "$(@D)"
	printf 'LIBRARY vulkan-1.dll\nEXPORTS\n' > "$@.def"
	printf '%s\n' \
	  vkAllocateMemory vkBindBufferMemory vkCreateBuffer vkCreateDevice vkCreateInstance \
	  vkDestroyBuffer vkDestroyDevice vkDestroyInstance vkEnumeratePhysicalDevices vkFreeMemory \
	  vkGetBufferMemoryRequirements vkGetPhysicalDeviceProperties vkMapMemory vkUnmapMemory >> "$@.def"
	x86_64-w64-mingw32-dlltool -d "$@.def" -D vulkan-1.dll -l "$@.vulkan-1.a"
	$(WINCC) -std=c11 -Wall -Wextra -Werror -O2 -idirafter "$(VULKAN_HEADERS)" \
	  -static -Wl,--no-insert-timestamp -o "$@" "$<" "$@.vulkan-1.a"
