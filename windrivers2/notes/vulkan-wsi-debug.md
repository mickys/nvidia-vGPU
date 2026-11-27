# Vulkan surface and debug extensions

The Windows ICD advertises `VK_KHR_surface`, `VK_KHR_win32_surface`,
`VK_EXT_debug_utils` and `VK_EXT_debug_report` as instance extensions. The
surface code is in `src/um/vulkan/surface.inc`.

## Surfaces

Presentation is not implemented. `vkGetPhysicalDeviceSurfaceSupportKHR` and
`vkGetPhysicalDeviceWin32PresentationSupportKHR` report false and
`VK_KHR_swapchain` is not advertised.

The capability, format and present-mode queries are valid only for a supported
surface, so no application can call them yet. They resolve, as
`VK_KHR_surface` requires, and return `VK_ERROR_UNKNOWN` without writing
anything. `VK_KHR_get_surface_capabilities2` is not advertised for the same
reason. A swapchain needs presentable images, a path from them to the window (a
KMT present of a driver allocation, or a CPU blit) and acquire semantics on the
queue. The change that reports support has to implement these queries, and
`check_surface` in `tests/vulkan_wsi_debug_checks.hpp` has to query and check
them.

## Debug utils

Names, tags and queue labels are stored with the application's device
allocator, command-buffer labels with the pool allocator. Nothing in the driver
reads them back. A queue keeps its open labels and the latest inserted label;
the next queue label operation releases the inserted one.

Names and tags are validated and stored for device, queue, command pool,
command buffer, buffer, image, device memory, fence, semaphore, event, shader
module, sampler and pipeline cache objects. For other object types the call
succeeds without looking at the handle.

Naming looks the handle up in the device's object lists with `sync_lock`
held. Every insertion into and removal from a list it walks has to be
synchronized with that walk, because applications only synchronize the objects
they name or destroy. Command pools and command buffers use
`command_pool_lock`, which the lookup takes shared inside `sync_lock` (see the
comment on `VkDevice_T`). Every other walked list uses `sync_lock` itself,
including the one that receives the internal buffer behind a bound image.

### Command-buffer label regions

A label region can start in one command buffer and end in a later one on the
same queue. `vkCmdEndDebugUtilsLabelEXT` therefore records an end in a primary
even when it has no region of its own open; the local stack is popped only when
it holds one. A secondary may only end its own regions
(`VUID-vkCmdEndDebugUtilsLabelEXT-commandBuffer-01913`), so its unmatched end is
dropped. Reset releases the recorded events and the local stack.

### Names in creation chains

`vk.xml` lets `VkDebugUtilsObjectNameInfoEXT` extend `VkSamplerCreateInfo`,
`VkPipelineShaderStageCreateInfo` and `VkResourceDescriptorInfoEXT`. The first
two reach create commands; the third belongs to the descriptor-heap writes,
which the driver does not offer. There is one chain walker, `walk_create_info_chain`
in `src/um/vulkan/create_chain.inc`. `vkCreateDevice` gives it its own visitor.
Both chains above, and those of buffer views, events and query pools, use its
skipping form there, `skip_create_info_chain`, which also finds the debug name.
It skips every structure of a version or extension the driver does not offer,
whatever that structure asks for, with no length limit; only a looping chain is
refused. Checks on the base structures (for example sampler anisotropy) are
unchanged. The debug name does not extend `VkDeviceCreateInfo`, so device
creation skips it.

With debug utils enabled on the instance, a name chained to
`VkSamplerCreateInfo` names the new sampler, as `vkSetDebugUtilsObjectNameEXT`
would. If it cannot be stored it is dropped and the sampler is still created. A
shader stage has no handle and the driver keeps no per-stage record, so a name
there has nothing to apply to and is skipped. In the shipped build graphics
pipelines on an adapter with the graphics queue and samplers reach this code;
compute pipelines are fixture-only.

## Testing

`test_vulkan_wsi_debug.exe direct <icd.dll>` or `loader <vulkan-1.dll>`;
`--instance-only` skips the checks that need a supported adapter, and
`--only debug-report|messenger|annotations|race` runs one check. The mocked
WDDM fixture runs the same checks.

`make vulkan-debug-chains-test` builds
`debug-chains/test_vulkan_debug_chains.exe`, which reads back the recorded label
events and compares named with unnamed creation of samplers, compute pipelines
and graphics pipelines on a mocked graphics adapter. It also covers the chains of
events and query pools and the naming of query pools, and a device chain that
holds both private data reservations and a debug name. It loads a stub shader
compiler built beside it, so it says nothing about compilation or execution. An
optional argument selects `labels`, `sampler`, `events`, `compute`, `graphics`
or `device`.

A Vulkan loader provides no-op fallbacks for debug-utils device commands, so a
successful return does not show that the driver was reached. The checks look at
the driver's use of the application allocator instead. The loader ignores
`VK_DRIVER_FILES` in elevated processes.

### Khronos loader 1.4.363

- The handle the loader returns for a debug messenger or debug-report callback
  is a 4-byte index. `terminator_Create*` in `loader/debug_utils.c` takes it
  from the instance allocator (`loader_instance_heap_alloc`), while
  `terminator_Destroy*`, and the rollback of a failed create, release it with
  `loader_free_with_instance_fallback(pAllocator, ...)`. With object callbacks
  and a null instance allocator, the application sees a release of a block
  its callbacks never returned. With a tracked instance allocator the block can
  be identified exactly. The driver's own block is allocated and released
  through the same callbacks, in loader and direct mode.
- The loader also allocates a block of its own through the object's callbacks
  and releases it there. It allocates its own surface state, so surface
  allocation failure is injected in direct mode only.
- `vkDebugReportMessageEXT` reaches a callback twice (once through the driver,
  once through the loader's own list). Debug-utils messages arrive once.

`tests/vulkan_unsupported_commands.inc` lists unsupported extensions, their
dependency closures and their commands, generated from the Khronos registry.
Remove an extension's entries when the ICD starts to support it.
