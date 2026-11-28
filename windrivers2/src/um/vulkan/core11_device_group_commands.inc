// SPDX-License-Identifier: MIT

static VKAPI_ATTR void VKAPI_CALL get_singleton_peer_memory_features(
    VkDevice, uint32_t, uint32_t, uint32_t, VkPeerMemoryFeatureFlags *features)
{
    // There is no valid peer index pair in a singleton group.
    if (features) *features = 0;
}

static VKAPI_ATTR void VKAPI_CALL cmd_set_singleton_device_mask(
    VkCommandBuffer buffer, uint32_t mask)
{
    if (command_buffer_recording(buffer) && mask != 1)
        buffer->bad_command = true;
}
