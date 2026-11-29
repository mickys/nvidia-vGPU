// SPDX-License-Identifier: MIT
// GPU timestamps: vkCmdWriteTimestamp and the queue and device limits that go
// with it. Included by vulkan/events_queries.inc.
//
// A timestamp is the GPU's own 64-bit nanosecond timer. The miniport's
// timestamp packet waits for the 3D pipeline to be idle and releases a C997
// report semaphore with the four-word structure, which stores the timer next
// to a marker. Every earlier packet of the queue has already completed when it
// runs (each packet is waited for), so the value is taken after all earlier
// commands, which is at or after every pipeline stage an application can name.
//
// Only an adapter whose miniport reports OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP
// has timestamps: timestampValidBits is 64 and timestampPeriod 1 there, and
// zero everywhere else.

static bool physical_timestamps_enabled(VkPhysicalDevice physical)
{
    if (!physical_graphics_enabled(physical)) return false;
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
        (info.features3 & OSVGPU_UMD_FEATURE3_VULKAN_TIMESTAMP);
}

static bool timestamps_enabled(VkDevice device)
{
    return graphics_enabled(device) && device->transfer->backend.timestamp;
}

// One pipeline stage the queue supports. HOST is not a stage a device command
// can be timed at.
static bool timestamp_stage_valid(VkDevice device, VkPipelineStageFlags stage)
{
    if (!stage || (stage & (stage - 1u))) return false;
    if (compute_enabled(device) && (stage == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT ||
            stage == VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT))
        return true;
    return graphics_queue_stage_mask(device, stage, false);
}

// Valid inside and outside render passes.
static VKAPI_ATTR void VKAPI_CALL cmd_write_timestamp(VkCommandBuffer buffer,
    VkPipelineStageFlagBits stage, VkQueryPool pool, uint32_t query)
{
    uint64_t id = 0;
    VkQueryType type{};
    if (!command_buffer_recording(buffer) || !timestamps_enabled(buffer->owner) ||
        !timestamp_stage_valid(buffer->owner, static_cast<VkPipelineStageFlags>(stage)) ||
        !owned_query_range(buffer->owner, pool, query, 1, id, type) ||
        type != VK_QUERY_TYPE_TIMESTAMP) {
        reject_recording(buffer);
        return;
    }
    record_query_command(buffer, osvgpu_recorded_command_type::write_timestamp,
        pool, id, query, 1);
}

// Nonzero and new for every packet, so a report left over from an earlier one
// is not taken for this one's.
static uint32_t next_timestamp_marker()
{
    static volatile LONG counter = 0;
    uint32_t marker = 0;
    while (!marker) marker = static_cast<uint32_t>(InterlockedIncrement(&counter));
    return marker;
}

// The submission runs without sync_lock, like every GPU packet.
static NTSTATUS execute_write_timestamp(VkDevice device,
    const VkRecordedCommand &command)
{
    AcquireSRWLockShared(&device->sync_lock);
    VkQueryPool pool = recorded_query_pool(device, command);
    osvgpu_pending_staging *report =
        pool && pool->type == VK_QUERY_TYPE_TIMESTAMP ? pool->report : nullptr;
    ReleaseSRWLockShared(&device->sync_lock);
    if (!report) return STATUS_INVALID_HANDLE;
    uint64_t nanoseconds = 0;
    const NTSTATUS status = osvgpu_submit_wddm_timestamp(device->transfer->backend,
        transfer_calls(), report->allocation, report->backing,
        next_timestamp_marker(), &nanoseconds);
    if (status != STATUS_SUCCESS) return status;
    AcquireSRWLockExclusive(&device->sync_lock);
    pool = recorded_query_pool(device, command);
    if (pool) {
        pool->slots[command.query_first] = {nanoseconds, osvgpu_query_state::available};
        WakeAllConditionVariable(&device->sync_changed);
    }
    ReleaseSRWLockExclusive(&device->sync_lock);
    return pool ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
}
