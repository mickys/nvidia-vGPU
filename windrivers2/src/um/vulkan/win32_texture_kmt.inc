// SPDX-License-Identifier: MIT
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
static const osvgpu_win32_texture_calls &win32_texture_calls()
{
#ifdef OSVGPU_WDDM_FIXTURE
    extern const osvgpu_win32_texture_calls fixture_win32_texture_calls;
    return fixture_win32_texture_calls;
#else
    static const osvgpu_win32_texture_calls calls{D3DKMTQueryResourceInfoFromNtHandle,
        D3DKMTOpenResourceFromNtHandle, D3DKMTOpenNtHandleFromName,
        D3DKMTDestroyKeyedMutex, D3DKMTDestroySynchronizationObject, osvgpu_kmt_make_resident, D3DKMTEvict};
    return calls;
#endif
}

static constexpr VkExternalMemoryHandleTypeFlagBits win32_texture_type =
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
static constexpr uint32_t win32_texture_memory_type = 0;

static bool query_shared_texture(D3DKMT_HANDLE device, HANDLE handle,
    D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE &info)
{
    info = {};
    info.hDevice = device;
    info.hNtHandle = handle;
    constexpr UINT max_private_bytes = 64 * 1024;
    return handle && win32_texture_calls().query(&info) >= 0 && info.NumAllocations == 1 &&
        info.TotalPrivateDriverDataSize == sizeof(osvgpu_umd_resource_desc) &&
        info.PrivateRuntimeDataSize <= max_private_bytes &&
        info.ResourcePrivateDriverDataSize <= max_private_bytes;
}

static NTSTATUS close_shared_texture(D3DKMT_HANDLE device, VkBuffer buffer)
{
    if (buffer->shared_resident && buffer->allocation) {
        D3DKMT_EVICT evict{};
        evict.hDevice = device;
        evict.NumAllocations = 1;
        evict.AllocationList = &buffer->allocation;
        (void)!win32_texture_calls().evict(&evict);
        buffer->shared_resident = false;
    }
    D3DKMT_DESTROYALLOCATION2 destroy{};
    destroy.hDevice = device;
    destroy.hResource = buffer->shared_resource;
    destroy.Flags.SynchronousDestroy = 1;
    const auto status = transfer_calls().destroy_allocation(&destroy);
    if (status != STATUS_SUCCESS) return status;
    if (buffer->shared_mutex) {
        const D3DKMT_DESTROYKEYEDMUTEX mutex{buffer->shared_mutex};
        (void)!win32_texture_calls().destroy_mutex(&mutex);
    }
    if (buffer->shared_sync) {
        const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT sync{buffer->shared_sync};
        (void)!win32_texture_calls().destroy_sync(&sync);
    }
    buffer->shared_resource = buffer->shared_mutex = buffer->shared_sync = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS open_shared_texture(D3DKMT_HANDLE device, HANDLE handle, VkBuffer buffer,
    D3DKMT_HANDLE &allocation)
{
    D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE query{};
    if (!query_shared_texture(device, handle, query)) return STATUS_INVALID_PARAMETER;
    const size_t metadata_bytes = size_t{query.PrivateRuntimeDataSize} + query.ResourcePrivateDriverDataSize;
    auto *metadata = static_cast<unsigned char *>(std::calloc(metadata_bytes ? metadata_bytes : 1, 1));
    if (!metadata) return STATUS_NO_MEMORY;
    osvgpu_umd_resource_desc actual{};
    D3DDDI_OPENALLOCATIONINFO2 entry{};
    D3DKMT_OPENRESOURCEFROMNTHANDLE open{};
    open.hDevice = device;
    open.hNtHandle = handle;
    open.NumAllocations = 1;
    open.pOpenAllocationInfo2 = &entry;
    open.PrivateRuntimeDataSize = query.PrivateRuntimeDataSize;
    open.pPrivateRuntimeData = query.PrivateRuntimeDataSize ? metadata : nullptr;
    open.ResourcePrivateDriverDataSize = query.ResourcePrivateDriverDataSize;
    open.pResourcePrivateDriverData = query.ResourcePrivateDriverDataSize ?
        metadata + query.PrivateRuntimeDataSize : nullptr;
    open.TotalPrivateDriverDataBufferSize = sizeof(actual);
    open.pTotalPrivateDriverDataBuffer = &actual;
    const NTSTATUS status = win32_texture_calls().open(&open);
    std::free(metadata);
    if (status < 0) return status;
    buffer->shared_resource = open.hResource;
    buffer->shared_mutex = open.hKeyedMutex;
    buffer->shared_sync = open.hSyncObject;
    allocation = entry.hAllocation;
    const auto extent = buffer->attachment_extent;
    const auto layout = osvgpu_wddm_rgba8_attachment_layout(extent.width, extent.height);
    if (!buffer->shared_resource || !allocation || !layout.bytes ||
        entry.PrivateDriverDataSize != sizeof(actual) ||
        open.TotalPrivateDriverDataBufferSize != sizeof(actual) ||
        actual.magic != OSVGPU_UMD_RESOURCE_MAGIC || actual.version != OSVGPU_UMD_RESOURCE_VERSION ||
        actual.size != sizeof(actual) || actual.flags || actual.user_address ||
        actual.format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM ||
        (actual.shared_format && actual.shared_format != OSVGPU_ESCAPE_FORMAT_R8G8B8A8_UNORM) ||
        actual.width != extent.width || actual.height != extent.height ||
        actual.pitch != layout.pitch || actual.allocation_bytes != layout.bytes)
        return STATUS_INVALID_PARAMETER;
    const NTSTATUS resident = win32_texture_calls().make_resident(device, allocation);
    buffer->shared_resident = resident >= 0;
    return resident;
}
#endif

static NTSTATUS destroy_vulkan_buffer_backing(D3DKMT_HANDLE device, VkBuffer buffer,
    D3DKMT_HANDLE allocation)
{
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (buffer->shared_resource)
        return close_shared_texture(device, buffer);
#else
    (void)buffer;
#endif
    return osvgpu_destroy_wddm_buffer(device, allocation, transfer_calls());
}
