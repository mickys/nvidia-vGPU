// SPDX-License-Identifier: MIT
// VK_EXT_debug_marker. Included by osvgpu_vulkan_icd.cpp after
// create_chain.inc, inside its _WIN32 section.
//
// Debug markers are annotations for tools. The driver keeps each object name
// and tag until it is replaced, the name is cleared, the object is destroyed or
// the device is destroyed. Command markers are kept with the command buffer
// until it is reset or freed. A marker region may begin in one command buffer
// and end in another, so no begin/end pairing is required of one buffer. Marker
// records change nothing on the GPU.

static void *marker_allocate(VkDevice device, size_t bytes, size_t alignment)
{
    const VkAllocationCallbacks *allocator = &device->allocator;
    if (!allocator->pfnAllocation && device->physical && device->physical->instance)
        allocator = &device->physical->instance->allocator;
    return allocator->pfnAllocation ? allocator->pfnAllocation(allocator->pUserData,
        bytes, alignment, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT) : std::malloc(bytes);
}

static void marker_free(VkDevice device, void *storage)
{
    if (!storage) return;
    const VkAllocationCallbacks *allocator = &device->allocator;
    if (!allocator->pfnAllocation && device->physical && device->physical->instance)
        allocator = &device->physical->instance->allocator;
    if (allocator->pfnFree) allocator->pfnFree(allocator->pUserData, storage);
    else std::free(storage);
}

static void marker_free_object(VkDevice device, osvgpu_marker_object *item)
{
    while (item->tags) {
        auto *tag = item->tags;
        item->tags = tag->next;
        marker_free(device, tag->bytes);
        marker_free(device, tag);
    }
    marker_free(device, item->name);
    marker_free(device, item);
}

static osvgpu_marker_object **marker_link(VkDevice device,
    VkDebugReportObjectTypeEXT type, uint64_t object)
{
    auto **link = &device->marker_objects;
    while (*link && ((*link)->type != type || (*link)->object != object))
        link = &(*link)->next;
    return link;
}

// VkDebugReportObjectTypeEXT has the same values as VkObjectType for the core
// 1.0 types and for the descriptor update template and sampler Y'CbCr
// conversion; the other types this driver destroys have values of their own.
static VkDebugReportObjectTypeEXT marker_report_type(VkObjectType type)
{
    switch (static_cast<uint32_t>(type)) {
    case VK_OBJECT_TYPE_SURFACE_KHR:
        return VK_DEBUG_REPORT_OBJECT_TYPE_SURFACE_KHR_EXT;
    case VK_OBJECT_TYPE_DEBUG_REPORT_CALLBACK_EXT:
        return VK_DEBUG_REPORT_OBJECT_TYPE_DEBUG_REPORT_CALLBACK_EXT_EXT;
    case VK_OBJECT_TYPE_VALIDATION_CACHE_EXT:
        return VK_DEBUG_REPORT_OBJECT_TYPE_VALIDATION_CACHE_EXT_EXT;
    default:
        return static_cast<VkDebugReportObjectTypeEXT>(type);
    }
}

// Every path that retires a handle goes through
// debug_utils_clear_object_metadata, which calls this.
static void debug_marker_forget_object(VkDevice device, VkObjectType type, uint64_t key)
{
    if (!device || !key) return;
    AcquireSRWLockExclusive(&device->marker_lock);
    auto **link = marker_link(device, marker_report_type(type), key);
    osvgpu_marker_object *item = *link;
    if (item) *link = item->next;
    ReleaseSRWLockExclusive(&device->marker_lock);
    if (item) marker_free_object(device, item);
}

// Finds the record of an object or adds an empty one. marker_lock is held.
static osvgpu_marker_object *marker_find_or_add(VkDevice device,
    VkDebugReportObjectTypeEXT type, uint64_t object)
{
    osvgpu_marker_object *item = *marker_link(device, type, object);
    if (item) return item;
    item = static_cast<osvgpu_marker_object *>(marker_allocate(device, sizeof(*item),
        alignof(osvgpu_marker_object)));
    if (!item) return nullptr;
    *item = {device->marker_objects, type, object, nullptr, nullptr};
    device->marker_objects = item;
    return item;
}

static void marker_drop_if_empty(VkDevice device, osvgpu_marker_object *item)
{
    if (item->name || item->tags) return;
    auto **link = marker_link(device, item->type, item->object);
    if (*link != item) return;
    *link = item->next;
    marker_free(device, item);
}

static VKAPI_ATTR VkResult VKAPI_CALL debug_marker_set_object_name(VkDevice device,
    const VkDebugMarkerObjectNameInfoEXT *info)
{
    if (!device || !device->debug_marker_enabled || !info ||
        info->sType != VK_STRUCTURE_TYPE_DEBUG_MARKER_OBJECT_NAME_INFO_EXT ||
        info->objectType == VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT || !info->object ||
        !info->pObjectName)
        return VK_ERROR_UNKNOWN;
    // An empty string removes the name.
    char *name = nullptr;
    if (info->pObjectName[0]) {
        const size_t bytes = std::strlen(info->pObjectName) + 1;
        name = static_cast<char *>(marker_allocate(device, bytes, 1));
        if (!name) return VK_ERROR_OUT_OF_HOST_MEMORY;
        std::memcpy(name, info->pObjectName, bytes);
    }
    VkResult result = VK_SUCCESS;
    AcquireSRWLockExclusive(&device->marker_lock);
    osvgpu_marker_object *item = name
        ? marker_find_or_add(device, info->objectType, info->object)
        : *marker_link(device, info->objectType, info->object);
    if (item) {
        char *old = item->name;
        item->name = name;
        name = old;
        marker_drop_if_empty(device, item);
    } else if (name) {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    ReleaseSRWLockExclusive(&device->marker_lock);
    marker_free(device, name); // the replaced name, or the unused copy
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL debug_marker_set_object_tag(VkDevice device,
    const VkDebugMarkerObjectTagInfoEXT *info)
{
    if (!device || !device->debug_marker_enabled || !info ||
        info->sType != VK_STRUCTURE_TYPE_DEBUG_MARKER_OBJECT_TAG_INFO_EXT ||
        info->objectType == VK_DEBUG_REPORT_OBJECT_TYPE_UNKNOWN_EXT || !info->object ||
        !info->tagSize || !info->pTag)
        return VK_ERROR_UNKNOWN;
    void *bytes = marker_allocate(device, info->tagSize, alignof(uint64_t));
    if (!bytes) return VK_ERROR_OUT_OF_HOST_MEMORY;
    std::memcpy(bytes, info->pTag, info->tagSize);
    auto *fresh = static_cast<osvgpu_marker_tag *>(marker_allocate(device,
        sizeof(osvgpu_marker_tag), alignof(osvgpu_marker_tag)));
    if (!fresh) {
        marker_free(device, bytes);
        return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    VkResult result = VK_SUCCESS;
    AcquireSRWLockExclusive(&device->marker_lock);
    osvgpu_marker_object *item = marker_find_or_add(device, info->objectType, info->object);
    if (item) {
        osvgpu_marker_tag *tag = item->tags;
        while (tag && tag->name != info->tagName) tag = tag->next;
        if (tag) {
            void *old = tag->bytes;
            tag->bytes = bytes;
            tag->size = info->tagSize;
            bytes = old;
        } else {
            *fresh = {item->tags, info->tagName, info->tagSize, bytes};
            item->tags = fresh;
            fresh = nullptr;
            bytes = nullptr;
        }
    } else {
        result = VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    ReleaseSRWLockExclusive(&device->marker_lock);
    marker_free(device, bytes);
    marker_free(device, fresh);
    return result;
}

static void debug_marker_clear_commands(VkCommandBuffer buffer)
{
    if (!buffer || !buffer->pool) return;
    while (buffer->marker_head) {
        osvgpu_marker_command *record = buffer->marker_head;
        buffer->marker_head = record->next;
        free_command_storage(buffer->pool, record);
    }
    buffer->marker_tail = nullptr;
}

static void debug_marker_record(VkCommandBuffer buffer, osvgpu_marker_action action,
    const VkDebugMarkerMarkerInfoEXT *info)
{
    if (!buffer || !buffer->live || !buffer->owner ||
        !buffer->owner->debug_marker_enabled ||
        buffer->state != osvgpu_command_state::recording)
        return;
    if (action != osvgpu_marker_action::end && (!info ||
            info->sType != VK_STRUCTURE_TYPE_DEBUG_MARKER_MARKER_INFO_EXT ||
            !info->pMarkerName)) {
        buffer->bad_command = true;
        return;
    }
    const size_t name_bytes = info ? std::strlen(info->pMarkerName) + 1 : 1;
    void *storage = allocate_command_storage(buffer->pool,
        sizeof(osvgpu_marker_command) + name_bytes, alignof(osvgpu_marker_command));
    if (!storage) {
        buffer->bad_command = true;
        buffer->recording_error = VK_ERROR_OUT_OF_HOST_MEMORY;
        return;
    }
    auto *record = static_cast<osvgpu_marker_command *>(storage);
    *record = {nullptr, action, {}};
    char *name = reinterpret_cast<char *>(record + 1);
    if (info) {
        std::memcpy(record->color, info->color, sizeof(record->color));
        std::memcpy(name, info->pMarkerName, name_bytes);
    } else {
        name[0] = 0;
    }
    if (buffer->marker_tail) buffer->marker_tail->next = record;
    else buffer->marker_head = record;
    buffer->marker_tail = record;
}

static VKAPI_ATTR void VKAPI_CALL cmd_debug_marker_begin(VkCommandBuffer buffer,
    const VkDebugMarkerMarkerInfoEXT *info)
{
    debug_marker_record(buffer, osvgpu_marker_action::begin, info);
}

static VKAPI_ATTR void VKAPI_CALL cmd_debug_marker_end(VkCommandBuffer buffer)
{
    debug_marker_record(buffer, osvgpu_marker_action::end, nullptr);
}

static VKAPI_ATTR void VKAPI_CALL cmd_debug_marker_insert(VkCommandBuffer buffer,
    const VkDebugMarkerMarkerInfoEXT *info)
{
    debug_marker_record(buffer, osvgpu_marker_action::insert, info);
}

// vkDestroyDevice: release what the application left behind.
static void destroy_device_markers(VkDevice device)
{
    while (device->marker_objects) {
        osvgpu_marker_object *item = device->marker_objects;
        device->marker_objects = item->next;
        marker_free_object(device, item);
    }
}

// device == nullptr is the instance-level lookup: the commands of an extension
// the instance can support (it depends on VK_EXT_debug_report).
static PFN_vkVoidFunction debug_marker_proc(const char *name, VkDevice device,
    bool instance_supports)
{
    if (device ? !device->debug_marker_enabled : !instance_supports) return nullptr;
#define OSVGPU_MARKER_PROC(vk, function) \
    if (!std::strcmp(name, vk)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    OSVGPU_MARKER_PROC("vkDebugMarkerSetObjectTagEXT", debug_marker_set_object_tag);
    OSVGPU_MARKER_PROC("vkDebugMarkerSetObjectNameEXT", debug_marker_set_object_name);
    OSVGPU_MARKER_PROC("vkCmdDebugMarkerBeginEXT", cmd_debug_marker_begin);
    OSVGPU_MARKER_PROC("vkCmdDebugMarkerEndEXT", cmd_debug_marker_end);
    OSVGPU_MARKER_PROC("vkCmdDebugMarkerInsertEXT", cmd_debug_marker_insert);
#undef OSVGPU_MARKER_PROC
    return nullptr;
}
