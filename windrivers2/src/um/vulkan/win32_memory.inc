// SPDX-License-Identifier: MIT
#if OSVGPU_INTERNAL_VULKAN_WIN32_INTEROP
struct osvgpu_shared_memory_request {
    const VkImportMemoryWin32HandleInfoKHR *import = nullptr;
    const VkExportMemoryWin32HandleInfoKHR *win32 = nullptr;
    VkExternalMemoryHandleTypeFlags export_types = 0;
    VkImage image = nullptr;
};

static VkResult create_d3d11_shared_texture(LUID luid, VkExtent3D extent,
    const VkExportMemoryWin32HandleInfoKHR *attributes, HANDLE &handle)
{
#ifdef OSVGPU_WDDM_FIXTURE
    extern VkResult fixture_create_d3d11_shared_texture(LUID, VkExtent3D,
        const VkExportMemoryWin32HandleInfoKHR *, HANDLE &);
    return fixture_create_d3d11_shared_texture(luid, extent, attributes, handle);
#else
    // DXGI runtime-private resource metadata is supplied by the D3D11 runtime
    // that owns it. This also keeps NT sharing on the UMD's section-backed path.
    HMODULE module = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) return VK_ERROR_INITIALIZATION_FAILED;
    const auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void *>(
        GetProcAddress(module, "D3D11CreateDevice")));
    IDXGIFactory1 *factory = nullptr;
    IDXGIAdapter1 *adapter = nullptr;
    ID3D11Device *d3d = nullptr;
    ID3D11Texture2D *texture = nullptr;
    IDXGIResource1 *resource = nullptr;
    HRESULT status = create ? CreateDXGIFactory1(IID_IDXGIFactory1,
        reinterpret_cast<void **>(&factory)) : E_FAIL;
    if (SUCCEEDED(status)) {
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) == S_OK; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            if (SUCCEEDED(adapter->GetDesc1(&desc)) && osvgpu_wddm_candidate(desc, luid))
                break;
            adapter->Release();
            adapter = nullptr;
        }
        status = adapter ? create(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0,
            nullptr, 0, D3D11_SDK_VERSION, &d3d, nullptr, nullptr) : E_FAIL;
    }
    if (SUCCEEDED(status)) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = extent.width;
        desc.Height = extent.height;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        status = d3d->CreateTexture2D(&desc, nullptr, &texture);
    }
    if (SUCCEEDED(status))
        status = texture->QueryInterface(__uuidof(IDXGIResource1),
            reinterpret_cast<void **>(&resource));
    if (SUCCEEDED(status))
        status = resource->CreateSharedHandle(attributes ? attributes->pAttributes : nullptr,
            attributes ? attributes->dwAccess : DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE,
            attributes ? attributes->name : nullptr, &handle);
    if (resource) resource->Release();
    if (texture) texture->Release();
    if (d3d) d3d->Release();
    if (adapter) adapter->Release();
    if (factory) factory->Release();
    FreeLibrary(module);
    return SUCCEEDED(status) && handle ? VK_SUCCESS : VK_ERROR_INVALID_EXTERNAL_HANDLE;
#endif
}

static VkResult allocate_shared_texture(VkDevice device, const osvgpu_shared_memory_request &request,
    VkDeviceMemory memory)
{
    if (!device->external_memory_win32_enabled || !request.image || !request.image->win32_shared ||
        (request.export_types && request.export_types != win32_texture_type) ||
        (request.win32 && !request.export_types) || (!request.import && !request.export_types))
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;

    HANDLE handle = nullptr;
    if (request.import) {
        if (request.import->handleType != win32_texture_type ||
            (!!request.import->handle == !!request.import->name))
            return VK_ERROR_INVALID_EXTERNAL_HANDLE;
        if (request.import->name) {
            UNICODE_STRING name{};
            OBJECT_ATTRIBUTES attrs{};
            D3DKMT_OPENNTHANDLEFROMNAME named{};
            named.dwDesiredAccess = DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE;
            named.pObjAttrib = &attrs;
            if (win32_attributes(request.import->name, nullptr, name, attrs) &&
                win32_texture_calls().open_name(&named) >= 0)
                handle = named.hNtHandle;
        } else {
            duplicate_win32_handle(request.import->handle, handle);
        }
    } else {
        const VkResult created = create_d3d11_shared_texture(device->physical->luid,
            request.image->extent, request.win32, handle);
        if (created != VK_SUCCESS) {
            if (handle) CloseHandle(handle);
            return created;
        }
    }

    D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE data{};
    if (!query_shared_texture(device->transfer->backend.device, handle, data)) {
        if (handle) CloseHandle(handle);
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    }
    memory->shared_texture = handle;
    memory->shared_exportable = request.export_types != 0;
    memory->shared_inherit = request.win32 && request.win32->pAttributes &&
        request.win32->pAttributes->bInheritHandle;
    return VK_SUCCESS;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_memory_win32(VkDevice device,
    const VkMemoryGetWin32HandleInfoKHR *info, HANDLE *out)
{
    if (!out) return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    *out = nullptr;
    if (!device || !device->external_memory_win32_enabled || !info ||
        info->sType != VK_STRUCTURE_TYPE_MEMORY_GET_WIN32_HANDLE_INFO_KHR ||
        info->handleType != win32_texture_type || !info->memory)
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    AcquireSRWLockShared(&device->sync_lock);
    const auto memory = info->memory;
    const bool success = memory->owner == device && !memory->freed && memory->shared_exportable &&
        duplicate_win32_handle(memory->shared_texture, *out, memory->shared_inherit);
    ReleaseSRWLockShared(&device->sync_lock);
    return success ? VK_SUCCESS : VK_ERROR_INVALID_EXTERNAL_HANDLE;
}

static VKAPI_ATTR VkResult VKAPI_CALL get_memory_win32_properties(VkDevice device,
    VkExternalMemoryHandleTypeFlagBits type, HANDLE handle, VkMemoryWin32HandlePropertiesKHR *out)
{
    if (!device || !device->external_memory_win32_enabled || !out ||
        out->sType != VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR ||
        type != win32_texture_type)
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    out->memoryTypeBits = 0;
    D3DKMT_QUERYRESOURCEINFOFROMNTHANDLE query{};
    if (!query_shared_texture(device->transfer->backend.device, handle, query))
        return VK_ERROR_INVALID_EXTERNAL_HANDLE;
    out->memoryTypeBits = 1u << win32_texture_memory_type;
    return VK_SUCCESS;
}
#endif
