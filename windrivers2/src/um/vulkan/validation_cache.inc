// SPDX-License-Identifier: MIT
// VK_EXT_validation_cache. Included by osvgpu_vulkan_icd.cpp after
// create_chain.inc, inside its _WIN32 section.
//
// The validation cache holds one digest per SPIR-V module that this driver
// accepted while the cache was named by
// VkShaderModuleValidationCacheCreateInfoEXT, on a shader module or on a
// pipeline shader stage. The only module validation of this driver is the SPIR-V
// header test, and a cache hit skips nothing: the cache records what was
// accepted. The data is portable between processes and devices of this build.

/* Validation cache. */

// VkValidationCacheHeaderVersionOne: the header length, the header version and
// the UUID of the validator that produced the entries.
static constexpr uint32_t validation_header_bytes = 8 + VK_UUID_SIZE;
static constexpr uint32_t validation_max_entries = 1u << 16;
static constexpr uint8_t validation_cache_uuid[VK_UUID_SIZE] = {
    0x6f, 0x73, 0x76, 0x67, 0x70, 0x75, 0x2d, 0x76,
    0x61, 0x6c, 0x69, 0x64, 0x2d, 0x30, 0x30, 0x31};

static VkValidationCacheEXT find_validation_cache(VkDevice device, VkValidationCacheEXT cache)
{
    VkValidationCacheEXT item = nullptr;
    AcquireSRWLockShared(&device->validation_lock);
    for (item = device->validation_caches; item && item != cache; item = item->next) {}
    ReleaseSRWLockShared(&device->validation_lock);
    return item;
}

// Two FNV-1a passes with different start values over the module's bytes. The
// second one also folds in the length.
static osvgpu_validation_entry validation_digest(const uint32_t *code, size_t bytes)
{
    uint64_t lane[2] = {0xcbf29ce484222325ull, 0x84222325cbf29ce4ull ^ uint64_t(bytes)};
    const auto *data = reinterpret_cast<const uint8_t *>(code);
    for (size_t i = 0; i < bytes; ++i)
        for (uint64_t &value : lane) value = (value ^ data[i]) * 0x100000001b3ull;
    osvgpu_validation_entry entry{};
    for (uint32_t i = 0; i < 16; ++i)
        entry.digest[i] = static_cast<uint8_t>(lane[i / 8] >> (8 * (i % 8)));
    return entry;
}

// Inserts an entry keeping the array sorted and unique. The cache lock is held.
// A full cache keeps what it has: caching is best effort.
static VkResult validation_cache_insert_locked(VkValidationCacheEXT cache,
    const osvgpu_validation_entry &entry)
{
    uint32_t low = 0, high = cache->count;
    while (low < high) {
        const uint32_t middle = low + (high - low) / 2;
        const int order = std::memcmp(cache->entries[middle].digest, entry.digest,
            sizeof(entry.digest));
        if (!order) return VK_SUCCESS;
        if (order < 0) low = middle + 1;
        else high = middle;
    }
    if (cache->count == validation_max_entries) return VK_SUCCESS;
    if (cache->count == cache->capacity) {
        const uint32_t capacity = cache->capacity ? cache->capacity * 2 : 8;
        const size_t bytes = size_t(capacity) * sizeof(entry);
        auto *entries = static_cast<osvgpu_validation_entry *>(cache->allocator.pfnAllocation
            ? cache->allocator.pfnAllocation(cache->allocator.pUserData, bytes,
                  alignof(osvgpu_validation_entry), VK_SYSTEM_ALLOCATION_SCOPE_CACHE)
            : std::malloc(bytes));
        if (!entries) return VK_ERROR_OUT_OF_HOST_MEMORY;
        if (cache->count)
            std::memcpy(entries, cache->entries, size_t(cache->count) * sizeof(entry));
        if (cache->allocator.pfnFree)
            cache->allocator.pfnFree(cache->allocator.pUserData, cache->entries);
        else std::free(cache->entries);
        cache->entries = entries;
        cache->capacity = capacity;
    }
    std::memmove(cache->entries + low + 1, cache->entries + low,
        size_t(cache->count - low) * sizeof(entry));
    cache->entries[low] = entry;
    ++cache->count;
    return VK_SUCCESS;
}

// Remembers a module the driver accepted. Only data with a SPIR-V header is a
// module worth remembering. A failed insertion loses nothing but the entry.
static void validation_cache_note(VkValidationCacheEXT cache, const uint32_t *code,
    size_t bytes)
{
    if (!cache || !code || bytes < 5 * sizeof(uint32_t) || code[0] != 0x07230203u) return;
    const osvgpu_validation_entry entry = validation_digest(code, bytes);
    AcquireSRWLockExclusive(&cache->lock);
    (void)validation_cache_insert_locked(cache, entry);
    ReleaseSRWLockExclusive(&cache->lock);
}

// The chain of VkShaderModuleCreateInfo and VkPipelineShaderStageCreateInfo,
// read through walk_create_info_chain (create_chain.inc). A driver skips
// structures of providers it does not support; the validation cache one is
// acted on when the device enabled the extension. A chain that loops, repeats
// that structure or names an unknown cache is refused.
static bool validation_cache_chain(VkDevice device, const void *next,
    VkValidationCacheEXT *out = nullptr)
{
    if (out) *out = VK_NULL_HANDLE;
    bool present = false;
    return walk_create_info_chain(next, [&](const VkBaseInStructure &node) {
        if (node.sType != VK_STRUCTURE_TYPE_SHADER_MODULE_VALIDATION_CACHE_CREATE_INFO_EXT ||
            !device->validation_cache_enabled)
            return VK_SUCCESS;
        if (present) return VK_ERROR_FEATURE_NOT_PRESENT;
        present = true;
        const auto &info =
            reinterpret_cast<const VkShaderModuleValidationCacheCreateInfoEXT &>(node);
        if (!info.validationCache) return VK_SUCCESS;
        const VkValidationCacheEXT cache = find_validation_cache(device, info.validationCache);
        if (!cache) return VK_ERROR_FEATURE_NOT_PRESENT;
        if (out) *out = cache;
        return VK_SUCCESS;
    }) == VK_SUCCESS;
}

static void destroy_validation_cache_object(VkValidationCacheEXT cache)
{
    const VkAllocationCallbacks allocator = cache->allocator;
    if (allocator.pfnFree) allocator.pfnFree(allocator.pUserData, cache->entries);
    else std::free(cache->entries);
    free_vulkan_object(cache, allocator);
}

static VKAPI_ATTR VkResult VKAPI_CALL create_validation_cache(VkDevice device,
    const VkValidationCacheCreateInfoEXT *info, const VkAllocationCallbacks *allocator,
    VkValidationCacheEXT *out)
{
    if (!out) return VK_ERROR_UNKNOWN;
    *out = VK_NULL_HANDLE;
    if (!device || !device->validation_cache_enabled || !info ||
        info->sType != VK_STRUCTURE_TYPE_VALIDATION_CACHE_CREATE_INFO_EXT || info->flags ||
        (info->initialDataSize && !info->pInitialData) ||
        !skip_create_info_chain(info->pNext) || !valid_shader_module_allocator(allocator))
        return VK_ERROR_UNKNOWN;
    VkAllocationCallbacks effective{};
    if (allocator) effective = *allocator;
    else if (device->allocator.pfnAllocation) effective = device->allocator;
    else if (device->physical && device->physical->instance)
        effective = device->physical->instance->allocator;
    auto *cache = allocate_vulkan_object<VkValidationCacheEXT_T>(
        effective.pfnAllocation ? &effective : nullptr, VK_SYSTEM_ALLOCATION_SCOPE_OBJECT);
    if (!cache) return VK_ERROR_OUT_OF_HOST_MEMORY;
    cache->owner = device;
    cache->allocator = effective;
    InitializeSRWLock(&cache->lock);
    // Data from another validator or a damaged header gives an empty cache.
    // Whole entries after a good header are used.
    const auto *data = static_cast<const uint8_t *>(info->pInitialData);
    uint32_t header[2] = {};
    if (info->initialDataSize >= validation_header_bytes) {
        std::memcpy(header, data, sizeof(header));
        if (header[0] == validation_header_bytes &&
            header[1] == VK_VALIDATION_CACHE_HEADER_VERSION_ONE_EXT &&
            !std::memcmp(data + 8, validation_cache_uuid, VK_UUID_SIZE)) {
            const size_t entries = (info->initialDataSize - validation_header_bytes) /
                sizeof(osvgpu_validation_entry);
            for (size_t i = 0; i < entries && cache->count < validation_max_entries; ++i) {
                osvgpu_validation_entry entry;
                std::memcpy(&entry, data + validation_header_bytes + i * sizeof(entry),
                    sizeof(entry));
                if (validation_cache_insert_locked(cache, entry) != VK_SUCCESS) {
                    destroy_validation_cache_object(cache);
                    return VK_ERROR_OUT_OF_HOST_MEMORY;
                }
            }
        }
    }
    AcquireSRWLockExclusive(&device->validation_lock);
    cache->next = device->validation_caches;
    device->validation_caches = cache;
    ReleaseSRWLockExclusive(&device->validation_lock);
    *out = cache;
    return VK_SUCCESS;
}

static VKAPI_ATTR void VKAPI_CALL destroy_validation_cache(VkDevice device,
    VkValidationCacheEXT cache, const VkAllocationCallbacks *)
{
    if (!device || !cache) return;
    AcquireSRWLockExclusive(&device->validation_lock);
    auto **link = &device->validation_caches;
    while (*link && *link != cache) link = &(*link)->next;
    const bool found = *link != nullptr;
    if (found) *link = cache->next;
    ReleaseSRWLockExclusive(&device->validation_lock);
    if (!found) return;
    debug_utils_clear_object_metadata(device, VK_OBJECT_TYPE_VALIDATION_CACHE_EXT,
        debug_utils_handle_key(cache));
    destroy_validation_cache_object(cache);
}

static VKAPI_ATTR VkResult VKAPI_CALL get_validation_cache_data(VkDevice device,
    VkValidationCacheEXT handle, size_t *size, void *data)
{
    if (!device || !size) return VK_ERROR_UNKNOWN;
    const VkValidationCacheEXT cache = find_validation_cache(device, handle);
    if (!cache) return VK_ERROR_UNKNOWN;
    VkResult result = VK_SUCCESS;
    AcquireSRWLockShared(&cache->lock);
    const size_t entry_bytes = sizeof(osvgpu_validation_entry);
    const size_t needed = validation_header_bytes + size_t(cache->count) * entry_bytes;
    if (!data) {
        *size = needed;
    } else if (*size < validation_header_bytes) {
        *size = 0;
        result = VK_INCOMPLETE;
    } else {
        // Only whole entries are written, so a truncated result stays loadable.
        size_t entries = (*size - validation_header_bytes) / entry_bytes;
        if (entries >= cache->count) entries = cache->count;
        else result = VK_INCOMPLETE;
        auto *bytes = static_cast<uint8_t *>(data);
        const uint32_t header[2] = {validation_header_bytes,
            VK_VALIDATION_CACHE_HEADER_VERSION_ONE_EXT};
        std::memcpy(bytes, header, sizeof(header));
        std::memcpy(bytes + 8, validation_cache_uuid, VK_UUID_SIZE);
        if (entries)
            std::memcpy(bytes + validation_header_bytes, cache->entries, entries * entry_bytes);
        *size = validation_header_bytes + entries * entry_bytes;
    }
    ReleaseSRWLockShared(&cache->lock);
    return result;
}

static VKAPI_ATTR VkResult VKAPI_CALL merge_validation_caches(VkDevice device,
    VkValidationCacheEXT destination, uint32_t count, const VkValidationCacheEXT *sources)
{
    if (!device || !count || !sources) return VK_ERROR_UNKNOWN;
    const VkValidationCacheEXT target = find_validation_cache(device, destination);
    if (!target) return VK_ERROR_UNKNOWN;
    for (uint32_t i = 0; i < count; ++i)
        if (sources[i] == destination || !find_validation_cache(device, sources[i]))
            return VK_ERROR_UNKNOWN;
    VkResult result = VK_SUCCESS;
    for (uint32_t i = 0; i < count && result == VK_SUCCESS; ++i) {
        // One entry at a time, never holding both cache locks, so that merges
        // in opposite directions on other caches cannot deadlock.
        const VkValidationCacheEXT source = sources[i];
        for (uint32_t index = 0; result == VK_SUCCESS; ++index) {
            osvgpu_validation_entry entry;
            AcquireSRWLockShared(&source->lock);
            const bool more = index < source->count;
            if (more) entry = source->entries[index];
            ReleaseSRWLockShared(&source->lock);
            if (!more) break;
            AcquireSRWLockExclusive(&target->lock);
            result = validation_cache_insert_locked(target, entry);
            ReleaseSRWLockExclusive(&target->lock);
        }
    }
    return result;
}

// vkDestroyDevice: release what the application left behind.
static void destroy_device_validation_caches(VkDevice device)
{
    while (device->validation_caches) {
        VkValidationCacheEXT cache = device->validation_caches;
        device->validation_caches = cache->next;
        destroy_validation_cache_object(cache);
    }
}

// device == nullptr is the instance-level lookup.
static PFN_vkVoidFunction validation_cache_proc(const char *name, VkDevice device)
{
    if (device && !device->validation_cache_enabled) return nullptr;
    if (!std::strcmp(name, "vkCreateValidationCacheEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(create_validation_cache);
    if (!std::strcmp(name, "vkDestroyValidationCacheEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(destroy_validation_cache);
    if (!std::strcmp(name, "vkMergeValidationCachesEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(merge_validation_caches);
    if (!std::strcmp(name, "vkGetValidationCacheDataEXT"))
        return reinterpret_cast<PFN_vkVoidFunction>(get_validation_cache_data);
    return nullptr;
}
