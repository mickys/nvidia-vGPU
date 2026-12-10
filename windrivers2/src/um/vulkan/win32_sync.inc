// SPDX-License-Identifier: MIT
// Timeline values live in a WDDM monitored fence. The queue retains its
// FIFO and publishes a signal after its synchronous WDDM packets complete.
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
static const osvgpu_win32_fence_calls &win32_fence_calls()
{
#ifdef OSVGPU_WDDM_FIXTURE
    extern const osvgpu_win32_fence_calls fixture_win32_fence_calls;
    return fixture_win32_fence_calls;
#else
    static const osvgpu_win32_fence_calls calls{D3DKMTCreateSynchronizationObject2,
        D3DKMTDestroySynchronizationObject, D3DKMTOpenSyncObjectFromNtHandle2,
        D3DKMTSignalSynchronizationObjectFromCpu, D3DKMTShareObjects,
        D3DKMTOpenSyncObjectNtHandleFromName};
    return calls;
#endif
}

static bool duplicate_win32_handle(HANDLE handle, HANDLE &copy, bool inherit = false)
{
    return handle && DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(),
        &copy, 0, inherit, DUPLICATE_SAME_ACCESS);
}

static bool win32_attributes(LPCWSTR name, const SECURITY_ATTRIBUTES *security,
    UNICODE_STRING &string, OBJECT_ATTRIBUTES &attributes)
{
    if (name) {
        const size_t length = std::wcslen(name);
        if (!length || length > (USHRT_MAX / sizeof(WCHAR)) - 1) return false;
        string.Length = static_cast<USHORT>(length * sizeof(WCHAR));
        string.MaximumLength = string.Length + sizeof(WCHAR);
        string.Buffer = const_cast<PWSTR>(name);
        attributes.ObjectName = &string;
    }
    attributes.Length = sizeof(attributes);
    if (security) {
        if (security->nLength != sizeof(*security)) return false;
        attributes.SecurityDescriptor = security->lpSecurityDescriptor;
        if (security->bInheritHandle) attributes.Attributes |= OBJ_INHERIT;
    }
    return true;
}

static constexpr VkExternalSemaphoreHandleTypeFlagBits win32_fence_type =
    VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;

static void close_win32_fence(D3DKMT_HANDLE fence)
{
    if (fence) {
        D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy{fence};
        (void)!win32_fence_calls().destroy(&destroy);
    }
}

static void release_win32_semaphore(VkSemaphore sem)
{
    close_win32_fence(sem->monitored_fence);
    if (sem->external_handle) CloseHandle(sem->external_handle);
}

static VkResult create_monitored_timeline(VkDevice device, VkSemaphore sem, uint64_t initial,
    bool exportable, const VkExportSemaphoreWin32HandleInfoKHR *win32)
{
    D3DKMT_CREATESYNCHRONIZATIONOBJECT2 create{};
    create.hDevice = device->transfer->backend.device;
    create.Info.Type = D3DDDI_MONITORED_FENCE;
    create.Info.Flags.Shared = exportable;
    create.Info.Flags.NtSecuritySharing = exportable;
    create.Info.Flags.NoGPUAccess = !exportable;
    create.Info.MonitoredFence.InitialFenceValue = initial;
    if (win32_fence_calls().create(&create) < 0 || !create.hSyncObject ||
        !create.Info.MonitoredFence.FenceValueCPUVirtualAddress) {
        close_win32_fence(create.hSyncObject);
        return VK_ERROR_INITIALIZATION_FAILED;
    }
    sem->monitored_fence = create.hSyncObject;
    sem->monitored_value = static_cast<const volatile uint64_t *>(
        create.Info.MonitoredFence.FenceValueCPUVirtualAddress);
    sem->external_exportable = exportable;
    if (exportable) {
        UNICODE_STRING string{};
        OBJECT_ATTRIBUTES attrs{};
        const DWORD access = win32 ? win32->dwAccess : GENERIC_ALL;
        if (!win32_attributes(win32 ? win32->name : nullptr, win32 ? win32->pAttributes : nullptr,
                string, attrs) ||
            win32_fence_calls().share(1, &create.hSyncObject, &attrs, access, &sem->external_handle) < 0 ||
            !sem->external_handle)
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        sem->external_inherit = win32 && win32->pAttributes && win32->pAttributes->bInheritHandle;
    }
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL import_semaphore_win32(VkDevice device,
    const VkImportSemaphoreWin32HandleInfoKHR *info)
{
    if (!device || !device->external_semaphore_win32_enabled || !info ||
        info->sType != VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR ||
        info->flags || info->handleType != win32_fence_type ||
        (!!info->handle == !!info->name))
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    AcquireSRWLockExclusive(&device->sync_lock);
    const auto sem = find_semaphore(device, info->semaphore);
    if (!sem || !sem->timeline || sem->reservation || timeline_semaphore_pending(device, sem)) {
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }

    HANDLE handle = nullptr;
    if (info->name) {
        UNICODE_STRING name{};
        OBJECT_ATTRIBUTES attrs{};
        D3DKMT_OPENSYNCOBJECTNTHANDLEFROMNAME named{};
        named.dwDesiredAccess = GENERIC_ALL;
        named.pObjAttrib = &attrs;
        if (win32_attributes(info->name, nullptr, name, attrs) &&
            win32_fence_calls().open_name(&named) >= 0)
            handle = named.hNtHandle;
    } else {
        duplicate_win32_handle(info->handle, handle);
    }
    D3DKMT_OPENSYNCOBJECTFROMNTHANDLE2 opened{};
    opened.hDevice = device->transfer->backend.device;
    opened.hNtHandle = handle;
    if (!handle || win32_fence_calls().open(&opened) < 0 || !opened.hSyncObject ||
        !opened.MonitoredFence.FenceValueCPUVirtualAddress) {
        close_win32_fence(opened.hSyncObject);
        if (handle) CloseHandle(handle);
        ReleaseSRWLockExclusive(&device->sync_lock);
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }

    release_win32_semaphore(sem);
    sem->monitored_fence = opened.hSyncObject;
    sem->monitored_value = static_cast<const volatile uint64_t *>(
        opened.MonitoredFence.FenceValueCPUVirtualAddress);
    sem->external_handle = handle;
    ReleaseSRWLockExclusive(&device->sync_lock);
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_semaphore_win32(VkDevice device,
    const VkSemaphoreGetWin32HandleInfoKHR *info, HANDLE *out)
{
    if (!out) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    *out = nullptr;
    if (!device || !device->external_semaphore_win32_enabled || !info ||
        info->sType != VK_STRUCTURE_TYPE_SEMAPHORE_GET_WIN32_HANDLE_INFO_KHR ||
        info->handleType != win32_fence_type)
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    AcquireSRWLockShared(&device->sync_lock);
    const auto sem = find_semaphore(device, info->semaphore);
    const bool success = sem && sem->external_exportable &&
        duplicate_win32_handle(sem->external_handle, *out, sem->external_inherit);
    ReleaseSRWLockShared(&device->sync_lock);
    return success ? VK_SUCCESS : VK_ERROR_INVALID_EXTERNAL_HANDLE;
}
#endif

static uint64_t read_timeline_value(VkSemaphore sem)
{
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (sem->monitored_value) {
        // WDDM exposes an aligned, read-only 64-bit value in x64 clients.
        const uint64_t value = *sem->monitored_value;
        std::atomic_thread_fence(std::memory_order_acquire);
        return value;
    }
#endif
    return sem->value;
}

static bool publish_timeline_value(VkDevice device, VkSemaphore sem, uint64_t value)
{
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
    if (sem->monitored_fence) {
        D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal{};
        signal.hDevice = device->transfer->backend.device;
        signal.ObjectCount = 1;
        signal.ObjectHandleArray = &sem->monitored_fence;
        signal.FenceValueArray = &value;
        return win32_fence_calls().signal(&signal) >= 0;
    }
#endif
    (void)device;
    sem->value = value;
    return true;
}
