// SPDX-License-Identifier: MIT
//
// VK_EXT_private_data and VK_KHR_deferred_host_operations. Neither needs the
// GPU. The device reports Vulkan 1.0, so only the suffixed names are
// dispatched; the Vulkan 1.3 private data names are not.
//
// Private data lock: VkDevice_T::private_data_lock is a leaf. It guards the
// slot list and every entry. No other lock is taken and no application
// callback runs while it is held. vkSetPrivateDataEXT and vkGetPrivateDataEXT
// need no external synchronization, and destroying an object on one thread may
// run while other threads use the same slot.
//
// Handle values are heap addresses and an allocator may return the same address
// again. Every destroy path therefore calls private_data_forget, so that a new
// object reads zero.

static uint32_t private_data_bucket(uint64_t handle)
{
    return static_cast<uint32_t>(((handle >> 4) * 0x9e3779b97f4a7c15ull) >> 58) %
        osvgpu_private_data_buckets;
}

static osvgpu_private_data_entry *private_data_find(VkPrivateDataSlot slot,
    VkObjectType type, uint64_t handle)
{
    for (auto *entry = slot->buckets[private_data_bucket(handle)]; entry; entry = entry->next)
        if (entry->handle == handle && entry->type == type) return entry;
    return nullptr;
}

static bool private_data_slot_listed(VkDevice device, VkPrivateDataSlot slot)
{
    for (auto *item = device->private_data_slots; item; item = item->next)
        if (item == slot) return true;
    return false;
}

// Called when the application's handle for an object stops being valid. It
// neither allocates nor frees, so it may be called with sync_lock held.
static void private_data_forget(VkDevice device, VkObjectType type, uint64_t handle)
{
    if (!device || !handle) return;
    // Every path that retires a handle calls this one, so the handle's debug
    // marker name and tags go here too.
    debug_marker_forget_object(device, type, handle);
    AcquireSRWLockExclusive(&device->private_data_lock);
    for (auto *slot = device->private_data_slots; slot; slot = slot->next) {
        if (auto *entry = private_data_find(slot, type, handle)) {
            entry->handle = 0;
            entry->data = 0;
            entry->type = VK_OBJECT_TYPE_UNKNOWN;
        }
    }
    ReleaseSRWLockExclusive(&device->private_data_lock);
}

// Allocates the storage of "count" slots with the device's allocator. Creating a
// slot while one of these is unused allocates nothing; further slots are
// allocated on demand. Values are allocated by vkSetPrivateDataEXT either way,
// because the number of objects that will carry one is not known here. Called
// before the application can see the device.
static bool reserve_private_data_slots(VkDevice device, uint64_t count)
{
    if (!count) return true;
    auto *block = allocate_vulkan_array<VkPrivateDataSlot_T>(
        device->allocator.pfnAllocation ? &device->allocator : nullptr,
        static_cast<size_t>(count), VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
    if (!block) return false;
    for (size_t i = static_cast<size_t>(count); i--;) {
        auto *slot = new (block + i) VkPrivateDataSlot_T{};
        slot->reserved = true;
        slot->next = device->private_data_unused;
        device->private_data_unused = slot;
    }
    device->private_data_reservation = block;
    return true;
}

// The slot is already unlinked, so only this thread can reach it.
static void release_private_data_slot(VkPrivateDataSlot slot)
{
    const VkAllocationCallbacks allocator = slot->allocator;
    for (auto *&head : slot->buckets) {
        while (head) {
            osvgpu_private_data_entry *entry = head;
            head = entry->next;
            free_vulkan_object(entry, allocator);
        }
    }
    if (!slot->reserved) {
        free_vulkan_object(slot, allocator);
        return;
    }
    VkDevice device = slot->owner;
    AcquireSRWLockExclusive(&device->private_data_lock);
    slot->next = device->private_data_unused;
    device->private_data_unused = slot;
    ReleaseSRWLockExclusive(&device->private_data_lock);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_private_data_slot(VkDevice device,
    const VkPrivateDataSlotCreateInfo *info, const VkAllocationCallbacks *allocator,
    VkPrivateDataSlot *out)
{
    if (!out) return VK_ERROR_UNKNOWN;
    *out = VK_NULL_HANDLE;
    // Structures in pNext that this driver does not know, such as one a layer
    // added, are skipped; it knows none that extends this one. flags has no bit
    // this driver supports.
    if (!device || !info || info->sType != VK_STRUCTURE_TYPE_PRIVATE_DATA_SLOT_CREATE_INFO ||
        info->flags || !valid_object_allocator(allocator))
        return VK_ERROR_UNKNOWN;
    const VkAllocationCallbacks effective =
        effective_pipeline_cache_allocator(device, allocator);
    AcquireSRWLockExclusive(&device->private_data_lock);
    VkPrivateDataSlot slot = device->private_data_unused;
    if (slot) device->private_data_unused = slot->next;
    ReleaseSRWLockExclusive(&device->private_data_lock);
    if (!slot) {
        slot = allocate_vulkan_object<VkPrivateDataSlot_T>(
            effective.pfnAllocation ? &effective : nullptr, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
        if (!slot) return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    slot->owner = device;
    slot->allocator = effective;
    AcquireSRWLockExclusive(&device->private_data_lock);
    slot->next = device->private_data_slots;
    device->private_data_slots = slot;
    ReleaseSRWLockExclusive(&device->private_data_lock);
    *out = slot;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_private_data_slot(VkDevice device,
    VkPrivateDataSlot slot, const VkAllocationCallbacks *)
{
    if (!device || !slot) return;
    AcquireSRWLockExclusive(&device->private_data_lock);
    auto **link = &device->private_data_slots;
    while (*link && *link != slot) link = &(*link)->next;
    const bool listed = *link == slot;
    if (listed) *link = slot->next;
    ReleaseSRWLockExclusive(&device->private_data_lock);
    if (!listed) return;
    // A slot is itself an object that other slots may hold data for, and its
    // debug-utils name goes with it.
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_PRIVATE_DATA_SLOT,
        debug_utils_handle_key(slot));
    release_private_data_slot(slot);
}

static VKAPI_ATTR VkResult VKAPI_CALL set_private_data(VkDevice device,
    VkObjectType type, uint64_t handle, VkPrivateDataSlot slot, uint64_t data)
{
    if (!device || !handle || !slot) return VK_ERROR_UNKNOWN;
    osvgpu_private_data_entry *spare = nullptr;
    VkAllocationCallbacks allocator{};
    VkResult result = VK_SUCCESS;
    for (;;) {
        AcquireSRWLockExclusive(&device->private_data_lock);
        if (!private_data_slot_listed(device, slot)) {
            ReleaseSRWLockExclusive(&device->private_data_lock);
            result = VK_ERROR_UNKNOWN;
            break;
        }
        allocator = slot->allocator;
        osvgpu_private_data_entry *entry = private_data_find(slot, type, handle);
        auto *&head = slot->buckets[private_data_bucket(handle)];
        if (!entry) {
            for (auto *free_entry = head; free_entry; free_entry = free_entry->next)
                if (!free_entry->handle) { entry = free_entry; break; }
        }
        // An absent value already reads as zero.
        if (!entry && data && spare) {
            entry = spare;
            spare = nullptr;
            entry->next = head;
            head = entry;
        }
        if (entry) {
            entry->type = type;
            entry->handle = handle;
            entry->data = data;
        }
        ReleaseSRWLockExclusive(&device->private_data_lock);
        if (entry || !data) break;
        // The allocator runs outside the lock; another thread may add an entry
        // meanwhile, in which case the spare is returned below.
        spare = allocate_vulkan_object<osvgpu_private_data_entry>(
            allocator.pfnAllocation ? &allocator : nullptr, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
        if (!spare) return VK_ERROR_OUT_OF_HOST_MEMORY;
    }
    if (spare) free_vulkan_object(spare, allocator);
    return result;
}

static VKAPI_ATTR void VKAPI_CALL get_private_data(VkDevice device,
    VkObjectType type, uint64_t handle, VkPrivateDataSlot slot, uint64_t *data)
{
    if (!data) return;
    *data = 0;
    if (!device || !handle || !slot) return;
    AcquireSRWLockShared(&device->private_data_lock);
    if (private_data_slot_listed(device, slot)) {
        if (const auto *entry = private_data_find(slot, type, handle)) *data = entry->data;
    }
    ReleaseSRWLockShared(&device->private_data_lock);
}

// Deferred host operations. A new operation is complete with the result
// VK_SUCCESS, and becomes pending only when a command accepts it for deferral.
// No command this driver dispatches takes a VkDeferredOperationKHR, so every
// operation stays complete: its concurrency is zero, its result VK_SUCCESS, and
// joining it returns VK_SUCCESS.
static bool deferred_operation_listed(VkDevice device, VkDeferredOperationKHR operation)
{
    AcquireSRWLockShared(&device->sync_lock);
    auto *item = device->deferred_operations;
    while (item && item != operation) item = item->next;
    ReleaseSRWLockShared(&device->sync_lock);
    return operation && item == operation;
}

static VKAPI_ATTR VkResult VKAPI_CALL create_deferred_operation(VkDevice device,
    const VkAllocationCallbacks *allocator, VkDeferredOperationKHR *out)
{
    if (!out) return VK_ERROR_UNKNOWN;
    *out = VK_NULL_HANDLE;
    if (!device || !valid_object_allocator(allocator)) return VK_ERROR_UNKNOWN;
    const VkAllocationCallbacks effective =
        effective_pipeline_cache_allocator(device, allocator);
    auto *operation = allocate_vulkan_object<VkDeferredOperationKHR_T>(
        effective.pfnAllocation ? &effective : nullptr, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!operation) return VK_ERROR_OUT_OF_HOST_MEMORY;
    operation->owner = device;
    operation->allocator = effective;
    AcquireSRWLockExclusive(&device->sync_lock);
    operation->next = device->deferred_operations;
    device->deferred_operations = operation;
    ReleaseSRWLockExclusive(&device->sync_lock);
    *out = operation;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_deferred_operation(VkDevice device,
    VkDeferredOperationKHR operation, const VkAllocationCallbacks *)
{
    if (!device || !operation) return;
    AcquireSRWLockExclusive(&device->sync_lock);
    auto **link = &device->deferred_operations;
    while (*link && *link != operation) link = &(*link)->next;
    const bool listed = *link == operation;
    if (listed) *link = operation->next;
    ReleaseSRWLockExclusive(&device->sync_lock);
    if (!listed) return;
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_DEFERRED_OPERATION_KHR,
        debug_utils_handle_key(operation));
    const VkAllocationCallbacks effective = operation->allocator;
    free_vulkan_object(operation, effective);
}

static VKAPI_ATTR uint32_t VKAPI_CALL get_deferred_operation_max_concurrency(
    VkDevice, VkDeferredOperationKHR)
{
    return 0;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_deferred_operation_result(VkDevice device,
    VkDeferredOperationKHR operation)
{
    return device && deferred_operation_listed(device, operation) ?
        VK_SUCCESS : VK_ERROR_UNKNOWN;
}

static VKAPI_ATTR VkResult VKAPI_CALL deferred_operation_join(VkDevice device,
    VkDeferredOperationKHR operation)
{
    return device && deferred_operation_listed(device, operation) ?
        VK_SUCCESS : VK_ERROR_UNKNOWN;
}

// Objects the application did not destroy before the device.
static void release_device_host_objects(VkDevice device)
{
    while (device->deferred_operations)
        destroy_deferred_operation(device, device->deferred_operations, nullptr);
    while (device->private_data_slots)
        destroy_private_data_slot(device, device->private_data_slots, nullptr);
    free_vulkan_array(device->private_data_reservation, device->allocator);
    device->private_data_reservation = device->private_data_unused = nullptr;
}

// The privateData feature is mandatory for VK_EXT_private_data.
static void fill_host_object_features(void *chain)
{
    for (auto *item = static_cast<VkBaseOutStructure *>(chain); item; item = item->pNext)
        if (item->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES)
            reinterpret_cast<VkPhysicalDevicePrivateDataFeatures *>(item)->privateData = VK_TRUE;
}

// With a device, only the names of its enabled extensions resolve. Without one
// (vkGetInstanceProcAddr, "instance" given) the extensions the instance can
// use resolve.
static PFN_vkVoidFunction host_object_proc_addr(VkDevice device, const char *name,
    const VkInstance_T *instance)
{
#define HOST_PROC(vk_name, function) \
    if (!std::strcmp(name, #vk_name)) return reinterpret_cast<PFN_vkVoidFunction>(function)
    if (device ? device->private_data_enabled : device_extension_dependencies_met(instance,
            VK_EXT_PRIVATE_DATA_EXTENSION_NAME)) {
        HOST_PROC(vkCreatePrivateDataSlotEXT, create_private_data_slot);
        HOST_PROC(vkDestroyPrivateDataSlotEXT, destroy_private_data_slot);
        HOST_PROC(vkSetPrivateDataEXT, set_private_data);
        HOST_PROC(vkGetPrivateDataEXT, get_private_data);
    }
    if (!device || device->deferred_host_operations_enabled) {
        HOST_PROC(vkCreateDeferredOperationKHR, create_deferred_operation);
        HOST_PROC(vkDestroyDeferredOperationKHR, destroy_deferred_operation);
        HOST_PROC(vkGetDeferredOperationMaxConcurrencyKHR,
            get_deferred_operation_max_concurrency);
        HOST_PROC(vkGetDeferredOperationResultKHR, get_deferred_operation_result);
        HOST_PROC(vkDeferredOperationJoinKHR, deferred_operation_join);
    }
#undef HOST_PROC
    return nullptr;
}
