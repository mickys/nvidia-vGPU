// SPDX-License-Identifier: MIT
// VK_KHR_copy_commands2, vkCmdClearColorImage, the dispatch of the core 1.0
// transfer entry points, and the ones that have no valid use on this device. Included by
// osvgpu_vulkan_icd.cpp, which holds the *2 copy recorders.

// Whether the miniport carries every copy shape the engine can be asked for. On
// an older one, most unaligned packets are refused at submission
// (osvgpu_copy_safe_without_pitch128).
static bool physical_transfer_capabilities(VkPhysicalDevice physical, uint32_t bits)
{
    if (!owns_physical(physical)) return false;
    const auto &calls = transfer_calls();
    D3DKMT_OPENADAPTERFROMLUID adapter{};
    adapter.AdapterLuid = physical->luid;
    if (calls.open_adapter(&adapter) != STATUS_SUCCESS || !adapter.hAdapter) return false;
    osvgpu_umd_adapter_info info{};
    D3DKMT_QUERYADAPTERINFO query{};
    query.hAdapter = adapter.hAdapter;
    query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
    query.pPrivateDriverData = &info;
    query.PrivateDriverDataSize = sizeof(info);
    const NTSTATUS status = calls.query_adapter(&query);
    const D3DKMT_CLOSEADAPTER close{adapter.hAdapter};
    if (calls.close_adapter(&close) != STATUS_SUCCESS) return false;
    return status == STATUS_SUCCESS && info.magic == OSVGPU_UMD_ADAPTER_INFO_MAGIC &&
        info.version == OSVGPU_UMD_ADAPTER_INFO_VERSION &&
        osvgpu_umd_adapter_info_check_size(&info) &&
        info.device_id == 0x26b1 &&
        (info.reserved & bits) == bits;
}

static bool physical_copy_pitch128(VkPhysicalDevice physical)
{
    return physical_transfer_capabilities(physical, OSVGPU_UMD_ADAPTER_BUFFER_COPY_PITCH128);
}

// VK_KHR_copy_commands2 is offered only with that miniport, and, as this is a
// 1.0 device, only to an instance that enabled its instance dependency,
// VK_KHR_get_physical_device_properties2. Enumeration, device creation and the
// instance lookup of its commands all use this.
static bool physical_copy_commands2_supported(VkPhysicalDevice physical)
{
    return physical && physical->instance && physical->instance->properties2_enabled &&
        physical_copy_pitch128(physical);
}

// A command that this device cannot execute: the command buffer fails to end.
static void reject_command(VkCommandBuffer buffer)
{
    if (buffer && buffer->state == osvgpu_command_state::recording)
        buffer->bad_command = true;
}

// vkCmdClearColorImage needs a graphics or compute queue and is not allowed in a
// render pass. The clear itself runs on the transfer engine.
static VKAPI_ATTR void VKAPI_CALL cmd_clear_color_image(VkCommandBuffer command_buffer,
    VkImage image, VkImageLayout layout, const VkClearColorValue *color,
    uint32_t range_count, const VkImageSubresourceRange *ranges)
{
    if (!command_buffer_recording(command_buffer) ||
        !(graphics_enabled(command_buffer->owner) ||
            compute_enabled(command_buffer->owner)) || command_buffer->graphics_target) {
        reject_command(command_buffer);
        return;
    }
    record_clear_color_image(command_buffer, image, layout, color, range_count, ranges);
}

// No image has more than one sample, so no call to the resolve commands is
// valid. They resolve because Vulkan 1.0 and VK_KHR_copy_commands2 require the
// entry points. The blit commands are in vulkan/image_blit.inc and
// vkCmdCopyQueryPoolResults is in vulkan/query_copy_marker.inc.

static VKAPI_ATTR void VKAPI_CALL unsupported_cmd_resolve_image(VkCommandBuffer buffer,
    VkImage, VkImageLayout, VkImage, VkImageLayout, uint32_t, const VkImageResolve *)
{ reject_command(buffer); }

static VKAPI_ATTR void VKAPI_CALL unsupported_cmd_resolve_image2(VkCommandBuffer buffer,
    const VkResolveImageInfo2 *)
{ reject_command(buffer); }

// Valid only on a queue with VK_QUEUE_SPARSE_BINDING_BIT, which no family has.
static VKAPI_ATTR VkResult VKAPI_CALL unsupported_queue_bind_sparse(VkQueue, uint32_t,
    const VkBindSparseInfo *, VkFence)
{ return VK_ERROR_UNKNOWN; }

struct osvgpu_transfer2_proc {
    const char *name;
    PFN_vkVoidFunction function;
};

#define TRANSFER2_PROC(vk_name, function) \
    {#vk_name, reinterpret_cast<PFN_vkVoidFunction>(function)}

static PFN_vkVoidFunction find_transfer2_proc(const osvgpu_transfer2_proc *table,
    size_t count, const char *name)
{
    for (size_t i = 0; i < count; ++i)
        if (!std::strcmp(table[i].name, name)) return table[i].function;
    return nullptr;
}

static PFN_vkVoidFunction transfer2_core_proc(const char *name)
{
    const osvgpu_transfer2_proc table[] = {
        TRANSFER2_PROC(vkCmdClearColorImage, cmd_clear_color_image),
        TRANSFER2_PROC(vkCmdBlitImage, cmd_blit_image),
        TRANSFER2_PROC(vkCmdResolveImage, unsupported_cmd_resolve_image),
        TRANSFER2_PROC(vkQueueBindSparse, unsupported_queue_bind_sparse),
    };
    return find_transfer2_proc(table, sizeof(table) / sizeof(table[0]), name);
}

// The KHR names only. The Vulkan 1.3 spellings stay unresolved on this 1.0 device.
static PFN_vkVoidFunction copy_commands2_proc(const char *name)
{
    const osvgpu_transfer2_proc table[] = {
        TRANSFER2_PROC(vkCmdCopyBuffer2KHR, cmd_copy_buffer2),
        TRANSFER2_PROC(vkCmdCopyImage2KHR, cmd_copy_image2),
        TRANSFER2_PROC(vkCmdCopyBufferToImage2KHR, cmd_copy_buffer_to_image2),
        TRANSFER2_PROC(vkCmdCopyImageToBuffer2KHR, cmd_copy_image_to_buffer2),
        TRANSFER2_PROC(vkCmdBlitImage2KHR, cmd_blit_image2),
        TRANSFER2_PROC(vkCmdResolveImage2KHR, unsupported_cmd_resolve_image2),
    };
    return find_transfer2_proc(table, sizeof(table) / sizeof(table[0]), name);
}

#undef TRANSFER2_PROC

static PFN_vkVoidFunction osvgpu_transfer2_device_proc(VkDevice device, const char *name)
{
    if (auto command = transfer2_core_proc(name)) return command;
    return device->copy_commands2_enabled ? copy_commands2_proc(name) : nullptr;
}

// Instance lookup returns a device extension command when some physical device
// offers the extension.
static PFN_vkVoidFunction osvgpu_transfer2_instance_proc(VkInstance instance,
    const char *name)
{
    if (auto command = transfer2_core_proc(name)) return command;
    const auto command = copy_commands2_proc(name);
    if (!command) return nullptr;
#if defined(OSVGPU_WDDM_FIXTURE) || defined(OSVGPU_ENABLE_PUBLIC_WDDM_DISCOVERY)
    discovery_lock_guard guard(instance->discovery_lock);
    if (discover_instance_adapters(instance) == VK_SUCCESS)
        for (uint32_t i = 0; i < instance->physical_count; ++i) {
            auto *physical = instance->physical_devices[i];
            if (physical->seen_generation == instance->adapter_generation &&
                physical_copy_commands2_supported(physical)) return command;
        }
#else
    (void)instance;
#endif
    return nullptr;
}
