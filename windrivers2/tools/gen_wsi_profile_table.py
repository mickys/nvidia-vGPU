#!/usr/bin/env python3
"""Split a registry-generated WSI sweep into default and switched exclusions."""
import sys
from pathlib import Path

names = {
    'vkCreateSwapchainKHR', 'vkDestroySwapchainKHR', 'vkGetSwapchainImagesKHR',
    'vkAcquireNextImageKHR', 'vkQueuePresentKHR', 'VK_KHR_swapchain',
}
source = Path(sys.argv[1]).read_text().splitlines(keepends=True)
selected = [line for line in source if line.split('"')[1:2] and line.split('"')[1] in names]
assert len(selected) == len(names)
for line in source:
    if line in selected:
        print('#ifndef OSVGPU_INTERNAL_VULKAN_GDI_PRESENT')
    print(line, end='')
    if line in selected:
        print('#endif')
