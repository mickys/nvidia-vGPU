# The Vulkan ICD compile recipe tests for value 1 and records its argv.
OSVGPU_INTERNAL_VULKAN_GDI_PRESENT ?= 0
override UMD_FEATURE_SWITCHES += OSVGPU_INTERNAL_VULKAN_GDI_PRESENT
